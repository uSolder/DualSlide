/**
 * @file clip_stream.h
 * @brief Recorded sounds played straight from the drive.
 *
 * A game's recorded samples (PCM assets, 16-bit PCM or IMA ADPCM) are not
 * loaded into asset memory. The asset library registers each one here, and
 * Mixer_PlaySound() plays it through a stream: a ring of
 * CLIP_STREAM_RING_BYTES holding whole blocks (an ADPCM block, or
 * CLIP_STREAM_PCM_BLOCK_SAMPLES 16-bit samples) that the main loop keeps
 * filled from the file (ClipStream_Service()) and the audio context plays
 * from. The audio context never reads the drive.
 *
 * While a game runs, a computer may still write to the drive. asset_watch.h
 * notes every write and checks again what it touched. A stream whose file is
 * being checked plays what it read before the write, then waits in silence.
 * A file that fails a check is never read again: its streams stop at the next
 * audio buffer, as do those of a game whose assets are unloaded. Nothing read
 * after a write is played before the check that write calls for has passed.
 *
 * Every function runs in the main loop except those marked "audio context".
 */

#ifndef CLIP_STREAM_H
#define CLIP_STREAM_H

#include "adpcm.h"
#include "asset_watch.h"
#include "fat_reader.h"
#include "mixer.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Most samples one game has: every asset it may have. */
#define CLIP_STREAM_MAX_CLIPS               ASSET_WATCH_MAX_ASSETS

/**
 * Streams: two for each application channel (mixer.h), so that every channel
 * can start a sound again in the same frame while the audio context lets go of
 * its old stream.
 */
#define CLIP_STREAM_MAX_STREAMS             (MIXER_APPLICATION_CHANNEL_COUNT * 2U)

/**
 * Bytes of blocks each stream holds: 31 ADPCM blocks (7,936 samples, a third
 * of a second at 24000 Hz), or 16 blocks of 16-bit samples (2,048 samples).
 */
#define CLIP_STREAM_RING_BYTES              (4096U)

/** Samples in a block of a 16-bit PCM stream; an ADPCM stream's blocks are ADPCM_BLOCK_SAMPLES. */
#define CLIP_STREAM_PCM_BLOCK_SAMPLES       (128U)

/** Bytes of CRC checking done per ClipStream_Service() call (asset_watch.h). */
#define CLIP_STREAM_CHECK_BYTES_PER_SERVICE ASSET_WATCH_CHECK_BYTES_PER_SERVICE

typedef struct ClipStream_Stream ClipStream_StreamTypeDef;

/** Samples in each block of a stream of Encoding (MIXER_ENCODING_*). */
static inline uint32_t ClipStream_BlockSamples(uint16_t Encoding)
{
    return (Encoding == MIXER_ENCODING_IMA_ADPCM) ? ADPCM_BLOCK_SAMPLES : CLIP_STREAM_PCM_BLOCK_SAMPLES;
}

/** Bytes of each block of a stream of Encoding (MIXER_ENCODING_*). */
static inline uint32_t ClipStream_BlockBytes(uint16_t Encoding)
{
    return (Encoding == MIXER_ENCODING_IMA_ADPCM) ? ADPCM_BLOCK_SIZE : (CLIP_STREAM_PCM_BLOCK_SAMPLES * 2U);
}

/** Where a streamed sample's file is, as the asset library found it. */
typedef struct
{
    FAT_FileTypeDef File;                   /* The asset file, or for a private asset the game file */
    bool InAssetsFolder;                    /* File is in ASSETS rather than the root folder */
    uint32_t Base;                          /* Where the asset file starts in File */
    uint32_t AssetSize;                     /* The asset file's size */
    uint32_t FileCRC;                       /* The asset file's CRC, as its header gives it */
    uint32_t SamplesStart;                  /* Where the samples or ADPCM blocks start in File */
    uint32_t SampleCount;
    uint16_t Encoding;                      /* MIXER_ENCODING_* */
} ClipStream_SourceTypeDef;

/**
 * @brief Register a streamed sample. Sound is the object games receive; its
 *        Samples must be NULL. Checks every ADPCM block header first.
 * @return false when the file can't be streamed (unreadable, damaged, or too many clips).
 */
bool ClipStream_AddClip(const Mixer_SoundTypeDef *Sound, const ClipStream_SourceTypeDef *Source);

/** @brief Whether Sound is a registered streamed sample. */
bool ClipStream_IsClip(const Mixer_SoundTypeDef *Sound);

/**
 * @brief Forget every clip, when the game's assets are unloaded. Streams still
 *        playing stop producing and are freed once the audio context lets go.
 */
void ClipStream_Reset(void);

/**
 * @brief Take a free stream for Sound and fill its ring.
 * @return The stream, or NULL when Sound is not a clip, its file failed a
 *         check, or every stream is busy.
 */
ClipStream_StreamTypeDef *ClipStream_Start(const Mixer_SoundTypeDef *Sound, bool Loop);

/** @brief Give back a stream the audio context never received. */
void ClipStream_Cancel(ClipStream_StreamTypeDef *Stream);

/** @brief Check what writes touched (AssetWatch_Service()), and refill the rings. Call often: every frame and while waiting. */
void ClipStream_Service(void);

/* Audio context ------------------------------------------------------------ */

/**
 * @brief Block number Block of the stream (counting on through each loop), or
 *        NULL when it has not been read yet.
 */
const uint8_t *ClipStream_GetBlock(ClipStream_StreamTypeDef *Stream, uint32_t Block);

/** @brief Every block before Block has been played and can be refilled. */
void ClipStream_Release(ClipStream_StreamTypeDef *Stream, uint32_t Block);

/** @brief Whether the stream will never deliver another block (its file failed a check). */
bool ClipStream_IsDead(const ClipStream_StreamTypeDef *Stream);

/** @brief The channel has stopped with this stream; it may be reused. */
void ClipStream_Finish(ClipStream_StreamTypeDef *Stream);

#ifdef __cplusplus
}
#endif

#endif /* CLIP_STREAM_H */
