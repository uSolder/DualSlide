/**
 * @file audio.c
 * @brief PCM audio output, shaped for the board's speaker.
 *
 * Forwards the mixer's PCM stream to the audio
 * output stream (audio_stream.h), which owns the DAC, timer, and DMA.
 *
 * DSPCBR1 output chain: PA4 (DAC1_OUT1, 12-bit) -> 220 nF -> PAM8302A class-D
 * amplifier (24 dB, battery supplied) -> PUI Audio AS01506MS-SC15-WP-2-R
 * speaker (6 ohm, 1 W), glued behind the glass, sealed at the back.
 *
 * Every sample passes through the same chain, whatever the application
 * supplies:
 *
 * - A makeup gain raises typical program loudness toward the speaker rating.
 * - A bass cut removes sound far below the speaker's resonance: it makes
 *   almost no sound there, only cone movement.
 * - A soft clipper rounds off peaks so the speaker voltage never exceeds a
 *   limit just below the amplifier's clipping point.
 * - An excursion limiter predicts how far the cone will move and turns the
 *   low band (below about 1.9 kHz) down just enough, and just early enough,
 *   that it never moves further than AUDIO_EXCURSION_LIMIT of the travel the
 *   speaker is tested to without buzz or rattle. The high band is untouched.
 * - A power limiter measures the average speaker power and lowers the gain
 *   whenever it would exceed the speaker's continuous rating.
 *
 * The excursion limiter delays the sound by about 4 ms.
 */

#include "audio.h"

#include "audio_stream.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* -------------------------------------------------------------------------- */
/* Output chain                                                               */
/* -------------------------------------------------------------------------- */

/*
 * Largest speaker peak voltage. The bridge-tied output swings up to about the
 * battery voltage, so 3.3 V stays unclipped down to a nearly empty cell. A
 * full-scale sine at this peak delivers 3.3^2 / (2 x 6) = 0.91 W.
 */
#define AUDIO_SPEAKER_PEAK_LIMIT_MV       3300U

/* PAM8302A gain with no external input resistors: 24 dB = 15.85 V/V. */
#define AUDIO_AMPLIFIER_GAIN_X100         1585U

/* DAC reference; the AC-coupled swing is +/- half of it around mid-scale. */
#define AUDIO_DAC_REFERENCE_MV            3300U

/* Largest permitted PA4 swing about mid-scale: ~208 mV. */
#define AUDIO_DAC_PEAK_LIMIT_MV           ((AUDIO_SPEAKER_PEAK_LIMIT_MV * 100U) / AUDIO_AMPLIFIER_GAIN_X100)

/* The same limit in 12-bit DAC codes about mid-scale, rounded down: 258 codes. */
#define AUDIO_DAC_CODE_LIMIT              ((AUDIO_DAC_PEAK_LIMIT_MV * 4096U) / AUDIO_DAC_REFERENCE_MV)

/*
 * Q15 gain mapping full-scale PCM onto +/- AUDIO_DAC_CODE_LIMIT codes. The
 * stream keeps the top 12 bits of each sample, so one code is 16 PCM steps.
 */
#define AUDIO_OUTPUT_GAIN_Q15             (AUDIO_DAC_CODE_LIMIT * 16)

/* Speaker volts for a sample of 1.0 (full scale, the peak limit). */
#define AUDIO_FULL_SCALE_VOLTS            ((float)AUDIO_SPEAKER_PEAK_LIMIT_MV / 1000.0f)

_Static_assert(AUDIO_DAC_CODE_LIMIT >= 1U, "Speaker limit is below one DAC code");
_Static_assert(AUDIO_OUTPUT_GAIN_Q15 < 32768, "Output gain must attenuate");

/* -------------------------------------------------------------------------- */
/* Power limiter                                                              */
/* -------------------------------------------------------------------------- */

#define AUDIO_SPEAKER_IMPEDANCE_OHMS      (6.0f)
#define AUDIO_SPEAKER_POWER_LIMIT_W       (1.0f)

/* Speaker power of a full-scale square wave at the peak limit: ~1.8 W. */
#define AUDIO_FULL_SCALE_POWER_W          ((AUDIO_FULL_SCALE_VOLTS * AUDIO_FULL_SCALE_VOLTS) / \
                                           AUDIO_SPEAKER_IMPEDANCE_OHMS)

