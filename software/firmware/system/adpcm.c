/**
 * @file adpcm.c
 * @brief IMA ADPCM decoding for sample assets.
 */

#include "adpcm.h"

#include <stdbool.h>
#include <stdint.h>

static const uint16_t ADPCM_Steps[ADPCM_MAX_STEP_INDEX + 1U] =
{
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
    107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
    5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
    27086, 29794, 32767
};

static const int8_t ADPCM_IndexChange[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

uint32_t ADPCM_GetSize(uint32_t SampleCount)
{
    const uint32_t Blocks = SampleCount / ADPCM_BLOCK_SAMPLES;
    const uint32_t Rest = SampleCount % ADPCM_BLOCK_SAMPLES;

    /* SampleCount / 256 * 132 stays below 2^32 for any 32-bit count. */
    return (Blocks * ADPCM_BLOCK_SIZE) + ((Rest != 0U) ? (ADPCM_BLOCK_HEADER_SIZE + ((Rest + 1U) / 2U)) : 0U);
}

bool ADPCM_Check(const uint8_t *Data, uint32_t Size, uint32_t SampleCount)
{
    uint32_t Offset;

    if((SampleCount == 0U) || (Size != ADPCM_GetSize(SampleCount)))
    {
        return false;
    }

    for(Offset = 0U; Offset < Size; Offset += ADPCM_BLOCK_SIZE)
    {
        if((Data[Offset + 2U] > ADPCM_MAX_STEP_INDEX) || (Data[Offset + 3U] != 0U))
        {
            return false;
        }
    }

    return true;
}

int16_t ADPCM_GetSample(const uint8_t *Data, uint32_t Position, ADPCM_StateTypeDef *State)
{
    const uint8_t *Block = &Data[(Position / ADPCM_BLOCK_SAMPLES) * ADPCM_BLOCK_SIZE];
    const uint32_t InBlock = Position % ADPCM_BLOCK_SAMPLES;
    const uint8_t Byte = Block[ADPCM_BLOCK_HEADER_SIZE + (InBlock / 2U)];
    const uint32_t Code = ((InBlock & 1U) != 0U) ? (uint32_t)(Byte >> 4U) : (uint32_t)(Byte & 0x0FU);
    uint32_t Step;
    int32_t Difference;

    if(InBlock == 0U)
    {
        State->Predictor = (int16_t)((uint16_t)Block[0] | ((uint16_t)Block[1] << 8U));
        State->StepIndex = Block[2];
    }

    /* Checked data keeps this in range; a clip made in code may not. */
    if(State->StepIndex > ADPCM_MAX_STEP_INDEX)
    {
        State->StepIndex = ADPCM_MAX_STEP_INDEX;
    }

    Step = ADPCM_Steps[State->StepIndex];
    Difference = (int32_t)(Step >> 3U);

    if((Code & 4U) != 0U)
    {
        Difference += (int32_t)Step;
    }

    if((Code & 2U) != 0U)
    {
        Difference += (int32_t)(Step >> 1U);
    }

    if((Code & 1U) != 0U)
    {
        Difference += (int32_t)(Step >> 2U);
    }

    State->Predictor += ((Code & 8U) != 0U) ? -Difference : Difference;
    State->Predictor = (State->Predictor > INT16_MAX) ? INT16_MAX : ((State->Predictor < INT16_MIN) ? INT16_MIN : State->Predictor);

    {
        const int32_t Index = (int32_t)State->StepIndex + ADPCM_IndexChange[Code & 7U];

        State->StepIndex = (Index < 0) ? 0U : (((uint32_t)Index > ADPCM_MAX_STEP_INDEX) ? ADPCM_MAX_STEP_INDEX : (uint32_t)Index);
    }

    return (int16_t)State->Predictor;
}
