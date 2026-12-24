/*
 * Sprite streaming test: the real asset library, draw_stream.c and render.c on
 * a RAM drive.
 *
 * Every streamed sprite is drawn beside the same sprite held in memory, pixel
 * for pixel, at random frames, positions, scales and flips. After its file
 * changes, a streamed sprite may only draw what the reference draws or
 * nothing; once its file has failed a check it draws nothing at all.
 */
#include "draw_stream.c"
#include "asset_file.h"
#include "asset_library.h"
#include "assets.h"
#include "fat_format.h"
#include "ramdisk.h"
#include "render.h"
#include <stdio.h>
#include <stdlib.h>

static int Failures;
#define CHECK(c) do { if(!(c)) { printf("  FAILED line %d: %s\n", __LINE__, #c); Failures++; } } while(0)

typedef struct { uint8_t *Data; uint32_t Size; } Blob;

static Blob Load(const char *Name)
{
    char Path[128]; Blob b = { 0 }; FILE *f;
    snprintf(Path, sizeof(Path), "fix/%s", Name);
    f = fopen(Path, "rb"); if(!f) { printf("missing %s\n", Path); exit(2); }
    fseek(f, 0, SEEK_END); b.Size = (uint32_t)ftell(f); fseek(f, 0, SEEK_SET);
    b.Data = malloc(b.Size + 4); if(fread(b.Data, 1, b.Size, f) != b.Size) exit(2); fclose(f);
    return b;
}

static bool Source(void *Context, uint32_t Offset, void *Data, uint32_t Size) { memcpy(Data, (uint8_t *)Context + Offset, Size); return true; }
static void Name11(const char *Name, char Out[11])
{
    memset(Out, ' ', 11);
    const char *Dot = strchr(Name, '.');
    size_t Base = Dot ? (size_t)(Dot - Name) : strlen(Name);
    memcpy(Out, Name, Base > 8 ? 8 : Base);
    if(Dot) memcpy(Out + 8, Dot + 1, strlen(Dot + 1) > 3 ? 3 : strlen(Dot + 1));
}
static FAT_DirectoryTypeDef AssetsDir(void)
{
    FAT_DirectoryTypeDef d; char s[11];
    if(!FAT_OpenDirectory("ASSETS", &d)) { Name11("ASSETS", s); CHECK(FAT_CreateDirectory(s, &d)); }
    return d;
}
static FAT_FileTypeDef Put(const FAT_DirectoryTypeDef *Dir, const char *Name, Blob b)
{
    char s[11]; FAT_FileTypeDef f = { 0 };
    Name11(Name, s);
    CHECK(FAT_CreateFileFrom(Dir, s, 0x20, b.Size, Source, b.Data, &f, NULL));
    return f;
}
static bool FindIn(const char *Name, FAT_FileTypeDef *File, uint32_t *Entry)
{
    FAT_DirectoryTypeDef d = AssetsDir();
    return FAT_FindFileIn(&d, Name, File, Entry);
}
static uint32_t BlockOf(const FAT_FileTypeDef *File, uint32_t Offset)
{
    FAT_RunTypeDef Runs[512]; uint32_t Count, Hash, Skip = Offset / DISK_BLOCK_SIZE;
    CHECK(FAT_ListRuns(File->FirstCluster, File->Size, Runs, 512, &Count, &Hash));
    for(uint32_t i = 0; i < Count; i++) { if(Skip < Runs[i].Count) return Runs[i].Block + Skip; Skip -= Runs[i].Count; }
    CHECK(0); return 0;
}
static uint32_t RunsOf(const FAT_FileTypeDef *File)
{
    FAT_RunTypeDef Runs[512]; uint32_t Count, Hash;
    CHECK(FAT_ListRuns(File->FirstCluster, File->Size, Runs, 512, &Count, &Hash));
    return Count;
}

/* ------------------------------------------------------------------------ */
/* Fixtures                                                                 */

#define SPRITES 3
static const char *Files[SPRITES] = { "SPA.DSA", "SPB.DSA", "SPC.DSA" };
static const char *Ids[SPRITES] = { "test.sprite.a", "test.sprite.b", "test.sprite.c" };
static Blob Blobs[SPRITES];

