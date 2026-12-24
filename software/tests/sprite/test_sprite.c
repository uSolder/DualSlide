/* Reads cases from stdin, draws each with Render_DrawSprite, writes the 800x480 logical image (row by row) to stdout. */
#include "render.h"
#define _POSIX_C_SOURCE 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <io.h>
#include <windows.h>

#define W 800
#define H 480

static Render_ColourIndexTypeDef Pixels[W * H];

static void ReadAll(void *Buffer, size_t Size) { if(fread(Buffer, 1, Size, stdin) != Size) { exit(0); } }

int main(int argc, char **argv)
{
    Render_TargetTypeDef Target = { Pixels, H, W, H };
    static uint8_t Image[W * H];
    static uint8_t Data[131072];
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);

    if(argc > 1)   /* timing mode */
    {
        /* argv: scale count. 32x32 4 bpp sprite with transparency, busy background. */
        Render_SpriteTypeDef S = { 32, 32, 1, 4, 0, 16, 0, Data, {0} };
        int Scale = atoi(argv[1]), Count = atoi(argv[2]);
        LARGE_INTEGER F, A, B;
        for(int i = 0; i < 16; i++) S.Colours[i] = (uint8_t)(i + 1);
        for(int i = 0; i < 32 * 16; i++) Data[i] = (uint8_t)(rand());
        QueryPerformanceFrequency(&F); QueryPerformanceCounter(&A);
        for(int i = 0; i < Count; i++)
            Render_DrawSprite(&Target, &S, 0, (int16_t)((i * 97) % (W - 32 * Scale)), (int16_t)((i * 61) % (H - 32 * Scale)), (uint8_t)Scale, (uint8_t)(i & 3));
        QueryPerformanceCounter(&B);
        printf("%.3f us per sprite\n", (double)(B.QuadPart - A.QuadPart) * 1e6 / F.QuadPart / Count);
        return 0;
    }

    for(;;)
    {
        uint16_t Head[16];
        Render_SpriteTypeDef S;
        Render_RectTypeDef Clip;
        uint32_t Size;
        ReadAll(Head, sizeof(Head));
        ReadAll(&Size, 4);
        ReadAll(Data, Size);
        memset(&S, 0, sizeof(S));
        S.Width = Head[0]; S.Height = Head[1]; S.FrameCount = Head[2]; S.BitsPerPixel = (uint8_t)Head[3];
        S.TransparentSlot = (uint8_t)Head[4]; S.RowBytes = Head[5]; S.Pixels = Data;
        ReadAll(S.Colours, 32);
        Clip.X = (int16_t)Head[10]; Clip.Y = (int16_t)Head[11]; Clip.Width = Head[12]; Clip.Height = Head[13];
        for(int x = 0; x < W; x++) for(int y = 0; y < H; y++) Pixels[(x) * H + (H - 1 - (y))] = (uint8_t)((x * 3 + y * 5) & 0xFF);
        if(Head[14]) Render_SetClipRect(&Clip); else Render_ResetClipRect();
        Render_DrawSprite(&Target, &S, Head[9], (int16_t)Head[6], (int16_t)Head[7], (uint8_t)Head[8], (uint8_t)Head[15]);
        for(int y = 0; y < H; y++) for(int x = 0; x < W; x++) Image[y * W + x] = Pixels[(x) * H + (H - 1 - (y))];
        fwrite(Image, 1, sizeof(Image), stdout);
        fflush(stdout);
    }
}
