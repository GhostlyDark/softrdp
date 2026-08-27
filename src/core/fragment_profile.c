#include "fragment_profile_internal.h"
#include "sr_threads.h"

#include <string.h>

#ifndef SOFTRDP_FRAGMENT_PROFILE
#define SOFTRDP_FRAGMENT_PROFILE 0
#endif

#if SOFTRDP_FRAGMENT_PROFILE
/* Each worker owns a cache line, avoiding atomics and false sharing. The pool
 * join makes stores visible before a snapshot is requested. */
typedef struct fragment_profile_slot {
    uint64_t combiner_generic_lanes;
    uint64_t combiner_texel0_shade_lanes;
    uint64_t combiner_texel0_shade_rgba_lanes;
    uint64_t combiner_texel0_passthrough_lanes;
    uint64_t combiner_texel01_lod_rgb_shade_lanes;
    uint64_t combiner_texel0_primitive_white_texel1_alpha_lanes;
    uint64_t combiner_texel0_shade_rgb_zero_alpha_lanes;
    uint64_t combiner_texel01_env_half_shade_lanes;
    uint64_t combiner_texel01_primitive_alpha_255_lanes;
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
    sr_fragment_census census;
    uint64_t force_tuple_pixels[256];
} fragment_profile_slot;

static _Alignas(64) fragment_profile_slot profile_slots[SR_THREADS_MAX];
#endif

void fragment_profile_reset(void)
{
#if SOFTRDP_FRAGMENT_PROFILE
    memset(profile_slots, 0, sizeof(profile_slots));
#endif
}

