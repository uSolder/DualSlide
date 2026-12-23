/**
 * @file assets.h
 * @brief Fonts, sounds, samples and data from asset files, for games.
 *
 * QUICK START
 *
 *   Assets are files of their own (.dsa), shared between games. Name the
 *   ones your game needs in dualslide_add_game():
 *
 *       ASSETS  dualslide.fonts.pixel-16@1.0.0:font
 *               mygame.sounds.jump@1.2.0:sound
 *
 *   The DualSlide offers the game only when every asset is in the ASSETS
 *   folder of its drive, and loads them with it. Fetch them by identifier,
 *   in Init or later (not in static initialisers):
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
#include "sound.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief A font asset, ready for Render_DrawText() and the other text functions.
 */
const Font *Assets_GetFont(const char *Identifier);

/**
 * @brief A sound asset, ready for Sound_Play().
 */
const Sound_TypeDef *Assets_GetSound(const char *Identifier);

/**
 * @brief A sample asset (recorded sound), ready for Mixer_PlaySound().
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

#ifdef __cplusplus
}
#endif

#endif /* ASSETS_H */
