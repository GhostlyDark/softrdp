#ifndef COMBINER_FAST_H
#define COMBINER_FAST_H

#include "combiner.h"

rdp_combiner_operation rdp_combiner_compile_operation(
                                   const rdp_combiner_program *program,
                                   bool two_cycle,
                                   rdp_color primitive_color,
                                   uint8_t environment_alpha);

/* Dispatches once per packet. Fast operations and the generic fallback share
 * this entry point, so adding an operation does not change pipeline.c. */
void rdp_combiner_evaluate_packet(const rdp_color_pipeline_state *state,
                                  rdp_fragment_block *packet);

#endif