void fragment_profile_record(const rdp_primitive_state *primitive,
                             const rdp_fragment_block *packet)
{
#if SOFTRDP_FRAGMENT_PROFILE
    if (!primitive || !packet || packet->count > RDP_PACKET_LANES) return;
    const uint32_t worker = primitive->fragment_profile_worker < SR_THREADS_MAX
        ? primitive->fragment_profile_worker : 0u;
    fragment_profile_slot *slot = &profile_slots[worker];
    sr_fragment_census *census = &slot->census;
    const uint16_t present = packet->count >= RDP_PACKET_LANES
        ? 0xffffu : (uint16_t)((1u << packet->count) - 1u);
    const uint64_t active =
        (uint64_t)__builtin_popcount((unsigned)packet->active_mask);
    const bool full = packet->setup_full_mask == present &&
                      packet->active_mask == present;

    census->active_pixels += active;
    switch (primitive->color.operation) {
    case RDP_COMBINER_OP_TEXEL0_SHADE_RGB_SHADE_ALPHA:
        slot->combiner_texel0_shade_lanes += packet->count;
        break;
    case RDP_COMBINER_OP_TEXEL0_SHADE_RGBA:
        slot->combiner_texel0_shade_rgba_lanes += packet->count;
        break;
    case RDP_COMBINER_OP_TEXEL0_PASSTHROUGH:
        slot->combiner_texel0_passthrough_lanes += packet->count;
        break;
    case RDP_COMBINER_OP_TEXEL01_LOD_RGB_SHADE:
        slot->combiner_texel01_lod_rgb_shade_lanes += packet->count;
        break;
    case RDP_COMBINER_OP_TEXEL0_PRIMITIVE_WHITE_TEXEL1_ALPHA:
        slot->combiner_texel0_primitive_white_texel1_alpha_lanes +=
            packet->count;
        break;
    case RDP_COMBINER_OP_TEXEL0_SHADE_RGB_ZERO_ALPHA:
        slot->combiner_texel0_shade_rgb_zero_alpha_lanes += packet->count;
        break;
    case RDP_COMBINER_OP_TEXEL01_ENV_HALF_SHADE_RGB:
        slot->combiner_texel01_env_half_shade_lanes += packet->count;
        break;
    case RDP_COMBINER_OP_TEXEL01_PRIMITIVE_ALPHA_255:
        slot->combiner_texel01_primitive_alpha_255_lanes += packet->count;
        break;
    default:
        slot->combiner_generic_lanes += packet->count;
        break;
    }
#if SOFTRDP_FRAGMENT_FINISHERS
    switch (primitive->block_plan.fragment_finish) {
    case RDP_FRAGMENT_FINISH_OPAQUE16:
        if (full) slot->opaque16_pixels += active;
        else slot->fallback_pixels += active;
        break;
    case RDP_FRAGMENT_FINISH_OPAQUE32:
        if (full) slot->opaque32_pixels += active;
        else slot->fallback_pixels += active;
        break;
    case RDP_FRAGMENT_FINISH_PASSTHROUGH16:
        slot->passthrough16_pixels += active;
        break;
    case RDP_FRAGMENT_FINISH_PIXEL_OVER_MEMORY16:
        slot->pixel_over_memory16_pixels += active;
        break;
    case RDP_FRAGMENT_FINISH_FOG_SHADE16:
        slot->fog_shade16_pixels += active;
        break;
    case RDP_FRAGMENT_FINISH_FOG_SHADE_OVER_MEMORY16:
        slot->fog_shade_over_memory16_pixels += active;
        break;
    case RDP_FRAGMENT_FINISH_FOG_SHADE_OVER_MEMORY_ALPHA16:
        slot->fog_shade_over_memory_alpha16_pixels += active;
        break;
    case RDP_FRAGMENT_FINISH_FOG_CONSTANT_OVER_MEMORY16:
        slot->fog_constant_over_memory16_pixels += active;
        break;
    default:
        slot->generic_pixels += active;
        break;
    }
#else
    slot->generic_pixels += active;
#endif
    if (!full) return;

    census->dense_pixels += packet->count;
    if (primitive->block_plan.framebuffer == RDP_BLOCK_FRAMEBUFFER_16)
        census->dense_fb16 += packet->count;
    else if (primitive->block_plan.framebuffer == RDP_BLOCK_FRAMEBUFFER_32)
        census->dense_fb32 += packet->count;
    else
        census->reject_framebuffer += packet->count;

    const rdp_blend_state *blend = &primitive->fragment.blend;
    const rdp_blender_cycle *final = &blend->program.cycle[blend->final_cycle];
    if (blend->cycle_count != 1u) census->reject_cycle += packet->count;
    if (blend->force_blend) census->reject_force_blend += packet->count;
    if (blend->alpha_compare) census->reject_alpha_compare += packet->count;
    if (primitive->fragment.cvg_times_alpha)
        census->reject_cvg_times_alpha += packet->count;
    if (primitive->fragment.alpha_cvg_select)
        census->reject_alpha_cvg_select += packet->count;
    if (primitive->fragment.color_on_cvg)
        census->reject_color_on_cvg += packet->count;
    const uint8_t coverage_dest = primitive->fragment.coverage_dest & 3u;
    if (coverage_dest != 0u && coverage_dest != 2u)
        census->reject_coverage_dest += packet->count;
    if (final->color_a != 0u) census->reject_color_a += packet->count;
    if (primitive->block_plan.stages & RDP_BLOCK_STAGE_DEPTH_LATE)
        census->reject_depth_late += packet->count;

    const bool relaxed_opaque =
        (primitive->block_plan.framebuffer == RDP_BLOCK_FRAMEBUFFER_16 ||
         primitive->block_plan.framebuffer == RDP_BLOCK_FRAMEBUFFER_32) &&
        blend->cycle_count == 1u && !blend->alpha_compare &&
        !primitive->fragment.cvg_times_alpha &&
        !primitive->fragment.color_on_cvg && !blend->force_blend &&
        (coverage_dest == 0u || coverage_dest == 2u) &&
        final->color_a == 0u &&
        !(primitive->block_plan.stages & RDP_BLOCK_STAGE_DEPTH_LATE);
    if (relaxed_opaque) census->relaxed_opaque_pixels += packet->count;

    if (blend->force_blend) {
        if (blend->cycle_count == 1u)
            census->force_cycle1_pixels += packet->count;
        else
            census->force_cycle2_pixels += packet->count;
        /* Packed selector keys remain a profiler detail; execution planning
         * consumes the semantic operation compiled by blender.c. */
        const uint8_t tuple = (uint8_t)(final->color_a |
            (final->factor_a << 2u) | (final->color_b << 4u) |
            (final->factor_b << 6u));
        slot->force_tuple_pixels[tuple] += packet->count;
    }
#else
    (void)primitive;
    (void)packet;
#endif
}

