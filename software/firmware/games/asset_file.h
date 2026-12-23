/**
 * @file asset_file.h
 * @brief DualSlide asset files (.dsa): fonts, sounds, samples and data that
 *        games share.
 *
 * An asset is built once and used by any number of games. Players install it
 * by copying it into the ASSETS folder of the DualSlide drive. A game names
 * the assets it needs (game_file.h, the DEPS chunk); the firmware checks
 * they are installed before the game is offered, and loads them with it.
 *
 * LAYOUT
 *
 *   All numbers are little-endian. A file is:
 *
 *   AssetFile_HeaderTypeDef  signature, sizes, CRC, type and versions
 *   AssetFile_InfoTypeDef    at InfoOffset: identifier, name, author, description
 *   data                     at DataOffset, DataSize bytes, laid out as the
 *                            type below says; offsets inside it count from
 *                            the start of the data
 *
 *   Data starts on a multiple of ASSET_FILE_DATA_ALIGNMENT bytes from the
 *   start of the file. The firmware loads the data as it is, so every
 *   structure in it is laid out exactly as the firmware's own.
 *
 * TYPES
 *
 *   FONT  AssetFile_FontTypeDef, then the glyph table (FontGlyph, font.h,
 *         12 bytes each), the optional codepoint table and the bitmap.
 *   SND   AssetFile_SoundTypeDef, then its layers, each a Sound_LayerTypeDef
 *         (sound.h, 108 bytes) whose Patch is 0. Played with Sound_Play().
 *   PCM   AssetFile_SampleTypeDef, then mono 16-bit samples at
 *         MIXER_SAMPLE_RATE_HZ. Played on a mixer channel (mixer.h).
 *   DATA  Any bytes, for the game to read: levels, maps, text, pictures.
 *
 * VERSIONS
 *
 *   FormatMajor/FormatMinor  layout of the header. A reader rejects a
 *                            different major and ignores a newer minor.
 *   TypeVersion              layout of the data for its type. A reader
 *                            rejects a newer one.
 *   AssetVersion             the asset's own version. A game asks for a
 *                            major version and a lowest minor and patch: an
 *                            asset with a different major is a different
 *                            asset as far as that game is concerned.
 *   MinimumFirmware          first firmware that can use the asset.
 *
 * IDENTIFIERS
 *
 *   Like a game's: lower-case words joined by dots or dashes, unique and
 *   permanent, such as "dualslide.fonts.pixel-16". The file name does not
 *   matter; two files with the same identifier and major version are two
 *   copies of one asset, and the firmware uses the newest.
 */

#ifndef ASSET_FILE_H
#define ASSET_FILE_H

#include "game_file.h"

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
#define ASSET_FILE_EXTENSION                "DSA"

/** Folder on the drive that holds asset files. */
#define ASSET_FILE_FOLDER                   "ASSETS"

/** Signature: catches files that are not asset files, and text-mode copies. */
#define ASSET_FILE_SIGNATURE                { 0x89U, 'D', 'S', 'A', '\r', '\n', 0x1AU, '\n' }
#define ASSET_FILE_SIGNATURE_SIZE           (8U)

/** Version of the header layout described here. */
#define ASSET_FILE_FORMAT_MAJOR             (1U)
#define ASSET_FILE_FORMAT_MINOR             (0U)

/** Data starts on a multiple of this many bytes. */
#define ASSET_FILE_DATA_ALIGNMENT           (16U)

/** Asset types. */
#define ASSET_FILE_TYPE_FONT                (0x544E4F46UL) /* "FONT" */
#define ASSET_FILE_TYPE_SOUND               (0x20444E53UL) /* "SND " */
#define ASSET_FILE_TYPE_SAMPLE              (0x204D4350UL) /* "PCM " */
#define ASSET_FILE_TYPE_DATA                (0x41544144UL) /* "DATA" */

/** Newest layout of each type's data this firmware reads. */
#define ASSET_FILE_FONT_VERSION             (1U)
#define ASSET_FILE_SOUND_VERSION            (1U)
#define ASSET_FILE_SAMPLE_VERSION           (1U)
#define ASSET_FILE_DATA_VERSION             (1U)

/** Bytes from the start of a file that AssetFile_ReadSummary() needs. */
#define ASSET_FILE_SUMMARY_BYTES            (512U)

/* -------------------------------------------------------------------------- */
/* Types                                                                      */
/* -------------------------------------------------------------------------- */

/** A MAJOR.MINOR.PATCH version, as in game files. */
typedef GameFile_VersionTypeDef AssetFile_VersionTypeDef;

/** The identifier, name, author and description, as in a game's INFO chunk. */
typedef GameFile_InfoTypeDef AssetFile_InfoTypeDef;

/**
 * @brief Fixed header at the start of every asset file.
 */
typedef struct
{
    uint8_t Signature[ASSET_FILE_SIGNATURE_SIZE];
    uint16_t FormatMajor;
    uint16_t FormatMinor;
    uint32_t HeaderSize;                    /* Bytes; later minor versions may add members */
    uint32_t FileSize;                      /* Bytes, the whole file */
    uint32_t FileCRC;                       /* CRC-32 of every byte after this member */
    uint32_t Type;                          /* ASSET_FILE_TYPE_* */
    uint16_t TypeVersion;                   /* Layout of the data, ASSET_FILE_*_VERSION */
    uint16_t Flags;                         /* None yet; 0 */
    AssetFile_VersionTypeDef AssetVersion;
    AssetFile_VersionTypeDef MinimumFirmware;
    uint32_t InfoOffset;                    /* AssetFile_InfoTypeDef, bytes from the start of the file */
    uint32_t DataOffset;                    /* Bytes from the start of the file */
    uint32_t DataSize;                      /* Bytes */
    uint32_t Reserved[3];
} AssetFile_HeaderTypeDef;

