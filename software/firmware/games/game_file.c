/**
 * @file game_file.c
 * @brief Reads DualSlide game files and decides whether they can run.
 */

#include "game_file.h"

#include "firmware_version.h"
#include "game_api.h"
#include "render.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* Private configuration                                                      */
/* -------------------------------------------------------------------------- */

/* Code in game files must match the CPU and calling convention of the firmware. */
#if defined(__arm__) && defined(__ARM_ARCH_7EM__) && defined(__ARM_PCS_VFP)
#define GAME_FILE_FIRMWARE_ARCHITECTURE     GAME_FILE_ARCHITECTURE_CORTEX_M7_HARD_FLOAT
#else
#define GAME_FILE_FIRMWARE_ARCHITECTURE     (0UL) /* Runs no game files */
#endif

#define GAME_FILE_BYTES_PER_KILOBYTE        (1024U)

static const uint8_t GameFile_Signature[GAME_FILE_SIGNATURE_SIZE] = GAME_FILE_SIGNATURE;

/* -------------------------------------------------------------------------- */
/* Private functions                                                          */
/* -------------------------------------------------------------------------- */

static uint32_t GameFile_CalculateCrc(const uint8_t *Data, uint32_t Size)
{
    return ~GameFile_UpdateCrc(GAME_FILE_CRC_START, Data, Size);
}

/* True when Offset + Size bytes fit within Limit, without overflowing. */
static bool GameFile_Fits(uint32_t Offset, uint32_t Size, uint32_t Limit)
{
    return (Offset <= Limit) && (Size <= (Limit - Offset));
}

/* Negative, zero or positive as Version is older than, equal to or newer than Major.Minor.Patch. */
static int GameFile_CompareVersion(const GameFile_VersionTypeDef *Version, uint16_t Major, uint16_t Minor, uint16_t Patch)
{
    if(Version->Major != Major)
    {
        return (Version->Major < Major) ? -1 : 1;
    }

    if(Version->Minor != Minor)
    {
        return (Version->Minor < Minor) ? -1 : 1;
    }

    if(Version->Patch != Patch)
    {
        return (Version->Patch < Patch) ? -1 : 1;
    }

    return 0;
}

static void GameFile_TerminateText(char *Text, size_t Size)
{
    Text[Size - 1U] = '\0';
}

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

