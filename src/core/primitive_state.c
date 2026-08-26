#include "pipeline.h"

#include "tmem.h"

#include <stddef.h>
#include <string.h>

static uint8_t pipeline_combiner_cycle_mask(const rdp_combiner_cycle *cycle)
{
    uint8_t mask = 0u;
    const uint8_t *sources = (const uint8_t *)cycle;
    for (uint32_t i = 0; i < sizeof(*cycle); i++) {
        switch ((rdp_combiner_source)sources[i]) {
        case RDP_COMBINER_TEXEL0_RGB:
        case RDP_COMBINER_TEXEL0_ALPHA: mask |= RDP_COMBINER_INPUT_TEXEL0; break;
        case RDP_COMBINER_TEXEL1_RGB:
        case RDP_COMBINER_TEXEL1_ALPHA: mask |= RDP_COMBINER_INPUT_TEXEL1; break;
        case RDP_COMBINER_SHADE_RGB:
        case RDP_COMBINER_SHADE_ALPHA: mask |= RDP_COMBINER_INPUT_SHADE; break;
        case RDP_COMBINER_LOD_FRACTION: mask |= RDP_COMBINER_INPUT_LOD_FRACTION; break;
        case RDP_COMBINER_NOISE: mask |= RDP_COMBINER_INPUT_NOISE; break;
        default: break;
        }
    }
    return mask;
}

static uint16_t compile_depth_delta(const rdp_depth_state *depth,
                                    const raster_decoded_triangle *triangle)
{
    uint32_t value;
    if (depth->source_primitive) {
        value = depth->primitive_delta_z;
    } else {
        /* Deliberately the hardware derivatives, not the per-raster-step ones
         * the interpolation uses. This value is the RDP's depth-comparison
         * tolerance and is stored in the frame buffer, so scaling it changes
         * how coplanar surfaces and decals resolve - for sample 0 as well,
         * which is supposed to reproduce the hardware-resolution result.
         * Measured on a real frame: scaling it doubles the deviation from the
         * scale-1 image (5.75% of pixels against 2.92%). */
        const uint32_t dx = (uint32_t)triangle->depth.dzdx >> 16;
        const uint32_t dy = (uint32_t)triangle->depth.dzdy >> 16;
        const uint32_t abs_dx = (dx & 0x8000u) ? (~dx & 0x7fffu) : dx;
        const uint32_t abs_dy = (dy & 0x8000u) ? (~dy & 0x7fffu) : dy;
        value = (abs_dx + abs_dy) & 0xffffu;
        if (value & 0xc000u) return 0x8000u;
        if (value == 0u) return 1u;
        if (value == 1u) return 3u;
        value <<= 1u;
    }
    if (value == 0u) return 0u;
    uint32_t normalized = 1u;
    while (value >>= 1u) normalized <<= 1u;
    return (uint16_t)normalized;
}

/* Both fields the depth stage needs, so the exponent's loop runs once per
 * primitive instead of once per depth-tested pixel. */
static void compile_depth_delta_state(rdp_depth_state *depth,
                                      const raster_decoded_triangle *triangle)
{
    const uint16_t value = compile_depth_delta(depth, triangle);
    depth->pixel_delta = value;
    uint32_t exponent = 0u;
    for (uint32_t bits = value; bits >>= 1u;) exponent++;
    depth->delta_exponent = (uint8_t)exponent;
}

void pipeline_resolve_tile_bounds(const rdp_state *state,
                                  const tmem_state *tmem,
                                  uint32_t tile_index,
                                  rdp_tile_bounds *bounds)
{
    if (!bounds) {
        return;
    }
    if (!state || !tmem || tile_index >= 8) {
        memset(bounds, 0, sizeof(*bounds));
        return;
    }

    const rdp_tile *tile = &state->tiles[tile_index];
    bounds->sl = tmem->tile_sl[tile_index];
    bounds->tl = tmem->tile_tl[tile_index];
    bounds->sh = tmem->tile_sh[tile_index];
    bounds->th = tmem->tile_th[tile_index];
    if (tile->sh != tile->sl || tile->th != tile->tl) {
        bounds->sl = 0u;
        bounds->tl = 0u;
        bounds->sh = ((tile->sh >> 2) - (tile->sl >> 2)) & 0x3ffu;
        bounds->th = ((tile->th >> 2) - (tile->tl >> 2)) & 0x3ffu;
    }
}

