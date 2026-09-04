/*
 * Copyright (c) 2026 PixelMechanic0
 * Licensed under the MIT License.
 *
 * Project: https://github.com/PixelMechanic0/softrdp
 */

#include <string.h>

#include "pipeline.h"
#include "framebuffer.h"
#include "rdp_memory.h"
#include "tmem.h"
#include "fragment.h"
#include "combiner_fast.h"
#include "fragment_fast.h"
#include "sampler_fast.h"
#if SOFTRDP_FRAGMENT_PROFILE
#include "fragment_profile_internal.h"
#endif

#define SR_ALWAYS_INLINE __attribute__((always_inline)) inline

pipeline_outputs pipeline_combine_pixel(const rdp_color_pipeline_state *state, const pipeline_inputs *inputs)
{
    pipeline_outputs out = { .coverage = 7 };
    if (!state || !inputs) {
        out.color = (rdp_color){0, 0, 0, 255};
        return out;
    }
    pipeline_inputs local_inputs = *inputs;
    local_inputs.k4 = (uint16_t)state->convert_k4;
    local_inputs.k5 = (uint16_t)state->convert_k5;
    out.color = rdp_combiner_evaluate(&state->program, state->cycle_type, &local_inputs);
    return out;
}
static uint8_t shade_component_to_u8(int32_t value)
{
    int32_t component = value >> 16;
    return component < 0 ? 0 : (component > 255 ? 255 : (uint8_t)component);
}

static int32_t triangle_coord_fixed5(int32_t interpolated)
{
    return (int16_t)((uint32_t)interpolated >> 16);
}

static void perspective_divide_pair_packet(const int32_t *restrict s,
                                           const int32_t *restrict t,
                                           const int32_t *restrict w,
                                           int32_t *restrict output_s,
                                           int32_t *restrict output_t,
                                           bool *restrict lod_clamp,
                                           uint32_t count)
{
    /* S and T share one reciprocal. The body is branch-free so the compiler
     * vectorizes the lane loop itself; the null check on lod_clamp is hoisted
     * out because a branch inside the loop would block that. */
    if (lod_clamp) {
        for (uint32_t lane = 0; lane < count; lane++) {
            /* The texture-coordinate divider consumes the signed upper 16 bits
             * of the interpolants, not the complete 16.16 accumulator values. */
            const int32_t quantized_s = (int16_t)((uint32_t)s[lane] >> 16);
            const int32_t quantized_t = (int16_t)((uint32_t)t[lane] >> 16);
            const int32_t quantized_w = (int16_t)((uint32_t)w[lane] >> 16);
            const bool invalid = quantized_w <= 0;
            const double scale = 32768.0 / (double)(invalid ? 1 : quantized_w);
            const double divided_s = (double)quantized_s * scale;
            const double divided_t = (double)quantized_t * scale;
            const bool out_of_range = invalid ||
                divided_s < -65536.0 || divided_s > 65535.0 ||
                divided_t < -65536.0 || divided_t > 65535.0;
            output_s[lane] = invalid ? 0x7fff :
                             divided_s < -65536.0 ? -65536 :
                             divided_s > 65535.0 ? 65535 : (int32_t)divided_s;
            output_t[lane] = invalid ? 0x7fff :
                             divided_t < -65536.0 ? -65536 :
                             divided_t > 65535.0 ? 65535 : (int32_t)divided_t;
            /* Accumulating rather than assigning: callers pass one flag array
             * across several divides and expect a set flag to survive. */
            lod_clamp[lane] = lod_clamp[lane] || out_of_range;
        }
        return;
    }

    for (uint32_t lane = 0; lane < count; lane++) {
        const int32_t quantized_s = (int16_t)((uint32_t)s[lane] >> 16);
        const int32_t quantized_t = (int16_t)((uint32_t)t[lane] >> 16);
        const int32_t quantized_w = (int16_t)((uint32_t)w[lane] >> 16);
        const bool invalid = quantized_w <= 0;
        const double scale = 32768.0 / (double)(invalid ? 1 : quantized_w);
        const double divided_s = (double)quantized_s * scale;
        const double divided_t = (double)quantized_t * scale;
        output_s[lane] = invalid ? 0x7fff :
                         divided_s < -65536.0 ? -65536 :
                         divided_s > 65535.0 ? 65535 : (int32_t)divided_s;
        output_t[lane] = invalid ? 0x7fff :
                         divided_t < -65536.0 ? -65536 :
                         divided_t > 65535.0 ? 65535 : (int32_t)divided_t;
    }
}

typedef struct rdp_lod_result {
    uint16_t fraction;
    uint8_t tile0;
    uint8_t tile1;
} rdp_lod_result;

static int32_t sign_extend_17(int32_t value)
{
    const uint32_t bits = (uint32_t)value & 0x1ffffu;
    return (int32_t)((bits ^ 0x10000u) - 0x10000u);
}

static uint32_t lod_delta(int32_t scurr, int32_t snext,
                          int32_t tcurr, int32_t tnext,
                          uint32_t previous)
{
    int32_t ds = sign_extend_17(snext) - sign_extend_17(scurr);
    int32_t dt = sign_extend_17(tnext) - sign_extend_17(tcurr);
    if (((uint32_t)ds & 0x20000u) != 0u) ds = (int32_t)(~ds & 0x1ffff);
    if (((uint32_t)dt & 0x20000u) != 0u) dt = (int32_t)(~dt & 0x1ffff);
    uint32_t delta = (uint32_t)(ds > dt ? ds : dt);
    if (previous > delta) delta = previous;
    uint32_t lod = delta & 0x7fffu;
    if (delta & 0x1c000u) lod |= 0x4000u;
    return lod;
}

static uint32_t lod_log2_level(uint32_t value)
{
    uint32_t level = 0u;
    while (value >>= 1u) level++;
    return level;
}

static rdp_lod_result resolve_lod(const rdp_primitive_state *primitive,
                                  int32_t s, int32_t t,
                                  int32_t sx, int32_t tx,
                                  int32_t sy, int32_t ty,
                                  bool lod_clamp)
{
    uint32_t lod = 0u;
    if (!lod_clamp) {
        lod = lod_delta(s, sx, t, tx, 0u);
        lod = lod_delta(s, sy, t, ty, lod);
    }

    uint32_t level = 0u;
    bool magnify;
    bool distant;
    uint16_t fraction;
    if ((lod & 0x4000u) || lod_clamp) {
        magnify = false;
        distant = true;
        fraction = 0xffu;
    } else if (lod < primitive->lod_min_level) {
        magnify = true;
        distant = primitive->lod_max_level == 0u;
        if (!primitive->sharpen_lod && !primitive->detail_lod)
            fraction = distant ? 0xffu : 0u;
        else {
            fraction = (uint16_t)(primitive->lod_min_level << 3);
            if (primitive->sharpen_lod) fraction |= 0x100u;
        }
    } else if (lod < 32u) {
        magnify = true;
        distant = primitive->lod_max_level == 0u;
        if (!primitive->sharpen_lod && !primitive->detail_lod)
            fraction = distant ? 0xffu : 0u;
        else {
            fraction = (uint16_t)(lod << 3);
            if (primitive->sharpen_lod) fraction |= 0x100u;
        }
    } else {
        magnify = false;
        level = lod_log2_level((lod >> 5) & 0xffu);
        distant = primitive->lod_max_level
            ? ((lod & 0x6000u) != 0u || level >= primitive->lod_max_level)
            : true;
        fraction = (!primitive->sharpen_lod && !primitive->detail_lod && distant)
            ? 0xffu : (uint16_t)(((lod << 3) >> level) & 0xffu);
    }

    uint8_t tile0 = primitive->lod_base_tile;
    uint8_t tile1 = tile0;
    if (primitive->texture_lod) {
        if (distant) level = primitive->lod_max_level;
        if (!primitive->detail_lod) {
            tile0 = (uint8_t)((primitive->lod_base_tile + level) & 7u);
            tile1 = (distant || (!primitive->sharpen_lod && magnify))
                ? tile0 : (uint8_t)((tile0 + 1u) & 7u);
        } else {
            tile0 = (uint8_t)((primitive->lod_base_tile + level +
                               (magnify ? 0u : 1u)) & 7u);
            tile1 = (uint8_t)((primitive->lod_base_tile + level +
                               (!distant && !magnify ? 2u : 1u)) & 7u);
        }
    }
    return (rdp_lod_result){ fraction, tile0, tile1 };
}

