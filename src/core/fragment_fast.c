#include "fragment_fast.h"
#include "blender.h"
#include "framebuffer.h"

#define SR_ALWAYS_INLINE __attribute__((always_inline)) inline

/* Shared by RGB and alpha dither. Index 0 is the "magic square" pattern used by
 * even dither modes, index 1 the Bayer pattern used by odd modes. */
static const uint8_t dither_matrix_magic[16] = {
    0, 6, 1, 7, 4, 2, 5, 3, 3, 5, 2, 4, 7, 1, 6, 0
};
static const uint8_t dither_matrix_bayer[16] = {
    0, 4, 1, 5, 4, 0, 5, 1, 3, 7, 2, 6, 7, 3, 6, 2
};

static uint8_t dither_component(uint8_t value, uint8_t threshold)
{
    if ((value & 7u) <= threshold) return value;
    return value > 247u ? 255u : (uint8_t)((value & 0xf8u) + 8u);
}

static rdp_color dither_rgb(rdp_color color, uint8_t mode, uint32_t x, uint32_t y,
                            uint32_t noise)
{
    if (mode == 3u) return color;
    const uint32_t index = ((y & 3u) << 2) | (x & 3u);
    if (mode == 2u) {
        color.r = dither_component(color.r, (uint8_t)(noise & 7u));
        color.g = dither_component(color.g, (uint8_t)((noise >> 3) & 7u));
        color.b = dither_component(color.b, (uint8_t)((noise >> 6) & 7u));
    } else {
        const uint8_t threshold = mode == 0u ? dither_matrix_magic[index]
                                             : dither_matrix_bayer[index];
        color.r = dither_component(color.r, threshold);
        color.g = dither_component(color.g, threshold);
        color.b = dither_component(color.b, threshold);
    }
    return color;
}

/* Small semantic pieces shared by composed finishers. They mirror the fixed
 * equations in blender.c, but operate directly on a lane so a selected plan
 * can fuse alpha, coverage, framebuffer access, dithering, and storage. */
static SR_ALWAYS_INLINE rdp_color blend_fog_over_pixel_color(
                                                        rdp_color pixel,
                                                        rdp_color fog,
                                                        uint8_t blend_factor)
{
    const uint32_t a = (uint32_t)blend_factor >> 3;
    const uint32_t b = (((uint32_t)0xffu - blend_factor) >> 3) + 1u;
    pixel.r = (uint8_t)(((uint32_t)fog.r * a +
                         (uint32_t)pixel.r * b) >> 5);
    pixel.g = (uint8_t)(((uint32_t)fog.g * a +
                         (uint32_t)pixel.g * b) >> 5);
    pixel.b = (uint8_t)(((uint32_t)fog.b * a +
                         (uint32_t)pixel.b * b) >> 5);
    return pixel;
}

static SR_ALWAYS_INLINE rdp_color blend_pixel_over_memory_color(
                                                        rdp_color pixel,
                                                        rdp_color memory,
                                                        uint16_t pixel_alpha)
{
    /* The generic final-cycle evaluator bypasses factor quantization at fully
     * opaque alpha. Preserve that observable edge case exactly. */
    if (pixel_alpha >= 0xffu) return pixel;
    const uint32_t a = (uint32_t)pixel_alpha >> 3;
    const uint32_t b = (((uint32_t)0xffu - pixel_alpha) >> 3) + 1u;
    pixel.r = (uint8_t)(((uint32_t)pixel.r * a +
                         (uint32_t)memory.r * b) >> 5);
    pixel.g = (uint8_t)(((uint32_t)pixel.g * a +
                         (uint32_t)memory.g * b) >> 5);
    pixel.b = (uint8_t)(((uint32_t)pixel.b * a +
                         (uint32_t)memory.b * b) >> 5);
    return pixel;
}

static SR_ALWAYS_INLINE rdp_color blend_pixel_memory_alpha_color(
                                                        rdp_color pixel,
                                                        rdp_color memory,
                                                        uint16_t pixel_alpha)
{
    const uint32_t a = (uint32_t)pixel_alpha >> 3;
    /* The RDP forces the low two bits of the quantized memory-alpha factor,
     * matching evaluate_cycle's framebuffer-blend rule. */
    const uint32_t b = (((uint32_t)memory.a >> 3) | 3u) + 1u;
    const uint32_t divisor = a + b;
    pixel.r = (uint8_t)(((uint32_t)pixel.r * a +
                         (uint32_t)memory.r * b) / divisor);
    pixel.g = (uint8_t)(((uint32_t)pixel.g * a +
                         (uint32_t)memory.g * b) / divisor);
    pixel.b = (uint8_t)(((uint32_t)pixel.b * a +
                         (uint32_t)memory.b * b) / divisor);
    return pixel;
}

