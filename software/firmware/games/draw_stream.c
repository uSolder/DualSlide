/**
 * @file draw_stream.c
 * @brief Fonts and sprites drawn straight from the drive (draw_stream.h).
 *
 * The cache is a ring of bytes filled in order: a new piece (a glyph or a
 * frame) goes after the last one, wrapping to the start when it would not
 * fit, and every cached piece it overlaps is forgotten. The piece records are
 * a ring too, so the oldest is reused when all are taken. A piece is only
 * needed while Render_DrawText() or Render_DrawSprite() draws it, so
 * forgetting the others is always safe. Records are found through a small
 * hash table, so looking a glyph up costs the same however full the cache is.
 */

#include "draw_stream.h"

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
#define DRAW_STREAM_MEMORY                  __attribute__((section(".ahb_sram")))
#else
#define DRAW_STREAM_MEMORY
#endif

/* The largest glyph: 255 x 255 pixels at a bit each. */
#define DRAW_STREAM_MAX_GLYPH_BYTES         (((255U * 255U) + 7U) / 8U)

/* The largest frame: 128 x 128 pixels at 5 bits. */
#define DRAW_STREAM_MAX_FRAME_BYTES         (128U * ((128U * 5U + 7U) / 8U))

/* Hash buckets; a power of two. */
#define DRAW_STREAM_BUCKETS                 (128U)

/* An empty bucket or the end of a chain. */
#define DRAW_STREAM_NONE                    (0xFFFFU)

_Static_assert(DRAW_STREAM_MAX_GLYPH_BYTES <= DRAW_STREAM_CACHE_BYTES, "The cache must hold the largest glyph");
_Static_assert(DRAW_STREAM_MAX_FRAME_BYTES <= DRAW_STREAM_CACHE_BYTES, "The cache must hold the largest frame");
_Static_assert(DRAW_STREAM_CACHE_BYTES <= UINT16_MAX, "Cache offsets are 16 bits");
_Static_assert(DRAW_STREAM_CACHE_PIECES < DRAW_STREAM_NONE, "Record numbers are 16 bits");
_Static_assert(DRAW_STREAM_MAX_ASSETS <= 255U, "Asset numbers are 8 bits");

/* -------------------------------------------------------------------------- */
/* Private types                                                              */
/* -------------------------------------------------------------------------- */

typedef struct
{
    const void *Asset;                      /* The Font or Render_SpriteTypeDef games receive */
    bool IsSprite;
    bool Forgotten;                         /* Its file went bad and its cached pieces are gone */
    uint32_t FrameBytes;                    /* Sprites: bytes of one frame */
    DrawStream_SourceTypeDef Source;
    AssetWatch_HandleTypeDef Watch;
    FAT_CursorTypeDef Cursor;
} DrawStream_AssetTypeDef;

typedef struct
{
    uint16_t Piece;                         /* Glyph index in the font's table, or frame number */
    uint16_t Offset;                        /* In DrawStream_Cache */
    uint16_t Size;
    uint16_t Next;                          /* Next record in the same bucket */
    uint8_t AssetIndex;
    uint8_t Valid;
} DrawStream_EntryTypeDef;

/* -------------------------------------------------------------------------- */
/* Private data                                                               */
/* -------------------------------------------------------------------------- */

static DrawStream_AssetTypeDef DrawStream_Assets[DRAW_STREAM_MAX_ASSETS] DRAW_STREAM_MEMORY;
static DrawStream_EntryTypeDef DrawStream_Entries[DRAW_STREAM_CACHE_PIECES] DRAW_STREAM_MEMORY;
static uint16_t DrawStream_Buckets[DRAW_STREAM_BUCKETS] DRAW_STREAM_MEMORY;
static uint8_t DrawStream_Cache[DRAW_STREAM_CACHE_BYTES] DRAW_STREAM_MEMORY __attribute__((aligned(4)));
static uint32_t DrawStream_AssetCount;
static uint32_t DrawStream_LastAsset;           /* Most pieces come from the asset of the one before */
static uint32_t DrawStream_CacheHead;           /* Where the next piece goes */
static uint32_t DrawStream_EntryHead;           /* The next record to use */
static uint32_t DrawStream_Reads;