/*
 * Averaging time for the measured speaker power, well inside the thermal time
 * constant of a small voice coil, and the times for the limiter gain to fall
 * while the average is too high and to recover once it drops.
 */
#define AUDIO_POWER_AVERAGE_SECONDS       (0.2f)
#define AUDIO_GAIN_ATTACK_SECONDS         (0.05f)
#define AUDIO_GAIN_RELEASE_SECONDS        (1.0f)

/* -------------------------------------------------------------------------- */
/* Loudness                                                                   */
/* -------------------------------------------------------------------------- */

/*
 * Makeup gain applied before the soft clipper: 4.0 = +12 dB. Program material
 * averages well below its peaks, so this raises typical loudness toward the
 * speaker rating; the clipper rounds off the peaks it pushes over the limit.
 * Lower it for cleaner, quieter output.
 */
#define AUDIO_LOUDNESS_GAIN               (4.0f)

/* Fraction of full scale passed linearly; above it the clipper compresses. */
#define AUDIO_SOFT_CLIP_KNEE              (0.7f)

/* -------------------------------------------------------------------------- */
/* Cone excursion                                                             */
/* -------------------------------------------------------------------------- */

/*
 * How far the cone may move, as a fraction of the movement in the speaker's
 * buzz and rattle test: none audible with a 2.45 V RMS (3.46 V peak) sine
 * from 300 Hz to 3.4 kHz in a 1 cc box, which takes the cone through its
 * resonance. Raise it for louder bass, lower it if the speaker still buzzes.
 */
#define AUDIO_EXCURSION_LIMIT             (0.8f)

/*
 * One second-order model of cone movement per speaker volt, as a fraction of
 * the tested movement. The datasheet gives resonance 600 Hz +/-20% in free air
 * and 900 Hz +/-20% in 1 cc; the 1 cc impedance and response curves put its Q
 * near 1.45. The size of the sealed space behind the speaker is unknown, so
 * the model was fitted to lie on or above every case from free air to 1 cc,
 * across the resonance tolerance and a Q of 1.1 to 1.8, each measured against
 * that speaker's own tested movement. It overstates movement by up to 14%
 * between 200 Hz and 2.5 kHz, and is exact below 200 Hz.
 */
#define AUDIO_CONE_RESONANCE_HZ           (800.0f)
#define AUDIO_CONE_Q                      (0.81f)
#define AUDIO_CONE_PER_VOLT               (0.527f)

/*
 * Bass cut: second-order high-pass. In 1 cc the speaker is already about 20 dB
 * quieter at 300 Hz than in its main band.
 */
#define AUDIO_BASS_CUT_HZ                 (250.0f)
#define AUDIO_BASS_CUT_Q                  (0.7071f)

/*
 * The limiter turns down only the band below AUDIO_SPLIT_HZ, split off by a
 * linear-phase filter so the two bands add back to the original exactly.
 * The model allows the full peak voltage from about 1.3 kHz up, where the
 * filter's band edge starts.
 */
#define AUDIO_SPLIT_HZ                    (1900.0f)
#define AUDIO_SPLIT_TAPS                  (111U)
#define AUDIO_SPLIT_CENTRE                ((AUDIO_SPLIT_TAPS - 1U) / 2U)

/*
 * The turn-down ramps in over AUDIO_RAMP_SAMPLES and is complete
 * AUDIO_SETTLE_SAMPLES before the sample that needs it, longer than the
 * cone model takes to respond (about 8 samples at 24 kHz). It then
 * recovers with AUDIO_EXCURSION_RELEASE_SECONDS.
 */
#define AUDIO_RAMP_SAMPLES                (24U)
#define AUDIO_SETTLE_SAMPLES              (24U)
#define AUDIO_HOLD_SAMPLES                (AUDIO_RAMP_SAMPLES + AUDIO_SETTLE_SAMPLES)
#define AUDIO_LOOKAHEAD_SAMPLES           (AUDIO_HOLD_SAMPLES - 1U)
#define AUDIO_EXCURSION_RELEASE_SECONDS   (0.05f)

