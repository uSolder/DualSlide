/* Differential test: the firmware's asset readers against dsformat.py, with guard pages behind every buffer. */
#include "asset_file.h"
#include "adpcm.h"
#include "render.h"
static uint8_t Screen[800 * 480];
static Render_TargetTypeDef Target = { Screen, 480, 800, 480 };
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Size bytes ending exactly at a no-access page (rounded so the start is 4-aligned). */
static uint8_t *Guarded(uint32_t Size)
{
    const uint32_t Page = 4096, Rounded = (Size + 3U) & ~3U, Pages = (Rounded + Page - 1U) / Page + 1U;
    uint8_t *Base = VirtualAlloc(NULL, (Pages + 1U) * Page, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if(Base == NULL) { printf("out of memory\n"); exit(2); }
    DWORD Old;
    VirtualProtect(Base + Pages * Page, Page, PAGE_NOACCESS, &Old);
    return Base + Pages * Page - Rounded;
}
static void Release(uint8_t *Pointer)
{
    MEMORY_BASIC_INFORMATION Info;
    VirtualQuery(Pointer, &Info, sizeof(Info));
    if(!VirtualFree(Info.AllocationBase, 0, MEM_RELEASE)) { printf("release failed\n"); exit(2); }
}

int main(void)
{
    FILE *File = fopen("vectors.bin", "rb");
    uint32_t Head[4], Count = 0, Mismatch = 0, Accepted = 0, Refused = 0;

    while(fread(Head, 4, 4, File) == 4)
    {
        uint8_t *Asset = malloc(Head[2]), *Want = malloc(Head[3] + 1U);
        fread(Asset, 1, Head[2], File);
        fread(Want, 1, Head[3], File);
        Count++;

        AssetFile_SummaryTypeDef Summary;
        bool Ok = AssetFile_ReadSummary(Asset, Head[2], &Summary) == ASSET_FILE_OK;
        uint32_t Size = Ok ? Summary.Header.DataSize : 0U;
        uint8_t *Data = Guarded(Size ? Size : 1U);
        uint8_t *Got = NULL;
        uint32_t GotSize = 0;

        if(Ok)
        {
            memcpy(Data, Asset + Summary.Header.DataOffset, Size);
            Ok = AssetFile_CheckData(Summary.Header.Type, Summary.Header.TypeVersion, Data, Size);
        }

        if(Ok && (Head[0] == 1U))
        {
            AssetFile_SpriteTypeDef Header;
            Ok = AssetFile_ReadSpriteHeader(Data, Size, &Header);
            if(Ok)
            {
                /* As AssetLibrary MakeObject(), then every frame drawn at (0, 0) through the guarded data. */
                Render_SpriteTypeDef Sprite = { Header.Width, Header.Height, Header.FrameCount, Header.BitsPerPixel, Header.TransparentSlot,
                                                (uint16_t)((((uint32_t)Header.Width * Header.BitsPerPixel) + 7U) / 8U), 0U, &Data[Header.PixelsOffset], {0} };
                memcpy(Sprite.Colours, Header.Table, sizeof(Sprite.Colours));
                GotSize = (uint32_t)Header.Width * Header.Height * Header.FrameCount;
                Got = malloc(GotSize);
                for(uint32_t Frame = 0; Frame < Header.FrameCount; Frame++)
                {
                    for(uint32_t X = 0; X < Header.Width; X++) for(uint32_t Y = 0; Y < Header.Height; Y++) Screen[X * 480U + 479U - Y] = 0xEE;
                    Render_DrawSprite(&Target, &Sprite, (uint16_t)Frame, 0, 0, 1, 0);
                    for(uint32_t Y = 0; Y < Header.Height; Y++) for(uint32_t X = 0; X < Header.Width; X++)
                        Got[(Frame * Header.Height + Y) * Header.Width + X] = Screen[X * 480U + 479U - Y];
                }
            }
        }
        else if(Ok && (Head[0] == 2U))
        {
            AssetFile_SampleTypeDef Sample;
            memcpy(&Sample, Data, sizeof(Sample));
            if(Summary.Header.TypeVersion == 1U) { Sample.Encoding = 0; }
            GotSize = 4U + Sample.SampleCount * 2U;
            Got = malloc(GotSize);
            memcpy(Got, &Sample.SampleRate, 4);
            ADPCM_StateTypeDef State = { 0 };
            for(uint32_t Index = 0; Index < Sample.SampleCount; Index++)
            {
                int16_t Value = (Sample.Encoding == 1U) ? ADPCM_GetSample(Data + Sample.SamplesOffset, Index, &State)
                                                        : ((const int16_t *)(const void *)(Data + Sample.SamplesOffset))[Index];
                memcpy(Got + 4U + Index * 2U, &Value, 2);
            }
        }

        if(Ok != (Head[1] == 1U) || (Ok && ((GotSize != Head[3]) || memcmp(Got, Want, GotSize) != 0)))
        {
            if(Mismatch < 10) printf("vector %u: firmware %s, reference %s (kind %u, sizes %u/%u)\n", Count - 1U,
                                     Ok ? "accepts" : "refuses", Head[1] ? "accepts" : "refuses", Head[0], GotSize, Head[3]);
            Mismatch++;
        }
        Ok ? Accepted++ : Refused++;
        Release(Data);
        free(Got);
        free(Asset); free(Want);
    }
    printf("%u vectors: %u accepted, %u refused, %u disagree with dsformat.py\n", Count, Accepted, Refused, Mismatch);
    return Mismatch != 0;
}