sr_result fragment_finish_opaque16(sr_memory *memory,
                                   const rdp_primitive_state *primitive,
                                   rdp_fragment_block *packet)
{
    if (!memory || !primitive || !packet || packet->count > RDP_PACKET_LANES)
        return SR_ERROR_INVALID_ARGUMENT;

    const uint16_t present = packet->count >= RDP_PACKET_LANES
        ? 0xffffu : (uint16_t)((1u << packet->count) - 1u);
    if (packet->setup_full_mask != present || packet->active_mask != present)
        return fragment_finish_packet(memory, primitive, packet);

    packet->accepted_mask = present;
    const uint32_t y = sr_raster_to_pixel(packet->y);
    for (uint32_t lane = 0; lane < packet->count; lane++) {
        rdp_color pixel = {
            (uint8_t)packet->color[0][lane],
            (uint8_t)packet->color[1][lane],
            (uint8_t)packet->color[2][lane],
            0xffu
        };
        pixel = dither_rgb(pixel, primitive->fragment.rgb_dither,
                           sr_raster_to_pixel(packet->x[lane]), y,
                           packet->noise[lane]);
        const uint32_t sample = sr_sample_of(packet->x[lane], packet->y);
        const sr_result result = framebuffer_write_color_address(
            memory, RDP_SIZE_16BPP, packet->color_address[lane], 0u,
            sample, pixel);
        if (result != SR_OK) return result;
    }
    return SR_OK;
}

sr_result fragment_finish_opaque32(sr_memory *memory,
                                   const rdp_primitive_state *primitive,
                                   rdp_fragment_block *packet)
{
    if (!memory || !primitive || !packet || packet->count > RDP_PACKET_LANES)
        return SR_ERROR_INVALID_ARGUMENT;

    const uint16_t present = packet->count >= RDP_PACKET_LANES
        ? 0xffffu : (uint16_t)((1u << packet->count) - 1u);
    if (packet->setup_full_mask != present || packet->active_mask != present)
        return fragment_finish_packet(memory, primitive, packet);

    packet->accepted_mask = present;
    for (uint32_t lane = 0; lane < packet->count; lane++) {
        const rdp_color pixel = {
            (uint8_t)packet->color[0][lane],
            (uint8_t)packet->color[1][lane],
            (uint8_t)packet->color[2][lane],
            0xffu
        };
        const uint32_t sample = sr_sample_of(packet->x[lane], packet->y);
        const sr_result result = framebuffer_write_color_address(
            memory, RDP_SIZE_32BPP, packet->color_address[lane], 0u,
            sample, pixel);
        if (result != SR_OK) return result;
    }
    return SR_OK;
}

sr_result fragment_finish_passthrough16(sr_memory *memory,
                                        const rdp_primitive_state *primitive,
                                        rdp_fragment_block *packet)
{
    if (!memory || !primitive || !packet || packet->count > RDP_PACKET_LANES)
        return SR_ERROR_INVALID_ARGUMENT;

    packet->accepted_mask = packet->active_mask;
    const rdp_fragment_state *state = &primitive->fragment;
    const bool clamp_coverage = (state->coverage_dest & 3u) == 0u;
    const uint32_t y = sr_raster_to_pixel(packet->y);
    for (uint32_t lane = 0; lane < packet->count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        if (!(packet->active_mask & bit)) continue;

        uint32_t final_coverage = 7u;
        const uint32_t sample = sr_sample_of(packet->x[lane], packet->y);
        if (clamp_coverage) {
            rdp_memory_pixel memory_pixel;
            const sr_result read_result = framebuffer_read_memory_address(
                memory, RDP_SIZE_16BPP, packet->color_address[lane],
                state->blend.image_read, sample, &memory_pixel);
            if (read_result != SR_OK) return read_result;
            final_coverage = packet->coverage[lane] + memory_pixel.coverage;
            if (final_coverage > 7u) final_coverage = 7u;
        }

        rdp_color pixel = {
            (uint8_t)packet->color[0][lane],
            (uint8_t)packet->color[1][lane],
            (uint8_t)packet->color[2][lane],
            (uint8_t)((final_coverage << 5) | 0x1fu)
        };
        pixel = dither_rgb(pixel, state->rgb_dither,
                           sr_raster_to_pixel(packet->x[lane]), y,
                           packet->noise[lane]);
        const sr_result write_result = framebuffer_write_color_address(
            memory, RDP_SIZE_16BPP, packet->color_address[lane], 0u,
            sample, pixel);
        if (write_result != SR_OK) return write_result;
    }
    return SR_OK;
}

