/**
 * @file game_file.h
 * @brief DualSlide game files (.dsg): layout, compatibility and messages.
 *
 * A game file holds one game, built separately from the firmware. Players
 * install it by copying it onto the DualSlide drive.
 *
 * LAYOUT
 *
 *   All numbers are little-endian. A file is a fixed header, a chunk table,
 *   then the chunks themselves:
 *
 *   GameFile_HeaderTypeDef   signature, sizes, CRC, and everything needed to
 *                            decide whether this DualSlide can run the game
 *   GameFile_ChunkTypeDef[]  ChunkCount entries at ChunkTableOffset
 *   chunks                   at the offsets the table gives
 *
 *   The build tool places the INFO chunk directly after the chunk table, so
 *   the first GAME_FILE_SUMMARY_BYTES of a file describe the game fully.
 *
 * CHUNKS
 *
 *   INFO  Required. GameFile_InfoTypeDef: identifier, name, author and
 *         description. The launcher shows only the name; the rest is there
 *         for future use, such as an information page.
 *   CODE  Required. GameFile_CodeTypeDef followed by the load image (code,
 *         read-only data and initialised data), linked at address zero.
 *   RELO  Required. Relocations to apply once the image is placed in memory:
 *         an array of uint32_t entries, each GAME_FILE_RELOCATION_* in the top
 *         four bits and a byte offset into the image in the rest.
 *   DEPS  Only in games that use shared assets (asset_file.h), and then
 *         marked required. A GameFile_DependenciesTypeDef, then Count entries of
 *         EntrySize bytes, each starting with a GameFile_DependencyTypeDef:
 *         the shared assets the game needs, with their plain names for
 *         messages. The game is offered only when every one is installed in
 *         the ASSETS folder, and they are loaded with it.
 *   ASET  Only in games with private assets, and then marked required. A
 *         GameFile_AssetsTypeDef, then Count GameFile_FileEntryTypeDef (offsets
 *         from the start of the chunk), then whole asset files that only this
 *         game uses. They are loaded with it, and never installed.
 *
 * BUNDLE
 *
 *   FileSize and FileCRC cover the game only. A bundle may follow it: a
 *   GameFile_BundleTypeDef, Count GameFile_FileEntryTypeDef (offsets from the
 *   start of the bundle), then whole asset files, the shared assets the game
 *   names in DEPS. The firmware installs them in the ASSETS folder and cuts
 *   the file back to FileSize (bundle_install.h). A bundle that is not
 *   exactly right is ignored, and so are any other bytes after FileSize.
 *
 *   Readers skip chunks they do not recognise, unless GAME_FILE_CHUNK_REQUIRED
 *   is set, in which case the game needs a newer DualSlide. New kinds of
 *   chunk can therefore be added without breaking older firmware.
 *
 * VERSIONS
 *
 *   FormatMajor/FormatMinor  layout of the file itself. A reader rejects a
 *                            different major and ignores a newer minor.
 *   ApiMajor/ApiMinor        game API the game was built for (game_api.h).
 *   MinimumFirmware          first firmware that can run everything in the
 *                            file, quoted to the player when an update is
 *                            needed.
 *   GameVersion              the game's own version, shown to the player.
 *
 *   Every format version keeps the header up to and including GameVersion
 *   where it is now, so any firmware can name the update a newer file needs.
 *
 *   docs/file-formats.md describes format 2 byte by byte.
 */

#ifndef GAME_FILE_H
#define GAME_FILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------- */
/* Format definitions                                                         */
/* -------------------------------------------------------------------------- */

/** File name extension, as FAT stores it. */
#define GAME_FILE_EXTENSION                 "DSG"

/** Signature: catches files that are not game files, and text-mode copies. */
#define GAME_FILE_SIGNATURE                 { 0x89U, 'D', 'S', 'G', '\r', '\n', 0x1AU, '\n' }
#define GAME_FILE_SIGNATURE_SIZE            (8U)

/** Version of the layout described here. */
#define GAME_FILE_FORMAT_MAJOR              (2U)
#define GAME_FILE_FORMAT_MINOR              (0U)

/** CPU and calling convention of the code: ARMv7E-M, Thumb, FPv5-D16, hard float. */
#define GAME_FILE_ARCHITECTURE_CORTEX_M7_HARD_FLOAT (0x4648374DUL) /* "M7HF" */

