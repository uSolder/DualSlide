/*
 * The real disk.c on a fake Flash laid out as update/flash_layout.h says:
 * two 512 KB banks of 8 KB sectors, DRIVE_2 in bank 1 and DRIVE_1 in bank 2.
 *
 * Power is cut at every Flash operation of a run of writes. A cut program
 * leaves its Flash word torn; a cut erase leaves the sector torn. Torn words
 * are modelled two ways:
 *   - garbage: reading one gives random bytes (the ECC happened to match);
 *   - ECC:     reading one is a double ECC error. On the device that is a bus
 *              fault, which FlashController_Read() now turns into
 *              FLASH_CONTROLLER_RESULT_IO_ERROR; so does this fake.
 * After each cut the disk is started again and must hold, group by group,
 * either what it held before the interrupted write or what was written.
 */
#include "disk.h"
#include "flash_controller.h"
#include "flash_layout.h"
#include "system_time.h"
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int Failures;
#define CHECK(c) do { if(!(c)) { printf("  FAILED line %d: %s\n", __LINE__, #c); Failures++; } } while(0)

/* ------------------------------------------------------------------------ */
/* Fake Flash                                                               */

#define S_(x) #x
#define S(x) S_(x)
/* The two banks, with the linker script's disk symbols inside them. (mingw32 adds a leading underscore.) */
__asm__(".bss\n.balign 8192\n"
        ".globl _FakeBank1\n_FakeBank1:\n"
        ".space " S(FLASH_LAYOUT_DRIVE_2_ADDRESS - FLASH_LAYOUT_BANK_1_ADDRESS) "\n"
        ".globl ___disk_flash_2_start__\n___disk_flash_2_start__:\n"
        ".space " S(FLASH_LAYOUT_DRIVE_2_SIZE) "\n"
        ".globl ___disk_flash_2_end__\n___disk_flash_2_end__:\n"
        ".space " S(FLASH_LAYOUT_BANK_1_ADDRESS + FLASH_LAYOUT_BANK_SIZE - FLASH_LAYOUT_DRIVE_2_ADDRESS - FLASH_LAYOUT_DRIVE_2_SIZE) "\n"
        ".globl _FakeBank2\n_FakeBank2:\n"
        ".globl ___disk_flash_start__\n___disk_flash_start__:\n"
        ".space " S(FLASH_LAYOUT_DRIVE_1_SIZE) "\n"
        ".globl ___disk_flash_end__\n___disk_flash_end__:\n"
        ".space " S(FLASH_LAYOUT_BANK_SIZE - FLASH_LAYOUT_DRIVE_1_SIZE) "\n.text\n");
extern uint8_t FakeBank1[], FakeBank2[];

#define SECTOR 8192U
#define WORD 16U
#define SECTORS_PER_BANK (FLASH_LAYOUT_BANK_SIZE / SECTOR)
#define WORDS_PER_BANK (FLASH_LAYOUT_BANK_SIZE / WORD)
enum { ERASED, PROGRAMMED, TORN, WEAK };   /* WEAK: reads right, with a corrected single-bit error */
static uint8_t State[2][WORDS_PER_BANK];
static uint32_t EraseCount[2][SECTORS_PER_BANK];

static bool Corrected;
static uint32_t TornReads;
bool FlashController_TakeCorrectedError(void) { bool c = Corrected; Corrected = false; return c; }
static bool FaultModel;           /* Torn words fault when read, rather than giving garbage */
static long CutAt = -1;           /* Operations left before power is cut; -1 never */
static long Operations;
static jmp_buf PowerCut;
static uint32_t Bank1Operations, Bank2Operations, ProgramOverUsed;

static bool Locate(uintptr_t Address, size_t Size, int *Bank, size_t *Offset)
{
    for(int b = 0; b < 2; b++)
    {
        uintptr_t Start = (uintptr_t)(b ? FakeBank2 : FakeBank1);
        if(Address >= Start && Address + Size <= Start + FLASH_LAYOUT_BANK_SIZE) { *Bank = b; *Offset = Address - Start; return true; }
    }
    return false;
}
/* Counts an operation; true when power goes now. */
static bool Tick(void) { Operations++; if(CutAt >= 0 && CutAt-- == 0) return true; return false; }

