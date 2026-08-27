/*
 * Copyright (c) 2026 PixelMechanic0
 * Licensed under the MIT License.
 *
 * Project: https://github.com/PixelMechanic0/softrdp
 */

#include "combiner.h"
#include "sr_scale.h"
#include "combiner_block.h"
#include <string.h>

static rdp_combiner_source decode_rgb_a(uint32_t code)
{
    static const uint8_t sources[8] = {
        RDP_COMBINER_COMBINED_RGB, RDP_COMBINER_TEXEL0_RGB,
        RDP_COMBINER_TEXEL1_RGB, RDP_COMBINER_PRIMITIVE_RGB,
        RDP_COMBINER_SHADE_RGB, RDP_COMBINER_ENVIRONMENT_RGB,
        RDP_COMBINER_ONE, RDP_COMBINER_NOISE
    };
    return code < 8u ? (rdp_combiner_source)sources[code] : RDP_COMBINER_ZERO;
}
static rdp_combiner_source decode_rgb_b(uint32_t code)
{
    static const uint8_t sources[8] = {
        RDP_COMBINER_COMBINED_RGB, RDP_COMBINER_TEXEL0_RGB,
        RDP_COMBINER_TEXEL1_RGB, RDP_COMBINER_PRIMITIVE_RGB,
        RDP_COMBINER_SHADE_RGB, RDP_COMBINER_ENVIRONMENT_RGB,
        RDP_COMBINER_KEY_CENTER, RDP_COMBINER_K4
    };
    return code < 8u ? (rdp_combiner_source)sources[code] : RDP_COMBINER_ZERO;
}

static rdp_combiner_source decode_rgb_c(uint32_t code)
{
    static const uint8_t sources[16] = {
        RDP_COMBINER_COMBINED_RGB, RDP_COMBINER_TEXEL0_RGB,
        RDP_COMBINER_TEXEL1_RGB, RDP_COMBINER_PRIMITIVE_RGB,
        RDP_COMBINER_SHADE_RGB, RDP_COMBINER_ENVIRONMENT_RGB,
        RDP_COMBINER_KEY_SCALE, RDP_COMBINER_COMBINED_ALPHA,
        RDP_COMBINER_TEXEL0_ALPHA, RDP_COMBINER_TEXEL1_ALPHA,
        RDP_COMBINER_PRIMITIVE_ALPHA, RDP_COMBINER_SHADE_ALPHA,
        RDP_COMBINER_ENVIRONMENT_ALPHA, RDP_COMBINER_LOD_FRACTION,
        RDP_COMBINER_PRIMITIVE_LOD_FRACTION, RDP_COMBINER_K5
    };
    return code < 16u ? (rdp_combiner_source)sources[code] : RDP_COMBINER_ZERO;
}

static rdp_combiner_source decode_rgb_d(uint32_t code)
{
    static const uint8_t sources[8] = {
        RDP_COMBINER_COMBINED_RGB, RDP_COMBINER_TEXEL0_RGB,
        RDP_COMBINER_TEXEL1_RGB, RDP_COMBINER_PRIMITIVE_RGB,
        RDP_COMBINER_SHADE_RGB, RDP_COMBINER_ENVIRONMENT_RGB,
        RDP_COMBINER_ONE, RDP_COMBINER_ZERO
    };
    return (rdp_combiner_source)sources[code & 7u];
}

static rdp_combiner_source decode_alpha_abd(uint32_t code)
{
    static const uint8_t sources[8] = {
        RDP_COMBINER_COMBINED_ALPHA, RDP_COMBINER_TEXEL0_ALPHA,
        RDP_COMBINER_TEXEL1_ALPHA, RDP_COMBINER_PRIMITIVE_ALPHA,
        RDP_COMBINER_SHADE_ALPHA, RDP_COMBINER_ENVIRONMENT_ALPHA,
        RDP_COMBINER_ONE, RDP_COMBINER_ZERO
    };
    return (rdp_combiner_source)sources[code & 7u];
}

static rdp_combiner_source decode_alpha_c(uint32_t code)
{
    static const uint8_t sources[8] = {
        RDP_COMBINER_LOD_FRACTION, RDP_COMBINER_TEXEL0_ALPHA,
        RDP_COMBINER_TEXEL1_ALPHA, RDP_COMBINER_PRIMITIVE_ALPHA,
        RDP_COMBINER_SHADE_ALPHA, RDP_COMBINER_ENVIRONMENT_ALPHA,
        RDP_COMBINER_PRIMITIVE_LOD_FRACTION, RDP_COMBINER_ZERO
    };
    return (rdp_combiner_source)sources[code & 7u];
}

