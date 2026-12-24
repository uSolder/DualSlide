/**
 * @file mixer.c
 * @brief Eight-channel audio mixer for applications and the system UI.
 *
 * Control functions run in the main loop and the mix runs in the audio output
 * context (the audio output interrupt). The
 * two never share channel state: the main loop posts requests through a
 * single-producer, single-consumer queue, and the audio context applies them
 * before mixing each buffer. Synth messages travel through the same queue, so
 * they arrive in order with the requests around them.
 */

#include "mixer.h"

#include "adpcm.h"
#include "clip_stream.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* Private configuration                                                      */
/* -------------------------------------------------------------------------- */

/* Request queue capacity; must be a power of two. Synth messages share it. */
#define MIXER_QUEUE_SIZE                    (64U)
#define MIXER_QUEUE_MASK                    (MIXER_QUEUE_SIZE - 1U)

/* Samples mixed per pass; longer audio buffers are mixed in several passes. */
#define MIXER_BLOCK_SAMPLES                 (256U)

#define MIXER_SAMPLE_MINIMUM                (-32768)
#define MIXER_SAMPLE_MAXIMUM                (32767)

/* Synth output of 1.0 maps to this sample value. */
#define MIXER_SYNTH_FULL_SCALE              (32767.0f)

/* -------------------------------------------------------------------------- */
/* Private types                                                              */
/* -------------------------------------------------------------------------- */

typedef enum
{
    MIXER_REQUEST_PLAY_SOUND = 0,
    MIXER_REQUEST_PLAY_GENERATOR,
    MIXER_REQUEST_PLAY_SYNTH,
    MIXER_REQUEST_SEND,
    MIXER_REQUEST_STOP,
    MIXER_REQUEST_STOP_APPLICATION_CHANNELS,
    MIXER_REQUEST_SET_VOLUME
} Mixer_RequestKindTypeDef;

typedef struct
{
    uint8_t Kind;
    Mixer_ChannelTypeDef Channel;
    uint8_t MessageSize;
    union
    {
        struct
        {
            Mixer_SoundTypeDef Sound;
            ClipStream_StreamTypeDef *Stream;   /* A streamed sample's stream, or NULL */
            bool Loop;
        } Clip;
        struct
        {
            Mixer_GeneratorTypeDef Generator;
            const Mixer_SynthTypeDef *Synth;
            void *Context;
        } Source;
        uint16_t Volume;
        uint8_t Message[MIXER_MESSAGE_SIZE];
    } Data;
} Mixer_RequestTypeDef;

/**
 * @brief Playback state of one mixer channel, owned by the audio context.
 */
typedef struct
{
    Mixer_SoundTypeDef Sound;
    uint32_t Position;                      /* The recorded sample playing */
    uint32_t Step;                          /* Mixer samples per recorded sample: 1, 2 or 3 */
    uint32_t Phase;                         /* Mixer samples of this one already played, 0 to Step - 1 */
    int32_t Current;                        /* Below 24000 Hz: the recorded sample at Position, */
    int32_t Next;                           /* and the one after it */
    ADPCM_StateTypeDef Decoder;             /* MIXER_ENCODING_IMA_ADPCM only */
    ClipStream_StreamTypeDef *Stream;       /* A streamed sample: its blocks come from here */
    uint32_t Pass;                          /* Streams: times round the loop, which numbers the blocks */
    uint32_t BlockCount;                    /* Streams: blocks in the sample */
    uint32_t BlockSamples;                  /* Streams: samples in a block (ClipStream_BlockSamples()) */
    bool Primed;                            /* Below 24000 Hz: Current and Next are read */
    bool Holding;                           /* Below 24000 Hz: waiting for a stream to read the next block */
    bool Loop;
    Mixer_GeneratorTypeDef Generator;
    const Mixer_SynthTypeDef *Synth;
    void *Context;
    uint16_t Volume;
    bool Active;
} Mixer_ChannelStateTypeDef;

/* -------------------------------------------------------------------------- */
/* Private data                                                               */
/* -------------------------------------------------------------------------- */

static Mixer_RequestTypeDef Mixer_Requests[MIXER_QUEUE_SIZE];
static uint32_t Mixer_RequestWriteIndex;
static uint32_t Mixer_RequestReadIndex;

static Mixer_ChannelStateTypeDef Mixer_Channels[MIXER_CHANNEL_COUNT];

/* Master volume, written by the main loop and read once per audio block. */
static uint32_t Mixer_MasterVolume = MIXER_VOLUME_MAX;
static bool Mixer_ChannelPlaying[MIXER_CHANNEL_COUNT];