FlashController_ResultTypeDef FlashController_Init(FlashController_HandleTypeDef *C)
{
    C->FlashStartAddress = (uintptr_t)FakeBank1; C->FlashSizeBytes = 2 * FLASH_LAYOUT_BANK_SIZE;
    C->SectorCount = 2 * SECTORS_PER_BANK; C->ProgramUnitBytes = WORD;
    return FLASH_CONTROLLER_RESULT_OK;
}
FlashController_ResultTypeDef FlashController_GetSectorInformation(const FlashController_HandleTypeDef *C, size_t Sector, FlashController_SectorInformationTypeDef *I)
{
    if(Sector >= C->SectorCount) return FLASH_CONTROLLER_RESULT_INVALID_ARGUMENT;
    I->StartAddress = (uintptr_t)(Sector < SECTORS_PER_BANK ? FakeBank1 + Sector * SECTOR : FakeBank2 + (Sector - SECTORS_PER_BANK) * SECTOR);
    I->SizeBytes = SECTOR;
    return FLASH_CONTROLLER_RESULT_OK;
}
static void Torn(int b, size_t Offset, size_t Size)
{
    for(size_t o = Offset; o < Offset + Size; o += WORD) State[b][o / WORD] = TORN;
}
FlashController_ResultTypeDef FlashController_Read(const FlashController_HandleTypeDef *C, uintptr_t Address, void *Data, size_t Size)
{
    int b; size_t Offset; (void)C;
    if(!Locate(Address, Size, &b, &Offset)) return FLASH_CONTROLLER_RESULT_INVALID_ARGUMENT;
    memcpy(Data, (const void *)Address, Size);
    for(size_t o = Offset / WORD * WORD; o < Offset + Size; o += WORD)
    {
        if(State[b][o / WORD] == WEAK) { Corrected = true; continue; }
        if(State[b][o / WORD] != TORN) continue;
        TornReads++;
        if(FaultModel) return FLASH_CONTROLLER_RESULT_IO_ERROR;
        for(size_t i = 0; i < WORD; i++) if(o + i >= Offset && o + i < Offset + Size) ((uint8_t *)Data)[o + i - Offset] = (uint8_t)rand();
    }
    return FLASH_CONTROLLER_RESULT_OK;
}
FlashController_ResultTypeDef FlashController_Verify(const FlashController_HandleTypeDef *C, uintptr_t Address, const void *Data, size_t Size)
{
    static uint8_t Buffer[SECTOR];
    FlashController_ResultTypeDef r = FlashController_Read(C, Address, Buffer, Size);
    if(r != FLASH_CONTROLLER_RESULT_OK) return r;
    return memcmp(Buffer, Data, Size) ? FLASH_CONTROLLER_RESULT_VERIFY_ERROR : FLASH_CONTROLLER_RESULT_OK;
}
FlashController_ResultTypeDef FlashController_Program(FlashController_HandleTypeDef *C, uintptr_t Address, const void *Data, size_t Size)
{
    int b; size_t Offset; (void)C;
    if(!Locate(Address, Size, &b, &Offset)) return FLASH_CONTROLLER_RESULT_INVALID_ARGUMENT;
    if(Offset % WORD || Size % WORD) return FLASH_CONTROLLER_RESULT_ALIGNMENT_ERROR;
    (b ? &Bank2Operations : &Bank1Operations)[0]++;
    /* One cut point per call: the words before a random one are programmed, that one is torn. */
    long TornWord = Tick() ? (long)(rand() % (Size / WORD)) : -1;
    for(size_t o = 0; o < Size; o += WORD)
    {
        size_t w = (Offset + o) / WORD;
        if(State[b][w] != ERASED) { ProgramOverUsed++; return FLASH_CONTROLLER_RESULT_IO_ERROR; }   /* Never program a word twice, even one cut short */
        if((long)(o / WORD) == TornWord)
        {
            uint8_t *p = (uint8_t *)Address + o;
            for(size_t i = 0; i < WORD; i++) p[i] = ((const uint8_t *)Data)[o + i] | (uint8_t)rand();
            State[b][w] = TORN;
            longjmp(PowerCut, 1);
        }
        memcpy((uint8_t *)Address + o, (const uint8_t *)Data + o, WORD);
        State[b][w] = PROGRAMMED;
    }
    return FLASH_CONTROLLER_RESULT_OK;
}
FlashController_ResultTypeDef FlashController_EraseSector(FlashController_HandleTypeDef *C, size_t Sector)
{
    FlashController_SectorInformationTypeDef I; int b = 0; size_t Offset = 0;
    if(FlashController_GetSectorInformation(C, Sector, &I) != FLASH_CONTROLLER_RESULT_OK) return FLASH_CONTROLLER_RESULT_INVALID_ARGUMENT;
    Locate(I.StartAddress, SECTOR, &b, &Offset);
    (b ? &Bank2Operations : &Bank1Operations)[0]++;
    if(Tick())
    {
        /* Cut part way: some words erased, the rest unreadable. */
        size_t Split = (size_t)(rand() % (SECTOR / WORD)) * WORD;
        memset((uint8_t *)I.StartAddress, 0xFF, Split); for(size_t o = 0; o < Split; o += WORD) State[b][(Offset + o) / WORD] = ERASED;
        Torn(b, Offset + Split, SECTOR - Split);
        longjmp(PowerCut, 1);
    }
    memset((uint8_t *)I.StartAddress, 0xFF, SECTOR);
    memset(&State[b][Offset / WORD], ERASED, SECTOR / WORD);
    EraseCount[b][Offset / SECTOR]++;
    return FLASH_CONTROLLER_RESULT_OK;
}
bool FlashController_IsBusy(const FlashController_HandleTypeDef *C) { (void)C; return false; }