static uint8_t source_mask(rdp_combiner_source source)
{
    switch (source) {
    case RDP_COMBINER_TEXEL0_RGB:
    case RDP_COMBINER_TEXEL0_ALPHA: return RDP_COMBINER_INPUT_TEXEL0;
    case RDP_COMBINER_TEXEL1_RGB:
    case RDP_COMBINER_TEXEL1_ALPHA: return RDP_COMBINER_INPUT_TEXEL1;
    case RDP_COMBINER_SHADE_RGB:
    case RDP_COMBINER_SHADE_ALPHA:  return RDP_COMBINER_INPUT_SHADE;
    case RDP_COMBINER_LOD_FRACTION: return RDP_COMBINER_INPUT_LOD_FRACTION;
    default:                        return 0u;
    }
}

static void finish_program(rdp_combiner_program *program)
{
    program->input_mask = 0u;
    for (uint32_t cycle = 0; cycle < 2u; cycle++) {
        const uint8_t *sources = (const uint8_t *)&program->cycle[cycle];
        for (uint32_t i = 0; i < sizeof(program->cycle[cycle]); i++) {
            program->input_mask |= source_mask((rdp_combiner_source)sources[i]);
        }
    }
}

void rdp_combiner_decode(rdp_combiner_program *program, uint32_t w0, uint32_t w1)
{
    if (!program) return;
    rdp_combiner_cycle *c0 = &program->cycle[0];
    rdp_combiner_cycle *c1 = &program->cycle[1];

    c0->rgb_a = decode_rgb_a((w0 >> 20) & 0xfu);
    c0->rgb_c = decode_rgb_c((w0 >> 15) & 0x1fu);
    c0->alpha_a = decode_alpha_abd((w0 >> 12) & 7u);
    c0->alpha_c = decode_alpha_c((w0 >> 9) & 7u);
    c1->rgb_a = decode_rgb_a((w0 >> 5) & 0xfu);
    c1->rgb_c = decode_rgb_c(w0 & 0x1fu);
    c0->rgb_b = decode_rgb_b((w1 >> 28) & 0xfu);
    c1->rgb_b = decode_rgb_b((w1 >> 24) & 0xfu);
    c1->alpha_a = decode_alpha_abd((w1 >> 21) & 7u);
    c1->alpha_c = decode_alpha_c((w1 >> 18) & 7u);
    c0->rgb_d = decode_rgb_d((w1 >> 15) & 7u);
    c0->alpha_b = decode_alpha_abd((w1 >> 12) & 7u);
    c0->alpha_d = decode_alpha_abd((w1 >> 9) & 7u);
    c1->rgb_d = decode_rgb_d((w1 >> 6) & 7u);
    c1->alpha_b = decode_alpha_abd((w1 >> 3) & 7u);
    c1->alpha_d = decode_alpha_abd(w1 & 7u);
    finish_program(program);
}

void rdp_combiner_make_passthrough(rdp_combiner_program *program,
                                   rdp_combiner_source rgb,
                                   rdp_combiner_source alpha)
{
    if (!program) return;
    memset(program, 0, sizeof(*program));
    /* Through the add input, not a multiply by ONE. The hardware C selector has
     * no ONE encoding, and 0x100 in the multiplier is -256 to the sign rule the
     * real combiner applies there; the add input reaches the same result with
     * an operand the hardware could actually produce. */
    for (uint32_t i = 0; i < 2u; i++) {
        program->cycle[i].rgb_d = (uint8_t)rgb;
        program->cycle[i].alpha_d = (uint8_t)alpha;
    }
    finish_program(program);
}

typedef struct combiner_value { int32_t r, g, b, a; } combiner_value;

