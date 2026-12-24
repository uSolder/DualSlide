/*
 * Streaming test: the real asset library, clip_stream.c and mixer.c on a RAM
 * drive, against dsformat.play_sample(). The main loop and the audio
 * interrupt are simulated: each frame runs ClipStream_Service() and then the
 * audio of one frame in 256-sample buffers (the DMA half size).
 *
 * The test signal never plays 0, so a 0 in the output is a gap (silence).
 */
#include "clip_stream.c"
#include "asset_library.h"
#include "assets.h"
#include "fat_format.h"
#include "mixer.h"
#include "ramdisk.h"
#include <stdio.h>
#include <stdlib.h>

static int Failures;
#define CHECK(c) do { if(!(c)) { printf("  FAILED line %d: %s\n", __LINE__, #c); Failures++; } } while(0)

typedef struct { uint8_t *Data; uint32_t Size; } Blob;
typedef struct { int32_t *V; uint32_t N; } Want;

static Blob Load(const char *Name)
{
    char Path[128]; Blob b = { 0 }; FILE *f;
    snprintf(Path, sizeof(Path), "fix/%s", Name);
    f = fopen(Path, "rb"); if(!f) { printf("missing %s\n", Path); exit(2); }
    fseek(f, 0, SEEK_END); b.Size = (uint32_t)ftell(f); fseek(f, 0, SEEK_SET);
    b.Data = malloc(b.Size); if(fread(b.Data, 1, b.Size, f) != b.Size) exit(2); fclose(f);
    return b;
}
static Want LoadWant(const char *Name) { Blob b = Load(Name); Want w = { (int32_t *)b.Data, b.Size / 4 }; return w; }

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
/* Disk block holding byte Offset of File. */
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

/* Blobs */
static Blob S24, S12, S8, T24, T24B, SHORT, P24, P12, P8;
static Want S24Once, S24Loop, S12Once, S12Loop, S8Once, S8Loop, T24Once, T24Loop, ShortOnce, P24Once, P24Loop, P12Once, P12Loop, P8Once, P8Loop;

/* A drive with the test assets, loaded as a game that uses them. */
static const char *Ids[] = { "test.stream.s24", "test.stream.s12", "test.stream.s8", "test.stream.t24", "test.stream.short",
                             "test.stream.p24", "test.stream.p12", "test.stream.p8" };
#define ID_COUNT (sizeof(Ids) / sizeof(Ids[0]))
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
    Put(&d, "T24.DSA", T24);
    Put(&d, "S12.DSA", S12);
    Put(&d, "S8.DSA", S8);
    Put(&d, "SHORT.DSA", SHORT);
    Put(&d, "S24.DSA", S24);
    Put(&d, "P24.DSA", P24);
    Put(&d, "P12.DSA", P12);
    Put(&d, "P8.DSA", P8);
}
static bool LoadGame(void)
{
    GameFile_DependencyTypeDef Deps[ID_COUNT]; AssetLibrary_ProblemTypeDef P;
    memset(Deps, 0, sizeof(Deps));
    for(uint32_t i = 0; i < ID_COUNT; i++) { strcpy(Deps[i].Identifier, Ids[i]); Deps[i].Type = ASSET_FILE_TYPE_SAMPLE; Deps[i].MinimumVersion.Major = 1; strcpy(Deps[i].Name, "x"); }
    CHECK(FAT_Mount());
    AssetLibrary_Scan();
    if(!AssetLibrary_Check(Deps, ID_COUNT, NULL, &P)) { printf("  check failed: %d\n", P.Result); return false; }
    if(!AssetLibrary_Load(Deps, ID_COUNT, NULL, &P)) { printf("  load failed: %d\n", P.Result); return false; }
    return true;
}

/* Simulated time */
static int16_t *Out; static uint32_t OutCount, OutCapacity;
static uint32_t Debt;
static void Irq(void)
{
    if(OutCount + 256 > OutCapacity) { OutCapacity = OutCapacity ? OutCapacity * 2 : 1 << 20; Out = realloc(Out, OutCapacity * 2); }
    Mixer_FillAudioBuffer(Out + OutCount, 256, NULL);
    OutCount += 256;
}
/* One main-loop frame lasting Samples mixer samples. */
static void Frame(uint32_t Samples, bool Service)
{
    if(Service) ClipStream_Service();
    Debt += Samples;
    while(Debt >= 256) { Irq(); Debt -= 256; }
}
static void Begin(void) { Mixer_Init(); OutCount = 0; Debt = 0; }