static void store_texel(uint16_t destination[4][RDP_TEXEL_LANES],
                        uint32_t lane, rdp_color texel)
{
    destination[0][lane] = texel.r;
    destination[1][lane] = texel.g;
    destination[2][lane] = texel.b;
    destination[3][lane] = texel.a;
}

static inline void store_texel_wide(uint16_t destination[4][RDP_TEXEL_LANES],
                                    uint32_t lane, const uint16_t color[4])
{
    for (uint32_t component = 0; component < 4u; component++)
        destination[component][lane] = color[component];
}

/*
 * A texture fetch cannot fail on hardware: TMEM is 4 KiB and every address
 * wraps inside it, so a degenerate tile descriptor still yields some texel.
 * Our samplers report failure when the tile layout has no extent at all
 * (tmem_tile_sample_layout), which is a property of this implementation, not
 * of the RDP.
 *
 * Dropping the lane would punch a hole in otherwise valid geometry, and
 * substituting shade has no counterpart in the hardware pipeline. Supply a
 * defined zero texel instead and let the combiner run: the pixel keeps its
 * place, and the behaviour is deterministic for an input the hardware leaves
 * unspecified.
 */
static inline void store_unsampled_texels(rdp_fragment_block *block,
                                          uint32_t lane,
                                          const rdp_color_pipeline_state *color)
{
    const rdp_color zero = {0, 0, 0, 0};
    if (color->needs_texel0) store_texel(block->texel0, lane, zero);
    if (color->needs_texel1) store_texel(block->texel1, lane, zero);
}

/*
 * True when `sample` would reach the compact bilinear path inside
 * tmem_sample_color_fixed5, i.e. it can be sampled by the batched
 * compiled compact packet sampler with identical results. The width/height/
 * stride and tile_index guards mirror the branch conditions in
 * tmem_sample_color_fixed5 so the batched path never diverges from scalar.
 */
static inline bool sampler_batchable_compact(const rdp_texture_sample_state *s)
{
    const rdp_sampler_class sc = s->sampler_class;
    return s->tile_index < 8u && s->width && s->height &&
           (sc == RDP_SAMPLER_I4_BILERP || sc == RDP_SAMPLER_CI4_TLUT_BILERP ||
            sc == RDP_SAMPLER_CI8_TLUT_BILERP ||
            sc == RDP_SAMPLER_I8_BILERP || sc == RDP_SAMPLER_IA8_BILERP);
}

/*
 * Whether the tile-1 sample has to be taken at all, or already exists as the
 * tile-0 sample. In one-cycle mode primitive_state leaves texture_cycle1 a byte
 * copy of texture -- it is only recompiled for the two-cycle tile pair -- so
 * sampling it returns the value texel0 already holds, and the fetch is pure
 * duplicate work. The LOD path is the exception: it selects tile1 independently
 * of tile0, so the two samples genuinely differ.
 */
static inline bool needs_separate_texel1(const rdp_primitive_state *primitive,
                                         bool uses_lod)
{
    const rdp_color_pipeline_state *color = &primitive->color;
    if (!color->needs_texel1) return false;
    /* Without a tile-0 sample there is nothing to copy from. */
    if (!color->needs_texel0) return true;
    return color->two_cycle || (uses_lod && primitive->texture_lod);
}

static SR_ALWAYS_INLINE bool sample_compiled_texture(const tmem_state *tmem,
                                           const rdp_texture_sample_state *sample,
                                           int32_t s, int32_t t,
                                           rdp_color *color, rdp_block_sampler_kind sampler)
{
    /* Specialised samplers bypass the conversion wrapper. */
    bool ok;
    if (sampler == RDP_BLOCK_SAMPLER_RGBA16_BILERP) {
        ok = tmem_sample_rgba16_bilerp_fixed5(tmem, sample, s, t, color);
    } else if (sampler == RDP_BLOCK_SAMPLER_RGBA16_POINT) {
        ok = tmem_sample_rgba16_point_fixed5(tmem, sample, s, t, color);
    } else {
        ok = tmem_sample_color_fixed5_raw(tmem, sample, s, t, color);
    }
    if (ok && sample->convert_enable) tmem_apply_color_convert(sample, color);
    return ok;
}

/* LOD normally selects texture state per lane, but real mipmapped draws tend
 * to select one tile pair for a whole packet. Keep this path out of the shared
 * scalar loop: coherent compact packets can reuse the compiled packet kernels,
 * while fragmented or unusual LOD modes retain the exact scalar behaviour. */
static __attribute__((noinline)) bool sample_lod_compact_packet(
    const rdp_primitive_state *primitive,
    rdp_fragment_block *block,
    const rdp_lod_result lod[RDP_PACKET_LANES],
    uint16_t sample_mask,
    uint32_t count)
{
    const rdp_color_pipeline_state *color = &primitive->color;
    if (!primitive->texture_lod || !color->needs_texel0 ||
        !needs_separate_texel1(primitive, true))
        return false;

    uint64_t selected_pairs = 0u;
    for (uint32_t lane = 0; lane < count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        if (!(sample_mask & bit)) continue;
        const rdp_texture_sample_state *texture0 =
            &primitive->lod_textures[lod[lane].tile0];
        const rdp_texture_sample_state *texture1 =
            &primitive->lod_textures_cycle1[lod[lane].tile1];
        if (!sampler_batchable_compact(texture0) || texture0->convert_enable ||
            !sampler_batchable_compact(texture1) || texture1->convert_one ||
            texture1->convert_enable)
            return false;
        selected_pairs |= UINT64_C(1) <<
            (lod[lane].tile0 * 8u + lod[lane].tile1);
    }
    /* More groups would replace a short scalar loop with several tiny packet
     * calls. The observed LOD workloads use at most two pairs per packet. */
    if (__builtin_popcountll(selected_pairs) > 2) return false;

    rdp_color texels0[RDP_PACKET_LANES];
    rdp_color texels1[RDP_PACKET_LANES];
    uint16_t ok0_mask = 0u;
    uint16_t ok1_mask = 0u;
    uint16_t reused1_mask = 0u;
    uint16_t remaining = sample_mask;
    while (remaining) {
        const uint32_t first = (uint32_t)__builtin_ctz((unsigned)remaining);
        const uint8_t tile0 = lod[first].tile0;
        const uint8_t tile1 = lod[first].tile1;
        uint16_t group = 0u;
        for (uint32_t lane = 0; lane < count; lane++) {
            const uint16_t bit = (uint16_t)(1u << lane);
            if ((remaining & bit) && lod[lane].tile0 == tile0 &&
                lod[lane].tile1 == tile1)
                group |= bit;
        }
        const rdp_texture_sample_state *texture0 =
            &primitive->lod_textures[tile0];
        const rdp_texture_sample_state *texture1 =
            &primitive->lod_textures_cycle1[tile1];
        const uint16_t group_ok0 = sampler_fast_sample_compact_packet(
            primitive->tmem, texture0,
            block->sample_s, block->sample_t, group, count, texels0);
        ok0_mask |= group_ok0;
        const uint16_t active_group = group & block->active_mask;
        /* Both arrays are fully zero-initialized before compilation, making a
         * complete state comparison deterministic. Identical states sample
         * the same coordinates from the same TMEM layout, so TEXEL1 can reuse
         * TEXEL0 instead of repeating all index and TLUT reads. */
        if (active_group &&
            memcmp(texture0, texture1, sizeof(*texture0)) == 0) {
            reused1_mask |= active_group;
            ok1_mask |= group_ok0 & active_group;
        } else if (active_group) {
            ok1_mask |= sampler_fast_sample_compact_packet(
                primitive->tmem, texture1,
                block->sample_s, block->sample_t, active_group, count, texels1);
        }
        remaining &= (uint16_t)~group;
    }

    for (uint32_t lane = 0; lane < count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        if (!(sample_mask & bit)) continue;
        const bool active = (block->active_mask & bit) != 0u;
        if ((ok0_mask & bit) && (!active || (ok1_mask & bit))) {
            store_texel(block->texel0, lane, texels0[lane]);
            if (active) store_texel(block->texel1, lane,
                (reused1_mask & bit) ? texels0[lane] : texels1[lane]);
        } else {
            store_unsampled_texels(block, lane, color);
        }
    }
    return true;
}