void pipeline_compile_framebuffer(rdp_framebuffer_state *framebuffer,
                                  const rdp_state *registers)
{
    if (!framebuffer || !registers) {
        return;
    }

    framebuffer->color_image = registers->color_image;
    framebuffer->fill_color = registers->fill_color;
    framebuffer->bytes_per_pixel = registers->color_image.size == RDP_SIZE_32BPP ? 4u :
                                   registers->color_image.size == RDP_SIZE_16BPP ? 2u : 1u;
    framebuffer->color_image.address &= ~(uint32_t)(framebuffer->bytes_per_pixel - 1u);
}

static void pipeline_compile_texture(rdp_texture_sample_state *texture,
                                     const rdp_state *registers,
                                     const tmem_state *tmem,
                                     uint32_t tile_index,
                                     bool second_cycle)
{
    memset(texture, 0, sizeof(*texture));
    texture->tile_index = (uint8_t)(tile_index & 7u);
    texture->tile = registers->tiles[texture->tile_index];
    texture->perspective = registers->other_modes.perspective;
    texture->tlut_enable = registers->other_modes.tlut_enable;
    texture->tlut_ia = registers->other_modes.tlut_ia;
    /* TLUT lookup is a texture-unit property, not a rectangle special case.
     * CI16/IA16-style encodings use the upper fetched byte as their index. */
    texture->tlut_wide_index = texture->tlut_enable &&
                               texture->tile.size == RDP_SIZE_16BPP;
    texture->bilerp = second_cycle ? registers->other_modes.bilerp1
                                   : registers->other_modes.bilerp0;
    texture->sample_quad = registers->other_modes.sample_quad;
    texture->mid_texel = registers->other_modes.mid_texel;
    texture->convert_one = second_cycle && registers->other_modes.convert_one;
    texture->convert_enable = texture->tile.format != RDP_FORMAT_YUV &&
        !texture->bilerp && !texture->convert_one &&
        registers->other_modes.cycle_type != RDP_CYCLE_COPY;
    texture->convert_k0_tf = registers->convert_k0_tf;
    texture->convert_k1_tf = registers->convert_k1_tf;
    texture->convert_k2_tf = registers->convert_k2_tf;
    texture->convert_k3_tf = registers->convert_k3_tf;
    pipeline_resolve_tile_bounds(registers, tmem, texture->tile_index, &texture->bounds);
    uint32_t texture_width;
    uint32_t texture_height;
    uint32_t texture_stride;
    if (tmem_tile_sample_layout(tmem, texture, &texture_width,
                                &texture_height, &texture_stride)) {
        /* A masked axis addresses the mask period directly in TMEM. Tile
         * bounds and recorded load footprints are clamp metadata, not a hard
         * limit for wrapped/reinterpreted render tiles. */
        if (!texture->tile.clamp_s && texture->tile.mask_s) {
            const uint32_t period = 1u << texture->tile.mask_s;
            if (texture_width < period) texture_width = period;
        }
        if (!texture->tile.clamp_t && texture->tile.mask_t) {
            const uint32_t period = 1u << texture->tile.mask_t;
            if (texture_height < period) texture_height = period;
        }
        texture->width = (uint16_t)texture_width;
        texture->height = (uint16_t)texture_height;
        texture->stride = (uint16_t)texture_stride;
    }
    if (texture->tile.format == RDP_FORMAT_RGBA &&
        texture->tile.size == RDP_SIZE_16BPP && !texture->tlut_enable) {
        texture->sampler_class = texture->bilerp && texture->sample_quad
            ? RDP_SAMPLER_RGBA16_BILERP : RDP_SAMPLER_RGBA16_POINT;
    } else if (texture->bilerp && texture->sample_quad &&
               texture->tile.format == RDP_FORMAT_I && texture->tile.size == RDP_SIZE_4BPP) {
        texture->sampler_class = RDP_SAMPLER_I4_BILERP;
    } else if (texture->bilerp && texture->sample_quad &&
               texture->tile.format != RDP_FORMAT_YUV &&
               texture->tile.size == RDP_SIZE_8BPP &&
               texture->tlut_enable) {
        texture->sampler_class = RDP_SAMPLER_CI8_TLUT_BILERP;
    } else if (texture->bilerp && texture->sample_quad &&
               texture->tile.format == RDP_FORMAT_I && texture->tile.size == RDP_SIZE_8BPP) {
        texture->sampler_class = RDP_SAMPLER_I8_BILERP;
    } else if (texture->bilerp && texture->sample_quad &&
               texture->tile.format == RDP_FORMAT_IA && texture->tile.size == RDP_SIZE_8BPP) {
        texture->sampler_class = RDP_SAMPLER_IA8_BILERP;
    }
}

