#include "sampler_fast.h"

#include <string.h>

#define SR_ALWAYS_INLINE __attribute__((always_inline)) inline

void sampler_fast_compile(rdp_texture_sample_state *sample)
{
    if (!sample) return;

    switch (sample->sampler_class) {
    case RDP_SAMPLER_RGBA16_POINT:
        sample->sampler_operation = RDP_SAMPLER_OP_RGBA16_POINT;
        break;
    case RDP_SAMPLER_RGBA16_BILERP:
        sample->sampler_operation = RDP_SAMPLER_OP_RGBA16_BILERP;
        break;
    case RDP_SAMPLER_I4_BILERP:
        sample->sampler_operation = RDP_SAMPLER_OP_I4_BILERP;
        break;
    case RDP_SAMPLER_CI4_TLUT_BILERP:
        sample->sampler_operation = RDP_SAMPLER_OP_CI4_TLUT_BILERP;
        break;
    case RDP_SAMPLER_CI8_TLUT_BILERP:
        sample->sampler_operation = RDP_SAMPLER_OP_CI8_TLUT_BILERP;
        break;
    case RDP_SAMPLER_I8_BILERP:
        sample->sampler_operation = RDP_SAMPLER_OP_I8_BILERP;
        break;
    case RDP_SAMPLER_IA8_BILERP:
        sample->sampler_operation = RDP_SAMPLER_OP_IA8_BILERP;
        break;
    case RDP_SAMPLER_CI4_TLUT_POINT:
        sample->sampler_operation = RDP_SAMPLER_OP_CI4_TLUT_POINT;
        break;
    default:
        sample->sampler_operation = RDP_SAMPLER_OP_GENERIC;
        break;
    }

    const rdp_tile *tile = &sample->tile;
    /* Both vertical taps must resolve successfully to row zero, for every T.
     * The bound check matters: height alone does not guarantee that. */
    if (sample->sampler_class == RDP_SAMPLER_RGBA16_BILERP &&
        sample->tile_index < 8u && sample->width && sample->height == 1u &&
        sample->bounds.th <= sample->bounds.tl &&
        (tile->clamp_t || !tile->mask_t)) {
        sample->sampler_operation = RDP_SAMPLER_OP_RGBA16_BILERP_SINGLE_ROW;
        return;
    }
    const bool mask_wrap = tile->mask_s && tile->mask_t &&
        !tile->clamp_s && !tile->clamp_t &&
        !tile->mirror_s && !tile->mirror_t &&
        sample->width >= (1u << tile->mask_s) &&
        sample->height >= (1u << tile->mask_t);
    if (!mask_wrap) return;

    sample->wrap_mask_s = (uint16_t)((1u << tile->mask_s) - 1u);
    sample->wrap_mask_t = (uint16_t)((1u << tile->mask_t) - 1u);
    if (sample->sampler_class == RDP_SAMPLER_RGBA16_BILERP)
        sample->sampler_operation = RDP_SAMPLER_OP_RGBA16_BILERP_MASK_WRAP;
    else if (sample->mid_texel)
        return;
    else if (sample->sampler_class == RDP_SAMPLER_I4_BILERP)
        sample->sampler_operation = RDP_SAMPLER_OP_I4_BILERP_MASK_WRAP;
    else if (sample->sampler_class == RDP_SAMPLER_I8_BILERP)
        sample->sampler_operation = RDP_SAMPLER_OP_I8_BILERP_MASK_WRAP;
    else if (sample->sampler_class == RDP_SAMPLER_IA8_BILERP)
        sample->sampler_operation = RDP_SAMPLER_OP_IA8_BILERP_MASK_WRAP;
    else if (sample->sampler_class == RDP_SAMPLER_CI4_TLUT_BILERP)
        sample->sampler_operation = RDP_SAMPLER_OP_CI4_TLUT_BILERP_MASK_WRAP;
}

