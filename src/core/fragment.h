#ifndef FRAGMENT_H
#define FRAGMENT_H

#include "pipeline.h"

/*
 * The alpha stage and the colour write, separately as well as together. The
 * depth stage runs between them when the plan carries RDP_BLOCK_STAGE_DEPTH_LATE,
 * because CVG_X_ALPHA makes the depth test's coverage depend on the alpha stage.
 */
sr_result fragment_apply_alpha_packet(const rdp_primitive_state *primitive,
                                      rdp_fragment_block *packet);

sr_result fragment_write_packet(sr_memory *memory,
                                const rdp_primitive_state *primitive,
                                rdp_fragment_block *packet);

sr_result fragment_finish_packet(sr_memory *memory,
                                 const rdp_primitive_state *primitive,
                                 rdp_fragment_block *packet);

/* Coarse plan-selected finishers. Opaque stores fall back internally when a
 * packet is partial or depth made it sparse. Keeping these operations fused is
 * what avoids rebuilding a Cartesian family of whole-pipeline kernels. */
sr_result fragment_finish_opaque16(sr_memory *memory,
                                   const rdp_primitive_state *primitive,
                                   rdp_fragment_block *packet);

sr_result fragment_finish_opaque32(sr_memory *memory,
                                   const rdp_primitive_state *primitive,
                                   rdp_fragment_block *packet);

sr_result fragment_finish_passthrough16(sr_memory *memory,
                                        const rdp_primitive_state *primitive,
                                        rdp_fragment_block *packet);

sr_result fragment_finish_pixel_over_memory16(
                                   sr_memory *memory,
                                   const rdp_primitive_state *primitive,
                                   rdp_fragment_block *packet);

sr_result fragment_finish_fog_shade16(sr_memory *memory,
                                      const rdp_primitive_state *primitive,
                                      rdp_fragment_block *packet);

sr_result fragment_finish_fog_shade_over_memory16(
                                      sr_memory *memory,
                                      const rdp_primitive_state *primitive,
                                      rdp_fragment_block *packet);

sr_result fragment_finish_fog_shade_over_memory_alpha16(
                                      sr_memory *memory,
                                      const rdp_primitive_state *primitive,
                                      rdp_fragment_block *packet);

sr_result fragment_finish_fog_constant_over_memory16(
                                      sr_memory *memory,
                                      const rdp_primitive_state *primitive,
                                      rdp_fragment_block *packet);

#endif