static int32_t Mixer_MixBuffer[MIXER_BLOCK_SAMPLES];
static Audio_SampleTypeDef Mixer_GeneratorBuffer[MIXER_BLOCK_SAMPLES];
static float Mixer_SynthBuffer[MIXER_BLOCK_SAMPLES];

/* -------------------------------------------------------------------------- */
/* Private functions                                                          */
/* -------------------------------------------------------------------------- */

static bool Mixer_IsChannelValid(Mixer_ChannelTypeDef Channel)
{
    return Channel < MIXER_CHANNEL_COUNT;
}

/* Main loop: append a request for the audio context. */
static bool Mixer_PostRequest(const Mixer_RequestTypeDef *Request)
{
    uint32_t WriteIndex = Mixer_RequestWriteIndex;
    uint32_t ReadIndex = __atomic_load_n(&Mixer_RequestReadIndex, __ATOMIC_ACQUIRE);

    if((WriteIndex - ReadIndex) >= MIXER_QUEUE_SIZE)
    {
        return false;
    }

    Mixer_Requests[WriteIndex & MIXER_QUEUE_MASK] = *Request;
    __atomic_store_n(&Mixer_RequestWriteIndex, WriteIndex + 1U, __ATOMIC_RELEASE);

    return true;
}

static void Mixer_StopChannel(Mixer_ChannelStateTypeDef *State)
{
    if(State->Stream != NULL)
    {
        ClipStream_Finish(State->Stream);
        State->Stream = NULL;
    }

    State->Pass = 0U;
    State->Primed = false;
    State->Holding = false;
    State->Active = false;
    State->Generator = NULL;
    State->Synth = NULL;
    State->Sound.Samples = NULL;
    State->Sound.SampleCount = 0U;
    State->Sound.Encoding = MIXER_ENCODING_PCM16;
    State->Sound.SampleRate = 0U;
    State->Position = 0U;
    State->Step = 1U;
    State->Phase = 0U;
}

/* A stream's block holding sample Position of pass Pass, or NULL until the stream has read it. */
static const uint8_t *Mixer_StreamBlock(const Mixer_ChannelStateTypeDef *State, uint32_t Pass, uint32_t Position)
{
    return ClipStream_GetBlock(State->Stream, (Pass * State->BlockCount) + (Position / State->BlockSamples));
}

/*
 * The recorded sample at Position (of pass Pass, for streams), or false when a
 * stream has not read it yet. ADPCM is decoded in order: call with each
 * position in turn, wrapping to 0 (where the block header restarts it).
 */
static bool Mixer_ReadClip(Mixer_ChannelStateTypeDef *State, uint32_t Pass, uint32_t Position, int32_t *Sample)
{
    if(State->Stream != NULL)
    {
        const uint8_t *Block = Mixer_StreamBlock(State, Pass, Position);

        if(Block == NULL)
        {
            return false;
        }

        if(State->Sound.Encoding == MIXER_ENCODING_IMA_ADPCM)
        {
            *Sample = (int32_t)ADPCM_GetSample(Block, Position % ADPCM_BLOCK_SAMPLES, &State->Decoder);
        }
        else
        {
            *Sample = (int32_t)((const Audio_SampleTypeDef *)(const void *)Block)[Position % CLIP_STREAM_PCM_BLOCK_SAMPLES];
        }

        return true;
    }

    *Sample = (State->Sound.Encoding == MIXER_ENCODING_IMA_ADPCM) ?
        (int32_t)ADPCM_GetSample((const uint8_t *)(const void *)State->Sound.Samples, Position, &State->Decoder) :
        (int32_t)State->Sound.Samples[Position];
    return true;
}

/* Move Pass and Position on to the next recorded sample; false at the end of a clip that doesn't loop. */
static bool Mixer_Following(const Mixer_ChannelStateTypeDef *State, uint32_t *Pass, uint32_t *Position)
{
    if((*Position + 1U) < State->Sound.SampleCount)
    {
        (*Position)++;
        return true;
    }

    if(!State->Loop)
    {
        return false;
    }

    (*Pass)++;
    *Position = 0U;
    return true;
}

/* Whether a stream has read the sample after Position (always, for other clips and at the end). */
static bool Mixer_HasFollowing(const Mixer_ChannelStateTypeDef *State, uint32_t Pass, uint32_t Position)
{
    return (State->Stream == NULL) || !Mixer_Following(State, &Pass, &Position) || (Mixer_StreamBlock(State, Pass, Position) != NULL);
}