/** Chunk identifiers. */
#define GAME_FILE_CHUNK_INFO                (0x4F464E49UL) /* "INFO" */
#define GAME_FILE_CHUNK_CODE                (0x45444F43UL) /* "CODE" */
#define GAME_FILE_CHUNK_RELOCATIONS         (0x4F4C4552UL) /* "RELO" */
#define GAME_FILE_CHUNK_DEPENDENCIES        (0x53504544UL) /* "DEPS" */
#define GAME_FILE_CHUNK_ASSETS              (0x54455341UL) /* "ASET" */

/** Most shared assets one game may need (DEPS). */
#define GAME_FILE_MAX_DEPENDENCIES          (16U)

/** Most private assets one game may carry (ASET). */
#define GAME_FILE_MAX_PRIVATE_ASSETS        (64U)

/** Most shared assets one bundle may carry. */
#define GAME_FILE_MAX_BUNDLED_ASSETS        (16U)

/** The bundle after a game: "BNDL", and the layout described here. */
#define GAME_FILE_BUNDLE_MAGIC              (0x4C444E42UL)
#define GAME_FILE_BUNDLE_VERSION            (1U)

/** Chunk flag: a reader that does not understand this chunk must not run the game. */
#define GAME_FILE_CHUNK_REQUIRED            (0x00000001UL)

/** Relocation types, in the top four bits of a relocation entry. */
#define GAME_FILE_RELOCATION_TYPE_SHIFT     (28U)
#define GAME_FILE_RELOCATION_OFFSET_MASK    (0x0FFFFFFFUL)
#define GAME_FILE_RELOCATION_ABSOLUTE_32    (0U)  /* Add the load address to a 32-bit word */

/** Bytes from the start of a file that GameFile_ReadSummary() needs. */
#define GAME_FILE_SUMMARY_BYTES             (1024U)

/** Longest texts in the INFO chunk, including the terminating zero. */
#define GAME_FILE_IDENTIFIER_SIZE           (48U)
#define GAME_FILE_NAME_SIZE                 (32U)
#define GAME_FILE_AUTHOR_SIZE               (32U)
#define GAME_FILE_DESCRIPTION_SIZE          (128U)

/** Longest message GameFile_DescribeProblem() writes, including the terminating zero. */
#define GAME_FILE_MESSAGE_SIZE              (192U)

/* -------------------------------------------------------------------------- */
/* Types                                                                      */
/* -------------------------------------------------------------------------- */

/**
 * @brief A MAJOR.MINOR.PATCH version.
 */
typedef struct
{
    uint16_t Major;
    uint16_t Minor;
    uint16_t Patch;
    uint16_t Reserved;
} GameFile_VersionTypeDef;

/**
 * @brief Fixed header at the start of every game file.
 */
typedef struct
{
    uint8_t Signature[GAME_FILE_SIGNATURE_SIZE];
    uint16_t FormatMajor;
    uint16_t FormatMinor;
    uint32_t HeaderSize;                    /* Bytes; later minor versions may add members */
    uint32_t FileSize;                      /* Bytes, the whole file */
    uint32_t FileCRC;                       /* CRC-32 of every byte after this member */
    uint32_t Architecture;                  /* GAME_FILE_ARCHITECTURE_* */
    uint16_t ApiMajor;
    uint16_t ApiMinor;
    GameFile_VersionTypeDef MinimumFirmware;
    GameFile_VersionTypeDef GameVersion;
    uint32_t ChunkTableOffset;
    uint32_t ChunkCount;
    uint32_t MemorySize;                    /* Bytes the game occupies once loaded: image and zeroed memory */
    uint32_t Reserved[3];
} GameFile_HeaderTypeDef;

/**
 * @brief One entry of the chunk table.
 */
typedef struct
{
    uint32_t Identifier;                    /* GAME_FILE_CHUNK_* */
    uint32_t Flags;                         /* GAME_FILE_CHUNK_REQUIRED */
    uint32_t Offset;                        /* Bytes from the start of the file */
    uint32_t Size;                          /* Bytes */
} GameFile_ChunkTypeDef;

/**
 * @brief The INFO chunk. Texts are UTF-8 and zero-terminated.
 */
typedef struct
{
    char Identifier[GAME_FILE_IDENTIFIER_SIZE];   /* Unique and permanent, such as "com.example.canal-tug" */
    char Name[GAME_FILE_NAME_SIZE];               /* Shown in the launcher */
    char Author[GAME_FILE_AUTHOR_SIZE];
    char Description[GAME_FILE_DESCRIPTION_SIZE];
} GameFile_InfoTypeDef;