static uint32_t Now;
uint32_t SystemTime_GetMilliseconds(void) { return Now; }

static void EraseAll(void)
{
    memset(FakeBank1, 0xFF, FLASH_LAYOUT_BANK_SIZE); memset(FakeBank2, 0xFF, FLASH_LAYOUT_BANK_SIZE);
    memset(State, ERASED, sizeof(State)); memset(EraseCount, 0, sizeof(EraseCount));
}

/* ------------------------------------------------------------------------ */
/* Model                                                                    */

#define BLOCKS_PER_GROUP (SECTOR / DISK_BLOCK_SIZE)
#define MAX_BLOCKS 2048
static uint8_t Model[MAX_BLOCKS][DISK_BLOCK_SIZE], Before[MAX_BLOCKS][DISK_BLOCK_SIZE];
static uint32_t Blocks;

/* Starts the disk: 1 if it started, 0 if not (see Disk_GetStatus()). */
static int Boot(void)
{
    CutAt = -1;
    return Disk_Init() ? 1 : 0;
}
static bool ReadAll(uint8_t (*Out)[DISK_BLOCK_SIZE])
{
    for(uint32_t b = 0; b < Blocks; b += BLOCKS_PER_GROUP) if(!Disk_Read(b, Out[b], BLOCKS_PER_GROUP)) return false;
    return true;
}

/* One step of the workload: a few writes in one or more groups, then a flush. */
static uint32_t Seed;
static uint32_t Next(void) { Seed = Seed * 1103515245U + 12345U; return Seed >> 8; }
static void StepData(uint32_t Step, uint32_t *First, uint32_t *Count, uint8_t *Data)
{
    Seed = Step * 2654435761U + 7;
    uint32_t Kind = Next() % 4;
    *Count = Kind == 0 ? BLOCKS_PER_GROUP : Kind == 1 ? 1 + Next() % 3 : Kind == 2 ? BLOCKS_PER_GROUP + 5 : 1;
    *First = Kind == 0 ? (Next() % (Blocks / BLOCKS_PER_GROUP)) * BLOCKS_PER_GROUP : Next() % (Blocks - *Count);
    if(Step % 9 == 4) *First = 0;   /* A hot spot, like a FAT */
    for(uint32_t i = 0; i < *Count * DISK_BLOCK_SIZE; i++) Data[i] = (uint8_t)(Next() + Step);
}
static uint8_t StepBuffer[(BLOCKS_PER_GROUP * 2 + 8) * DISK_BLOCK_SIZE];
static bool RunStep(uint32_t Step)
{
    uint32_t First, Count;
    StepData(Step, &First, &Count, StepBuffer);
    if(!Disk_Write(First, StepBuffer, Count)) return false;
    if(Step % 3 == 0) { /* split in two writes */ }
    if(!Disk_Flush()) return false;
    memcpy(Model[First], StepBuffer, Count * DISK_BLOCK_SIZE);
    return true;
}

/* ------------------------------------------------------------------------ */

