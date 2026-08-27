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

static bool cycle_is_texel0_shade_rgba(const rdp_combiner_cycle *cycle)
{
    return cycle->rgb_a == RDP_COMBINER_TEXEL0_RGB &&
        cycle->rgb_b == RDP_COMBINER_ZERO &&
        cycle->rgb_c == RDP_COMBINER_SHADE_RGB &&
        cycle->rgb_d == RDP_COMBINER_ZERO &&
        cycle->alpha_a == RDP_COMBINER_TEXEL0_ALPHA &&
        cycle->alpha_b == RDP_COMBINER_ZERO &&
        cycle->alpha_c == RDP_COMBINER_SHADE_ALPHA &&
        cycle->alpha_d == RDP_COMBINER_ZERO;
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

static bool cycle_is_texel01_primitive_alpha(
                                          const rdp_combiner_cycle *cycle)
{
    return cycle->rgb_a == RDP_COMBINER_TEXEL1_RGB &&
        cycle->rgb_b == RDP_COMBINER_TEXEL0_RGB &&
        cycle->rgb_c == RDP_COMBINER_PRIMITIVE_ALPHA &&
        cycle->rgb_d == RDP_COMBINER_TEXEL0_RGB &&
        cycle->alpha_a == RDP_COMBINER_TEXEL1_ALPHA &&
        cycle->alpha_b == RDP_COMBINER_TEXEL0_ALPHA &&
        cycle->alpha_c == RDP_COMBINER_PRIMITIVE_ALPHA &&
        cycle->alpha_d == RDP_COMBINER_TEXEL0_ALPHA;
}

static bool program_is_texel01_env_alpha_shade_rgb(
                                    const rdp_combiner_program *program)
{
    const rdp_combiner_cycle *first = &program->cycle[0];
    const rdp_combiner_cycle *second = &program->cycle[1];
    return first->rgb_a == RDP_COMBINER_TEXEL1_RGB &&
        first->rgb_b == RDP_COMBINER_TEXEL0_RGB &&
        first->rgb_c == RDP_COMBINER_ENVIRONMENT_ALPHA &&
        first->rgb_d == RDP_COMBINER_TEXEL0_RGB &&
        first->alpha_a == RDP_COMBINER_ZERO &&
        first->alpha_b == RDP_COMBINER_ZERO &&
        first->alpha_c == RDP_COMBINER_ZERO &&
        first->alpha_d == RDP_COMBINER_ONE &&
        second->rgb_a == RDP_COMBINER_COMBINED_RGB &&
        second->rgb_b == RDP_COMBINER_ZERO &&
        second->rgb_c == RDP_COMBINER_SHADE_RGB &&
        second->rgb_d == RDP_COMBINER_ZERO &&
        second->alpha_a == RDP_COMBINER_ZERO &&
        second->alpha_b == RDP_COMBINER_ZERO &&
        second->alpha_c == RDP_COMBINER_ZERO &&
        second->alpha_d == RDP_COMBINER_COMBINED_ALPHA;
}

static bool program_is_texel01_lod_rgb_shade(
                                    const rdp_combiner_program *program)
{
    const rdp_combiner_cycle *first = &program->cycle[0];
    const rdp_combiner_cycle *second = &program->cycle[1];
    return first->rgb_a == RDP_COMBINER_TEXEL1_RGB &&
        first->rgb_b == RDP_COMBINER_TEXEL0_RGB &&
        first->rgb_c == RDP_COMBINER_LOD_FRACTION &&
        first->rgb_d == RDP_COMBINER_TEXEL0_RGB &&
        first->alpha_a == RDP_COMBINER_ONE &&
        first->alpha_b == RDP_COMBINER_ZERO &&
        first->alpha_c == RDP_COMBINER_TEXEL1_ALPHA &&
        first->alpha_d == RDP_COMBINER_ZERO &&
        second->rgb_a == RDP_COMBINER_COMBINED_RGB &&
        second->rgb_b == RDP_COMBINER_ZERO &&
        second->rgb_c == RDP_COMBINER_SHADE_RGB &&
        second->rgb_d == RDP_COMBINER_ZERO &&
        second->alpha_a == RDP_COMBINER_ZERO &&
        second->alpha_b == RDP_COMBINER_ZERO &&
        second->alpha_c == RDP_COMBINER_ZERO &&
        second->alpha_d == RDP_COMBINER_SHADE_ALPHA;
}

static bool program_is_texel0_primitive_texel1_alpha(
                                    const rdp_combiner_program *program)
{
    const rdp_combiner_cycle *first = &program->cycle[0];
    return first->rgb_a == RDP_COMBINER_TEXEL0_RGB &&
        first->rgb_b == RDP_COMBINER_ZERO &&
        first->rgb_c == RDP_COMBINER_PRIMITIVE_RGB &&
        first->rgb_d == RDP_COMBINER_ZERO &&
        first->alpha_a == RDP_COMBINER_TEXEL1_ALPHA &&
        first->alpha_b == RDP_COMBINER_ZERO &&
        first->alpha_c == RDP_COMBINER_PRIMITIVE_ALPHA &&
        first->alpha_d == RDP_COMBINER_ZERO &&
        cycle_is_combined_passthrough(&program->cycle[1]);
}

static bool program_is_texel0_shade_rgb_zero_alpha(
                                    const rdp_combiner_program *program)
{
    const rdp_combiner_cycle *first = &program->cycle[0];
    const rdp_combiner_cycle *second = &program->cycle[1];
    return first->rgb_a == RDP_COMBINER_TEXEL0_RGB &&
        first->rgb_b == RDP_COMBINER_ZERO &&
        first->rgb_c == RDP_COMBINER_SHADE_RGB &&
        first->rgb_d == RDP_COMBINER_ZERO &&
        first->alpha_a == RDP_COMBINER_ZERO &&
        first->alpha_b == RDP_COMBINER_ZERO &&
        first->alpha_c == RDP_COMBINER_ZERO &&
        first->alpha_d == RDP_COMBINER_ZERO &&
        second->rgb_a == RDP_COMBINER_ZERO &&
        second->rgb_b == RDP_COMBINER_ZERO &&
        second->rgb_c == RDP_COMBINER_ZERO &&
        second->rgb_d == RDP_COMBINER_COMBINED_RGB &&
        second->alpha_a == RDP_COMBINER_ZERO &&
        second->alpha_b == RDP_COMBINER_ZERO &&
        second->alpha_c == RDP_COMBINER_ZERO &&
        second->alpha_d == RDP_COMBINER_ZERO;
}

rdp_combiner_operation rdp_combiner_compile_operation(
                                   const rdp_combiner_program *program,
                                   bool two_cycle,
                                   rdp_color primitive_color,
                                   uint8_t environment_alpha)
{
    if (!program) return RDP_COMBINER_OP_GENERIC;
    if (two_cycle && primitive_color.r == 255u &&
        primitive_color.g == 255u && primitive_color.b == 255u &&
        primitive_color.a == 255u &&
        program_is_texel0_primitive_texel1_alpha(program))
        return RDP_COMBINER_OP_TEXEL0_PRIMITIVE_WHITE_TEXEL1_ALPHA;
    if (two_cycle && program_is_texel0_shade_rgb_zero_alpha(program))
        return RDP_COMBINER_OP_TEXEL0_SHADE_RGB_ZERO_ALPHA;
    if (two_cycle && program_is_texel01_lod_rgb_shade(program))
        return RDP_COMBINER_OP_TEXEL01_LOD_RGB_SHADE;
    if (two_cycle && environment_alpha == 128u &&
        program_is_texel01_env_alpha_shade_rgb(program))
        return RDP_COMBINER_OP_TEXEL01_ENV_HALF_SHADE_RGB;
    const rdp_combiner_cycle *effective = &program->cycle[1];
    if (two_cycle) {
        if (!cycle_is_combined_passthrough(&program->cycle[1]))
            return RDP_COMBINER_OP_GENERIC;
        effective = &program->cycle[0];
    }
    if (cycle_is_texel0_shade_rgb_shade_alpha(effective))
        return RDP_COMBINER_OP_TEXEL0_SHADE_RGB_SHADE_ALPHA;
    if (cycle_is_texel0_shade_rgba(effective))
        return RDP_COMBINER_OP_TEXEL0_SHADE_RGBA;
    if (cycle_is_texel0_passthrough(effective))
        return RDP_COMBINER_OP_TEXEL0_PASSTHROUGH;
    if (primitive_color.a == 255u &&
        cycle_is_texel01_primitive_alpha(effective))
        return RDP_COMBINER_OP_TEXEL01_PRIMITIVE_ALPHA_255;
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

static void evaluate_texel0_shade_rgba(
                                  const rdp_color_pipeline_state *state,
                                  rdp_fragment_block *packet)
{
    const uint32_t count = packet->count;
    for (uint32_t component = 0u; component < 4u; component++) {
        for (uint32_t lane = 0u; lane < count; lane++)
            packet->color[component][lane] = (uint16_t)(
                ((uint32_t)packet->texel0[component][lane] *
                 packet->shade[component][lane] + 0x80u) >> 8);
    }
    if (state->two_cycle)
        copy_packet_row(packet->compare_alpha, packet->color[3], count);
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

static void evaluate_texel01_env_half_shade_rgb(
                                  const rdp_color_pipeline_state *state,
                                  rdp_fragment_block *packet)
{
    (void)state;
    const uint32_t count = packet->count;
    for (uint32_t component = 0u; component < 3u; component++) {
        for (uint32_t lane = 0u; lane < count; lane++) {
            const uint32_t interpolated =
                ((uint32_t)packet->texel0[component][lane] +
                 packet->texel1[component][lane] + 1u) >> 1;
            packet->color[component][lane] = (uint16_t)(
                (interpolated * packet->shade[component][lane] + 0x80u) >> 8);
        }
    }
    for (uint32_t lane = 0u; lane < count; lane++) {
        packet->compare_alpha[lane] = 0xffu;
        packet->color[3][lane] = 0xffu;
    }
}

static void evaluate_texel01_lod_rgb_shade(
                                  const rdp_color_pipeline_state *state,
                                  rdp_fragment_block *packet)
{
    (void)state;
    const uint32_t count = packet->count;
    for (uint32_t component = 0u; component < 3u; component++) {
        for (uint32_t lane = 0u; lane < count; lane++) {
            const int32_t texel0 = packet->texel0[component][lane];
            const int32_t texel1 = packet->texel1[component][lane];
            const int32_t interpolated = texel0 +
                (((texel1 - texel0) * packet->lod_fraction[lane] + 0x80) >> 8);
            packet->color[component][lane] = (uint16_t)(
                ((uint32_t)interpolated * packet->shade[component][lane] +
                 0x80u) >> 8);
        }
    }
    copy_packet_row(packet->compare_alpha, packet->texel1[3], count);
    copy_packet_row(packet->color[3], packet->shade[3], count);
}

static inline uint16_t multiply_by_255(uint16_t value)
{
    return (uint16_t)((int32_t)value +
                      ((-(int32_t)value + 0x80) >> 8));
}

static void evaluate_texel0_primitive_white_texel1_alpha(
                                  const rdp_color_pipeline_state *state,
                                  rdp_fragment_block *packet)
{
    (void)state;
    const uint32_t count = packet->count;
    for (uint32_t component = 0u; component < 3u; component++) {
        for (uint32_t lane = 0u; lane < count; lane++)
            packet->color[component][lane] =
                multiply_by_255(packet->texel0[component][lane]);
    }
    for (uint32_t lane = 0u; lane < count; lane++) {
        const uint16_t alpha = multiply_by_255(packet->texel1[3][lane]);
        packet->compare_alpha[lane] = alpha;
        packet->color[3][lane] = alpha;
    }
}

static void evaluate_texel0_shade_rgb_zero_alpha(
                                  const rdp_color_pipeline_state *state,
                                  rdp_fragment_block *packet)
{
    (void)state;
    const uint32_t count = packet->count;
    for (uint32_t component = 0u; component < 3u; component++) {
        for (uint32_t lane = 0u; lane < count; lane++)
            packet->color[component][lane] = (uint16_t)(
                ((uint32_t)packet->texel0[component][lane] *
                 packet->shade[component][lane] + 0x80u) >> 8);
    }
    for (uint32_t lane = 0u; lane < count; lane++) {
        packet->compare_alpha[lane] = 0u;
        packet->color[3][lane] = 0u;
    }
}

static void evaluate_texel01_primitive_alpha_255(
                                  const rdp_color_pipeline_state *state,
                                  rdp_fragment_block *packet)
{
    const uint32_t count = packet->count;
    for (uint32_t component = 0u; component < 4u; component++) {
        for (uint32_t lane = 0u; lane < count; lane++) {
            const int32_t texel0 = packet->texel0[component][lane];
            const int32_t texel1 = packet->texel1[component][lane];
            packet->color[component][lane] = (uint16_t)(
                texel1 + ((texel0 - texel1 + 0x80) >> 8));
        }
    }
    if (state->two_cycle)
        copy_packet_row(packet->compare_alpha, packet->color[3], count);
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
    case RDP_COMBINER_OP_TEXEL0_SHADE_RGBA:
        evaluate_texel0_shade_rgba(state, packet);
        return;
    case RDP_COMBINER_OP_TEXEL0_PASSTHROUGH:
        evaluate_texel0_passthrough(state, packet);
        return;
    case RDP_COMBINER_OP_TEXEL01_LOD_RGB_SHADE:
        evaluate_texel01_lod_rgb_shade(state, packet);
        return;
    case RDP_COMBINER_OP_TEXEL0_PRIMITIVE_WHITE_TEXEL1_ALPHA:
        evaluate_texel0_primitive_white_texel1_alpha(state, packet);
        return;
    case RDP_COMBINER_OP_TEXEL0_SHADE_RGB_ZERO_ALPHA:
        evaluate_texel0_shade_rgb_zero_alpha(state, packet);
        return;
    case RDP_COMBINER_OP_TEXEL01_ENV_HALF_SHADE_RGB:
        evaluate_texel01_env_half_shade_rgb(state, packet);
        return;
    case RDP_COMBINER_OP_TEXEL01_PRIMITIVE_ALPHA_255:
        evaluate_texel01_primitive_alpha_255(state, packet);
        return;
    default:
        rdp_combiner_evaluate_packet_generic(state, packet);
        return;
    }
}