GameFile_ResultTypeDef GameFile_ReadSummary(const void *Data, uint32_t Size, GameFile_SummaryTypeDef *Summary)
{
    const uint8_t *Bytes = Data;
    GameFile_HeaderTypeDef *Header = &Summary->Header;
    GameFile_ResultTypeDef Result = GAME_FILE_OK;
    bool HasInfo = false;
    bool HasCode = false;
    bool HasRelocations = false;
    uint32_t Index;

    memset(Summary, 0, sizeof(*Summary));

    if((Size < GAME_FILE_SIGNATURE_SIZE) || (memcmp(Bytes, GameFile_Signature, GAME_FILE_SIGNATURE_SIZE) != 0))
    {
        return GAME_FILE_NOT_A_GAME;
    }

    /* Every format keeps the start of the header, up to GameVersion, in place. */
    if(Size < (offsetof(GameFile_HeaderTypeDef, GameVersion) + sizeof(GameFile_VersionTypeDef)))
    {
        return GAME_FILE_DAMAGED;
    }

    memcpy(Header, Bytes, (Size < sizeof(*Header)) ? Size : sizeof(*Header));

    if(Header->FormatMajor > GAME_FILE_FORMAT_MAJOR)
    {
        return GAME_FILE_NEEDS_NEWER_FIRMWARE;
    }

    if((Header->FormatMajor != GAME_FILE_FORMAT_MAJOR) || (Size < sizeof(*Header)) ||
       (Header->HeaderSize < sizeof(*Header)) || !GameFile_Fits(0U, Header->HeaderSize, Header->FileSize) ||
       (Header->ChunkTableOffset > Size) ||
       (Header->ChunkCount > ((Size - Header->ChunkTableOffset) / sizeof(GameFile_ChunkTypeDef))))
    {
        return GAME_FILE_DAMAGED;
    }

    for(Index = 0U; Index < Header->ChunkCount; Index++)
    {
        GameFile_ChunkTypeDef Chunk;

        memcpy(&Chunk, &Bytes[Header->ChunkTableOffset + (Index * sizeof(Chunk))], sizeof(Chunk));

        if(!GameFile_Fits(Chunk.Offset, Chunk.Size, Header->FileSize))
        {
            return GAME_FILE_DAMAGED;
        }

        switch(Chunk.Identifier)
        {
            case GAME_FILE_CHUNK_INFO:
                if((Chunk.Size < sizeof(Summary->Info)) || !GameFile_Fits(Chunk.Offset, sizeof(Summary->Info), Size))
                {
                    return GAME_FILE_DAMAGED;
                }

                memcpy(&Summary->Info, &Bytes[Chunk.Offset], sizeof(Summary->Info));
                GameFile_TerminateText(Summary->Info.Identifier, sizeof(Summary->Info.Identifier));
                GameFile_TerminateText(Summary->Info.Name, sizeof(Summary->Info.Name));
                GameFile_TerminateText(Summary->Info.Author, sizeof(Summary->Info.Author));
                GameFile_TerminateText(Summary->Info.Description, sizeof(Summary->Info.Description));
                HasInfo = true;
                break;

            case GAME_FILE_CHUNK_CODE:
                HasCode = Chunk.Size >= sizeof(GameFile_CodeTypeDef);
                break;

            case GAME_FILE_CHUNK_RELOCATIONS:
                HasRelocations = (Chunk.Size % sizeof(uint32_t)) == 0U;
                break;

            case GAME_FILE_CHUNK_DEPENDENCIES:
                /* GameLoader checks the entries themselves. */
                if(Chunk.Size < sizeof(GameFile_DependenciesTypeDef))
                {
                    return GAME_FILE_DAMAGED;
                }
                break;

            case GAME_FILE_CHUNK_ASSETS:
                if(Chunk.Size < (sizeof(GameFile_AssetsTypeDef) + sizeof(GameFile_FileEntryTypeDef)))
                {
                    return GAME_FILE_DAMAGED;
                }
                break;

            default:
                /* Keep reading, so the player still sees the game's name. */
                if((Chunk.Flags & GAME_FILE_CHUNK_REQUIRED) != 0U)
                {
                    Result = GAME_FILE_NEEDS_NEWER_FIRMWARE;
                }
                break;
        }
    }

    if(!HasInfo || !HasCode || !HasRelocations)
    {
        return GAME_FILE_DAMAGED;
    }

    return Result;
}

GameFile_ResultTypeDef GameFile_CheckCompatibility(const GameFile_SummaryTypeDef *Summary, uint32_t AvailableMemory)
{
    const GameFile_HeaderTypeDef *Header = &Summary->Header;

    if(Header->Architecture != GAME_FILE_FIRMWARE_ARCHITECTURE)
    {
        return GAME_FILE_WRONG_HARDWARE;
    }

    if(Header->ApiMajor < GAME_API_VERSION_MAJOR)
    {
        return GAME_FILE_NEEDS_NEWER_GAME;
    }

    if((Header->ApiMajor > GAME_API_VERSION_MAJOR) || (Header->ApiMinor > GAME_API_VERSION_MINOR))
    {
        return GAME_FILE_NEEDS_NEWER_FIRMWARE;
    }

    if(Header->MemorySize > AvailableMemory)
    {
        return GAME_FILE_TOO_LARGE;
    }

    return GAME_FILE_OK;
}

GameFile_ResultTypeDef GameFile_Verify(const void *Data, uint32_t Size)
{
    const uint8_t *Bytes = Data;
    GameFile_HeaderTypeDef Header;
    const uint32_t CheckedFrom = offsetof(GameFile_HeaderTypeDef, FileCRC) + sizeof(Header.FileCRC);

    if(Size < sizeof(Header))
    {
        return GAME_FILE_DAMAGED;
    }

    memcpy(&Header, Bytes, sizeof(Header));

    if((Header.FileSize != Size) || (GameFile_CalculateCrc(&Bytes[CheckedFrom], Size - CheckedFrom) != Header.FileCRC))
    {
        return GAME_FILE_DAMAGED;
    }

    return GAME_FILE_OK;
}