/*
 * Output from From on, against W: every value must be the next expected
 * value or a 0 (gap). Returns how many expected values were matched.
 */
typedef struct { uint32_t Matched, Bad, Gaps, LongestGap, FirstBad; } Result;
static Result Compare(uint32_t From, const Want *W, uint32_t Limit)
{
    Result r = { 0, 0, 0, 0, UINT32_MAX }; uint32_t Run = 0;
    if(Limit > W->N) Limit = W->N;
    for(uint32_t i = From; i < OutCount && r.Matched < Limit; i++)
    {
        if(r.Matched < Limit && Out[i] == W->V[r.Matched]) { r.Matched++; Run = 0; }
        else if(Out[i] == 0) { if(r.Matched < Limit) { r.Gaps++; if(++Run > r.LongestGap) r.LongestGap = Run; } }
        else { if(r.FirstBad == UINT32_MAX) r.FirstBad = i; r.Bad++; }
    }
    return r;
}
static const Mixer_SoundTypeDef *Get(const char *Id) { const Mixer_SoundTypeDef *s = Assets_GetSample(Id); CHECK(s != NULL); return s; }
static ClipStream_ClipTypeDef *ClipOf(const Mixer_SoundTypeDef *s) { return ClipStream_FindClip(s); }

/* ------------------------------------------------------------------------ */

static void TestWhichStream(void)
{
    printf("which samples stream\n");
    Fresh(false); CHECK(LoadGame());
    CHECK(Get("test.stream.s24")->Samples == NULL);
    CHECK(Get("test.stream.s12")->Samples == NULL);
    CHECK(Get("test.stream.s8")->Samples == NULL);
    CHECK(Get("test.stream.t24")->Samples == NULL);
    CHECK(Get("test.stream.short")->Samples == NULL);   /* Every sample streams, short ones too */
    CHECK(Get("test.stream.p24")->Samples == NULL && Get("test.stream.p24")->Encoding == MIXER_ENCODING_PCM16);
    CHECK(ClipStream_ClipCount == ID_COUNT);
    printf("  every sample streams: %u clips\n", ClipStream_ClipCount);
}

static void PlayWhole(const char *Id, const Want *W, bool Loop, uint32_t PerFrame, uint32_t *Longest, uint32_t *Bad)
{
    Begin();
    CHECK(Mixer_PlaySound(0, Get(Id), Loop));
    uint32_t Need = W->N + 24000;
    while(OutCount < Need) Frame(PerFrame, true);
    if(Loop) OutCount = W->N;      /* Only what the expectation covers */
    Result r = Compare(0, W, W->N);
    *Longest = r.LongestGap; *Bad = r.Bad;
    if(r.Matched != W->N && !r.Gaps) printf("  %s matched %u of %u\n", Id, r.Matched, W->N);
    CHECK(r.Matched == W->N);
    if(!Loop) CHECK(!Mixer_IsPlaying(0));
}

static void TestRates(void)
{
    struct { const char *Id; Want *Once, *Loop; } C[] = {
        { "test.stream.s24", &S24Once, &S24Loop }, { "test.stream.s12", &S12Once, &S12Loop },
        { "test.stream.s8", &S8Once, &S8Loop }, { "test.stream.t24", &T24Once, &T24Loop },
        { "test.stream.p24", &P24Once, &P24Loop }, { "test.stream.p12", &P12Once, &P12Loop }, { "test.stream.p8", &P8Once, &P8Loop } };
    printf("every rate and encoding, once and looped, 60 frames a second, plain and fragmented files\n");
    for(int Frag = 0; Frag < 2; Frag++)
    {
        Fresh(Frag); CHECK(LoadGame());
        if(Frag) { FAT_FileTypeDef f; uint32_t e; CHECK(FindIn("T24.DSA", &f, &e)); printf("  fragmented: T24 in %u runs (more than %u: any data write checks it)\n", RunsOf(&f), ASSET_WATCH_MAX_RUNS);
                   CHECK(FindIn("S12.DSA", &f, &e)); printf("  fragmented: S12 in %u runs\n", RunsOf(&f)); }
        for(int c = 0; c < 7; c++)
            for(int Loop = 0; Loop < 2; Loop++)
            {
                uint32_t Longest, Bad;
                PlayWhole(C[c].Id, Loop ? C[c].Loop : C[c].Once, Loop, 400, &Longest, &Bad);
                CHECK(Longest == 0 && Bad == 0);
                if(Longest || Bad) printf("  %s loop=%d: gap %u bad %u\n", C[c].Id, Loop, Longest, Bad);
            }
    }
}

