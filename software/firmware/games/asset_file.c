/**
 * @file asset_file.c
 * @brief Reads DualSlide asset files and checks their data.
 */

#include "asset_file.h"

#include "firmware_version.h"
#include "font.h"
#include "mixer.h"
#include "sound.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The data is used in place, so its structures must match the firmware's own. */
_Static_assert(sizeof(FontGlyph) == 12U, "FONT assets hold FontGlyph as 12 bytes");
_Static_assert(offsetof(FontGlyph, width) == 4U, "FONT assets hold FontGlyph's width at byte 4");
_Static_assert(sizeof(Sound_LayerTypeDef) == 108U, "SND assets hold Sound_LayerTypeDef as 108 bytes");
_Static_assert(offsetof(Sound_LayerTypeDef, Patch) == 88U, "SND assets hold Sound_LayerTypeDef's Patch at byte 88");
_Static_assert(sizeof(Audio_SampleTypeDef) == 2U, "PCM assets hold 16-bit samples");

static const uint8_t AssetFile_Signature[ASSET_FILE_SIGNATURE_SIZE] = ASSET_FILE_SIGNATURE;

/* -------------------------------------------------------------------------- */
/* Private functions                                                          */
/* -------------------------------------------------------------------------- */

/* True when Offset + Size bytes fit within Limit, without overflowing. */
static bool AssetFile_Fits(uint32_t Offset, uint32_t Size, uint32_t Limit)
{
    return (Offset <= Limit) && (Size <= (Limit - Offset));
}

/* True when Count items of ItemSize bytes at Offset fit within Limit. */
static bool AssetFile_ArrayFits(uint32_t Offset, uint32_t Count, uint32_t ItemSize, uint32_t Limit)
{
    return (Count <= (UINT32_MAX / ItemSize)) && AssetFile_Fits(Offset, Count * ItemSize, Limit);
}

static int AssetFile_CompareVersion(const AssetFile_VersionTypeDef *Version, uint16_t Major, uint16_t Minor, uint16_t Patch)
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

static bool AssetFile_IsFinite(float Value)
{
    return isfinite(Value) != 0;
}

static bool AssetFile_CheckFont(const uint8_t *Data, uint32_t Size)
{
    AssetFile_FontTypeDef Font;
    uint32_t Index;

    if(Size < sizeof(Font))
    {
        return false;
    }

    memcpy(&Font, Data, sizeof(Font));

    if((Font.GlyphCount == 0U) || ((Font.GlyphsOffset % 4U) != 0U) || ((Font.CodepointsOffset % 4U) != 0U) ||
       !AssetFile_ArrayFits(Font.GlyphsOffset, Font.GlyphCount, sizeof(FontGlyph), Size) ||
       ((Font.CodepointsOffset != 0U) && !AssetFile_ArrayFits(Font.CodepointsOffset, Font.GlyphCount, sizeof(uint32_t), Size)) ||
       !AssetFile_Fits(Font.BitmapOffset, Font.BitmapSize, Size))
    {
        return false;
    }

    for(Index = 0U; Index < Font.GlyphCount; Index++)
    {
        FontGlyph Glyph;

        memcpy(&Glyph, &Data[Font.GlyphsOffset + (Index * sizeof(Glyph))], sizeof(Glyph));

        if(!AssetFile_Fits(Glyph.bitmapOffset, (((uint32_t)Glyph.width * Glyph.height) + 7U) / 8U, Font.BitmapSize))
        {
            return false;
        }
    }

    return true;
}

static bool AssetFile_CheckSound(const uint8_t *Data, uint32_t Size)
{
    AssetFile_SoundTypeDef Sound;
    uint32_t Index;

    if(Size < sizeof(Sound))
    {
        return false;
    }

    memcpy(&Sound, Data, sizeof(Sound));

    if((Sound.LayerCount == 0U) || (Sound.LayerCount > SOUND_MAX_LAYERS) || ((Sound.LayersOffset % 4U) != 0U) ||
       !AssetFile_ArrayFits(Sound.LayersOffset, Sound.LayerCount, sizeof(Sound_LayerTypeDef), Size) ||
       (Sound.Loop > 1U) || (Sound.Single > 1U) ||
       !AssetFile_IsFinite(Sound.Volume) || !AssetFile_IsFinite(Sound.RepeatSeconds) ||
       !AssetFile_IsFinite(Sound.RandomPitch) || !AssetFile_IsFinite(Sound.RandomVolume))
    {
        return false;
    }

    for(Index = 0U; Index < Sound.LayerCount; Index++)
    {
        const uint8_t *Layer = &Data[Sound.LayersOffset + (Index * sizeof(Sound_LayerTypeDef))];
        uint32_t Word;
        uint32_t Offset;

        /* Wave, Filter and Patch are whole words; every other word is a float. */
        for(Offset = 0U; Offset < sizeof(Sound_LayerTypeDef); Offset += sizeof(Word))
        {
            memcpy(&Word, &Layer[Offset], sizeof(Word));

            if(Offset == offsetof(Sound_LayerTypeDef, Wave))
            {
                if(Word > (uint32_t)SOUND_NOISE)
                {
                    return false;
                }
            }
            else if(Offset == offsetof(Sound_LayerTypeDef, Filter))
            {
                if(Word > (uint32_t)SOUND_BANDPASS)
                {
                    return false;
                }
            }
            else if(Offset == offsetof(Sound_LayerTypeDef, Patch))
            {
                /* A patch is code, which an asset cannot carry. */
                if(Word != 0U)
                {
                    return false;
                }
            }
            else
            {
                float Value;

                memcpy(&Value, &Word, sizeof(Value));

                if(!AssetFile_IsFinite(Value))
                {
                    return false;
                }
            }
        }
    }

    return true;
}

