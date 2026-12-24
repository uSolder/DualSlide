/**
 * @file clip_stream.c
 * @brief Recorded sounds played straight from the drive (clip_stream.h).
 *
 * Each stream's ring is shared by the main loop, which fills it, and the
 * audio context, which plays it, as a single-producer, single-consumer queue
 * of whole blocks. Blocks are numbered from 0 and keep counting through every
 * loop of the sound, so block N is file block N % BlockCount and sits in ring
 * slot N % RingBlocks. Written (main loop) counts the blocks
 * filled; Released (audio context) counts those played. The main loop only
 * fills slots of released blocks, and the audio context only reads blocks
 * below Written.
 */

#include "clip_stream.h"

#include "adpcm.h"
#include "asset_watch.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* Private configuration                                                      */
/* -------------------------------------------------------------------------- */

/* Kept out of the DTCM, which is all asset memory; the processor reads them directly. */
#if defined(__arm__)
#define CLIP_STREAM_MEMORY                  __attribute__((section(".ahb_sram")))
#else
#define CLIP_STREAM_MEMORY
#endif

/* -------------------------------------------------------------------------- */
/* Private types                                                              */
/* -------------------------------------------------------------------------- */

typedef struct
{
    const Mixer_SoundTypeDef *Sound;
    ClipStream_SourceTypeDef Source;
    uint32_t DataBytes;                     /* Bytes of samples or ADPCM blocks */
    uint32_t BlockCount;
    uint32_t BlockBytes;                    /* Bytes of a whole block */
    AssetWatch_HandleTypeDef Watch;         /* Its file, as asset_watch.h watches it */
} ClipStream_ClipTypeDef;

struct ClipStream_Stream
{
    uint8_t Ring[CLIP_STREAM_RING_BYTES] __attribute__((aligned(4)));
    ClipStream_ClipTypeDef *Clip;
    uint32_t BlockBytes;                    /* Set before the stream reaches the audio context */
    uint32_t RingBlocks;
    FAT_CursorTypeDef Cursor;
    uint32_t NextBlock;                     /* File block to read next */
    uint32_t Written;                       /* Main loop: blocks filled */
    uint32_t Released;                      /* Audio context: blocks played */
    uint8_t Finished;                       /* Audio context: the channel let go */
    uint8_t Dead;                           /* Main loop: no more blocks will come */
    bool InUse;
    bool Loop;
    bool Ended;                             /* The last block is in (not looping) */
};

/* -------------------------------------------------------------------------- */
/* Private data                                                               */
/* -------------------------------------------------------------------------- */

static ClipStream_ClipTypeDef ClipStream_Clips[CLIP_STREAM_MAX_CLIPS] CLIP_STREAM_MEMORY;
static ClipStream_StreamTypeDef ClipStream_Streams[CLIP_STREAM_MAX_STREAMS] CLIP_STREAM_MEMORY;
static uint32_t ClipStream_ClipCount;

/* -------------------------------------------------------------------------- */
/* Private functions                                                          */
/* -------------------------------------------------------------------------- */

static AssetWatch_StateTypeDef ClipStream_StateOf(const ClipStream_ClipTypeDef *Clip)
{
    return AssetWatch_GetState(Clip->Watch);
}

/* Every stream of a clip whose file went bad stops at the next audio buffer. */
static void ClipStream_KillBadStreams(void)
{
    for(uint32_t Index = 0U; Index < CLIP_STREAM_MAX_STREAMS; Index++)
    {
        ClipStream_StreamTypeDef *Stream = &ClipStream_Streams[Index];

        if(Stream->InUse && (Stream->Clip != NULL) && (ClipStream_StateOf(Stream->Clip) == ASSET_WATCH_BAD))
        {
            __atomic_store_n(&Stream->Dead, 1U, __ATOMIC_RELEASE);
        }
    }
}

static void ClipStream_MarkBad(ClipStream_ClipTypeDef *Clip)
{
    AssetWatch_MarkBad(Clip->Watch);
    ClipStream_KillBadStreams();
}