static void pipeline_compile_common(rdp_primitive_state *primitive,
                                    const rdp_state *registers,
                                    const tmem_state *tmem,
                                    uint32_t tile_index)
{
    memset(primitive, 0, offsetof(rdp_primitive_state, lod_textures));
#if SOFTRDP_FRAGMENT_PROFILE
    primitive->fragment_profile_worker = registers->worker_offset;
#endif
    pipeline_compile_framebuffer(&primitive->framebuffer, registers);
    pipeline_compile_texture(&primitive->texture, registers, tmem, tile_index, false);
    primitive->lod_base_tile = primitive->texture.tile_index;
    primitive->lod_min_level = registers->primitive_min_lod & 0x1fu;
    primitive->texture_lod = registers->other_modes.texture_lod;
    primitive->sharpen_lod = registers->other_modes.sharpen_lod;
    primitive->detail_lod = registers->other_modes.detail_lod;
    primitive->fragment.depth.image_address = registers->depth_image_address;
    primitive->fragment.depth.primitive_depth = registers->primitive_depth;
    primitive->fragment.depth.primitive_delta_z = registers->primitive_delta_z;
    primitive->fragment.depth.mode = registers->other_modes.z_mode;
    primitive->fragment.depth.compare = registers->other_modes.z_compare;
    primitive->fragment.depth.update = registers->other_modes.z_update;
    primitive->fragment.depth.source_primitive = registers->other_modes.z_source_primitive;
    primitive->color.program = registers->combiner;
    primitive->color.primitive_color = registers->primitive_color;
    primitive->color.environment_color = registers->environment_color;
    primitive->color.key_center = registers->key_center;
    primitive->color.key_scale = registers->key_scale;
    primitive->color.cycle_type = registers->other_modes.cycle_type;
    primitive->color.two_cycle = registers->other_modes.cycle_type == RDP_CYCLE_2;
    primitive->color.operation = rdp_combiner_compile_operation(
        &primitive->color.program, primitive->color.two_cycle);
    primitive->color.primitive_lod_fraction = registers->primitive_lod_fraction;
    const uint8_t cycle1_inputs =
        pipeline_combiner_cycle_mask(&registers->combiner.cycle[1]);
    const uint8_t cycle0_inputs = primitive->color.two_cycle
        ? pipeline_combiner_cycle_mask(&registers->combiner.cycle[0]) : 0u;
    const uint8_t active_combiner_inputs = cycle0_inputs | cycle1_inputs;
    /* Match ParallelRDP's two-cycle model: cycle 1 promotes the physical
     * tile-1 sample to TEXEL0 and aliases TEXEL1 back to physical TEXEL0. */
    primitive->color.needs_texel0 = primitive->color.two_cycle
        ? ((cycle0_inputs & RDP_COMBINER_INPUT_TEXEL0) != 0u ||
           (cycle1_inputs & RDP_COMBINER_INPUT_TEXEL1) != 0u)
        : (cycle1_inputs & RDP_COMBINER_INPUT_TEXEL0) != 0u;
    primitive->color.needs_texel1 = primitive->color.two_cycle
        ? ((cycle0_inputs & RDP_COMBINER_INPUT_TEXEL1) != 0u ||
           (cycle1_inputs & RDP_COMBINER_INPUT_TEXEL0) != 0u)
        : (cycle1_inputs & RDP_COMBINER_INPUT_TEXEL1) != 0u;
    /*
     * Cycle 1 of the two-cycle combiner does not read TEXEL1 from this pixel.
     * The hardware pipeline shifts the texel registers before evaluating it:
     * TEXEL0 takes the physical tile-1 sample of this pixel (modelled above)
     * and TEXEL1 takes the physical tile-0 sample of the NEXT pixel. Because
     * the packet stores texels pixel-minor, "next pixel" is one lane along and
     * costs the same unaligned load, so this only needs a flag to select the
     * index. It is deliberately not set for one-cycle mode, where the same
     * shift exists but is a serial recurrence rather than a lane offset.
     */
    primitive->color.next_texel = primitive->color.two_cycle &&
        (cycle1_inputs & RDP_COMBINER_INPUT_TEXEL1) != 0u;
    primitive->color.needs_shade = (active_combiner_inputs & RDP_COMBINER_INPUT_SHADE) != 0;
    primitive->color.needs_lod_fraction =
        (active_combiner_inputs & RDP_COMBINER_INPUT_LOD_FRACTION) != 0;
    primitive->texture_cycle1 = primitive->texture;
    if (primitive->color.two_cycle && primitive->color.needs_texel1)
        pipeline_compile_texture(&primitive->texture_cycle1, registers, tmem,
                                 (tile_index + 1u) & 7u, true);
    primitive->color.convert_k4 = registers->convert_k4;
    primitive->color.convert_k5 = registers->convert_k5;
    primitive->color.primitive_counter = registers->primitive_counter;
    primitive->fragment.blend.program = registers->blender;
    primitive->fragment.blend.fog_color = registers->fog_color;
    primitive->fragment.blend.blend_color = registers->blend_color;
    primitive->fragment.blend.cycle_type = registers->other_modes.cycle_type;
    primitive->fragment.blend.force_blend = registers->other_modes.force_blend;
    primitive->fragment.blend.image_read = registers->other_modes.image_read;
    primitive->fragment.blend.alpha_compare = registers->other_modes.alpha_compare;
    primitive->fragment.blend.alpha_compare_dither = registers->other_modes.alpha_compare_dither;
    primitive->fragment.blend.cycle_count = registers->other_modes.cycle_type == RDP_CYCLE_2 ? 2u : 1u;
    primitive->fragment.blend.final_cycle = registers->other_modes.cycle_type == RDP_CYCLE_2 ? 1u : 0u;
    primitive->fragment.blend.input_mask = registers->blender.input_mask[0];
    if (primitive->fragment.blend.cycle_count == 2u)
        primitive->fragment.blend.input_mask |= registers->blender.input_mask[1];
    primitive->fragment.alpha_cvg_select = registers->other_modes.alpha_cvg_select;
    primitive->fragment.cvg_times_alpha = registers->other_modes.cvg_times_alpha;
    primitive->fragment.antialias = registers->other_modes.antialias;
    primitive->fragment.color_on_cvg = registers->other_modes.color_on_cvg;
    primitive->fragment.coverage_dest = registers->other_modes.coverage_dest;
    primitive->fragment.rgb_dither = registers->other_modes.rgb_dither;
    primitive->fragment.alpha_dither = registers->other_modes.alpha_dither;
    /* Dither mode 2 is the noise mode for both channels, and a dithered alpha
     * compare draws its threshold from the same hash. Any of them makes the
     * packet stage fill it; none of them leaves the field untouched. */
    primitive->color.needs_noise =
        (active_combiner_inputs & RDP_COMBINER_INPUT_NOISE) != 0u ||
        registers->other_modes.rgb_dither == 2u ||
        registers->other_modes.alpha_dither == 2u ||
        (registers->other_modes.alpha_compare &&
         registers->other_modes.alpha_compare_dither);
    primitive->tmem = tmem;
}