/* A streamed font's Font.bitmap and sprite's Pixels, never read: the render functions ask this module. */
static const uint8_t DrawStream_Marker[4];

/* -------------------------------------------------------------------------- */
/* Private functions                                                          */
/* -------------------------------------------------------------------------- */

static DrawStream_AssetTypeDef *DrawStream_Find(const void *Asset, uint32_t *Index)
{
    if((DrawStream_LastAsset < DrawStream_AssetCount) && (DrawStream_Assets[DrawStream_LastAsset].Asset == Asset))
    {
        *Index = DrawStream_LastAsset;
        return &DrawStream_Assets[DrawStream_LastAsset];
    }

    for(uint32_t Streamed = 0U; Streamed < DrawStream_AssetCount; Streamed++)
    {
        if(DrawStream_Assets[Streamed].Asset == Asset)
        {
            DrawStream_LastAsset = Streamed;
            *Index = Streamed;
            return &DrawStream_Assets[Streamed];
        }
    }

    return NULL;
}

static uint32_t DrawStream_Bucket(uint32_t AssetIndex, uint32_t Piece)
{
    return ((AssetIndex * 37U) + Piece) & (DRAW_STREAM_BUCKETS - 1U);
}

/* Takes a valid record out of its bucket and marks it unused. */
static void DrawStream_Unlink(uint32_t Entry)
{
    DrawStream_EntryTypeDef *Cached = &DrawStream_Entries[Entry];
    uint16_t *Link = &DrawStream_Buckets[DrawStream_Bucket(Cached->AssetIndex, Cached->Piece)];

    while(*Link != DRAW_STREAM_NONE)
    {
        if(*Link == Entry)
        {
            *Link = Cached->Next;
            break;
        }

        Link = &DrawStream_Entries[*Link].Next;
    }

    Cached->Valid = 0U;
}

static void DrawStream_ForgetAsset(uint32_t AssetIndex)
{
    for(uint32_t Entry = 0U; Entry < DRAW_STREAM_CACHE_PIECES; Entry++)
    {
        if(DrawStream_Entries[Entry].Valid && (DrawStream_Entries[Entry].AssetIndex == AssetIndex))
        {
            DrawStream_Unlink(Entry);
        }
    }
}

static const uint8_t *DrawStream_Lookup(uint32_t AssetIndex, uint32_t Piece)
{
    uint16_t Entry = DrawStream_Buckets[DrawStream_Bucket(AssetIndex, Piece)];

    while(Entry != DRAW_STREAM_NONE)
    {
        const DrawStream_EntryTypeDef *Cached = &DrawStream_Entries[Entry];

        if((Cached->AssetIndex == AssetIndex) && (Cached->Piece == Piece))
        {
            return &DrawStream_Cache[Cached->Offset];
        }

        Entry = Cached->Next;
    }

    return NULL;
}

/* Room for Size bytes and a record, forgetting what they overlap. */
static uint32_t DrawStream_Allocate(uint32_t Size)
{
    uint32_t Entry;

    if((DrawStream_CacheHead + Size) > DRAW_STREAM_CACHE_BYTES)
    {
        DrawStream_CacheHead = 0U;
    }

    for(uint32_t Index = 0U; Index < DRAW_STREAM_CACHE_PIECES; Index++)
    {
        const DrawStream_EntryTypeDef *Cached = &DrawStream_Entries[Index];

        if(Cached->Valid && (Cached->Offset < (DrawStream_CacheHead + Size)) && (DrawStream_CacheHead < ((uint32_t)Cached->Offset + Cached->Size)))
        {
            DrawStream_Unlink(Index);
        }
    }

    Entry = DrawStream_EntryHead;
    DrawStream_EntryHead = (DrawStream_EntryHead + 1U) % DRAW_STREAM_CACHE_PIECES;

    if(DrawStream_Entries[Entry].Valid)
    {
        DrawStream_Unlink(Entry);
    }

    DrawStream_Entries[Entry].Offset = (uint16_t)DrawStream_CacheHead;
    DrawStream_Entries[Entry].Size = (uint16_t)Size;
    DrawStream_CacheHead += Size;

    return Entry;
}

