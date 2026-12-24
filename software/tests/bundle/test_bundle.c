/* Bundle install tests: the real bundle_install.c and fat_reader.c on a RAM disk. */
#include "bundle_install.h"
#include "fat_reader.h"
#include "fat_format.h"
#include "game_file.h"
#include "asset_file.h"
#include "fsck.h"
#include "ramdisk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int Failures;
#define CHECK(c) do { if(!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); Failures++; } } while(0)

typedef struct { uint8_t *Data; uint32_t Size; } Blob;
static Blob G1, G2, G3, GBAD, GEM10, GEM11, FONT20, BOLD28;
static uint8_t Image0[RAMDISK_BLOCKS][DISK_BLOCK_SIZE], Image1[RAMDISK_BLOCKS][DISK_BLOCK_SIZE];
static uint8_t Buf[300000];
static const FAT_DirectoryTypeDef Root = { 0 };

static Blob Load(const char *Name)
{
    char Path[64]; Blob b; FILE *f;
    sprintf(Path, "fix/%s", Name);
    f = fopen(Path, "rb"); if(!f) { printf("missing %s\n", Path); exit(2); }
    fseek(f, 0, SEEK_END); b.Size = (uint32_t)ftell(f); fseek(f, 0, SEEK_SET);
    b.Data = malloc(b.Size); fread(b.Data, 1, b.Size, f); fclose(f);
    return b;
}
static bool Source(void *Context, uint32_t Offset, void *Data, uint32_t Size) { memcpy(Data, (uint8_t *)Context + Offset, Size); return true; }
static void Name11(const char *Name, char Out[11])
{
    const char *dot = strchr(Name, '.');
    memset(Out, ' ', 11);
    memcpy(Out, Name, dot ? (size_t)(dot - Name) : strlen(Name));
    if(dot) memcpy(Out + 8, dot + 1, strlen(dot + 1));
}
static FAT_DirectoryTypeDef AssetsDir(void)
{
    FAT_DirectoryTypeDef d; char s[11];
    if(!FAT_OpenDirectory("ASSETS", &d)) { Name11("ASSETS", s); CHECK(FAT_CreateDirectory(s, &d)); }
    return d;
}
static void Put(const FAT_DirectoryTypeDef *Dir, const char *Name, Blob b)
{
    char s[11]; FAT_FileTypeDef f;
    Name11(Name, s);
    CHECK(FAT_CreateFileFrom(Dir, s, 0x20, b.Size, Source, b.Data, &f, NULL));
}
static void Fresh(void) { CHECK(FATFormat_Format("DUALSLIDE", 0x1234)); CHECK(FAT_Mount()); }
static uint32_t FileSizeOf(Blob g) { GameFile_HeaderTypeDef h; memcpy(&h, g.Data, sizeof(h)); return h.FileSize; }

/* The firmware's name for an asset, as "XXXXXXXX.DSA". */
static void CrcName(const char *Id, char Out[13])
{
    char s[11];
    BundleInstall_MakeName(Id, 1, "DSA", s);
    memcpy(Out, s, 8); Out[8] = '.'; memcpy(Out + 9, s + 8, 3); Out[12] = 0;
}
static char NFont[13], NBold[13], NGem[13];