/**
 * @brief Start of the CODE chunk; the load image follows it.
 */
typedef struct
{
    uint32_t ImageSize;                     /* Bytes of load image after this structure */
    uint32_t ZeroSize;                      /* Bytes of zeroed memory (.bss) after the image */
    uint32_t EntryOffset;                   /* GameAPI_EntryTypeDef, as an offset into the image (Thumb bit set) */
    uint32_t Alignment;                     /* Bytes the image's load address must be a multiple of */
} GameFile_CodeTypeDef;

/**
 * @brief One entry of the DEPS chunk: an asset the game needs.
 */
typedef struct
{
    char Identifier[GAME_FILE_IDENTIFIER_SIZE];   /* The asset's identifier */
    uint32_t Type;                                /* ASSET_FILE_TYPE_* (asset_file.h) */
    GameFile_VersionTypeDef MinimumVersion;       /* Same major, at least this minor and patch */
    char Name[GAME_FILE_NAME_SIZE];               /* The asset's plain name, for messages */
    uint32_t Reserved;
} GameFile_DependencyTypeDef;

/**
 * @brief Start of the DEPS chunk.
 */
typedef struct
{
    uint32_t EntrySize;                     /* At least sizeof(GameFile_DependencyTypeDef), a multiple of 4 */
    uint32_t Count;                         /* 0 to GAME_FILE_MAX_DEPENDENCIES */
} GameFile_DependenciesTypeDef;

/**
 * @brief Start of the ASET chunk.
 */
typedef struct
{
    uint32_t Count;                         /* 1 to GAME_FILE_MAX_PRIVATE_ASSETS */
    uint32_t Reserved;
} GameFile_AssetsTypeDef;

/**
 * @brief Where one asset file lies, in the ASET chunk or a bundle.
 */
typedef struct
{
    uint32_t Offset;                        /* From the start of the chunk or bundle */
    uint32_t Size;                          /* The asset file's FileSize */
} GameFile_FileEntryTypeDef;

/**
 * @brief Start of a bundle, at file offset FileSize.
 */
typedef struct
{
    uint32_t Magic;                         /* GAME_FILE_BUNDLE_MAGIC */
    uint32_t Version;                       /* GAME_FILE_BUNDLE_VERSION */
    uint32_t BundleSize;                    /* The whole bundle; the file is exactly FileSize + BundleSize */
    uint32_t BundleCRC;                     /* CRC-32 of the bundle's bytes after this member */
    uint32_t Count;                         /* 1 to GAME_FILE_MAX_BUNDLED_ASSETS */
    uint32_t Reserved;
} GameFile_BundleTypeDef;

/**
 * @brief Outcome of reading or checking a game file, from the player's view.
 */
typedef enum
{
    GAME_FILE_OK = 0,
    GAME_FILE_NOT_A_GAME,                   /* No game file signature */
    GAME_FILE_DAMAGED,                      /* Truncated, inconsistent, or the CRC fails */
    GAME_FILE_NEEDS_NEWER_FIRMWARE,         /* Newer file format, API or required chunk */
    GAME_FILE_NEEDS_NEWER_GAME,             /* Built for an older API major version */
    GAME_FILE_WRONG_HARDWARE,               /* Code for a different CPU */
    GAME_FILE_TOO_LARGE,                    /* Needs more memory than this DualSlide has */
    GAME_FILE_REFUSED,                      /* Loaded, but the game declined to run */
    GAME_FILE_ASSET_PROBLEM,                /* An asset it needs is missing or unusable (asset_library.h says which) */
    GAME_FILE_INSTALL_WAITING,              /* Its bundle installs once the computer has finished copying (usb_drive.h) */
    GAME_FILE_INSTALL_NO_ROOM               /* Its bundle could not be installed for want of room */
} GameFile_ResultTypeDef;

/** Starting value for GameFile_UpdateCrc(). */
#define GAME_FILE_CRC_START                 (0xFFFFFFFFUL)

/**
 * @brief What the launcher needs to list a game and decide whether it can run.
 */
typedef struct
{
    GameFile_HeaderTypeDef Header;
    GameFile_InfoTypeDef Info;
} GameFile_SummaryTypeDef;

