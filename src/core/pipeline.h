#ifndef PIPELINE_H
#define PIPELINE_H

#include "rdp_commands.h"
#include "combiner.h"
#include "raster_coverage.h"
#include "sr_scale.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef rdp_combiner_inputs pipeline_inputs;

typedef struct pipeline_outputs {
    rdp_color color;
    uint8_t coverage;
} pipeline_outputs;

typedef struct rdp_fragment {
    rdp_color color;
    uint16_t alpha;
    uint8_t coverage;
    uint8_t shade_alpha;
} rdp_fragment;

/* Incremental values at the start of one scanline span. */
typedef struct rdp_span_work {
    int x_begin;
    int x_end;
    int y;
    int64_t depth_fixed;
    int32_t s_fixed;
    int32_t t_fixed;
    int32_t w_fixed;
    int32_t dsdx_fixed;
    int32_t dtdx_fixed;
    uint8_t texture_coord_shift;
    /*
     * How many low bits of the column offset to drop before applying dsdx/dtdx,
     * so a group of adjacent pixels shares one texture coordinate. Zero steps
     * every pixel. Set to SR_SCALE_LOG2 by the native-resolution rectangle path,
     * where the derivative is then the full per-hardware-pixel one.
     */
    uint8_t texture_step_shift;
    raster_shade_setup shade;
    raster_coverage_span coverage;
} rdp_span_work;

typedef enum rdp_span_kernel_kind {
    RDP_SPAN_KERNEL_INVALID = 0,
    RDP_SPAN_KERNEL_TRIANGLE,
    RDP_SPAN_KERNEL_TEXTURE_RECTANGLE,
    RDP_SPAN_KERNEL_TEXTURE_RECTANGLE_COPY
} rdp_span_kernel_kind;

typedef enum rdp_block_stage {
    RDP_BLOCK_STAGE_TEXTURE       = 1u << 0,
    RDP_BLOCK_STAGE_DEPTH         = 1u << 1,
    RDP_BLOCK_STAGE_BLEND         = 1u << 2,
    RDP_BLOCK_STAGE_ALPHA_COMPARE = 1u << 3,
    RDP_BLOCK_STAGE_SHADE         = 1u << 4,
    RDP_BLOCK_STAGE_FILL          = 1u << 5,
    RDP_BLOCK_STAGE_LOD           = 1u << 6,
    /*
     * Run the depth stage after the alpha stage instead of before it. The depth
     * test's overflow term is the sum of pixel and memory coverage, and CVG_X_ALPHA
     * rewrites pixel coverage from the combiner's alpha - so on the hardware, which
     * evaluates the combiner first, the depth test sees the scaled value. Testing
     * early is worth the reordering everywhere else, because it rejects lanes
     * before the texture and combiner stages run; this flag marks the draws where
     * that would change the result.
     */
    RDP_BLOCK_STAGE_DEPTH_LATE    = 1u << 7
} rdp_block_stage;

typedef enum rdp_block_sampler_kind {
    RDP_BLOCK_SAMPLER_NONE = 0,
    RDP_BLOCK_SAMPLER_GENERIC,
    RDP_BLOCK_SAMPLER_RGBA16_POINT,
    RDP_BLOCK_SAMPLER_RGBA16_BILERP,
    RDP_BLOCK_SAMPLER_I4_BILERP,
    RDP_BLOCK_SAMPLER_CI4_TLUT_BILERP,
    RDP_BLOCK_SAMPLER_CI8_TLUT_BILERP,
    RDP_BLOCK_SAMPLER_I8_BILERP,
    RDP_BLOCK_SAMPLER_IA8_BILERP,
    RDP_BLOCK_SAMPLER_CI4_TLUT_POINT
} rdp_block_sampler_kind;

typedef enum rdp_block_coord_kind {
    RDP_BLOCK_COORD_DIRECT = 0,
    RDP_BLOCK_COORD_PERSPECTIVE
} rdp_block_coord_kind;

