/**
 * @file drive_info.c
 * @brief DSINFO.TXT (drive_info.h).
 */

#include "drive_info.h"

#include "chip.h"
#include "disk.h"
#include "fat_reader.h"
#include "firmware_version.h"

#include <stddef.h>
#include <string.h>

#define DRIVE_INFO_NAME                     "DSINFO.TXT"
#define DRIVE_INFO_SHORT_NAME               "DSINFO  TXT"
#define DRIVE_INFO_SIZE                     (DISK_BLOCK_SIZE)
#define DRIVE_INFO_PROBLEM_SIZE             (96U)

/* Marks DriveInfo_Kept as holding a problem to carry over a restart. */
#define DRIVE_INFO_KEPT_MAGIC               (0x4B505244UL)

static uint32_t DriveInfo_Block = UINT32_MAX;       /* The file's one block */
static bool DriveInfo_Live;                         /* Its contents are made as they are read */
static char DriveInfo_Problem[DRIVE_INFO_PROBLEM_SIZE];

/* Left alone by start-up and the bootloader, like the resume request (board.c). */
static volatile struct
{
    uint32_t Magic;
    char Problem[DRIVE_INFO_PROBLEM_SIZE];
} DriveInfo_Kept __attribute__((section(".noinit")));

/* -------------------------------------------------------------------------- */
/* The text                                                                   */
/* -------------------------------------------------------------------------- */

typedef struct
{
    char *Text;
    uint32_t Length;
} DriveInfo_WriterTypeDef;

static void DriveInfo_Put(DriveInfo_WriterTypeDef *Writer, const char *Text)
{
    while((*Text != '\0') && (Writer->Length < (DRIVE_INFO_SIZE - 2U)))
    {
        Writer->Text[Writer->Length++] = *Text++;
    }
}

static void DriveInfo_PutNumber(DriveInfo_WriterTypeDef *Writer, uint32_t Value)
{
    char Digits[11];
    uint32_t Count = 0U;

    do
    {
        Digits[Count++] = (char)('0' + (Value % 10U));
        Value /= 10U;
    } while(Value != 0U);

    while(Count != 0U)
    {
        const char Digit[2] = { Digits[--Count], '\0' };
        DriveInfo_Put(Writer, Digit);
    }
}

static void DriveInfo_PutHex(DriveInfo_WriterTypeDef *Writer, uint32_t Value)
{
    static const char Hex[] = "0123456789ABCDEF";
    char Text[9];

    for(uint32_t Index = 0U; Index < 8U; Index++)
    {
        Text[Index] = Hex[(Value >> (28U - (Index * 4U))) & 0x0FU];
    }

    Text[8] = '\0';
    DriveInfo_Put(Writer, Text);
}

/* The whole file: the lines, then spaces up to its fixed size, and a final line break. */
static void DriveInfo_Build(uint8_t Block[DRIVE_INFO_SIZE])
{
    DriveInfo_WriterTypeDef Writer = { (char *)Block, 0U };
    uint32_t TotalBytes;
    uint32_t FreeBytes;

    DriveInfo_Put(&Writer, "DualSlide\r\nfirmware=");
    DriveInfo_PutNumber(&Writer, FIRMWARE_VERSION_MAJOR);
    DriveInfo_Put(&Writer, ".");
    DriveInfo_PutNumber(&Writer, FIRMWARE_VERSION_MINOR);
    DriveInfo_Put(&Writer, ".");
    DriveInfo_PutNumber(&Writer, FIRMWARE_VERSION_PATCH);
    DriveInfo_Put(&Writer, "\r\nserial=");
    DriveInfo_PutHex(&Writer, Chip_GetSerialNumber());
    DriveInfo_Put(&Writer, "\r\n");

    if(FAT_GetSpace(&TotalBytes, &FreeBytes))
    {
        DriveInfo_Put(&Writer, "drive_bytes=");
        DriveInfo_PutNumber(&Writer, TotalBytes);
        DriveInfo_Put(&Writer, "\r\nfree_bytes=");
        DriveInfo_PutNumber(&Writer, FreeBytes);
        DriveInfo_Put(&Writer, "\r\n");
    }

    if(DriveInfo_Problem[0] != '\0')
    {
        DriveInfo_Put(&Writer, "update_problem=");
        DriveInfo_Put(&Writer, DriveInfo_Problem);
        DriveInfo_Put(&Writer, "\r\n");
    }

    memset(&Block[Writer.Length], ' ', DRIVE_INFO_SIZE - 2U - Writer.Length);
    Block[DRIVE_INFO_SIZE - 2U] = '\r';
    Block[DRIVE_INFO_SIZE - 1U] = '\n';
}

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