/* The longest time between services that never leaves a gap, per rate, with all four streams busy. */
static void TestSlowFrames(void)
{
    printf("slowest frames without a gap (four streams playing)\n");
    Fresh(false); CHECK(LoadGame());
    struct { const char *Id; Want *W; uint32_t Rate; } C[] = {
        { "test.stream.s24", &S24Loop, 24000 }, { "test.stream.s12", &S12Loop, 12000 }, { "test.stream.s8", &S8Loop, 8000 },
        { "test.stream.p24", &P24Loop, 24000 }, { "test.stream.p12", &P12Loop, 12000 }, { "test.stream.p8", &P8Loop, 8000 } };
    for(int c = 0; c < 6; c++)
    {
        uint32_t Best = 0;
        for(uint32_t PerFrame = 400; PerFrame <= 24000; PerFrame += 100)
        {
            Begin();
            /* Channel 0 is measured; three others keep the other streams busy. */
            CHECK(Mixer_PlaySound(0, Get(C[c].Id), true));
            CHECK(Mixer_PlaySound(1, Get("test.stream.t24"), true));
            CHECK(Mixer_PlaySound(2, Get("test.stream.s8"), true));
            CHECK(Mixer_PlaySound(3, Get("test.stream.s12"), true));
            CHECK(Mixer_SetVolume(1, 0) && Mixer_SetVolume(2, 0) && Mixer_SetVolume(3, 0));
            while(OutCount < 24000 * 6) Frame(PerFrame, true);
            Result r = Compare(0, C[c].W, UINT32_MAX);
            Mixer_StopApplicationChannels(); Frame(512, true); Frame(512, true);
            CHECK(r.Bad == 0);
            if(r.Gaps) break;
            Best = PerFrame;
        }
        printf("  %s %5u Hz: services up to %u samples apart (%.0f ms, %.1f frames a second)\n", c < 3 ? "ADPCM" : "PCM16", C[c].Rate, Best, Best / 24.0, 24000.0 / Best);
    }
}

static void TestStall(void)
{
    printf("a one-second stall: silence, then it carries on where it was\n");
    Fresh(false); CHECK(LoadGame());
    for(int r8 = 0; r8 < 2; r8++)
    {
        const char *Id = r8 ? "test.stream.s8" : "test.stream.s24"; Want *W = r8 ? &S8Loop : &S24Loop;
        Begin();
        CHECK(Mixer_PlaySound(0, Get(Id), true));
        for(int f = 0; f < 60; f++) Frame(400, true);
        Frame(24000, false);                                  /* No service for a second */
        while(OutCount < 24000 * 5) Frame(400, true);
        Result r = Compare(0, W, UINT32_MAX);
        printf("  %s: gap of %u samples, %u bad\n", Id, r.LongestGap, r.Bad);
        CHECK(r.Bad == 0 && r.Gaps > 0 && r.Gaps < 24000 && r.Matched + r.Gaps == OutCount);
        Mixer_StopApplicationChannels(); Frame(512, true);
    }
}