static rdp_fragment_finish_kind compile_fragment_finish(
                                      const rdp_primitive_state *primitive,
                                      const rdp_block_plan *plan)
{
    const rdp_blend_state *blend = &primitive->fragment.blend;
    const rdp_blender_cycle *final =
        &blend->program.cycle[blend->final_cycle];
    const rdp_blender_op operation =
        (rdp_blender_op)blend->program.operation[blend->final_cycle];

    /* A constant-fog first cycle followed by forced framebuffer blending. The
     * noise alpha mode is fused because it is the only per-pixel alpha work in
     * this otherwise fixed operation chain. */
    if (plan->framebuffer == RDP_BLOCK_FRAMEBUFFER_16 &&
        blend->cycle_count == 2u &&
        blend->program.operation[0] == RDP_BLEND_OP_FOG_CONSTANT_ALPHA &&
        blend->program.operation[1] == RDP_BLEND_OP_PIXEL_OVER_MEMORY &&
        blend->force_blend && blend->image_read && !blend->alpha_compare &&
        !primitive->fragment.antialias &&
        !primitive->fragment.cvg_times_alpha &&
        !primitive->fragment.alpha_cvg_select &&
        !primitive->fragment.color_on_cvg &&
        (primitive->fragment.coverage_dest & 3u) == 2u &&
        primitive->fragment.alpha_dither == 2u &&
        !(plan->stages & RDP_BLOCK_STAGE_DEPTH_LATE))
        return RDP_FRAGMENT_FINISH_FOG_CONSTANT_OVER_MEMORY16;

    /* This edge path always fogs in cycle 0, then conditionally blends that
     * result over memory according to antialias coverage. Both equations are
     * semantic blender operations; the remaining predicates describe the
     * coverage plumbing fused by the finisher. */
    if (plan->framebuffer == RDP_BLOCK_FRAMEBUFFER_16 &&
        blend->cycle_count == 2u &&
        blend->program.operation[0] == RDP_BLEND_OP_FOG_SHADE_ALPHA &&
        blend->program.operation[1] == RDP_BLEND_OP_PIXEL_OVER_MEMORY &&
        !blend->force_blend && blend->image_read && !blend->alpha_compare &&
        primitive->fragment.antialias &&
        !primitive->fragment.cvg_times_alpha &&
        primitive->fragment.alpha_cvg_select &&
        !primitive->fragment.color_on_cvg &&
        (primitive->fragment.coverage_dest & 3u) == 0u &&
        !(plan->stages & RDP_BLOCK_STAGE_DEPTH_LATE))
        return RDP_FRAGMENT_FINISH_FOG_SHADE_OVER_MEMORY16;

    /* The same coverage-controlled fog chain with memory alpha as the final
     * B factor. This is a distinct semantic equation rather than a raw tuple
     * specialization, so other planners can reuse it independently. */
    if (plan->framebuffer == RDP_BLOCK_FRAMEBUFFER_16 &&
        blend->cycle_count == 2u &&
        blend->program.operation[0] == RDP_BLEND_OP_FOG_SHADE_ALPHA &&
        blend->program.operation[1] == RDP_BLEND_OP_PIXEL_MEMORY_ALPHA &&
        !blend->force_blend && blend->image_read && !blend->alpha_compare &&
        primitive->fragment.antialias &&
        !primitive->fragment.cvg_times_alpha &&
        primitive->fragment.alpha_cvg_select &&
        !primitive->fragment.color_on_cvg &&
        (primitive->fragment.coverage_dest & 3u) == 0u &&
        !(plan->stages & RDP_BLOCK_STAGE_DEPTH_LATE))
        return RDP_FRAGMENT_FINISH_FOG_SHADE_OVER_MEMORY_ALPHA16;

    /* The same fog-shade operation appears either as a forced one-cycle blend
     * or as cycle 0 followed by an unconditionally bypassed final cycle. Both
     * reduce to the same semantic lane operation and can share one finisher.
     * ALPHA_CVG_SELECT is harmless: neither the fog factor nor forced-full
     * output coverage consumes the selected alpha. */
    const bool fog_shade_one_cycle = blend->cycle_count == 1u &&
        blend->force_blend && operation == RDP_BLEND_OP_FOG_SHADE_ALPHA;
    const bool fog_shade_two_cycle = blend->cycle_count == 2u &&
        !blend->force_blend &&
        blend->program.operation[0] == RDP_BLEND_OP_FOG_SHADE_ALPHA &&
        blend->program.cycle[1].color_a == 0u;
    if (plan->framebuffer == RDP_BLOCK_FRAMEBUFFER_16 &&
        (fog_shade_one_cycle || fog_shade_two_cycle) &&
        !blend->alpha_compare &&
        !primitive->fragment.antialias &&
        !primitive->fragment.cvg_times_alpha &&
        !primitive->fragment.color_on_cvg && !blend->image_read &&
        (primitive->fragment.coverage_dest & 3u) == 2u &&
        !(plan->stages & RDP_BLOCK_STAGE_DEPTH_LATE))
        return RDP_FRAGMENT_FINISH_FOG_SHADE16;

    /* This operation retains the generic alpha and coverage stages; only its
     * known blend equation and 16-bit store are fused. */
    if (plan->framebuffer == RDP_BLOCK_FRAMEBUFFER_16 &&
        blend->cycle_count == 1u && blend->force_blend &&
        operation == RDP_BLEND_OP_PIXEL_OVER_MEMORY &&
        !primitive->fragment.color_on_cvg &&
        !(plan->stages & RDP_BLOCK_STAGE_DEPTH_LATE))
        return RDP_FRAGMENT_FINISH_PIXEL_OVER_MEMORY16;

    /* Direct stores bypass alpha, selector evaluation and generic coverage.
     * Opaque finishers accept only dense packets at execution time; the
     * passthrough equation remains valid for sparse and edge packets. */
    const uint8_t coverage_dest = primitive->fragment.coverage_dest & 3u;
    const bool direct = blend->cycle_count == 1u && !blend->alpha_compare &&
        !primitive->fragment.cvg_times_alpha &&
        !primitive->fragment.color_on_cvg &&
        (coverage_dest == 0u || coverage_dest == 2u) &&
        final->color_a == 0u &&
        !(plan->stages & RDP_BLOCK_STAGE_DEPTH_LATE);
    if (!direct) return RDP_FRAGMENT_FINISH_GENERIC;

    const bool passthrough = blend->force_blend &&
        operation == RDP_BLEND_OP_PIXEL_PASSTHROUGH;
    if (blend->force_blend && !passthrough)
        return RDP_FRAGMENT_FINISH_GENERIC;

    if (plan->framebuffer == RDP_BLOCK_FRAMEBUFFER_16)
        return passthrough ? RDP_FRAGMENT_FINISH_PASSTHROUGH16
                           : RDP_FRAGMENT_FINISH_OPAQUE16;
    if (plan->framebuffer == RDP_BLOCK_FRAMEBUFFER_32)
        return RDP_FRAGMENT_FINISH_OPAQUE32;
    return RDP_FRAGMENT_FINISH_GENERIC;
}