sr_result fragment_finish_pixel_over_memory16(
                                        sr_memory *memory,
                                        const rdp_primitive_state *primitive,
                                        rdp_fragment_block *packet)
{
    if (!memory || !primitive || !packet || packet->count > RDP_PACKET_LANES)
        return SR_ERROR_INVALID_ARGUMENT;

    sr_result result = fragment_apply_alpha_packet(primitive, packet);
    if (result != SR_OK) return result;

    const rdp_fragment_state *state = &primitive->fragment;
    const uint16_t active = packet->accepted_mask;
    const uint32_t y = sr_raster_to_pixel(packet->y);
    for (uint32_t lane = 0; lane < packet->count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        if (!(active & bit)) continue;

        rdp_color pixel = {
            (uint8_t)packet->color[0][lane],
            (uint8_t)packet->color[1][lane],
            (uint8_t)packet->color[2][lane],
            (uint8_t)packet->color[3][lane]
        };
        rdp_memory_pixel memory_pixel;
        const uint32_t sample = sr_sample_of(packet->x[lane], packet->y);
        result = framebuffer_read_memory_address(
            memory, RDP_SIZE_16BPP, packet->color_address[lane],
            state->blend.image_read, sample, &memory_pixel);
        if (result != SR_OK) return result;

        pixel = blend_pixel_over_memory_color(
            pixel, memory_pixel.color, packet->alpha[lane]);

        uint32_t final_coverage;
        switch (state->coverage_dest & 3u) {
        case 0:
            final_coverage = packet->coverage[lane] + memory_pixel.coverage;
            if (final_coverage > 7u) final_coverage = 7u;
            break;
        case 1:
            final_coverage =
                (packet->coverage[lane] + memory_pixel.coverage) & 7u;
            break;
        case 2:
            final_coverage = 7u;
            break;
        default:
            final_coverage = memory_pixel.coverage;
            break;
        }
        pixel.a = (uint8_t)((final_coverage << 5) | 0x1fu);
        pixel = dither_rgb(pixel, state->rgb_dither,
                           sr_raster_to_pixel(packet->x[lane]), y,
                           packet->noise[lane]);
        result = framebuffer_write_color_address(
            memory, RDP_SIZE_16BPP, packet->color_address[lane], 0u,
            sample, pixel);
        if (result != SR_OK) return result;
    }
    return SR_OK;
}

sr_result fragment_finish_fog_shade16(sr_memory *memory,
                                      const rdp_primitive_state *primitive,
                                      rdp_fragment_block *packet)
{
    if (!memory || !primitive || !packet || packet->count > RDP_PACKET_LANES)
        return SR_ERROR_INVALID_ARGUMENT;

    /* Cycle 0 is fog * shade-alpha + pixel * (1 - shade-alpha). The selected
     * states cannot enable the final cycle, read memory, reject on alpha, or
     * preserve geometric coverage, so sparse packets are safe as-is. */
    packet->accepted_mask = packet->active_mask;
    const rdp_fragment_state *state = &primitive->fragment;
    const rdp_color fog = state->blend.fog_color;
    const uint32_t y = sr_raster_to_pixel(packet->y);
    for (uint32_t lane = 0; lane < packet->count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        if (!(packet->active_mask & bit)) continue;

        rdp_color pixel = {
            (uint8_t)packet->color[0][lane],
            (uint8_t)packet->color[1][lane],
            (uint8_t)packet->color[2][lane],
            0xffu
        };
        pixel = blend_fog_over_pixel_color(
            pixel, fog, (uint8_t)packet->shade[3][lane]);
        pixel = dither_rgb(pixel, state->rgb_dither,
                           sr_raster_to_pixel(packet->x[lane]), y,
                           packet->noise[lane]);
        const uint32_t sample = sr_sample_of(packet->x[lane], packet->y);
        const sr_result result = framebuffer_write_color_address(
            memory, RDP_SIZE_16BPP, packet->color_address[lane], 0u,
            sample, pixel);
        if (result != SR_OK) return result;
    }
    return SR_OK;
}

