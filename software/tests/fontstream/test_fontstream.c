/*
 * Font streaming test: the real asset library, draw_stream.c, render.c and,
 * for the sound beside it, clip_stream.c and mixer.c, on a RAM drive.
 *
 * Every streamed font is checked against the same font data drawn from
 * memory, pixel for pixel. After its file changes, a streamed font may only
 * draw what the reference draws or nothing; once its file has failed a check
 * it draws nothing at all, and its text keeps its width.
 */
#include "draw_stream.c"
#include "asset_library.h"
#include "assets.h"
#include "clip_stream.h"
#include "fat_format.h"
#include "mixer.h"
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

static Blob BigA, Big2A, HugeA, ManyA, SmallA, NotLastA, SoundA;
static Font BigR, HugeR, ManyR, SmallR, NotLastR;    /* Reference fonts, drawn from memory */
static int32_t *SoundOnce; static uint32_t SoundOnceCount;

static Font FontFrom(const char *Name)
{
    Blob b = Load(Name); Font f; const uint8_t *d = b.Data;
    uint32_t First, GlyphsOffset, CodepointsOffset, BitmapOffset; uint16_t Count;
    memcpy(&First, d, 4); memcpy(&Count, d + 4, 2);
    memcpy(&GlyphsOffset, d + 12, 4); memcpy(&CodepointsOffset, d + 16, 4); memcpy(&BitmapOffset, d + 20, 4);
    f.firstCodepoint = First; f.glyphCount = Count;
    f.nominalSize = d[6]; f.lineHeight = d[7]; f.ascent = d[8]; f.descent = d[9];
    f.glyphs = (const FontGlyph *)(d + GlyphsOffset);
    f.glyphCodepoints = CodepointsOffset ? (const uint32_t *)(d + CodepointsOffset) : NULL;
    f.bitmap = d + BitmapOffset;
    return f;
}

static const char *Ids[] = { "test.font.big", "test.font.huge", "test.font.many", "test.font.small", "test.font.notlast", "test.font.sound" };
static const uint32_t Types[] = { ASSET_FILE_TYPE_FONT, ASSET_FILE_TYPE_FONT, ASSET_FILE_TYPE_FONT, ASSET_FILE_TYPE_FONT, ASSET_FILE_TYPE_FONT, ASSET_FILE_TYPE_SAMPLE };

static void Fresh(bool Fragment)
{
    FAT_DirectoryTypeDef d;
    RamDisk_FailAfter = -1;
    CHECK(FATFormat_Format("DUALSLIDE", 0x1234)); CHECK(FAT_Mount());
    d = AssetsDir();
    if(Fragment)
    {
        uint32_t Cluster = FAT_GetClusterBytes(); static uint8_t Small[65536]; Blob b = { Small, Cluster };
        char Name[16]; FAT_FileTypeDef f; uint32_t e;
        for(int i = 0; i < 120; i++) { snprintf(Name, sizeof(Name), "F%03d.BIN", i); Put(&d, Name, b); }
        for(int i = 0; i < 120; i += 2) { snprintf(Name, sizeof(Name), "F%03d.BIN", i); CHECK(FAT_FindFileIn(&d, Name, &f, &e)); CHECK(FAT_DeleteFileIn(&d, e)); }
    }
    Put(&d, "BIG.DSA", BigA);
    Put(&d, "HUGE.DSA", HugeA);
    Put(&d, "SOUND.DSA", SoundA);
    Put(&d, "MANY.DSA", ManyA);
    Put(&d, "SMALL.DSA", SmallA);
    Put(&d, "NOTLAST.DSA", NotLastA);
}
static bool LoadGame(void)
{
    GameFile_DependencyTypeDef Deps[6]; AssetLibrary_ProblemTypeDef P;
    memset(Deps, 0, sizeof(Deps));
    for(int i = 0; i < 6; i++) { strcpy(Deps[i].Identifier, Ids[i]); Deps[i].Type = Types[i]; Deps[i].MinimumVersion.Major = 1; strcpy(Deps[i].Name, "x"); }
    AssetLibrary_Unload();
    CHECK(FAT_Mount());
    AssetLibrary_Scan();
    if(!AssetLibrary_Check(Deps, 6, NULL, &P)) { printf("  check failed: %d\n", P.Result); return false; }
    if(!AssetLibrary_Load(Deps, 6, NULL, &P)) { printf("  load failed: %d\n", P.Result); return false; }
    return true;
}
static const Font *GetFont(const char *Id) { const Font *f = Assets_GetFont(Id); CHECK(f != NULL); return f; }