/* A computer just plugged in: small writes to the root, the FAT and other files. */
static void TestHostWrites(void)
{
    printf("small writes from a computer while S24 plays\n");
    Fresh(false); CHECK(LoadGame());
    Begin();
    CHECK(Mixer_PlaySound(0, Get("test.stream.s24"), true));
    for(int f = 0; f < 30; f++) Frame(400, true);
    char s[11]; FAT_DirectoryTypeDef Sys; static uint8_t Info[3000]; FAT_FileTypeDef f;
    memset(Info, 0x5A, sizeof(Info));
    Name11("SYSTEM~1", s); CHECK(FAT_CreateDirectory(s, &Sys));            /* Root directory, FAT, a new cluster */
    Frame(400, true);
    Name11("INDEXE~1", s); CHECK(FAT_CreateFile(s, 0x20, Info, sizeof(Info), &f)); /* Another root file */
    Frame(400, true);
    FAT_DirectoryTypeDef d = AssetsDir(); Blob b = { Info, sizeof(Info) };
    Put(&d, "NOTE.TXT", b);                                                   /* The ASSETS folder itself */
    Frame(400, true);
    uint8_t Block[DISK_BLOCK_SIZE]; uint32_t B = BlockOf(&f, 0);             /* Another file's data, in place */
    memset(Block, 0x33, sizeof(Block)); CHECK(Disk_Write(B, Block, 1));
    for(int i = 0; i < 300; i++) Frame(400, true);
    Result r = Compare(0, &S24Loop, UINT32_MAX);
    printf("  gaps %u, bad %u, clip state %d\n", r.Gaps, r.Bad, AssetWatch_GetState(ClipOf(Get("test.stream.s24"))->Watch));
    CHECK(r.Gaps == 0 && r.Bad == 0 && AssetWatch_GetState(ClipOf(Get("test.stream.s24"))->Watch) == ASSET_WATCH_GOOD);
}

/* The same bytes written over S24's own data: the CRC check runs, a little each frame. */
static void TestRewriteSame(void)
{
    printf("S24's own data rewritten unchanged: the CRC is checked again\n");
    Fresh(false); CHECK(LoadGame());
    const Mixer_SoundTypeDef *S = Get("test.stream.s24");
    for(int Rate = 0; Rate < 2; Rate++)
    {
        uint32_t PerFrame = Rate ? 800 : 400;    /* 60 and 30 frames a second */
        Begin();
        CHECK(Mixer_PlaySound(0, S, true));
        for(int i = 0; i < 60; i++) Frame(PerFrame, true);
        FAT_FileTypeDef f; uint32_t e; uint8_t Block[DISK_BLOCK_SIZE];
        CHECK(FindIn("S24.DSA", &f, &e));
        uint32_t B = BlockOf(&f, 200000); memcpy(Block, RamDisk[B], sizeof(Block)); CHECK(Disk_Write(B, Block, 1));
        uint32_t Services = 0;
        while(1) { Frame(PerFrame, true); Services++; if(AssetWatch_GetState(ClipOf(S)->Watch) != ASSET_WATCH_CHECKING) break; }
        CHECK(AssetWatch_GetState(ClipOf(S)->Watch) == ASSET_WATCH_GOOD);
        for(int i = 0; i < 60; i++) Frame(PerFrame, true);
        Result r = Compare(0, &S24Loop, UINT32_MAX);
        printf("  %d frames a second: %u services to check %u KB; silence %u samples (%.1f ms); bad %u\n",
               24000 / PerFrame, Services, S24.Size / 1024, r.LongestGap, r.LongestGap / 24.0, r.Bad);
        CHECK(r.Bad == 0);
    }
}

