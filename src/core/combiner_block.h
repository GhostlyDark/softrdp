#ifndef COMBINER_BLOCK_H
#define COMBINER_BLOCK_H

#include <stdint.h>

#define COMBINER_BLOCK_LANES 8u

/* A standard-C value representing one generic-combiner work block. Returning
 * these small aggregates by value lets the optimizer promote them to vector
 * registers without exposing an ISA or prescribing an instruction width. */
typedef struct combiner_block {
    int32_t lane[COMBINER_BLOCK_LANES];
} combiner_block;

static inline combiner_block combiner_block_load_u16(const uint16_t *source)
{
    combiner_block result;
    for (uint32_t lane = 0u; lane < COMBINER_BLOCK_LANES; lane++)
        result.lane[lane] = source[lane];
    return result;
}

static inline combiner_block combiner_block_splat(int32_t value)
{
    combiner_block result;
    for (uint32_t lane = 0u; lane < COMBINER_BLOCK_LANES; lane++)
        result.lane[lane] = value;
    return result;
}

static inline combiner_block combiner_block_add(combiner_block a,
                                                 combiner_block b)
{
    combiner_block result;
    for (uint32_t lane = 0u; lane < COMBINER_BLOCK_LANES; lane++)
        result.lane[lane] = a.lane[lane] + b.lane[lane];
    return result;
}

static inline combiner_block combiner_block_sub(combiner_block a,
                                                 combiner_block b)
{
    combiner_block result;
    for (uint32_t lane = 0u; lane < COMBINER_BLOCK_LANES; lane++)
        result.lane[lane] = a.lane[lane] - b.lane[lane];
    return result;
}

static inline combiner_block combiner_block_mul(combiner_block a,
                                                 combiner_block b)
{
    combiner_block result;
    for (uint32_t lane = 0u; lane < COMBINER_BLOCK_LANES; lane++)
        result.lane[lane] = a.lane[lane] * b.lane[lane];
    return result;
}

static inline combiner_block combiner_block_and(combiner_block a,
                                                 combiner_block b)
{
    combiner_block result;
    for (uint32_t lane = 0u; lane < COMBINER_BLOCK_LANES; lane++)
        result.lane[lane] = a.lane[lane] & b.lane[lane];
    return result;
}

static inline combiner_block combiner_block_xor(combiner_block a,
                                                 combiner_block b)
{
    combiner_block result;
    for (uint32_t lane = 0u; lane < COMBINER_BLOCK_LANES; lane++)
        result.lane[lane] = a.lane[lane] ^ b.lane[lane];
    return result;
}

static inline combiner_block combiner_block_or(combiner_block a,
                                                combiner_block b)
{
    combiner_block result;
    for (uint32_t lane = 0u; lane < COMBINER_BLOCK_LANES; lane++)
        result.lane[lane] = a.lane[lane] | b.lane[lane];
    return result;
}

static inline combiner_block combiner_block_shift_left(combiner_block value,
                                                        uint32_t bits)
{
    combiner_block result;
    for (uint32_t lane = 0u; lane < COMBINER_BLOCK_LANES; lane++)
        result.lane[lane] =
            (int32_t)((uint32_t)value.lane[lane] << bits);
    return result;
}

static inline combiner_block combiner_block_shift_right(
                                               combiner_block value,
                                               uint32_t bits)
{
    combiner_block result;
    for (uint32_t lane = 0u; lane < COMBINER_BLOCK_LANES; lane++)
        result.lane[lane] = value.lane[lane] >> bits;
    return result;
}

static inline combiner_block combiner_block_shift_right_logical(
                                               combiner_block value,
                                               uint32_t bits)
{
    combiner_block result;
    for (uint32_t lane = 0u; lane < COMBINER_BLOCK_LANES; lane++)
        result.lane[lane] =
            (int32_t)((uint32_t)value.lane[lane] >> bits);
    return result;
}

static inline combiner_block combiner_block_equal(combiner_block a,
                                                   combiner_block b)
{
    combiner_block result;
    for (uint32_t lane = 0u; lane < COMBINER_BLOCK_LANES; lane++)
        result.lane[lane] = a.lane[lane] == b.lane[lane] ? -1 : 0;
    return result;
}

static inline combiner_block combiner_block_select(combiner_block mask,
                                                    combiner_block yes,
                                                    combiner_block no)
{
    combiner_block result;
    for (uint32_t lane = 0u; lane < COMBINER_BLOCK_LANES; lane++)
        result.lane[lane] = mask.lane[lane] ? yes.lane[lane] : no.lane[lane];
    return result;
}

#endif