static void TestGeometry(void)
{
    printf("geometry\n");
    EraseAll();
    CHECK(Boot() == 1);
    Blocks = Disk_GetBlockCount();
    printf("  %u blocks of %u B (%u groups of %u blocks); drive 1 at bank 2 +0x%X, drive 2 at bank 1 +0x%X\n", Blocks, DISK_BLOCK_SIZE, Blocks / BLOCKS_PER_GROUP,
           BLOCKS_PER_GROUP, (unsigned)(FLASH_LAYOUT_DRIVE_1_ADDRESS - FLASH_LAYOUT_BANK_2_ADDRESS), (unsigned)(FLASH_LAYOUT_DRIVE_2_ADDRESS - FLASH_LAYOUT_BANK_1_ADDRESS));
    CHECK(Blocks == 1232);
    static uint8_t All[MAX_BLOCKS][DISK_BLOCK_SIZE];
    CHECK(ReadAll(All));
    bool Zero = true; for(uint32_t b = 0; b < Blocks; b++) for(int i = 0; i < DISK_BLOCK_SIZE; i++) Zero &= All[b][i] == 0;
    CHECK(Zero);
    /* The map is in bank 2: sector 0 and 1 of drive 1. */
    CHECK(State[1][0] == PROGRAMMED && State[0][(FLASH_LAYOUT_DRIVE_2_ADDRESS - FLASH_LAYOUT_BANK_1_ADDRESS) / WORD] == ERASED);
    /* Every block written and read back, across both banks. */
    for(uint32_t b = 0; b < Blocks; b++) { memset(Model[b], 0, DISK_BLOCK_SIZE); for(int i = 0; i < 8; i++) Model[b][i] = (uint8_t)(b >> (i % 2 * 8)) ^ (uint8_t)i; }
    CHECK(Disk_Write(0, Model[0], Blocks) && Disk_Flush());
    CHECK(Boot() == 1 && ReadAll(All) && memcmp(All, Model, Blocks * DISK_BLOCK_SIZE) == 0);
    uint32_t Bank1Used = 0; for(uint32_t s = 0; s < SECTORS_PER_BANK; s++) Bank1Used += EraseCount[0][s] != 0;
    printf("  whole disk written and read back after a restart; %u of %u bank 1 sectors in use (77 groups in 78 sectors leave one free)\n", Bank1Used, FLASH_LAYOUT_DRIVE_2_SIZE / SECTOR);
    CHECK(Bank1Used == FLASH_LAYOUT_DRIVE_2_SIZE / SECTOR - 1);
    CHECK(!Disk_Write(Blocks, Model[0], 1) && !Disk_Read(Blocks - 1, All[0], 2));
}

/* A drive from firmware 1.1 (one region of 62 sectors in bank 2): it starts empty, not misread. */
static void TestOldGeometry(void)
{
    printf("a drive made by firmware 1.1\n");
    EraseAll();
    /* 1.1's map header: 59 groups, 60 data sectors, then records mapping groups 0..58 to data sectors 0..58, filled with 0xA5. */
    extern uint32_t TestCrc(const void *, size_t);
    uint32_t h[4] = { 0x4D4B5344UL, 7, 59 | (60U << 16), 0 }; h[3] = TestCrc(h, 12);
    memcpy(FakeBank2, h, 16); State[1][0] = PROGRAMMED;
    for(uint32_t g = 0; g < 59; g++)
    {
        uint32_t r[4] = { 0x524B5344UL, g | (g << 16), 0, 0 }; r[3] = TestCrc(r, 12);
        memcpy(FakeBank2 + 16 + g * 16, r, 16); State[1][1 + g] = PROGRAMMED;
        memset(FakeBank2 + (2 + g) * SECTOR, 0xA5, SECTOR); memset(&State[1][(2 + g) * SECTOR / WORD], PROGRAMMED, SECTOR / WORD);
    }
    CHECK(Boot() == 1);
    static uint8_t All[MAX_BLOCKS][DISK_BLOCK_SIZE]; CHECK(ReadAll(All));
    bool Zero = true; for(uint32_t b = 0; b < Disk_GetBlockCount(); b++) for(int i = 0; i < DISK_BLOCK_SIZE; i++) Zero &= All[b][i] == 0;
    printf("  %u blocks, all zero (no FAT, so the firmware formats it): %d; status NEW: %d\n", Disk_GetBlockCount(), Zero, Disk_GetStatus() == DISK_STATUS_NEW);
    CHECK(Disk_GetBlockCount() == 1232 && Zero && Disk_GetStatus() == DISK_STATUS_NEW);
    /* Old data sectors still hold 0xA5, programmed: the disk erases before every program, so writing works. */
    memset(Model, 0, sizeof(Model));
    for(uint32_t s = 0; s < 400; s++) CHECK(RunStep(s));
    CHECK(Boot() == 1 && ReadAll(All) && memcmp(All, Model, Blocks * DISK_BLOCK_SIZE) == 0);
    printf("  400 writes after that, read back right after a restart\n");
}

