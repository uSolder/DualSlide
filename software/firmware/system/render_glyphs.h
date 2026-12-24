/**
 * @file render_glyphs.h
 * @brief Where Render_DrawText() finds each glyph's bitmap, and
 *        Render_DrawSprite() each frame's pixels. Firmware only: games never
 *        see this.
 *
 * By default a glyph's bitmap is in memory, at Font.bitmap + bitmapOffset,
 * and a frame at Pixels + Frame x Height x RowBytes. The asset library sets
 * sources that also serve fonts and sprites that stay on the drive
 * (draw_stream.h). A source returns NULL for a glyph or frame it can't
 * supply: it is not drawn, and text after a glyph keeps its place.
 */

#ifndef RENDER_GLYPHS_H
#define RENDER_GLYPHS_H

#include "font.h"
#include "render.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Gives the bitmap of one glyph of a font: (width x height) bits, row
 *        by row, most significant bit first. Valid until the next call.
 */
typedef const uint8_t *(*Render_GlyphSourceTypeDef)(const Font *FontAsset, const FontGlyph *Glyph);

/** @brief Use Source for every glyph; NULL goes back to the default. */
void Render_SetGlyphSource(Render_GlyphSourceTypeDef Source);

/**
 * @brief Gives the pixels of one frame of a sprite: Height rows of RowBytes
 *        bytes. Frame is below FrameCount. Valid until the next call.
 */
typedef const uint8_t *(*Render_FrameSourceTypeDef)(const Render_SpriteTypeDef *Sprite, uint16_t Frame);

/** @brief Use Source for every sprite frame; NULL goes back to the default. */
void Render_SetFrameSource(Render_FrameSourceTypeDef Source);

#ifdef __cplusplus
}
#endif

#endif /* RENDER_GLYPHS_H */
