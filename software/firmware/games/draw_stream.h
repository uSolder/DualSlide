/**
 * @file draw_stream.h
 * @brief Fonts and sprites drawn straight from the drive.
 *
 * A game's font and sprite assets keep only their headers and tables in asset
 * memory: a font its header, glyph and codepoint tables (the data before its
 * bitmap), a sprite its header and colour table. Glyph bitmaps and sprite
 * frames stay in the asset file. Render_DrawText() and Render_DrawSprite()
 * read each glyph or frame they draw through one cache shared by every font
 * and sprite (render_glyphs.h), so only what is being drawn needs memory.
 * Widths, line heights, layout and sprite sizes never need the drive.
 *
 * Files are watched as asset_watch.h describes. After a write into an asset's
 * own bytes, its CRC is checked in full before the next glyph or frame is read
 * from it; pieces already cached were read before the write and stay in use
 * once the check passes. An asset that fails a check (changed, moved, deleted
 * or unreadable) is never read again: its glyphs and frames are no longer
 * drawn, and text keeps its place and width. Nothing else changes for the
 * game.
 *
 * A font whose bitmap is not last in its data is loaded whole and never comes
 * here, nor do the fonts built into the firmware or sprites a game makes in
 * code. Every function runs in the main loop.
 */

#ifndef DRAW_STREAM_H
#define DRAW_STREAM_H

#include "asset_watch.h"
#include "font.h"
#include "render.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Fonts and sprites one game may stream: every asset it may have. */
#define DRAW_STREAM_MAX_ASSETS              ASSET_WATCH_MAX_ASSETS

/**
 * Bytes of glyphs and frames the cache holds, for every font and sprite
 * together. The largest glyph is 8,129 bytes and the largest frame 10,240
 * (128 x 128 at 5 bits).
 */
#define DRAW_STREAM_CACHE_BYTES             (24576U)

/** Glyphs and frames the cache holds at once. */
#define DRAW_STREAM_CACHE_PIECES            (192U)

/** Where a streamed asset's glyph bitmap or sprite frames are, as the asset library found them. */
typedef struct
{
    AssetWatch_SourceTypeDef Watched;       /* Its asset file */
    uint32_t Start;                         /* Where the bitmap or the first frame starts in Watched.File */
    uint32_t Size;                          /* Bytes of the bitmap, or of every frame */
} DrawStream_SourceTypeDef;

/**
 * @brief Register a streamed font. FontAsset is the object games receive, with
 *        bitmap DrawStream_NoData(); its glyph table must be checked against
 *        Source->Size already.
 * @return false when the file can't be watched, or there are too many assets.
 */
bool DrawStream_AddFont(const Font *FontAsset, const DrawStream_SourceTypeDef *Source);

/**
 * @brief Register a streamed sprite. Sprite is the object games receive, with
 *        Pixels DrawStream_NoData(); Source->Size must be FrameCount x Height x
 *        RowBytes.
 * @return false when the file can't be watched, or there are too many assets.
 */
bool DrawStream_AddSprite(const Render_SpriteTypeDef *Sprite, const DrawStream_SourceTypeDef *Source);

/** @brief Whether Asset (a Font or Render_SpriteTypeDef) is registered here. */
bool DrawStream_IsStreamed(const void *Asset);

/** @brief Something non-NULL for a streamed font's bitmap or sprite's pixels, which are never read. */
const uint8_t *DrawStream_NoData(void);

/**
 * @brief The glyph source Render_DrawText() uses (render_glyphs.h): a loaded
 *        font's bitmap in memory, or a streamed font's glyph from the cache,
 *        read from the drive if need be. NULL when the font failed a check.
 */
const uint8_t *DrawStream_GetGlyph(const Font *FontAsset, const FontGlyph *Glyph);

/**
 * @brief The frame source Render_DrawSprite() uses (render_glyphs.h): a sprite's
 *        frame in memory, or a streamed sprite's frame from the cache, read from
 *        the drive if need be. NULL when the sprite failed a check.
 */
const uint8_t *DrawStream_GetFrame(const Render_SpriteTypeDef *Sprite, uint16_t Frame);

/** @brief Forget every asset and empty the cache, when the game's assets are unloaded. */
void DrawStream_Reset(void);

/** @brief Glyphs and frames read from the drive since the last reset, for measuring. */
uint32_t DrawStream_GetReadCount(void);

#ifdef __cplusplus
}
#endif

#endif /* DRAW_STREAM_H */