static SR_ALWAYS_INLINE void sample_triangle_texture_block(
    const rdp_primitive_state *primitive,
    rdp_fragment_block *block,
    const int32_t next_s[RDP_PACKET_LANES],
    const int32_t next_t[RDP_PACKET_LANES],
    const int32_t next_y_s[RDP_PACKET_LANES],
    const int32_t next_y_t[RDP_PACKET_LANES],
    const bool lod_clamp[RDP_PACKET_LANES],
    uint32_t count,
    bool uses_lod, rdp_block_sampler_kind sampler)
{
    const rdp_color_pipeline_state *color = &primitive->color;
    const tmem_state *tmem = primitive->tmem;
    /* Non-LOD textures with a packet kernel sample the whole block. The
     * compact bilerp path additionally selects its mask-wrap operation. */
    const bool rgba16_batched = sampler == RDP_BLOCK_SAMPLER_RGBA16_BILERP;
    const bool ci4_point_batched =
        sampler == RDP_BLOCK_SAMPLER_CI4_TLUT_POINT;
    const bool compact_batched = sampler_batchable_compact(&primitive->texture);
    if (rgba16_batched || ci4_point_batched || compact_batched) {
        if (!uses_lod && color->needs_texel0) {
            const uint16_t sample_mask =
                texel0_sample_mask(primitive, block->active_mask, count);
            rdp_color texels[RDP_PACKET_LANES];
            const uint16_t ok = rgba16_batched
                ? sampler_fast_sample_rgba16_packet(
                    tmem, &primitive->texture, block->sample_s, block->sample_t,
                    sample_mask, count, texels)
                : ci4_point_batched
                ? sampler_fast_sample_ci4_tlut_point_packet(
                    tmem, &primitive->texture, block->sample_s, block->sample_t,
                    sample_mask, count, texels)
                : sampler_fast_sample_compact_packet(
                    tmem, &primitive->texture, block->sample_s, block->sample_t,
                    sample_mask, count, texels);
            /* Batch the second-cycle texel too when it is a compact format.
             * Only active lanes need it: texel1 is read by its own lane and
             * never by a neighbour, so successor-only lanes can skip it. */
            rdp_color texels1[RDP_PACKET_LANES];
            uint16_t ok1_mask = 0;
            const bool sample_texel1 = needs_separate_texel1(primitive, false);
            const bool texel1_batched = sample_texel1 &&
                !primitive->texture_cycle1.convert_one &&
                sampler_batchable_compact(&primitive->texture_cycle1);
            if (texel1_batched)
                ok1_mask = sampler_fast_sample_compact_packet(
                    tmem, &primitive->texture_cycle1, block->sample_s,
                    block->sample_t, block->active_mask, count, texels1);
            for (uint32_t lane = 0; lane < count; lane++) {
                const uint16_t bit = (uint16_t)(1u << lane);
                if (!(sample_mask & bit)) continue;
                const bool active = (block->active_mask & bit) != 0u;
                uint16_t texel1[4];
                bool ok1 = true;
                if (sample_texel1 && active) {
                    if (texel1_batched) {
                        ok1 = (ok1_mask & bit) != 0u;
                        if (ok1) {
                            texel1[0] = texels1[lane].r; texel1[1] = texels1[lane].g;
                            texel1[2] = texels1[lane].b; texel1[3] = texels1[lane].a;
                        }
                    } else ok1 = tmem_sample_color_cycle1_fixed5(tmem,
                        &primitive->texture_cycle1, block->sample_s[lane],
                        block->sample_t[lane], &texels[lane], texel1);
                }
                if ((ok & bit) && ok1) {
                    store_texel(block->texel0, lane, texels[lane]);
                    if (!active) continue;
                    if (sample_texel1)
                        store_texel_wide(block->texel1, lane, texel1);
                    else
                        store_texel(block->texel1, lane, texels[lane]);
                } else {
                    store_unsampled_texels(block, lane, color);
                }
            }
            return;
        }
    }
    const bool sample_texel1 = needs_separate_texel1(primitive, uses_lod);
    const uint16_t sample_mask =
        texel0_sample_mask(primitive, block->active_mask, count);
    rdp_lod_result lane_lod[RDP_PACKET_LANES];
    if (uses_lod) {
        for (uint32_t lane = 0; lane < count; lane++) {
            const uint16_t bit = (uint16_t)(1u << lane);
            if (!(sample_mask & bit)) continue;
            const int32_t s = block->sample_s[lane];
            const int32_t t = block->sample_t[lane];
            lane_lod[lane] = color->cycle_type == RDP_CYCLE_1
                ? resolve_lod(primitive, next_s[lane], next_t[lane],
                    next_y_s[lane], next_y_t[lane], next_s[lane], next_t[lane],
                    lod_clamp[lane])
                : resolve_lod(primitive, s, t, next_s[lane], next_t[lane],
                    next_y_s[lane], next_y_t[lane], lod_clamp[lane]);
            block->lod_fraction[lane] = lane_lod[lane].fraction;
        }
        if (sample_lod_compact_packet(
                primitive, block, lane_lod, sample_mask, count))
            return;
    }
    for (uint32_t lane = 0; lane < count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        if (!(sample_mask & bit)) continue;
        const bool active = (block->active_mask & bit) != 0u;
        const int32_t s = block->sample_s[lane], t = block->sample_t[lane];
        const rdp_texture_sample_state *texture0 = &primitive->texture;
        const rdp_texture_sample_state *texture1 = &primitive->texture_cycle1;
        if (uses_lod) {
            /* LOD_FRACTION can be consumed by the combiner while texture LOD
             * selection itself is disabled. In that mode the two-cycle
             * texture pipeline still samples the primitive's base tile pair;
             * only the fraction is computed. Selecting both entries from the
             * LOD arrays aliases TEXEL1 to tile 0 and loses the tile-1 sample. */
            if (primitive->texture_lod) {
                texture0 = &primitive->lod_textures[lane_lod[lane].tile0];
                texture1 = &primitive->lod_textures_cycle1[lane_lod[lane].tile1];
            }
        }
        rdp_color texel0;
        uint16_t texel1[4];
        const bool ok0 = !color->needs_texel0 ||
            sample_compiled_texture(tmem, texture0, s, t, &texel0, sampler);
        const bool ok1 = !sample_texel1 || !active ||
            tmem_sample_color_cycle1_fixed5(tmem, texture1, s, t, &texel0, texel1);
        if (ok0 && ok1) {
            if (color->needs_texel0) store_texel(block->texel0, lane, texel0);
            /* A successor-only lane exists solely to give its predecessor a
             * tile-0 sample to read; nothing consumes its texel1. */
            if (!active) continue;
            if (sample_texel1) store_texel_wide(block->texel1, lane, texel1);
            if (!sample_texel1 && color->needs_texel0)
                store_texel(block->texel1, lane, texel0);
            if (!color->needs_texel0 && sample_texel1)
                store_texel_wide(block->texel0, lane, texel1);
        } else {
            store_unsampled_texels(block, lane, color);
        }
    }
}

static inline int32_t rectangle_sample_coord(int32_t base, int32_t step,
                                             uint32_t index, uint8_t shift,
                                             uint8_t step_shift)
{
    const int64_t accumulated = (int64_t)base + (int64_t)step * (index >> step_shift);
    return shift ? (int32_t)(accumulated >> shift) : (int32_t)accumulated;
}

/*
 * Coverage-centroid adjustment for triangle attributes (shade, depth).
 *
 * `first_x` and `first_y` measure the offset of the first covered sub-sample
 * from the pixel origin, in QUARTER pixels (0..3) -- not centred on the pixel.
 * Attribute centroid correction adds `off * (derivative >> n)` at a coarse
 * scale, so a centred offset would inject a constant half-pixel bias that has
 * nothing to do with where the coverage actually lies.
 */
static inline uint8_t shade_centroid_to_u8(int32_t value,
                                           int32_t ddx, int32_t ddy,
                                           uint8_t first_x, uint8_t first_y)
{
    int32_t snapped = (int32_t)((uint32_t)(value >> 14) << 2);
    snapped += (int32_t)first_x * (ddx >> 14) + (int32_t)first_y * (ddy >> 14);
    snapped >>= 4;
    return snapped < 0 ? 0 : (snapped > 255 ? 255 : (uint8_t)snapped);
}

