#ifndef SAMPLER_FAST_H
#define SAMPLER_FAST_H

#include "tmem.h"

/* Selects the operation and precomputes operation-specific texture metadata. */
void sampler_fast_compile(rdp_texture_sample_state *sample);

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

#endif