/* ------------------------------------------------------------------------ */
/* Drawing                                                                  */

#define W 800
#define H 480
static Render_ColourIndexTypeDef PixA[W * H], PixB[W * H];
static Render_TargetTypeDef TargetA = { PixA, H, W, H }, TargetB = { PixB, H, W, H };
static const Render_ColourIndexTypeDef Back = 3, Ink = 200;

static void Clear(void) { memset(PixA, Back, sizeof(PixA)); memset(PixB, Back, sizeof(PixB)); }

/* Appends codepoint C as UTF-8. */
static char *Utf8(char *p, uint32_t C)
{
    if(C < 0x80) *p++ = (char)C;
    else if(C < 0x800) { *p++ = (char)(0xC0 | (C >> 6)); *p++ = (char)(0x80 | (C & 0x3F)); }
    else if(C < 0x10000) { *p++ = (char)(0xE0 | (C >> 12)); *p++ = (char)(0x80 | ((C >> 6) & 0x3F)); *p++ = (char)(0x80 | (C & 0x3F)); }
    else { *p++ = (char)(0xF0 | (C >> 18)); *p++ = (char)(0x80 | ((C >> 12) & 0x3F)); *p++ = (char)(0x80 | ((C >> 6) & 0x3F)); *p++ = (char)(0x80 | (C & 0x3F)); }
    *p = 0; return p;
}
static uint32_t CodepointOf(const Font *f, uint32_t i) { return f->glyphCodepoints ? f->glyphCodepoints[i] : f->firstCodepoint + i; }

/* Every glyph of the font, Count of them from First, wrapping. */
static void GlyphText(const Font *f, uint32_t First, uint32_t Count, char *Out)
{
    char *p = Out; *p = 0;
    for(uint32_t i = 0; i < Count; i++) p = Utf8(p, CodepointOf(f, (First + i) % f->glyphCount));
}

typedef struct { uint32_t Same, Extra, Missing; } Diff;   /* Extra: drawn by the streamed font only (never allowed) */
static Diff Compare(void)
{
    Diff d = { 0, 0, 0 };
    for(uint32_t i = 0; i < W * H; i++)
    {
        if(PixA[i] == PixB[i]) d.Same++;
        else if(PixA[i] == Back) d.Missing++;
        else d.Extra++;
    }
    return d;
}
static uint32_t Inked(const Render_ColourIndexTypeDef *P) { uint32_t n = 0; for(uint32_t i = 0; i < W * H; i++) n += P[i] != Back; return n; }

/* Draws Text with the streamed font into A and the reference into B. */
static void Both(const Font *S, const Font *R, const char *Text, int16_t X, int16_t Y)
{
    Render_DrawText(&TargetA, S, Text, X, Y, Ink);
    Render_DrawText(&TargetB, R, Text, X, Y, Ink);
}

/* ------------------------------------------------------------------------ */
/* Simulated main loop and audio                                            */

static int16_t *Out; static uint32_t OutCount, OutCapacity, Debt;
static void Irq(void)
{
    if(OutCount + 256 > OutCapacity) { OutCapacity = OutCapacity ? OutCapacity * 2 : 1 << 20; Out = realloc(Out, OutCapacity * 2); }
    Mixer_FillAudioBuffer(Out + OutCount, 256, NULL);
    OutCount += 256;
}
static void Frame(uint32_t Samples)
{
    AssetLibrary_Service();
    Debt += Samples;
    while(Debt >= 256) { Irq(); Debt -= 256; }
}
static void Begin(void) { Mixer_Init(); OutCount = 0; Debt = 0; }
typedef struct { uint32_t Matched, Bad, Gaps, LongestGap; } Heard;
static Heard Listen(void)
{
    Heard r = { 0, 0, 0, 0 }; uint32_t Run = 0;
    for(uint32_t i = 0; i < OutCount && r.Matched < SoundOnceCount; i++)
    {
        if(Out[i] == SoundOnce[r.Matched]) { r.Matched++; Run = 0; }
        else if(Out[i] == 0) { r.Gaps++; if(++Run > r.LongestGap) r.LongestGap = Run; }
        else r.Bad++;
    }
    return r;
}

