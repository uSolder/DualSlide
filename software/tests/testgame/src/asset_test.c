/**
 * @file asset_test.c
 * @brief Game API 2.0 check: bundled System Font, sprites (own palette and standard colours), samples at every rate
 *        in PCM16 and ADPCM, and UTF-8 text.
 *
 * Primary plays the next sample; Secondary changes the sprite scale; the left slider moves the hero. The bands
 * are a 5-bit sprite in 24 of this game's colours: every column a different colour, some pixels see-through.
 */

#include "asset_test.h"

#include "app_manager.h"
#include "assets.h"
#include "controls.h"
#include "mixer.h"
#include "render.h"

#include <stdbool.h>
#include <stdint.h>

#define SAMPLE_COUNT (6U)

static const Display_ColourTypeDef AssetTest_Palette[] =
{
    0x101820U, 0xF2AA4CU, 0xE94B3CU, 0x2D9CDBU, 0xF5F5F5U, 0x6FCF97U, 0x9B51E0U, 0x333F4FU,
    /* 8 to 31: a colour wheel, for the 5-bit bands sprite (art/make_art.py) */
    0xF23D3DU, 0xF26A3DU, 0xF2973DU, 0xF2C53DU, 0xF2F23DU, 0xC5F23DU,
    0x97F23DU, 0x6AF23DU, 0x3DF23DU, 0x3DF26AU, 0x3DF297U, 0x3DF2C5U,
    0x3DF2F2U, 0x3DC5F2U, 0x3D97F2U, 0x3D6AF2U, 0x3D3DF2U, 0x6A3DF2U,
    0x973DF2U, 0xC53DF2U, 0xF23DF2U, 0xF23DC5U, 0xF23D97U, 0xF23D6AU
};

enum { INK = 0, ORANGE, RED, BLUE, WHITE, GREEN, PURPLE, SLATE };

static const char *const AssetTest_SampleIds[SAMPLE_COUNT] =
{
    "dualslide.test.chime-24000-pcm16", "dualslide.test.chime-24000-adpcm",
    "dualslide.test.chime-12000-pcm16", "dualslide.test.chime-12000-adpcm",
    "dualslide.test.chime-8000-pcm16",  "dualslide.test.chime-8000-adpcm"
};

static const char *const AssetTest_SampleNames[SAMPLE_COUNT] =
{
    "24000 Hz PCM16", "24000 Hz ADPCM", "12000 Hz PCM16", "12000 Hz ADPCM", "8000 Hz PCM16", "8000 Hz ADPCM"
};

static const Font *AssetTest_Text;
static const Font *AssetTest_Title;
static const Render_SpriteTypeDef *AssetTest_Hero;
static const Render_SpriteTypeDef *AssetTest_Gem;
static const Render_SpriteTypeDef *AssetTest_Bands;
static const uint8_t AssetTest_Scales[] = { 1U, 2U, 3U, 4U, 6U, 8U, 16U, 32U, 100U, 255U };
static uint32_t AssetTest_ScaleIndex;
static const Mixer_SoundTypeDef *AssetTest_Samples[SAMPLE_COUNT];
static uint32_t AssetTest_Next;
static uint32_t AssetTest_Playing = SAMPLE_COUNT;
static uint32_t AssetTest_Time;
static uint8_t AssetTest_Scale = 2U;
static int32_t AssetTest_HeroY;

static bool AssetTest_Init(void)
{
    AssetTest_Text = Assets_GetFont("dualslide.system.font-20");
    AssetTest_Title = Assets_GetFont("dualslide.system.font-bold-28");
    AssetTest_Hero = Assets_GetSprite("dualslide.test.hero");
    AssetTest_Gem = Assets_GetSprite("dualslide.test.gem");
    AssetTest_Bands = Assets_GetSprite("dualslide.test.bands");

    for(uint32_t Index = 0U; Index < SAMPLE_COUNT; Index++)
    {
        AssetTest_Samples[Index] = Assets_GetSample(AssetTest_SampleIds[Index]);
    }

    AssetTest_Next = 0U;
    AssetTest_Playing = SAMPLE_COUNT;
    AssetTest_Time = 0U;
    AssetTest_ScaleIndex = 1U;
    AssetTest_Scale = AssetTest_Scales[AssetTest_ScaleIndex];

    /* The launcher has checked every asset, so all of these are there. */
    return (AssetTest_Text != NULL) && (AssetTest_Title != NULL) && (AssetTest_Hero != NULL) && (AssetTest_Gem != NULL) &&
           (AssetTest_Bands != NULL);
}

