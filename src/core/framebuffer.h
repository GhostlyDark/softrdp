#ifndef FRAMEBUFFER_H
#define FRAMEBUFFER_H

#include "rdp_memory.h"
#include "rdp_state.h"
#include "sr_scale.h"

typedef struct rdp_memory_pixel {
    rdp_color color;
    uint8_t coverage;
} rdp_memory_pixel;

/*
 * Where a pixel lives: an RDRAM address, already wrapped by mask_addr, at every
 * scale. Which SAMPLE of that pixel is a separate value, and the two together
 * pick a byte - see sr_sample_of and the _sample accessors.
 *
 * FB_SLOT_NONE marks a target that cannot be written at all (no RDRAM).
 */
#define FB_SLOT_NONE 0xffffffffu

static inline uint32_t framebuffer_pixel_bytes(rdp_texture_size size)
{
    return 1u << ((uint32_t)size - 1u);
}

/*
 * These take raster coordinates, which count scaled pixels. The frame buffer
 * pixel index derived from them is the HARDWARE pixel: it drives the 8bpp lane
 * split and the fill colour's halfword selection, both of which are properties
 * of the hardware pixel and not of the sample inside it.
 */
static inline uint32_t framebuffer_raster_pixel(const rdp_framebuffer_state *state,
                                                uint32_t x, uint32_t y)
{
    return sr_raster_to_pixel(y) * state->color_image.width + sr_raster_to_pixel(x);
}

static inline uint32_t framebuffer_slot(const sr_memory *memory,
                                        const rdp_framebuffer_state *state,
                                        uint32_t x, uint32_t y)
{
    if (!memory->rdram) return FB_SLOT_NONE;
    return mask_addr(memory, state->color_image.address +
                     framebuffer_raster_pixel(state, x, y) *
                     framebuffer_pixel_bytes(state->color_image.size));
}

static inline sr_result framebuffer_read_memory_address(sr_memory *memory,
                                                         rdp_texture_size size,
                                                         uint32_t slot,
                                                         bool image_read,
                                                         uint32_t sample,
                                                         rdp_memory_pixel *pixel)
{
    if (!pixel) return SR_ERROR_INVALID_ARGUMENT;
    pixel->color = (rdp_color){0, 0, 0, 0xe0u};
    pixel->coverage = 7u;
    if (!image_read || slot == FB_SLOT_NONE) return SR_OK;
    if (size == RDP_SIZE_8BPP) {
        const uint8_t value = sr_memory_read_u8_sample(memory, slot, sample);
        pixel->color = (rdp_color){value, value, value, 0xe0u};
        pixel->coverage = 7u;
    } else if (size == RDP_SIZE_16BPP) {
        const uint16_t value = sr_memory_read_be16_sample(memory, slot, sample);
        const uint8_t hidden =
            sr_memory_read_hidden_sample(memory, slot, value, sample);
        /* Coverage bit 2 rides in the stored LSB, bits 1:0 in the hidden
         * plane. Reading only the LSB would round a three-bit coverage to
         * "0 or 7", which misfires the blender's overflow test on edges. */
        const uint8_t coverage = (uint8_t)(((value & 1u) << 2) | hidden);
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
        const uint32_t value = sr_memory_read_be32_sample(memory, slot, sample);
        pixel->color = (rdp_color){(uint8_t)(value >> 24), (uint8_t)(value >> 16),
                                   (uint8_t)(value >> 8), (uint8_t)value & 0xe0u};
        pixel->coverage = (pixel->color.a >> 5) & 7u;
    } else return SR_ERROR_UNSUPPORTED;
    return SR_OK;
}