static bool AssetFile_CheckSample(const uint8_t *Data, uint32_t Size)
{
    AssetFile_SampleTypeDef Sample;

    if(Size < sizeof(Sample))
    {
        return false;
    }

    memcpy(&Sample, Data, sizeof(Sample));

    return (Sample.SampleRate == MIXER_SAMPLE_RATE_HZ) && (Sample.SampleCount != 0U) && ((Sample.SamplesOffset % 2U) == 0U) &&
           AssetFile_ArrayFits(Sample.SamplesOffset, Sample.SampleCount, sizeof(Audio_SampleTypeDef), Size);
}

/* The newest data layout this firmware reads for Type, or 0 for an unknown type. */
static uint16_t AssetFile_GetTypeVersion(uint32_t Type)
{
    switch(Type)
    {
        case ASSET_FILE_TYPE_FONT:
            return ASSET_FILE_FONT_VERSION;

        case ASSET_FILE_TYPE_SOUND:
            return ASSET_FILE_SOUND_VERSION;

        case ASSET_FILE_TYPE_SAMPLE:
            return ASSET_FILE_SAMPLE_VERSION;

        case ASSET_FILE_TYPE_DATA:
            return ASSET_FILE_DATA_VERSION;

        default:
            return 0U;
    }
}

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

AssetFile_ResultTypeDef AssetFile_ReadSummary(const void *Data, uint32_t Size, AssetFile_SummaryTypeDef *Summary)
{
    const uint8_t *Bytes = Data;
    AssetFile_HeaderTypeDef *Header = &Summary->Header;
    uint16_t TypeVersion;

    memset(Summary, 0, sizeof(*Summary));

    if((Size < ASSET_FILE_SIGNATURE_SIZE) || (memcmp(Bytes, AssetFile_Signature, ASSET_FILE_SIGNATURE_SIZE) != 0))
    {
        return ASSET_FILE_NOT_AN_ASSET;
    }

    if(Size < sizeof(*Header))
    {
        return ASSET_FILE_DAMAGED;
    }

    memcpy(Header, Bytes, sizeof(*Header));

    if(Header->FormatMajor > ASSET_FILE_FORMAT_MAJOR)
    {
        return ASSET_FILE_NEEDS_NEWER_FIRMWARE;
    }

    if((Header->FormatMajor != ASSET_FILE_FORMAT_MAJOR) || (Header->HeaderSize < sizeof(*Header)) ||
       !AssetFile_Fits(0U, Header->HeaderSize, Header->FileSize) ||
       !AssetFile_Fits(Header->InfoOffset, sizeof(Summary->Info), Size) ||
       !AssetFile_Fits(Header->DataOffset, Header->DataSize, Header->FileSize) ||
       ((Header->DataOffset % ASSET_FILE_DATA_ALIGNMENT) != 0U))
    {
        return ASSET_FILE_DAMAGED;
    }

    memcpy(&Summary->Info, &Bytes[Header->InfoOffset], sizeof(Summary->Info));
    Summary->Info.Identifier[sizeof(Summary->Info.Identifier) - 1U] = '\0';
    Summary->Info.Name[sizeof(Summary->Info.Name) - 1U] = '\0';
    Summary->Info.Author[sizeof(Summary->Info.Author) - 1U] = '\0';
    Summary->Info.Description[sizeof(Summary->Info.Description) - 1U] = '\0';

    if(Summary->Info.Identifier[0] == '\0')
    {
        return ASSET_FILE_DAMAGED;
    }

    TypeVersion = AssetFile_GetTypeVersion(Header->Type);

    if((TypeVersion == 0U) || (Header->TypeVersion > TypeVersion) ||
       (AssetFile_CompareVersion(&Header->MinimumFirmware, FIRMWARE_VERSION_MAJOR, FIRMWARE_VERSION_MINOR, FIRMWARE_VERSION_PATCH) > 0))
    {
        return ASSET_FILE_NEEDS_NEWER_FIRMWARE;
    }

    if(Header->TypeVersion == 0U)
    {
        return ASSET_FILE_DAMAGED;
    }

    return ASSET_FILE_OK;
}

bool AssetFile_CheckData(uint32_t Type, const void *Data, uint32_t Size)
{
    switch(Type)
    {
        case ASSET_FILE_TYPE_FONT:
            return AssetFile_CheckFont(Data, Size);

        case ASSET_FILE_TYPE_SOUND:
            return AssetFile_CheckSound(Data, Size);

        case ASSET_FILE_TYPE_SAMPLE:
            return AssetFile_CheckSample(Data, Size);

        case ASSET_FILE_TYPE_DATA:
            return true;

        default:
            return false;
    }
}

bool AssetFile_IsVersionCompatible(const AssetFile_VersionTypeDef *Version, const AssetFile_VersionTypeDef *Required)
{
    return (Version->Major == Required->Major) &&
           (AssetFile_CompareVersion(Version, Required->Major, Required->Minor, Required->Patch) >= 0);
}

const char *AssetFile_DescribeType(uint32_t Type)
{
    switch(Type)
    {
        case ASSET_FILE_TYPE_FONT:
            return "font";

        case ASSET_FILE_TYPE_SOUND:
            return "sound";

        case ASSET_FILE_TYPE_SAMPLE:
            return "sample";

        case ASSET_FILE_TYPE_DATA:
            return "data";

        default:
            return "asset";
    }
}
