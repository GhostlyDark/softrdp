#ifndef FRAGMENT_FAST_H
#define FRAGMENT_FAST_H

#include "fragment.h"

rdp_fragment_finish_kind fragment_fast_compile(
                                      const rdp_primitive_state *primitive,
                                      const rdp_block_plan *plan);

/* Direct enum dispatch: one decision per packet, no function pointer and no
 * per-pixel abstraction. LTO can inline the selected calls as before. */
sr_result fragment_fast_finish_packet(sr_memory *memory,
                                      const rdp_primitive_state *primitive,
                                      rdp_fragment_block *packet);

/* Concrete operations remain visible for focused equivalence tests. Normal
 * pipeline code enters through fragment_fast_finish_packet only. */
sr_result fragment_finish_opaque16(sr_memory *, const rdp_primitive_state *, rdp_fragment_block *);
sr_result fragment_finish_opaque32(sr_memory *, const rdp_primitive_state *, rdp_fragment_block *);
sr_result fragment_finish_passthrough16(sr_memory *, const rdp_primitive_state *, rdp_fragment_block *);
sr_result fragment_finish_pixel_over_memory16(sr_memory *, const rdp_primitive_state *, rdp_fragment_block *);
sr_result fragment_finish_fog_shade16(sr_memory *, const rdp_primitive_state *, rdp_fragment_block *);
sr_result fragment_finish_fog_shade_over_memory16(sr_memory *, const rdp_primitive_state *, rdp_fragment_block *);
sr_result fragment_finish_fog_shade_over_memory_alpha16(sr_memory *, const rdp_primitive_state *, rdp_fragment_block *);
sr_result fragment_finish_fog_constant_over_memory16(sr_memory *, const rdp_primitive_state *, rdp_fragment_block *);

#endif