bool sampler_fast_can_sample_compact_packet(
    const rdp_texture_sample_state *sample)
{
    if (!sample) return false;
    const rdp_sampler_class sampler_class = sample->sampler_class;
    return sample->tile_index < 8u && sample->width && sample->height &&
           (sampler_class == RDP_SAMPLER_I4_BILERP ||
            sampler_class == RDP_SAMPLER_CI4_TLUT_BILERP ||
            sampler_class == RDP_SAMPLER_CI8_TLUT_BILERP ||
            sampler_class == RDP_SAMPLER_I8_BILERP ||
            sampler_class == RDP_SAMPLER_IA8_BILERP);
}

/* RGBA16 mask-wrap counterpart to the compact packet kernel below. Both axes
 * resolve to their power-of-two periods, so no general axis resolver remains
 * in the lane loop. RGBA16 words retain the RDP's odd-row XOR and TMEM wrap. */
static SR_ALWAYS_INLINE uint16_t sample_rgba16_mask_wrap_packet(
    const tmem_state *tmem,
    const rdp_texture_sample_state *sample,
    const int32_t *s_fixed,
    const int32_t *t_fixed,
    uint16_t lanes,
    uint32_t count,
    rdp_color *out,
    bool mid_texel)
{
    const rdp_tile *tile = &sample->tile;
    const uint8_t shift_s = tile->shift_s;
    const uint8_t shift_t = tile->shift_t;
    const int32_t origin_s = (int32_t)tile->sl << 3;
    const int32_t origin_t = (int32_t)tile->tl << 3;
    const uint32_t mask_s = sample->wrap_mask_s;
    const uint32_t mask_t = sample->wrap_mask_t;
    const uint32_t tmem_base = tile->tmem;
    const uint32_t stride = sample->stride;
    uint16_t ok_mask = 0;

    for (uint32_t lane = 0; lane < count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        if (!(lanes & bit)) continue;

        const int32_t shifted_s = shift_tile_coord_fixed5(s_fixed[lane], shift_s);
        const int32_t shifted_t = shift_tile_coord_fixed5(t_fixed[lane], shift_t);
        const int32_t relative_s = shifted_s - origin_s;
        const int32_t relative_t = shifted_t - origin_t;
        const uint32_t s0 = (uint32_t)fixed5_floor_to_texel(relative_s) & mask_s;
        const uint32_t t0 = (uint32_t)fixed5_floor_to_texel(relative_t) & mask_t;
        const uint32_t s1 = (s0 + 1u) & mask_s;
        const uint32_t t1 = (t0 + 1u) & mask_t;
        const uint32_t frac_s = (uint32_t)relative_s & 31u;
        const uint32_t frac_t = (uint32_t)relative_t & 31u;

        #define TMEM_RGBA16_MASK_WRAP_TAP(dst, ls, lt)                           \
            do {                                                                  \
                const uint32_t logical = tmem_base + (lt) * stride + (ls) * 2u;  \
                const uint32_t byte = tmem_physical_word_byte(                   \
                    (logical ^ (((lt) & 1u) ? 4u : 0u)) & 0xfffu);               \
                const uint16_t texel = tmem_read_native16(tmem, byte);            \
                (dst) = tmem_rgba16_decode_table[texel];                          \
            } while (0)

        rdp_color result;
        if (mid_texel && frac_s == 16u && frac_t == 16u) {
            rdp_color c00, c10, c01, c11;
            TMEM_RGBA16_MASK_WRAP_TAP(c00, s0, t0);
            TMEM_RGBA16_MASK_WRAP_TAP(c10, s1, t0);
            TMEM_RGBA16_MASK_WRAP_TAP(c01, s0, t1);
            TMEM_RGBA16_MASK_WRAP_TAP(c11, s1, t1);
            result = (rdp_color){
                (uint8_t)(((uint32_t)c00.r + c10.r + c01.r + c11.r + 2u) >> 2),
                (uint8_t)(((uint32_t)c00.g + c10.g + c01.g + c11.g + 2u) >> 2),
                (uint8_t)(((uint32_t)c00.b + c10.b + c01.b + c11.b + 2u) >> 2),
                (uint8_t)(((uint32_t)c00.a + c10.a + c01.a + c11.a + 2u) >> 2)
            };
        } else if (frac_s + frac_t >= 32u) {
            rdp_color c11, c10, c01;
            TMEM_RGBA16_MASK_WRAP_TAP(c11, s1, t1);
            TMEM_RGBA16_MASK_WRAP_TAP(c10, s1, t0);
            TMEM_RGBA16_MASK_WRAP_TAP(c01, s0, t1);
            result = bilerp_3tap_color(c11, c10, c01,
                                       32u - frac_t, 32u - frac_s);
        } else {
            rdp_color c00, c10, c01;
            TMEM_RGBA16_MASK_WRAP_TAP(c00, s0, t0);
            TMEM_RGBA16_MASK_WRAP_TAP(c10, s1, t0);
            TMEM_RGBA16_MASK_WRAP_TAP(c01, s0, t1);
            result = bilerp_3tap_color(c00, c10, c01, frac_s, frac_t);
        }
        out[lane] = result;
        ok_mask |= bit;
        #undef TMEM_RGBA16_MASK_WRAP_TAP
    }
    return ok_mask;
}

