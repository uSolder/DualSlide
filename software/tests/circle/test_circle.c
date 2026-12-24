/*
 * Render_FillCircle (one memset per column) against the 1.2.0 code (one span per row),
 * kept here as the reference: every pixel of the frame must match, also clipped, off the
 * screen, with a wider stride and at every radius up to 65,535. Then counts memset calls
 * and times both for a frame full of circles.
 */
#include "render.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#undef memset   /* count.h is forced into every file; this one does the real work */

static unsigned long long Calls, Bytes;

void *CountMemset(void *Destination, int Value, size_t Size)
{
    Calls++; Bytes += Size;
    return memset(Destination, Value, Size);
}

/* ---- The 1.2.0 code, unchanged apart from its names ---- */

static int FixWrap;   /* 1: clamp to just off the screen, so no row's width wraps (the corrected reference) */

static void OldSpan(Render_TargetTypeDef *Target, int32_t Left, int32_t Right, int32_t Y, Render_ColourIndexTypeDef Colour)
{
    Render_RectTypeDef Rect;

    if(FixWrap) { Left = (Left < -1) ? -1 : Left; Right = (Right > 800) ? 800 : Right; }

    if((Right < Left) || (Y < INT16_MIN) || (Y > INT16_MAX))
    {
        return;
    }

    Left = (Left < INT16_MIN) ? INT16_MIN : Left;
    Right = (Right > INT16_MAX) ? INT16_MAX : Right;
    Rect.X = (int16_t)Left;
    Rect.Y = (int16_t)Y;
    Rect.Width = (uint16_t)((Right - Left) + 1);
    Rect.Height = 1U;
    Render_FillRect(Target, &Rect, Colour);
}

static int32_t OldHalfWidth(float Radius, int32_t DeltaY)
{
    const float Square = ((Radius + 0.5f) * (Radius + 0.5f)) - ((float)DeltaY * (float)DeltaY);

    return (Square > 0.0f) ? (int32_t)sqrtf(Square) : -1;
}

static void OldFillCircle(Render_TargetTypeDef *Target, int16_t CentreX, int16_t CentreY, uint16_t Radius, Render_ColourIndexTypeDef Colour)
{
    for(int32_t DeltaY = -(int32_t)Radius; DeltaY <= (int32_t)Radius; DeltaY++)
    {
        const int32_t Half = OldHalfWidth((float)Radius, DeltaY);

        OldSpan(Target, (int32_t)CentreX - Half, (int32_t)CentreX + Half, (int32_t)CentreY + DeltaY, Colour);
    }
}

/* ---- Comparison ---- */

#define STRIDE_MAX 512U
static Render_ColourIndexTypeDef FrameOld[STRIDE_MAX * 800U], FrameNew[STRIDE_MAX * 800U];
static unsigned long long Cases, Bad, Pixels, Quirk;

static void Fill(Render_ColourIndexTypeDef *Frame, uint32_t Stride)
{
    for(uint32_t I = 0U; I < Stride * 800U; I++) Frame[I] = (Render_ColourIndexTypeDef)(I * 7U);
}

/* The old code drew nothing for a row wider than the whole int16_t range (its width wrapped to 0). */
static int OldWrapped(int16_t CentreX, uint16_t Radius)
{
    for(int32_t DeltaY = 0; DeltaY <= (int32_t)Radius; DeltaY++)
    {
        const int32_t Half = OldHalfWidth((float)Radius, DeltaY);
        if(Half < 0) break;
        int32_t L = CentreX - Half, R = CentreX + Half;
        L = (L < INT16_MIN) ? INT16_MIN : L; R = (R > INT16_MAX) ? INT16_MAX : R;
        if((R - L + 1) > 65535) return 1;
    }
    return 0;
}

static void Compare(int16_t X, int16_t Y, uint16_t Radius, uint32_t Stride, const Render_RectTypeDef *Clip)
{
    Render_TargetTypeDef Target = { NULL, 480U, 800U, Stride };
    Render_ColourIndexTypeDef Colour = (Render_ColourIndexTypeDef)(Cases * 31U + 1U);

    if(Clip != NULL) Render_SetClipRect(Clip); else Render_ResetClipRect();
    Fill(FrameOld, Stride); Fill(FrameNew, Stride);
    Target.Pixels = FrameOld; OldFillCircle(&Target, X, Y, Radius, Colour);
    Target.Pixels = FrameNew; Render_FillCircle(&Target, X, Y, Radius, Colour);
    Cases++;

    if(memcmp(FrameOld, FrameNew, Stride * 800U) != 0)
    {
        if(OldWrapped(X, Radius))
        {
            Quirk++;
            Fill(FrameOld, Stride); Target.Pixels = FrameOld;
            FixWrap = 1; OldFillCircle(&Target, X, Y, Radius, Colour); FixWrap = 0;
            if(memcmp(FrameOld, FrameNew, Stride * 800U) == 0) return;
        }
        if(Bad++ < 10) printf("    DIFFERENT: centre %d, %d radius %u stride %u clip %s\n", X, Y, Radius, Stride, Clip ? "yes" : "no");
    }
    else
    {
        for(uint32_t I = 0U; I < Stride * 800U; I++) Pixels += (FrameNew[I] != (Render_ColourIndexTypeDef)(I * 7U));
    }
}