/* ------------------------------------------------------------------------ */

static void TestWhichStream(void)
{
    printf("which fonts stream\n");
    Fresh(false); CHECK(LoadGame());
    CHECK(DrawStream_IsStreamed(GetFont("test.font.big")));
    CHECK(DrawStream_IsStreamed(GetFont("test.font.huge")));
    CHECK(DrawStream_IsStreamed(GetFont("test.font.many")));
    CHECK(DrawStream_IsStreamed(GetFont("test.font.small")));       /* Small fonts stream too */
    CHECK(!DrawStream_IsStreamed(GetFont("test.font.notlast")));    /* Bitmap before a table: loaded whole */
    CHECK(GetFont("test.font.big")->bitmap == DrawStream_NoData());
    CHECK(GetFont("test.font.small")->bitmap == DrawStream_NoData());
    CHECK(Assets_GetSample("test.font.sound") != NULL && Assets_GetSample("test.font.sound")->Samples == NULL);
    Blob m = Load("MEMORY"); m.Data[m.Size] = 0; uint32_t Want = (uint32_t)atoi((char *)m.Data);
    printf("  dsformat.asset_memory() says %u B (the firmware's own figure is checked against it in stream/rule)\n", Want);
}

/* Every glyph of every streamed font, at random places, some cut by the screen's edges or a clip rectangle. */
static void TestPixels(bool Fragment)
{
    printf("pixel for pixel against drawing from memory%s\n", Fragment ? ", fragmented files" : "");
    Fresh(Fragment); CHECK(LoadGame());
    FAT_FileTypeDef f; uint32_t e;
    CHECK(FindIn("BIG.DSA", &f, &e)); printf("  BIG.DSA in %u run(s)\n", RunsOf(&f));
    if(Fragment) CHECK(RunsOf(&f) > 10);
    struct { const char *Id; const Font *R; } Fonts[] = { { "test.font.big", &BigR }, { "test.font.huge", &HugeR }, { "test.font.many", &ManyR },
                                                          { "test.font.small", &SmallR }, { "test.font.notlast", &NotLastR } };
    srand(Fragment ? 11 : 5);
    uint32_t Drawn = 0, Bad = 0;
    for(int k = 0; k < 5; k++)
    {
        const Font *S = GetFont(Fonts[k].Id), *R = Fonts[k].R;
        CHECK(S->glyphCount == R->glyphCount && S->ascent == R->ascent && S->lineHeight == R->lineHeight);
        for(int Round = 0; Round < 40; Round++)
        {
            static char Text[4096];
            uint32_t First = (uint32_t)rand() % R->glyphCount, Count = 1 + (uint32_t)rand() % 12;
            GlyphText(R, First, Count, Text);
            CHECK(Render_TextWidth(S, Text) == Render_TextWidth(R, Text));
            Clear();
            int16_t X = (int16_t)(rand() % (W + 200) - 200), Y = (int16_t)(rand() % (H + 300) - 300);
            if(Round % 4 == 3) { Render_RectTypeDef Clip = { (int16_t)(rand() % 400), (int16_t)(rand() % 200), (uint16_t)(50 + rand() % 300), (uint16_t)(50 + rand() % 200) }; Render_SetClipRect(&Clip); }
            Both(S, R, Text, X, Y);
            if(Round % 4 == 3) Render_ResetClipRect();
            Diff d = Compare(); Drawn += Inked(PixB);
            if(d.Extra || d.Missing) { Bad++; printf("  %s round %d: %u extra, %u missing\n", Fonts[k].Id, Round, d.Extra, d.Missing); }
        }
        /* Every glyph once, in lines across the screen. */
        for(uint32_t First = 0; First < R->glyphCount; First += 8)
        {
            static char Text[512]; GlyphText(R, First, 8, Text);
            Clear(); Both(S, R, Text, 4, 0);
            Diff d = Compare(); Drawn += Inked(PixB);
            if(d.Extra || d.Missing) { Bad++; printf("  %s glyphs from %u: %u extra, %u missing\n", Fonts[k].Id, First, d.Extra, d.Missing); }
        }
    }
    printf("  %u pixels of text compared, %u drawing(s) differ; %u glyph reads from the drive\n", Drawn, Bad, DrawStream_GetReadCount());
    CHECK(Bad == 0 && Drawn > 1000000);
}