static void Fresh(bool Fragment)
{
    FAT_DirectoryTypeDef d;
    RamDisk_FailAfter = -1;
    CHECK(FATFormat_Format("DUALSLIDE", 0x1234)); CHECK(FAT_Mount());
    d = AssetsDir();
    if(Fragment)
    {
        /* One-cluster files, every other one deleted: the next files land in the gaps. */
        uint32_t Cluster = FAT_GetClusterBytes(); static uint8_t Small[65536]; Blob b = { Small, Cluster };
        char Name[16]; FAT_FileTypeDef f; uint32_t e;
        for(int i = 0; i < 120; i++) { snprintf(Name, sizeof(Name), "F%03d.BIN", i); Put(&d, Name, b); }
        for(int i = 0; i < 120; i += 2) { snprintf(Name, sizeof(Name), "F%03d.BIN", i); CHECK(FAT_FindFileIn(&d, Name, &f, &e)); CHECK(FAT_DeleteFileIn(&d, e)); }
    }
    for(int i = 0; i < SPRITES; i++) Put(&d, Files[i], Blobs[i]);
}
static bool LoadGame(void)
{
    GameFile_DependencyTypeDef Deps[SPRITES]; AssetLibrary_ProblemTypeDef P;
    memset(Deps, 0, sizeof(Deps));
    for(int i = 0; i < SPRITES; i++) { strcpy(Deps[i].Identifier, Ids[i]); Deps[i].Type = ASSET_FILE_TYPE_SPRITE; Deps[i].MinimumVersion.Major = 1; strcpy(Deps[i].Name, "x"); }
    AssetLibrary_Unload();
    CHECK(FAT_Mount());
    AssetLibrary_Scan();
    if(!AssetLibrary_Check(Deps, SPRITES, NULL, &P)) { printf("  check failed: %d\n", P.Result); return false; }
    if(!AssetLibrary_Load(Deps, SPRITES, NULL, &P)) { printf("  load failed: %d\n", P.Result); return false; }
    return true;
}
static const Render_SpriteTypeDef *GetSprite(int i) { const Render_SpriteTypeDef *s = Assets_GetSprite(Ids[i]); CHECK(s != NULL); return s; }

/* The same sprite in memory: its frames straight from the asset file, its colours those the game received. */
static Render_SpriteTypeDef Reference(int i, const Render_SpriteTypeDef *Streamed)
{
    const uint8_t *Data = Blobs[i].Data + ((const AssetFile_HeaderTypeDef *)(const void *)Blobs[i].Data)->DataOffset;
    AssetFile_SpriteTypeDef Header;
    memcpy(&Header, Data, ASSET_FILE_SPRITE_HEADER_SIZE);
    Render_SpriteTypeDef r = *Streamed;
    r.Pixels = Data + Header.PixelsOffset;
    return r;
}

/* ------------------------------------------------------------------------ */
/* Drawing                                                                  */

#define W 800
#define H 480
static Render_ColourIndexTypeDef PixA[W * H], PixB[W * H];
static Render_TargetTypeDef TargetA = { PixA, H, W, H }, TargetB = { PixB, H, W, H };
static const Render_ColourIndexTypeDef Back = 250;

static void Clear(void) { memset(PixA, Back, sizeof(PixA)); memset(PixB, Back, sizeof(PixB)); }
typedef struct { uint32_t Extra, Missing, Inked; } Diff;   /* Extra: drawn by the streamed sprite only (never allowed) */
static Diff Compare(void)
{
    Diff d = { 0, 0, 0 };
    for(uint32_t i = 0; i < W * H; i++)
    {
        d.Inked += PixB[i] != Back;
        if(PixA[i] == PixB[i]) continue;
        if(PixA[i] == Back) d.Missing++; else d.Extra++;
    }
    return d;
}
static uint32_t Inked(const Render_ColourIndexTypeDef *P) { uint32_t n = 0; for(uint32_t i = 0; i < W * H; i++) n += P[i] != Back; return n; }

/* The streamed sprite into A, the reference into B. */
static void Both(const Render_SpriteTypeDef *S, const Render_SpriteTypeDef *R, uint16_t Frame, int16_t X, int16_t Y, uint8_t Scale, uint8_t Flip)
{
    Render_DrawSprite(&TargetA, S, Frame, X, Y, Scale, Flip);
    Render_DrawSprite(&TargetB, R, Frame, X, Y, Scale, Flip);
}

/* ------------------------------------------------------------------------ */

