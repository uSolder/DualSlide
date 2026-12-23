/* PC tests of fat_reader.c on a RAM disk. */
#include "fat_reader.h"
#include "fat_format.h"
#include "fsck.h"
#include "ramdisk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int Failures;
#define CHECK(c) do { if(!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); Failures++; } } while(0)

static uint8_t Image0[RAMDISK_BLOCKS][DISK_BLOCK_SIZE];
static uint8_t Buffer[200000], Buffer2[200000];

static void Pattern(uint8_t *Out, uint32_t Size, uint32_t Seed)
{
    for(uint32_t i = 0; i < Size; i++) { Seed = Seed * 1103515245u + 12345u; Out[i] = (uint8_t)(Seed >> 16); }
}

static bool MemorySource(void *Context, uint32_t Offset, void *Data, uint32_t Size)
{
    memcpy(Data, (uint8_t *)Context + Offset, Size);
    return true;
}

static void Name11(const char *Name, char Out[11])
{
    const char *dot = strchr(Name, '.');
    memset(Out, ' ', 11);
    memcpy(Out, Name, dot ? (size_t)(dot - Name) : strlen(Name));
    if(dot) memcpy(Out + 8, dot + 1, strlen(dot + 1));
}

static bool Create(const FAT_DirectoryTypeDef *Dir, const char *Name, uint32_t Size, uint32_t Seed)
{
    char Short[11];
    FAT_FileTypeDef File;
    Name11(Name, Short);
    Pattern(Buffer, Size, Seed);
    return FAT_CreateFileFrom(Dir, Short, 0x20, Size, MemorySource, Buffer, &File, NULL);
}

static bool Matches(const char *Path, uint32_t Size, uint32_t Seed)
{
    long n = FsckRead(Path, Buffer2, sizeof(Buffer2));
    Pattern(Buffer, Size, Seed);
    return n == (long)Size && memcmp(Buffer, Buffer2, Size) == 0;
}

static void Clean(const char *Where)
{
    uint32_t Lost, Long; char Problem[100];
    int r = Fsck(&Lost, &Long, Problem);
    if(r || Lost || Long || FsckFatCopiesDiffer) { printf("FAIL %s: fsck %d %s lost %u long %u copies %d\n", Where, r, Problem, Lost, Long, FsckFatCopiesDiffer); Failures++; }
}

static void TestBasics(void)
{
    FAT_DirectoryTypeDef Assets;
    FAT_FileTypeDef File;
    uint32_t Entry, Total, Free0, Free1;
    char Name[16], Short[11];

    CHECK(FATFormat_Format("DUALSLIDE", 0x1234));
    CHECK(FAT_Mount());
    CHECK(FAT_GetSpace(&Total, &Free0));
    printf("disk: %u bytes in files, %u clusters of %u bytes\n", Total, Total / FAT_GetClusterBytes(), FAT_GetClusterBytes());
    CHECK(!FAT_OpenDirectory("ASSETS", &Assets));
    Name11("ASSETS", Short);
    CHECK(FAT_CreateDirectory(Short, &Assets));
    CHECK(FAT_OpenDirectory("assets", &Assets));
    Clean("after ASSETS");

    /* 40 files: the folder grows past one cluster twice. Sizes 0 to 20 KB. */
    for(int i = 0; i < 40; i++)
    {
        sprintf(Name, "F%07d.DSA", i);
        CHECK(Create(&Assets, Name, (uint32_t)(i * 517) % 20000, i));
    }
    Clean("after 40 files");
    for(int i = 0; i < 40; i++)
    {
        char Path[32];
        sprintf(Name, "F%07d.DSA", i); sprintf(Path, "ASSETS/%s", Name);
        CHECK(Matches(Path, (uint32_t)(i * 517) % 20000, i));
        CHECK(FAT_FindFileIn(&Assets, Name, &File, &Entry));
        CHECK(File.Size == (uint32_t)(i * 517) % 20000);
        if(File.Size) { CHECK(FAT_Read(&File, 0, Buffer2, File.Size)); Pattern(Buffer, File.Size, i); CHECK(memcmp(Buffer, Buffer2, File.Size) == 0); }
    }

    /* Rename, then delete every other file, then everything. */
    CHECK(FAT_FindFileIn(&Assets, "F0000003.DSA", &File, &Entry));
    Name11("RENAMED.DSA", Short);
    CHECK(FAT_RenameIn(&Assets, Entry, Short));
    CHECK(!FAT_FindFileIn(&Assets, "F0000003.DSA", &File, &Entry));
    CHECK(FAT_FindFileIn(&Assets, "RENAMED.DSA", &File, &Entry));
    CHECK(Matches("ASSETS/RENAMED.DSA", 3 * 517, 3));
    for(int i = 0; i < 40; i += 2) { sprintf(Name, "F%07d.DSA", i); CHECK(FAT_FindFileIn(&Assets, Name, &File, &Entry)); CHECK(FAT_DeleteFileIn(&Assets, Entry)); }
    Clean("after deleting half");
    /* Deleted entries are reused. */
    CHECK(Create(&Assets, "AGAIN.DSA", 3000, 99));
    CHECK(Matches("ASSETS/AGAIN.DSA", 3000, 99));
    Clean("after reuse");

    /* Truncate a root file. */
    CHECK(Create(&(FAT_DirectoryTypeDef){0}, "GAME.DSG", 9000, 7));
    CHECK(FAT_GetSpace(&Total, &Free0));
    CHECK(FAT_FindFile("GAME.DSG", &File, &Entry));
    CHECK(FAT_TruncateIn(&(FAT_DirectoryTypeDef){0}, Entry, 1000));
    CHECK(FAT_GetSpace(&Total, &Free1));
    CHECK(Free1 - Free0 == (18 - 2) * 512);
    CHECK(Matches("GAME.DSG", 1000, 7) || (Pattern(Buffer, 9000, 7), FsckRead("GAME.DSG", Buffer2, sizeof(Buffer2)) == 1000 && !memcmp(Buffer, Buffer2, 1000)));
    CHECK(!FAT_TruncateIn(&(FAT_DirectoryTypeDef){0}, Entry, 2000));      /* Never longer */
    Clean("after truncate");

    /* A full disk: creating fails and leaves nothing behind. */
    CHECK(FAT_GetSpace(&Total, &Free0));
    CHECK(!Create(&Assets, "HUGE.DSA", Free0 + 1, 5));
    CHECK(FAT_GetSpace(&Total, &Free1));
    CHECK(Free0 == Free1);
    CHECK(!FAT_FindFileIn(&Assets, "HUGE.DSA", &File, &Entry));
    CHECK(Create(&Assets, "EXACT.DSA", Free0, 5));
    CHECK(FAT_GetSpace(&Total, &Free1));
    CHECK(Free1 == 0);
    Clean("after filling");
}