_Static_assert((AUDIO_SPLIT_TAPS % 2U) == 1U, "The split filter needs a centre tap");

/* -------------------------------------------------------------------------- */
/* Private types                                                              */
/* -------------------------------------------------------------------------- */

/* Two-pole model: X = B0 * Volts - A1 * X1 - A2 * X2. */
typedef struct
{
    float B0;
    float A1;
    float A2;
    float X1;
    float X2;
} Audio_ConeTypeDef;

typedef struct
{
    float B0;
    float B1;
    float B2;
    float A1;
    float A2;
    float X1;
    float X2;
    float Y1;
    float Y2;
} Audio_BiquadTypeDef;

/* -------------------------------------------------------------------------- */
/* Private data                                                               */
/* -------------------------------------------------------------------------- */

static Audio_FillCallbackTypeDef Audio_ApplicationCallback;
static void *Audio_ApplicationContext;
static uint8_t Audio_ChannelCount;
static uint32_t Audio_SampleRateHz;

static float Audio_AveragePowerW;
static float Audio_LimiterGain;

static Audio_BiquadTypeDef Audio_BassCut;
static Audio_ConeTypeDef Audio_ConeWhole;
static Audio_ConeTypeDef Audio_ConeLow;

/* Split filter: half the symmetric taps, and its input twice over so a window never wraps. */
static float Audio_SplitTaps[AUDIO_SPLIT_CENTRE + 1U];
static float Audio_SplitInput[2U * AUDIO_SPLIT_TAPS];
static uint32_t Audio_SplitPosition;

/* Look-ahead: the whole signal and its low band, the turn-down each sample needs, and the held need. */
static float Audio_DelayWhole[AUDIO_LOOKAHEAD_SAMPLES];
static float Audio_DelayLow[AUDIO_LOOKAHEAD_SAMPLES];
static float Audio_Need[AUDIO_HOLD_SAMPLES];
static float Audio_Held[AUDIO_RAMP_SAMPLES];
static uint32_t Audio_DelayPosition;
static uint32_t Audio_NeedPosition;
static uint32_t Audio_HeldPosition;
static float Audio_TurnDown;
static float Audio_TurnDownRelease;

/* -------------------------------------------------------------------------- */
/* Private functions                                                          */
/* -------------------------------------------------------------------------- */

/*
 * Linear below the knee, then a tanh curve that approaches full scale
 * smoothly, so the output never exceeds +/-1.0 (the speaker peak limit).
 */
static float Audio_SoftClip(float Sample)
{
    float Magnitude = fabsf(Sample);
    float Clipped;

    if(Magnitude <= AUDIO_SOFT_CLIP_KNEE)
    {
        return Sample;
    }

    Clipped = AUDIO_SOFT_CLIP_KNEE +
              ((1.0f - AUDIO_SOFT_CLIP_KNEE) * tanhf((Magnitude - AUDIO_SOFT_CLIP_KNEE) / (1.0f - AUDIO_SOFT_CLIP_KNEE)));

    return (Sample < 0.0f) ? -Clipped : Clipped;
}

static void Audio_InitBassCut(Audio_BiquadTypeDef *Filter, float SampleRate)
{
    float Omega = (2.0f * 3.14159265f * AUDIO_BASS_CUT_HZ) / SampleRate;
    float Cosine = cosf(Omega);
    float Alpha = sinf(Omega) / (2.0f * AUDIO_BASS_CUT_Q);
    float Scale = 1.0f / (1.0f + Alpha);

    Filter->B0 = ((1.0f + Cosine) * 0.5f) * Scale;
    Filter->B1 = -(1.0f + Cosine) * Scale;
    Filter->B2 = Filter->B0;
    Filter->A1 = (-2.0f * Cosine) * Scale;
    Filter->A2 = (1.0f - Alpha) * Scale;
    Filter->X1 = 0.0f;
    Filter->X2 = 0.0f;
    Filter->Y1 = 0.0f;
    Filter->Y2 = 0.0f;
}

