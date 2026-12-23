#include "mixer.h"
#include <stdio.h>
#include <string.h>
typedef struct { const char *Name; const uint32_t *Data; uint32_t Count; uint16_t Encoding; uint16_t Rate;
                 const int32_t *Once; uint32_t OnceCount; const int32_t *Looped; uint32_t LoopedCount; } Case;
#include "cases.h"
static int Run(const Case *C, bool Loop, const int32_t *Want, uint32_t WantCount, uint32_t Chunk)
{
    Mixer_SoundTypeDef Sound = { (const Audio_SampleTypeDef *)(const void *)C->Data, C->Count, C->Encoding, C->Rate };
    Audio_SampleTypeDef Out[64];
    uint32_t Got = 0, Bad = 0;
    Mixer_Init();
    if(!Mixer_PlaySound(0, &Sound, Loop)) { printf("%s refused\n", C->Name); return 1; }
    while(Got < WantCount) {
        uint32_t N = (WantCount - Got < Chunk) ? WantCount - Got : Chunk;
        Mixer_FillAudioBuffer(Out, N, NULL);
        for(uint32_t i = 0; i < N; i++, Got++) if(Out[i] != Want[Got]) { if(!Bad) printf("  %s loop=%d chunk=%u: at %u got %d want %d\n", C->Name, Loop, Chunk, Got, Out[i], Want[Got]); Bad++; }
    }
    /* Unlooped: silent after, and the channel stopped. */
    if(!Loop) { Mixer_FillAudioBuffer(Out, 8, NULL); for(int i = 0; i < 8; i++) if(Out[i]) Bad++; if(Mixer_IsPlaying(0)) Bad++; }
    return Bad != 0;
}
int main(void)
{
    int Failed = 0;
    for(uint32_t c = 0; c < sizeof(Cases)/sizeof(Cases[0]); c++)
        for(uint32_t Chunk = 1; Chunk <= 7; Chunk += 3) {
            const Case *C = &Cases[c];
            /* Unlooped expectations end with silence once the clip stops. */
            Failed += Run(C, false, C->Once, C->OnceCount, Chunk);
            Failed += Run(C, true, C->Looped, C->LoopedCount, Chunk);
        }
    /* Rates other than the three are refused. */
    int16_t One[1] = { 0 };
    uint16_t Rates[] = { 1, 6000, 16000, 22050, 23999, 44100, 48000 };
    Mixer_Init();
    for(uint32_t i = 0; i < sizeof(Rates)/2; i++) { Mixer_SoundTypeDef S = { One, 1, 0, Rates[i] }; if(Mixer_PlaySound(0, &S, false)) { printf("rate %u accepted\n", Rates[i]); Failed++; } }
    printf(Failed ? "MIXER TESTS FAILED: %d\n" : "all mixer tests passed\n", Failed);
    return Failed != 0;
}
