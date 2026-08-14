#ifndef FRAMEBUFFER_H
#define FRAMEBUFFER_H

#include "rdp_memory.h"
#include "rdp_state.h"

typedef struct rdp_memory_pixel {
    rdp_color color;
    uint8_t coverage;
} rdp_memory_pixel;

static inline sr_result framebuffer_read_memory_address(sr_memory *memory,
                                                         rdp_texture_size size,
                                                         uint32_t address,
                                                         bool image_read,
                                                         rdp_memory_pixel *pixel)
{
    if (!pixel) return SR_ERROR_INVALID_ARGUMENT;
    pixel->color = (rdp_color){0, 0, 0, 0xe0u};
    pixel->coverage = 7u;
    if (!image_read) return SR_OK;
    if (size == RDP_SIZE_8BPP) {
        const uint8_t value = sr_memory_read_u8_fast(memory, address);
        pixel->color = (rdp_color){value, value, value, 0xe0u};
        pixel->coverage = 7u;
    } else if (size == RDP_SIZE_16BPP) {
        const uint16_t value = sr_memory_read_be16_fast(memory, address);
        /* Coverage bit 2 rides in the stored LSB, bits 1:0 in the hidden
         * plane. Reading only the LSB would round a three-bit coverage to
         * "0 or 7", which misfires the blender's overflow test on edges. */
        const uint8_t coverage = (uint8_t)(((value & 1u) << 2) |
            sr_memory_read_hidden_fast(memory, address, value));
        /* The blender sees the stored five color bits in the high bits of
         * each channel; unlike texture decode, framebuffer read does not
         * replicate them into the low three bits. */
        pixel->color = (rdp_color){
            (uint8_t)((value >> 8) & 0xf8u),
            (uint8_t)((value >> 3) & 0xf8u),
            (uint8_t)((value << 2) & 0xf8u),
            (uint8_t)(coverage << 5)
        };
        pixel->coverage = coverage;
    } else if (size == RDP_SIZE_32BPP) {
        const uint32_t value = sr_memory_read_be32_fast(memory, address);
        pixel->color = (rdp_color){(uint8_t)(value >> 24), (uint8_t)(value >> 16),
                                   (uint8_t)(value >> 8), (uint8_t)value & 0xe0u};
        pixel->coverage = (pixel->color.a >> 5) & 7u;
    } else return SR_ERROR_UNSUPPORTED;
    return SR_OK;
}

static inline sr_result framebuffer_write_color_address(sr_memory *memory,
                                                         rdp_texture_size size,
                                                         uint32_t address,
                                                         uint32_t pixel_index,
                                                         rdp_color color)
{
    switch (size) {
    case RDP_SIZE_8BPP:
        sr_memory_write_u8_fast(memory, address,
                                (pixel_index & 1u) ? color.g : color.r);
        return SR_OK;
    case RDP_SIZE_16BPP:
        /* rgba5551 packing already carries coverage bit 2 in the LSB, since
         * the caller hands us alpha as (coverage << 5) | 0x1f. */
        sr_memory_write_be16_fast(memory, address,
                                  pipeline_color_to_rgba5551(color));
        sr_memory_write_hidden_fast(memory, address, (uint8_t)((color.a >> 5) & 3u));
        return SR_OK;
    case RDP_SIZE_32BPP:
        sr_memory_write_be32_fast(memory, address,
                                  pipeline_color_to_rgba8888(color));
        return SR_OK;
    default: return SR_ERROR_UNSUPPORTED;
    }
}
#include <stdbool.h>
#include <stdint.h>

/* Fills only the scanlines owned by this worker (absolute line y where
 * y % worker_stride == worker_offset). Pass offset 0 / stride 1 to fill all. */
sr_result framebuffer_fill_rect(sr_memory *memory,
                                const rdp_framebuffer_state *state,
                                uint32_t x0,
                                uint32_t y0,
                                uint32_t x1,
                                uint32_t y1,
                                uint32_t worker_offset,
                                uint32_t worker_stride);

/*
 * Colour and hidden plane for one 16bpp pixel. Wrapping the address once and
 * reusing it keeps a store through rdram from forcing the compiler to reload
 * rdram_size and repeat the mask for the second write.
 *
 * Copy and fill do not run the coverage unit: the stored LSB is replicated into
 * the hidden bits, so the pixel reads back as fully covered or not at all.
 */
static inline bool framebuffer_store_rgba5551(sr_memory *memory, uint32_t address,
                                              uint16_t value)
{
    if (!memory || !memory->rdram) return false;
    const uint32_t masked = mask_addr(memory, address);
    sr_memory_write_be16_fast(memory, masked, value);
    sr_memory_write_hidden_fast(memory, masked, (value & 1u) ? 3u : 0u);
    return true;
}

static inline bool write_fill_pixel_16(sr_memory *memory, const rdp_framebuffer_state *state, uint32_t x, uint32_t y)
{
    const uint32_t pixel = y * state->color_image.width + x;
    const uint16_t value = (pixel & 1u) ? (uint16_t)state->fill_color : (uint16_t)(state->fill_color >> 16);
    return framebuffer_store_rgba5551(memory,
                                      state->color_image.address + pixel * 2u, value);
}

static inline bool write_fill_pixel_32(sr_memory *memory, const rdp_framebuffer_state *state, uint32_t x, uint32_t y)
{
    const uint32_t pixel = y * state->color_image.width + x;
    sr_memory_write_be32_fast(memory,
        mask_addr(memory, state->color_image.address + pixel * 4u), state->fill_color);
    return true;
}