static float Audio_RunBiquad(Audio_BiquadTypeDef *Filter, float Input)
{
    float Output = (Filter->B0 * Input) + (Filter->B1 * Filter->X1) + (Filter->B2 * Filter->X2) -
                   (Filter->A1 * Filter->Y1) - (Filter->A2 * Filter->Y2);

    Filter->X2 = Filter->X1;
    Filter->X1 = Input;
    Filter->Y2 = Filter->Y1;
    Filter->Y1 = Output;
    return Output;
}

/* Poles placed where the analogue model's are (impulse invariance), scaled to its gain at 0 Hz. */
static void Audio_InitCone(Audio_ConeTypeDef *Cone, float SampleRate)
{
    float Omega = (2.0f * 3.14159265f * AUDIO_CONE_RESONANCE_HZ) / SampleRate;
    float Decay = Omega / (2.0f * AUDIO_CONE_Q);
    float Ring = Omega * sqrtf(1.0f - (1.0f / (4.0f * AUDIO_CONE_Q * AUDIO_CONE_Q)));
    float Radius = expf(-Decay);

    Cone->A1 = -2.0f * Radius * cosf(Ring);
    Cone->A2 = Radius * Radius;
    Cone->B0 = AUDIO_CONE_PER_VOLT * (1.0f + Cone->A1 + Cone->A2);
    Cone->X1 = 0.0f;
    Cone->X2 = 0.0f;
}

static float Audio_RunCone(Audio_ConeTypeDef *Cone, float Volts)
{
    float Excursion = (Cone->B0 * Volts) - (Cone->A1 * Cone->X1) - (Cone->A2 * Cone->X2);

    Cone->X2 = Cone->X1;
    Cone->X1 = Excursion;
    return Excursion;
}

/* Windowed-sinc (Blackman) low-pass with unity gain at 0 Hz. */
static void Audio_InitSplit(float SampleRate)
{
    float Cutoff = AUDIO_SPLIT_HZ / SampleRate;
    float Sum = 0.0f;
    uint32_t Index;

    for(Index = 0U; Index <= AUDIO_SPLIT_CENTRE; Index++)
    {
        float Offset = (float)Index - (float)AUDIO_SPLIT_CENTRE;
        float Phase = (2.0f * 3.14159265f * (float)Index) / (float)(AUDIO_SPLIT_TAPS - 1U);
        float Window = 0.42f - (0.5f * cosf(Phase)) + (0.08f * cosf(2.0f * Phase));
        float Sinc = (Index == AUDIO_SPLIT_CENTRE) ? (2.0f * Cutoff) :
                     (sinf(2.0f * 3.14159265f * Cutoff * Offset) / (3.14159265f * Offset));

        Audio_SplitTaps[Index] = Sinc * Window;
        Sum += (Index == AUDIO_SPLIT_CENTRE) ? Audio_SplitTaps[Index] : (2.0f * Audio_SplitTaps[Index]);
    }

    for(Index = 0U; Index <= AUDIO_SPLIT_CENTRE; Index++)
    {
        Audio_SplitTaps[Index] /= Sum;
    }
}

static void Audio_ResetChain(float SampleRate)
{
    uint32_t Index;

    Audio_InitBassCut(&Audio_BassCut, SampleRate);
    Audio_InitCone(&Audio_ConeWhole, SampleRate);
    Audio_InitCone(&Audio_ConeLow, SampleRate);
    Audio_InitSplit(SampleRate);

    for(Index = 0U; Index < (2U * AUDIO_SPLIT_TAPS); Index++)
    {
        Audio_SplitInput[Index] = 0.0f;
    }

    for(Index = 0U; Index < AUDIO_LOOKAHEAD_SAMPLES; Index++)
    {
        Audio_DelayWhole[Index] = 0.0f;
        Audio_DelayLow[Index] = 0.0f;
    }

    for(Index = 0U; Index < AUDIO_HOLD_SAMPLES; Index++)
    {
        Audio_Need[Index] = 0.0f;
    }

    for(Index = 0U; Index < AUDIO_RAMP_SAMPLES; Index++)
    {
        Audio_Held[Index] = 0.0f;
    }

    Audio_SplitPosition = 0U;
    Audio_DelayPosition = 0U;
    Audio_NeedPosition = 0U;
    Audio_HeldPosition = 0U;
    Audio_TurnDown = 0.0f;
    Audio_TurnDownRelease = expf(-1.0f / (AUDIO_EXCURSION_RELEASE_SECONDS * SampleRate));
}