/* Singleton-height clamped textures are one-dimensional. Upper/lower triangle
 * filtering reduces to the same S interpolation; the mid-texel four-tap
 * average also reduces to it at frac_s == 16, with identical rounding.
 * Keep the uniform-coordinate check local to this operation. */
static __attribute__((noinline)) uint16_t sample_rgba16_single_row_packet(
    const tmem_state *tmem,
    const rdp_texture_sample_state *sample,
    const int32_t *s_fixed,
    uint16_t lanes,
    uint32_t count,
    rdp_color *out)
{
    lanes &= count >= 16u ? 0xffffu : (uint16_t)((1u << count) - 1u);
    if (!lanes) return 0u;
    const uint32_t first = (uint32_t)__builtin_ctz((unsigned)lanes);
    const int32_t first_s = s_fixed[first];
    bool uniform = true;
    for (uint32_t lane = first + 1u; lane < count; lane++) {
        if ((lanes & (1u << lane)) && s_fixed[lane] != first_s) {
            uniform = false;
            break;
        }
    }
    const uint16_t work_mask = uniform ? (uint16_t)(1u << first) : lanes;
    const uint32_t work_count = uniform ? first + 1u : count;
    const rdp_tile *tile = &sample->tile;
    const uint8_t shift_s = tile->shift_s;
    const int32_t origin_s = (int32_t)tile->sl << 3;
    const int32_t hi_s = sample->bounds.sh >= sample->bounds.sl
        ? (int32_t)(sample->bounds.sh - sample->bounds.sl) : 0;
    const uint32_t width = sample->width;
    const bool clamp_s = tile->clamp_s || !tile->mask_s;
    const bool mirror_s = tile->mirror_s != 0;
    const uint8_t mask_s = tile->mask_s;
    const uint32_t tmem_base = tile->tmem;
    uint16_t ok_mask = 0u;
    for (uint32_t lane = first; lane < work_count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        if (!(work_mask & bit)) continue;
        const int32_t relative_s =
            shift_tile_coord_fixed5(s_fixed[lane], shift_s) - origin_s;
        uint32_t s0, s1;
        /* Resolve both even when a weight is zero, preserving failure masks. */
        if (!resolve_tile_axis(fixed5_floor_to_texel(relative_s), 0,
                               hi_s, width, clamp_s, mirror_s, mask_s, &s0) ||
            !resolve_tile_axis(fixed5_floor_to_texel(relative_s + 32), 0,
                               hi_s, width, clamp_s, mirror_s, mask_s, &s1))
            continue;
        const uint32_t byte0 = tmem_physical_word_byte(
            (tmem_base + s0 * 2u) & 0xfffu);
        rdp_color result = tmem_rgba16_decode_table[tmem_read_native16(tmem, byte0)];
        const uint32_t frac_s = (uint32_t)relative_s & 31u;
        if (s0 != s1 && frac_s) {
            const uint32_t byte1 = tmem_physical_word_byte(
                (tmem_base + s1 * 2u) & 0xfffu);
            const rdp_color edge = tmem_rgba16_decode_table[
                tmem_read_native16(tmem, byte1)];
            result = bilerp_3tap_color(result, edge, result, frac_s, 0u);
        }
        out[lane] = result;
        ok_mask |= bit;
    }
    if (uniform && ok_mask) {
        const rdp_color result = out[first];
        for (uint32_t lane = first + 1u; lane < count; lane++)
            if (lanes & (1u << lane)) out[lane] = result;
        return lanes;
    }
    return ok_mask;
}