/* Every file in the root and ASSETS, with a hash of its contents, as one string. */
static uint32_t Hash(const uint8_t *p, long n) { uint32_t h = 2166136261u; for(long i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u; return h; }
static void Snapshot(char *Out)
{
    FAT_FileTypeDef f; FAT_DirectoryTypeDef d; uint32_t pos = 0; char path[80];
    Out[0] = 0;
    CHECK(FAT_Mount());
    while(FAT_NextFile(&pos, &f)) { long n = FsckRead(f.Name, Buf, sizeof(Buf)); sprintf(Out + strlen(Out), "%s:%ld:%08x ", f.Name, n, Hash(Buf, n)); }
    if(FAT_OpenDirectory("ASSETS", &d))
    {
        pos = 0;
        while(FAT_NextFileIn(&d, &pos, &f)) { sprintf(path, "ASSETS/%s", f.Name); long n = FsckRead(path, Buf, sizeof(Buf)); sprintf(Out + strlen(Out), "A/%s:%ld:%08x ", f.Name, n, Hash(Buf, n)); }
    }
}
static int Same(const char *Path, Blob b, uint32_t Size) { long n = FsckRead(Path, Buf, sizeof(Buf)); return n == (long)Size && !memcmp(Buf, b.Data, Size); }
static int Absent(const char *Path) { return FsckRead(Path, Buf, sizeof(Buf)) < 0; }
static int CountAssets(void)
{
    FAT_DirectoryTypeDef d; FAT_FileTypeDef f; uint32_t pos = 0; int n = 0;
    CHECK(FAT_Mount());
    if(!FAT_OpenDirectory("ASSETS", &d)) return 0;
    while(FAT_NextFileIn(&d, &pos, &f)) n++;
    return n;
}
static void Clean(const char *Where)
{
    uint32_t Lost, Long; char Problem[100];
    int r = Fsck(&Lost, &Long, Problem);
    if(r || Lost || Long || FsckFatCopiesDiffer) { printf("FAIL %s: fsck %d %s lost %u long %u copies %d\n", Where, r, Problem, Lost, Long, FsckFatCopiesDiffer); Failures++; }
}
static bool Start(void) { bool c; CHECK(FAT_Mount()); c = BundleInstall_Recover(); return BundleInstall_Run() || c; }

static void TestFresh(void)
{
    char p[40];
    Fresh(); Put(&Root, "G1.DSG", G1);
    CHECK(Start());
    sprintf(p, "ASSETS/%s", NFont); CHECK(Same(p, FONT20, FONT20.Size));
    sprintf(p, "ASSETS/%s", NBold); CHECK(Same(p, BOLD28, BOLD28.Size));
    sprintf(p, "ASSETS/%s", NGem);  CHECK(Same(p, GEM10, GEM10.Size));
    CHECK(CountAssets() == 3);
    CHECK(Same("G1.DSG", G1, FileSizeOf(G1)) && FsckRead("G1.DSG", Buf, sizeof(Buf)) == (long)FileSizeOf(G1));
    Clean("fresh");
    /* A second start changes nothing. */
    memcpy(Image0, RamDisk, sizeof(RamDisk));
    CHECK(!Start());
    CHECK(memcmp(Image0, RamDisk, sizeof(RamDisk)) == 0);
    printf("fresh install: done\n");
}

/* Two games sharing assets, in both orders: one copy of each, the newest Gem. */
static void TestShared(void)
{
    char p[40];
    for(int order = 0; order < 2; order++)
    {
        Fresh();
        if(order) { Put(&Root, "G2.DSG", G2); Put(&Root, "G1.DSG", G1); } else { Put(&Root, "G1.DSG", G1); Put(&Root, "G2.DSG", G2); }
        CHECK(Start());
        sprintf(p, "ASSETS/%s", NGem); CHECK(Same(p, GEM11, GEM11.Size));
        sprintf(p, "ASSETS/%s", NFont); CHECK(Same(p, FONT20, FONT20.Size));
        CHECK(CountAssets() == 3);
        CHECK(FsckRead("G1.DSG", Buf, sizeof(Buf)) == (long)FileSizeOf(G1));
        CHECK(FsckRead("G2.DSG", Buf, sizeof(Buf)) == (long)FileSizeOf(G2));
        Clean("shared");
    }
    printf("shared assets, both orders: done\n");
}

/* Copies under website names: an older Gem goes, an equal font stays and is not duplicated, a non-asset stays. */
static void SetUpWebsiteNames(void)
{
    FAT_DirectoryTypeDef d;
    Blob Junk = { (uint8_t *)"not an asset at all, just text that ends in DSA", 47 };
    Fresh(); d = AssetsDir();
    Put(&d, "GEM.DSA", GEM10); Put(&d, "FONT.DSA", FONT20); Put(&d, "JUNK.DSA", Junk);
    Put(&Root, "G2.DSG", G2);
}
static void TestWebsiteNames(void)
{
    char p[40];
    SetUpWebsiteNames();
    CHECK(Start());
    CHECK(Absent("ASSETS/GEM.DSA"));
    sprintf(p, "ASSETS/%s", NGem); CHECK(Same(p, GEM11, GEM11.Size));
    CHECK(Same("ASSETS/FONT.DSA", FONT20, FONT20.Size));
    sprintf(p, "ASSETS/%s", NFont); CHECK(Absent(p));
    CHECK(FsckRead("ASSETS/JUNK.DSA", Buf, sizeof(Buf)) == 47);
    CHECK(CountAssets() == 3);
    Clean("website names");
    /* An older bundled Gem is skipped, and its game still loses the bundle. */
    Put(&Root, "G3.DSG", G3);
    CHECK(Start());
    sprintf(p, "ASSETS/%s", NGem); CHECK(Same(p, GEM11, GEM11.Size));
    CHECK(FsckRead("G3.DSG", Buf, sizeof(Buf)) == (long)FileSizeOf(G3));
    CHECK(CountAssets() == 3);
    Clean("older bundled");
    printf("website names, equal, older and newer versions: done\n");
}

/* A damaged asset in a bundle is not installed; the good ones are. */
static void TestDamaged(void)
{
    char p[40];
    Fresh(); Put(&Root, "GBAD.DSG", GBAD);
    CHECK(Start());
    sprintf(p, "ASSETS/%s", NFont); CHECK(Same(p, FONT20, FONT20.Size));
    sprintf(p, "ASSETS/%s", NBold); CHECK(Same(p, BOLD28, BOLD28.Size));
    sprintf(p, "ASSETS/%s", NGem); CHECK(Absent(p));
    CHECK(CountAssets() == 2);
    CHECK(FsckRead("GBAD.DSG", Buf, sizeof(Buf)) == (long)FileSizeOf(GBAD));
    printf("damaged bundled asset: skipped, game size %ld (FileSize %u)\n", FsckRead("GBAD.DSG", Buf, sizeof(Buf)), FileSizeOf(GBAD));
    Clean("damaged");
}

/* The survey reads only, finds bundles waiting, and calls every partial copy incomplete. */
static uint8_t Partial[300000];
static void Survey(const char *What, int Ready, int Incomplete)
{
    memcpy(Image0, RamDisk, sizeof(RamDisk));
    BundleInstall_SurveyTypeDef s = BundleInstall_Survey();
    CHECK(memcmp(Image0, RamDisk, sizeof(RamDisk)) == 0);
    if((s.Ready != Ready) || (s.Incomplete != Incomplete)) { printf("FAIL survey %s: ready %d incomplete %d\n", What, s.Ready, s.Incomplete); Failures++; }
}
static void TestSurvey(void)
{
    const uint32_t Game = FileSizeOf(G1);
    uint32_t Steps = 0, Wrong = 0;

    Fresh(); Survey("empty drive", 0, 0);
    Put(&Root, "G1.DSG", G1); Survey("whole bundled game", 1, 0);

    /* A copy at every length short of whole, as a computer leaves it while writing. */
    for(uint32_t Size = 0; Size < G1.Size; Size += 97)
    {
        Fresh(); Put(&Root, "G1.DSG", (Blob){ G1.Data, Size }); Steps++;
        BundleInstall_SurveyTypeDef s = BundleInstall_Survey();
        Wrong += !s.Incomplete || s.Ready;
    }

    /* The full size set first, the data still to come: any 512-byte run still zero. */
    for(uint32_t Hole = 0; Hole < G1.Size; Hole += 512)
    {
        memcpy(Partial, G1.Data, G1.Size);
        memset(Partial + Hole, 0, ((G1.Size - Hole) < 512) ? (G1.Size - Hole) : 512);
        if(!memcmp(Partial, G1.Data, G1.Size)) continue;
        Fresh(); Put(&Root, "G1.DSG", (Blob){ Partial, G1.Size }); Steps++;
        BundleInstall_SurveyTypeDef s = BundleInstall_Survey();
        Wrong += !s.Incomplete || s.Ready;
    }
    printf("survey: %u partial copies, %u not seen as incomplete\n", Steps, Wrong);
    CHECK(Wrong == 0);

    /* A whole game beside a copy still going: ready, but held back. */
    Fresh(); Put(&Root, "G1.DSG", G1); Put(&Root, "G3.DSG", (Blob){ G3.Data, G3.Size / 2 }); Survey("whole and partial", 1, 1);

    /* A damaged asset in the bundle counts as not whole. */
    Fresh(); Put(&Root, "GBAD.DSG", GBAD); Survey("damaged bundle", 0, 1);

    /* Installed, the game has no bundle: nothing to do. So too a game copied without one. */
    Fresh(); Put(&Root, "G1.DSG", G1); CHECK(Start()); Survey("after install", 0, 0);
    Fresh(); Put(&Root, "G1.DSG", (Blob){ G1.Data, Game }); Survey("game without bundle", 0, 0);

    /* Other files don't count. */
    Fresh(); Put(&Root, "NOTES.TXT", (Blob){ G1.Data, 100 }); Survey("other file", 0, 0);
    Clean("survey");
}

/* Full drive: one cluster short installs nothing; exactly enough installs. */
static void TestFull(void)
{
    for(int Exact = 0; Exact < 2; Exact++)
    {
        uint32_t Total, Free, C, Need, Filler; FAT_FileTypeDef g; uint32_t e;
        Fresh(); Put(&Root, "G1.DSG", G1);
        C = FAT_GetClusterBytes();
        CHECK(FAT_GetSpace(&Total, &Free));
        Need = (((FONT20.Size + C - 1) / C) + ((BOLD28.Size + C - 1) / C) + ((GEM10.Size + C - 1) / C) + 2) * C;
        Filler = Free - Need + (Exact ? 0 : C);
        { Blob f = { calloc(1, Filler), Filler }; Put(&Root, "FILLER.BIN", f); free(f.Data); }
        CHECK(FAT_GetSpace(&Total, &Free));
        memcpy(Image0, RamDisk, sizeof(RamDisk));
        bool Changed = Start();
        CHECK(FAT_FindFile("G1.DSG", &g, &e));
        if(Exact) { CHECK(Changed); CHECK(CountAssets() == 3); CHECK(!BundleInstall_LacksRoom(&g)); }
        else
        {
            CHECK(!Changed); CHECK(memcmp(Image0, RamDisk, sizeof(RamDisk)) == 0); CHECK(BundleInstall_LacksRoom(&g));
            /* Room made: the next start installs. */
            CHECK(FAT_FindFile("FILLER.BIN", &g, &e)); CHECK(FAT_DeleteFile(e));
            CHECK(Start()); CHECK(CountAssets() == 3);
            CHECK(FsckRead("G1.DSG", Buf, sizeof(Buf)) == (long)FileSizeOf(G1));
        }
        printf("full drive (%s): free %u, needed %u: %s\n", Exact ? "exactly enough" : "one cluster short", Free, Need, Exact ? "installed" : "left alone, then installed once room was made");
        Clean("full");
    }
}

/* Power cut after every write, and a write error at every write: the drive is usable at every point,
   and the next start ends in the same state as an uninterrupted install. */
static void SetUpBusy(void) { SetUpWebsiteNames(); Put(&Root, "G1.DSG", G1); Put(&Root, "G3.DSG", G3); }
static int Usable(void)
{
    uint32_t Lost, Long; char Problem[100];
    if(Fsck(&Lost, &Long, Problem)) { printf("  fsck: %s\n", Problem); return 0; }
    const struct { const char *n; Blob g; } games[] = { { "G1.DSG", G1 }, { "G2.DSG", G2 }, { "G3.DSG", G3 } };
    for(int i = 0; i < 3; i++)
    {
        long n = FsckRead(games[i].n, Buf, sizeof(Buf));
        if(!((n == (long)games[i].g.Size || n == (long)FileSizeOf(games[i].g)) && !memcmp(Buf, games[i].g.Data, (size_t)n))) { printf("  game %s: %ld\n", games[i].n, n); return 0; }
    }
    /* Each asset has a whole copy, under some name, as .DSA, or as .NEW that the next start puts in place. */
    {
        const Blob *want[3][2] = { { &FONT20, 0 }, { &BOLD28, 0 }, { &GEM10, &GEM11 } };
        FAT_DirectoryTypeDef d; FAT_FileTypeDef f; uint32_t pos; char path[40];
        if(!FAT_Mount() || !FAT_OpenDirectory("ASSETS", &d)) { printf("  no ASSETS\n"); return 0; }
        for(int a = 0; a < 3; a++)
        {
            int found = 0; pos = 0;
            while(FAT_NextFileIn(&d, &pos, &f))
            {
                sprintf(path, "ASSETS/%s", f.Name);
                long n = FsckRead(path, Buf, sizeof(Buf));
                for(int v = 0; v < 2; v++) if(want[a][v] && n == (long)want[a][v]->Size && !memcmp(Buf, want[a][v]->Data, (size_t)n)) found = 1;
            }
            /* Bold 28 is new: before its .NEW is whole it doesn't exist yet, which is fine while G1 keeps its bundle. */
            if(!found && !(a == 1 && FsckRead("G1.DSG", Buf, sizeof(Buf)) == (long)G1.Size)) { printf("  asset %d missing\n", a); return 0; }
        }
    }
    return 1;
}
static void TestInterruptions(void)
{
    char Want[8192], Got[8192];
    uint32_t Count, Writes = 0, Bad = 0;

    SetUpBusy();
    memcpy(Image1, RamDisk, sizeof(RamDisk));
    RamDisk_StartLog(); CHECK(Start()); RamDisk_StopLog();
    Count = RamDisk_LogCount;
    for(uint32_t i = 0; i < Count; i++) Writes += !RamDisk_Log[i].Flush;
    Snapshot(Want);
    Clean("busy, uninterrupted");

    for(uint32_t Cut = 0; Cut <= Count; Cut++)
    {
        memcpy(RamDisk, Image1, sizeof(RamDisk));
        for(uint32_t i = 0; i < Cut; i++) if(!RamDisk_Log[i].Flush) memcpy(RamDisk[RamDisk_Log[i].Block], RamDisk_Log[i].Data, DISK_BLOCK_SIZE);
        int ok = Usable();
        (void)Start();
        Snapshot(Got);
        uint32_t Lost, Long; char Problem[100];
        int clean = !Fsck(&Lost, &Long, Problem) && !Lost && !Long && !FsckFatCopiesDiffer;
        if(!ok || !clean || strcmp(Want, Got)) { if(Bad < 5) { printf("FAIL cut %u: usable %d clean %d same %d\n", Cut, ok, clean, !strcmp(Want, Got)); if(strcmp(Want,Got)) printf("  got  %s\n", Got); if(!clean) printf("  fsck %s lost %u long %u copies differ %d\n", Problem, Lost, Long, FsckFatCopiesDiffer); } Bad++; Failures++; }
    }
    printf("power cuts: %u writes, %u cut points, %u bad\n", Writes, Count + 1, Bad);

    Bad = 0;
    for(uint32_t k = 0; k <= Writes; k++)
    {
        memcpy(RamDisk, Image1, sizeof(RamDisk));
        RamDisk_FailAfter = (int)k; (void)Start(); RamDisk_FailAfter = -1;
        int ok = Usable();
        (void)Start();
        Snapshot(Got);
        uint32_t Lost, Long; char Problem[100];
        int clean = !Fsck(&Lost, &Long, Problem) && !Lost && !Long && !FsckFatCopiesDiffer;
        if(!ok || !clean || strcmp(Want, Got)) { if(Bad < 5) printf("FAIL write error at %u: usable %d clean %d same %d\n", k, ok, clean, !strcmp(Want, Got)); Bad++; Failures++; }
    }
    printf("write errors: %u points, %u bad\n", Writes + 1, Bad);
    printf("final state: %s\n", Want);
}


/* A copy the computer had not finished writing: the size is right but the end, or the game itself, is zeros. */
static void TestUnflushed(void)
{
    char p[40];
    Blob g = { malloc(G1.Size), G1.Size };
    memcpy(g.Data, G1.Data, G1.Size); memset(g.Data + G1.Size - 4096, 0, 4096);
    Fresh(); Put(&Root, "G1.DSG", g);
    CHECK(Start());
    sprintf(p, "ASSETS/%s", NFont); CHECK(Same(p, FONT20, FONT20.Size));
    sprintf(p, "ASSETS/%s", NBold); CHECK(Absent(p));
    sprintf(p, "ASSETS/%s", NGem); CHECK(Absent(p));
    CHECK(FsckRead("G1.DSG", Buf, sizeof(Buf)) == (long)FileSizeOf(G1));
    Clean("unflushed bundle");
    memcpy(g.Data, G1.Data, G1.Size); memset(g.Data + 2048, 0, 4096);
    Fresh(); Put(&Root, "G1.DSG", g);
    memcpy(Image0, RamDisk, sizeof(RamDisk));
    CHECK(!Start());
    CHECK(memcmp(Image0, RamDisk, sizeof(RamDisk)) == 0);
    printf("unflushed copy: whole assets installed, damaged ones left out; a damaged game is left alone\n");
    free(g.Data);
}

/* A second power cut while the next start recovers from the first, at every pair of points. */
static void TestDoubleCuts(void)
{
    static uint8_t First[RAMDISK_BLOCKS][DISK_BLOCK_SIZE];
    static RamDisk_EventTypeDef *Log1, *Log2;
    char Want[8192], Got[8192];
    uint32_t Count1, Count2, Pairs = 0, Bad = 0;

    SetUpBusy();
    memcpy(Image1, RamDisk, sizeof(RamDisk));
    RamDisk_StartLog(); (void)Start(); RamDisk_StopLog();
    Count1 = RamDisk_LogCount;
    Log1 = malloc(Count1 * sizeof(*Log1)); memcpy(Log1, RamDisk_Log, Count1 * sizeof(*Log1));
    Snapshot(Want);

    for(uint32_t Cut = 0; Cut <= Count1; Cut++)
    {
        memcpy(RamDisk, Image1, sizeof(RamDisk));
        for(uint32_t i = 0; i < Cut; i++) if(!Log1[i].Flush) memcpy(RamDisk[Log1[i].Block], Log1[i].Data, DISK_BLOCK_SIZE);
        memcpy(First, RamDisk, sizeof(RamDisk));
        RamDisk_StartLog(); (void)Start(); RamDisk_StopLog();
        Count2 = RamDisk_LogCount;
        Log2 = realloc(Log2, (Count2 + 1) * sizeof(*Log2)); memcpy(Log2, RamDisk_Log, Count2 * sizeof(*Log2));
        for(uint32_t Cut2 = 0; Cut2 <= Count2; Cut2++)
        {
            memcpy(RamDisk, First, sizeof(RamDisk));
            for(uint32_t i = 0; i < Cut2; i++) if(!Log2[i].Flush) memcpy(RamDisk[Log2[i].Block], Log2[i].Data, DISK_BLOCK_SIZE);
            int ok = Usable();
            (void)Start();
            Snapshot(Got);
            uint32_t Lost, Long; char Problem[100];
            int clean = !Fsck(&Lost, &Long, Problem) && !Lost && !Long && !FsckFatCopiesDiffer;
            Pairs++;
            if(!ok || !clean || strcmp(Want, Got)) { if(Bad < 5) printf("FAIL cuts %u then %u: usable %d clean %d same %d\n", Cut, Cut2, ok, clean, !strcmp(Want, Got)); Bad++; Failures++; }
        }
    }
    printf("double power cuts: %u pairs, %u bad\n", Pairs, Bad);
}

int main(void)
{
    G1 = Load("G1.DSG"); G2 = Load("G2.DSG"); G3 = Load("G3.DSG"); GBAD = Load("GBAD.DSG");
    GEM10 = Load("GEM10.DSA"); GEM11 = Load("GEM11.DSA"); FONT20 = Load("FONT20.DSA"); BOLD28 = Load("BOLD28.DSA");
    CrcName("dualslide.system.font-20", NFont); CrcName("dualslide.system.font-bold-28", NBold); CrcName("dualslide.test.gem", NGem);
    printf("names: %s %s %s\n", NFont, NBold, NGem);
    TestSurvey(); TestFresh(); TestShared(); TestWebsiteNames(); TestDamaged(); TestFull(); TestUnflushed(); TestInterruptions(); TestDoubleCuts();
    printf(Failures ? "%d FAILURES\n" : "all bundle install tests passed\n", Failures);
    return Failures != 0;
}