static void TestWhichStream(void)
{
    printf("which sprites stream\n");
    Fresh(false); CHECK(LoadGame());
    for(int i = 0; i < SPRITES; i++)
    {
        const Render_SpriteTypeDef *s = GetSprite(i);
        CHECK(DrawStream_IsStreamed(s) && s->Pixels == DrawStream_NoData());
        printf("  %s: %u x %u, %u frames at %u bits, streamed %d\n", Ids[i], s->Width, s->Height, s->FrameCount, s->BitsPerPixel, DrawStream_IsStreamed(s));
    }
}

static void TestPixels(bool Fragment)
{
    printf("pixel for pixel against drawing from memory%s\n", Fragment ? ", fragmented files" : "");
    Fresh(Fragment); CHECK(LoadGame());
    { FAT_FileTypeDef f; uint32_t e; CHECK(FindIn("SPA.DSA", &f, &e)); printf("  SPA.DSA in %u run(s)\n", RunsOf(&f)); }
    srand(Fragment ? 5 : 3);
    uint32_t Bad = 0, Drawn = 0, Reads0 = DrawStream_GetReadCount();
    for(int n = 0; n < 600; n++)
    {
        int i = rand() % SPRITES;
        const Render_SpriteTypeDef *S = GetSprite(i); Render_SpriteTypeDef R = Reference(i, S);
        uint16_t Frame = (uint16_t)(rand() % S->FrameCount);
        uint8_t Scale = (uint8_t)((rand() % 4 == 0) ? 1 + rand() % 255 : 1 + rand() % 4);
        int16_t X = (int16_t)(rand() % (W + 200) - 100 - (S->Width * Scale) / 2), Y = (int16_t)(rand() % (H + 200) - 100 - (S->Height * Scale) / 2);
        Clear(); Both(S, &R, Frame, X, Y, Scale, (uint8_t)(rand() % 4));
        Diff d = Compare(); Drawn += d.Inked; Bad += (d.Extra || d.Missing);
    }
    printf("  600 drawings, %u pixels compared, %u differ; %u frame reads from the drive\n", Drawn, Bad, DrawStream_GetReadCount() - Reads0);
    CHECK(Bad == 0);
}

static void TestCache(void)
{
    printf("cache\n");
    Fresh(false); CHECK(LoadGame());
    const Render_SpriteTypeDef *A = GetSprite(0), *C = GetSprite(2);
    uint32_t Before = DrawStream_GetReadCount();
    for(int n = 0; n < 100; n++) { Render_DrawSprite(&TargetA, A, 3, 10, 10, 1, 0); Render_DrawSprite(&TargetA, C, (uint16_t)(n % 3), 300, 10, 2, 0); }
    uint32_t Repeat = DrawStream_GetReadCount() - Before;
    printf("  one big frame and a small animation drawn 100 times: %u reads\n", Repeat);
    CHECK(Repeat == 4);
    Before = DrawStream_GetReadCount();
    for(int n = 0; n < 48; n++) Render_DrawSprite(&TargetA, A, (uint16_t)(n % 12), 10, 10, 1, 0);
    printf("  12 frames of 10,240 B in turn, 4 times round (more than the %u B cache): %u reads\n", DRAW_STREAM_CACHE_BYTES, DrawStream_GetReadCount() - Before);
    CHECK(DrawStream_GetReadCount() - Before == 48);
    Before = DrawStream_GetReadCount();
    Render_DrawSprite(&TargetA, A, 0, -500, -500, 1, 0);
    Render_DrawSprite(&TargetA, A, 1, W + 10, 0, 1, 0);
    printf("  off the screen: %u reads\n", DrawStream_GetReadCount() - Before);
    CHECK(DrawStream_GetReadCount() == Before);
}

/* Colours matched to a game's palette after loading: the streamed sprite draws with them. */
static void TestColours(void)
{
    printf("colours matched to the game's palette\n");
    Fresh(false); CHECK(LoadGame());
    static uint32_t Palette[64];
    for(int k = 0; k < 64; k++) Palette[k] = (uint32_t)(k * 0x040404);
    const Render_SpriteTypeDef *S = GetSprite(1);
    Render_ColourIndexTypeDef Before = S->Colours[1];
    AssetLibrary_MatchColours(Palette, 64);
    Render_SpriteTypeDef R = Reference(1, S);
    Clear(); Both(S, &R, 5, 40, 40, 3, 0); Diff d = Compare();
    printf("  colour 1 was %u, now %u; drawing differs %d\n", Before, S->Colours[1], d.Extra || d.Missing);
    CHECK(!d.Extra && !d.Missing && d.Inked > 0);
}