/* Anything changed under a stream: it must never play the new bytes, and it stops. */
static void Changed(const char *What, int How)
{
    Fresh(false); CHECK(LoadGame());
    const Mixer_SoundTypeDef *S = Get("test.stream.t24");
    Begin();
    CHECK(Mixer_PlaySound(0, S, true));
    CHECK(Mixer_PlaySound(1, Get("test.stream.s12"), true)); CHECK(Mixer_SetVolume(1, 0));
    for(int i = 0; i < 20; i++) Frame(400, true);
    FAT_FileTypeDef f; uint32_t e; FAT_DirectoryTypeDef d = AssetsDir(); uint8_t Block[DISK_BLOCK_SIZE];
    CHECK(FindIn("T24.DSA", &f, &e));
    switch(How)
    {
        case 0: { uint32_t B = BlockOf(&f, 20000); memcpy(Block, RamDisk[B], sizeof(Block)); Block[100] ^= 0x40; CHECK(Disk_Write(B, Block, 1)); break; }
        case 1: CHECK(FAT_DeleteFileIn(&d, e)); break;
        case 2: CHECK(FAT_DeleteFileIn(&d, e)); { FAT_FileTypeDef n = Put(&d, "T24.DSA", T24B); printf("    new copy at cluster %u (was %u)\n", n.FirstCluster, f.FirstCluster); } break;
        case 3: for(uint32_t o = 0; o < T24B.Size; o += DISK_BLOCK_SIZE) { memset(Block, 0, sizeof(Block)); memcpy(Block, T24B.Data + o, (T24B.Size - o) < DISK_BLOCK_SIZE ? (T24B.Size - o) : DISK_BLOCK_SIZE); CHECK(Disk_Write(BlockOf(&f, o), Block, 1)); Frame(400, true); } break;
        case 4: CHECK(FAT_TruncateIn(&d, e, 20000)); break;
    }
    for(int i = 0; i < 200; i++) Frame(400, true);
    Result r = Compare(0, &T24Loop, UINT32_MAX);
    bool Playing = Mixer_IsPlaying(0);
    bool Again = Mixer_PlaySound(0, S, true);
    bool Other = AssetWatch_GetState(ClipOf(Get("test.stream.s12"))->Watch) == ASSET_WATCH_GOOD && Mixer_IsPlaying(1);
    printf("  %-38s played %6u good samples, %u bad; stopped %d; refused again %d; other stream fine %d\n", What, r.Matched, r.Bad, !Playing, !Again, Other);
    CHECK(r.Bad == 0 && !Playing && !Again && Other);
}
static void TestChanges(void)
{
    printf("T24 changed while it plays\n");
    Changed("one byte of its data changed", 0);
    Changed("deleted", 1);
    Changed("replaced by a same-size asset (new file)", 2);
    Changed("same-size asset written over it in place", 3);
    Changed("cut short", 4);
}

