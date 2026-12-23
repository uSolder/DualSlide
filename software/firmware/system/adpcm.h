/**
 * @file adpcm.h
 * @brief IMA ADPCM in blocks of 256 samples, as sample assets store it.
 *
 * Each block is a 4-byte header, then its samples as 4-bit codes, two to a
 * byte, the earlier sample in the low four bits:
 *
 *   int16_t Predictor    the decoder's state before the block's first sample
 *   uint8_t StepIndex    0 to ADPCM_MAX_STEP_INDEX
 *   uint8_t Reserved     0
 *
 * Every block holds ADPCM_BLOCK_SAMPLES samples except the last, which holds
 * the rest. docs/file-formats.md, section 6, has the details and an example.
 */

#ifndef ADPCM_H
#define ADPCM_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ADPCM_BLOCK_SAMPLES                 (256U)
#define ADPCM_BLOCK_HEADER_SIZE             (4U)
#define ADPCM_BLOCK_SIZE                    (ADPCM_BLOCK_HEADER_SIZE + (ADPCM_BLOCK_SAMPLES / 2U))
#define ADPCM_MAX_STEP_INDEX                (88U)

/** The decoder's state between samples. */
typedef struct
{
    int32_t Predictor;
    uint32_t StepIndex;
} ADPCM_StateTypeDef;

/** @brief Return the bytes SampleCount samples take, or 0 when that would not fit in 32 bits. */
uint32_t ADPCM_GetSize(uint32_t SampleCount);

/**
 * @brief Check ADPCM data: its size, and every block header.
 *
 * Once it passes, ADPCM_GetSample() reads only within it.
 */
bool ADPCM_Check(const uint8_t *Data, uint32_t Size, uint32_t SampleCount);

/**
 * @brief Return sample Position, decoding onwards from State.
 *
 * Call for positions 0, 1, 2 and so on; position 0 of each block takes its
 * state from the block header, so playback may start again at 0 at any time.
 */
int16_t ADPCM_GetSample(const uint8_t *Data, uint32_t Position, ADPCM_StateTypeDef *State);

#ifdef __cplusplus
}
#endif

#endif /* ADPCM_H */
