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

#endif