uint16_t sampler_fast_sample_rgba16_packet(
    const tmem_state *tmem,
    const rdp_texture_sample_state *sample,
    const int32_t *s_fixed,
    const int32_t *t_fixed,
    uint16_t lanes,
    uint32_t count,
    rdp_color *out)
{
    if (sample->sampler_operation == RDP_SAMPLER_OP_RGBA16_BILERP_MASK_WRAP) {
        if (sample->mid_texel)
            return sample_rgba16_mask_wrap_packet(tmem, sample, s_fixed,
                                                   t_fixed, lanes, count, out,
                                                   true);
        return sample_rgba16_mask_wrap_packet(tmem, sample, s_fixed, t_fixed,
                                               lanes, count, out, false);
    }
    if (sample->sampler_operation == RDP_SAMPLER_OP_RGBA16_BILERP_SINGLE_ROW)
        return sample_rgba16_single_row_packet(tmem, sample, s_fixed,
                                                lanes, count, out);
    return tmem_sample_rgba16_bilerp_block(tmem, sample, s_fixed, t_fixed,
                                            lanes, count, out);
}

uint16_t sampler_fast_sample_ci4_tlut_point_packet(
    const tmem_state *tmem,
    const rdp_texture_sample_state *sample,
    const int32_t *s_fixed,
    const int32_t *t_fixed,
    uint16_t lanes,
    uint32_t count,
    rdp_color *out)
{
    if (!tmem || !sample || !s_fixed || !t_fixed || !out ||
        sample->tile_index >= 8u || !sample->width || !sample->height)
        return 0u;

    const rdp_tile *tile = &sample->tile;
    const uint8_t shift_s = tile->shift_s;
    const uint8_t shift_t = tile->shift_t;
    const int32_t origin_s = (int32_t)tile->sl << 3;
    const int32_t origin_t = (int32_t)tile->tl << 3;
    const int32_t hi_s = sample->bounds.sh >= sample->bounds.sl
        ? (int32_t)(sample->bounds.sh - sample->bounds.sl) : 0;
    const int32_t hi_t = sample->bounds.th >= sample->bounds.tl
        ? (int32_t)(sample->bounds.th - sample->bounds.tl) : 0;
    const bool clamp_s = tile->clamp_s != 0 || tile->mask_s == 0;
    const bool clamp_t = tile->clamp_t != 0 || tile->mask_t == 0;
    const bool mirror_s = tile->mirror_s != 0;
    const bool mirror_t = tile->mirror_t != 0;
    const uint32_t tmem_base = tile->tmem;
    const uint32_t stride = sample->stride;
    const uint8_t palette = tile->palette;
    const bool tlut_ia = sample->tlut_ia;
    uint16_t ok_mask = 0u;

    for (uint32_t lane = 0; lane < count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        if (!(lanes & bit)) continue;
        const int32_t shifted_s = shift_tile_coord_fixed5(s_fixed[lane], shift_s);
        const int32_t shifted_t = shift_tile_coord_fixed5(t_fixed[lane], shift_t);
        uint32_t local_s, local_t;
        if (!resolve_tile_axis(
                fixed5_floor_to_texel(shifted_s - origin_s), 0, hi_s,
                sample->width, clamp_s, mirror_s, tile->mask_s, &local_s) ||
            !resolve_tile_axis(
                fixed5_floor_to_texel(shifted_t - origin_t), 0, hi_t,
                sample->height, clamp_t, mirror_t, tile->mask_t, &local_t))
            continue;

        const uint32_t row_xor = (local_t & 1u) ? 4u : 0u;
        const uint32_t logical = tmem_base + local_t * stride +
            ((local_s >> 1) ^ row_xor);
        const uint32_t byte = tmem_tlut_texel_byte((logical & 0xfffu) ^ 3u);
        if (!tmem_compact_decode_texel(
                tmem, byte, (uint8_t)(local_s & 1u),
                RDP_SAMPLER_CI4_TLUT_POINT, tlut_ia, palette, &out[lane]))
            continue;
        ok_mask |= bit;
    }
    return ok_mask;
}

