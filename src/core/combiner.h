#ifndef COMBINER_H
#define COMBINER_H

#include "rdp_state.h"



typedef struct rdp_combiner_inputs {
    rdp_color shade;
    rdp_color texel0;
    rdp_color texel1;
    rdp_color primitive;
    rdp_color environment;
    rdp_color key_center;
    rdp_color key_scale;
    uint16_t lod_fraction;
    uint8_t primitive_lod_fraction;
    uint16_t k4;
    uint16_t k5;
    uint16_t noise;
} rdp_combiner_inputs;

#define RDP_PACKET_LANES 16u

/* Texel rows carry eight lanes of tail padding. The two-cycle combiner reads
 * TEXEL1 one lane past its own pixel, so the vector load covering the last
 * chunk reaches index RDP_PACKET_LANES; the padding keeps that inside the row
 * instead of spilling into the next component. */
#define RDP_TEXEL_LANES (RDP_PACKET_LANES + 8u)

typedef struct rdp_fragment_block {
    uint32_t count;
    uint16_t active_mask;
    union {
        /* After the alpha stage: lanes accepted for colour/depth writes. */
        uint16_t accepted_mask;
        /* Before the alpha stage this storage is free. Span setup records all
         * lanes with geometric coverage 8 here so the execution hint changes
         * neither packet size nor any hot-array offset. */
        uint16_t setup_full_mask;
    };
    uint32_t x[RDP_PACKET_LANES];
    uint32_t y;
    uint32_t color_address[RDP_PACKET_LANES];
    /* Post-centroid depth, already reduced to the 19-bit domain the depth test
     * consumes. Snapping in span setup keeps the per-lane shift out of
     * scalar_depth_test and halves this array against a 16.16 accumulator. */
    int32_t depth_snapped[RDP_PACKET_LANES];
    /* Per lane: the depth test's `farther` result, which gates the coverage
     * blend. Set for every lane that did not run a depth compare. */
    uint16_t depth_farther_mask;
    int32_t s[RDP_PACKET_LANES];
    int32_t t[RDP_PACKET_LANES];
    int32_t w[RDP_PACKET_LANES];
    int32_t sample_s[RDP_PACKET_LANES];
    int32_t sample_t[RDP_PACKET_LANES];
    uint16_t shade[4][RDP_PACKET_LANES];
    uint16_t texel0[4][RDP_TEXEL_LANES];
    /* Same row length as texel0 so both share one store helper; only texel0 is
     * read past its own lane. */
    uint16_t texel1[4][RDP_TEXEL_LANES];
    uint16_t color[4][RDP_PACKET_LANES];
    uint16_t lod_fraction[RDP_PACKET_LANES];
    /* The raw per-pixel hash, filled once when anything needs it. The combiner
     * input, both dither modes and the dithered alpha-compare threshold all
     * derive from this one value and only differ in which bits they take. */
    uint16_t noise[RDP_PACKET_LANES];
    uint16_t alpha[RDP_PACKET_LANES];
    /* Clamped cycle-0 alpha, written only in two-cycle mode. Alpha compare
     * reads the first cycle's alpha, not the combiner's final one, so the two
     * cannot share a slot. Undefined in one-cycle mode, where the final alpha
     * is the value the hardware compares. */
    uint16_t compare_alpha[RDP_PACKET_LANES];
    uint8_t coverage[RDP_PACKET_LANES];
} rdp_fragment_block;

void rdp_combiner_decode(rdp_combiner_program *program, uint32_t w0, uint32_t w1);
void rdp_combiner_make_passthrough(rdp_combiner_program *program,
                                   rdp_combiner_source rgb,
                                   rdp_combiner_source alpha);
rdp_combiner_operation rdp_combiner_compile_operation(
                                   const rdp_combiner_program *program,
                                   bool two_cycle);
rdp_color rdp_combiner_evaluate(const rdp_combiner_program *program,
                                rdp_cycle_type cycle_type,
                                const rdp_combiner_inputs *inputs);
void rdp_combiner_evaluate_packet(const rdp_color_pipeline_state *state,
                                  rdp_fragment_block *packet);

#endif