static bool DrawStream_Add(const void *Asset, bool IsSprite, uint32_t FrameBytes, const DrawStream_SourceTypeDef *Source)
{
    DrawStream_AssetTypeDef *Streamed;
    const AssetWatch_SourceTypeDef *Watched = (Source != NULL) ? &Source->Watched : NULL;

    if((Asset == NULL) || (Watched == NULL) || (DrawStream_AssetCount >= DRAW_STREAM_MAX_ASSETS) ||
       (Source->Start < Watched->Base) || (Source->Start > (Watched->Base + Watched->AssetSize)) ||
       (Source->Size > ((Watched->Base + Watched->AssetSize) - Source->Start)))
    {
        return false;
    }

    if(DrawStream_AssetCount == 0U)
    {
        DrawStream_Reset();
    }

    Streamed = &DrawStream_Assets[DrawStream_AssetCount];
    memset(Streamed, 0, sizeof(*Streamed));
    Streamed->Asset = Asset;
    Streamed->IsSprite = IsSprite;
    Streamed->FrameBytes = FrameBytes;
    Streamed->Source = *Source;

    if(!AssetWatch_Add(Watched, &Streamed->Watch))
    {
        return false;
    }

    DrawStream_AssetCount++;
    Render_SetGlyphSource(DrawStream_GetGlyph);
    Render_SetFrameSource(DrawStream_GetFrame);
    return true;
}

/*
 * Piece Piece of a streamed asset: Size bytes at Offset in its bitmap or
 * frames, from the cache or the drive. NULL when the asset went bad.
 */
static const uint8_t *DrawStream_GetPiece(DrawStream_AssetTypeDef *Streamed, uint32_t AssetIndex, uint32_t Piece, uint32_t Offset, uint32_t Size)
{
    const uint8_t *Cached;
    uint32_t Entry;

    /* A write since the last look may concern this asset; a check under way is finished first. */
    AssetWatch_CheckNow(Streamed->Watch);

    if(AssetWatch_GetState(Streamed->Watch) != ASSET_WATCH_GOOD)
    {
        if(!Streamed->Forgotten)
        {
            DrawStream_ForgetAsset(AssetIndex);
            Streamed->Forgotten = true;
        }

        return NULL;
    }

    Cached = DrawStream_Lookup(AssetIndex, Piece);

    if(Cached != NULL)
    {
        return Cached;
    }

    Entry = DrawStream_Allocate(Size);

    if(!FAT_ReadWithCursor(&Streamed->Source.Watched.File, &Streamed->Cursor, Streamed->Source.Start + Offset,
                           &DrawStream_Cache[DrawStream_Entries[Entry].Offset], Size))
    {
        AssetWatch_MarkBad(Streamed->Watch);
        DrawStream_ForgetAsset(AssetIndex);
        Streamed->Forgotten = true;
        return NULL;
    }

    {
        DrawStream_EntryTypeDef *Record = &DrawStream_Entries[Entry];
        uint16_t *Bucket = &DrawStream_Buckets[DrawStream_Bucket(AssetIndex, Piece)];

        Record->AssetIndex = (uint8_t)AssetIndex;
        Record->Piece = (uint16_t)Piece;
        Record->Valid = 1U;
        Record->Next = *Bucket;
        *Bucket = (uint16_t)Entry;
    }

    DrawStream_Reads++;
    return &DrawStream_Cache[DrawStream_Entries[Entry].Offset];
}

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