static inline int32_t depth_centroid_snap(int32_t z,
                                          int32_t dzdx, int32_t dzdy,
                                          uint8_t first_x, uint8_t first_y)
{
    int32_t snapped = (int32_t)((uint32_t)(z >> 10) << 2);
    snapped += (int32_t)first_x * (dzdx >> 10) + (int32_t)first_y * (dzdy >> 10);
    return snapped >> 5;
}

/*
 * Raster coordinates address the scaled grid; RDRAM addresses do not. Both
 * framebuffers are indexed by the hardware pixel containing the raster pixel,
 * with the sample index picking the slot inside it. At scale 1 these are the
 * plain expressions they replaced.
 */
static inline uint32_t raster_pixel_index(const rdp_primitive_state *primitive,
                                          uint32_t raster_x, uint32_t raster_y)
{
    return sr_raster_to_pixel(raster_y) * primitive->framebuffer.color_image.width +
           sr_raster_to_pixel(raster_x);
}

/*
 * Both frame buffers are addressed by the RDRAM address of the hardware pixel
 * the raster pixel belongs to; the sample picks which of its samples. Aliasing
 * between render targets therefore behaves exactly as it does on hardware,
 * because the addressing is the hardware's.
 */
static inline uint32_t raster_color_slot(const sr_memory *memory,
                                         const rdp_primitive_state *primitive,
                                         uint32_t raster_x, uint32_t raster_y)
{
    return mask_addr(memory, primitive->framebuffer.color_image.address +
                     raster_pixel_index(primitive, raster_x, raster_y) *
                     primitive->framebuffer.bytes_per_pixel);
}

static inline uint32_t raster_depth_slot(const sr_memory *memory,
                                         const rdp_primitive_state *primitive,
                                         uint32_t raster_x, uint32_t raster_y)
{
    return mask_addr(memory, primitive->fragment.depth.image_address +
                     raster_pixel_index(primitive, raster_x, raster_y) * 2u);
}

typedef struct rdp_depth_result {
    bool pass;
    bool update;
    bool farther;
    uint32_t address;
    uint32_t sample;
    uint16_t compressed;
    uint8_t hidden;
} rdp_depth_result;

static inline uint32_t rdp_depth_decompress(uint16_t stored)
{
    static const uint8_t shift[8] = { 6u, 5u, 4u, 3u, 2u, 1u, 0u, 0u };
    static const uint32_t add[8] = {
        0x00000u, 0x20000u, 0x30000u, 0x38000u,
        0x3c000u, 0x3e000u, 0x3f000u, 0x3f800u
    };
    const uint32_t encoded = (stored >> 2) & 0x3fffu;
    const uint32_t exponent = encoded >> 11;
    return (((encoded & 0x7ffu) << shift[exponent]) + add[exponent]) & 0x3ffffu;
}

static inline uint16_t rdp_depth_compress(uint32_t depth)
{
    depth &= 0x3ffffu;
    if (depth < 0x20000u) return (uint16_t)((depth >> 4) & 0x1ffcu);
    if (depth < 0x30000u) return (uint16_t)(((depth >> 3) & 0x1ffcu) | 0x2000u);
    if (depth < 0x38000u) return (uint16_t)(((depth >> 2) & 0x1ffcu) | 0x4000u);
    if (depth < 0x3c000u) return (uint16_t)(((depth >> 1) & 0x1ffcu) | 0x6000u);
    if (depth < 0x3e000u) return (uint16_t)((depth & 0x1ffcu) | 0x8000u);
    if (depth < 0x3f000u) return (uint16_t)(((depth << 1) & 0x1ffcu) | 0xa000u);
    if (depth < 0x3f800u) return (uint16_t)(((depth << 2) & 0x1ffcu) | 0xc000u);
    return (uint16_t)(((depth << 2) & 0x1ffcu) | 0xe000u);
}

static inline sr_result scalar_depth_test(sr_memory *memory,
                                          const rdp_primitive_state *primitive,
                                          int32_t depth_snapped,
                                          uint32_t addr,
                                          uint32_t color_addr,
                                          uint32_t sample,
                                          uint8_t current_coverage,
                                          rdp_depth_result *result)
{
    const rdp_depth_state *depth = &primitive->fragment.depth;
    *result = (rdp_depth_result){ .pass = true, .farther = true };
    if ((!primitive->triangle.has_depth && !depth->source_primitive) ||
        depth->image_address == 0 || addr == FB_SLOT_NONE) {
        return SR_OK;
    }

    uint16_t old_stored = 0xffffu;
    uint32_t new_depth;
    if (depth->source_primitive) {
        new_depth = ((uint32_t)depth->primitive_depth << 3) & 0x3ffffu;
    } else {
        /* Depth arrives already centroid-snapped from span setup. Only the
         * 19-bit overflow fold is left. */
        const uint32_t scaled = (uint32_t)depth_snapped & 0x7ffffu;
        const uint32_t overflow = (scaled >> 17) & 3u;
        new_depth = overflow < 2u ? scaled & 0x3ffffu :
                    overflow == 2u ? 0x3ffffu : 0u;
    }
    if (depth->compare)
        old_stored = sr_memory_read_be16_sample(memory, addr, sample);
    if (depth->compare) {
        const uint32_t old_depth = rdp_depth_decompress(old_stored);
        const bool maximum = old_depth == 0x3ffffu;
        const bool in_front = new_depth < old_depth;
        /* The four-bit stored delta exponent: upper two bits in the halfword,
         * lower two in the hidden plane. Both the stored and the incoming delta
         * are single bits, so the hardware's comparator - the highest set bit of
         * their union - is a max on the exponents, and the whole comparison
         * stays out of the shifted domain until the final tolerance. */
        const uint32_t raw_memory_delta = ((old_stored & 3u) << 2) |
            sr_memory_read_hidden_depth(memory, addr, sample);
        /* The stored value's own exponent field. Depth compressed with a coarse
         * mantissa needs the tolerance widened to match, and a memory delta
         * already at its maximum there means the surfaces cannot be separated
         * at all: the comparison is forced coplanar. */
        const uint32_t precision_factor = (old_stored >> 13) & 7u;
        bool force_coplanar = false;
        uint32_t memory_exponent = raw_memory_delta;
        if (precision_factor < 3u) {
            if (raw_memory_delta != 15u) {
                const uint32_t floor_exponent = 4u - precision_factor;
                memory_exponent = raw_memory_delta + 1u;
                if (memory_exponent < floor_exponent)
                    memory_exponent = floor_exponent;
            } else {
                force_coplanar = true;
                memory_exponent = 15u;
            }
        }
        const uint32_t exponent = memory_exponent > depth->delta_exponent
            ? memory_exponent : depth->delta_exponent;
        const uint32_t delta = 1u << (exponent + 3u);
        const bool nearer = force_coplanar || new_depth <= old_depth + delta;
        const bool farther = force_coplanar || new_depth + delta >= old_depth;
        result->farther = farther;
        /* current_coverage is the pixel coverage as the alpha stage leaves it,
         * which under CVG_X_ALPHA is not the geometric coverage span setup
         * produced - hence RDP_BLOCK_STAGE_DEPTH_LATE, which moves this whole
         * stage after that rewrite. Full coverage overflows against every
         * possible memory value, so it needs neither the read nor the sum. */
        bool overflow = true;
        if ((depth->mode & 3u) < 2u && current_coverage != 8u) {
            uint8_t memory_coverage = 7u;
            if (primitive->fragment.blend.image_read &&
                primitive->framebuffer.color_image.size != RDP_SIZE_8BPP) {
                rdp_memory_pixel memory_pixel;
                const sr_result read_result = framebuffer_read_memory_address(memory,
                    primitive->framebuffer.color_image.size, color_addr, true,
                    sample, &memory_pixel);
                if (read_result != SR_OK) return read_result;
                memory_coverage = memory_pixel.coverage;
            }
            overflow = ((current_coverage + memory_coverage) & 8u) != 0u;
        }
        switch (depth->mode & 3u) {
        case 0u: result->pass = maximum || (overflow ? in_front : nearer); break;
        case 1u: result->pass = maximum || (overflow ? in_front : nearer); break;
        case 2u: result->pass = maximum || in_front; break;
        default: result->pass = !maximum && nearer && farther; break;
        }
    }
    if (result->pass && depth->update) {
        result->update = true;
        result->address = addr;
        result->sample = sample;
        result->compressed = (uint16_t)(rdp_depth_compress(new_depth) |
                                        ((depth->delta_exponent >> 2) & 3u));
        result->hidden = (uint8_t)(depth->delta_exponent & 3u);
    }
    return SR_OK;
}