/*
 * The recorded sample after Position: the first when the clip loops,
 * otherwise the last one again.
 */
static bool Mixer_ReadFollowing(Mixer_ChannelStateTypeDef *State, uint32_t Pass, uint32_t Position, int32_t *Sample)
{
    if(!Mixer_Following(State, &Pass, &Position))
    {
        *Sample = State->Current;
        return true;
    }

    return Mixer_ReadClip(State, Pass, Position, Sample);
}

/* Below 24000 Hz: read Current and Next once a stream has both. */
static bool Mixer_Prime(Mixer_ChannelStateTypeDef *State)
{
    if((State->Stream != NULL) &&
       ((Mixer_StreamBlock(State, State->Pass, State->Position) == NULL) || !Mixer_HasFollowing(State, State->Pass, State->Position)))
    {
        return false;
    }

    (void)Mixer_ReadClip(State, State->Pass, State->Position, &State->Current);
    (void)Mixer_ReadFollowing(State, State->Pass, State->Position, &State->Next);
    State->Primed = true;
    return true;
}

/* Starts the clip from its first sample. */
static void Mixer_StartClip(Mixer_ChannelStateTypeDef *State)
{
    const uint32_t Rate = (State->Sound.SampleRate == 0U) ? MIXER_SAMPLE_RATE_HZ : State->Sound.SampleRate;

    State->Step = MIXER_SAMPLE_RATE_HZ / Rate;
    State->Position = 0U;
    State->Phase = 0U;
    State->Pass = 0U;
    State->BlockSamples = ClipStream_BlockSamples(State->Sound.Encoding);
    State->BlockCount = (State->Sound.SampleCount + State->BlockSamples - 1U) / State->BlockSamples;
    State->Primed = false;
    State->Holding = false;

    if(State->Step > 1U)
    {
        (void)Mixer_Prime(State);
    }
}

/* Streams: blocks before the one playing may be refilled. */
static void Mixer_ReleaseBlocks(Mixer_ChannelStateTypeDef *State)
{
    if(State->Active && (State->Stream != NULL))
    {
        const uint32_t Position = (State->Position < State->Sound.SampleCount) ? State->Position : (State->Sound.SampleCount - 1U);

        ClipStream_Release(State->Stream, (State->Pass * State->BlockCount) + (Position / State->BlockSamples));
    }
}

/* A stream that will never read the block it waits for ends the clip. */
static void Mixer_StopIfDead(Mixer_ChannelStateTypeDef *State)
{
    if((State->Stream != NULL) && ClipStream_IsDead(State->Stream))
    {
        Mixer_StopChannel(State);
    }
}

/* Audio context: apply every request posted since the previous buffer. */
static void Mixer_ApplyRequests(void)
{
    uint32_t ReadIndex = Mixer_RequestReadIndex;
    uint32_t WriteIndex = __atomic_load_n(&Mixer_RequestWriteIndex, __ATOMIC_ACQUIRE);

    while(ReadIndex != WriteIndex)
    {
        const Mixer_RequestTypeDef *Request = &Mixer_Requests[ReadIndex & MIXER_QUEUE_MASK];
        Mixer_ChannelStateTypeDef *State = &Mixer_Channels[Request->Channel];

        switch(Request->Kind)
        {
            case MIXER_REQUEST_PLAY_SOUND:
                Mixer_StopChannel(State);
                State->Sound = Request->Data.Clip.Sound;
                State->Stream = Request->Data.Clip.Stream;
                State->Loop = Request->Data.Clip.Loop;
                Mixer_StartClip(State);
                State->Active = true;
                break;

            case MIXER_REQUEST_PLAY_GENERATOR:
                Mixer_StopChannel(State);
                State->Generator = Request->Data.Source.Generator;
                State->Context = Request->Data.Source.Context;
                State->Active = true;
                break;

            case MIXER_REQUEST_PLAY_SYNTH:
                Mixer_StopChannel(State);
                State->Synth = Request->Data.Source.Synth;
                State->Context = Request->Data.Source.Context;
                State->Active = true;

                if(State->Synth->Start != NULL)
                {
                    State->Synth->Start(State->Context);
                }
                break;

            case MIXER_REQUEST_SEND:
                if((State->Synth != NULL) && (State->Synth->Receive != NULL))
                {
                    State->Synth->Receive(Request->Data.Message, Request->MessageSize, State->Context);
                }
                break;

            case MIXER_REQUEST_STOP:
                Mixer_StopChannel(State);
                break;

            case MIXER_REQUEST_STOP_APPLICATION_CHANNELS:
                for(uint32_t Channel = 0U; Channel < MIXER_APPLICATION_CHANNEL_COUNT; Channel++)
                {
                    Mixer_StopChannel(&Mixer_Channels[Channel]);
                }
                break;

            case MIXER_REQUEST_SET_VOLUME:
                State->Volume = Request->Data.Volume;
                break;

            default:
                break;
        }

        ReadIndex++;
    }

    __atomic_store_n(&Mixer_RequestReadIndex, ReadIndex, __ATOMIC_RELEASE);
}