static void pipeline_compile_block_plan(rdp_primitive_state *primitive,
                                        bool has_texture,
                                        bool has_shade,
                                        bool has_depth)
{
    rdp_block_plan *plan = &primitive->block_plan;
    const rdp_depth_state *depth = &primitive->fragment.depth;
    plan->stages = 0u;
    plan->coordinates = primitive->texture.perspective
        ? RDP_BLOCK_COORD_PERSPECTIVE : RDP_BLOCK_COORD_DIRECT;
    plan->framebuffer = primitive->framebuffer.color_image.size == RDP_SIZE_32BPP
        ? RDP_BLOCK_FRAMEBUFFER_32
        : primitive->framebuffer.color_image.size == RDP_SIZE_16BPP
            ? RDP_BLOCK_FRAMEBUFFER_16 : RDP_BLOCK_FRAMEBUFFER_8;
    plan->depth = depth->compare
        ? (depth->update ? RDP_BLOCK_DEPTH_TEST_UPDATE : RDP_BLOCK_DEPTH_TEST)
        : (depth->update ? RDP_BLOCK_DEPTH_UPDATE : RDP_BLOCK_DEPTH_NONE);
    if (plan->depth != RDP_BLOCK_DEPTH_NONE && depth->image_address &&
        (has_depth || depth->source_primitive)) {
        plan->stages |= RDP_BLOCK_STAGE_DEPTH;
        /* Only a compare consults coverage, and only z-modes 0 and 1 consult the
         * overflow it produces, so every other depth draw keeps the early test. */
        if (depth->compare && primitive->fragment.cvg_times_alpha &&
            (depth->mode & 3u) < 2u)
            plan->stages |= RDP_BLOCK_STAGE_DEPTH_LATE;
    }
    if (has_shade && (primitive->color.needs_shade ||
        (primitive->fragment.blend.input_mask & RDP_BLENDER_INPUT_SHADE_ALPHA)))
        plan->stages |= RDP_BLOCK_STAGE_SHADE;
    /* The command payload only controls whether texture coordinates are
     * supplied. The texture unit is enabled by combiner demand; untextured
     * triangles can still sample with the zero coordinates from span setup. */
    if (((has_texture || has_shade) &&
         (primitive->color.needs_texel0 || primitive->color.needs_texel1)) ||
        (has_texture && primitive->color.needs_lod_fraction)) {
        plan->stages |= RDP_BLOCK_STAGE_TEXTURE;
        plan->sampler = primitive->texture.sampler_class == RDP_SAMPLER_RGBA16_BILERP
            ? RDP_BLOCK_SAMPLER_RGBA16_BILERP
            : primitive->texture.sampler_class == RDP_SAMPLER_RGBA16_POINT
                ? RDP_BLOCK_SAMPLER_RGBA16_POINT
                : primitive->texture.sampler_class == RDP_SAMPLER_I4_BILERP
                    ? RDP_BLOCK_SAMPLER_I4_BILERP
                    : primitive->texture.sampler_class == RDP_SAMPLER_CI8_TLUT_BILERP
                        ? RDP_BLOCK_SAMPLER_CI8_TLUT_BILERP
                        : primitive->texture.sampler_class == RDP_SAMPLER_I8_BILERP
                            ? RDP_BLOCK_SAMPLER_I8_BILERP
                            : primitive->texture.sampler_class == RDP_SAMPLER_IA8_BILERP
                                ? RDP_BLOCK_SAMPLER_IA8_BILERP : RDP_BLOCK_SAMPLER_GENERIC;
    } else {
        plan->sampler = RDP_BLOCK_SAMPLER_NONE;
    }
    if ((plan->stages & RDP_BLOCK_STAGE_TEXTURE) &&
        (primitive->texture_lod || primitive->sharpen_lod || primitive->detail_lod ||
         primitive->color.needs_lod_fraction))
        plan->stages |= RDP_BLOCK_STAGE_LOD;
    if (primitive->fragment.blend.force_blend || primitive->fragment.blend.image_read)
        plan->stages |= RDP_BLOCK_STAGE_BLEND;
    if (primitive->fragment.blend.alpha_compare)
        plan->stages |= RDP_BLOCK_STAGE_ALPHA_COMPARE;
    if (primitive->fill_mode)
        plan->stages |= RDP_BLOCK_STAGE_FILL;

    plan->fragment_finish = compile_fragment_finish(primitive, plan);
}