static inline sr_result commit_depth_update(sr_memory *memory,
                                            const rdp_depth_result *depth,
                                            bool fragment_accepted)
{
    if (!depth->update) return SR_OK;
    if (!fragment_accepted || depth->address == FB_SLOT_NONE) {
        return SR_OK;
    }
    sr_memory_write_be16_sample(memory, depth->address, depth->compressed,
                                depth->sample);
    sr_memory_write_hidden_sample(memory, depth->address, depth->hidden,
                                  depth->sample);
    return SR_OK;
}

/*
 * The depth stage for a whole packet. `lane_mask` is the mask the stage filters
 * and narrows: active_mask when the stage runs before the texture and combiner
 * stages, accepted_mask when RDP_BLOCK_STAGE_DEPTH_LATE puts it after the alpha
 * stage instead. Either way it runs ahead of the colour write, which consumes
 * both accepted_mask and depth_farther_mask.
 */
static inline sr_result pipeline_depth_stage(sr_memory *memory,
                                             const rdp_primitive_state *primitive,
                                             rdp_fragment_block *block,
                                             uint16_t *lane_mask,
                                             rdp_depth_result *results)
{
    /* Clearing one flag rather than zeroing the array: this is the only field
     * the commit loop reads for a lane the stage skipped, and the results are
     * a per-packet stack array on the hot path. */
    for (uint32_t lane = 0; lane < block->count; lane++)
        results[lane].update = false;
    for (uint32_t lane = 0; lane < block->count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        /* A lane the coverage or alpha stage rejected never reaches the depth
         * buffer. */
        if (!(*lane_mask & bit)) continue;
        const uint32_t x = block->x[lane];
        const uint32_t depth_address = raster_depth_slot(memory, primitive, x,
                                                         block->y);
        const sr_result result = scalar_depth_test(memory, primitive,
            block->depth_snapped[lane], depth_address, block->color_address[lane],
            sr_sample_of(x, block->y), block->coverage[lane], &results[lane]);
        if (result != SR_OK) return result;
        if (!results[lane].pass) *lane_mask &= (uint16_t)~bit;
        if (!results[lane].farther) block->depth_farther_mask &= (uint16_t)~bit;
    }
    return SR_OK;
}

static void setup_triangle_full_block(sr_memory *memory,
                                      const rdp_primitive_state *primitive,
                                      rdp_span_work *cursor,
                                      uint32_t count,
                                      rdp_fragment_block *block)
{
    block->count = count;
    block->active_mask = count == RDP_PACKET_LANES ? 0xffffu : (uint16_t)((1u << count) - 1u);
    block->setup_full_mask = block->active_mask;
    block->depth_farther_mask = 0xffffu;
    block->y = (uint32_t)cursor->y;
    memset(block->coverage, 8, count * sizeof(block->coverage[0]));
    if (!(primitive->block_plan.stages & RDP_BLOCK_STAGE_TEXTURE)) {
        if (primitive->color.needs_texel0)
            memset(block->texel0, 0, sizeof(block->texel0));
        if (primitive->color.needs_texel1)
            memset(block->texel1, 0, sizeof(block->texel1));
    }
    const raster_decoded_triangle *decoded = &primitive->triangle;
    /* One lane is one raster step. The span start arrived exactly snapped from
     * span setup; within the span the per-step derivative is used directly,
     * which costs the low bit per step at scale 2 - the same order as the
     * hardware's own per-step truncation. */
    const int32_t dsdx = sr_scaled_derivative(decoded->texture.dsdx & ~0x1f);
    const int32_t dtdx = sr_scaled_derivative(decoded->texture.dtdx & ~0x1f);
    const int32_t dwdx = sr_scaled_derivative(decoded->texture.dwdx & ~0x1f);
    const int32_t dzdx = sr_scaled_derivative(decoded->depth.dzdx);
    const int32_t dzdy = sr_scaled_derivative(decoded->depth.dzdy);
    const int32_t dr[4] = { sr_scaled_derivative(decoded->shade.drdx & ~0x1f),
                            sr_scaled_derivative(decoded->shade.dgdx & ~0x1f),
                            sr_scaled_derivative(decoded->shade.dbdx & ~0x1f),
                            sr_scaled_derivative(decoded->shade.dadx & ~0x1f) };
    const int32_t base[4] = { cursor->shade.r, cursor->shade.g, cursor->shade.b, cursor->shade.a };
    for (uint32_t lane = 0; lane < count; lane++) {
        block->x[lane] = cursor->x_begin + (int)lane;
        block->color_address[lane] = raster_color_slot(memory, primitive,
            (uint32_t)block->x[lane], (uint32_t)cursor->y);
        /* Full coverage: centroid offsets are zero, so this is the plain
         * shift. setup_triangle_edge_block re-snaps the lanes that are only
         * partially covered. */
        block->depth_snapped[lane] = depth_centroid_snap(
            (int32_t)(cursor->depth_fixed + (int64_t)lane * dzdx),
            dzdx, dzdy, 0u, 0u);
        const int32_t s = (int32_t)((uint32_t)cursor->s_fixed + lane * (uint32_t)dsdx);
        const int32_t t = (int32_t)((uint32_t)cursor->t_fixed + lane * (uint32_t)dtdx);
        const int32_t w = (int32_t)((uint32_t)cursor->w_fixed + lane * (uint32_t)dwdx);
        block->s[lane] = s;
        block->t[lane] = t;
        block->w[lane] = w;
        for (uint32_t component = 0; component < 4u; component++) {
            const int32_t interpolated = (int32_t)((uint32_t)base[component] + lane * (uint32_t)dr[component]);
            block->shade[component][lane] = shade_component_to_u8(interpolated);
        }
        block->lod_fraction[lane] = 0u;
    }
    if (decoded->has_depth) cursor->depth_fixed += (int64_t)count * dzdx;
    if (primitive->block_plan.stages & RDP_BLOCK_STAGE_TEXTURE) {
        cursor->s_fixed = (int32_t)((uint32_t)cursor->s_fixed + count * (uint32_t)dsdx);
        cursor->t_fixed = (int32_t)((uint32_t)cursor->t_fixed + count * (uint32_t)dtdx);
        if (primitive->block_plan.coordinates == RDP_BLOCK_COORD_PERSPECTIVE)
            cursor->w_fixed = (int32_t)((uint32_t)cursor->w_fixed + count * (uint32_t)dwdx);
    }
    if (decoded->has_shade) {
        cursor->shade.r = (int32_t)((uint32_t)cursor->shade.r + count * (uint32_t)dr[0]);
        cursor->shade.g = (int32_t)((uint32_t)cursor->shade.g + count * (uint32_t)dr[1]);
        cursor->shade.b = (int32_t)((uint32_t)cursor->shade.b + count * (uint32_t)dr[2]);
        cursor->shade.a = (int32_t)((uint32_t)cursor->shade.a + count * (uint32_t)dr[3]);
    }
    cursor->x_begin += (int)count;
}