/*
 * Move to the next recorded sample. False when the clip ended (the channel
 * stops) or when a stream has not read the sample after it yet (try again).
 */
static bool Mixer_Advance(Mixer_ChannelStateTypeDef *State)
{
    uint32_t Pass = State->Pass;
    uint32_t Position = State->Position;

    if(!Mixer_Following(State, &Pass, &Position))
    {
        Mixer_StopChannel(State);
        return false;
    }

    if(!Mixer_HasFollowing(State, Pass, Position))
    {
        return false;
    }

    State->Pass = Pass;
    State->Position = Position;

    /* Next was read already, so ADPCM is decoded once per recorded sample. */
    State->Current = State->Next;
    (void)Mixer_ReadFollowing(State, Pass, Position, &State->Next);
    return true;
}

/*
 * Below 24000 Hz: each recorded sample s[i] gives Step mixer samples,
 *     s[i] + ((s[i + 1] - s[i]) * Phase) / Step    for Phase 0 to Step - 1,
 * dividing in whole numbers, rounding towards zero. A stream that falls
 * behind leaves the rest of the block silent and carries on where it was.
 */
static void Mixer_MixSlowSound(Mixer_ChannelStateTypeDef *State, uint32_t SampleCount)
{
    const int32_t Step = (int32_t)State->Step;

    if(!State->Primed && !Mixer_Prime(State))
    {
        Mixer_StopIfDead(State);
        return;
    }

    for(uint32_t Index = 0U; Index < SampleCount; Index++)
    {
        if(State->Holding)
        {
            if(!Mixer_Advance(State))
            {
                if(State->Active)
                {
                    Mixer_StopIfDead(State);
                }

                break;
            }

            State->Holding = false;
        }

        const int32_t Sample = State->Current + (((State->Next - State->Current) * (int32_t)State->Phase) / Step);

        Mixer_MixBuffer[Index] += (Sample * (int32_t)State->Volume) / (int32_t)MIXER_VOLUME_MAX;

        if(++State->Phase < State->Step)
        {
            continue;
        }

        State->Phase = 0U;

        if(!Mixer_Advance(State))
        {
            if(!State->Active)
            {
                return;
            }

            State->Holding = true;
        }
    }

    Mixer_ReleaseBlocks(State);
}

/* Add up to SampleCount samples of a sound clip to the mix. */
static void Mixer_MixSound(Mixer_ChannelStateTypeDef *State, uint32_t SampleCount)
{
    uint32_t Index = 0U;

    /* A stream whose file failed a check, or whose game closed, stops at once. */
    Mixer_StopIfDead(State);

    if(!State->Active)
    {
        return;
    }

    if(State->Step > 1U)
    {
        Mixer_MixSlowSound(State, SampleCount);
        return;
    }

    while(Index < SampleCount)
    {
        int32_t Sample;

        if(State->Position >= State->Sound.SampleCount)
        {
            if(!State->Loop || (State->Sound.SampleCount == 0U))
            {
                Mixer_StopChannel(State);
                return;
            }

            State->Position = 0U;
            State->Pass++;
        }

        if(!Mixer_ReadClip(State, State->Pass, State->Position, &Sample))
        {
            Mixer_StopIfDead(State);
            break;
        }

        Mixer_MixBuffer[Index] += (Sample * (int32_t)State->Volume) / (int32_t)MIXER_VOLUME_MAX;
        State->Position++;
        Index++;
    }

    Mixer_ReleaseBlocks(State);
}

/* Add SampleCount generated samples to the mix. */
static void Mixer_MixGenerator(Mixer_ChannelStateTypeDef *State, uint32_t SampleCount)
{
    State->Generator(Mixer_GeneratorBuffer, SampleCount, State->Context);

    for(uint32_t Index = 0U; Index < SampleCount; Index++)
    {
        Mixer_MixBuffer[Index] += ((int32_t)Mixer_GeneratorBuffer[Index] * (int32_t)State->Volume) / (int32_t)MIXER_VOLUME_MAX;
    }
}