sr_fragment_profile fragment_profile_snapshot(void)
{
    sr_fragment_profile total = {0};
#if SOFTRDP_FRAGMENT_PROFILE
    uint64_t force_tuples[256] = {0};
    for (uint32_t worker = 0u; worker < SR_THREADS_MAX; worker++) {
        const fragment_profile_slot *slot = &profile_slots[worker];
        total.combiner_generic_lanes += slot->combiner_generic_lanes;
        total.combiner_texel0_shade_lanes +=
            slot->combiner_texel0_shade_lanes;
        total.combiner_texel0_shade_rgba_lanes +=
            slot->combiner_texel0_shade_rgba_lanes;
        total.combiner_texel0_passthrough_lanes +=
            slot->combiner_texel0_passthrough_lanes;
        total.combiner_texel01_lod_rgb_shade_lanes +=
            slot->combiner_texel01_lod_rgb_shade_lanes;
        total.combiner_texel0_primitive_white_texel1_alpha_lanes +=
            slot->combiner_texel0_primitive_white_texel1_alpha_lanes;
        total.combiner_texel0_shade_rgb_zero_alpha_lanes +=
            slot->combiner_texel0_shade_rgb_zero_alpha_lanes;
        total.combiner_texel01_env_half_shade_lanes +=
            slot->combiner_texel01_env_half_shade_lanes;
        total.combiner_texel01_primitive_alpha_255_lanes +=
            slot->combiner_texel01_primitive_alpha_255_lanes;
        total.generic_pixels += slot->generic_pixels;
        total.opaque16_pixels += slot->opaque16_pixels;
        total.passthrough16_pixels += slot->passthrough16_pixels;
        total.opaque32_pixels += slot->opaque32_pixels;
        total.pixel_over_memory16_pixels +=
            slot->pixel_over_memory16_pixels;
        total.fog_shade16_pixels += slot->fog_shade16_pixels;
        total.fog_shade_over_memory16_pixels +=
            slot->fog_shade_over_memory16_pixels;
        total.fog_shade_over_memory_alpha16_pixels +=
            slot->fog_shade_over_memory_alpha16_pixels;
        total.fog_constant_over_memory16_pixels +=
            slot->fog_constant_over_memory16_pixels;
        total.fallback_pixels += slot->fallback_pixels;

        const sr_fragment_census *c = &slot->census;
#define ADD_CENSUS(field) total.census.field += c->field
        ADD_CENSUS(active_pixels);
        ADD_CENSUS(dense_pixels);
        ADD_CENSUS(dense_fb16);
        ADD_CENSUS(dense_fb32);
        ADD_CENSUS(reject_framebuffer);
        ADD_CENSUS(reject_cycle);
        ADD_CENSUS(reject_force_blend);
        ADD_CENSUS(reject_alpha_compare);
        ADD_CENSUS(reject_cvg_times_alpha);
        ADD_CENSUS(reject_alpha_cvg_select);
        ADD_CENSUS(reject_color_on_cvg);
        ADD_CENSUS(reject_coverage_dest);
        ADD_CENSUS(reject_color_a);
        ADD_CENSUS(reject_depth_late);
        ADD_CENSUS(relaxed_opaque_pixels);
        ADD_CENSUS(force_cycle1_pixels);
        ADD_CENSUS(force_cycle2_pixels);
#undef ADD_CENSUS
        for (uint32_t tuple = 0u; tuple < 256u; tuple++)
            force_tuples[tuple] += slot->force_tuple_pixels[tuple];
    }
    total.specialized_pixels = total.opaque16_pixels +
        total.passthrough16_pixels + total.opaque32_pixels +
        total.pixel_over_memory16_pixels + total.fog_shade16_pixels +
        total.fog_shade_over_memory16_pixels +
        total.fog_shade_over_memory_alpha16_pixels +
        total.fog_constant_over_memory16_pixels;
    total.combiner_specialized_lanes = total.combiner_texel0_shade_lanes +
        total.combiner_texel0_shade_rgba_lanes +
        total.combiner_texel0_passthrough_lanes +
        total.combiner_texel01_lod_rgb_shade_lanes +
        total.combiner_texel0_primitive_white_texel1_alpha_lanes +
        total.combiner_texel0_shade_rgb_zero_alpha_lanes +
        total.combiner_texel01_env_half_shade_lanes +
        total.combiner_texel01_primitive_alpha_255_lanes;
    total.combiner_total_lanes = total.combiner_generic_lanes +
        total.combiner_specialized_lanes;
    for (uint32_t rank = 0u; rank < 4u; rank++) {
        uint32_t best = 0u;
        for (uint32_t tuple = 1u; tuple < 256u; tuple++)
            if (force_tuples[tuple] > force_tuples[best]) best = tuple;
        total.census.force_tuple_key[rank] = best;
        total.census.force_tuple_pixels[rank] = force_tuples[best];
        force_tuples[best] = 0u;
    }
#endif
    return total;
}