/**
 * @brief Start of a FONT asset's data.
 *
 * Glyphs are as in font.h: each glyph's bitmap starts on a byte and packs
 * width x height pixels, rows one after another, most significant bit first.
 */
typedef struct
{
    uint32_t FirstCodepoint;                /* First character when CodepointsOffset is 0 */
    uint16_t GlyphCount;
    uint8_t NominalSize;
    uint8_t LineHeight;
    uint8_t Ascent;
    uint8_t Descent;
    uint16_t Reserved;
    uint32_t GlyphsOffset;                  /* GlyphCount FontGlyph entries, 4-byte aligned */
    uint32_t CodepointsOffset;              /* 0, or GlyphCount uint32_t characters for a sparse font, 4-byte aligned */
    uint32_t BitmapOffset;
    uint32_t BitmapSize;
} AssetFile_FontTypeDef;

/**
 * @brief Start of a SND asset's data: a Sound_TypeDef (sound.h) without pointers.
 */
typedef struct
{
    uint32_t LayerCount;                    /* 1 to SOUND_MAX_LAYERS */
    uint32_t LayersOffset;                  /* LayerCount Sound_LayerTypeDef entries, 4-byte aligned */
    float Volume;
    float RepeatSeconds;
    float RandomPitch;
    float RandomVolume;
    uint16_t RepeatCount;
    uint8_t Loop;                           /* 0 or 1 */
    uint8_t Single;                         /* 0 or 1 */
    uint32_t Reserved;
} AssetFile_SoundTypeDef;

/**
 * @brief Start of a PCM asset's data.
 */
typedef struct
{
    uint32_t SampleRate;                    /* MIXER_SAMPLE_RATE_HZ */
    uint32_t SampleCount;
    uint32_t SamplesOffset;                 /* SampleCount int16_t samples, 2-byte aligned */
    uint32_t Reserved;
} AssetFile_SampleTypeDef;

/**
 * @brief Outcome of reading an asset file.
 */
typedef enum
{
    ASSET_FILE_OK = 0,
    ASSET_FILE_NOT_AN_ASSET,                /* No asset file signature */
    ASSET_FILE_DAMAGED,                     /* Truncated, inconsistent, or the CRC fails */
    ASSET_FILE_NEEDS_NEWER_FIRMWARE         /* Newer format, type, type layout or MinimumFirmware */
} AssetFile_ResultTypeDef;

/**
 * @brief What the firmware needs to list an asset.
 */
typedef struct
{
    AssetFile_HeaderTypeDef Header;
    AssetFile_InfoTypeDef Info;
} AssetFile_SummaryTypeDef;

_Static_assert(sizeof(AssetFile_HeaderTypeDef) == 72U, "Asset file layout changed");
_Static_assert(offsetof(AssetFile_HeaderTypeDef, FileCRC) == 20U, "Asset file layout changed");
_Static_assert(offsetof(AssetFile_HeaderTypeDef, AssetVersion) == 32U, "Asset file layout changed");
_Static_assert(offsetof(AssetFile_HeaderTypeDef, InfoOffset) == 48U, "Asset file layout changed");
_Static_assert(sizeof(AssetFile_FontTypeDef) == 28U, "Asset file layout changed");
_Static_assert(sizeof(AssetFile_SoundTypeDef) == 32U, "Asset file layout changed");
_Static_assert(sizeof(AssetFile_SampleTypeDef) == 16U, "Asset file layout changed");

/* -------------------------------------------------------------------------- */
/* Functions                                                                  */
/* -------------------------------------------------------------------------- */

/**
 * @brief Read an asset's header and information.
 *
 * Only the start of the file is needed. The CRC and data are not checked.
 *
 * @param Data    The first bytes of the file.
 * @param Size    Number of bytes in Data; ASSET_FILE_SUMMARY_BYTES is enough.
 * @param Summary Receives what was read. Valid unless ASSET_FILE_NOT_AN_ASSET
 *                or ASSET_FILE_DAMAGED is returned.
 *
 * @return ASSET_FILE_OK, or why this firmware cannot use the asset.
 */
AssetFile_ResultTypeDef AssetFile_ReadSummary(const void *Data, uint32_t Size, AssetFile_SummaryTypeDef *Summary);

/**
 * @brief Check an asset's data, once loaded, against its type's layout.
 *
 * Every offset, count and size must stay inside the data, so nothing using
 * the asset can read past it.
 *
 * @param Type        ASSET_FILE_TYPE_*.
 * @param Data        The data, aligned to 4 bytes.
 * @param Size        DataSize.
 *
 * @return true when the data is usable.
 */
bool AssetFile_CheckData(uint32_t Type, const void *Data, uint32_t Size);

/**
 * @brief Return whether Version satisfies a request for Required: the same
 *        major version, and a minor and patch at least as new.
 */
bool AssetFile_IsVersionCompatible(const AssetFile_VersionTypeDef *Version, const AssetFile_VersionTypeDef *Required);

/**
 * @brief A short name for an asset type, such as "font", for messages.
 */
const char *AssetFile_DescribeType(uint32_t Type);

#ifdef __cplusplus
}
#endif

#endif /* ASSET_FILE_H */