static int32_t source_component(rdp_combiner_source source,
                                const rdp_combiner_inputs *in,
                                const combiner_value *combined,
                                uint32_t component)
{
    const rdp_color *color = NULL;
    switch (source) {
    case RDP_COMBINER_COMBINED_RGB:     return component == 0 ? combined->r : component == 1 ? combined->g : combined->b;
    case RDP_COMBINER_COMBINED_ALPHA:   return combined->a;
    case RDP_COMBINER_TEXEL0_RGB:       color = &in->texel0; break;
    case RDP_COMBINER_TEXEL0_ALPHA:     return in->texel0.a;
    case RDP_COMBINER_TEXEL1_RGB:       color = &in->texel1; break;
    case RDP_COMBINER_TEXEL1_ALPHA:     return in->texel1.a;
    case RDP_COMBINER_PRIMITIVE_RGB:    color = &in->primitive; break;
    case RDP_COMBINER_PRIMITIVE_ALPHA:  return in->primitive.a;
    case RDP_COMBINER_SHADE_RGB:        color = &in->shade; break;
    case RDP_COMBINER_SHADE_ALPHA:      return in->shade.a;
    case RDP_COMBINER_ENVIRONMENT_RGB:  color = &in->environment; break;
    case RDP_COMBINER_ENVIRONMENT_ALPHA:return in->environment.a;
    case RDP_COMBINER_KEY_CENTER:        color = &in->key_center; break;
    case RDP_COMBINER_KEY_SCALE:         color = &in->key_scale; break;
    case RDP_COMBINER_LOD_FRACTION:     return in->lod_fraction;
    case RDP_COMBINER_PRIMITIVE_LOD_FRACTION: return in->primitive_lod_fraction;
    case RDP_COMBINER_K4:               return in->k4;
    case RDP_COMBINER_K5:               return in->k5;
    case RDP_COMBINER_NOISE:            return in->noise;
    case RDP_COMBINER_ONE:              return 0x100;
    default:                            return 0;
    }
    return component == 0 ? color->r : component == 1 ? color->g : color->b;
}

static int32_t extend_9(int32_t value)
{
    value &= 0x1ff;
    return (value & 0x180) == 0x180 ? value | ~0x1ff : value;
}

/*
 * The multiplier is the one combiner input the hardware sign-extends as an
 * ordinary nine-bit number, so bit 8 alone is its sign. The other three take
 * the rule above, which only goes negative once the top two bits are both set.
 *
 * The difference decides whether a product overflows upwards or downwards. A
 * combined value above 255 fed back as the multiplier is negative here and
 * positive under the other rule, and the clamp turns the first into black and
 * the second into white - so getting this wrong replaces a darkening pass with
 * a saturating bright one.
 */
static int32_t extend_multiplier_9(int32_t value)
{
    value &= 0x1ff;
    return (value ^ 0x100) - 0x100;
}

static int32_t rgb_equation(int32_t a, int32_t b, int32_t c, int32_t d)
{
    return ((extend_9(a) - extend_9(b)) * extend_multiplier_9(c) +
            extend_9(d) * 256 + 0x80) & 0x1ffff;
}

static int32_t alpha_equation(int32_t a, int32_t b, int32_t c, int32_t d)
{
    return (((extend_9(a) - extend_9(b)) * extend_multiplier_9(c) +
             extend_9(d) * 256 + 0x80) >> 8) & 0x1ff;
}

static uint8_t clamp_9(int32_t value)
{
    value &= 0x1ff;
    switch ((value >> 7) & 3) {
    case 0: case 1: return (uint8_t)(value & 0xff);
    case 2:         return 0xffu;
    default:        return 0u;
    }
}

static void evaluate_cycle(const rdp_combiner_cycle *cycle,
                           const rdp_combiner_inputs *inputs,
                           combiner_value *combined)
{
    combiner_value next;
    for (uint32_t component = 0; component < 3u; component++) {
        const int32_t raw = rgb_equation(source_component((rdp_combiner_source)cycle->rgb_a, inputs, combined, component),
                                         source_component((rdp_combiner_source)cycle->rgb_b, inputs, combined, component),
                                         source_component((rdp_combiner_source)cycle->rgb_c, inputs, combined, component),
                                         source_component((rdp_combiner_source)cycle->rgb_d, inputs, combined, component));
        if (component == 0) next.r = (raw >> 8) & 0x1ff;
        else if (component == 1) next.g = (raw >> 8) & 0x1ff;
        else next.b = (raw >> 8) & 0x1ff;
    }
    next.a = alpha_equation(source_component((rdp_combiner_source)cycle->alpha_a, inputs, combined, 3u),
                            source_component((rdp_combiner_source)cycle->alpha_b, inputs, combined, 3u),
                            source_component((rdp_combiner_source)cycle->alpha_c, inputs, combined, 3u),
                            source_component((rdp_combiner_source)cycle->alpha_d, inputs, combined, 3u));
    *combined = next;
}