static int16_t RandomCentre(void)
{
    switch(rand() % 4)
    {
        case 0: return (int16_t)(rand() % 800 - 0);
        case 1: return (int16_t)(rand() % 2000 - 600);
        case 2: return (int16_t)((rand() << 1 ^ rand()) & 0xFFFF);
        default: return (int16_t)(rand() % 21 - 10 + ((rand() & 1) ? 800 : 0));
    }
}

static double Seconds(void)
{
    LARGE_INTEGER F, T; QueryPerformanceFrequency(&F); QueryPerformanceCounter(&T);
    return (double)T.QuadPart / (double)F.QuadPart;
}

int main(void)
{
    static const int16_t Centres[][2] = { {400, 240}, {0, 0}, {799, 479}, {-5, 240}, {805, 240}, {400, -20}, {400, 500}, {-300, -300}, {1200, 900}, {3, 476} };
    srand(7);

    /* Every radius 0 to 600 at ten centres; stride 480 and 512 */
    for(uint32_t R = 0U; R <= 600U; R++)
        for(uint32_t C = 0U; C < sizeof(Centres) / sizeof(Centres[0]); C++)
            Compare(Centres[C][0], Centres[C][1], (uint16_t)R, (R & 1U) ? 512U : 480U, NULL);

    /* Random centres, radii to 65,535, clip rectangles */
    for(int I = 0; I < 6000; I++)
    {
        Render_RectTypeDef Clip = { (int16_t)(rand() % 900 - 50), (int16_t)(rand() % 600 - 60), (uint16_t)(rand() % 900), (uint16_t)(rand() % 600) };
        uint16_t R = (rand() & 1) ? (uint16_t)(rand() % 700) : (uint16_t)(((unsigned)rand() << 1 ^ (unsigned)rand()) & 0xFFFF);
        Compare(RandomCentre(), RandomCentre(), R, (I & 1) ? 512U : 480U, (I % 3) ? &Clip : NULL);
    }
    Render_ResetClipRect();

    printf("    %llu circles, %llu different; %llu pixels drawn and matched", Cases, Bad, Pixels);
    printf("; %llu with radius over 32,767 where 1.2.0 skipped rows whose width wrapped: now drawn, matching the corrected reference\n", Quirk);

    /* A frame full of circles: 28 of radius 61 (332,000 px) and 600 of radius 12 */
    {
        Render_TargetTypeDef Target = { FrameNew, 480U, 800U, 480U };
        const int Frames = 200;
        unsigned long long OldCalls, OldBytes, NewCalls, NewBytes;
        double T0, OldTime, NewTime;

        Calls = Bytes = 0; T0 = Seconds();
        for(int F = 0; F < Frames; F++)
        {
            for(int I = 0; I < 28; I++) OldFillCircle(&Target, (int16_t)(70 + (I % 7) * 110), (int16_t)(60 + (I / 7) * 115), 61U, 3U);
            for(int I = 0; I < 600; I++) OldFillCircle(&Target, (int16_t)((I * 37) % 800), (int16_t)((I * 53) % 480), 12U, 4U);
        }
        OldTime = (Seconds() - T0) / Frames; OldCalls = Calls / Frames; OldBytes = Bytes / Frames;

        Calls = Bytes = 0; T0 = Seconds();
        for(int F = 0; F < Frames; F++)
        {
            for(int I = 0; I < 28; I++) Render_FillCircle(&Target, (int16_t)(70 + (I % 7) * 110), (int16_t)(60 + (I / 7) * 115), 61U, 3U);
            for(int I = 0; I < 600; I++) Render_FillCircle(&Target, (int16_t)((I * 37) % 800), (int16_t)((I * 53) % 480), 12U, 4U);
        }
        NewTime = (Seconds() - T0) / Frames; NewCalls = Calls / Frames; NewBytes = Bytes / Frames;

        printf("    frame full of circles: %llu pixels; memset calls %llu -> %llu; PC time %.2f -> %.2f ms (%.1fx)\n",
               NewBytes, OldCalls, NewCalls, OldTime * 1e3, NewTime * 1e3, OldTime / NewTime);
        if(OldBytes != NewBytes) { printf("    pixel counts differ\n"); Bad++; }
    }

    printf(Bad ? "circle tests FAILED\n" : "    all circle tests passed\n");
    return Bad ? 1 : 0;
}
