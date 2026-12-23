/**
 * @file font_stream.c
 * @brief Large fonts drawn straight from the drive (font_stream.h).
 *
 * The cache is a ring of bytes filled in order: a new glyph goes after the
 * last one, wrapping to the start when it would not fit, and every cached
 * glyph it overlaps is forgotten. The glyph records are a ring too, so the
 * oldest is reused when all are taken. A glyph is only needed while
 * Render_DrawText() draws it, so forgetting the others is always safe.
 */

#include "font_stream.h"

#include "render_glyphs.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* Private configuration                                                      */
/* -------------------------------------------------------------------------- */

/* Kept out of the DTCM, which is all asset memory. */
#if defined(__arm__)
#define FONT_STREAM_MEMORY                  __attribute__((section(".ahb_sram")))
#else
#define FONT_STREAM_MEMORY
#endif

/* The largest glyph: 255 x 255 pixels at a bit each. */
#define FONT_STREAM_MAX_GLYPH_BYTES         (((255U * 255U) + 7U) / 8U)

_Static_assert(FONT_STREAM_MAX_GLYPH_BYTES <= FONT_STREAM_CACHE_BYTES, "The cache must hold the largest glyph");
_Static_assert(FONT_STREAM_CACHE_BYTES <= UINT16_MAX, "Cache offsets are 16 bits");

/* -------------------------------------------------------------------------- */
/* Private types                                                              */
/* -------------------------------------------------------------------------- */

typedef struct
{
    const Font *FontAsset;
    FontStream_SourceTypeDef Source;
    AssetWatch_HandleTypeDef Watch;
    bool Forgotten;                         /* Its file went bad and its cached glyphs are gone */
    FAT_CursorTypeDef Cursor;
} FontStream_FontTypeDef;

typedef struct
{
    uint16_t Glyph;                         /* Index in the font's glyph table */
    uint16_t Offset;                        /* In FontStream_Cache */
    uint16_t Size;
    uint8_t FontIndex;
    uint8_t Valid;
} FontStream_EntryTypeDef;

/* -------------------------------------------------------------------------- */
/* Private data                                                               */
/* -------------------------------------------------------------------------- */

static FontStream_FontTypeDef FontStream_Fonts[FONT_STREAM_MAX_FONTS] FONT_STREAM_MEMORY;
static FontStream_EntryTypeDef FontStream_Entries[FONT_STREAM_CACHE_GLYPHS] FONT_STREAM_MEMORY;
static uint8_t FontStream_Cache[FONT_STREAM_CACHE_BYTES] FONT_STREAM_MEMORY __attribute__((aligned(4)));
static uint32_t FontStream_FontCount;
static uint32_t FontStream_CacheHead;           /* Where the next glyph goes */
static uint32_t FontStream_EntryHead;           /* The next record to use */
static uint32_t FontStream_Reads;

/* A streamed font's Font.bitmap, never read: Render_DrawText() asks FontStream_GetGlyph(). */
static const uint8_t FontStream_Marker[4];

/* -------------------------------------------------------------------------- */
/* Private functions                                                          */
/* -------------------------------------------------------------------------- */

static FontStream_FontTypeDef *FontStream_Find(const Font *FontAsset, uint32_t *Index)
{
    for(uint32_t Streamed = 0U; Streamed < FontStream_FontCount; Streamed++)
    {
        if(FontStream_Fonts[Streamed].FontAsset == FontAsset)
        {
            *Index = Streamed;
            return &FontStream_Fonts[Streamed];
        }
    }

    return NULL;
}

static void FontStream_ForgetFont(uint32_t FontIndex)
{
    for(uint32_t Entry = 0U; Entry < FONT_STREAM_CACHE_GLYPHS; Entry++)
    {
        if(FontStream_Entries[Entry].Valid && (FontStream_Entries[Entry].FontIndex == FontIndex))
        {
            FontStream_Entries[Entry].Valid = 0U;
        }
    }
}

static const uint8_t *FontStream_Lookup(uint32_t FontIndex, uint32_t Glyph)
{
    for(uint32_t Entry = 0U; Entry < FONT_STREAM_CACHE_GLYPHS; Entry++)
    {
        const FontStream_EntryTypeDef *Cached = &FontStream_Entries[Entry];

        if(Cached->Valid && (Cached->FontIndex == FontIndex) && (Cached->Glyph == Glyph))
        {
            return &FontStream_Cache[Cached->Offset];
        }
    }

    return NULL;
}