static void setup_triangle_edge_block(sr_memory *memory,
                                      const rdp_primitive_state *primitive,
                                      rdp_span_work *cursor,
                                      uint32_t count,
                                      rdp_fragment_block *block)
{
    const rdp_span_work start = *cursor;
    setup_triangle_full_block(memory, primitive, cursor, count, block);
    block->setup_full_mask = 0u;

    const raster_decoded_triangle *decoded = &primitive->triangle;
    /* Same raster-step derivatives the full block uses. Getting these wrong
     * here is invisible in a triangle's interior and wrong on every edge, which
     * is where neighbouring triangles have to agree. */
    const int32_t shade_dx[4] = {
        sr_scaled_derivative(decoded->shade.drdx & ~0x1f),
        sr_scaled_derivative(decoded->shade.dgdx & ~0x1f),
        sr_scaled_derivative(decoded->shade.dbdx & ~0x1f),
        sr_scaled_derivative(decoded->shade.dadx & ~0x1f)
    };
    const int32_t shade_dy[4] = {
        sr_scaled_derivative(decoded->shade.drdy),
        sr_scaled_derivative(decoded->shade.dgdy),
        sr_scaled_derivative(decoded->shade.dbdy),
        sr_scaled_derivative(decoded->shade.dady)
    };
    const int32_t dzdx = sr_scaled_derivative(decoded->depth.dzdx);
    const int32_t dzdy = sr_scaled_derivative(decoded->depth.dzdy);
    const int32_t shade_base[4] = {
        start.shade.r, start.shade.g, start.shade.b, start.shade.a
    };
    for (uint32_t lane = 0; lane < count; lane++) {
        const raster_coverage coverage =
            raster_coverage_evaluate(&start.coverage, (int)block->x[lane]);
        block->coverage[lane] = coverage.count;
        if (coverage.count == 0u ||
            (!primitive->fragment.antialias && !(coverage.mask & 1u))) {
            block->active_mask &= (uint16_t)~(1u << lane);
            continue;
        }
        /* Full coverage means mask 0xff, so both centroid offsets are zero and
         * setup_triangle_full_block already produced the identical values. */
        if (coverage.count == 8u) continue;

        /* Texture coordinates remain at the pixel position. The RDP applies
         * coverage-centroid correction to shade and Z only. */
        for (uint32_t component = 0; component < 4u; component++) {
            const int32_t interpolated = (int32_t)((uint32_t)shade_base[component] +
                lane * (uint32_t)shade_dx[component]);
            block->shade[component][lane] = shade_centroid_to_u8(interpolated,
                shade_dx[component], shade_dy[component],
                coverage.first_x, coverage.first_y);
        }
        block->depth_snapped[lane] = depth_centroid_snap(
            (int32_t)(start.depth_fixed + (int64_t)lane * dzdx),
            dzdx, dzdy, coverage.first_x, coverage.first_y);
    }
}

/*
 * Span processing is the intended long-term raster pipeline shape, not a
 * one-off optimization. Rasterization should produce spans; pipeline stages
 * should consume spans with incremental shade/texture/depth state. As coverage,
 * blending, LOD, fog, and cycle modes grow, split this into explicit span setup,
 * texture, combine, depth/blend, and framebuffer stages rather than returning
 * to per-pixel full interpolation.
 */
sr_result pipeline_render_triangle_span(sr_memory *memory,
                                        const rdp_primitive_state *primitive,
                                        const rdp_span_work *work)
{
    if (!memory || !primitive || !work) {
        return SR_ERROR_INVALID_ARGUMENT;
    }
    if (work->x_end < work->x_begin) {
        return SR_OK;
    }
    const raster_decoded_triangle *decoded = &primitive->triangle;
    const rdp_color_pipeline_state *color_pipeline = &primitive->color;
    rdp_span_work cursor = *work;
    const int total = work->x_end - work->x_begin + 1;

    for (int processed = 0; processed < total;) {
        rdp_fragment_block block;
        uint32_t count = (uint32_t)(total - processed) < RDP_PACKET_LANES
            ? (uint32_t)(total - processed) : RDP_PACKET_LANES;
        const int packet_x1 = cursor.x_begin + (int)count - 1;
        const bool full_packet = cursor.x_begin >= cursor.coverage.full_x0 &&
                                 packet_x1 <= cursor.coverage.full_x1;
        if (full_packet) {
            setup_triangle_full_block(memory, primitive, &cursor, count, &block);
        } else {
            setup_triangle_edge_block(memory, primitive, &cursor, count, &block);
        }
        processed += (int)count;

        if (primitive->block_plan.stages & RDP_BLOCK_STAGE_FILL) {
            for (uint32_t lane = 0; lane < count; lane++) {
                if (!(block.active_mask & (uint16_t)(1u << lane))) continue;
                const sr_result result = framebuffer_write_fill_pixel(memory,
                    &primitive->framebuffer, (uint32_t)block.x[lane], (uint32_t)work->y);
                if (result != SR_OK) return result;
            }
            continue;
        }

        if (block.active_mask == 0u) continue;

        /* Written by pipeline_depth_stage, read by the commit loop below, which
         * runs only when that stage did. */
        rdp_depth_result depth_results[RDP_PACKET_LANES];
        const bool depth_late =
            (primitive->block_plan.stages & RDP_BLOCK_STAGE_DEPTH_LATE) != 0u;
        if ((primitive->block_plan.stages & RDP_BLOCK_STAGE_DEPTH) && !depth_late) {
            const sr_result result = pipeline_depth_stage(memory, primitive,
                &block, &block.active_mask, depth_results);
            if (result != SR_OK) return result;
        }

        if (block.active_mask == 0u) continue;

        if (primitive->block_plan.stages & RDP_BLOCK_STAGE_TEXTURE) {
            const bool uses_lod = (primitive->block_plan.stages & RDP_BLOCK_STAGE_LOD) != 0u;
            bool lod_clamp[RDP_PACKET_LANES] = { false };
            if (primitive->block_plan.coordinates == RDP_BLOCK_COORD_PERSPECTIVE) {
                bool *current_clamp = uses_lod && color_pipeline->cycle_type != RDP_CYCLE_1
                    ? lod_clamp : NULL;
                perspective_divide_pair_packet(block.s, block.t, block.w,
                    block.sample_s, block.sample_t, current_clamp, count);
            } else {
                for (uint32_t lane = 0; lane < count; lane++) {
                    block.sample_s[lane] = triangle_coord_fixed5(block.s[lane]);
                    block.sample_t[lane] = triangle_coord_fixed5(block.t[lane]);
                }
            }
            int32_t next_s[RDP_PACKET_LANES];
            int32_t next_t[RDP_PACKET_LANES];
            int32_t next_y_s[RDP_PACKET_LANES];
            int32_t next_y_t[RDP_PACKET_LANES];
            if (uses_lod) {
                int32_t raw_s[RDP_PACKET_LANES], raw_t[RDP_PACKET_LANES];
                int32_t raw_y_s[RDP_PACKET_LANES], raw_y_t[RDP_PACKET_LANES];
                int32_t raw_w[RDP_PACKET_LANES], raw_y_w[RDP_PACKET_LANES];
                /* The LOD neighbour is one raster step away, so these use the
                 * raster-step derivatives like every other stepping site. */
                const int32_t lod_dsdx = sr_scaled_derivative(decoded->texture.dsdx & ~0x1f);
                const int32_t lod_dtdx = sr_scaled_derivative(decoded->texture.dtdx & ~0x1f);
                const int32_t lod_dwdx = sr_scaled_derivative(decoded->texture.dwdx & ~0x1f);
                const int32_t lod_dsdy = sr_scaled_derivative(decoded->texture.dsdy);
                const int32_t lod_dtdy = sr_scaled_derivative(decoded->texture.dtdy);
                const int32_t lod_dwdy = sr_scaled_derivative(decoded->texture.dwdy);
                for (uint32_t lane = 0; lane < count; lane++) {
                    raw_s[lane] = (int32_t)((uint32_t)block.s[lane] + (uint32_t)lod_dsdx);
                    raw_t[lane] = (int32_t)((uint32_t)block.t[lane] + (uint32_t)lod_dtdx);
                    raw_w[lane] = (int32_t)((uint32_t)block.w[lane] + (uint32_t)lod_dwdx);
                    if (color_pipeline->cycle_type == RDP_CYCLE_1) {
                        raw_y_s[lane] = (int32_t)((uint32_t)block.s[lane] + 2u * (uint32_t)lod_dsdx);
                        raw_y_t[lane] = (int32_t)((uint32_t)block.t[lane] + 2u * (uint32_t)lod_dtdx);
                        raw_y_w[lane] = (int32_t)((uint32_t)block.w[lane] + 2u * (uint32_t)lod_dwdx);
                    } else {
                        raw_y_s[lane] = (int32_t)((uint32_t)block.s[lane] + (uint32_t)lod_dsdy);
                        raw_y_t[lane] = (int32_t)((uint32_t)block.t[lane] + (uint32_t)lod_dtdy);
                        raw_y_w[lane] = (int32_t)((uint32_t)block.w[lane] + (uint32_t)lod_dwdy);
                    }
                }
                if (primitive->block_plan.coordinates == RDP_BLOCK_COORD_PERSPECTIVE) {
                    perspective_divide_pair_packet(raw_s, raw_t, raw_w,
                        next_s, next_t, lod_clamp, count);
                    perspective_divide_pair_packet(raw_y_s, raw_y_t, raw_y_w,
                        next_y_s, next_y_t, lod_clamp, count);
                } else {
                    for (uint32_t lane = 0; lane < count; lane++) {
                        next_s[lane] = triangle_coord_fixed5(raw_s[lane]);
                        next_t[lane] = triangle_coord_fixed5(raw_t[lane]);
                        next_y_s[lane] = triangle_coord_fixed5(raw_y_s[lane]);
                        next_y_t[lane] = triangle_coord_fixed5(raw_y_t[lane]);
                    }
                }
            }
            if (uses_lod) {
                sample_triangle_texture_block(
                    primitive, &block, next_s, next_t, next_y_s,
                    next_y_t, lod_clamp, count, true, RDP_BLOCK_SAMPLER_GENERIC);
            } else {
                switch (primitive->block_plan.sampler) {
                case RDP_BLOCK_SAMPLER_RGBA16_POINT:
                    sample_triangle_texture_block(primitive, &block, next_s, next_t, next_y_s, next_y_t, lod_clamp, count, false, RDP_BLOCK_SAMPLER_RGBA16_POINT);
                    break;
                case RDP_BLOCK_SAMPLER_RGBA16_BILERP:
                    sample_triangle_texture_block(primitive, &block, next_s, next_t, next_y_s, next_y_t, lod_clamp, count, false, RDP_BLOCK_SAMPLER_RGBA16_BILERP);
                    break;
                case RDP_BLOCK_SAMPLER_CI4_TLUT_POINT:
                    sample_triangle_texture_block(primitive, &block, next_s, next_t, next_y_s, next_y_t, lod_clamp, count, false, RDP_BLOCK_SAMPLER_CI4_TLUT_POINT);
                    break;
                default:
                    sample_triangle_texture_block(primitive, &block, next_s, next_t, next_y_s, next_y_t, lod_clamp, count, false, RDP_BLOCK_SAMPLER_GENERIC);
                    break;
                }
            }
        }

        if (block.active_mask == 0u) continue;

        rdp_combiner_evaluate_packet(color_pipeline, &block);
#if SOFTRDP_FRAGMENT_PROFILE
        fragment_profile_record(primitive, &block);
#endif
        sr_result result;
        if ((primitive->block_plan.stages & RDP_BLOCK_STAGE_DEPTH) && depth_late) {
            result = fragment_apply_alpha_packet(primitive, &block);
            if (result != SR_OK) return result;
            result = pipeline_depth_stage(memory, primitive, &block,
                                          &block.accepted_mask, depth_results);
            if (result != SR_OK) return result;
            result = fragment_write_packet(memory, primitive, &block);
        } else {
            result = fragment_fast_finish_packet(memory, primitive, &block);
        }
        if (result != SR_OK) return result;
        if (primitive->block_plan.stages & RDP_BLOCK_STAGE_DEPTH) {
            for (uint32_t lane = 0; lane < count; lane++) {
                result = commit_depth_update(memory, &depth_results[lane],
                    (block.accepted_mask & (uint16_t)(1u << lane)) != 0u);
                if (result != SR_OK) return result;
            }
        }
    }

    return SR_OK;
}

