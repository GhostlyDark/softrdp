#include "fragment.h"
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

/* Both the final alpha and the two-cycle alpha-compare reference are biased by
 * the same per-pixel value, so it lives in one place. Mode 2 takes its three
 * bits from the packet's hash rather than deriving one. */
static uint32_t alpha_dither_value(const uint8_t *matrix, bool invert,
                                   bool use_noise, uint32_t noise,
                                   uint32_t x, uint32_t y)
{
    if (use_noise) return noise & 7u;
    if (!matrix) return 0u;
    const uint32_t value = matrix[((y & 3u) << 2) | (x & 3u)];
    return invert ? (~value & 7u) : value;
}

static SR_ALWAYS_INLINE sr_result finish_color_lanes(sr_memory *memory,
                                    const rdp_primitive_state *primitive,
                                    rdp_fragment_block *packet,
                                    uint16_t active,
                                    rdp_texture_size size)
{
    const rdp_fragment_state *state = &primitive->fragment;
    /* The framebuffer read is the most expensive part of the lane and only
     * matters when something downstream actually consumes the result.
     *
     * The memory color reaches the blender through the compiled input mask,
     * which already covers the color_a/color_b/factor_b selectors of every
     * evaluated cycle - including the bypass paths taken when blending is
     * disabled, which still return color_source(memory).
     *
     * The memory coverage feeds two consumers. COVERAGE_DEST uses it directly
     * for wrap (1) and save (3), and for clamp (0) whenever the blend is
     * enabled - which without antialiasing means force_blend. It also feeds
     * the overflow flag, but that is only observable through blend_enable
     * (antialias) and coverage_wrap (color_on_cvg), and with full coverage the
     * sum overflows for every possible memory value, so the read cannot change
     * the flag. */
    const uint8_t coverage_dest = (uint8_t)(state->coverage_dest & 3u);
    const bool needs_memory_color =
        (state->blend.input_mask & RDP_BLENDER_INPUT_MEMORY) != 0u;
    const bool needs_memory_coverage =
        coverage_dest == 1u || coverage_dest == 3u ||
        (coverage_dest == 0u && state->blend.force_blend);
    const bool needs_overflow = state->antialias || state->color_on_cvg;
    const bool read_unless_full_coverage = state->blend.image_read &&
        (needs_memory_color || needs_memory_coverage || needs_overflow);
    const bool read_always = state->blend.image_read &&
        (needs_memory_color || needs_memory_coverage);
    for (uint32_t lane = 0; lane < packet->count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        if (!(active & bit)) continue;
        rdp_color pixel = {
            (uint8_t)packet->color[0][lane], (uint8_t)packet->color[1][lane],
            (uint8_t)packet->color[2][lane], (uint8_t)packet->color[3][lane]
        };
        rdp_memory_pixel memory_pixel;
        const bool need_read = packet->coverage[lane] < 8u
            ? read_unless_full_coverage : read_always;
        const uint32_t sample = sr_sample_of(packet->x[lane], packet->y);
        const sr_result result = framebuffer_read_memory_address(
            memory, size, packet->color_address[lane],
            need_read, sample, &memory_pixel);
        if (result != SR_OK) return result;
        const uint8_t memory_coverage = memory_pixel.coverage;
        const bool overflow = ((packet->coverage[lane] + memory_coverage) & 8u) != 0u;
        /* The coverage blend also requires the depth test's `farther`: an
         * edge pixel in front of what is already there is written opaque. */
        const bool farther = (packet->depth_farther_mask & bit) != 0u;
        const bool blend_enable = state->blend.force_blend ||
                                  (state->antialias && !overflow && farther);
        /* COLOR_ON_CVG affects only the final blender cycle. In two-cycle
         * mode cycle 0 must still produce the final cycle's pixel input. */
        pixel = rdp_blender_evaluate_coverage(
            &state->blend, pixel, packet->alpha[lane], memory_pixel.color,
            (uint8_t)packet->shade[3][lane], blend_enable,
            state->color_on_cvg, overflow);
        uint32_t final_coverage;
        switch (state->coverage_dest & 3u) {
        case 0:
            final_coverage = blend_enable
                ? packet->coverage[lane] + memory_coverage
                : packet->coverage[lane] - 1u;
            if (final_coverage > 7u) final_coverage = 7u;
            break;
        case 1: final_coverage = (packet->coverage[lane] + memory_coverage) & 7u; break;
        case 2: final_coverage = 7u; break;
        default: final_coverage = memory_coverage; break;
        }
        pixel.a = (uint8_t)((final_coverage << 5) | 0x1fu);
        /* The 8bpp lane split keys on the hardware pixel, not the raster one. */
        const uint32_t pixel_index =
            sr_raster_to_pixel(packet->y) * primitive->framebuffer.color_image.width +
            sr_raster_to_pixel(packet->x[lane]);
        if (size == RDP_SIZE_16BPP)
            pixel = dither_rgb(pixel, state->rgb_dither,
                               sr_raster_to_pixel(packet->x[lane]),
                               sr_raster_to_pixel(packet->y),
                               packet->noise[lane]);
        const sr_result write_result = framebuffer_write_color_address(
            memory, size, packet->color_address[lane], pixel_index, sample, pixel);
        if (write_result != SR_OK) return write_result;
    }
    return SR_OK;
}

