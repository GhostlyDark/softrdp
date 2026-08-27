#include "combiner_fast.h"
#include "sr_scale.h"
#include <string.h>

static bool cycle_is_texel0_shade_rgb_shade_alpha(
                                          const rdp_combiner_cycle *cycle)
{
    return cycle->rgb_a == RDP_COMBINER_TEXEL0_RGB &&
        cycle->rgb_b == RDP_COMBINER_ZERO &&
        cycle->rgb_c == RDP_COMBINER_SHADE_RGB &&
        cycle->rgb_d == RDP_COMBINER_ZERO &&
        cycle->alpha_a == RDP_COMBINER_ZERO &&
        cycle->alpha_b == RDP_COMBINER_ZERO &&
        cycle->alpha_c == RDP_COMBINER_ZERO &&
        cycle->alpha_d == RDP_COMBINER_SHADE_ALPHA;
}

static bool cycle_is_texel0_passthrough(const rdp_combiner_cycle *cycle)
{
    return cycle->rgb_a == RDP_COMBINER_ZERO &&
        cycle->rgb_b == RDP_COMBINER_ZERO &&
        cycle->rgb_c == RDP_COMBINER_ZERO &&
        cycle->rgb_d == RDP_COMBINER_TEXEL0_RGB &&
        cycle->alpha_a == RDP_COMBINER_ZERO &&
        cycle->alpha_b == RDP_COMBINER_ZERO &&
        cycle->alpha_c == RDP_COMBINER_ZERO &&
        cycle->alpha_d == RDP_COMBINER_TEXEL0_ALPHA;
}

static bool cycle_is_combined_passthrough(const rdp_combiner_cycle *cycle)
{
    return cycle->rgb_a == RDP_COMBINER_ZERO &&
        cycle->rgb_b == RDP_COMBINER_ZERO &&
        cycle->rgb_c == RDP_COMBINER_ZERO &&
        cycle->rgb_d == RDP_COMBINER_COMBINED_RGB &&
        cycle->alpha_a == RDP_COMBINER_ZERO &&
        cycle->alpha_b == RDP_COMBINER_ZERO &&
        cycle->alpha_c == RDP_COMBINER_ZERO &&
        cycle->alpha_d == RDP_COMBINER_COMBINED_ALPHA;
}

rdp_combiner_operation rdp_combiner_compile_operation(
                                   const rdp_combiner_program *program,
                                   bool two_cycle)
{
    if (!program) return RDP_COMBINER_OP_GENERIC;
    const rdp_combiner_cycle *effective = &program->cycle[1];
    if (two_cycle) {
        if (!cycle_is_combined_passthrough(&program->cycle[1]))
            return RDP_COMBINER_OP_GENERIC;
        effective = &program->cycle[0];
    }
    if (cycle_is_texel0_shade_rgb_shade_alpha(effective))
        return RDP_COMBINER_OP_TEXEL0_SHADE_RGB_SHADE_ALPHA;
    if (cycle_is_texel0_passthrough(effective))
        return RDP_COMBINER_OP_TEXEL0_PASSTHROUGH;
    return RDP_COMBINER_OP_GENERIC;
}

static inline void copy_packet_row(uint16_t *restrict dst,
                                   const uint16_t *restrict src,
                                   uint32_t count)
{
    for (uint32_t lane = 0u; lane < count; lane++)
        dst[lane] = src[lane];
}

static void evaluate_texel0_shade_rgb_shade_alpha(
                                  const rdp_color_pipeline_state *state,
                                  rdp_fragment_block *packet)
{
    const uint32_t count = packet->count;
    for (uint32_t component = 0u; component < 3u; component++) {
        for (uint32_t lane = 0u; lane < count; lane++)
            packet->color[component][lane] = (uint16_t)(
                ((uint32_t)packet->texel0[component][lane] *
                 packet->shade[component][lane] + 0x80u) >> 8);
    }
    copy_packet_row(packet->color[3], packet->shade[3], count);
    if (state->two_cycle)
        copy_packet_row(packet->compare_alpha, packet->shade[3], count);
}

static void evaluate_texel0_passthrough(
                                  const rdp_color_pipeline_state *state,
                                  rdp_fragment_block *packet)
{
    const uint32_t count = packet->count;
    for (uint32_t component = 0u; component < 4u; component++)
        copy_packet_row(packet->color[component],
                        packet->texel0[component], count);
    if (state->two_cycle)
        copy_packet_row(packet->compare_alpha, packet->texel0[3], count);
}

void rdp_combiner_evaluate_packet(const rdp_color_pipeline_state *state,
                                  rdp_fragment_block *packet)
{
    if (!state || !packet) return;

    const uint32_t count = packet->count;

    /* One hash per pixel, ahead of every consumer. The combiner reads it below,
     * the fragment stage reads it after -- all with the same arguments, so
     * computing it per consumer was recomputing the same number. This loop has
     * nothing but arithmetic in it and vectorizes; the fragment stage's own
     * loop, which reads and writes the framebuffer, does not. */
    if (state->needs_noise) {
        /*
         * Indexed by the HARDWARE pixel, not the raster one. Noise is a spatial
         * pattern on the display grid, so the samples of one hardware pixel must
         * share a value; raster coordinates give each of them its own, which
         * reads as speckle over any surface using noise. Doing it here means the
         * combiner and the fragment stage both inherit it.
         */
        for (uint32_t lane = 0; lane < count; lane++) {
            packet->noise[lane] =
                rdp_pixel_noise(sr_raster_to_pixel(packet->x[lane]),
                                sr_raster_to_pixel(packet->y),
                                state->primitive_counter);
        }
    }

    switch (state->operation) {
    case RDP_COMBINER_OP_TEXEL0_SHADE_RGB_SHADE_ALPHA:
        evaluate_texel0_shade_rgb_shade_alpha(state, packet);
        return;
    case RDP_COMBINER_OP_TEXEL0_PASSTHROUGH:
        evaluate_texel0_passthrough(state, packet);
        return;
    default:
        rdp_combiner_evaluate_packet_generic(state, packet);
        return;
    }
}