/* CRC-32 (reflected, polynomial 0xEDB88320) of each byte value. */
static const uint32_t GameFile_CrcTable[256] =
{
    0x00000000UL, 0x77073096UL, 0xEE0E612CUL, 0x990951BAUL, 0x076DC419UL, 0x706AF48FUL,
    0xE963A535UL, 0x9E6495A3UL, 0x0EDB8832UL, 0x79DCB8A4UL, 0xE0D5E91EUL, 0x97D2D988UL,
    0x09B64C2BUL, 0x7EB17CBDUL, 0xE7B82D07UL, 0x90BF1D91UL, 0x1DB71064UL, 0x6AB020F2UL,
    0xF3B97148UL, 0x84BE41DEUL, 0x1ADAD47DUL, 0x6DDDE4EBUL, 0xF4D4B551UL, 0x83D385C7UL,
    0x136C9856UL, 0x646BA8C0UL, 0xFD62F97AUL, 0x8A65C9ECUL, 0x14015C4FUL, 0x63066CD9UL,
    0xFA0F3D63UL, 0x8D080DF5UL, 0x3B6E20C8UL, 0x4C69105EUL, 0xD56041E4UL, 0xA2677172UL,
    0x3C03E4D1UL, 0x4B04D447UL, 0xD20D85FDUL, 0xA50AB56BUL, 0x35B5A8FAUL, 0x42B2986CUL,
    0xDBBBC9D6UL, 0xACBCF940UL, 0x32D86CE3UL, 0x45DF5C75UL, 0xDCD60DCFUL, 0xABD13D59UL,
    0x26D930ACUL, 0x51DE003AUL, 0xC8D75180UL, 0xBFD06116UL, 0x21B4F4B5UL, 0x56B3C423UL,
    0xCFBA9599UL, 0xB8BDA50FUL, 0x2802B89EUL, 0x5F058808UL, 0xC60CD9B2UL, 0xB10BE924UL,
    0x2F6F7C87UL, 0x58684C11UL, 0xC1611DABUL, 0xB6662D3DUL, 0x76DC4190UL, 0x01DB7106UL,
    0x98D220BCUL, 0xEFD5102AUL, 0x71B18589UL, 0x06B6B51FUL, 0x9FBFE4A5UL, 0xE8B8D433UL,
    0x7807C9A2UL, 0x0F00F934UL, 0x9609A88EUL, 0xE10E9818UL, 0x7F6A0DBBUL, 0x086D3D2DUL,
    0x91646C97UL, 0xE6635C01UL, 0x6B6B51F4UL, 0x1C6C6162UL, 0x856530D8UL, 0xF262004EUL,
    0x6C0695EDUL, 0x1B01A57BUL, 0x8208F4C1UL, 0xF50FC457UL, 0x65B0D9C6UL, 0x12B7E950UL,
    0x8BBEB8EAUL, 0xFCB9887CUL, 0x62DD1DDFUL, 0x15DA2D49UL, 0x8CD37CF3UL, 0xFBD44C65UL,
    0x4DB26158UL, 0x3AB551CEUL, 0xA3BC0074UL, 0xD4BB30E2UL, 0x4ADFA541UL, 0x3DD895D7UL,
    0xA4D1C46DUL, 0xD3D6F4FBUL, 0x4369E96AUL, 0x346ED9FCUL, 0xAD678846UL, 0xDA60B8D0UL,
    0x44042D73UL, 0x33031DE5UL, 0xAA0A4C5FUL, 0xDD0D7CC9UL, 0x5005713CUL, 0x270241AAUL,
    0xBE0B1010UL, 0xC90C2086UL, 0x5768B525UL, 0x206F85B3UL, 0xB966D409UL, 0xCE61E49FUL,
    0x5EDEF90EUL, 0x29D9C998UL, 0xB0D09822UL, 0xC7D7A8B4UL, 0x59B33D17UL, 0x2EB40D81UL,
    0xB7BD5C3BUL, 0xC0BA6CADUL, 0xEDB88320UL, 0x9ABFB3B6UL, 0x03B6E20CUL, 0x74B1D29AUL,
    0xEAD54739UL, 0x9DD277AFUL, 0x04DB2615UL, 0x73DC1683UL, 0xE3630B12UL, 0x94643B84UL,
    0x0D6D6A3EUL, 0x7A6A5AA8UL, 0xE40ECF0BUL, 0x9309FF9DUL, 0x0A00AE27UL, 0x7D079EB1UL,
    0xF00F9344UL, 0x8708A3D2UL, 0x1E01F268UL, 0x6906C2FEUL, 0xF762575DUL, 0x806567CBUL,
    0x196C3671UL, 0x6E6B06E7UL, 0xFED41B76UL, 0x89D32BE0UL, 0x10DA7A5AUL, 0x67DD4ACCUL,
    0xF9B9DF6FUL, 0x8EBEEFF9UL, 0x17B7BE43UL, 0x60B08ED5UL, 0xD6D6A3E8UL, 0xA1D1937EUL,
    0x38D8C2C4UL, 0x4FDFF252UL, 0xD1BB67F1UL, 0xA6BC5767UL, 0x3FB506DDUL, 0x48B2364BUL,
    0xD80D2BDAUL, 0xAF0A1B4CUL, 0x36034AF6UL, 0x41047A60UL, 0xDF60EFC3UL, 0xA867DF55UL,
    0x316E8EEFUL, 0x4669BE79UL, 0xCB61B38CUL, 0xBC66831AUL, 0x256FD2A0UL, 0x5268E236UL,
    0xCC0C7795UL, 0xBB0B4703UL, 0x220216B9UL, 0x5505262FUL, 0xC5BA3BBEUL, 0xB2BD0B28UL,
    0x2BB45A92UL, 0x5CB36A04UL, 0xC2D7FFA7UL, 0xB5D0CF31UL, 0x2CD99E8BUL, 0x5BDEAE1DUL,
    0x9B64C2B0UL, 0xEC63F226UL, 0x756AA39CUL, 0x026D930AUL, 0x9C0906A9UL, 0xEB0E363FUL,
    0x72076785UL, 0x05005713UL, 0x95BF4A82UL, 0xE2B87A14UL, 0x7BB12BAEUL, 0x0CB61B38UL,
    0x92D28E9BUL, 0xE5D5BE0DUL, 0x7CDCEFB7UL, 0x0BDBDF21UL, 0x86D3D2D4UL, 0xF1D4E242UL,
    0x68DDB3F8UL, 0x1FDA836EUL, 0x81BE16CDUL, 0xF6B9265BUL, 0x6FB077E1UL, 0x18B74777UL,
    0x88085AE6UL, 0xFF0F6A70UL, 0x66063BCAUL, 0x11010B5CUL, 0x8F659EFFUL, 0xF862AE69UL,
    0x616BFFD3UL, 0x166CCF45UL, 0xA00AE278UL, 0xD70DD2EEUL, 0x4E048354UL, 0x3903B3C2UL,
    0xA7672661UL, 0xD06016F7UL, 0x4969474DUL, 0x3E6E77DBUL, 0xAED16A4AUL, 0xD9D65ADCUL,
    0x40DF0B66UL, 0x37D83BF0UL, 0xA9BCAE53UL, 0xDEBB9EC5UL, 0x47B2CF7FUL, 0x30B5FFE9UL,
    0xBDBDF21CUL, 0xCABAC28AUL, 0x53B39330UL, 0x24B4A3A6UL, 0xBAD03605UL, 0xCDD70693UL,
    0x54DE5729UL, 0x23D967BFUL, 0xB3667A2EUL, 0xC4614AB8UL, 0x5D681B02UL, 0x2A6F2B94UL,
    0xB40BBE37UL, 0xC30C8EA1UL, 0x5A05DF1BUL, 0x2D02EF8DUL
};