sr_result fragment_apply_alpha_packet(const rdp_primitive_state *primitive,
                                      rdp_fragment_block *packet)
{
    if (!primitive || !packet || packet->count > RDP_PACKET_LANES)
        return SR_ERROR_INVALID_ARGUMENT;

    const rdp_fragment_state *state = &primitive->fragment;
    uint16_t active = packet->active_mask;

    /* Alpha dither biases combiner alpha before the blender and alpha compare.
     * Modes 0/1 use a matrix chosen by the low bit of the RGB dither mode: magic
     * for even modes, Bayer for odd, with mode 1 inverting the value. Mode 2 uses
     * per-pixel noise, mode 3 disables it. It applies only when alpha is not
     * selected from coverage (alpha_cvg_select). */
    const uint8_t *alpha_dither_matrix = NULL;
    bool alpha_dither_invert = false;
    const bool alpha_dither_noise = state->alpha_dither == 2u;
    if (state->alpha_dither < 2u) {
        alpha_dither_matrix = (state->rgb_dither & 1u) ? dither_matrix_bayer
                                                       : dither_matrix_magic;
        alpha_dither_invert = state->alpha_dither == 1u;
    }
    const bool two_cycle_compare = state->blend.alpha_compare &&
                                   state->blend.cycle_count == 2u;
    /* Dither is a spatial pattern on the DISPLAY pixel grid, not on the raster
     * grid. Indexing it by raster coordinates gives the samples of one hardware
     * pixel different thresholds, which shows up as a fine checkerboard over
     * every flat surface. The noise in the packet needs no such correction: it
     * is already filled from hardware coordinates in combiner.c. */
    const uint32_t dither_y = sr_raster_to_pixel(packet->y);

    /* Alpha and coverage are pure packet arithmetic. Rejected lanes remain in
     * the packet and are removed from the shared active mask. */
    for (uint32_t lane = 0; lane < packet->count; lane++) {
        const uint16_t bit = (uint16_t)(1u << lane);
        packet->alpha[lane] = packet->color[3][lane];
        if (!(active & bit)) continue;
        /* Two cycles compare the first cycle's alpha, which the combiner set
         * aside; the second cycle's never reaches the comparator. Same coverage
         * and dither rules, but computed here, before CVG_X_ALPHA rewrites the
         * coverage this depends on. */
        uint32_t compare_reference = 0u;
        if (two_cycle_compare) {
            compare_reference = packet->compare_alpha[lane];
            if (compare_reference == 0xffu) compare_reference = 0x100u;
            if (state->alpha_cvg_select) {
                compare_reference = state->cvg_times_alpha
                    ? ((compare_reference * packet->coverage[lane] + 4u) >> 3)
                    : ((uint32_t)packet->coverage[lane] << 5);
                if (compare_reference > 0xffu) compare_reference = 0xffu;
            } else {
                compare_reference += alpha_dither_value(
                    alpha_dither_matrix, alpha_dither_invert, alpha_dither_noise,
                    packet->noise[lane], sr_raster_to_pixel(packet->x[lane]),
                    dither_y);
                if (compare_reference & 0x100u) compare_reference = 0xffu;
            }
        }
        const uint32_t combiner_alpha = packet->alpha[lane] == 0xffu
            ? 0x100u : packet->alpha[lane];
        const uint32_t scaled_alpha =
            (combiner_alpha * packet->coverage[lane] + 4u) >> 3;
        if (state->cvg_times_alpha) {
            packet->coverage[lane] = (uint8_t)((scaled_alpha >> 5) & 0xfu);
            /* With antialiasing disabled the blender gates writes with the
             * original coverage bit, not the alpha-scaled coverage count. */
            if (state->antialias && packet->coverage[lane] == 0u) {
                active &= (uint16_t)~bit;
                continue;
            }
        }
        if (state->alpha_cvg_select) {
            /* Only ALPHA_CVG_SELECT routes the coverage-scaled value into
             * alpha. On its own CVG_X_ALPHA updates the coverage and leaves
             * alpha as the combiner produced it. */
            const uint32_t value = state->cvg_times_alpha
                ? scaled_alpha : ((uint32_t)packet->coverage[lane] << 5);
            packet->alpha[lane] = (uint16_t)(value > 0xffu ? 0xffu : value);
        } else if (alpha_dither_matrix || alpha_dither_noise) {
            const uint32_t adith = alpha_dither_value(
                alpha_dither_matrix, alpha_dither_invert, alpha_dither_noise,
                packet->noise[lane], sr_raster_to_pixel(packet->x[lane]),
                dither_y);
            const uint32_t dithered = (uint32_t)packet->alpha[lane] + adith;
            packet->alpha[lane] = dithered > 0xffu ? 0xffu : (uint16_t)dithered;
        }
        if (state->blend.alpha_compare) {
            /* The alpha-compare threshold is normally the blend colour alpha, but
             * dithered alpha compare replaces it with a per-pixel noise value. */
            const uint8_t threshold = state->blend.alpha_compare_dither
                ? (uint8_t)(packet->noise[lane] & 0xffu)
                : state->blend.blend_color.a;
            if ((two_cycle_compare ? compare_reference : packet->alpha[lane]) < threshold)
                active &= (uint16_t)~bit;
        }
    }

    packet->accepted_mask = active;
    return SR_OK;
}