static void SetNext(uint32_t Cluster, uint32_t Value)  /* FAT12, both copies */
{
    const uint8_t *b = RamDisk[0];
    uint32_t reserved = b[14] | (b[15] << 8), spf = b[22] | (b[23] << 8), fats = b[16];
    for(uint32_t f = 0; f < fats; f++)
    {
        uint8_t *fat = RamDisk[reserved + f * spf];
        uint32_t o = Cluster + Cluster / 2;
        if(Cluster & 1) { fat[o] = (uint8_t)((fat[o] & 0x0F) | (Value << 4)); fat[o + 1] = (uint8_t)(Value >> 4); }
        else { fat[o] = (uint8_t)Value; fat[o + 1] = (uint8_t)((fat[o + 1] & 0xF0) | (Value >> 8)); }
    }
}

static void TestReclaim(void)
{
    FAT_DirectoryTypeDef Assets, Root = { 0 };
    FAT_FileTypeDef File, Other;
    uint32_t Entry, Freed, Lost, Long; char Problem[100], Short[11];

    CHECK(FATFormat_Format("DUALSLIDE", 0x1234));
    CHECK(FAT_Mount());
    Name11("ASSETS", Short);
    CHECK(FAT_CreateDirectory(Short, &Assets));
    CHECK(Create(&Assets, "A.DSA", 5000, 1));
    CHECK(Create(&Root, "B.DSG", 7000, 2));

    /* A write error part way gives back what it took. */
    {
        uint32_t Total, Before, After;
        CHECK(FAT_GetSpace(&Total, &Before));
        RamDisk_FailAfter = 12;
        CHECK(!Create(&Assets, "C.DSA", 9000, 3));
        RamDisk_FailAfter = -1;
        CHECK(FAT_Mount());
        CHECK(FAT_GetSpace(&Total, &After));
        CHECK(Before == After);
        Clean("after a failed create");
    }
    /* Lost clusters: a file whose directory entry is gone. */
    CHECK(Create(&Assets, "C.DSA", 9000, 3));
    CHECK(FAT_FindFileIn(&Assets, "C.DSA", &File, &Entry));
    CHECK(FAT_Mount());
    {
        FAT_DirectoryTypeDef A2;
        CHECK(FAT_OpenDirectory("ASSETS", &A2));
        const uint8_t *b = RamDisk[0];
        uint32_t data = (b[14] | (b[15] << 8)) + b[16] * (b[22] | (b[23] << 8)) + ((b[17] | (b[18] << 8)) * 32 + 511) / 512;
        RamDisk[data + (A2.FirstCluster - 2) + Entry / 16][(Entry % 16) * 32] = 0xE5;
    }
    CHECK(FAT_Mount());
    CHECK(Fsck(&Lost, &Long, Problem) == 0 && Lost > 0);
    CHECK(FAT_ReclaimLostClusters(&Freed));
    printf("reclaim: freed %u lost clusters\n", Freed);
    CHECK(Freed == Lost);
    Clean("after reclaiming lost");
    CHECK(Matches("ASSETS/A.DSA", 5000, 1) && Matches("B.DSG", 7000, 2));

    /* A chain that runs on past its size is cut back. */
    CHECK(FAT_FindFile("B.DSG", &File, &Entry));
    {
        const uint8_t *b = RamDisk[0];
        uint32_t root = (b[14] | (b[15] << 8)) + b[16] * (b[22] | (b[23] << 8));
        uint8_t *e = &RamDisk[root + Entry / 16][(Entry % 16) * 32];
        e[28] = 0xE8; e[29] = 0x03; e[30] = 0; e[31] = 0;   /* 1000 bytes */
    }
    CHECK(FAT_Mount());
    CHECK(Fsck(&Lost, &Long, Problem) == 0 && Long == 1);
    CHECK(FAT_ReclaimLostClusters(&Freed));
    CHECK(Freed == 12);
    Clean("after cutting back");

    /* Two files sharing a cluster: nothing may change. */
    CHECK(FAT_FindFile("B.DSG", &File, &Entry));
    CHECK(FAT_FindFileIn(&Assets, "A.DSA", &Other, &Entry));
    SetNext(File.FirstCluster, Other.FirstCluster);         /* B's second cluster is A's first */
    {
        const uint8_t *b = RamDisk[0];
        uint32_t root = (b[14] | (b[15] << 8)) + b[16] * (b[22] | (b[23] << 8));
        CHECK(FAT_FindFile("B.DSG", &File, &Entry));
        uint8_t *e = &RamDisk[root + Entry / 16][(Entry % 16) * 32];
        e[28] = 0x00; e[29] = 0x04;                          /* 1024 bytes: two clusters */
    }
    Create(&Root, "LOST.TMP", 1, 1);                         /* Something to free, if it wrongly tried */
    CHECK(FAT_FindFile("LOST.TMP", &File, &Entry));
    {
        const uint8_t *b = RamDisk[0];
        uint32_t root = (b[14] | (b[15] << 8)) + b[16] * (b[22] | (b[23] << 8));
        RamDisk[root + Entry / 16][(Entry % 16) * 32] = 0xE5; /* Its entry gone, its cluster lost */
    }
    memcpy(Image0, RamDisk, sizeof(RamDisk));
    CHECK(FAT_Mount());
    CHECK(!FAT_ReclaimLostClusters(&Freed));
    CHECK(memcmp(Image0, RamDisk, sizeof(RamDisk)) == 0);

    /* A chain broken by a free cluster: nothing may change either. */
    CHECK(FATFormat_Format("DUALSLIDE", 0x1234));
    CHECK(FAT_Mount());
    CHECK(Create(&Root, "B.DSG", 7000, 2));
    Create(&Root, "LOST.TMP", 1, 1);
    CHECK(FAT_FindFile("LOST.TMP", &File, &Entry));
    {
        const uint8_t *b = RamDisk[0];
        uint32_t root = (b[14] | (b[15] << 8)) + b[16] * (b[22] | (b[23] << 8));
        RamDisk[root + Entry / 16][(Entry % 16) * 32] = 0xE5;
    }
    CHECK(FAT_FindFile("B.DSG", &File, &Entry));
    SetNext(File.FirstCluster + 3, 0);
    memcpy(Image0, RamDisk, sizeof(RamDisk));
    CHECK(FAT_Mount());
    CHECK(!FAT_ReclaimLostClusters(&Freed));
    CHECK(memcmp(Image0, RamDisk, sizeof(RamDisk)) == 0);
}