void pipeline_compile_triangle(rdp_primitive_state *primitive,
                               const rdp_state *registers,
                               const tmem_state *tmem,
                               const raster_decoded_triangle *triangle,
                               bool fill_mode)
{
    if (!primitive || !registers || !triangle) {
        return;
    }

    pipeline_compile_common(primitive,
                            registers,
                            tmem,
                            triangle->position.tile);
    primitive->triangle = *triangle;
    primitive->lod_max_level = triangle->position.max_level;
    if (triangle->has_texture && (primitive->texture_lod || primitive->sharpen_lod ||
                                  primitive->detail_lod ||
                                  primitive->color.needs_lod_fraction)) {
        uint32_t tile_count = primitive->texture_lod
            ? (uint32_t)primitive->lod_max_level + 2u : 1u;
        if (tile_count > 8u) tile_count = 8u;
        for (uint32_t offset = 0; offset < tile_count; offset++) {
            const uint32_t tile = (primitive->lod_base_tile + offset) & 7u;
            if (primitive->color.needs_texel0)
                pipeline_compile_texture(&primitive->lod_textures[tile], registers, tmem, tile, false);
            if (primitive->color.needs_texel1)
                pipeline_compile_texture(&primitive->lod_textures_cycle1[tile], registers, tmem, tile, true);
        }
    }
    compile_depth_delta_state(&primitive->fragment.depth, triangle);
    /* FILL_TRIANGLE describes the triangle payload (no shade/texture/depth),
     * not an unconditional framebuffer fill. In one/two-cycle mode it still
     * runs through the configured combiner and blender. */
    primitive->fill_mode = fill_mode &&
                           registers->other_modes.cycle_type == RDP_CYCLE_FILL;
    primitive->span_kernel = RDP_SPAN_KERNEL_TRIANGLE;
    pipeline_compile_block_plan(primitive, triangle->has_texture,
                                triangle->has_shade, triangle->has_depth);
}