/*
 * Takes its lanes from accepted_mask rather than active_mask: a late depth stage
 * runs between this and fragment_apply_alpha_packet and clears the lanes it
 * rejects from there.
 */
sr_result fragment_write_packet(sr_memory *memory,
                                const rdp_primitive_state *primitive,
                                rdp_fragment_block *packet)
{
    if (!memory || !primitive || !packet || packet->count > RDP_PACKET_LANES)
        return SR_ERROR_INVALID_ARGUMENT;

    const uint16_t active = packet->accepted_mask;
    /* Framebuffer format is constant for the primitive. Dispatch once per
     * packet so reads, dithering, packing, and writes specialize together. */
    switch (primitive->framebuffer.color_image.size) {
    case RDP_SIZE_8BPP:
        return finish_color_lanes(memory, primitive, packet, active, RDP_SIZE_8BPP);
    case RDP_SIZE_16BPP:
        return finish_color_lanes(memory, primitive, packet, active, RDP_SIZE_16BPP);
    case RDP_SIZE_32BPP:
        return finish_color_lanes(memory, primitive, packet, active, RDP_SIZE_32BPP);
    default:
        return SR_ERROR_UNSUPPORTED;
    }
}

sr_result fragment_finish_packet(sr_memory *memory,
                                 const rdp_primitive_state *primitive,
                                 rdp_fragment_block *packet)
{
    const sr_result result = fragment_apply_alpha_packet(primitive, packet);
    if (result != SR_OK) return result;
    return fragment_write_packet(memory, primitive, packet);
}