typedef enum rdp_block_depth_kind {
    RDP_BLOCK_DEPTH_NONE = 0,
    RDP_BLOCK_DEPTH_TEST,
    RDP_BLOCK_DEPTH_UPDATE,
    RDP_BLOCK_DEPTH_TEST_UPDATE
} rdp_block_depth_kind;

typedef enum rdp_block_framebuffer_kind {
    RDP_BLOCK_FRAMEBUFFER_8 = 0,
    RDP_BLOCK_FRAMEBUFFER_16,
    RDP_BLOCK_FRAMEBUFFER_32
} rdp_block_framebuffer_kind;

typedef struct rdp_primitive_state rdp_primitive_state;

typedef enum rdp_fragment_finish_kind {
    RDP_FRAGMENT_FINISH_GENERIC = 0,
    RDP_FRAGMENT_FINISH_OPAQUE16,
    RDP_FRAGMENT_FINISH_OPAQUE32,
    RDP_FRAGMENT_FINISH_PASSTHROUGH16,
    RDP_FRAGMENT_FINISH_PIXEL_OVER_MEMORY16,
    RDP_FRAGMENT_FINISH_FOG_SHADE16,
    RDP_FRAGMENT_FINISH_FOG_SHADE_OVER_MEMORY16,
    RDP_FRAGMENT_FINISH_FOG_SHADE_OVER_MEMORY_ALPHA16,
    RDP_FRAGMENT_FINISH_FOG_CONSTANT_OVER_MEMORY16
} rdp_fragment_finish_kind;

/* Primitive-constant execution metadata consumed once per fragment block. */
typedef struct rdp_block_plan {
    uint32_t stages;
    rdp_block_sampler_kind sampler;
    rdp_block_coord_kind coordinates;
    rdp_block_depth_kind depth;
    rdp_block_framebuffer_kind framebuffer;
    rdp_fragment_finish_kind fragment_finish;
} rdp_block_plan;

/*
 * A draw-local snapshot of register-derived state. The command processor owns
 * mutable RDP registers; span rendering only sees this immutable value.
 */
struct rdp_primitive_state {
#if SOFTRDP_FRAGMENT_PROFILE
    /* Worker-local slot used only by the optional fragment profiler. */
    uint32_t fragment_profile_worker;
#endif
    rdp_framebuffer_state framebuffer;
    rdp_texture_sample_state texture;
    rdp_texture_sample_state texture_cycle1;
    uint8_t lod_base_tile;
    uint8_t lod_max_level;
    uint8_t lod_min_level;
    bool texture_lod;
    bool sharpen_lod;
    bool detail_lod;
    rdp_color_pipeline_state color;
    rdp_fragment_state fragment;
    const tmem_state *tmem;
    raster_decoded_triangle triangle;
    rdp_block_plan block_plan;
    rdp_span_kernel_kind span_kernel;
    bool fill_mode;
    /* Kept last so non-LOD primitives do not clear this large cold storage. */
    rdp_texture_sample_state lod_textures[8];
    rdp_texture_sample_state lod_textures_cycle1[8];
};

/*
 * The lanes whose tile-0 sample has to exist.
 *
 * With next_texel the cycle-1 combiner reads the FOLLOWING lane's tile-0
 * sample, so every active lane's successor must be sampled even when the depth
 * test or coverage already rejected it -- otherwise the read lands on a slot the
 * sampling loops skipped and never wrote. TMEM sampling is a pure read with no
 * side effects, so sampling a rejected lane is safe; it only costs the fetch.
 *
 * The successors are ordinary lanes of the same batched call, so this widens a
 * mask rather than adding work per lane: a packet whose active lanes are
 * contiguous adds at most one. The successor of the LAST lane lies outside the
 * packet and is not covered here -- the combiner repeats the final lane, which
 * leaves that one pixel on the pre-existing same-pixel value.
 *
 * Without next_texel this is exactly the active set and nothing extra is
 * sampled. Note next_texel implies needs_texel0: it is only set when cycle 1
 * references TEXEL1, which is also what makes needs_texel0 true.
 */
