/**
 * @file font_stream.h
 * @brief Large fonts drawn straight from the drive.
 *
 * A game's large fonts (more than FONT_STREAM_THRESHOLD_BYTES of data, with
 * the bitmap last, the first FONT_STREAM_MAX_FONTS of them) keep only their
 * header and glyph table in asset memory. Their bitmaps stay in the asset
 * file, and Render_DrawText() reads each glyph through a cache shared by all
 * of them (render_glyphs.h). Widths, line heights and layout never need the
 * drive.
 *
 * The file is watched like a streamed sound's (asset_watch.h). After a write
 * into the file's own data, its CRC is checked in full before the next glyph
 * is read from it; glyphs already cached were read before the write and stay
 * in use once the check passes. A file that fails a check (changed, moved,
 * deleted or unreadable) is never read again: its glyphs are no longer drawn,
 * and the text keeps its place and width. Nothing else changes for the game.
 *
 * Fonts built into the firmware never come here. Every function runs in the
 * main loop.
 */

#ifndef FONT_STREAM_H
#define FONT_STREAM_H

#include "asset_watch.h"
#include "font.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Fonts with more data bytes than this stream (if their bitmap comes last); smaller ones are loaded. */
#define FONT_STREAM_THRESHOLD_BYTES         (16384U)

/** Most streamed fonts one game has; any more are loaded whole. */
#define FONT_STREAM_MAX_FONTS               (8U)

/** Bytes of glyph bitmaps the cache holds, for every streamed font together. The largest glyph is 8,129 bytes. */
#define FONT_STREAM_CACHE_BYTES             (24576U)

/** Glyphs the cache holds at once. */
#define FONT_STREAM_CACHE_GLYPHS            (192U)

/** Where a streamed font's bitmap is, as the asset library found it. */
typedef struct
{
    AssetWatch_SourceTypeDef Watched;       /* Its asset file */
    uint32_t BitmapStart;                   /* Where the bitmap starts in Watched.File */
    uint32_t BitmapSize;
} FontStream_SourceTypeDef;

/**
 * @brief Register a streamed font. FontAsset is the object games receive; its
 *        glyph table must be checked against BitmapSize already.
 * @return false when the file can't be watched, or there are too many fonts.
 */
bool FontStream_AddFont(const Font *FontAsset, const FontStream_SourceTypeDef *Source);

/** @brief Whether FontAsset is a registered streamed font. */
bool FontStream_IsStreamed(const Font *FontAsset);

/** @brief Something non-NULL for a streamed font's Font.bitmap, which is never read. */
const uint8_t *FontStream_NoBitmap(void);

/**
 * @brief The glyph source Render_DrawText() uses (render_glyphs.h): a loaded
 *        font's bitmap in memory, or a streamed font's glyph from the cache,
 *        read from the drive if need be. NULL when the font's file failed a
 *        check.
 */
const uint8_t *FontStream_GetGlyph(const Font *FontAsset, const FontGlyph *Glyph);

/** @brief Forget every font and empty the cache, when the game's assets are unloaded. */
void FontStream_Reset(void);

/** @brief Glyphs read from the drive since the last reset, for measuring. */
uint32_t FontStream_GetReadCount(void);

#ifdef __cplusplus
}
#endif

#endif /* FONT_STREAM_H */