/* Power cuts. A snapshot is the Flash and the model, with the disk not started. */
typedef struct { uint8_t Bank[2][FLASH_LAYOUT_BANK_SIZE]; uint8_t St[2][WORDS_PER_BANK]; uint8_t Model[MAX_BLOCKS][DISK_BLOCK_SIZE]; } Snapshot;
static Snapshot BaseShot, AfterShot;
static void Take(Snapshot *S) { memcpy(S->Bank[0], FakeBank1, FLASH_LAYOUT_BANK_SIZE); memcpy(S->Bank[1], FakeBank2, FLASH_LAYOUT_BANK_SIZE); memcpy(S->St, State, sizeof(State)); memcpy(S->Model, Model, sizeof(Model)); }
static void Put(const Snapshot *S) { memcpy(FakeBank1, S->Bank[0], FLASH_LAYOUT_BANK_SIZE); memcpy(FakeBank2, S->Bank[1], FLASH_LAYOUT_BANK_SIZE); memcpy(State, S->St, sizeof(State)); memcpy(Model, S->Model, sizeof(Model)); }

typedef struct { uint32_t Cuts, Old, New, Wrong, Failed, Unreadable, StoppedWorking; } Tally;
static uint8_t All[MAX_BLOCKS][DISK_BLOCK_SIZE], After[MAX_BLOCKS][DISK_BLOCK_SIZE];

/*
 * From snapshot S, runs steps From.. with power cut at operation Cut, starts
 * again and checks that every group is as before the cut step or as it left
 * it. 0: the run ended before Cut; 1: recovered (the disk is started and Model
 * is what it holds); -1: not.
 */
static int CutOnce(const Snapshot *S, uint32_t From, uint32_t Steps, long Cut, Tally *T, uint32_t *CutStep, const char *Label)
{
    Put(S);
    if(Boot() != 1) { T->Failed++; return -1; }
    volatile uint32_t Step = From; volatile bool WasCut = false;
    CutAt = Cut;
    if(setjmp(PowerCut)) WasCut = true;
    else for(; Step < From + Steps; Step++) if(!RunStep(Step)) { CutAt = -1; T->Failed++; return -1; }
    CutAt = -1;
    if(!WasCut) return 0;
    T->Cuts++;
    uint32_t First, Count; StepData(Step, &First, &Count, StepBuffer);
    memcpy(Before, Model, Blocks * DISK_BLOCK_SIZE);          /* RunStep updates Model only once a step is done */
    memcpy(After, Before, Blocks * DISK_BLOCK_SIZE); memcpy(After[First], StepBuffer, Count * DISK_BLOCK_SIZE);
    int b = Boot();
    if(b != 1)
    {
        if(Disk_GetStatus() == DISK_STATUS_UNREADABLE) { if(T->Unreadable++ < 3) printf("    %s cut %ld (step %u): drive unreadable\n", Label, Cut, Step); }
        else { T->Failed++; printf("    %s cut %ld: disk did not start\n", Label, Cut); }
        return -1;
    }
    if(!ReadAll(All)) { T->Failed++; printf("    %s cut %ld: a block can't be read\n", Label, Cut); return -1; }
    bool AnyNew = false, Bad = false;
    for(uint32_t g = 0; g < Blocks; g += BLOCKS_PER_GROUP)
    {
        bool IsOld = memcmp(All[g], Before[g], SECTOR) == 0, IsNew = memcmp(All[g], After[g], SECTOR) == 0;
        if(!IsOld && !IsNew) Bad = true;
        if(IsNew && !IsOld) AnyNew = true;
    }
    if(Bad) { if(T->Wrong++ < 3) printf("    %s cut %ld (step %u): a group is neither old nor new\n", Label, Cut, Step); return -1; }
    AnyNew ? T->New++ : T->Old++;
    memcpy(Model, All, Blocks * DISK_BLOCK_SIZE);
    *CutStep = Step;
    return 1;
}
/* After recovering: the cut step again and a few more, then a restart, all read back right. */
static void KeepsWorking(uint32_t Step, Tally *T)
{
    bool Ok = true;
    for(uint32_t t = Step; t < Step + 4 && Ok; t++) Ok = RunStep(t);
    Ok = Ok && Boot() == 1 && ReadAll(All) && memcmp(All, Model, Blocks * DISK_BLOCK_SIZE) == 0;
    if(!Ok && T->StoppedWorking++ < 3) printf("    the disk stopped working after recovering\n");
}
static void Report(const char *What, long Total, const Tally *T)
{
    printf("  %s: %ld operations, %u cuts: %u came back old, %u new; %u wrong, %u unreadable, %u failed, %u stopped working\n",
           What, Total, T->Cuts, T->Old, T->New, T->Wrong, T->Unreadable, T->Failed, T->StoppedWorking);
}

