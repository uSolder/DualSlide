/*
 * Speaker protection in system/audio.c.
 *
 * Signals go through the new output chain and through a copy of the 1.2.1
 * chain. Cone movement is measured on the output with 165 speaker models,
 * made separately from the firmware's single model: the datasheet's
 * resonance (600 Hz free air, 900 Hz in 1 cc) at -20, -10, 0, +10 and +20%,
 * a 1 cc Q of 1.1, 1.45 and 1.8, and 11 sealed spaces from 1 cc out to free
 * air. Each is a fraction of the movement that speaker makes in its buzz and
 * rattle test (3.46 V peak, 300 Hz to 3.4 kHz, 1 cc).
 *
 *     test_audio                         run the checks
 *     test_audio in.raw old.wav new.wav  play 24 kHz mono PCM16 through both
 */
#include "audio.h"
#include "audio_stream.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define RATE        24000U
#define BLOCK       256U
#define DELAY       (55U + 47U)            /* Split filter centre + look-ahead */
#define CODE_FULL   (258.0 * 16.0)          /* Output code for the 3.3 V peak limit */
#define VOLTS_FULL  3.3
#define LIMIT       0.8                     /* AUDIO_EXCURSION_LIMIT */
#define PI          3.14159265358979

/* ------------------------------------------------------------------ stream */

static AudioStream_ConfigTypeDef Stream;
bool AudioStream_Init(const AudioStream_ConfigTypeDef *Config) { Stream = *Config; return true; }
bool AudioStream_Start(void) { return true; }
void AudioStream_Stop(void) { }
bool AudioStream_IsRunning(void) { return false; }

static const int16_t *Source;
static uint32_t SourceLength, SourcePosition;

static void Feed(Audio_SampleTypeDef *Samples, uint32_t Count, void *Context)
{
    (void)Context;
    for(uint32_t i = 0; i < Count; i++)
        Samples[i] = (SourcePosition < SourceLength) ? Source[SourcePosition++] : 0;
}

/* The new chain, with its delay removed: Out[i] is the output for In[i]. */
static void RunNew(const int16_t *In, uint32_t Count, int16_t *Out)
{
    Audio_ConfigTypeDef Config = { RATE, 1U, Feed, NULL };
    uint32_t Total = Count + DELAY, Done = 0;
    int16_t Block[BLOCK];

    Source = In; SourceLength = Count; SourcePosition = 0;
    if(!Audio_Init(&Config)) { printf("Audio_Init failed\n"); exit(1); }
    while(Done < Total)
    {
        Stream.FillCallback(Block, BLOCK, Stream.CallbackContext);
        for(uint32_t i = 0; i < BLOCK && Done < Total; i++, Done++)
            if(Done >= DELAY) Out[Done - DELAY] = Block[i];
    }
}

/* ------------------------------------------------------- the 1.2.1 chain */

static float OldClip(float Sample)
{
    float Magnitude = fabsf(Sample), Clipped;
    if(Magnitude <= 0.7f) return Sample;
    Clipped = 0.7f + (0.3f * tanhf((Magnitude - 0.7f) / 0.3f));
    return (Sample < 0.0f) ? -Clipped : Clipped;
}

static void RunOld(const int16_t *In, uint32_t Count, int16_t *Out)
{
    float Average = 0.0f, Limiter = 1.0f, FullPower = (3.3f * 3.3f) / 6.0f;
    for(uint32_t Start = 0; Start < Count; Start += BLOCK)
    {
        float Gain = 4.0f * Limiter * (1.0f / 32768.0f), Sum = 0.0f, Target = 1.0f, Seconds = (float)BLOCK / RATE;
        for(uint32_t i = 0; i < BLOCK; i++)
        {
            float Output = OldClip((float)((Start + i < Count) ? In[Start + i] : 0) * Gain);
            Sum += Output * Output;
            if(Start + i < Count) Out[Start + i] = (int16_t)(Output * (float)CODE_FULL);
        }
        Average += ((Sum / BLOCK) * FullPower - Average) * (Seconds / 0.2f);
        if(Average > 1.0f) Target = Limiter * sqrtf(1.0f / Average);
        Limiter += (Target - Limiter) * (Seconds / ((Target < Limiter) ? 0.05f : 1.0f));
        if(Limiter > 1.0f) Limiter = 1.0f;
    }
}

/* ----------------------------------------------------------- cone models */

typedef struct { double B0, B1, B2, A1, A2, Reference; double Resonance, Q, Box; } ConeCase;
#define CASES 165
static ConeCase Cases[CASES];

static double Analogue(double F, double F0, double Q, double Dc)
{
    double R = F / F0, Re = 1.0 - R * R, Im = R / Q;
    return Dc / sqrt(Re * Re + Im * Im);
}