/* Fill the stream's free ring slots from its file. */
static void ClipStream_Fill(ClipStream_StreamTypeDef *Stream)
{
    ClipStream_ClipTypeDef *Clip = Stream->Clip;

    if((Clip == NULL) || Stream->Ended || (__atomic_load_n(&Stream->Dead, __ATOMIC_RELAXED) != 0U) ||
       (__atomic_load_n(&Stream->Finished, __ATOMIC_ACQUIRE) != 0U) || (ClipStream_StateOf(Clip) != ASSET_WATCH_GOOD))
    {
        return;
    }

    while((Stream->Written - __atomic_load_n(&Stream->Released, __ATOMIC_ACQUIRE)) < Stream->RingBlocks)
    {
        uint8_t *Slot = &Stream->Ring[(Stream->Written % Stream->RingBlocks) * Stream->BlockBytes];
        const uint32_t Offset = Stream->NextBlock * Clip->BlockBytes;
        const uint32_t Remaining = Clip->DataBytes - Offset;
        const uint32_t Bytes = (Remaining < Clip->BlockBytes) ? Remaining : Clip->BlockBytes;
        const bool Adpcm = Clip->Source.Encoding == MIXER_ENCODING_IMA_ADPCM;

        if(!FAT_ReadWithCursor(&Clip->Source.File, &Stream->Cursor, Clip->Source.SamplesStart + Offset, Slot, Bytes) ||
           (Adpcm && ((Slot[2] > ADPCM_MAX_STEP_INDEX) || (Slot[3] != 0U))))
        {
            ClipStream_MarkBad(Clip);
            return;
        }

        __atomic_store_n(&Stream->Written, Stream->Written + 1U, __ATOMIC_RELEASE);

        if(++Stream->NextBlock >= Clip->BlockCount)
        {
            if(!Stream->Loop)
            {
                Stream->Ended = true;
                return;
            }

            Stream->NextBlock = 0U;
        }
    }
}

static ClipStream_ClipTypeDef *ClipStream_FindClip(const Mixer_SoundTypeDef *Sound)
{
    for(uint32_t Index = 0U; Index < ClipStream_ClipCount; Index++)
    {
        if(ClipStream_Clips[Index].Sound == Sound)
        {
            return &ClipStream_Clips[Index];
        }
    }

    return NULL;
}