sr_result fragment_finish_fog_shade_over_memory16(
                                      sr_memory *memory,
                                      const rdp_primitive_state *primitive,
                                      rdp_fragment_block *packet)
{
    if (!memory || !primitive || !packet || packet->count > RDP_PACKET_LANES)
        return SR_ERROR_INVALID_ARGUMENT;

    packet->accepted_mask = packet->active_mask;
    const rdp_fragment_state *state = &primitive->fragment;
    const rdp_color fog = state->blend.fog_color;
    const uint32_t y = sr_raster_to_pixel(packet->y);
    for (uint32_t lane = 0; lane < packet->count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        if (!(packet->active_mask & bit)) continue;

        const uint32_t coverage = packet->coverage[lane];
        uint16_t pixel_alpha = (uint16_t)(coverage << 5);
        if (pixel_alpha > 0xffu) pixel_alpha = 0xffu;

        const uint32_t sample = sr_sample_of(packet->x[lane], packet->y);
        rdp_memory_pixel memory_pixel;
        sr_result result = framebuffer_read_memory_address(
            memory, RDP_SIZE_16BPP, packet->color_address[lane], true,
            sample, &memory_pixel);
        if (result != SR_OK) return result;

        const bool overflow =
            ((coverage + memory_pixel.coverage) & 8u) != 0u;
        const bool farther = (packet->depth_farther_mask & bit) != 0u;
        const bool blend_enable = !overflow && farther;

        rdp_color pixel = {
            (uint8_t)packet->color[0][lane],
            (uint8_t)packet->color[1][lane],
            (uint8_t)packet->color[2][lane],
            (uint8_t)packet->color[3][lane]
        };
        pixel = blend_fog_over_pixel_color(
            pixel, fog, (uint8_t)packet->shade[3][lane]);
        /* ALPHA_CVG_SELECT produces multiples of 32 below full coverage, so
         * the generic normalized final cycle has an exact divisor of 32. */
        if (blend_enable)
            pixel = blend_pixel_over_memory_color(
                pixel, memory_pixel.color, pixel_alpha);

        uint32_t final_coverage = blend_enable
            ? coverage + memory_pixel.coverage : coverage - 1u;
        if (final_coverage > 7u) final_coverage = 7u;
        pixel.a = (uint8_t)((final_coverage << 5) | 0x1fu);
        pixel = dither_rgb(pixel, state->rgb_dither,
                           sr_raster_to_pixel(packet->x[lane]), y,
                           packet->noise[lane]);
        result = framebuffer_write_color_address(
            memory, RDP_SIZE_16BPP, packet->color_address[lane], 0u,
            sample, pixel);
        if (result != SR_OK) return result;
    }
    return SR_OK;
}

