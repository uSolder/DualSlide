/**
 * @file assets.h
 * @brief Fonts, sounds, samples, images and data from asset files, for games.
 *
 * QUICK START
 *
 *   Assets are files of their own (.dsa). List the ones your game uses in
 *   dualslide_add_game():
 *
 *       ASSETS          sdk/assets/SYSTEM-FONT-20.DSA     # shared with other games
 *       PRIVATE_ASSETS  assets/jump.dsa assets/title.dsa  # this game's own
 *
 *   Shared assets travel inside the game file and are installed in the
 *   ASSETS folder of the DualSlide drive when the game is copied there;
 *   private ones stay inside the game file. Either way the game is offered
 *   only when every asset is usable, and they are loaded with it. Fetch them
 *   by identifier, in Init or later (not in static initialisers):
 *
 *       static const Font *Pixel;
 *       static const Sound_TypeDef *Jump;
 *
 *       static bool MyGame_Init(void)
 *       {
 *           Pixel = Assets_GetFont("dualslide.fonts.pixel-16");
 *           Jump = Assets_GetSound("mygame.sounds.jump");
 *           return (Pixel != NULL) && (Jump != NULL);
 *       }
 *
 *       Render_DrawText(Target, Pixel, "Hello", 40, 60, RENDER_WHITE);
 *       Sound_Play(Jump);
 *
 *   Each function returns NULL for an asset the game did not name, or of
 *   another type. Assets stay valid until the game is unloaded. They are
 *   read-only.
 *
 * Make assets with sdk/tools/make_dsa.py. The file layout is in
 * firmware/games/asset_file.h.
 */

#ifndef ASSETS_H
#define ASSETS_H

#include "font.h"
#include "mixer.h"
#include "render.h"
#include "sound.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief A font asset, ready for Render_DrawText() and the other text functions.
 *
 * Its glyphs are read from the drive as text is drawn; only its glyph table
 * and metrics are in asset memory, so Render_TextWidth() never reads the
 * drive. Its bitmap does not point at the pixels: don't read it yourself.
 */
const Font *Assets_GetFont(const char *Identifier);

/**
 * @brief A sound asset, ready for Sound_Play().
 */
const Sound_TypeDef *Assets_GetSound(const char *Identifier);

/**
 * @brief A sample asset (recorded sound), ready for Mixer_PlaySound().
 *
 * Its Encoding is MIXER_ENCODING_PCM16 or MIXER_ENCODING_IMA_ADPCM, and its
 * SampleRate 24000, 12000 or 8000. Every sample asset plays from the drive:
 * it is not loaded, its Samples is NULL and it uses no asset memory.
 */
const Mixer_SoundTypeDef *Assets_GetSample(const char *Identifier);

/**
 * @brief A data asset's bytes.
 *
 * @param Identifier The asset's identifier.
 * @param Size       Receives the number of bytes; may be NULL.
 *
 * @return The bytes, aligned to 32, or NULL.
 */
const void *Assets_GetData(const char *Identifier, uint32_t *Size);

/**
 * @brief A sprite asset, ready for Render_DrawSprite(): a small picture for
 *        details, not for backgrounds. Its colours are the game's palette
 *        numbers.
 *
 * Its frames are read from the drive when they are drawn (never when off the
 * screen); only its header and colours are in asset memory. Its Pixels does
 * not point at the pixels: don't read it yourself.
 */
const Render_SpriteTypeDef *Assets_GetSprite(const char *Identifier);

#ifdef __cplusplus
}
#endif

#endif /* ASSETS_H */