/* The cache: a screen of large text is read once; more than the cache holds still draws right, just with reads. */
static void TestCache(void)
{
    printf("cache\n");
    Fresh(false); CHECK(LoadGame());
    const Font *Big = GetFont("test.font.big"), *Huge = GetFont("test.font.huge"), *Many = GetFont("test.font.many");

    /* A full screen: 3 lines of 160 px text, as many glyphs as fit across. */
    static char Screen[512]; char *p = Screen; uint32_t Glyphs = 0, Bytes = 0, Seen[95] = { 0 };
    srand(3);
    for(int Line = 0; Line < 3; Line++)
    {
        uint32_t Width = 0;
        for(;;)
        {
            uint32_t g = 33 + (uint32_t)rand() % 94; const FontGlyph *G = &BigR.glyphs[g - 32];
            if(Width + G->advance > W) break;
            Width += G->advance; p = Utf8(p, g); Glyphs++;
            if(!Seen[g - 32]++) Bytes += (G->width * G->height + 7) / 8;
        }
        if(Line < 2) p = Utf8(p, '\n');
    }
    uint32_t Before = DrawStream_GetReadCount();
    Clear(); Both(Big, &BigR, Screen, 0, 0); Diff d1 = Compare();
    uint32_t First = DrawStream_GetReadCount() - Before;
    Clear(); Both(Big, &BigR, Screen, 0, 0); Diff d2 = Compare();
    uint32_t Second = DrawStream_GetReadCount() - Before - First;
    printf("  full screen of BIG: %u glyphs, %u different, %u B of bitmaps; reads %u then %u\n", Glyphs, First, Bytes, First, Second);
    CHECK(d1.Extra == 0 && d1.Missing == 0 && d2.Extra == 0 && d2.Missing == 0);
    CHECK(Bytes <= DRAW_STREAM_CACHE_BYTES && Second == 0);

    /* The two largest glyphs there can be, side by side, again and again. */
    Before = DrawStream_GetReadCount();
    for(int i = 0; i < 3; i++) { Clear(); Both(Huge, &HugeR, "A\xE2\x98\xBA" "B", -50, -20); d1 = Compare(); CHECK(d1.Extra == 0 && d1.Missing == 0); }
    printf("  two 255 x 255 glyphs and a 200 x 180 one, three times: %u reads\n", DrawStream_GetReadCount() - Before);
    CHECK(DrawStream_GetReadCount() - Before == 3);

    /* Pressure: all of BIG (64 KB of bitmaps), then all 300 glyphs of MANY (more than the 192 records). */
    uint32_t Wrong = 0; static char Text[4096];
    Before = DrawStream_GetReadCount();
    for(int Round = 0; Round < 3; Round++)
    {
        for(uint32_t g = 0; g < 95; g += 10) { GlyphText(&BigR, g, 10, Text); Clear(); Both(Big, &BigR, Text, 0, 100); d1 = Compare(); Wrong += d1.Extra + d1.Missing; }
        for(uint32_t g = 0; g < 300; g += 40) { GlyphText(&ManyR, g, 40, Text); Clear(); Both(Many, &ManyR, Text, 0, 100); d1 = Compare(); Wrong += d1.Extra + d1.Missing; }
        GlyphText(&ManyR, 0, 300, Text); Clear(); Both(Many, &ManyR, Text, 0, 0); d1 = Compare(); Wrong += d1.Extra + d1.Missing;
    }
    printf("  under pressure: %u reads for 3 x (95 + 300 + 300) glyphs drawn, %u wrong pixels\n", DrawStream_GetReadCount() - Before, Wrong);
    CHECK(Wrong == 0);
}