sr_result fragment_finish_fog_shade_over_memory_alpha16(
                                      sr_memory *memory,
                                      const rdp_primitive_state *primitive,
                                      rdp_fragment_block *packet)
{
    if (!memory || !primitive || !packet || packet->count > RDP_PACKET_LANES)
        return SR_ERROR_INVALID_ARGUMENT;

    packet->accepted_mask = packet->active_mask;
    const rdp_fragment_state *state = &primitive->fragment;
    const rdp_color fog = state->blend.fog_color;
    const uint32_t y = sr_raster_to_pixel(packet->y);
    for (uint32_t lane = 0; lane < packet->count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        if (!(packet->active_mask & bit)) continue;

        const uint32_t coverage = packet->coverage[lane];
        uint16_t pixel_alpha = (uint16_t)(coverage << 5);
        if (pixel_alpha > 0xffu) pixel_alpha = 0xffu;

        const uint32_t sample = sr_sample_of(packet->x[lane], packet->y);
        rdp_memory_pixel memory_pixel;
        sr_result result = framebuffer_read_memory_address(
            memory, RDP_SIZE_16BPP, packet->color_address[lane], true,
            sample, &memory_pixel);
        if (result != SR_OK) return result;

        const bool overflow =
            ((coverage + memory_pixel.coverage) & 8u) != 0u;
        const bool farther = (packet->depth_farther_mask & bit) != 0u;
        const bool blend_enable = !overflow && farther;

        rdp_color pixel = {
            (uint8_t)packet->color[0][lane],
            (uint8_t)packet->color[1][lane],
            (uint8_t)packet->color[2][lane],
            (uint8_t)packet->color[3][lane]
        };
        pixel = blend_fog_over_pixel_color(
            pixel, fog, (uint8_t)packet->shade[3][lane]);
        if (blend_enable)
            pixel = blend_pixel_memory_alpha_color(
                pixel, memory_pixel.color, pixel_alpha);

        uint32_t final_coverage = blend_enable
            ? coverage + memory_pixel.coverage : coverage - 1u;
        if (final_coverage > 7u) final_coverage = 7u;
        pixel.a = (uint8_t)((final_coverage << 5) | 0x1fu);
        pixel = dither_rgb(pixel, state->rgb_dither,
                           sr_raster_to_pixel(packet->x[lane]), y,
                           packet->noise[lane]);
        result = framebuffer_write_color_address(
            memory, RDP_SIZE_16BPP, packet->color_address[lane], 0u,
            sample, pixel);
        if (result != SR_OK) return result;
    }
    return SR_OK;
}

sr_result fragment_finish_fog_constant_over_memory16(
                                      sr_memory *memory,
                                      const rdp_primitive_state *primitive,
                                      rdp_fragment_block *packet)
{
    if (!memory || !primitive || !packet || packet->count > RDP_PACKET_LANES)
        return SR_ERROR_INVALID_ARGUMENT;

    packet->accepted_mask = packet->active_mask;
    const rdp_fragment_state *state = &primitive->fragment;
    const rdp_color fog = state->blend.fog_color;
    const uint32_t y = sr_raster_to_pixel(packet->y);
    for (uint32_t lane = 0; lane < packet->count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        if (!(packet->active_mask & bit)) continue;

        const uint32_t dithered_alpha =
            (uint32_t)packet->color[3][lane] + (packet->noise[lane] & 7u);
        const uint16_t pixel_alpha = (uint16_t)(dithered_alpha > 0xffu
            ? 0xffu : dithered_alpha);

        rdp_color pixel = {
            (uint8_t)packet->color[0][lane],
            (uint8_t)packet->color[1][lane],
            (uint8_t)packet->color[2][lane],
            (uint8_t)packet->color[3][lane]
        };
        pixel = blend_fog_over_pixel_color(pixel, fog, fog.a);

        const uint32_t sample = sr_sample_of(packet->x[lane], packet->y);
        rdp_memory_pixel memory_pixel;
        sr_result result = framebuffer_read_memory_address(
            memory, RDP_SIZE_16BPP, packet->color_address[lane], true,
            sample, &memory_pixel);
        if (result != SR_OK) return result;
        pixel = blend_pixel_over_memory_color(
            pixel, memory_pixel.color, pixel_alpha);

        pixel.a = 0xffu;
        pixel = dither_rgb(pixel, state->rgb_dither,
                           sr_raster_to_pixel(packet->x[lane]), y,
                           packet->noise[lane]);
        result = framebuffer_write_color_address(
            memory, RDP_SIZE_16BPP, packet->color_address[lane], 0u,
            sample, pixel);
        if (result != SR_OK) return result;
    }
    return SR_OK;
}