static void TestRestart(void)
{
    printf("stopping and restarting quickly\n");
    Fresh(false); CHECK(LoadGame());
    const Mixer_SoundTypeDef *S = Get("test.stream.s24");
    /* Every frame for 200 frames. */
    Begin();
    int Ok = 0;
    for(int i = 0; i < 200; i++) { Mixer_Stop(0); Ok += Mixer_PlaySound(0, S, false); Frame(400, true); }
    printf("  restart every frame: %d of 200 accepted\n", Ok);
    CHECK(Ok == 200);
    /* Several times within one frame. */
    int InFrame = 0;
    for(int i = 0; i < 10; i++) { Mixer_Stop(0); if(Mixer_PlaySound(0, S, false)) InFrame++; }
    printf("  restarts accepted within one frame: %d of 10\n", InFrame);
    for(int i = 0; i < 30; i++) Frame(400, true);
    uint32_t Mark = OutCount;
    CHECK(Mixer_PlaySound(0, S, false));
    for(int i = 0; i < 120; i++) Frame(400, true);
    Result r = Compare(Mark, &S24Once, 120 * 400 - 512);
    if(r.Bad || r.Gaps) printf("  after restarts: matched %u bad %u gaps %u first bad at %u (mark %u): got %d %d %d want %d %d %d\n", r.Matched, r.Bad, r.Gaps, r.FirstBad, Mark, Out[Mark], Out[Mark+1], Out[Mark+2], S24Once.V[0], S24Once.V[1], S24Once.V[2]);
    CHECK(r.Bad == 0 && r.Gaps == 0);
    /* Every channel that can stream busy, then one restarted. */
    Mixer_StopApplicationChannels(); Frame(512, true); Frame(512, true);
    const char *Four[] = { "test.stream.s24", "test.stream.s12", "test.stream.s8", "test.stream.t24" };
    int Busy = 0;
    for(int c = 0; c < (int)MIXER_APPLICATION_CHANNEL_COUNT; c++) Busy += Mixer_PlaySound((Mixer_ChannelTypeDef)c, Get(Four[c % 4]), true);
    Frame(400, true);
    printf("  streams playing at once: %d of %d channels\n", Busy, MIXER_APPLICATION_CHANNEL_COUNT);
    int Restarted = 0;
    for(int i = 0; i < 50; i++) { Mixer_Stop(0); Restarted += Mixer_PlaySound(0, S, true); Frame(400, true); }
    printf("  with %d busy, restarting channel 0 each frame: %d of 50 accepted\n", Busy, Restarted);
    CHECK(Restarted == 50);
    int Same = 0;
    for(int c = 0; c < (int)MIXER_APPLICATION_CHANNEL_COUNT; c++) Same += Mixer_PlaySound((Mixer_ChannelTypeDef)c, Get(Four[c % 4]), true);
    printf("  with %d busy, all restarted in one frame: %d accepted (%d expected)\n", Busy, Same, Busy);
    CHECK(Same == Busy);
    Frame(400, true);
    Same = 0;
    for(int c = 2; c < (int)MIXER_APPLICATION_CHANNEL_COUNT; c++) Same += Mixer_PlaySound((Mixer_ChannelTypeDef)c, Get(Four[c % 4]), true);
    printf("  the rest again in the next frame: %d of 4 accepted\n", Same);
    CHECK(Same == 4);
    Mixer_StopApplicationChannels(); Frame(512, true); Frame(512, true);
    /* Ten thousand random plays, stops and frames: nothing leaks. */
    srand(7); int Accepted = 0;
    for(int i = 0; i < 10000; i++)
    {
        int c = rand() % MIXER_APPLICATION_CHANNEL_COUNT, k = rand() % 4;
        if(k == 0) Mixer_Stop((Mixer_ChannelTypeDef)c);
        else if(k == 1) Accepted += Mixer_PlaySound((Mixer_ChannelTypeDef)c, Get(Four[rand() % 4]), rand() & 1);
        else Frame((uint32_t)(rand() % 900), true);
    }
    Mixer_StopApplicationChannels(); Frame(512, true); Frame(512, true); ClipStream_Service();
    int InUse = 0; for(uint32_t i = 0; i < CLIP_STREAM_MAX_STREAMS; i++) InUse += ClipStream_Streams[i].InUse;
    printf("  random: %d plays accepted; streams still taken afterwards: %d\n", Accepted, InUse);
    CHECK(InUse == 0);
}

static void TestClose(void)
{
    printf("the game closes while streams play\n");
    for(int Order = 0; Order < 2; Order++)
    {
        Fresh(false); CHECK(LoadGame());
        Begin();
        CHECK(Mixer_PlaySound(0, Get("test.stream.s24"), true));
        CHECK(Mixer_PlaySound(1, Get("test.stream.s12"), true));
        CHECK(Mixer_PlaySound(2, Get("test.stream.s8"), true));
        for(int i = 0; i < 20; i++) Frame(400, true);
        if(Order == 0) Mixer_StopApplicationChannels();      /* app_manager.c: stop, then unload */
        AssetLibrary_Unload();                                /* game_loader.c error paths: unload only */
        uint32_t Mark = OutCount;
        for(int i = 0; i < 10; i++) Frame(400, true);
        bool Silent = true; for(uint32_t i = Mark + 256; i < OutCount; i++) if(Out[i]) Silent = false;
        bool Stopped = !Mixer_IsPlaying(0) && !Mixer_IsPlaying(1) && !Mixer_IsPlaying(2);
        /* A drive write after unloading must not reach the old clips. */
        uint8_t Block[DISK_BLOCK_SIZE] = { 0 }; CHECK(Disk_Write(RAMDISK_BLOCKS - 1, Block, 1));
        CHECK(LoadGame());                                    /* The next game */
        int Four = 0;
        Four += Mixer_PlaySound(0, Get("test.stream.s24"), true); Four += Mixer_PlaySound(1, Get("test.stream.s12"), true);
        Four += Mixer_PlaySound(2, Get("test.stream.s8"), true); Four += Mixer_PlaySound(3, Get("test.stream.t24"), true);
        Mark = OutCount;
        for(int i = 0; i < 60; i++) Frame(400, true);
        printf("  %s: silent %d, channels stopped %d, next game starts %d of 4 streams\n", Order ? "unload only" : "stop then unload", Silent, Stopped, Four);
        CHECK(Silent && Stopped && Four == 4);
        Mixer_StopApplicationChannels(); Frame(512, true); Frame(512, true);
    }
}