_Static_assert(sizeof(GameFile_VersionTypeDef) == 8U, "Game file layout changed");
_Static_assert(sizeof(GameFile_HeaderTypeDef) == 72U, "Game file layout changed");
_Static_assert(offsetof(GameFile_HeaderTypeDef, FileCRC) == 20U, "Game file layout changed");
_Static_assert(offsetof(GameFile_HeaderTypeDef, GameVersion) == 40U, "Game file layout changed");
_Static_assert(sizeof(GameFile_ChunkTypeDef) == 16U, "Game file layout changed");
_Static_assert(sizeof(GameFile_InfoTypeDef) == 240U, "Game file layout changed");
_Static_assert(sizeof(GameFile_CodeTypeDef) == 16U, "Game file layout changed");
_Static_assert(sizeof(GameFile_DependencyTypeDef) == 96U, "Game file layout changed");
_Static_assert(sizeof(GameFile_DependenciesTypeDef) == 8U, "Game file layout changed");
_Static_assert(sizeof(GameFile_AssetsTypeDef) == 8U, "Game file layout changed");
_Static_assert(sizeof(GameFile_FileEntryTypeDef) == 8U, "Game file layout changed");
_Static_assert(sizeof(GameFile_BundleTypeDef) == 24U, "Game file layout changed");

/* -------------------------------------------------------------------------- */
/* Functions                                                                  */
/* -------------------------------------------------------------------------- */

/**
 * @brief Read a game's header, chunk table and INFO chunk.
 *
 * Only the start of the file is needed, so the launcher can list games
 * without reading them whole. The CRC is not checked here.
 *
 * @param Data    The first bytes of the file.
 * @param Size    Number of bytes in Data; GAME_FILE_SUMMARY_BYTES is enough.
 * @param Summary Receives what was read. Valid unless GAME_FILE_NOT_A_GAME or
 *                GAME_FILE_DAMAGED is returned, so the launcher can show the
 *                game's name beside any other problem.
 *
 * @return GAME_FILE_OK, GAME_FILE_NOT_A_GAME, GAME_FILE_DAMAGED, or
 *         GAME_FILE_NEEDS_NEWER_FIRMWARE for a newer layout or required chunk.
 *         Call GameFile_CheckCompatibility() next.
 */
GameFile_ResultTypeDef GameFile_ReadSummary(const void *Data, uint32_t Size, GameFile_SummaryTypeDef *Summary);

/**
 * @brief Decide whether this firmware can run the game.
 *
 * @param Summary         From GameFile_ReadSummary().
 * @param AvailableMemory Bytes available for a loaded game.
 *
 * @return GAME_FILE_OK or the compatibility problem.
 */
GameFile_ResultTypeDef GameFile_CheckCompatibility(const GameFile_SummaryTypeDef *Summary, uint32_t AvailableMemory);

/**
 * @brief Check a whole game file's size and CRC.
 *
 * @return GAME_FILE_OK or GAME_FILE_DAMAGED.
 */
GameFile_ResultTypeDef GameFile_Verify(const void *Data, uint32_t Size);

/**
 * @brief Add bytes to a CRC-32 being calculated a piece at a time.
 *
 * Start from GAME_FILE_CRC_START; the CRC of everything added is the
 * bitwise inverse of the final value, as in FileCRC.
 *
 * @return The updated value.
 */
uint32_t GameFile_UpdateCrc(uint32_t State, const void *Data, uint32_t Size);

/**
 * @brief Find a chunk in a game file's chunk table.
 *
 * @param Data       The start of the file, as given to GameFile_ReadSummary().
 * @param Size       Number of bytes in Data.
 * @param Header     From a summary that read successfully.
 * @param Identifier GAME_FILE_CHUNK_*.
 * @param Chunk      Receives the chunk's table entry.
 *
 * @return true when the chunk is present.
 */
bool GameFile_FindChunk(const void *Data, uint32_t Size, const GameFile_HeaderTypeDef *Header, uint32_t Identifier, GameFile_ChunkTypeDef *Chunk);

/**
 * @brief Explain a problem to the player.
 *
 * @param Result          The problem.
 * @param Summary         The game, or NULL when nothing could be read.
 * @param AvailableMemory Bytes available for a loaded game.
 * @param Title           Receives a short heading, such as "Update needed".
 * @param Detail          Receives a sentence or two saying what to do.
 */
void GameFile_DescribeProblem(GameFile_ResultTypeDef Result, const GameFile_SummaryTypeDef *Summary, uint32_t AvailableMemory,
                              char Title[GAME_FILE_MESSAGE_SIZE], char Detail[GAME_FILE_MESSAGE_SIZE]);

#ifdef __cplusplus
}
#endif

#endif /* GAME_FILE_H */