rdp_fragment_finish_kind fragment_fast_compile(
                                      const rdp_primitive_state *primitive,
                                      const rdp_block_plan *plan)
{
    const rdp_blend_state *blend = &primitive->fragment.blend;
    const rdp_blender_cycle *final =
        &blend->program.cycle[blend->final_cycle];
    const rdp_blender_op operation =
        (rdp_blender_op)blend->program.operation[blend->final_cycle];

    /* A constant-fog first cycle followed by forced framebuffer blending. The
     * noise alpha mode is fused because it is the only per-pixel alpha work in
     * this otherwise fixed operation chain. */
    if (plan->framebuffer == RDP_BLOCK_FRAMEBUFFER_16 &&
        blend->cycle_count == 2u &&
        blend->program.operation[0] == RDP_BLEND_OP_FOG_CONSTANT_ALPHA &&
        blend->program.operation[1] == RDP_BLEND_OP_PIXEL_OVER_MEMORY &&
        blend->force_blend && blend->image_read && !blend->alpha_compare &&
        !primitive->fragment.antialias &&
        !primitive->fragment.cvg_times_alpha &&
        !primitive->fragment.alpha_cvg_select &&
        !primitive->fragment.color_on_cvg &&
        (primitive->fragment.coverage_dest & 3u) == 2u &&
        primitive->fragment.alpha_dither == 2u &&
        !(plan->stages & RDP_BLOCK_STAGE_DEPTH_LATE))
        return RDP_FRAGMENT_FINISH_FOG_CONSTANT_OVER_MEMORY16;

    /* This edge path always fogs in cycle 0, then conditionally blends that
     * result over memory according to antialias coverage. Both equations are
     * semantic blender operations; the remaining predicates describe the
     * coverage plumbing fused by the finisher. */
    if (plan->framebuffer == RDP_BLOCK_FRAMEBUFFER_16 &&
        blend->cycle_count == 2u &&
        blend->program.operation[0] == RDP_BLEND_OP_FOG_SHADE_ALPHA &&
        blend->program.operation[1] == RDP_BLEND_OP_PIXEL_OVER_MEMORY &&
        !blend->force_blend && blend->image_read && !blend->alpha_compare &&
        primitive->fragment.antialias &&
        !primitive->fragment.cvg_times_alpha &&
        primitive->fragment.alpha_cvg_select &&
        !primitive->fragment.color_on_cvg &&
        (primitive->fragment.coverage_dest & 3u) == 0u &&
        !(plan->stages & RDP_BLOCK_STAGE_DEPTH_LATE))
        return RDP_FRAGMENT_FINISH_FOG_SHADE_OVER_MEMORY16;

    /* The same coverage-controlled fog chain with memory alpha as the final
     * B factor. This is a distinct semantic equation rather than a raw tuple
     * specialization, so other planners can reuse it independently. */
    if (plan->framebuffer == RDP_BLOCK_FRAMEBUFFER_16 &&
        blend->cycle_count == 2u &&
        blend->program.operation[0] == RDP_BLEND_OP_FOG_SHADE_ALPHA &&
        blend->program.operation[1] == RDP_BLEND_OP_PIXEL_MEMORY_ALPHA &&
        !blend->force_blend && blend->image_read && !blend->alpha_compare &&
        primitive->fragment.antialias &&
        !primitive->fragment.cvg_times_alpha &&
        primitive->fragment.alpha_cvg_select &&
        !primitive->fragment.color_on_cvg &&
        (primitive->fragment.coverage_dest & 3u) == 0u &&
        !(plan->stages & RDP_BLOCK_STAGE_DEPTH_LATE))
        return RDP_FRAGMENT_FINISH_FOG_SHADE_OVER_MEMORY_ALPHA16;

    /* The same fog-shade operation appears either as a forced one-cycle blend
     * or as cycle 0 followed by an unconditionally bypassed final cycle. Both
     * reduce to the same semantic lane operation and can share one finisher.
     * ALPHA_CVG_SELECT is harmless: neither the fog factor nor forced-full
     * output coverage consumes the selected alpha. */
    const bool fog_shade_one_cycle = blend->cycle_count == 1u &&
        blend->force_blend && operation == RDP_BLEND_OP_FOG_SHADE_ALPHA;
    const bool fog_shade_two_cycle = blend->cycle_count == 2u &&
        !blend->force_blend &&
        blend->program.operation[0] == RDP_BLEND_OP_FOG_SHADE_ALPHA &&
        blend->program.cycle[1].color_a == 0u;
    if (plan->framebuffer == RDP_BLOCK_FRAMEBUFFER_16 &&
        (fog_shade_one_cycle || fog_shade_two_cycle) &&
        !blend->alpha_compare &&
        !primitive->fragment.antialias &&
        !primitive->fragment.cvg_times_alpha &&
        !primitive->fragment.color_on_cvg && !blend->image_read &&
        (primitive->fragment.coverage_dest & 3u) == 2u &&
        !(plan->stages & RDP_BLOCK_STAGE_DEPTH_LATE))
        return RDP_FRAGMENT_FINISH_FOG_SHADE16;

    /* This operation retains the generic alpha and coverage stages; only its
     * known blend equation and 16-bit store are fused. */
    const bool pixel_over_memory_one_cycle = blend->cycle_count == 1u &&
        operation == RDP_BLEND_OP_PIXEL_OVER_MEMORY;
    const bool pixel_over_memory_two_cycle = blend->cycle_count == 2u &&
        blend->program.operation[0] == RDP_BLEND_OP_PIXEL_PASSTHROUGH &&
        blend->program.operation[1] == RDP_BLEND_OP_PIXEL_OVER_MEMORY;
    if (plan->framebuffer == RDP_BLOCK_FRAMEBUFFER_16 &&
        (pixel_over_memory_one_cycle || pixel_over_memory_two_cycle) &&
        blend->force_blend &&
        !primitive->fragment.color_on_cvg &&
        !(plan->stages & RDP_BLOCK_STAGE_DEPTH_LATE))
        return RDP_FRAGMENT_FINISH_PIXEL_OVER_MEMORY16;

    /* Direct stores bypass alpha, selector evaluation and generic coverage.
     * Opaque finishers accept only dense packets at execution time; the
     * passthrough equation remains valid for sparse and edge packets. */
    const uint8_t coverage_dest = primitive->fragment.coverage_dest & 3u;
    const bool direct = blend->cycle_count == 1u && !blend->alpha_compare &&
        !primitive->fragment.cvg_times_alpha &&
        !primitive->fragment.color_on_cvg &&
        (coverage_dest == 0u || coverage_dest == 2u) &&
        final->color_a == 0u &&
        !(plan->stages & RDP_BLOCK_STAGE_DEPTH_LATE);
    if (!direct) return RDP_FRAGMENT_FINISH_GENERIC;

    const bool passthrough = blend->force_blend &&
        operation == RDP_BLEND_OP_PIXEL_PASSTHROUGH;
    if (blend->force_blend && !passthrough)
        return RDP_FRAGMENT_FINISH_GENERIC;

    if (plan->framebuffer == RDP_BLOCK_FRAMEBUFFER_16)
        return passthrough ? RDP_FRAGMENT_FINISH_PASSTHROUGH16
                           : RDP_FRAGMENT_FINISH_OPAQUE16;
    if (plan->framebuffer == RDP_BLOCK_FRAMEBUFFER_32)
        return RDP_FRAGMENT_FINISH_OPAQUE32;
    return RDP_FRAGMENT_FINISH_GENERIC;
}