static void TestPowerCuts(bool Ecc, uint32_t Steps, uint32_t Prefill, bool Second)
{
    printf("power cut at every Flash operation of %u writes%s%s; torn words %s\n", Steps, Prefill ? " as the map sector fills" : "",
           Second ? ", and again at every operation after each restart" : "", Ecc ? "give double ECC errors" : "read as garbage");
    FaultModel = Ecc; ProgramOverUsed = 0; TornReads = 0;
    CutAt = -1;
    EraseAll(); CHECK(Boot() == 1); memset(Model, 0, sizeof(Model));
    for(uint32_t s = 0; s < Prefill; s++) CHECK(RunStep(1000000 + s));
    Take(&BaseShot);
    long Start = Operations;
    CHECK(Boot() == 1);
    for(uint32_t s = 0; s < Steps; s++) CHECK(RunStep(s));
    long Total = Operations - Start, Total2 = 0;
    Tally T1 = { 0 }, T2 = { 0 };
    for(long Cut = 0; Cut < Total; Cut++)
    {
        uint32_t Step;
        if(CutOnce(&BaseShot, 0, Steps, Cut, &T1, &Step, "first") != 1) continue;
        if(!Second) { KeepsWorking(Step, &T1); continue; }
        Take(&AfterShot);
        for(long Cut2 = 0; ; Cut2++)
        {
            uint32_t Step2; long Before2 = Operations;
            int r = CutOnce(&AfterShot, Step, 3, Cut2, &T2, &Step2, "second");
            if(r == 0) { break; }
            Total2++; (void)Before2;
            if(r == 1) KeepsWorking(Step2, &T2);
        }
    }
    Report("first cuts", Total, &T1);
    if(Second) Report("second cuts, during recovery", Total2, &T2);
    printf("  torn words read: %u; words programmed twice: %u\n", TornReads, ProgramOverUsed);
    CHECK(T1.Wrong == 0 && T1.Failed == 0 && T1.Unreadable == 0 && T1.StoppedWorking == 0);
    CHECK(T2.Wrong == 0 && T2.Failed == 0 && T2.Unreadable == 0 && T2.StoppedWorking == 0);
    CHECK(ProgramOverUsed == 0);
    FaultModel = false;
}

/* The map records in the active (first, uncompacted) map sector, in order. */
typedef struct { uint32_t Group, Sector, Word; } Rec;
static uint32_t MapRecords(Rec *R)
{
    uint32_t n = 0;
    for(uint32_t w = 1; w < SECTOR / WORD; w++)
    {
        uint32_t m[4]; memcpy(m, FakeBank2 + w * WORD, 16);
        if(m[0] == 0x524B5344UL && State[1][w] == PROGRAMMED) { R[n].Group = m[1] & 0xFFFF; R[n].Sector = m[1] >> 16; R[n].Word = w; n++; }
    }
    return n;
}
static uint32_t TotalErases(void) { uint32_t t = 0; for(int b = 0; b < 2; b++) for(uint32_t i = 0; i < SECTORS_PER_BANK; i++) t += EraseCount[b][i]; return t; }