static void AssetTest_Update(uint32_t DeltaTimeMilliseconds)
{
    AssetTest_Time += DeltaTimeMilliseconds;
    AssetTest_HeroY = Controls_SliderBetween(CONTROLS_LEFT_SLIDER, 400, 120);

    if(Controls_WasPressed(CONTROLS_PRIMARY))
    {
        AssetTest_Playing = AssetTest_Next;
        Mixer_PlaySound(0U, AssetTest_Samples[AssetTest_Next], false);
        AssetTest_Next = (AssetTest_Next + 1U) % SAMPLE_COUNT;
    }

    if(Controls_WasPressed(CONTROLS_SECONDARY))
    {
        AssetTest_ScaleIndex = (AssetTest_ScaleIndex + 1U) % (sizeof(AssetTest_Scales) / sizeof(AssetTest_Scales[0]));
        AssetTest_Scale = AssetTest_Scales[AssetTest_ScaleIndex];
    }
}

static void AssetTest_Render(Render_TargetTypeDef *Target)
{
    const uint16_t HeroFrame = (uint16_t)((AssetTest_Time / 120U) % AssetTest_Hero->FrameCount);
    const uint16_t GemFrame = (uint16_t)((AssetTest_Time / 400U) % AssetTest_Gem->FrameCount);

    Render_Clear(Target, INK);
    Render_Box(Target, 0, 0, RENDER_WIDTH, 64, SLATE);
    Render_DrawText(Target, AssetTest_Title, "Game API 2.0 asset test", 24, 16, WHITE);
    Render_DrawText(Target, AssetTest_Text, "UTF-8: Crème brûlée, Ærøskøbing, naïve café, Ünïcödé ✓", 24, 80, ORANGE);
    Render_DrawTextf(Target, AssetTest_Text, 24, 110, WHITE, "Primary: next sample (%s)   Secondary: scale %u",
                     AssetTest_SampleNames[AssetTest_Next], (unsigned)AssetTest_Scale);
    Render_DrawTextf(Target, AssetTest_Text, 24, 140, GREEN, "Playing: %s",
                     (AssetTest_Playing < SAMPLE_COUNT) ? AssetTest_SampleNames[AssetTest_Playing] : "nothing");

    /* Every flip at the chosen scale, the hero following the slider. */
    for(uint8_t Flip = 0U; Flip < 4U; Flip++)
    {
        Render_DrawSprite(Target, AssetTest_Hero, HeroFrame, (int16_t)(40 + (Flip * 150)), (int16_t)AssetTest_HeroY, AssetTest_Scale, Flip);
    }

    /* Standard-colour gems, matched to this game's palette, in a row of scales 1 to 8 and off the right edge. */
    for(uint8_t Scale = 1U; Scale <= 8U; Scale++)
    {
        Render_DrawSprite(Target, AssetTest_Gem, GemFrame, (int16_t)(640 + (Scale * 20)), (int16_t)(170 + (Scale * 30)), Scale, RENDER_FLIP_NONE);
    }

    /* The 5-bit bands at 3x, flipped, and at the chosen scale from the bottom-left (large scales run off screen). */
    Render_DrawSprite(Target, AssetTest_Bands, GemFrame, 24, 176, 3U, RENDER_FLIP_NONE);
    Render_DrawSprite(Target, AssetTest_Bands, GemFrame, 24, 212, 3U, RENDER_FLIP_HORIZONTAL);
    Render_DrawSprite(Target, AssetTest_Bands, GemFrame, 24, (int16_t)(480 - 8), AssetTest_Scale, RENDER_FLIP_NONE);
}

static bool AssetTest_DrawSplashScreen(Render_TargetTypeDef *Target)
{
    Render_Box(Target, APP_MANAGER_SPLASH_SCREEN_X, APP_MANAGER_SPLASH_SCREEN_Y, APP_MANAGER_SPLASH_SCREEN_WIDTH, APP_MANAGER_SPLASH_SCREEN_HEIGHT, INK);
    Render_FillCircle(Target, (int16_t)(APP_MANAGER_SPLASH_SCREEN_X + (APP_MANAGER_SPLASH_SCREEN_WIDTH / 2U)),
                      (int16_t)(APP_MANAGER_SPLASH_SCREEN_Y + (APP_MANAGER_SPLASH_SCREEN_HEIGHT / 2U)), 60, ORANGE);
    return true;
}

const AppManager_AppTypeDef AssetTest_App =
{
    .Init = AssetTest_Init,
    .Update = AssetTest_Update,
    .Render = AssetTest_Render,
    .DrawSplashScreen = AssetTest_DrawSplashScreen,
    APP_PALETTE(AssetTest_Palette)
};