/* Bilinear, prewarped at resonance: independent of the firmware's model. */
static void MakeCases(void)
{
    const double Tolerance[] = { 0.8, 0.9, 1.0, 1.1, 1.2 }, Q1cc[] = { 1.1, 1.45, 1.8 };
    const double Stiffness1cc = (900.0 / 600.0) * (900.0 / 600.0);   /* Free-air stiffness 1 */
    int N = 0;
    for(int t = 0; t < 5; t++)
        for(int q = 0; q < 3; q++)
        {
            double F1 = 900.0 * Tolerance[t], Peak = 0.0;
            for(double F = 300.0; F <= 3400.0; F += 1.0)
            {
                double H = Analogue(F, F1, Q1cc[q], 1.0);
                Peak = (H > Peak) ? H : Peak;
            }
            for(int b = 0; b <= 10; b++)
            {
                double K = 1.0 + (Stiffness1cc - 1.0) * (double)b / 10.0;   /* b 0: free air, 10: 1 cc */
                double F0 = 600.0 * Tolerance[t] * sqrt(K), Qc = Q1cc[q] * sqrt(K / Stiffness1cc), Dc = Stiffness1cc / K;
                double W = tan(PI * F0 / RATE), Norm = 1.0 / (1.0 + W / Qc + W * W);
                ConeCase *C = &Cases[N++];
                C->B0 = W * W * Norm * Dc; C->B1 = 2.0 * C->B0; C->B2 = C->B0;
                C->A1 = 2.0 * (W * W - 1.0) * Norm; C->A2 = (1.0 - W / Qc + W * W) * Norm;
                C->Reference = 2.45 * sqrt(2.0) * Peak;
                C->Resonance = F0; C->Q = Qc; C->Box = (b == 0) ? 0.0 : 1.0 / ((K - 1.0) / (Stiffness1cc - 1.0));
            }
        }
}

/* Largest movement, as a fraction of each case's tested movement, over all cases. */
static double Excursion(const int16_t *Out, uint32_t Count, int *Worst)
{
    double Max = 0.0;
    for(int c = 0; c < CASES; c++)
    {
        const ConeCase *C = &Cases[c];
        double X1 = 0, X2 = 0, Y1 = 0, Y2 = 0;
        for(uint32_t i = 0; i < Count; i++)
        {
            double X = (double)Out[i] / CODE_FULL * VOLTS_FULL;
            double Y = C->B0 * X + C->B1 * X1 + C->B2 * X2 - C->A1 * Y1 - C->A2 * Y2;
            X2 = X1; X1 = X; Y2 = Y1; Y1 = Y;
            if(fabs(Y) / C->Reference > Max) { Max = fabs(Y) / C->Reference; *Worst = c; }
        }
    }
    return Max;
}

/* --------------------------------------------------------------- signals */

static uint32_t Random = 12345U;
static double Noise(void) { Random = Random * 1664525U + 1013904223U; return ((double)(Random >> 8) / 8388608.0) - 1.0; }
static int16_t Pcm(double V) { V *= 32767.0; return (int16_t)(V > 32767 ? 32767 : (V < -32768 ? -32768 : V)); }

static uint32_t Sine(int16_t *S, double Hz, double Level, double Seconds)
{
    uint32_t N = (uint32_t)(Seconds * RATE);
    for(uint32_t i = 0; i < N; i++) S[i] = Pcm(Level * sin(2 * PI * Hz * i / RATE));
    return N;
}

static uint32_t Square(int16_t *S, double Hz, double Level, double Seconds)
{
    uint32_t N = (uint32_t)(Seconds * RATE);
    for(uint32_t i = 0; i < N; i++) S[i] = Pcm(Level * ((fmod(Hz * i / RATE, 1.0) < 0.5) ? 1.0 : -1.0));
    return N;
}

/* A game-style explosion: a pitch-dropping thump, a noisy roar and a crack. */
static uint32_t Boom(int16_t *S, double Level)
{
    uint32_t N = 2 * RATE; double Phase = 0, Low = 0;
    for(uint32_t i = 0; i < N; i++)
    {
        double T = (double)i / RATE, Hz = 40.0 + 160.0 * exp(-T / 0.15);
        Phase += 2 * PI * Hz / RATE;
        Low += 0.08 * (Noise() - Low);
        S[i] = Pcm(Level * (0.9 * sin(Phase) * exp(-T / 0.5) + 2.5 * Low * exp(-T / 0.8) + 0.5 * Noise() * exp(-T / 0.03)));
    }
    return N;
}

/* ------------------------------------------------------------------- main */

static int Failures;
static void Check(int Ok, const char *What) { if(!Ok) { Failures++; printf("  FAIL: %s\n", What); } }