/*
 * Takes one soft-clipped sample and returns the sample from
 * AUDIO_SPLIT_CENTRE + AUDIO_LOOKAHEAD_SAMPLES earlier, with its low band
 * turned down as far as the cone needs.
 */
static float Audio_LimitExcursion(float Sample)
{
    const float *Window;
    float Whole;
    float Low;
    float WholeExcursion;
    float LowExcursion;
    float Need = 0.0f;
    float Held;
    float Ramp = 0.0f;
    float DelayedWhole;
    float DelayedLow;
    uint32_t Index;

    /* Split: the centre of the window is the whole signal, the filter's output its low band. */
    Audio_SplitInput[Audio_SplitPosition] = Sample;
    Audio_SplitInput[Audio_SplitPosition + AUDIO_SPLIT_TAPS] = Sample;
    Audio_SplitPosition = (Audio_SplitPosition + 1U == AUDIO_SPLIT_TAPS) ? 0U : (Audio_SplitPosition + 1U);
    Window = &Audio_SplitInput[Audio_SplitPosition];

    Whole = Window[AUDIO_SPLIT_CENTRE];
    Low = Audio_SplitTaps[AUDIO_SPLIT_CENTRE] * Whole;
    for(Index = 0U; Index < AUDIO_SPLIT_CENTRE; Index++)
    {
        Low += Audio_SplitTaps[Index] * (Window[Index] + Window[AUDIO_SPLIT_TAPS - 1U - Index]);
    }

    /* Predicted movement of the whole signal, and how much of it the low band carries. */
    WholeExcursion = Audio_RunCone(&Audio_ConeWhole, Whole * AUDIO_FULL_SCALE_VOLTS);
    LowExcursion = Audio_RunCone(&Audio_ConeLow, Low * AUDIO_FULL_SCALE_VOLTS);

    if((fabsf(WholeExcursion) > AUDIO_EXCURSION_LIMIT) && ((WholeExcursion * LowExcursion) > 0.0f))
    {
        Need = (fabsf(WholeExcursion) - AUDIO_EXCURSION_LIMIT) / fabsf(LowExcursion);
        Need = (Need > 1.0f) ? 1.0f : Need;
    }

    /* Hold each need over the next AUDIO_HOLD_SAMPLES, then average over the ramp. */
    Audio_Need[Audio_NeedPosition] = Need;
    Audio_NeedPosition = (Audio_NeedPosition + 1U == AUDIO_HOLD_SAMPLES) ? 0U : (Audio_NeedPosition + 1U);

    Held = 0.0f;
    for(Index = 0U; Index < AUDIO_HOLD_SAMPLES; Index++)
    {
        Held = (Audio_Need[Index] > Held) ? Audio_Need[Index] : Held;
    }

    Audio_Held[Audio_HeldPosition] = Held;
    Audio_HeldPosition = (Audio_HeldPosition + 1U == AUDIO_RAMP_SAMPLES) ? 0U : (Audio_HeldPosition + 1U);

    for(Index = 0U; Index < AUDIO_RAMP_SAMPLES; Index++)
    {
        Ramp += Audio_Held[Index];
    }
    Ramp *= 1.0f / (float)AUDIO_RAMP_SAMPLES;

    Audio_TurnDown *= Audio_TurnDownRelease;
    Audio_TurnDown = (Ramp > Audio_TurnDown) ? Ramp : Audio_TurnDown;

    /* Release the oldest sample and turn its low band down. */
    DelayedWhole = Audio_DelayWhole[Audio_DelayPosition];
    DelayedLow = Audio_DelayLow[Audio_DelayPosition];
    Audio_DelayWhole[Audio_DelayPosition] = Whole;
    Audio_DelayLow[Audio_DelayPosition] = Low;
    Audio_DelayPosition = (Audio_DelayPosition + 1U == AUDIO_LOOKAHEAD_SAMPLES) ? 0U : (Audio_DelayPosition + 1U);

    return DelayedWhole - (Audio_TurnDown * DelayedLow);
}

