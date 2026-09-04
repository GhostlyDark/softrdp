#ifndef SAMPLER_FAST_H
#define SAMPLER_FAST_H

#include "tmem.h"

/* Selects the operation and precomputes operation-specific texture metadata. */
void sampler_fast_compile(rdp_texture_sample_state *sample);

bool sampler_fast_can_sample_compact_packet(
    const rdp_texture_sample_state *sample);

/* Dispatches the compiled RGBA16 bilinear packet operation. */
uint16_t sampler_fast_sample_rgba16_packet(
    const tmem_state *tmem,
    const rdp_texture_sample_state *sample,
    const int32_t *s_fixed,
    const int32_t *t_fixed,
    uint16_t lanes,
    uint32_t count,
    rdp_color *out);

/* Samples effective-point CI4/TLUT packets (bilerp enabled without a quad). */
uint16_t sampler_fast_sample_ci4_tlut_point_packet(
    const tmem_state *tmem,
    const rdp_texture_sample_state *sample,
    const int32_t *s_fixed,
    const int32_t *t_fixed,
    uint16_t lanes,
    uint32_t count,
    rdp_color *out);

/* Dispatches once per packet. Specialized operations and the generic compact
 * packet sampler share this entry point, so pipeline.c has no operation logic. */
uint16_t sampler_fast_sample_compact_packet(
    const tmem_state *tmem,
    const rdp_texture_sample_state *sample,
    const int32_t *s_fixed,
    const int32_t *t_fixed,
    uint16_t lanes,
    uint32_t count,
    rdp_color *out);

/* Samples coherent compact LOD tile pairs. Returns false when the lane states
 * are not suitable for batching, leaving the caller to use its scalar path. */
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
    uint16_t *success_mask);

#endif