/* Damaged words in the map: later records still count, and a lost record never shows another group's data. */
static void TestDamagedMap(void)
{
    printf("damaged map words (double ECC errors)\n");
    static Rec R[600];
    FaultModel = true;
    EraseAll(); CHECK(Boot() == 1); memset(Model, 0, sizeof(Model));
    for(uint32_t s = 0; s < 120; s++) CHECK(RunStep(s));
    uint32_t n = MapRecords(R);

    /* A record in the middle, with newer ones for the same group after it. */
    uint32_t k = 0;
    for(uint32_t i = 0; i < n && !k; i++) for(uint32_t j = i + 1; j < n; j++) if(R[j].Group == R[i].Group && j > i + 5) { k = i; break; }
    Take(&BaseShot);
    State[1][R[k].Word] = TORN;
    CHECK(Boot() == 1 && ReadAll(All));
    printf("  record %u of %u unreadable, newer ones for its group follow: everything reads right %d\n", k, n, memcmp(All, Model, Blocks * DISK_BLOCK_SIZE) == 0);
    CHECK(memcmp(All, Model, Blocks * DISK_BLOCK_SIZE) == 0);
    /* Writing on: new records go after the last word, never onto a used one. */
    ProgramOverUsed = 0;
    for(uint32_t s = 200; s < 230; s++) CHECK(RunStep(s));
    CHECK(Boot() == 1 && ReadAll(All) && memcmp(All, Model, Blocks * DISK_BLOCK_SIZE) == 0 && ProgramOverUsed == 0);

    /* The newest record of a group lost, and its previous sector since reused by another group. */
    Put(&BaseShot);
    int Found = -1;
    for(uint32_t i = 0; i < n && Found < 0; i++)
    {
        bool Last = true; for(uint32_t j = i + 1; j < n; j++) Last &= R[j].Group != R[i].Group;
        if(!Last) continue;
        int Prev = -1; for(uint32_t j = 0; j < i; j++) if(R[j].Group == R[i].Group) Prev = (int)R[j].Sector;
        if(Prev < 0) continue;
        for(uint32_t j = i + 1; j < n; j++) if(R[j].Sector == (uint32_t)Prev) { Found = (int)i; break; }
    }
    CHECK(Found >= 0);
    if(Found >= 0)
    {
        uint32_t H = R[Found].Group;
        State[1][R[Found].Word] = TORN;
        CHECK(Boot() == 1 && ReadAll(All));
        bool OthersRight = true, Zero = true, Foreign = false;
        for(uint32_t i = 0; i < SECTOR; i++) Zero &= All[H * BLOCKS_PER_GROUP + i / DISK_BLOCK_SIZE][i % DISK_BLOCK_SIZE] == 0;
        for(uint32_t g = 0; g < Blocks / BLOCKS_PER_GROUP; g++)
        {
            if(g == H) continue;
            OthersRight &= memcmp(All[g * BLOCKS_PER_GROUP], Model[g * BLOCKS_PER_GROUP], SECTOR) == 0;
            Foreign |= !Zero && memcmp(All[H * BLOCKS_PER_GROUP], Model[g * BLOCKS_PER_GROUP], SECTOR) == 0;   /* Zeros are no one's data */
        }
        printf("  group %u's newest record lost, its old sector reused: it reads as zeros %d, never another group's data %d; others right %d\n",
               H, Zero, !Foreign, OthersRight);
        CHECK(Zero && !Foreign && OthersRight);
    }
    FaultModel = false;
}

/* Neither map header readable: the disk is left alone until the person chooses to erase it. */
static void TestUnreadable(void)
{
    printf("neither map readable\n");
    FaultModel = true;
    EraseAll(); CHECK(Boot() == 1); memset(Model, 0, sizeof(Model));
    for(uint32_t s = 0; s < 600; s++) CHECK(RunStep(s));      /* Past a compaction: both maps have headers */
    State[1][0] = TORN; State[1][SECTOR / WORD] = TORN;
    Take(&BaseShot);
    uint32_t Erases = TotalErases();
    long Ops = Operations;
    int b = Boot();
    static uint8_t One[DISK_BLOCK_SIZE];
    bool Untouched = Operations == Ops && TotalErases() == Erases && memcmp(FakeBank2, BaseShot.Bank[1], FLASH_LAYOUT_BANK_SIZE) == 0;
    printf("  start: %s; status UNREADABLE %d; nothing written %d; no blocks %d\n", b ? "STARTED" : "refused", Disk_GetStatus() == DISK_STATUS_UNREADABLE,
           Untouched, Disk_GetBlockCount() == 0 && !Disk_Read(0, One, 1));
    CHECK(b == 0 && Disk_GetStatus() == DISK_STATUS_UNREADABLE && Untouched && Disk_GetBlockCount() == 0);
    CHECK(Boot() == 0);                                        /* Still so on the next start */
    CHECK(Disk_Erase() && Disk_GetStatus() == DISK_STATUS_NEW && Disk_GetBlockCount() == 1232);
    memset(Model, 0, sizeof(Model));
    CHECK(ReadAll(All) && memcmp(All, Model, Blocks * DISK_BLOCK_SIZE) == 0);
    for(uint32_t s = 0; s < 50; s++) CHECK(RunStep(s));
    CHECK(Boot() == 1 && Disk_GetStatus() == DISK_STATUS_READY && ReadAll(All) && memcmp(All, Model, Blocks * DISK_BLOCK_SIZE) == 0);
    printf("  after Disk_Erase(): empty, then 50 writes read back after a restart\n");
    CHECK(!Disk_Erase());                                      /* Not on a disk in use */
    FaultModel = false;
}