static void Audio_FillProtected(int16_t *Buffer, uint32_t FrameCount, void *Context)
{
    uint32_t SampleCount = FrameCount * Audio_ChannelCount;
    float BlockSeconds = (float)FrameCount / (float)Audio_SampleRateHz;
    float Gain = AUDIO_LOUDNESS_GAIN * Audio_LimiterGain * (1.0f / 32768.0f);
    float SumOfSquares = 0.0f;
    float BlockPowerW;
    float TargetGain = 1.0f;
    float TimeConstant;
    uint32_t Frame;

    (void)Context;

    Audio_ApplicationCallback(Buffer, FrameCount, Audio_ApplicationContext);

    if(SampleCount == 0U)
    {
        return;
    }

    /*
     * The board has one speaker, so stereo is mixed to mono first. Then makeup
     * and limiter gain, bass cut, soft clip, excursion limit, and a final clamp
     * for the rare peak the low band's turn-down uncovers; then scale to the
     * speaker peak limit.
     */
    for(Frame = 0U; Frame < FrameCount; Frame++)
    {
        int16_t *Samples = &Buffer[Frame * Audio_ChannelCount];
        float Input = (float)Samples[0];
        float Output;
        int16_t Code;
        uint32_t Channel;

        for(Channel = 1U; Channel < Audio_ChannelCount; Channel++)
        {
            Input += (float)Samples[Channel];
        }
        Input *= 1.0f / (float)Audio_ChannelCount;

        Output = Audio_SoftClip(Audio_RunBiquad(&Audio_BassCut, Input * Gain));
        Output = Audio_LimitExcursion(Output);
        Output = (Output > 1.0f) ? 1.0f : ((Output < -1.0f) ? -1.0f : Output);

        SumOfSquares += Output * Output;
        Code = (int16_t)(Output * (float)AUDIO_OUTPUT_GAIN_Q15);

        for(Channel = 0U; Channel < Audio_ChannelCount; Channel++)
        {
            Samples[Channel] = Code;
        }
    }

    /* Average speaker power actually produced. */
    BlockPowerW = (SumOfSquares / (float)FrameCount) * AUDIO_FULL_SCALE_POWER_W;
    Audio_AveragePowerW += (BlockPowerW - Audio_AveragePowerW) * (BlockSeconds / AUDIO_POWER_AVERAGE_SECONDS);

    if(Audio_AveragePowerW > AUDIO_SPEAKER_POWER_LIMIT_W)
    {
        TargetGain = Audio_LimiterGain * sqrtf(AUDIO_SPEAKER_POWER_LIMIT_W / Audio_AveragePowerW);
    }

    TimeConstant = (TargetGain < Audio_LimiterGain) ? AUDIO_GAIN_ATTACK_SECONDS : AUDIO_GAIN_RELEASE_SECONDS;
    Audio_LimiterGain += (TargetGain - Audio_LimiterGain) * (BlockSeconds / TimeConstant);

    if(Audio_LimiterGain > 1.0f)
    {
        Audio_LimiterGain = 1.0f;
    }

}

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

bool Audio_Init(const Audio_ConfigTypeDef *Config)
{
    AudioStream_ConfigTypeDef StreamConfig;

    if((Config == NULL) || (Config->FillCallback == NULL) || (Config->SampleRateHz == 0U) ||
       (Config->ChannelCount == 0U) || AudioStream_IsRunning())
    {
        return false;
    }

    Audio_ApplicationCallback = Config->FillCallback;
    Audio_ApplicationContext = Config->CallbackContext;
    Audio_ChannelCount = Config->ChannelCount;
    Audio_SampleRateHz = Config->SampleRateHz;
    Audio_AveragePowerW = 0.0f;
    Audio_LimiterGain = 1.0f;
    Audio_ResetChain((float)Config->SampleRateHz);

    StreamConfig.SampleRate = Config->SampleRateHz;
    StreamConfig.ChannelCount = Config->ChannelCount;
    StreamConfig.FillCallback = Audio_FillProtected;
    StreamConfig.CallbackContext = NULL;

    return AudioStream_Init(&StreamConfig);
}

bool Audio_Start(void)
{
    return AudioStream_Start();
}

void Audio_Stop(void)
{
    AudioStream_Stop();
}

bool Audio_IsRunning(void)
{
    return AudioStream_IsRunning();
}