static void TestTwoChannels(void)
{
    printf("two channels on one asset, started 0.5 s apart\n");
    Fresh(false); CHECK(LoadGame());
    const Mixer_SoundTypeDef *S = Get("test.stream.s12");
    Begin();
    CHECK(Mixer_PlaySound(0, S, false));
    for(int i = 0; i < 30; i++) Frame(400, true);
    uint32_t Offset = OutCount;     /* 30 frames, 12,000 samples: whole buffers */
    CHECK(Mixer_PlaySound(1, S, false));
    while(OutCount < S12Once.N + Offset + 2000) Frame(400, true);
    uint32_t Bad = 0;
    for(uint32_t i = 0; i < S12Once.N + Offset; i++)
    {
        /* Channel 1's request is applied at the buffer after Offset's frame: find it by the first difference. */
        int32_t A = i < S12Once.N ? S12Once.V[i] : 0;
        int32_t B = i >= Offset ? (i - Offset < S12Once.N ? S12Once.V[i - Offset] : 0) : 0;
        int32_t W = A + B; if(W > 32767) W = 32767;
        if(Out[i] != W) Bad++;
    }
    printf("  mismatches against the sum of two plays: %u\n", Bad);
    CHECK(Bad == 0);
}

/* Bytes read from the drive per service call, at 60 frames a second with four streams. */
static uint32_t ReadBytes;
static void TestCost(void)
{
    printf("drive reading per frame\n");
    Fresh(false); CHECK(LoadGame());
    Begin();
    CHECK(Mixer_PlaySound(0, Get("test.stream.s24"), true)); CHECK(Mixer_PlaySound(1, Get("test.stream.s12"), true));
    CHECK(Mixer_PlaySound(2, Get("test.stream.s8"), true)); CHECK(Mixer_PlaySound(3, Get("test.stream.t24"), true));
    for(int i = 0; i < 60; i++) Frame(400, true);
    uint32_t Before = RamDisk_ReadBytes, Most = 0, Last = RamDisk_ReadBytes;
    for(int i = 0; i < 600; i++) { Frame(400, true); if(RamDisk_ReadBytes - Last > Most) Most = RamDisk_ReadBytes - Last; Last = RamDisk_ReadBytes; }
    printf("  four streams: %u B read per frame on average, at most %u B\n", (RamDisk_ReadBytes - Before) / 600, Most);
    (void)ReadBytes;
}

int main(void)
{
    S24 = Load("S24.DSA"); S12 = Load("S12.DSA"); S8 = Load("S8.DSA"); T24 = Load("T24.DSA"); T24B = Load("T24B.DSA"); SHORT = Load("SHORT.DSA");
    P24 = Load("P24.DSA"); P12 = Load("P12.DSA"); P8 = Load("P8.DSA");
    P24Once = LoadWant("P24.ONCE"); P24Loop = LoadWant("P24.LOOP"); P12Once = LoadWant("P12.ONCE"); P12Loop = LoadWant("P12.LOOP");
    P8Once = LoadWant("P8.ONCE"); P8Loop = LoadWant("P8.LOOP");
    S24Once = LoadWant("S24.ONCE"); S24Loop = LoadWant("S24.LOOP"); S12Once = LoadWant("S12.ONCE"); S12Loop = LoadWant("S12.LOOP");
    S8Once = LoadWant("S8.ONCE"); S8Loop = LoadWant("S8.LOOP"); T24Once = LoadWant("T24.ONCE"); T24Loop = LoadWant("T24.LOOP"); ShortOnce = LoadWant("SHORT.ONCE");
    TestWhichStream();
    TestRates();
    TestTwoChannels();
    TestStall();
    TestSlowFrames();
    TestHostWrites();
    TestRewriteSame();
    TestChanges();
    TestRestart();
    TestClose();
    TestCost();
    printf(Failures ? "STREAM TESTS FAILED: %d\n" : "all stream tests passed\n", Failures);
    return Failures != 0;
}