/* The operation compiler guarantees that both extents cover their complete
 * masking periods. Coordinate resolution therefore reduces to an AND. */
static SR_ALWAYS_INLINE uint16_t sample_compact_mask_wrap_packet(
    const tmem_state *tmem,
    const rdp_texture_sample_state *sample,
    const int32_t *s_fixed,
    const int32_t *t_fixed,
    uint16_t lanes,
    uint32_t count,
    rdp_color *out,
    rdp_sampler_class sampler_class)
{
    const rdp_tile *tile = &sample->tile;
    const uint8_t shift_s = tile->shift_s;
    const uint8_t shift_t = tile->shift_t;
    const int32_t origin_s = (int32_t)tile->sl << 3;
    const int32_t origin_t = (int32_t)tile->tl << 3;
    const uint32_t mask_s = sample->wrap_mask_s;
    const uint32_t mask_t = sample->wrap_mask_t;
    const uint32_t tmem_base = tile->tmem;
    const uint32_t stride = sample->stride;
    const bool is_4bpp = tile->size == RDP_SIZE_4BPP;
    const bool tlut_ia = sample->tlut_ia;
    const uint8_t palette = tile->palette;
    /* This loop also serves non-TLUT I/IA formats, which retain the upper bank. */
    const uint32_t address_mask =
        sampler_class == RDP_SAMPLER_CI4_TLUT_BILERP ? 0x7ffu : UINT32_MAX;

    uint16_t ok_mask = 0;
    for (uint32_t lane = 0; lane < count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        if (!(lanes & bit)) continue;

        const int32_t shifted_s = shift_tile_coord_fixed5(s_fixed[lane], shift_s);
        const int32_t shifted_t = shift_tile_coord_fixed5(t_fixed[lane], shift_t);
        const int32_t relative_s = shifted_s - origin_s;
        const int32_t relative_t = shifted_t - origin_t;
        const uint32_t s0 = (uint32_t)fixed5_floor_to_texel(relative_s) & mask_s;
        const uint32_t t0 = (uint32_t)fixed5_floor_to_texel(relative_t) & mask_t;
        const uint32_t s1 = (s0 + 1u) & mask_s;
        const uint32_t t1 = (t0 + 1u) & mask_t;
        const uint32_t frac_s = (uint32_t)relative_s & 31u;
        const uint32_t frac_t = (uint32_t)relative_t & 31u;

        #define TMEM_MASK_WRAP_TAP(dst, ls, lt)                                  \
            do {                                                                  \
                const uint32_t rxor = ((lt) & 1u) ? 4u : 0u;                      \
                uint32_t byte;                                                    \
                uint8_t subtexel = 0u;                                            \
                if (is_4bpp) {                                                    \
                    byte = ((tmem_base + (lt) * stride +                        \
                        (((ls) >> 1) ^ rxor)) ^ 3u) & address_mask;              \
                    subtexel = (uint8_t)((ls) & 1u);                              \
                } else {                                                          \
                    byte = ((tmem_base + (lt) * stride + ((ls) ^ rxor)) ^ 3u)    \
                        & address_mask;                                          \
                }                                                                 \
                if (byte >= SR_TMEM_SIZE ||                                       \
                    !tmem_compact_decode_texel(tmem, byte, subtexel,              \
                        sampler_class, tlut_ia, palette, &(dst)))                \
                    goto lane_fallback;                                          \
            } while (0)

        rdp_color result;
        if (frac_s + frac_t >= 32u) {
            rdp_color c11, c10, c01;
            TMEM_MASK_WRAP_TAP(c11, s1, t1);
            TMEM_MASK_WRAP_TAP(c10, s1, t0);
            TMEM_MASK_WRAP_TAP(c01, s0, t1);
            result = bilerp_3tap_color(c11, c10, c01,
                                       32u - frac_t, 32u - frac_s);
        } else {
            rdp_color c00, c10, c01;
            TMEM_MASK_WRAP_TAP(c00, s0, t0);
            TMEM_MASK_WRAP_TAP(c10, s1, t0);
            TMEM_MASK_WRAP_TAP(c01, s0, t1);
            result = bilerp_3tap_color(c00, c10, c01, frac_s, frac_t);
        }
        out[lane] = result;
        ok_mask |= bit;
        continue;

    lane_fallback:
        {
            const uint32_t rxor = (t0 & 1u) ? 4u : 0u;
            uint32_t byte;
            uint8_t subtexel = 0u;
            if (is_4bpp) {
                byte = ((tmem_base + t0 * stride + ((s0 >> 1) ^ rxor)) ^ 3u)
                    & address_mask;
                subtexel = (uint8_t)(s0 & 1u);
            } else {
                byte = ((tmem_base + t0 * stride + (s0 ^ rxor)) ^ 3u)
                    & address_mask;
            }
            if (byte >= SR_TMEM_SIZE) continue;
            if (!tmem_compact_decode_texel(tmem, byte, subtexel,
                                           sampler_class, tlut_ia, palette,
                                           &out[lane]))
                continue;
            ok_mask |= bit;
        }
        #undef TMEM_MASK_WRAP_TAP
    }
    return ok_mask;
}