bool DrawStream_AddFont(const Font *FontAsset, const DrawStream_SourceTypeDef *Source)
{
    return DrawStream_Add(FontAsset, false, 0U, Source);
}

bool DrawStream_AddSprite(const Render_SpriteTypeDef *Sprite, const DrawStream_SourceTypeDef *Source)
{
    uint32_t FrameBytes;

    if((Sprite == NULL) || (Source == NULL))
    {
        return false;
    }

    FrameBytes = (uint32_t)Sprite->Height * Sprite->RowBytes;

    if((FrameBytes == 0U) || (FrameBytes > DRAW_STREAM_MAX_FRAME_BYTES) || (Source->Size != (FrameBytes * Sprite->FrameCount)))
    {
        return false;
    }

    return DrawStream_Add(Sprite, true, FrameBytes, Source);
}

bool DrawStream_IsStreamed(const void *Asset)
{
    uint32_t Index;

    return (Asset != NULL) && (DrawStream_Find(Asset, &Index) != NULL);
}

const uint8_t *DrawStream_NoData(void)
{
    return DrawStream_Marker;
}

const uint8_t *DrawStream_GetGlyph(const Font *FontAsset, const FontGlyph *Glyph)
{
    DrawStream_AssetTypeDef *Streamed = NULL;
    uint32_t AssetIndex;
    uint32_t GlyphIndex;
    uint32_t Size;

    if(FontAsset->bitmap == DrawStream_Marker)
    {
        Streamed = DrawStream_Find(FontAsset, &AssetIndex);
    }

    if((Streamed == NULL) || Streamed->IsSprite)
    {
        return (FontAsset->bitmap == DrawStream_Marker) ? NULL : &FontAsset->bitmap[Glyph->bitmapOffset];
    }

    GlyphIndex = (uint32_t)(Glyph - FontAsset->glyphs);
    Size = (((uint32_t)Glyph->width * Glyph->height) + 7U) / 8U;

    /* The table was checked when it loaded; this guards against it changing since. */
    if((GlyphIndex >= FontAsset->glyphCount) || (Glyph->bitmapOffset > Streamed->Source.Size) ||
       (Size > (Streamed->Source.Size - Glyph->bitmapOffset)))
    {
        return NULL;
    }

    if(Size == 0U)
    {
        return DrawStream_Marker;
    }

    return DrawStream_GetPiece(Streamed, AssetIndex, GlyphIndex, Glyph->bitmapOffset, Size);
}

const uint8_t *DrawStream_GetFrame(const Render_SpriteTypeDef *Sprite, uint16_t Frame)
{
    DrawStream_AssetTypeDef *Streamed = NULL;
    uint32_t AssetIndex;

    if(Sprite->Pixels == DrawStream_Marker)
    {
        Streamed = DrawStream_Find(Sprite, &AssetIndex);
    }

    if((Streamed == NULL) || !Streamed->IsSprite)
    {
        return (Sprite->Pixels == DrawStream_Marker) ? NULL :
               &Sprite->Pixels[(uint32_t)Frame * Sprite->Height * Sprite->RowBytes];
    }

    if(Frame >= Sprite->FrameCount)
    {
        return NULL;
    }

    return DrawStream_GetPiece(Streamed, AssetIndex, Frame, (uint32_t)Frame * Streamed->FrameBytes, Streamed->FrameBytes);
}

void DrawStream_Reset(void)
{
    DrawStream_AssetCount = 0U;
    DrawStream_LastAsset = 0U;
    DrawStream_CacheHead = 0U;
    DrawStream_EntryHead = 0U;
    DrawStream_Reads = 0U;
    memset(DrawStream_Entries, 0, sizeof(DrawStream_Entries));
    memset(DrawStream_Buckets, 0xFF, sizeof(DrawStream_Buckets));
}

uint32_t DrawStream_GetReadCount(void)
{
    return DrawStream_Reads;
}