static inline sr_result framebuffer_write_color_address(sr_memory *memory,
                                                         rdp_texture_size size,
                                                         uint32_t slot,
                                                         uint32_t pixel_index,
                                                         uint32_t sample,
                                                         rdp_color color)
{
    if (slot == FB_SLOT_NONE) return SR_OK;
    switch (size) {
    case RDP_SIZE_8BPP:
        sr_memory_write_u8_sample(memory, slot,
                                  (pixel_index & 1u) ? color.g : color.r, sample);
        return SR_OK;
    case RDP_SIZE_16BPP:
        /* rgba5551 packing already carries coverage bit 2 in the LSB, since
         * the caller hands us alpha as (coverage << 5) | 0x1f. */
        sr_memory_write_be16_sample(memory, slot,
                                    pipeline_color_to_rgba5551(color), sample);
        sr_memory_write_hidden_sample(memory, slot,
                                      (uint8_t)((color.a >> 5) & 3u), sample);
        return SR_OK;
    case RDP_SIZE_32BPP:
        /* 32bpp stores coverage in the top three alpha bits and leaves the rest
         * zero. The caller's alpha is (coverage << 5) | 0x1f, where the low bits
         * only exist to carry coverage bit 2 into the 5551 LSB; storing them
         * here would put 0x1f in every written pixel's alpha byte. The read side
         * masks with the same 0xe0. */
        color.a &= 0xe0u;
        sr_memory_write_be32_sample(memory, slot,
                                    pipeline_color_to_rgba8888(color), sample);
        return SR_OK;
    default: return SR_ERROR_UNSUPPORTED;
    }
}

#include <stdbool.h>
#include <stdint.h>

/* Fills only the scanlines owned by this worker (absolute line y where
 * y % worker_stride == worker_offset). Pass offset 0 / stride 1 to fill all.
 * Takes raster coordinates. */
sr_result framebuffer_fill_rect(sr_memory *memory,
                                const rdp_framebuffer_state *state,
                                uint32_t x0,
                                uint32_t y0,
                                uint32_t x1,
                                uint32_t y1,
                                uint32_t worker_offset,
                                uint32_t worker_stride);

/*
 * Colour and coverage for one 16bpp pixel.
 *
 * Copy and fill do not run the coverage unit: the stored LSB is replicated into
 * the hidden bits, so the pixel reads back as fully covered or not at all. That
 * is why this exists alongside framebuffer_write_color_address, which takes its
 * coverage from the blended alpha instead.
 */
static inline bool framebuffer_store_rgba5551(sr_memory *memory, uint32_t slot,
                                              uint16_t value, uint32_t sample)
{
    if (slot == FB_SLOT_NONE) return false;
    sr_memory_write_be16_sample(memory, slot, value, sample);
    sr_memory_write_hidden_sample(memory, slot, (value & 1u) ? 3u : 0u, sample);
    return true;
}

static inline uint32_t framebuffer_load_raw(const sr_memory *memory,
                                            rdp_texture_size size, uint32_t slot,
                                            uint32_t sample)
{
    if (slot == FB_SLOT_NONE) return 0u;
    if (size == RDP_SIZE_32BPP) return sr_memory_read_be32_sample(memory, slot, sample);
    if (size == RDP_SIZE_8BPP) return sr_memory_read_u8_sample(memory, slot, sample);
    return sr_memory_read_be16_sample(memory, slot, sample);
}

/*
 * Every colour write goes through here rather than sr_memory_write_*_fast.
 * A direct RDRAM store reaches sample 0 only, so at a scale above 1 it leaves
 * the other samples of the pixel holding whatever was there before. With a
 * constant `size` this folds to the same single store, so routing through it
 * costs nothing.
 */
static inline void framebuffer_store_raw(sr_memory *memory, rdp_texture_size size,
                                         uint32_t slot, uint32_t value,
                                         uint32_t sample)
{
    if (slot == FB_SLOT_NONE) return;
    if (size == RDP_SIZE_32BPP) sr_memory_write_be32_sample(memory, slot, value, sample);
    else if (size == RDP_SIZE_8BPP)
        sr_memory_write_u8_sample(memory, slot, (uint8_t)value, sample);
    else sr_memory_write_be16_sample(memory, slot, (uint16_t)value, sample);
}

static inline bool write_fill_pixel_16(sr_memory *memory, const rdp_framebuffer_state *state, uint32_t x, uint32_t y)
{
    const uint32_t pixel = framebuffer_raster_pixel(state, x, y);
    const uint16_t value = (pixel & 1u) ? (uint16_t)state->fill_color : (uint16_t)(state->fill_color >> 16);
    return framebuffer_store_rgba5551(memory, framebuffer_slot(memory, state, x, y),
                                      value, sr_sample_of(x, y));
}

static inline bool write_fill_pixel_32(sr_memory *memory, const rdp_framebuffer_state *state, uint32_t x, uint32_t y)
{
    const uint32_t slot = framebuffer_slot(memory, state, x, y);
    if (slot == FB_SLOT_NONE) return false;
    framebuffer_store_raw(memory, RDP_SIZE_32BPP, slot, state->fill_color,
                          sr_sample_of(x, y));
    return true;
}