static inline uint16_t texel0_sample_mask(const rdp_primitive_state *primitive,
                                          uint16_t active, uint32_t count)
{
    if (!primitive->color.next_texel) return active;
    const uint16_t present = count >= RDP_PACKET_LANES
        ? 0xffffu : (uint16_t)((1u << count) - 1u);
    return (uint16_t)((active | (uint16_t)(active << 1)) & present);
}

pipeline_outputs pipeline_combine_pixel(const rdp_color_pipeline_state *state, const pipeline_inputs *inputs);

void pipeline_compile_framebuffer(rdp_framebuffer_state *framebuffer,
                                  const rdp_state *registers);

void pipeline_compile_triangle(rdp_primitive_state *primitive,
                               const rdp_state *registers,
                               const tmem_state *tmem,
                               const raster_decoded_triangle *triangle,
                               bool fill_mode);

/* Cached variant: returns a pointer to thread-local storage valid until the
 * next call on this thread. Reuses the compiled material across triangles that
 * share state, refreshing only per-draw fields. Call
 * pipeline_compile_cache_invalidate() whenever compile-relevant state changes
 * (any non-triangle command). */
const rdp_primitive_state *pipeline_compile_triangle_cached(
    const rdp_state *registers,
    const tmem_state *tmem,
    const raster_decoded_triangle *triangle,
    bool fill_mode);

void pipeline_compile_cache_invalidate(void);

/* Invalidate every thread's compile cache. Call when a renderer context is
 * created so stale material from a previous context is never reused. */
void pipeline_compile_cache_reset(void);

void pipeline_setup_triangle_span(const rdp_primitive_state *primitive,
                                  int x_begin,
                                  int x_end,
                                  int y,
                                  rdp_span_work *work);

sr_result pipeline_render_triangle_span(sr_memory *memory,
                                        const rdp_primitive_state *primitive,
                                        const rdp_span_work *work);

void pipeline_compile_rectangle(rdp_primitive_state *primitive,
                                const rdp_state *registers,
                                const tmem_state *tmem,
                                uint32_t tile_index);
void pipeline_compile_color_rectangle(rdp_primitive_state *primitive,
                                      const rdp_state *registers,
                                      const tmem_state *tmem);

void pipeline_setup_rectangle_span(int x_begin,
                                   int x_end,
                                   int y,
                                   int32_t s_fixed,
                                   int32_t t_fixed,
                                   int32_t dsdx_fixed,
                                   int32_t dtdx_fixed,
                                   rdp_span_work *work);

sr_result pipeline_render_rectangle_span(sr_memory *memory,
                                         const rdp_primitive_state *primitive,
                                         const rdp_span_work *work);

sr_result pipeline_render_copy_rectangle_span(sr_memory *memory,
                                              const rdp_primitive_state *primitive,
                                              const rdp_span_work *work);

static inline sr_result pipeline_render_span(sr_memory *memory,
                                             const rdp_primitive_state *primitive,
                                             const rdp_span_work *work)
{
    if (!memory || !primitive || !work) {
        return SR_ERROR_INVALID_ARGUMENT;
    }

    switch (primitive->span_kernel) {
    case RDP_SPAN_KERNEL_TRIANGLE:
        return pipeline_render_triangle_span(memory, primitive, work);
    case RDP_SPAN_KERNEL_TEXTURE_RECTANGLE:
        return pipeline_render_rectangle_span(memory, primitive, work);
    case RDP_SPAN_KERNEL_TEXTURE_RECTANGLE_COPY:
        return pipeline_render_copy_rectangle_span(memory, primitive, work);
    default:
        return SR_ERROR_INVALID_ARGUMENT;
    }
}

void pipeline_resolve_tile_bounds(const rdp_state *state, const tmem_state *tmem, uint32_t tile_index, rdp_tile_bounds *bounds);

#ifdef __cplusplus
}
#endif

#endif