static SR_ALWAYS_INLINE sr_result pipeline_render_rectangle_span_specialized(
                                         sr_memory *memory,
                                         const rdp_primitive_state *primitive,
                                         const rdp_span_work *work,
                                         rdp_block_sampler_kind sampler)
{
    if (!memory || !primitive || !work) {
        return SR_ERROR_INVALID_ARGUMENT;
    }

    const rdp_color_pipeline_state *color = &primitive->color;
    const bool needs_texture =
        (primitive->block_plan.stages & RDP_BLOCK_STAGE_TEXTURE) != 0u;
    const uint32_t total = (uint32_t)(work->x_end - work->x_begin + 1);
    for (uint32_t offset = 0; offset < total; offset += RDP_PACKET_LANES) {
        const uint32_t count = total - offset < RDP_PACKET_LANES
            ? total - offset : RDP_PACKET_LANES;
        rdp_fragment_block packet;
        /* Written by pipeline_depth_stage, read by the commit loop below, which
         * runs only when that stage did. */
        rdp_depth_result depth_results[RDP_PACKET_LANES];
        packet.count = count;
        packet.depth_farther_mask = 0xffffu;
        packet.y = (uint32_t)work->y;
        uint16_t live_mask = count == RDP_PACKET_LANES ? 0xffffu
            : (uint16_t)((1u << count) - 1u);
        /* Interior packets sit entirely inside the fully covered range and skip
         * the per-sample evaluation, exactly as the triangle path does. For a
         * rectangle that is every packet except the two holding an edge. */
        const int packet_x0 = work->x_begin + (int)offset;
        const bool full_packet = packet_x0 >= work->coverage.full_x0 &&
            packet_x0 + (int)count - 1 <= work->coverage.full_x1;
        packet.setup_full_mask = full_packet ? live_mask : 0u;
        for (uint32_t lane = 0; lane < count; lane++) {
            if (full_packet) {
                packet.coverage[lane] = 8u;
            } else {
                const raster_coverage coverage =
                    raster_coverage_evaluate(&work->coverage, packet_x0 + (int)lane);
                packet.coverage[lane] = coverage.count;
                if (coverage.count == 0u ||
                    (!primitive->fragment.antialias && !(coverage.mask & 1u))) {
                    live_mask &= (uint16_t)~(1u << lane);
                }
            }
            packet.lod_fraction[lane] = 0u;
            /* Filled here rather than just before the colour write: the depth
             * stage addresses its lanes through them, and it may run either side
             * of the combiner. Rectangles carry no depth interpolant. */
            packet.x[lane] = (uint32_t)work->x_begin + offset + lane;
            packet.color_address[lane] = raster_color_slot(memory, primitive,
                packet.x[lane], (uint32_t)work->y);
            packet.depth_snapped[lane] = 0;
            /* Texture rectangles carry no shade coefficients. The RDP
             * edgewalker supplies zero RGBA shade attributes for every lane.
             */
            for (uint32_t component = 0; component < 4u; component++)
                packet.shade[component][lane] = 0u;
            if (!needs_texture) {
                for (uint32_t component = 0; component < 4u; component++) {
                    if (color->needs_texel0) packet.texel0[component][lane] = 0u;
                    if (color->needs_texel1) packet.texel1[component][lane] = 0u;
                }
            }
        }

        if (live_mask == 0u) continue;

        const bool depth_late =
            (primitive->block_plan.stages & RDP_BLOCK_STAGE_DEPTH_LATE) != 0u;
        if ((primitive->block_plan.stages & RDP_BLOCK_STAGE_DEPTH) && !depth_late) {
            const sr_result depth_result = pipeline_depth_stage(memory, primitive,
                &packet, &live_mask, depth_results);
            if (depth_result != SR_OK) return depth_result;
        }
        if (live_mask == 0u) continue;

        if (needs_texture) {
            bool sampled = false;
            /* Use the compiled packet sampler for RGBA16 and compact formats. */
            const bool rgba16_batched =
                sampler == RDP_BLOCK_SAMPLER_RGBA16_BILERP;
            const bool ci4_point_batched =
                sampler == RDP_BLOCK_SAMPLER_CI4_TLUT_POINT;
            const bool compact_batched =
                sampler_batchable_compact(&primitive->texture);
            if (rgba16_batched || ci4_point_batched || compact_batched) {
                if (color->needs_texel0) {
                    int32_t s_arr[RDP_PACKET_LANES];
                    int32_t t_arr[RDP_PACKET_LANES];
                    for (uint32_t lane = 0; lane < count; lane++) {
                        s_arr[lane] = rectangle_sample_coord(work->s_fixed,
                            work->dsdx_fixed, offset + lane, work->texture_coord_shift,
                            work->texture_step_shift);
                        t_arr[lane] = rectangle_sample_coord(work->t_fixed,
                            work->dtdx_fixed, offset + lane, work->texture_coord_shift,
                            work->texture_step_shift);
                    }
                    const uint16_t sample_mask =
                        texel0_sample_mask(primitive, live_mask, count);
                    rdp_color texels[RDP_PACKET_LANES];
                    const uint16_t ok = rgba16_batched
                        ? sampler_fast_sample_rgba16_packet(
                            primitive->tmem, &primitive->texture, s_arr, t_arr,
                            sample_mask, count, texels)
                        : ci4_point_batched
                        ? sampler_fast_sample_ci4_tlut_point_packet(
                            primitive->tmem, &primitive->texture, s_arr, t_arr,
                            sample_mask, count, texels)
                        : sampler_fast_sample_compact_packet(
                            primitive->tmem, &primitive->texture, s_arr, t_arr,
                            sample_mask, count, texels);
                    /* Batch the second-cycle texel too when it is compact.
                     * Only live lanes need it -- texel1 is never read by a
                     * neighbour. */
                    rdp_color texels1[RDP_PACKET_LANES];
                    uint16_t ok1_mask = 0;
                    const bool sample_texel1 =
                        needs_separate_texel1(primitive, false);
                    const bool texel1_batched = sample_texel1 &&
                        !primitive->texture_cycle1.convert_one &&
                        sampler_batchable_compact(&primitive->texture_cycle1);
                    if (texel1_batched)
                        ok1_mask = sampler_fast_sample_compact_packet(
                            primitive->tmem, &primitive->texture_cycle1, s_arr,
                            t_arr, live_mask, count, texels1);
                    for (uint32_t lane = 0; lane < count; lane++) {
                        const uint16_t bit = (uint16_t)(1u << lane);
                        if (!(sample_mask & bit)) continue;
                        if (!(ok & bit)) {
                            store_unsampled_texels(&packet, lane, color);
                            continue;
                        }
                        const bool live = (live_mask & bit) != 0u;
                        uint16_t texel1[4];
                        if (sample_texel1 && live) {
                            bool ok1;
                            if (texel1_batched) {
                                ok1 = (ok1_mask & bit) != 0u;
                                if (ok1) {
                                    texel1[0] = texels1[lane].r; texel1[1] = texels1[lane].g;
                                    texel1[2] = texels1[lane].b; texel1[3] = texels1[lane].a;
                                }
                            } else ok1 = tmem_sample_color_cycle1_fixed5(primitive->tmem,
                                &primitive->texture_cycle1, s_arr[lane], t_arr[lane],
                                &texels[lane], texel1);
                            if (!ok1) {
                                store_unsampled_texels(&packet, lane, color);
                                continue;
                            }
                        }
                        store_texel(packet.texel0, lane, texels[lane]);
                        if (!live) continue;
                        if (sample_texel1)
                            store_texel_wide(packet.texel1, lane, texel1);
                        else
                            store_texel(packet.texel1, lane, texels[lane]);
                    }
                    sampled = true;
                }
            }
            if (!sampled) {
            const bool sample_texel1 = needs_separate_texel1(primitive, false);
            const uint16_t sample_mask =
                texel0_sample_mask(primitive, live_mask, count);
            for (uint32_t lane = 0; lane < count; lane++) {
                const uint16_t bit = (uint16_t)(1u << lane);
                if (!(sample_mask & bit)) continue;
                const bool live = (live_mask & bit) != 0u;
                const int32_t s = rectangle_sample_coord(work->s_fixed,
                    work->dsdx_fixed, offset + lane, work->texture_coord_shift,
                    work->texture_step_shift);
                const int32_t t = rectangle_sample_coord(work->t_fixed,
                    work->dtdx_fixed, offset + lane, work->texture_coord_shift,
                    work->texture_step_shift);
                rdp_color texel0;
                uint16_t texel1[4];
                const bool ok0 = !color->needs_texel0 ||
                    sample_compiled_texture(primitive->tmem,
                                             &primitive->texture, s, t, &texel0, sampler);
                const bool ok1 = !sample_texel1 || !live ||
                    tmem_sample_color_cycle1_fixed5(primitive->tmem,
                        &primitive->texture_cycle1, s, t, &texel0, texel1);
                if (!ok0 || !ok1) {
                    store_unsampled_texels(&packet, lane, color);
                    continue;
                }
                if (color->needs_texel0) store_texel(packet.texel0, lane, texel0);
                /* A successor-only lane exists solely to give its predecessor a
                 * tile-0 sample to read; nothing consumes its texel1. */
                if (!live) continue;
                if (sample_texel1) store_texel_wide(packet.texel1, lane, texel1);
                if (!sample_texel1 && color->needs_texel0)
                    store_texel(packet.texel1, lane, texel0);
                if (!color->needs_texel0 && sample_texel1)
                    store_texel_wide(packet.texel0, lane, texel1);
            }
            }
        }
        if (live_mask == 0u) continue;

        rdp_combiner_evaluate_packet(color, &packet);
        packet.active_mask = live_mask;
#if SOFTRDP_FRAGMENT_PROFILE
        fragment_profile_record(primitive, &packet);
#endif
        sr_result result;
        if ((primitive->block_plan.stages & RDP_BLOCK_STAGE_DEPTH) && depth_late) {
            result = fragment_apply_alpha_packet(primitive, &packet);
            if (result != SR_OK) return result;
            result = pipeline_depth_stage(memory, primitive, &packet,
                                          &packet.accepted_mask, depth_results);
            if (result != SR_OK) return result;
            result = fragment_write_packet(memory, primitive, &packet);
        } else {
            result = fragment_fast_finish_packet(memory, primitive, &packet);
        }
        if (result != SR_OK) return result;
        if (primitive->block_plan.stages & RDP_BLOCK_STAGE_DEPTH) {
            for (uint32_t lane = 0; lane < count; lane++) {
                const sr_result depth_result = commit_depth_update(memory,
                    &depth_results[lane],
                    (packet.accepted_mask & (uint16_t)(1u << lane)) != 0u);
                if (depth_result != SR_OK) return depth_result;
            }
        }
    }

    return SR_OK;
}