/* A corrected single-bit error: the group moves when rewritten, even with the same bytes. */
static void TestCorrected(void)
{
    printf("corrected single-bit errors\n");
    EraseAll(); CHECK(Boot() == 1); memset(Model, 0, sizeof(Model));
    static uint8_t Data[SECTOR]; for(uint32_t i = 0; i < SECTOR; i++) Data[i] = (uint8_t)(i * 7);
    CHECK(Disk_Write(3 * BLOCKS_PER_GROUP, Data, BLOCKS_PER_GROUP) && Disk_Flush());
    uint32_t e0 = TotalErases();
    CHECK(Disk_Write(5 * BLOCKS_PER_GROUP, Data, BLOCKS_PER_GROUP) && Disk_Flush());   /* Elsewhere, so the cache leaves group 3 */
    uint32_t e1 = TotalErases();
    CHECK(Disk_Write(3 * BLOCKS_PER_GROUP, Data, BLOCKS_PER_GROUP) && Disk_Flush());   /* Same bytes */
    uint32_t e2 = TotalErases();
    for(uint32_t w = 0; w < WORDS_PER_BANK; w++) if(State[1][w] == PROGRAMMED && w >= 2 * SECTOR / WORD) State[1][w] = WEAK;
    CHECK(Disk_Write(5 * BLOCKS_PER_GROUP, Data, 1) && Disk_Flush());
    uint32_t e3 = TotalErases();
    CHECK(Disk_Write(3 * BLOCKS_PER_GROUP, Data, BLOCKS_PER_GROUP) && Disk_Flush());   /* Same bytes, weak sector */
    uint32_t e4 = TotalErases();
    printf("  same bytes rewritten: %u erases; on a sector with a corrected bit: %u erase (moved)\n", e2 - e1, e4 - e3);
    CHECK(e1 - e0 == 1 && e2 == e1 && e4 - e3 == 1);
    CHECK(Boot() == 1);
}

/* Wear and map compaction over a long run with restarts. */
static void TestWear(uint32_t Steps, uint32_t RestartEvery)
{
    printf("wear over %u writes, restarting every %u\n", Steps, RestartEvery);
    EraseAll(); CHECK(Boot() == 1); memset(Model, 0, sizeof(Model));
    Bank1Operations = Bank2Operations = 0;
    static uint8_t All[MAX_BLOCKS][DISK_BLOCK_SIZE];
    for(uint32_t s = 0; s < Steps; s++)
    {
        CHECK(RunStep(s));
        if(RestartEvery && s % RestartEvery == RestartEvery - 1) CHECK(Boot() == 1);
    }
    CHECK(Boot() == 1 && ReadAll(All) && memcmp(All, Model, Blocks * DISK_BLOCK_SIZE) == 0);
    uint32_t Min = UINT32_MAX, Max = 0, Sum = 0, Map = EraseCount[1][0] + EraseCount[1][1];
    for(uint32_t d = 0; d < 78; d++)
    {
        uint32_t Sector = 2 + d;   /* Disk sectors: drive 1's 62, then drive 2's 18 */
        uint32_t e = Sector < 62 ? EraseCount[1][Sector] : EraseCount[0][(FLASH_LAYOUT_DRIVE_2_ADDRESS - FLASH_LAYOUT_BANK_1_ADDRESS) / SECTOR + Sector - 62];
        if(e < Min) { Min = e; }
        if(e > Max) { Max = e; }
        Sum += e;
    }
    printf("  data sector erases: min %u, max %u, mean %.1f; map sector erases %u; Flash operations bank 1 %u, bank 2 %u\n",
           Min, Max, Sum / 78.0, Map, Bank1Operations, Bank2Operations);
    CHECK(Min > 0 && Map > 0);
}

uint32_t TestCrc(const void *Data, size_t Size)
{
    const uint8_t *p = Data; uint32_t c = 0xFFFFFFFFU;
    for(size_t i = 0; i < Size; i++) { c ^= p[i]; for(int k = 0; k < 8; k++) c = (c >> 1) ^ ((c & 1) ? 0xEDB88320U : 0); }
    return ~c;
}

int main(int argc, char **argv)
{
    uint32_t Steps = argc > 1 ? (uint32_t)atoi(argv[1]) : 40;
    srand(1);
    TestGeometry();
    TestOldGeometry();
    TestDamagedMap();
    TestUnreadable();
    TestCorrected();
    TestPowerCuts(false, Steps, 0, false);
    TestPowerCuts(false, 30, 495, false);       /* Through a map compaction */
    TestPowerCuts(true, Steps, 0, true);
    TestPowerCuts(true, 30, 495, true);
    TestWear(20000, 0);
    TestWear(20000, 25);
    printf(Failures ? "FAILED: %d check(s)\n" : "all disk checks passed\n", Failures);
    return Failures != 0;
}