static void ClipStream_Reclaim(void)
{
    for(uint32_t Index = 0U; Index < CLIP_STREAM_MAX_STREAMS; Index++)
    {
        ClipStream_StreamTypeDef *Stream = &ClipStream_Streams[Index];

        if(Stream->InUse && (__atomic_load_n(&Stream->Finished, __ATOMIC_ACQUIRE) != 0U))
        {
            Stream->InUse = false;
            Stream->Clip = NULL;
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Public functions                                                           */
/* -------------------------------------------------------------------------- */

bool ClipStream_AddClip(const Mixer_SoundTypeDef *Sound, const ClipStream_SourceTypeDef *Source)
{
    ClipStream_ClipTypeDef *Clip;
    AssetWatch_SourceTypeDef Watched;
    FAT_CursorTypeDef Cursor;
    const bool Adpcm = (Source != NULL) && (Source->Encoding == MIXER_ENCODING_IMA_ADPCM);
    uint32_t DataBytes;

    if((Source == NULL) || ((Source->Encoding != MIXER_ENCODING_IMA_ADPCM) && (Source->Encoding != MIXER_ENCODING_PCM16)) ||
       (Source->SampleCount > (UINT32_MAX / 2U)))
    {
        return false;
    }

    DataBytes = Adpcm ? ADPCM_GetSize(Source->SampleCount) : (Source->SampleCount * 2U);

    if((Sound == NULL) || (Sound->Samples != NULL) || (ClipStream_ClipCount >= CLIP_STREAM_MAX_CLIPS) || (DataBytes == 0U) ||
       (Source->SamplesStart < Source->Base) || (Source->Base > Source->File.Size) || (Source->AssetSize > (Source->File.Size - Source->Base)) ||
       (DataBytes > ((Source->Base + Source->AssetSize) - Source->SamplesStart)) || (Source->SamplesStart > (Source->Base + Source->AssetSize)))
    {
        return false;
    }

    Clip = &ClipStream_Clips[ClipStream_ClipCount];
    memset(Clip, 0, sizeof(*Clip));
    Clip->Sound = Sound;
    Clip->Source = *Source;
    Clip->DataBytes = DataBytes;
    Clip->BlockCount = (Source->SampleCount + ClipStream_BlockSamples(Source->Encoding) - 1U) / ClipStream_BlockSamples(Source->Encoding);
    Clip->BlockBytes = ClipStream_BlockBytes(Source->Encoding);

    /* Every ADPCM block header, as ADPCM_Check() would in memory. */
    memset(&Cursor, 0, sizeof(Cursor));

    for(uint32_t Block = 0U; Adpcm && (Block < Clip->BlockCount); Block++)
    {
        uint8_t Header[ADPCM_BLOCK_HEADER_SIZE];

        if(!FAT_ReadWithCursor(&Source->File, &Cursor, Source->SamplesStart + (Block * ADPCM_BLOCK_SIZE), Header, sizeof(Header)) ||
           (Header[2] > ADPCM_MAX_STEP_INDEX) || (Header[3] != 0U))
        {
            return false;
        }
    }

    Watched.File = Source->File;
    Watched.InAssetsFolder = Source->InAssetsFolder;
    Watched.Base = Source->Base;
    Watched.AssetSize = Source->AssetSize;
    Watched.FileCRC = Source->FileCRC;

    if(!AssetWatch_Add(&Watched, &Clip->Watch))
    {
        return false;
    }

    ClipStream_ClipCount++;
    return true;
}

bool ClipStream_IsClip(const Mixer_SoundTypeDef *Sound)
{
    return (Sound != NULL) && (ClipStream_FindClip(Sound) != NULL);
}

void ClipStream_Reset(void)
{
    for(uint32_t Index = 0U; Index < CLIP_STREAM_MAX_STREAMS; Index++)
    {
        ClipStream_StreamTypeDef *Stream = &ClipStream_Streams[Index];

        if(Stream->InUse)
        {
            /* Freed by ClipStream_Reclaim() once the audio context lets go. */
            __atomic_store_n(&Stream->Dead, 1U, __ATOMIC_RELEASE);
            Stream->Clip = NULL;
        }
    }

    ClipStream_ClipCount = 0U;
}

ClipStream_StreamTypeDef *ClipStream_Start(const Mixer_SoundTypeDef *Sound, bool Loop)
{
    ClipStream_ClipTypeDef *Clip = ClipStream_FindClip(Sound);

    if(Clip == NULL)
    {
        return NULL;
    }

    /* A write not yet looked at may concern this file. */
    AssetWatch_ProcessWrites();
    ClipStream_KillBadStreams();
    ClipStream_Reclaim();

    if(ClipStream_StateOf(Clip) == ASSET_WATCH_BAD)
    {
        return NULL;
    }

    for(uint32_t Index = 0U; Index < CLIP_STREAM_MAX_STREAMS; Index++)
    {
        ClipStream_StreamTypeDef *Stream = &ClipStream_Streams[Index];

        if(Stream->InUse)
        {
            continue;
        }

        memset(&Stream->Cursor, 0, sizeof(Stream->Cursor));
        Stream->Clip = Clip;
        Stream->BlockBytes = Clip->BlockBytes;
        Stream->RingBlocks = CLIP_STREAM_RING_BYTES / Clip->BlockBytes;
        Stream->NextBlock = 0U;
        Stream->Loop = Loop;
        Stream->Ended = false;
        __atomic_store_n(&Stream->Released, 0U, __ATOMIC_RELAXED);
        __atomic_store_n(&Stream->Finished, 0U, __ATOMIC_RELAXED);
        __atomic_store_n(&Stream->Dead, 0U, __ATOMIC_RELAXED);
        __atomic_store_n(&Stream->Written, 0U, __ATOMIC_RELEASE);
        Stream->InUse = true;

        /* Ready to play before the request reaches the audio context. */
        ClipStream_Fill(Stream);
        return Stream;
    }

    return NULL;
}

void ClipStream_Cancel(ClipStream_StreamTypeDef *Stream)
{
    if(Stream != NULL)
    {
        Stream->InUse = false;
        Stream->Clip = NULL;
    }
}

void ClipStream_Service(void)
{
    AssetWatch_Service();
    ClipStream_KillBadStreams();
    ClipStream_Reclaim();

    for(uint32_t Index = 0U; Index < CLIP_STREAM_MAX_STREAMS; Index++)
    {
        if(ClipStream_Streams[Index].InUse)
        {
            ClipStream_Fill(&ClipStream_Streams[Index]);
        }
    }
}

/* Audio context ------------------------------------------------------------ */

const uint8_t *ClipStream_GetBlock(ClipStream_StreamTypeDef *Stream, uint32_t Block)
{
    const uint32_t Written = __atomic_load_n(&Stream->Written, __ATOMIC_ACQUIRE);

    if((Block >= Written) || ((Written - Block) > Stream->RingBlocks))
    {
        return NULL;
    }

    return &Stream->Ring[(Block % Stream->RingBlocks) * Stream->BlockBytes];
}

void ClipStream_Release(ClipStream_StreamTypeDef *Stream, uint32_t Block)
{
    if(Block > Stream->Released)
    {
        __atomic_store_n(&Stream->Released, Block, __ATOMIC_RELEASE);
    }
}

bool ClipStream_IsDead(const ClipStream_StreamTypeDef *Stream)
{
    return __atomic_load_n(&Stream->Dead, __ATOMIC_ACQUIRE) != 0U;
}

void ClipStream_Finish(ClipStream_StreamTypeDef *Stream)
{
    __atomic_store_n(&Stream->Finished, 1U, __ATOMIC_RELEASE);
}
