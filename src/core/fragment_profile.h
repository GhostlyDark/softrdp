#ifndef FRAGMENT_PROFILE_H
#define FRAGMENT_PROFILE_H

#include <stdint.h>

/* Development census for selecting future finishers from real workloads.
 * Rejection fields overlap: one pixel may contribute to several. */
typedef struct sr_fragment_census {
    uint64_t active_pixels;
    uint64_t dense_pixels;
    uint64_t dense_fb16;
    uint64_t dense_fb32;
    uint64_t reject_framebuffer;
    uint64_t reject_cycle;
    uint64_t reject_force_blend;
    uint64_t reject_alpha_compare;
    uint64_t reject_cvg_times_alpha;
    uint64_t reject_alpha_cvg_select;
    uint64_t reject_color_on_cvg;
    uint64_t reject_coverage_dest;
    uint64_t reject_color_a;
    uint64_t reject_depth_late;
    uint64_t relaxed_opaque_pixels;
    uint64_t force_cycle1_pixels;
    uint64_t force_cycle2_pixels;
    uint32_t force_tuple_key[4];
    uint64_t force_tuple_pixels[4];
} sr_fragment_census;

typedef struct sr_fragment_profile {
    uint64_t combiner_total_lanes;
    uint64_t combiner_generic_lanes;
    uint64_t combiner_texel0_shade_lanes;
    uint64_t combiner_texel0_shade_rgba_lanes;
    uint64_t combiner_texel0_passthrough_lanes;
    uint64_t combiner_texel01_lod_rgb_shade_lanes;
    uint64_t combiner_texel0_primitive_white_texel1_alpha_lanes;
    uint64_t combiner_texel0_shade_rgb_zero_alpha_lanes;
    uint64_t combiner_texel01_env_half_shade_lanes;
    uint64_t combiner_texel01_primitive_alpha_255_lanes;
    uint64_t combiner_specialized_lanes;
    uint64_t generic_pixels;
    uint64_t opaque16_pixels;
    uint64_t passthrough16_pixels;
    uint64_t opaque32_pixels;
    uint64_t pixel_over_memory16_pixels;
    uint64_t fog_shade16_pixels;
    uint64_t fog_shade_over_memory16_pixels;
    uint64_t fog_shade_over_memory_alpha16_pixels;
    uint64_t fog_constant_over_memory16_pixels;
    uint64_t fallback_pixels;
    uint64_t specialized_pixels;
    sr_fragment_census census;
} sr_fragment_profile;

#endif