static double Rms(const int16_t *S, uint32_t From, uint32_t To)
{
    double Sum = 0; for(uint32_t i = From; i < To; i++) Sum += (double)S[i] * S[i];
    return sqrt(Sum / (To - From));
}

static void WriteWav(const char *Path, const int16_t *S, uint32_t N)
{
    FILE *F = fopen(Path, "wb"); uint32_t Bytes = N * 2, V; uint16_t H;
    fwrite("RIFF", 1, 4, F); V = 36 + Bytes; fwrite(&V, 4, 1, F); fwrite("WAVEfmt ", 1, 8, F);
    V = 16; fwrite(&V, 4, 1, F); H = 1; fwrite(&H, 2, 1, F); fwrite(&H, 2, 1, F); V = RATE; fwrite(&V, 4, 1, F);
    V = RATE * 2; fwrite(&V, 4, 1, F); H = 2; fwrite(&H, 2, 1, F); H = 16; fwrite(&H, 2, 1, F);
    fwrite("data", 1, 4, F); fwrite(&Bytes, 4, 1, F);
    for(uint32_t i = 0; i < N; i++) { int16_t X = (int16_t)lrint((double)S[i] * 32767.0 / CODE_FULL); fwrite(&X, 2, 1, F); }
    fclose(F);
}