/* Room for Size bytes and a record, forgetting what they overlap. */
static FontStream_EntryTypeDef *FontStream_Allocate(uint32_t Size)
{
    FontStream_EntryTypeDef *Entry;

    if((FontStream_CacheHead + Size) > FONT_STREAM_CACHE_BYTES)
    {
        FontStream_CacheHead = 0U;
    }

    for(uint32_t Index = 0U; Index < FONT_STREAM_CACHE_GLYPHS; Index++)
    {
        FontStream_EntryTypeDef *Cached = &FontStream_Entries[Index];

        if(Cached->Valid && (Cached->Offset < (FontStream_CacheHead + Size)) && (FontStream_CacheHead < ((uint32_t)Cached->Offset + Cached->Size)))
        {
            Cached->Valid = 0U;
        }
    }

    Entry = &FontStream_Entries[FontStream_EntryHead];
    FontStream_EntryHead = (FontStream_EntryHead + 1U) % FONT_STREAM_CACHE_GLYPHS;
    Entry->Valid = 0U;
    Entry->Offset = (uint16_t)FontStream_CacheHead;
    Entry->Size = (uint16_t)Size;
    FontStream_CacheHead += Size;

    return Entry;
}

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

bool FontStream_AddFont(const Font *FontAsset, const FontStream_SourceTypeDef *Source)
{
    FontStream_FontTypeDef *Streamed;
    const AssetWatch_SourceTypeDef *Watched = (Source != NULL) ? &Source->Watched : NULL;

    if((FontAsset == NULL) || (Watched == NULL) || (FontStream_FontCount >= FONT_STREAM_MAX_FONTS) ||
       (Source->BitmapStart < Watched->Base) || (Source->BitmapStart > (Watched->Base + Watched->AssetSize)) ||
       (Source->BitmapSize > ((Watched->Base + Watched->AssetSize) - Source->BitmapStart)))
    {
        return false;
    }

    Streamed = &FontStream_Fonts[FontStream_FontCount];
    memset(Streamed, 0, sizeof(*Streamed));
    Streamed->FontAsset = FontAsset;
    Streamed->Source = *Source;

    if(!AssetWatch_Add(Watched, &Streamed->Watch))
    {
        return false;
    }

    FontStream_FontCount++;
    Render_SetGlyphSource(FontStream_GetGlyph);
    return true;
}

bool FontStream_IsStreamed(const Font *FontAsset)
{
    uint32_t Index;

    return (FontAsset != NULL) && (FontStream_Find(FontAsset, &Index) != NULL);
}

const uint8_t *FontStream_NoBitmap(void)
{
    return FontStream_Marker;
}

const uint8_t *FontStream_GetGlyph(const Font *FontAsset, const FontGlyph *Glyph)
{
    FontStream_FontTypeDef *Streamed;
    FontStream_EntryTypeDef *Entry;
    const uint8_t *Cached;
    uint32_t FontIndex;
    uint32_t GlyphIndex;
    uint32_t Size;

    Streamed = FontStream_Find(FontAsset, &FontIndex);

    if(Streamed == NULL)
    {
        return &FontAsset->bitmap[Glyph->bitmapOffset];
    }

    /* A write since the last look may concern this file; a check under way is finished first. */
    AssetWatch_CheckNow(Streamed->Watch);

    if(AssetWatch_GetState(Streamed->Watch) != ASSET_WATCH_GOOD)
    {
        if(!Streamed->Forgotten)
        {
            FontStream_ForgetFont(FontIndex);
            Streamed->Forgotten = true;
        }

        return NULL;
    }

    GlyphIndex = (uint32_t)(Glyph - FontAsset->glyphs);
    Size = (((uint32_t)Glyph->width * Glyph->height) + 7U) / 8U;

    /* The table was checked when it loaded; this guards against it changing since. */
    if((GlyphIndex >= FontAsset->glyphCount) || (Glyph->bitmapOffset > Streamed->Source.BitmapSize) ||
       (Size > (Streamed->Source.BitmapSize - Glyph->bitmapOffset)))
    {
        return NULL;
    }

    if(Size == 0U)
    {
        return FontStream_Marker;
    }

    Cached = FontStream_Lookup(FontIndex, GlyphIndex);

    if(Cached != NULL)
    {
        return Cached;
    }

    Entry = FontStream_Allocate(Size);

    if(!FAT_ReadWithCursor(&Streamed->Source.Watched.File, &Streamed->Cursor, Streamed->Source.BitmapStart + Glyph->bitmapOffset,
                           &FontStream_Cache[Entry->Offset], Size))
    {
        AssetWatch_MarkBad(Streamed->Watch);
        FontStream_ForgetFont(FontIndex);
        Streamed->Forgotten = true;
        return NULL;
    }

    Entry->FontIndex = (uint8_t)FontIndex;
    Entry->Glyph = (uint16_t)GlyphIndex;
    Entry->Valid = 1U;
    FontStream_Reads++;

    return &FontStream_Cache[Entry->Offset];
}

void FontStream_Reset(void)
{
    FontStream_FontCount = 0U;
    FontStream_CacheHead = 0U;
    FontStream_EntryHead = 0U;
    FontStream_Reads = 0U;
    memset(FontStream_Entries, 0, sizeof(FontStream_Entries));
}

uint32_t FontStream_GetReadCount(void)
{
    return FontStream_Reads;
}