/* Keep the large CI4/TLUT loop out of the shared compact dispatcher. The
 * implementation is still fully specialized inside this packet entry, while
 * unrelated compact formats pay only the operation switch they already use. */
static __attribute__((noinline)) uint16_t sample_ci4_tlut_bilerp_packet(
    const tmem_state *tmem,
    const rdp_texture_sample_state *sample,
    const int32_t *s_fixed,
    const int32_t *t_fixed,
    uint16_t lanes,
    uint32_t count,
    rdp_color *out)
{
    return tmem_sample_compact_bilerp_block_impl(tmem, sample, s_fixed,
        t_fixed, lanes, count, out, RDP_SAMPLER_CI4_TLUT_BILERP, true, true);
}

uint16_t sampler_fast_sample_compact_packet(
    const tmem_state *tmem,
    const rdp_texture_sample_state *sample,
    const int32_t *s_fixed,
    const int32_t *t_fixed,
    uint16_t lanes,
    uint32_t count,
    rdp_color *out)
{
    switch (sample->sampler_operation) {
    case RDP_SAMPLER_OP_CI4_TLUT_BILERP_MASK_WRAP:
        return sample_compact_mask_wrap_packet(tmem, sample, s_fixed, t_fixed,
            lanes, count, out, RDP_SAMPLER_CI4_TLUT_BILERP);
    case RDP_SAMPLER_OP_CI4_TLUT_BILERP:
        return sample_ci4_tlut_bilerp_packet(tmem, sample, s_fixed, t_fixed,
                                              lanes, count, out);
    case RDP_SAMPLER_OP_I4_BILERP_MASK_WRAP:
        return sample_compact_mask_wrap_packet(tmem, sample, s_fixed, t_fixed,
            lanes, count, out, RDP_SAMPLER_I4_BILERP);
    case RDP_SAMPLER_OP_I8_BILERP_MASK_WRAP:
        return sample_compact_mask_wrap_packet(tmem, sample, s_fixed, t_fixed,
            lanes, count, out, RDP_SAMPLER_I8_BILERP);
    case RDP_SAMPLER_OP_IA8_BILERP_MASK_WRAP:
        return sample_compact_mask_wrap_packet(tmem, sample, s_fixed, t_fixed,
            lanes, count, out, RDP_SAMPLER_IA8_BILERP);
    default:
        return tmem_sample_compact_bilerp_block(tmem, sample, s_fixed, t_fixed,
                                                lanes, count, out);
    }
}