static _Thread_local rdp_primitive_state cache_primitive;
static _Thread_local uint32_t cache_tile;
static _Thread_local uint8_t cache_max_level;
static _Thread_local bool cache_has_texture;
static _Thread_local bool cache_has_shade;
static _Thread_local bool cache_has_depth;
static _Thread_local bool cache_fill_mode;
static _Thread_local bool cache_valid;
static _Thread_local bool cache_dirty;
static volatile uint32_t cache_generation = 1u;
static _Thread_local uint32_t cache_seen_generation;

void pipeline_compile_cache_invalidate(void)
{
    cache_dirty = true;
}

void pipeline_compile_cache_reset(void)
{
    cache_generation++;
    cache_dirty = true;
}

const rdp_primitive_state *pipeline_compile_triangle_cached(
    const rdp_state *registers,
    const tmem_state *tmem,
    const raster_decoded_triangle *triangle,
    bool fill_mode)
{
    if (cache_seen_generation != cache_generation) {
        cache_seen_generation = cache_generation;
        cache_valid = false;
    }

    const bool hit = cache_valid && !cache_dirty &&
        cache_tile == triangle->position.tile &&
        cache_max_level == triangle->position.max_level &&
        cache_has_texture == triangle->has_texture &&
        cache_has_shade == triangle->has_shade &&
        cache_has_depth == triangle->has_depth &&
        cache_fill_mode == fill_mode;

    if (!hit) {
        pipeline_compile_triangle(&cache_primitive, registers, tmem, triangle, fill_mode);
        cache_valid = true;
        cache_dirty = false;
        cache_tile = triangle->position.tile;
        cache_max_level = triangle->position.max_level;
        cache_has_texture = triangle->has_texture;
        cache_has_shade = triangle->has_shade;
        cache_has_depth = triangle->has_depth;
        cache_fill_mode = fill_mode;
        return &cache_primitive;
    }

    /* Material is still valid; refresh only the per-draw fields. */
    cache_primitive.triangle = *triangle;
    cache_primitive.lod_max_level = triangle->position.max_level;
    cache_primitive.color.primitive_counter = registers->primitive_counter;
    compile_depth_delta_state(&cache_primitive.fragment.depth, triangle);
    return &cache_primitive;
}