/* Add SampleCount synth samples to the mix, clipped to full scale. */
static void Mixer_MixSynth(Mixer_ChannelStateTypeDef *State, uint32_t SampleCount)
{
    State->Synth->Render(Mixer_SynthBuffer, SampleCount, State->Context);

    for(uint32_t Index = 0U; Index < SampleCount; Index++)
    {
        float Value = Mixer_SynthBuffer[Index];
        int32_t Sample;

        if(Value > 1.0f)
        {
            Value = 1.0f;
        }
        else if(Value < -1.0f)
        {
            Value = -1.0f;
        }

        Sample = (int32_t)(Audio_SampleTypeDef)(Value * MIXER_SYNTH_FULL_SCALE);
        Mixer_MixBuffer[Index] += (Sample * (int32_t)State->Volume) / (int32_t)MIXER_VOLUME_MAX;
    }
}

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

void Mixer_Init(void)
{
    for(uint32_t Channel = 0U; Channel < MIXER_CHANNEL_COUNT; Channel++)
    {
        Mixer_StopChannel(&Mixer_Channels[Channel]);
        Mixer_Channels[Channel].Volume = MIXER_VOLUME_MAX;
        Mixer_ChannelPlaying[Channel] = false;
    }

    Mixer_RequestWriteIndex = 0U;
    Mixer_RequestReadIndex = 0U;
}

bool Mixer_SetMasterVolume(uint16_t Volume)
{
    if(Volume > MIXER_VOLUME_MAX)
    {
        return false;
    }

    __atomic_store_n(&Mixer_MasterVolume, (uint32_t)Volume, __ATOMIC_RELAXED);

    return true;
}

bool Mixer_PlaySound(Mixer_ChannelTypeDef Channel, const Mixer_SoundTypeDef *Sound, bool Loop)
{
    Mixer_RequestTypeDef Request = { 0 };

    /* A streamed sample (clip_stream.h) has no Samples: its blocks come from the drive. */
    if(!Mixer_IsChannelValid(Channel) || (Sound == NULL) || ((Sound->Samples == NULL) && !ClipStream_IsClip(Sound)) || (Sound->SampleCount == 0U) ||
       (Sound->Encoding > MIXER_ENCODING_IMA_ADPCM) ||
       ((Sound->SampleRate != 0U) && (Sound->SampleRate != MIXER_CLIP_RATE_24000_HZ) &&
        (Sound->SampleRate != MIXER_CLIP_RATE_12000_HZ) && (Sound->SampleRate != MIXER_CLIP_RATE_8000_HZ)))
    {
        return false;
    }

    Request.Kind = MIXER_REQUEST_PLAY_SOUND;
    Request.Channel = Channel;
    Request.Data.Clip.Sound = *Sound;
    Request.Data.Clip.Loop = Loop;

    if(Sound->Samples == NULL)
    {
        Request.Data.Clip.Stream = ClipStream_Start(Sound, Loop);

        if(Request.Data.Clip.Stream == NULL)
        {
            return false;
        }
    }

    if(!Mixer_PostRequest(&Request))
    {
        ClipStream_Cancel(Request.Data.Clip.Stream);
        return false;
    }

    return true;
}

bool Mixer_PlayGenerator(Mixer_ChannelTypeDef Channel, Mixer_GeneratorTypeDef Generator, void *Context)
{
    Mixer_RequestTypeDef Request = { 0 };

    if(!Mixer_IsChannelValid(Channel) || (Generator == NULL))
    {
        return false;
    }

    Request.Kind = MIXER_REQUEST_PLAY_GENERATOR;
    Request.Channel = Channel;
    Request.Data.Source.Generator = Generator;
    Request.Data.Source.Context = Context;

    return Mixer_PostRequest(&Request);
}

bool Mixer_PlaySynth(Mixer_ChannelTypeDef Channel, const Mixer_SynthTypeDef *Synth, void *Context)
{
    Mixer_RequestTypeDef Request = { 0 };

    if(!Mixer_IsChannelValid(Channel) || (Synth == NULL) || (Synth->Render == NULL))
    {
        return false;
    }

    Request.Kind = MIXER_REQUEST_PLAY_SYNTH;
    Request.Channel = Channel;
    Request.Data.Source.Synth = Synth;
    Request.Data.Source.Context = Context;

    return Mixer_PostRequest(&Request);
}