/* A change to a streamed sprite's file while it is in use. */
static void Changed(const char *What, int How)
{
    Fresh(false); CHECK(LoadGame());
    const Render_SpriteTypeDef *S = GetSprite(0); Render_SpriteTypeDef R = Reference(0, S);
    FAT_FileTypeDef f; uint32_t e; FAT_DirectoryTypeDef Dir = AssetsDir(); uint8_t Block[DISK_BLOCK_SIZE];
    uint32_t Pixels = DrawStream_Assets[0].Source.Start;
    CHECK(FindIn("SPA.DSA", &f, &e));
    Clear(); Both(S, &R, 0, 0, 0, 1, 0); Diff d = Compare(); CHECK(!d.Extra && !d.Missing);
    switch(How)
    {
        case 0: { FAT_FileTypeDef o; CHECK(FindIn("SPC.DSA", &o, &e)); uint32_t B = BlockOf(&o, 0); memcpy(Block, RamDisk[B], sizeof(Block)); Block[100] ^= 1; CHECK(Disk_Write(B, Block, 1)); break; }
        case 1: for(uint32_t o = 0; o < f.Size; o += DISK_BLOCK_SIZE) { uint32_t B = BlockOf(&f, o); memcpy(Block, RamDisk[B], sizeof(Block)); CHECK(Disk_Write(B, Block, 1)); } break;
        case 2: { uint32_t B = BlockOf(&f, Pixels + 50000); memcpy(Block, RamDisk[B], sizeof(Block)); Block[(Pixels + 50000) % DISK_BLOCK_SIZE] ^= 0x10; CHECK(Disk_Write(B, Block, 1)); break; }
        case 3: CHECK(FAT_DeleteFileIn(&Dir, e)); break;
        case 4: CHECK(FAT_TruncateIn(&Dir, e, 30000)); break;
    }
    uint32_t Extra = 0, InkAfter = 0;
    for(int Frame = 0; Frame < 12; Frame++)
    {
        Clear(); Both(S, &R, (uint16_t)Frame, 0, 0, 1, 0); d = Compare(); Extra += d.Extra; InkAfter += Inked(PixA);
        AssetLibrary_Service();
    }
    bool Fine = How <= 1;
    const Render_SpriteTypeDef *B = GetSprite(1); Render_SpriteTypeDef BR = Reference(1, B);
    Clear(); Both(B, &BR, 2, 100, 100, 2, 0); Diff o = Compare();
    printf("  %-28s %s; %u wrong pixels; other sprite fine %d\n", What,
           Fine ? (InkAfter ? "draws as before" : "DRAWS NOTHING") : (InkAfter ? "STILL DRAWS" : "draws nothing now"), Extra, !o.Extra && !o.Missing);
    CHECK(Extra == 0 && (Fine ? InkAfter > 0 : InkAfter == 0) && !o.Extra && !o.Missing);
}

static void TestReload(void)
{
    printf("unload and load again\n");
    Fresh(false); CHECK(LoadGame());
    const Render_SpriteTypeDef *S = GetSprite(0);
    Render_DrawSprite(&TargetA, S, 0, 0, 0, 1, 0);
    AssetLibrary_Unload();
    CHECK(!DrawStream_IsStreamed(S) && DrawStream_AssetCount == 0);
    CHECK(LoadGame());
    S = GetSprite(0); Render_SpriteTypeDef R = Reference(0, S);
    Clear(); Both(S, &R, 7, 20, 20, 2, 3); Diff d = Compare();
    printf("  draws right after loading again: %d\n", !d.Extra && !d.Missing && d.Inked > 0);
    CHECK(!d.Extra && !d.Missing && d.Inked > 0);
}

int main(void)
{
    for(int i = 0; i < SPRITES; i++) Blobs[i] = Load(Files[i]);
    TestWhichStream();
    TestPixels(false);
    TestPixels(true);
    TestCache();
    TestColours();
    printf("file changes while a streamed sprite is in use\n");
    Changed("another file written", 0);
    Changed("rewritten unchanged", 1);
    Changed("a frame byte changed", 2);
    Changed("deleted", 3);
    Changed("cut short", 4);
    TestReload();
    printf(Failures ? "SPRITE STREAM TESTS FAILED: %d\n" : "all sprite stream checks passed\n", Failures);
    return Failures != 0;
}
