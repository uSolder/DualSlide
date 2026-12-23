/**
 * @file render_glyphs.h
 * @brief Where Render_DrawText() finds each glyph's bitmap. Firmware only:
 *        games never see this.
 *
 * By default a glyph's bitmap is in memory, at Font.bitmap + bitmapOffset.
 * The asset library sets a source that also serves fonts whose bitmaps stay
 * on the drive (font_stream.h). A source returns NULL for a glyph it can't
 * supply: that glyph is not drawn, and the text after it keeps its place.
 */

#ifndef RENDER_GLYPHS_H
#define RENDER_GLYPHS_H

#include "font.h"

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

#ifdef __cplusplus
}
#endif

#endif /* RENDER_GLYPHS_H */