void pipeline_compile_rectangle(rdp_primitive_state *primitive,
                                const rdp_state *registers,
                                const tmem_state *tmem,
                                uint32_t tile_index)
{
    if (!primitive || !registers) {
        return;
    }

    pipeline_compile_common(primitive, registers, tmem, tile_index);
    const bool copy = registers->other_modes.cycle_type == RDP_CYCLE_COPY;
    primitive->span_kernel = copy ? RDP_SPAN_KERNEL_TEXTURE_RECTANGLE_COPY
                                  : RDP_SPAN_KERNEL_TEXTURE_RECTANGLE;
    if (copy) {
        /* The copy texture-coordinate pipeline does not apply clamp. Keep
         * explicit masks, and model an unmasked axis as its full 10-bit
         * coordinate period without changing ordinary cycle sampling. */
        primitive->texture.tile.clamp_s = 0u;
        primitive->texture.tile.clamp_t = 0u;
        if (!primitive->texture.tile.mask_s) primitive->texture.tile.mask_s = 10u;
        if (!primitive->texture.tile.mask_t) primitive->texture.tile.mask_t = 10u;
        if (primitive->texture.tile.mask_s > 10u) primitive->texture.tile.mask_s = 10u;
        if (primitive->texture.tile.mask_t > 10u) primitive->texture.tile.mask_t = 10u;
        primitive->texture.width = (uint16_t)(1u << primitive->texture.tile.mask_s);
        primitive->texture.height = (uint16_t)(1u << primitive->texture.tile.mask_t);
    }
    pipeline_compile_block_plan(primitive, true, false, false);
}

void pipeline_compile_color_rectangle(rdp_primitive_state *primitive,
                                      const rdp_state *registers,
                                      const tmem_state *tmem)
{
    if (!primitive || !registers) return;
    pipeline_compile_common(primitive, registers, tmem, 0u);
    primitive->span_kernel = RDP_SPAN_KERNEL_TEXTURE_RECTANGLE;
    pipeline_compile_block_plan(primitive, false, false, false);
}