/* The steps of installing one asset and cutting back its game, as bundle_install.c does them. */
static void InstallSteps(void)
{
    FAT_DirectoryTypeDef Assets, Root = { 0 };
    FAT_FileTypeDef File;
    uint32_t Entry; char Short[11];

    if(!FAT_OpenDirectory("ASSETS", &Assets))
    {
        Name11("ASSETS", Short);
        if(!FAT_CreateDirectory(Short, &Assets)) return;
    }
    if(!Create(&Assets, "AFCFB2E2.NEW", 7000, 42)) return;
    if(FAT_FindFileIn(&Assets, "AFCFB2E2.DSA", &File, &Entry) && !FAT_DeleteFileIn(&Assets, Entry)) return;
    if(!FAT_FindFileIn(&Assets, "AFCFB2E2.NEW", &File, &Entry)) return;
    Name11("AFCFB2E2.DSA", Short);
    if(!FAT_RenameIn(&Assets, Entry, Short)) return;
    if(!FAT_FindFile("GAME.DSG", &File, &Entry)) return;
    (void)FAT_TruncateIn(&Root, Entry, 4000);
}

static void TestPowerCuts(int WithAssets)
{
    FAT_DirectoryTypeDef Assets, Root = { 0 };
    uint32_t Count, Freed, Lost, Long, Bad = 0; char Problem[100], Short[11];

    CHECK(FATFormat_Format("DUALSLIDE", 0x1234));
    CHECK(FAT_Mount());
    if(WithAssets)
    {
        Name11("ASSETS", Short);
        CHECK(FAT_CreateDirectory(Short, &Assets));
        for(int i = 0; i < 15; i++) { char n[16]; sprintf(n, "X%d.DSA", i); CHECK(Create(&Assets, n, 600, i)); } /* Folder full: it must grow */
        CHECK(Create(&Assets, "AFCFB2E2.DSA", 3000, 41));
    }
    CHECK(Create(&Root, "GAME.DSG", 9000, 7));
    memcpy(Image0, RamDisk, sizeof(RamDisk));

    RamDisk_StartLog();
    InstallSteps();
    RamDisk_StopLog();
    Count = RamDisk_LogCount;
    {
        uint32_t Writes = 0;
        for(uint32_t i = 0; i < Count; i++) Writes += !RamDisk_Log[i].Flush;
        printf("power cuts (%s): %u writes\n", WithAssets ? "ASSETS exists, full" : "no ASSETS", Writes);
    }

    for(uint32_t Cut = 0; Cut <= Count; Cut++)
    {
        memcpy(RamDisk, Image0, sizeof(RamDisk));
        for(uint32_t i = 0; i < Cut; i++) if(!RamDisk_Log[i].Flush) memcpy(RamDisk[RamDisk_Log[i].Block], RamDisk_Log[i].Data, DISK_BLOCK_SIZE);

        /* Usable as it stands: the game whole at either size, the asset old or new. */
        if(Fsck(&Lost, &Long, Problem)) { printf("FAIL cut %u: %s\n", Cut, Problem); Failures++; Bad++; continue; }
        {
            long n = FsckRead("GAME.DSG", Buffer2, sizeof(Buffer2));
            Pattern(Buffer, 9000, 7);
            if(!((n == 9000 || n == 4000) && !memcmp(Buffer, Buffer2, (size_t)n))) { printf("FAIL cut %u: game\n", Cut); Failures++; Bad++; }
            long a = FsckRead("ASSETS/AFCFB2E2.DSA", Buffer2, sizeof(Buffer2));
            long b = FsckRead("ASSETS/AFCFB2E2.NEW", Buffer2 + 100000, 100000);
            int oldOk = a == 3000 && (Pattern(Buffer, 3000, 41), !memcmp(Buffer, Buffer2, 3000));
            int newOk = a == 7000 && (Pattern(Buffer, 7000, 42), !memcmp(Buffer, Buffer2, 7000));
            int newPending = b == 7000 && (Pattern(Buffer, 7000, 42), !memcmp(Buffer, Buffer2 + 100000, 7000));
            /* Between delete and rename only the .NEW copy exists; the firmware completes it at start-up. */
            if(!(oldOk || newOk || (a == -1 && (newPending || !WithAssets)))) { printf("FAIL cut %u: asset a=%ld b=%ld\n", Cut, a, b); Failures++; Bad++; }
        }

        /* After recovery: nothing lost, nothing running on. */
        CHECK(FAT_Mount());
        if(!FAT_ReclaimLostClusters(&Freed)) { printf("FAIL cut %u: reclaim refused\n", Cut); Failures++; Bad++; continue; }
        if(Fsck(&Lost, &Long, Problem) || Lost || Long) { printf("FAIL cut %u: after reclaim lost %u long %u %s\n", Cut, Lost, Long, Problem); Failures++; Bad++; }
    }
    printf("power cuts: %u cut points checked, %u bad\n", Count + 1, Bad);
}

int main(void)
{
    TestBasics();
    TestReclaim();
    TestPowerCuts(1);
    TestPowerCuts(0);
    printf(Failures ? "%d FAILURES\n" : "all FAT tests passed\n", Failures);
    return Failures != 0;
}