uint32_t GameFile_UpdateCrc(uint32_t State, const void *Data, uint32_t Size)
{
    const uint8_t *Bytes = Data;

    for(uint32_t Index = 0U; Index < Size; Index++)
    {
        State = (State >> 8U) ^ GameFile_CrcTable[(State ^ Bytes[Index]) & 0xFFU];
    }

    return State;
}

bool GameFile_FindChunk(const void *Data, uint32_t Size, const GameFile_HeaderTypeDef *Header, uint32_t Identifier, GameFile_ChunkTypeDef *Chunk)
{
    const uint8_t *Bytes = Data;
    uint32_t Index;

    if((Header->ChunkTableOffset > Size) ||
       (Header->ChunkCount > ((Size - Header->ChunkTableOffset) / sizeof(GameFile_ChunkTypeDef))))
    {
        return false;
    }

    for(Index = 0U; Index < Header->ChunkCount; Index++)
    {
        memcpy(Chunk, &Bytes[Header->ChunkTableOffset + (Index * sizeof(*Chunk))], sizeof(*Chunk));

        if(Chunk->Identifier == Identifier)
        {
            return true;
        }
    }

    return false;
}

void GameFile_DescribeProblem(GameFile_ResultTypeDef Result, const GameFile_SummaryTypeDef *Summary, uint32_t AvailableMemory,
                              char Title[GAME_FILE_MESSAGE_SIZE], char Detail[GAME_FILE_MESSAGE_SIZE])
{
    const char *Name = ((Summary != NULL) && (Summary->Info.Name[0] != '\0')) ? Summary->Info.Name : "This game";

    Title[0] = '\0';
    Detail[0] = '\0';

    switch(Result)
    {
        case GAME_FILE_OK:
            break;

        case GAME_FILE_NOT_A_GAME:
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Not a game");
            (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "This file isn't a DualSlide game.");
            break;

        case GAME_FILE_DAMAGED:
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Damaged game");
            (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "Copy %s onto this DualSlide again from dualslide.usolder.com.", Name);
            break;

        case GAME_FILE_NEEDS_NEWER_FIRMWARE:
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Update needed");

            /* Quote the version only when it really is newer than this one. */
            if((Summary != NULL) &&
               (GameFile_CompareVersion(&Summary->Header.MinimumFirmware, FIRMWARE_VERSION_MAJOR, FIRMWARE_VERSION_MINOR, FIRMWARE_VERSION_PATCH) > 0))
            {
                (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "%s needs DualSlide firmware %u.%u.%u or newer. This DualSlide has %u.%u.%u.",
                                        Name,
                                        (unsigned int)Summary->Header.MinimumFirmware.Major,
                                        (unsigned int)Summary->Header.MinimumFirmware.Minor,
                                        (unsigned int)Summary->Header.MinimumFirmware.Patch,
                                        FIRMWARE_VERSION_MAJOR, FIRMWARE_VERSION_MINOR, FIRMWARE_VERSION_PATCH);
            }
            else
            {
                (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "%s needs newer DualSlide firmware.", Name);
            }
            break;

        case GAME_FILE_NEEDS_NEWER_GAME:
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Game update needed");
            (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "%s was made for older DualSlide firmware. Get its latest version from dualslide.usolder.com.", Name);
            break;

        case GAME_FILE_WRONG_HARDWARE:
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Not for this DualSlide");
            (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "%s was made for different DualSlide hardware.", Name);
            break;

        case GAME_FILE_TOO_LARGE:
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Too large");
            (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "%s needs %u KB of memory. This DualSlide has %u KB for games.",
                                    Name,
                                    (unsigned int)(((Summary != NULL) ? Summary->Header.MemorySize : 0U) + GAME_FILE_BYTES_PER_KILOBYTE - 1U) / GAME_FILE_BYTES_PER_KILOBYTE,
                                    (unsigned int)(AvailableMemory / GAME_FILE_BYTES_PER_KILOBYTE));
            break;

        case GAME_FILE_REFUSED:
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Can't start game");
            (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "%s didn't start on this DualSlide. Get its latest version.", Name);
            break;

        case GAME_FILE_INSTALL_WAITING:
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Almost ready");
            (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "Eject the DUALSLIDE drive or unplug the DualSlide to finish installing %s.", Name);
            break;

        case GAME_FILE_INSTALL_NO_ROOM:
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Drive full");
            (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "There isn't room to finish installing %s. Delete something from the DUALSLIDE drive, then eject it or unplug the DualSlide.", Name);
            break;

        case GAME_FILE_ASSET_PROBLEM:
            /* The asset library names the asset (AssetLibrary_DescribeProblem()). */
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Asset needed");
            (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "%s needs an asset that isn't in the ASSETS folder.", Name);
            break;

        default:
            (void)Render_FormatText(Title, GAME_FILE_MESSAGE_SIZE, "Can't open game");
            (void)Render_FormatText(Detail, GAME_FILE_MESSAGE_SIZE, "%s can't run on this DualSlide.", Name);
            break;
    }
}