bool Mixer_Send(Mixer_ChannelTypeDef Channel, const void *Message, uint32_t Size)
{
    Mixer_RequestTypeDef Request = { 0 };

    if(!Mixer_IsChannelValid(Channel) || (Message == NULL) || (Size == 0U) || (Size > MIXER_MESSAGE_SIZE))
    {
        return false;
    }

    Request.Kind = MIXER_REQUEST_SEND;
    Request.Channel = Channel;
    Request.MessageSize = (uint8_t)Size;
    (void)memcpy(Request.Data.Message, Message, Size);

    return Mixer_PostRequest(&Request);
}

bool Mixer_Stop(Mixer_ChannelTypeDef Channel)
{
    Mixer_RequestTypeDef Request = { 0 };

    if(!Mixer_IsChannelValid(Channel))
    {
        return false;
    }

    Request.Kind = MIXER_REQUEST_STOP;
    Request.Channel = Channel;

    return Mixer_PostRequest(&Request);
}

bool Mixer_StopApplicationChannels(void)
{
    Mixer_RequestTypeDef Request = { 0 };

    Request.Kind = MIXER_REQUEST_STOP_APPLICATION_CHANNELS;

    return Mixer_PostRequest(&Request);
}

bool Mixer_SetVolume(Mixer_ChannelTypeDef Channel, uint16_t Volume)
{
    Mixer_RequestTypeDef Request = { 0 };

    if(!Mixer_IsChannelValid(Channel))
    {
        return false;
    }

    Request.Kind = MIXER_REQUEST_SET_VOLUME;
    Request.Channel = Channel;
    Request.Data.Volume = (Volume > MIXER_VOLUME_MAX) ? (uint16_t)MIXER_VOLUME_MAX : Volume;

    return Mixer_PostRequest(&Request);
}

bool Mixer_IsPlaying(Mixer_ChannelTypeDef Channel)
{
    if(!Mixer_IsChannelValid(Channel))
    {
        return false;
    }

    return __atomic_load_n(&Mixer_ChannelPlaying[Channel], __ATOMIC_RELAXED);
}

void Mixer_FillAudioBuffer(Audio_SampleTypeDef *Samples, uint32_t FrameCount, void *Context)
{
    uint32_t Offset = 0U;

    (void)Context;

    if(Samples == NULL)
    {
        return;
    }

    const uint32_t MasterVolume = __atomic_load_n(&Mixer_MasterVolume, __ATOMIC_RELAXED);

    Mixer_ApplyRequests();

    while(Offset < FrameCount)
    {
        uint32_t BlockSamples = FrameCount - Offset;

        if(BlockSamples > MIXER_BLOCK_SAMPLES)
        {
            BlockSamples = MIXER_BLOCK_SAMPLES;
        }

        for(uint32_t Index = 0U; Index < BlockSamples; Index++)
        {
            Mixer_MixBuffer[Index] = 0;
        }

        for(uint32_t Channel = 0U; Channel < MIXER_CHANNEL_COUNT; Channel++)
        {
            Mixer_ChannelStateTypeDef *State = &Mixer_Channels[Channel];

            if(!State->Active)
            {
                continue;
            }

            if(State->Synth != NULL)
            {
                Mixer_MixSynth(State, BlockSamples);
            }
            else if(State->Generator != NULL)
            {
                Mixer_MixGenerator(State, BlockSamples);
            }
            else
            {
                Mixer_MixSound(State, BlockSamples);
            }
        }

        /* Apply the master volume, then saturate so overlapping loud sources clip instead of wrapping. */
        for(uint32_t Index = 0U; Index < BlockSamples; Index++)
        {
            int32_t Sample = (int32_t)(((int64_t)Mixer_MixBuffer[Index] * (int64_t)MasterVolume) / (int64_t)MIXER_VOLUME_MAX);

            if(Sample > MIXER_SAMPLE_MAXIMUM)
            {
                Sample = MIXER_SAMPLE_MAXIMUM;
            }
            else if(Sample < MIXER_SAMPLE_MINIMUM)
            {
                Sample = MIXER_SAMPLE_MINIMUM;
            }

            Samples[Offset + Index] = (Audio_SampleTypeDef)Sample;
        }

        Offset += BlockSamples;
    }

    for(uint32_t Channel = 0U; Channel < MIXER_CHANNEL_COUNT; Channel++)
    {
        __atomic_store_n(&Mixer_ChannelPlaying[Channel], Mixer_Channels[Channel].Active, __ATOMIC_RELAXED);
    }
}