sr_result pipeline_render_rectangle_span(sr_memory *memory,
                                         const rdp_primitive_state *primitive,
                                         const rdp_span_work *work)
{
    if (!primitive) return SR_ERROR_INVALID_ARGUMENT;
    switch (primitive->block_plan.sampler) {
    case RDP_BLOCK_SAMPLER_RGBA16_POINT:
        return pipeline_render_rectangle_span_specialized(memory, primitive, work, RDP_BLOCK_SAMPLER_RGBA16_POINT);
    case RDP_BLOCK_SAMPLER_RGBA16_BILERP:
        return pipeline_render_rectangle_span_specialized(memory, primitive, work, RDP_BLOCK_SAMPLER_RGBA16_BILERP);
    case RDP_BLOCK_SAMPLER_CI4_TLUT_POINT:
        return pipeline_render_rectangle_span_specialized(memory, primitive, work, RDP_BLOCK_SAMPLER_CI4_TLUT_POINT);
    default:
        return pipeline_render_rectangle_span_specialized(memory, primitive, work, RDP_BLOCK_SAMPLER_GENERIC);
    }
}

sr_result pipeline_render_copy_rectangle_span(sr_memory *memory,
                                               const rdp_primitive_state *primitive,
                                               const rdp_span_work *work)
{
    if (!memory || !primitive || !work) return SR_ERROR_INVALID_ARGUMENT;
    /* Indexed from the span start rather than accumulated, so texture_step_shift
     * can hold the coordinate across the samples of one hardware pixel. */
    for (int x = work->x_begin; x <= work->x_end; x++) {
        const uint32_t index = (uint32_t)(x - work->x_begin);
        const int32_t s_fixed = rectangle_sample_coord(work->s_fixed,
            work->dsdx_fixed, index, work->texture_coord_shift,
            work->texture_step_shift);
        const int32_t t_fixed = rectangle_sample_coord(work->t_fixed,
            work->dtdx_fixed, index, work->texture_coord_shift,
            work->texture_step_shift);
        rdp_color texel;
        const bool sampled = tmem_sample_color_fixed5(
            primitive->tmem, &primitive->texture, s_fixed, t_fixed, &texel);
        if (!sampled) {
            continue;
        }

        bool passes_alpha = true;
        if (primitive->block_plan.stages & RDP_BLOCK_STAGE_ALPHA_COMPARE) {
            if (primitive->block_plan.framebuffer == RDP_BLOCK_FRAMEBUFFER_16)
                passes_alpha = texel.a != 0u;
            else
                passes_alpha = texel.a >= primitive->fragment.blend.blend_color.a;
        }
        if (passes_alpha) {
            const sr_result result = framebuffer_write_color(memory, &primitive->framebuffer,
                                                             (uint32_t)x, (uint32_t)work->y,
                                                             texel);
            if (result != SR_OK) return result;
        }
    }
    return SR_OK;
}