bool sampler_fast_sample_lod_compact_packet(
    const tmem_state *tmem,
    const rdp_texture_sample_state textures0[8],
    const rdp_texture_sample_state textures1[8],
    const uint8_t *tile0,
    const uint8_t *tile1,
    const int32_t *s_fixed,
    const int32_t *t_fixed,
    uint16_t sample_mask,
    uint16_t active_mask,
    uint32_t count,
    rdp_color *texels0,
    rdp_color *texels1,
    uint16_t *success_mask)
{
    if (!tmem || !textures0 || !textures1 || !tile0 || !tile1 ||
        !s_fixed || !t_fixed || !texels0 || !texels1 || !success_mask)
        return false;

    uint64_t selected_pairs = 0u;
    for (uint32_t lane = 0; lane < count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        if (!(sample_mask & bit)) continue;
        if (tile0[lane] >= 8u || tile1[lane] >= 8u) return false;
        const rdp_texture_sample_state *texture0 = &textures0[tile0[lane]];
        const rdp_texture_sample_state *texture1 = &textures1[tile1[lane]];
        if (!sampler_fast_can_sample_compact_packet(texture0) ||
            texture0->convert_enable ||
            !sampler_fast_can_sample_compact_packet(texture1) ||
            texture1->convert_one || texture1->convert_enable)
            return false;
        selected_pairs |= UINT64_C(1) << (tile0[lane] * 8u + tile1[lane]);
    }
    /* More groups replace the short scalar fallback with several tiny packet
     * calls; observed coherent LOD workloads select at most two pairs. */
    if (__builtin_popcountll(selected_pairs) > 2) return false;

    uint16_t ok0_mask = 0u;
    uint16_t ok1_mask = 0u;
    uint16_t remaining = sample_mask;
    while (remaining) {
        const uint32_t first = (uint32_t)__builtin_ctz((unsigned)remaining);
        const uint8_t group_tile0 = tile0[first];
        const uint8_t group_tile1 = tile1[first];
        uint16_t group = 0u;
        for (uint32_t lane = 0; lane < count; lane++) {
            const uint16_t bit = (uint16_t)(1u << lane);
            if ((remaining & bit) && tile0[lane] == group_tile0 &&
                tile1[lane] == group_tile1)
                group |= bit;
        }
        const rdp_texture_sample_state *texture0 = &textures0[group_tile0];
        const rdp_texture_sample_state *texture1 = &textures1[group_tile1];
        const uint16_t group_ok0 = sampler_fast_sample_compact_packet(
            tmem, texture0, s_fixed, t_fixed, group, count, texels0);
        ok0_mask |= group_ok0;
        const uint16_t active_group = group & active_mask;
        /* Compiled states originate from fully initialized arrays, so complete
         * equality means TEXEL1 can reuse TEXEL0, including its success bit. */
        if (active_group && memcmp(texture0, texture1, sizeof(*texture0)) == 0) {
            for (uint32_t lane = 0; lane < count; lane++) {
                const uint16_t bit = (uint16_t)(1u << lane);
                if (active_group & bit) texels1[lane] = texels0[lane];
            }
            ok1_mask |= group_ok0 & active_group;
        } else if (active_group) {
            ok1_mask |= sampler_fast_sample_compact_packet(
                tmem, texture1, s_fixed, t_fixed, active_group, count, texels1);
        }
        remaining &= (uint16_t)~group;
    }

    *success_mask = ok0_mask & (uint16_t)(~active_mask | ok1_mask);
    return true;
}