/* A change to a streamed font's file while it is in use. */
static void Changed(const char *What, int How)
{
    Fresh(false); CHECK(LoadGame());
    const Font *Big = GetFont("test.font.big");
    static char Text[1024]; GlyphText(&BigR, 1, 94, Text);
    const char *Line = "Hello, World 0123";
    uint16_t Width = Render_TextWidth(Big, Line);
    Clear(); Both(Big, &BigR, Line, 0, 0); Diff d = Compare(); CHECK(d.Extra == 0 && d.Missing == 0);

    FAT_FileTypeDef f; uint32_t e; FAT_DirectoryTypeDef Dir = AssetsDir(); uint8_t Block[DISK_BLOCK_SIZE];
    uint32_t Base = DrawStream_Assets[0].Source.Watched.Base, Bitmap = DrawStream_Assets[0].Source.Start;
    CHECK(FindIn("BIG.DSA", &f, &e));
    uint32_t Extra = 0, Drawings = 0, InkAfter = 0; bool Partial = false;
    switch(How)
    {
        case 0: { FAT_FileTypeDef o; CHECK(FindIn("SMALL.DSA", &o, &e)); uint32_t B = BlockOf(&o, 0); memcpy(Block, RamDisk[B], sizeof(Block)); Block[300] ^= 1; CHECK(Disk_Write(B, Block, 1)); break; }
        case 1: for(uint32_t o = 0; o < f.Size; o += DISK_BLOCK_SIZE) { uint32_t B = BlockOf(&f, o); memcpy(Block, RamDisk[B], sizeof(Block)); CHECK(Disk_Write(B, Block, 1)); } break;
        case 2: { uint32_t B = BlockOf(&f, Bitmap + 30000); memcpy(Block, RamDisk[B], sizeof(Block)); Block[(Bitmap + 30000) % DISK_BLOCK_SIZE] ^= 0x10; CHECK(Disk_Write(B, Block, 1)); break; }
        case 3: { uint32_t B = BlockOf(&f, Base + 40);  /* In the asset file header */
                  memcpy(Block, RamDisk[B], sizeof(Block)); Block[(Base + 40) % DISK_BLOCK_SIZE] ^= 0x01; CHECK(Disk_Write(B, Block, 1)); break; }
        case 4: CHECK(FAT_DeleteFileIn(&Dir, e)); break;
        case 5: CHECK(FAT_DeleteFileIn(&Dir, e)); Put(&Dir, "BIG.DSA", Big2A); break;
        case 6: CHECK(FAT_TruncateIn(&Dir, e, 30000)); break;
        case 7:   /* BIG2 written over it block by block, drawing between writes */
            Partial = true;
            for(uint32_t o = 0; o < Big2A.Size; o += DISK_BLOCK_SIZE)
            {
                memset(Block, 0, sizeof(Block));
                memcpy(Block, Big2A.Data + o, (Big2A.Size - o) < DISK_BLOCK_SIZE ? (Big2A.Size - o) : DISK_BLOCK_SIZE);
                CHECK(Disk_Write(BlockOf(&f, o), Block, 1));
                Clear(); Both(Big, &BigR, Text, 0, 0); d = Compare(); Extra += d.Extra; Drawings++;
                AssetLibrary_Service();
            }
            break;
    }
    for(int i = 0; i < 3; i++)
    {
        Clear(); Both(Big, &BigR, Text, 0, 0); d = Compare(); Extra += d.Extra; Drawings++;
        Clear(); Both(Big, &BigR, Line, 0, 0); d = Compare(); Extra += d.Extra; Drawings++; InkAfter = Inked(PixA);
        AssetLibrary_Service();
    }
    bool Fine = How <= 1;
    bool Ok = Extra == 0 && Render_TextWidth(Big, Line) == Width && (Fine ? (d.Missing == 0 && InkAfter == Inked(PixB)) : InkAfter == 0);
    /* The other fonts are untouched. */
    const Font *Huge = GetFont("test.font.huge");
    Clear(); Both(Huge, &HugeR, "ABC", 0, 0); Diff o = Compare();
    printf("  %-34s %s; %u drawings, %u wrong pixels; width kept %d; other font fine %d\n", What,
           Fine ? (InkAfter ? "draws as before" : "DRAWS NOTHING") : (InkAfter ? "STILL DRAWS" : "draws nothing now"), Drawings, Extra,
           Render_TextWidth(Big, Line) == Width, o.Extra == 0 && o.Missing == 0);
    CHECK(Ok && o.Extra == 0 && o.Missing == 0);
    (void)Partial;
}