static inline sr_result framebuffer_write_rgba5551(sr_memory *memory, const rdp_framebuffer_state *state, uint32_t x, uint32_t y, uint16_t texel)
{
    if (!memory || !state || state->color_image.width == 0) return SR_OK;
    const uint32_t pixel = framebuffer_raster_pixel(state, x, y);
    const uint32_t slot = framebuffer_slot(memory, state, x, y);
    if (slot == FB_SLOT_NONE) return SR_OK;
    switch (state->color_image.size) {
    case RDP_SIZE_8BPP: {
        const rdp_color color = pipeline_rgba5551_to_color(texel);
        framebuffer_store_raw(memory, RDP_SIZE_8BPP, slot,
                              (pixel & 1u) ? color.g : color.r, sr_sample_of(x, y));
        return SR_OK;
    }
    case RDP_SIZE_16BPP:
        framebuffer_store_rgba5551(memory, slot, texel, sr_sample_of(x, y));
        return SR_OK;
    case RDP_SIZE_32BPP:
        framebuffer_store_raw(memory, RDP_SIZE_32BPP, slot,
            pipeline_color_to_rgba8888(pipeline_rgba5551_to_color(texel)),
            sr_sample_of(x, y));
        return SR_OK;
    default:
        return SR_ERROR_UNSUPPORTED;
    }
}

static inline sr_result framebuffer_write_color(sr_memory *memory, const rdp_framebuffer_state *state, uint32_t x, uint32_t y, rdp_color color)
{
    if (!memory || !state || state->color_image.width == 0) return SR_OK;
    const uint32_t pixel = framebuffer_raster_pixel(state, x, y);
    const uint32_t slot = framebuffer_slot(memory, state, x, y);
    if (slot == FB_SLOT_NONE) return SR_OK;
    switch (state->color_image.size) {
    /* The 8-bit framebuffer packs the red and green blender outputs on the
     * two pixel lanes.  This is observable for scratch images. */
    case RDP_SIZE_8BPP:
        framebuffer_store_raw(memory, RDP_SIZE_8BPP, slot,
                              (pixel & 1u) ? color.g : color.r, sr_sample_of(x, y));
        return SR_OK;
    case RDP_SIZE_16BPP:
        framebuffer_store_rgba5551(memory, slot, pipeline_color_to_rgba5551(color),
                                   sr_sample_of(x, y));
        return SR_OK;
    case RDP_SIZE_32BPP:
        framebuffer_store_raw(memory, RDP_SIZE_32BPP, slot,
                              pipeline_color_to_rgba8888(color), sr_sample_of(x, y));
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
    const uint32_t slot = framebuffer_slot(memory, state, x, y);
    if (slot == FB_SLOT_NONE) return SR_OK;
    if (state->color_image.size == RDP_SIZE_8BPP) {
        const uint8_t value = (uint8_t)framebuffer_load_raw(memory, RDP_SIZE_8BPP,
                                                            slot, sr_sample_of(x, y));
        *color = (rdp_color){ value, value, value, 0xe0u };
        return SR_OK;
    }
    if (state->color_image.size == RDP_SIZE_16BPP) {
        const uint16_t value = (uint16_t)framebuffer_load_raw(
            memory, RDP_SIZE_16BPP, slot, sr_sample_of(x, y));
        *color = pipeline_rgba5551_to_color(value);
        color->a &= 0xe0u;
        return SR_OK;
    }
    if (state->color_image.size == RDP_SIZE_32BPP) {
        const uint32_t value = framebuffer_load_raw(memory, RDP_SIZE_32BPP, slot,
                                                    sr_sample_of(x, y));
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
        /* Which byte of the fill word a pixel takes is a property of its RDRAM
         * address, so it stays keyed on the hardware pixel even when the pixel
         * itself is stored offscreen. */
        const uint32_t pixel = framebuffer_raster_pixel(state, x, y);
        const uint32_t shift = ((state->color_image.address + pixel) & 3u) ^ 3u;
        framebuffer_store_raw(memory, RDP_SIZE_8BPP,
                              framebuffer_slot(memory, state, x, y),
                              (uint8_t)(state->fill_color >> (shift * 8u)),
                              sr_sample_of(x, y));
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