static inline sr_result framebuffer_write_rgba5551(sr_memory *memory, const rdp_framebuffer_state *state, uint32_t x, uint32_t y, uint16_t texel)
{
    if (!memory || !state || state->color_image.width == 0) return SR_OK;
    const uint32_t pixel = y * state->color_image.width + x;
    switch (state->color_image.size) {
    case RDP_SIZE_8BPP: {
        const rdp_color color = pipeline_rgba5551_to_color(texel);
        const uint8_t value = (pixel & 1u) ? color.g : color.r;
        sr_memory_write_u8(memory, state->color_image.address + pixel, value);
        return SR_OK;
    }
    case RDP_SIZE_16BPP:
        framebuffer_store_rgba5551(memory,
                                   state->color_image.address + pixel * 2u, texel);
        return SR_OK;
    case RDP_SIZE_32BPP:
        sr_memory_write_be32_fast(memory,
            mask_addr(memory, state->color_image.address + pixel * 4u),
            pipeline_color_to_rgba8888(pipeline_rgba5551_to_color(texel)));
        return SR_OK;
    default:
        return SR_ERROR_UNSUPPORTED;
    }
}

static inline sr_result framebuffer_write_color(sr_memory *memory, const rdp_framebuffer_state *state, uint32_t x, uint32_t y, rdp_color color)
{
    if (!memory || !state || state->color_image.width == 0) return SR_OK;
    const uint32_t pixel = y * state->color_image.width + x;
    switch (state->color_image.size) {
    /* The 8-bit framebuffer packs the red and green blender outputs on the
     * two pixel lanes.  This is observable for scratch images. */
    case RDP_SIZE_8BPP: {
        const uint8_t value = (pixel & 1u) ? color.g : color.r;
        sr_memory_write_u8(memory, state->color_image.address + pixel, value);
        return SR_OK;
    }
    case RDP_SIZE_16BPP:
        framebuffer_store_rgba5551(memory, state->color_image.address + pixel * 2u,
                                   pipeline_color_to_rgba5551(color));
        return SR_OK;
    case RDP_SIZE_32BPP:
        sr_memory_write_be32_fast(memory,
            mask_addr(memory, state->color_image.address + pixel * 4u),
            pipeline_color_to_rgba8888(color));
        return SR_OK;
    default:
        return SR_ERROR_UNSUPPORTED;
    }
}

static inline sr_result framebuffer_read_color(sr_memory *memory, const rdp_framebuffer_state *state,
                                                uint32_t x, uint32_t y, rdp_color *color)
{
    if (!color) return SR_ERROR_INVALID_ARGUMENT;
    *color = (rdp_color){0, 0, 0, 0xe0u};
    if (!memory || !state || state->color_image.width == 0) return SR_OK;
    const uint32_t pixel = y * state->color_image.width + x;
    if (state->color_image.size == RDP_SIZE_8BPP) {
        uint8_t value = 0;
        sr_memory_read_u8(memory, state->color_image.address + pixel, &value);
        *color = (rdp_color){ value, value, value, 0xe0u };
        return SR_OK;
    }
    if (state->color_image.size == RDP_SIZE_16BPP) {
        uint16_t value = 0;
        sr_memory_read_be16(memory, state->color_image.address + pixel * 2u, &value);
        *color = pipeline_rgba5551_to_color(value);
        color->a &= 0xe0u;
        return SR_OK;
    }
    if (state->color_image.size == RDP_SIZE_32BPP) {
        uint32_t value = 0;
        value = sr_memory_read_be32_fast(memory,
            mask_addr(memory, state->color_image.address + pixel * 4u));
        *color = (rdp_color){ (uint8_t)(value >> 24), (uint8_t)(value >> 16),
                              (uint8_t)(value >> 8), (uint8_t)value & 0xe0u };
        return SR_OK;
    }
    return SR_ERROR_UNSUPPORTED;
}

static inline sr_result framebuffer_read_memory_pixel(sr_memory *memory,
                                                       const rdp_framebuffer_state *state,
                                                       uint32_t x, uint32_t y,
                                                       bool image_read,
                                                       rdp_memory_pixel *pixel)
{
    if (!pixel) return SR_ERROR_INVALID_ARGUMENT;
    pixel->color = (rdp_color){0, 0, 0, 0xe0u};
    pixel->coverage = 7u;
    if (!image_read) return SR_OK;
    const sr_result result = framebuffer_read_color(memory, state, x, y, &pixel->color);
    if (result != SR_OK) return result;
    pixel->coverage = (pixel->color.a >> 5) & 7u;
    return SR_OK;
}

static inline sr_result framebuffer_write_fill_pixel(sr_memory *memory, const rdp_framebuffer_state *state, uint32_t x, uint32_t y)
{
    if (!memory || !state || state->color_image.width == 0) return SR_OK;
    switch (state->color_image.size) {
    case RDP_SIZE_8BPP: {
        const uint32_t pixel = y * state->color_image.width + x;
        const uint32_t shift = ((state->color_image.address + pixel) & 3u) ^ 3u;
        const uint8_t value = (uint8_t)(state->fill_color >> (shift * 8u));
        sr_memory_write_u8(memory, state->color_image.address + pixel, value);
        return SR_OK;
    }
    case RDP_SIZE_16BPP:
        write_fill_pixel_16(memory, state, x, y);
        return SR_OK;
    case RDP_SIZE_32BPP:
        write_fill_pixel_32(memory, state, x, y);
        return SR_OK;
    default:
        return SR_ERROR_UNSUPPORTED;
    }
}

#endif