sr_result fragment_fast_finish_packet(sr_memory *memory,
                                      const rdp_primitive_state *primitive,
                                      rdp_fragment_block *packet)
{
#if SOFTRDP_FRAGMENT_FINISHERS
    switch (primitive->block_plan.fragment_finish) {
    case RDP_FRAGMENT_FINISH_OPAQUE16: return fragment_finish_opaque16(memory, primitive, packet);
    case RDP_FRAGMENT_FINISH_PASSTHROUGH16: return fragment_finish_passthrough16(memory, primitive, packet);
    case RDP_FRAGMENT_FINISH_OPAQUE32: return fragment_finish_opaque32(memory, primitive, packet);
    case RDP_FRAGMENT_FINISH_PIXEL_OVER_MEMORY16: return fragment_finish_pixel_over_memory16(memory, primitive, packet);
    case RDP_FRAGMENT_FINISH_FOG_SHADE16: return fragment_finish_fog_shade16(memory, primitive, packet);
    case RDP_FRAGMENT_FINISH_FOG_SHADE_OVER_MEMORY16: return fragment_finish_fog_shade_over_memory16(memory, primitive, packet);
    case RDP_FRAGMENT_FINISH_FOG_SHADE_OVER_MEMORY_ALPHA16: return fragment_finish_fog_shade_over_memory_alpha16(memory, primitive, packet);
    case RDP_FRAGMENT_FINISH_FOG_CONSTANT_OVER_MEMORY16: return fragment_finish_fog_constant_over_memory16(memory, primitive, packet);
    default: break;
    }
#endif
    return fragment_finish_packet(memory, primitive, packet);
}