int main(int argc, char **argv)
{
    static int16_t In[RATE * 8], Old[RATE * 8], New[RATE * 8];
    double WorstNew = 0, WorstOld = 0, NewSeconds = 0, OldSeconds = 0;
    uint32_t N;
    int Case;

    MakeCases();

    if(argc == 4)
    {
        FILE *F = fopen(argv[1], "rb");
        if(F == NULL) { printf("no %s\n", argv[1]); return 1; }
        N = (uint32_t)fread(In, 2, RATE * 8, F); fclose(F);
        RunOld(In, N, Old); RunNew(In, N, New);
        WriteWav(argv[2], Old, N); WriteWav(argv[3], New, N);
        double A = Excursion(Old, N, &Case), B = Excursion(New, N, &Case);
        printf("%s: worst movement %.2f before, %.2f after (of tested)\n", argv[1], A, B);
        return 0;
    }

    /* 1. Movement stays within the limit for every signal and speaker case. */
    printf("movement as a fraction of the tested movement, worst of %d speaker cases\n", CASES);
    printf("  %-34s %7s %7s   worst case (resonance, Q, space)\n", "signal", "1.2.1", "new");
    for(int s = 0; s < 40; s++)
    {
        char Name[64]; N = 0;
        static const double SquareHz[] = { 50, 100, 150, 200, 300, 400, 500, 600, 700, 800, 1000, 1200 };
        static const double SineHz[] = { 100, 300, 450, 600, 800, 1000, 1300 };
        if(s < 12) { N = Square(In, SquareHz[s], 1.0, 0.6); sprintf(Name, "square %g Hz full", SquareHz[s]); }
        else if(s < 19) { N = Sine(In, SineHz[s - 12], 1.0, 0.6); sprintf(Name, "sine %g Hz full", SineHz[s - 12]); }
        else if(s == 19) { double P = 0; N = 6 * RATE; for(uint32_t i = 0; i < N; i++) { P += 2 * PI * 20.0 * pow(300.0, (double)i / N) / RATE; In[i] = Pcm(sin(P)); } sprintf(Name, "sweep 20 Hz-6 kHz full"); }
        else if(s == 20) { N = 3 * RATE; for(uint32_t i = 0; i < N; i++) In[i] = Pcm(Noise()); sprintf(Name, "white noise full"); }
        else if(s == 21) { double L = 0; N = 3 * RATE; for(uint32_t i = 0; i < N; i++) { L += 0.05 * (Noise() - L); In[i] = Pcm(8 * L); } sprintf(Name, "low noise, clipped"); }
        else if(s == 22) { N = Boom(In, 1.0); sprintf(Name, "explosion full"); }
        else if(s == 23) { N = Boom(In, 0.3); sprintf(Name, "explosion 0.3"); }
        else if(s == 24) { N = RATE; for(uint32_t i = 0; i < N; i++) In[i] = Pcm((i % 2400 == 0) ? 1.0 : 0.0); sprintf(Name, "clicks"); }
        else if(s == 25) { N = RATE; for(uint32_t i = 0; i < N; i++) In[i] = Pcm((i % 4800) < 2400 ? 1.0 : -1.0); sprintf(Name, "steps 5 Hz"); }
        else if(s == 26) { N = 2 * RATE; for(uint32_t i = 0; i < N; i++) In[i] = Pcm(0.6 * ((fmod(100.0 * i / RATE, 1) < .5) ? 1 : -1) + 0.4 * sin(2 * PI * 3000.0 * i / RATE)); sprintf(Name, "100 Hz square + 3 kHz"); }
        else if(s == 27) { N = 2 * RATE; for(uint32_t i = 0; i < N; i++) In[i] = Pcm(((i / 1200) % 2) ? sin(2 * PI * 500.0 * i / RATE) : 0); sprintf(Name, "500 Hz bursts"); }
        else if(s < 40)
        {
            /* Worst input for a case: the sign of its time-reversed impulse response, repeated. */
            static const int Pick[] = { 0, 10, 22, 54, 66, 76, 98, 110, 120, 142, 154, 164 };
            const ConeCase *C = &Cases[Pick[s - 28]];
            double H[400], X1 = 0, X2 = 0, Y1 = 0, Y2 = 0;
            for(int k = 0; k < 400; k++) { double X = (k == 0), Y = C->B0 * X + C->B1 * X1 + C->B2 * X2 - C->A1 * Y1 - C->A2 * Y2; X2 = X1; X1 = X; Y2 = Y1; Y1 = Y; H[k] = Y; }
            N = 2 * RATE; for(uint32_t i = 0; i < N; i++) In[i] = Pcm((H[399 - (i % 400)] >= 0) ? 1.0 : -1.0);
            sprintf(Name, "worst for %.0f Hz Q%.2f", C->Resonance, C->Q);
        }
        clock_t T0 = clock(); RunOld(In, N, Old); clock_t T1 = clock(); RunNew(In, N, New); clock_t T2 = clock();
        OldSeconds += (double)(T1 - T0); NewSeconds += (double)(T2 - T1);
        int OldCase = 0; double A = Excursion(Old, N, &OldCase), B = Excursion(New, N, &Case);
        printf("  %-34s %7.2f %7.2f   %.0f Hz, Q %.2f, %s%.1f cc\n", Name, A, B, Cases[Case].Resonance, Cases[Case].Q,
               Cases[Case].Box == 0 ? "free air " : "", Cases[Case].Box);
        WorstOld = (A > WorstOld) ? A : WorstOld; WorstNew = (B > WorstNew) ? B : WorstNew;
    }
    printf("  worst: 1.2.1 %.2f, new %.2f (limit %.2f)\n", WorstOld, WorstNew, LIMIT);
    Check(WorstNew <= LIMIT * 1.05, "movement within 5% of AUDIO_EXCURSION_LIMIT");
    Check(WorstNew < 1.0, "movement below the tested movement");

    /* 2. Sounds above the low band are as loud as before. */
    printf("loudness above 1.5 kHz, new against 1.2.1\n");
    double WorstDb = 0;
    for(double Hz = 1500; Hz <= 8000; Hz *= 1.25)
        for(double Level = 0.02; Level <= 1.0; Level *= 3)
        {
            N = Sine(In, Hz, Level, 0.5); RunOld(In, N, Old); RunNew(In, N, New);
            double Db = 20 * log10(Rms(New, RATE / 10, N) / Rms(Old, RATE / 10, N));
            WorstDb = (fabs(Db) > fabs(WorstDb)) ? Db : WorstDb;
        }
    printf("  largest change %.3f dB\n", WorstDb);
    Check(fabs(WorstDb) < 0.1, "sounds above 1.5 kHz within 0.1 dB of 1.2.1");

    /* 3. Quiet low sounds are left alone apart from the bass cut. */
    printf("quiet tones (level 0.05) through the bass cut, new against 1.2.1\n");
    for(double Hz = 100; Hz <= 1200; Hz *= 2)
    {
        N = Sine(In, Hz, 0.05, 0.5); RunOld(In, N, Old); RunNew(In, N, New);
        double Db = 20 * log10(Rms(New, RATE / 10, N) / Rms(Old, RATE / 10, N));
        double Cut = 10 * log10(1.0 / (1.0 + pow(250.0 / Hz, 4)));
        printf("  %5.0f Hz  %+6.2f dB  (bass cut alone %+6.2f dB)\n", Hz, Db, Cut);
        Check(fabs(Db - Cut) < 0.1, "quiet tone changed only by the bass cut");
    }

    /* 4. Silence stays silent. */
    memset(In, 0, RATE * 2); RunNew(In, RATE, New);
    int Silent = 1; for(uint32_t i = 0; i < RATE; i++) Silent &= (New[i] == 0);
    Check(Silent, "silence in, silence out");

    printf("PC time for the output chain: new %.1fx 1.2.1\n", NewSeconds / (OldSeconds > 0 ? OldSeconds : 1));
    printf(Failures ? "%d FAILED\n" : "audio: all passed\n", Failures);
    return Failures ? 1 : 0;
}