rdp_color rdp_combiner_evaluate(const rdp_combiner_program *program,
                                rdp_cycle_type cycle_type,
                                const rdp_combiner_inputs *inputs)
{
    if (!program || !inputs) return (rdp_color){0, 0, 0, 0};
    combiner_value combined = {0, 0, 0, 0};
    if (cycle_type == RDP_CYCLE_2) evaluate_cycle(&program->cycle[0], inputs, &combined);
    evaluate_cycle(&program->cycle[1], inputs, &combined);
    return (rdp_color){ clamp_9(combined.r), clamp_9(combined.g), clamp_9(combined.b), clamp_9(combined.a) };
}

static inline combiner_block block_extend_multiplier_9(combiner_block value)
{
    const combiner_block v = combiner_block_and(value, combiner_block_splat(0x1ff));
    return combiner_block_sub(combiner_block_xor(v, combiner_block_splat(0x100)), combiner_block_splat(0x100));
}

static inline combiner_block block_extend_9(combiner_block value)
{
    const combiner_block v = combiner_block_and(value, combiner_block_splat(0x1ff));
    const combiner_block test = combiner_block_and(v, combiner_block_splat(0x180));
    const combiner_block negative =
        combiner_block_equal(test, combiner_block_splat(0x180));
    const combiner_block extended = combiner_block_or(v, combiner_block_splat((int32_t)0xfffffe00u));
    return combiner_block_select(negative, extended, v);
}

static inline combiner_block block_clamp_9(combiner_block value)
{
    const combiner_block v = combiner_block_and(value, combiner_block_splat(0x1ff));
    const combiner_block selector =
        combiner_block_and(combiner_block_shift_right_logical(v, 7u), combiner_block_splat(3));
    const combiner_block is_2 = combiner_block_equal(selector, combiner_block_splat(2));
    const combiner_block is_3 = combiner_block_equal(selector, combiner_block_splat(3));
    const combiner_block low = combiner_block_and(v, combiner_block_splat(0xff));
    const combiner_block saturated =
        combiner_block_select(is_2, combiner_block_splat(0xff), low);
    return combiner_block_select(is_3, combiner_block_splat(0), saturated);
}

static inline combiner_block block_load_source(
                                     rdp_combiner_source source,
                                     const rdp_fragment_block *packet,
                                     const combiner_block combined[4],
                                     const rdp_color_pipeline_state *state,
                                     uint32_t component, uint32_t offset,
                                     bool second_cycle)
{
    switch (source) {
    case RDP_COMBINER_COMBINED_RGB: return combined[component];
    case RDP_COMBINER_COMBINED_ALPHA: return combined[3];
    case RDP_COMBINER_TEXEL0_RGB: return combiner_block_load_u16(second_cycle ? &packet->texel1[component][offset] : &packet->texel0[component][offset]);
    case RDP_COMBINER_TEXEL0_ALPHA: return combiner_block_load_u16(second_cycle ? &packet->texel1[3][offset] : &packet->texel0[3][offset]);
    case RDP_COMBINER_TEXEL1_RGB: return combiner_block_load_u16(second_cycle ? &packet->texel0[component][offset + state->next_texel] : &packet->texel1[component][offset]);
    case RDP_COMBINER_TEXEL1_ALPHA: return combiner_block_load_u16(second_cycle ? &packet->texel0[3][offset + state->next_texel] : &packet->texel1[3][offset]);
    case RDP_COMBINER_SHADE_RGB: return combiner_block_load_u16(&packet->shade[component][offset]);
    case RDP_COMBINER_SHADE_ALPHA: return combiner_block_load_u16(&packet->shade[3][offset]);
    case RDP_COMBINER_PRIMITIVE_RGB: return combiner_block_splat(component == 0u ? state->primitive_color.r : component == 1u ? state->primitive_color.g : state->primitive_color.b);
    case RDP_COMBINER_PRIMITIVE_ALPHA: return combiner_block_splat(state->primitive_color.a);
    case RDP_COMBINER_ENVIRONMENT_RGB: return combiner_block_splat(component == 0u ? state->environment_color.r : component == 1u ? state->environment_color.g : state->environment_color.b);
    case RDP_COMBINER_ENVIRONMENT_ALPHA: return combiner_block_splat(state->environment_color.a);
    case RDP_COMBINER_KEY_CENTER: return combiner_block_splat(component == 0u ? state->key_center.r : component == 1u ? state->key_center.g : state->key_center.b);
    case RDP_COMBINER_KEY_SCALE: return combiner_block_splat(component == 0u ? state->key_scale.r : component == 1u ? state->key_scale.g : state->key_scale.b);
    case RDP_COMBINER_LOD_FRACTION: return combiner_block_load_u16(&packet->lod_fraction[offset]);
    case RDP_COMBINER_PRIMITIVE_LOD_FRACTION: return combiner_block_splat(state->primitive_lod_fraction);
    case RDP_COMBINER_K4: return combiner_block_splat(state->convert_k4);
    case RDP_COMBINER_K5: return combiner_block_splat(state->convert_k5);
    case RDP_COMBINER_NOISE: {
        combiner_block result;
        for (uint32_t lane = 0u; lane < COMBINER_BLOCK_LANES; lane++)
            result.lane[lane] =
                ((packet->noise[offset + lane] & 7u) << 6) | 0x20u;
        return result;
    }
    case RDP_COMBINER_ONE: return combiner_block_splat(0x100);
    default: return combiner_block_splat(0);
    }
}