void DriveInfo_Prepare(void)
{
    uint8_t Text[DRIVE_INFO_SIZE];
    FAT_FileTypeDef File;
    uint32_t Entry;

    DriveInfo_Live = false;
    DriveInfo_Block = UINT32_MAX;

    /* A problem carried over the restart that brought the drive back. */
    if(DriveInfo_Kept.Magic == DRIVE_INFO_KEPT_MAGIC)
    {
        DriveInfo_Kept.Magic = 0U;

        if(DriveInfo_Problem[0] == '\0')
        {
            for(size_t Index = 0U; Index < (DRIVE_INFO_PROBLEM_SIZE - 1U); Index++)
            {
                DriveInfo_Problem[Index] = DriveInfo_Kept.Problem[Index];
            }

            DriveInfo_Problem[DRIVE_INFO_PROBLEM_SIZE - 1U] = '\0';
        }
    }

    if(!FAT_Mount())
    {
        return;
    }

    /* Someone changed it: make it afresh. */
    if(FAT_FindFile(DRIVE_INFO_NAME, &File, &Entry) && (File.Size != DRIVE_INFO_SIZE))
    {
        (void)FAT_DeleteFile(Entry);
    }

    if(!FAT_FindFile(DRIVE_INFO_NAME, &File, &Entry))
    {
        DriveInfo_Build(Text);

        if(!FAT_CreateFile(DRIVE_INFO_SHORT_NAME, FAT_READER_ATTRIBUTE_READ_ONLY, Text, sizeof(Text), &File))
        {
            return;
        }
    }

    (void)Disk_Flush();

    DriveInfo_Block = FAT_GetFirstBlock(&File);
    DriveInfo_Live = true;
}

void DriveInfo_Read(uint32_t Block, uint8_t *Data, uint32_t Count)
{
    if(DriveInfo_Live && (DriveInfo_Block >= Block) && (DriveInfo_Block < (Block + Count)))
    {
        DriveInfo_Build(&Data[(DriveInfo_Block - Block) * DISK_BLOCK_SIZE]);
    }
}

void DriveInfo_NoteWrite(uint32_t Block, uint32_t Count)
{
    /* Its own block, or the boot sector (a reformat moves everything). */
    if((Block == 0U) || ((DriveInfo_Block >= Block) && (DriveInfo_Block < (Block + Count))))
    {
        DriveInfo_Live = false;
    }
}

void DriveInfo_SetUpdateProblem(const char *Problem)
{
    size_t Length = (Problem == NULL) ? 0U : strlen(Problem);

    if(Length >= sizeof(DriveInfo_Problem))
    {
        Length = sizeof(DriveInfo_Problem) - 1U;
    }

    memcpy(DriveInfo_Problem, (Problem == NULL) ? "" : Problem, Length);
    DriveInfo_Problem[Length] = '\0';
}

void DriveInfo_KeepUpdateProblem(void)
{
    for(size_t Index = 0U; Index < DRIVE_INFO_PROBLEM_SIZE; Index++)
    {
        DriveInfo_Kept.Problem[Index] = DriveInfo_Problem[Index];
    }

    DriveInfo_Kept.Magic = DRIVE_INFO_KEPT_MAGIC;
}