/* A streamed sound plays while streamed fonts are drawn every frame, with misses, and while each one's file changes. */
static void TestTogether(void)
{
    printf("sounds and fonts streaming together\n");
    for(int Case = 0; Case < 3; Case++)
    {
        Fresh(Case == 0); CHECK(LoadGame());
        const Font *Big = GetFont("test.font.big"), *Many = GetFont("test.font.many");
        Begin();
        CHECK(Mixer_PlaySound(0, Assets_GetSample("test.font.sound"), false));
        uint32_t Wrong = 0, Frames = 0, Reads0 = DrawStream_GetReadCount(); static char Text[1024];
        bool FontGone = false;
        while(OutCount < SoundOnceCount + 24000)
        {
            uint32_t g = (Frames * 7) % 95;
            GlyphText(&BigR, g, 6, Text); Clear(); Both(Big, &BigR, Text, 0, 0); Diff d = Compare();
            Wrong += d.Extra + (FontGone ? 0 : d.Missing);
            GlyphText(&ManyR, (Frames * 13) % 300, 30, Text); Clear(); Both(Many, &ManyR, Text, 0, 200); d = Compare(); Wrong += d.Extra + d.Missing;
            if(Frames == 120)
            {
                FAT_FileTypeDef f; uint32_t e; uint8_t Block[DISK_BLOCK_SIZE];
                const char *Name = Case == 1 ? "BIG.DSA" : Case == 2 ? "SOUND.DSA" : NULL;
                if(Name) { CHECK(FindIn(Name, &f, &e)); uint32_t B = BlockOf(&f, f.Size - 700); memcpy(Block, RamDisk[B], sizeof(Block)); Block[7] ^= 0x20; CHECK(Disk_Write(B, Block, 1)); }
                FontGone = Case == 1;
            }
            Frame(400); Frames++;
        }
        Heard h = Listen();
        const char *What[] = { "fragmented, nothing changes", "font file changes mid-way", "sound file changes mid-way" };
        printf("  %-30s %u frames, %u glyph reads; sound: %u of %u samples right, %u wrong, longest gap %u; font: %u wrong pixels\n",
               What[Case], Frames, DrawStream_GetReadCount() - Reads0, h.Matched, SoundOnceCount, h.Bad, h.LongestGap, Wrong);
        CHECK(h.Bad == 0 && Wrong == 0);
        if(Case == 2) CHECK(h.Matched < SoundOnceCount);     /* It stopped at the change */
        else CHECK(h.Matched == SoundOnceCount && h.LongestGap == 0);
    }
}

/* Unloading forgets the fonts; loading again streams them again. */
static void TestReload(void)
{
    printf("unload and load again\n");
    Fresh(false); CHECK(LoadGame());
    const Font *Big = GetFont("test.font.big");
    Clear(); Both(Big, &BigR, "ABC", 0, 0);
    AssetLibrary_Unload();
    CHECK(!DrawStream_IsStreamed(Big) && DrawStream_AssetCount == 0);
    CHECK(LoadGame());
    Big = GetFont("test.font.big");
    CHECK(DrawStream_IsStreamed(Big));
    Clear(); Both(Big, &BigR, "ABC xyz", 0, 0); Diff d = Compare();
    printf("  draws right after loading again: %d\n", d.Extra == 0 && d.Missing == 0);
    CHECK(d.Extra == 0 && d.Missing == 0);
}

int main(void)
{
    BigA = Load("BIG.DSA"); Big2A = Load("BIG2.DSA"); HugeA = Load("HUGE.DSA"); ManyA = Load("MANY.DSA");
    SmallA = Load("SMALL.DSA"); NotLastA = Load("NOTLAST.DSA"); SoundA = Load("SOUND.DSA");
    BigR = FontFrom("BIG.FNT"); HugeR = FontFrom("HUGE.FNT"); ManyR = FontFrom("MANY.FNT"); SmallR = FontFrom("SMALL.FNT"); NotLastR = FontFrom("NOTLAST.FNT");
    Blob o = Load("SOUND.ONCE"); SoundOnce = (int32_t *)o.Data; SoundOnceCount = o.Size / 4;

    TestWhichStream();
    TestPixels(false);
    TestPixels(true);
    TestCache();
    printf("file changes while a streamed font is in use\n");
    Changed("another file written", 0);
    Changed("rewritten unchanged", 1);
    Changed("a bitmap byte changed", 2);
    Changed("a header byte changed", 3);
    Changed("deleted", 4);
    Changed("replaced (other pixels)", 5);
    Changed("cut short", 6);
    Changed("overwritten while drawing", 7);
    TestTogether();
    TestReload();

    printf(Failures ? "FAILED: %d check(s)\n" : "all font stream checks passed\n", Failures);
    return Failures != 0;
}