static inline void block_evaluate_cycle(const rdp_combiner_cycle *cycle,
                                        const rdp_color_pipeline_state *state,
                                        const rdp_fragment_block *packet,
                                        combiner_block combined[4],
                                        uint32_t offset, bool second_cycle)
{
    const combiner_block previous[4] = {
        combined[0], combined[1], combined[2], combined[3]
    };

    for (uint32_t component = 0u; component < 4u; component++) {
        const bool alpha = component == 3u;
        combiner_block a = block_load_source(
            (rdp_combiner_source)(alpha ? cycle->alpha_a : cycle->rgb_a),
            packet, previous, state, component, offset, second_cycle);
        combiner_block b = block_load_source(
            (rdp_combiner_source)(alpha ? cycle->alpha_b : cycle->rgb_b),
            packet, previous, state, component, offset, second_cycle);
        combiner_block c = block_load_source(
            (rdp_combiner_source)(alpha ? cycle->alpha_c : cycle->rgb_c),
            packet, previous, state, component, offset, second_cycle);
        combiner_block d = block_load_source(
            (rdp_combiner_source)(alpha ? cycle->alpha_d : cycle->rgb_d),
            packet, previous, state, component, offset, second_cycle);

        a = block_extend_9(a);
        b = block_extend_9(b);
        c = block_extend_multiplier_9(c);
        d = block_extend_9(d);
        combiner_block sum = combiner_block_add(
            combiner_block_add(combiner_block_mul(combiner_block_sub(a, b), c), combiner_block_shift_left(d, 8u)),
            combiner_block_splat(0x80));
        combined[component] =
            combiner_block_and(combiner_block_shift_right(sum, 8u), combiner_block_splat(0x1ff));
    }
}
void rdp_combiner_evaluate_packet_generic(const rdp_color_pipeline_state *state,
                                  rdp_fragment_block *packet)
{
    if (!state || !packet) return;
    
    uint32_t count = packet->count;

    uint32_t chunks = count >> 3;
    const uint32_t remainder = count & 7u;
    if (remainder >= 4u) {
        const uint32_t padded_end = (chunks + 1u) << 3;
        for (uint32_t lane = count; lane < padded_end; lane++) {
            for (uint32_t component = 0; component < 4u; component++) {
                packet->shade[component][lane] = 0u;
                packet->texel0[component][lane] = 0u;
                packet->texel1[component][lane] = 0u;
            }
            packet->lod_fraction[lane] = 0u;
            packet->noise[lane] = 0u;
        }
        chunks++;
    }

    /*
     * The cycle-1 TEXEL1 read reaches one lane past its own pixel, so lane
     * `count` has to hold something defined. The successor of the packet's last
     * pixel belongs to the next packet and is not sampled here; repeating the
     * last lane leaves that single pixel on the same-pixel value it already had
     * rather than introducing a new error, and costs one copy per packet
     * instead of an extra texture fetch. Correcting it needs the successor
     * sampled -- see the note in pipeline.c.
     */
    if (state->next_texel && count) {
        /* The shifted vector load covering the last chunk reaches this index. */
        const uint32_t highest = chunks << 3;
        for (uint32_t component = 0; component < 4u; component++) {
            packet->texel0[component][count] = packet->texel0[component][count - 1u];
            for (uint32_t lane = count + 1u; lane <= highest; lane++)
                packet->texel0[component][lane] = 0u;
        }
    }

    for (uint32_t chunk = 0; chunk < chunks; chunk++) {
        const uint32_t offset = chunk << 3;
        combiner_block combined[4] = {{0}};
        
        if (state->two_cycle) {
            block_evaluate_cycle(&state->program.cycle[0], state, packet,
                                 combined, offset, false);
            /* Alpha compare consumes the first cycle's alpha. Cycle 1 overwrites
             * the running value, so it has to be clamped and kept here. */
            const combiner_block compare_alpha = block_clamp_9(combined[3]);
            for (uint32_t lane = 0u; lane < COMBINER_BLOCK_LANES; lane++)
                packet->compare_alpha[offset + lane] =
                    (uint16_t)compare_alpha.lane[lane];
        }

        block_evaluate_cycle(&state->program.cycle[1], state, packet,
                             combined, offset, state->two_cycle);

        for (uint32_t component = 0; component < 4u; component++) {
            const combiner_block output = block_clamp_9(combined[component]);
            for (uint32_t lane = 0u; lane < COMBINER_BLOCK_LANES; lane++)
                packet->color[component][offset + lane] =
                    (uint16_t)output.lane[lane];
        }
    }

    /* A scalar tail avoids reading uninitialized lanes and lets callers build
     * only the live packet data instead of clearing the complete packet. */
    for (uint32_t lane = chunks << 3; lane < count; lane++) {
        rdp_combiner_inputs inputs = {
            .shade = { (uint8_t)packet->shade[0][lane], (uint8_t)packet->shade[1][lane],
                       (uint8_t)packet->shade[2][lane], (uint8_t)packet->shade[3][lane] },
            .texel0 = { (uint8_t)packet->texel0[0][lane], (uint8_t)packet->texel0[1][lane],
                        (uint8_t)packet->texel0[2][lane], (uint8_t)packet->texel0[3][lane] },
            .texel1 = { (uint8_t)packet->texel1[0][lane], (uint8_t)packet->texel1[1][lane],
                        (uint8_t)packet->texel1[2][lane], (uint8_t)packet->texel1[3][lane] },
            .primitive = state->primitive_color,
            .environment = state->environment_color,
            /* Every state-derived input the SIMD path reads straight out of
             * `state` has to be listed here too: this initialiser zero-fills
             * whatever it omits, so a missing one is silently zero on the tail
             * lanes alone - the last few pixels of a span, which reads as short
             * dashes rather than an obviously wrong image. */
            .key_center = state->key_center,
            .key_scale = state->key_scale,
            .lod_fraction = packet->lod_fraction[lane],
            .primitive_lod_fraction = state->primitive_lod_fraction,
            .k4 = (uint16_t)state->convert_k4,
            .k5 = (uint16_t)state->convert_k5,
            .noise = (uint16_t)(((uint32_t)(packet->noise[lane] & 7u) << 6) | 0x20u)
        };
        combiner_value combined_value = {0, 0, 0, 0};
        if (state->two_cycle) {
            evaluate_cycle(&state->program.cycle[0], &inputs, &combined_value);
            packet->compare_alpha[lane] = clamp_9(combined_value.a);
            inputs.texel0 = (rdp_color){
                (uint8_t)packet->texel1[0][lane], (uint8_t)packet->texel1[1][lane],
                (uint8_t)packet->texel1[2][lane], (uint8_t)packet->texel1[3][lane] };
            const uint32_t next = lane + state->next_texel;
            inputs.texel1 = (rdp_color){
                (uint8_t)packet->texel0[0][next], (uint8_t)packet->texel0[1][next],
                (uint8_t)packet->texel0[2][next], (uint8_t)packet->texel0[3][next] };
        }
        evaluate_cycle(&state->program.cycle[1], &inputs, &combined_value);
        const rdp_color output = { clamp_9(combined_value.r), clamp_9(combined_value.g),
                                   clamp_9(combined_value.b), clamp_9(combined_value.a) };
        packet->color[0][lane] = output.r;
        packet->color[1][lane] = output.g;
        packet->color[2][lane] = output.b;
        packet->color[3][lane] = output.a;
    }
}
