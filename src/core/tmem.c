/*
 * TMEM load paths adapted from CEN64 RDP.
 * Copyright (c) 2011-2023 Ryan Holtz
 * Copyright (c) 2026 Rupert Carmichael
 * Used under the BSD-3-Clause license.
 */

#include "tmem.h"

#include "rdp_commands.h"
#include "rdp_memory.h"

#include <string.h>

rdp_color tmem_rgba16_decode_table[UINT16_MAX + 1u];

void tmem_init(tmem_state *tmem)
{
    static bool decode_table_ready;
    if (!decode_table_ready) {
        for (uint32_t texel = 0; texel <= UINT16_MAX; texel++)
            tmem_rgba16_decode_table[texel] = pipeline_rgba5551_to_color((uint16_t)texel);
        decode_table_ready = true;
    }
    memset(tmem, 0, sizeof(*tmem));
}

/* LoadTile transfers complete 64-bit TMEM words. The source image size, not
 * the tile's later sampling size, determines how many texels fill a word. */
static uint32_t load_tile_padded_width(const rdp_command *cmd,
                                       uint32_t image_size)
{
    const uint32_t sl = cmd->decoded.load.sl >> 2;
    const uint32_t sh = cmd->decoded.load.sh >> 2;
    const uint32_t width = sh - sl + 1u;

    switch (image_size) {
    case RDP_SIZE_8BPP:  return (width + 7u) & ~7u;
    case RDP_SIZE_16BPP: return (width + 3u) & ~3u;
    case RDP_SIZE_32BPP: return (width + 1u) & ~1u;
    default:             return width;
    }
}

static sr_result load_8bpp_tile(tmem_state *tmem, sr_memory *memory,
                                const rdp_state *state, const rdp_tile *tile,
                                const rdp_command *cmd)
{
    const uint32_t sl = cmd->decoded.load.sl >> 2;
    const uint32_t tl = cmd->decoded.load.tl >> 2;
    const uint32_t sh = cmd->decoded.load.sh >> 2;
    const uint32_t th = cmd->decoded.load.th >> 2;
    if (sh < sl || th < tl) return SR_ERROR_INVALID_ARGUMENT;

    const uint32_t width = load_tile_padded_width(
        cmd, state->texture_image.size);
    const uint32_t height = th - tl + 1u;
    const uint32_t stride = tile->line;
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint8_t texel;
            const uint32_t src_pixel = (tl + y) * state->texture_image.width + sl + x;
            const uint32_t destination =
                (tile->tmem + y * stride + x) ^ ((y & 1u) ? 7u : 3u);
            if (!sr_memory_read_u8(memory, state->texture_image.address + src_pixel, &texel)) {
                return SR_ERROR_INVALID_ARGUMENT;
            }
            tmem->bytes[destination & 0xfffu] = texel;
        }
    }

    return SR_OK;
}

static bool tmem_write16(tmem_state *tmem, uint32_t addr, uint16_t value)
{
    if (!tmem || addr + 1u >= SR_TMEM_SIZE) {
        return false;
    }

    tmem_write_native16(tmem, addr, value);
    return true;
}

static sr_result load_16bpp_tile(tmem_state *tmem, sr_memory *memory, const rdp_state *state, const rdp_tile *tile, const rdp_command *cmd)
{
    const uint32_t sl = cmd->decoded.load.sl >> 2;
    const uint32_t tl = cmd->decoded.load.tl >> 2;
    const uint32_t sh = cmd->decoded.load.sh >> 2;
    const uint32_t th = cmd->decoded.load.th >> 2;

    if (sh < sl || th < tl) {
        return SR_ERROR_INVALID_ARGUMENT;
    }

    const uint32_t width = load_tile_padded_width(
        cmd, state->texture_image.size);
    const uint32_t height = th - tl + 1u;
    const uint32_t stride = tile->line;

    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint16_t texel;
            tmem_texel_address dst;
            const uint32_t src_pixel = (tl + y) * state->texture_image.width + (sl + x);
            const uint32_t src_addr = state->texture_image.address + src_pixel * 2u;

            if (!sr_memory_read_be16(memory, src_addr, &texel)) {
                return SR_ERROR_INVALID_ARGUMENT;
            }

            if (!tmem_resolve_rgba16_address_raw(tile, stride, x, y, &dst) ||
                !tmem_write16(tmem, dst.byte, texel)) {
                return SR_ERROR_INVALID_ARGUMENT;
            }
        }
    }

    return SR_OK;
}

static sr_result load_yuv16_tile(tmem_state *tmem, sr_memory *memory,
                                 const rdp_state *state, const rdp_tile *tile,
                                 const rdp_command *cmd)
{
    const uint32_t sl = cmd->decoded.load.sl >> 2;
    const uint32_t tl = cmd->decoded.load.tl >> 2;
    const uint32_t sh = cmd->decoded.load.sh >> 2;
    const uint32_t th = cmd->decoded.load.th >> 2;
    if (sh < sl || th < tl) return SR_ERROR_INVALID_ARGUMENT;
    const uint32_t width = load_tile_padded_width(
        cmd, state->texture_image.size);
    const uint32_t height = th - tl + 1u;
    const uint32_t stride = tile->line;

    for (uint32_t y = 0; y < height; y++) {
        const uint32_t row_xor = (y & 1u) ? 7u : 3u;
        for (uint32_t x = 0; x < width; x++) {
            uint16_t texel;
            const uint32_t src_pixel = (tl + y) * state->texture_image.width + sl + x;
            if (!sr_memory_read_be16(memory,
                                     state->texture_image.address + src_pixel * 2u,
                                     &texel))
                return SR_ERROR_INVALID_ARGUMENT;
            const uint32_t address = ((tile->tmem + y * stride + x) ^ row_xor) & 0x7ffu;
            tmem->bytes[address] = (uint8_t)(texel >> 8);
            tmem->bytes[address | 0x800u] = (uint8_t)texel;
        }
    }
    return SR_OK;
}

/* CEN64's load-block transfer expressed in SoftRDP's decoded byte units.
 * Work is intentionally in four-halfword (64-bit) groups: DXT changes the
 * word-lane XOR and may jump whole tile lines between those groups. */
static sr_result load_block(tmem_state *tmem, sr_memory *memory,
                            const rdp_state *state, rdp_tile *tile,
                            const rdp_command *cmd)
{
    const int32_t texels = (int32_t)cmd->decoded.load.sh -
                           (int32_t)cmd->decoded.load.sl + 1;
    if (texels <= 0 || texels > 2048) return SR_OK;
    if (state->texture_image.size == RDP_SIZE_4BPP) return SR_ERROR_UNSUPPORTED;

    uint32_t transfer_bytes = ((uint32_t)texels << state->texture_image.size) >> 1;
    const uint32_t groups = (transfer_bytes + 7u) >> 3;
    const uint32_t row_bytes =
        (state->texture_image.width << state->texture_image.size) >> 1;
    const uint32_t source_base = state->texture_image.address +
        (uint32_t)cmd->decoded.load.tl * row_bytes +
        ((cmd->decoded.load.sl << state->texture_image.size) >> 1);
    const uint32_t base_word = tile->tmem >> 1;
    const uint32_t line_groups = tile->line >> 3;
    const uint32_t dxt = cmd->decoded.load.dxt;
    uint32_t accumulator = 0;
    uint32_t previous_xor = dxt ? 0u : 1u;

    for (uint32_t group = 0; group < groups; group++) {
        const uint32_t word_xor = ((accumulator >> 11) & 1u) ? 3u : 1u;
        if (word_xor != previous_xor)
            group += line_groups;
        if (group >= groups) break;

        uint16_t source[4];
        for (uint32_t lane = 0; lane < 4u; lane++) {
            if (!sr_memory_read_be16(memory, source_base + (group * 4u + lane) * 2u,
                                     &source[lane]))
                return SR_ERROR_INVALID_ARGUMENT;
        }

        if (tile->format == RDP_FORMAT_YUV) {
            for (uint32_t pair = 0; pair < 2u; pair++) {
                const uint32_t address =
                    ((base_word + group * 2u + pair) ^ word_xor) & 0x3ffu;
                const uint16_t first = source[pair * 2u];
                const uint16_t second = source[pair * 2u + 1u];
                tmem->words[address] = (uint16_t)((first & 0xff00u) |
                                                  (second >> 8));
                tmem->words[address | 0x400u] =
                    (uint16_t)((first << 8) | (second & 0xffu));
            }
        } else if (tile->size == RDP_SIZE_32BPP) {
            for (uint32_t pair = 0; pair < 2u; pair++) {
                const uint32_t address =
                    ((base_word + group * 2u + pair) ^ word_xor) & 0x3ffu;
                tmem->words[address] = source[pair * 2u];
                tmem->words[address | 0x400u] = source[pair * 2u + 1u];
            }
        } else {
            for (uint32_t lane = 0; lane < 4u; lane++)
                tmem->words[((base_word + group * 4u + lane) ^ word_xor) & 0x7ffu] =
                    source[lane];
        }

        previous_xor = word_xor;
        accumulator += dxt;
    }
    tile->th = (uint16_t)(tile->tl + (accumulator >> 11));
    return SR_OK;
}

static sr_result load_tlut(tmem_state *tmem, sr_memory *memory,
                           const rdp_state *state, const rdp_tile *tile,
                           const rdp_command *cmd)
{
    const int32_t sl = (int32_t)cmd->decoded.load.sl >> 2;
    const int32_t sh = (int32_t)cmd->decoded.load.sh >> 2;
    if (sh < sl) return SR_OK;

    const uint32_t count = (uint32_t)(sh - sl + 1);
    const uint32_t size = state->texture_image.size;
    const uint32_t row_bytes = (state->texture_image.width << size) >> 1;
    const uint32_t source_base = state->texture_image.address +
        (cmd->decoded.load.tl >> 2) * row_bytes +
        ((cmd->decoded.load.sl << size) >> 3);
    uint32_t destination_word = tile->tmem >> 1;
    for (uint32_t i = 0; i < count; i++) {
        uint16_t entry;
        if (!sr_memory_read_be16(memory, source_base + i * 2u, &entry))
            return SR_ERROR_INVALID_ARGUMENT;
        if (destination_word + 3u >= SR_TMEM_SIZE / 2u) break;
        tmem->words[destination_word + 0u] = entry;
        tmem->words[destination_word + 1u] = entry;
        tmem->words[destination_word + 2u] = entry;
        tmem->words[destination_word + 3u] = entry;
        destination_word += 4u;
    }
    return SR_OK;
}

static sr_result load_rgba32_tile(tmem_state *tmem, sr_memory *memory, const rdp_state *state, const rdp_tile *tile, const rdp_command *cmd)
{
    const uint32_t sl = cmd->decoded.load.sl >> 2;
    const uint32_t tl = cmd->decoded.load.tl >> 2;
    const uint32_t sh = cmd->decoded.load.sh >> 2;
    const uint32_t th = cmd->decoded.load.th >> 2;

    if (sh < sl || th < tl) {
        return SR_ERROR_INVALID_ARGUMENT;
    }

    const uint32_t width = load_tile_padded_width(
        cmd, state->texture_image.size);
    const uint32_t height = th - tl + 1u;
    const uint32_t stride = tile->line;

    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t texel;
            tmem_texel_address dst;
            const uint32_t src_pixel = (tl + y) * state->texture_image.width + (sl + x);
            const uint32_t src_addr = state->texture_image.address + src_pixel * 4u;

            if (!sr_memory_read_be32(memory, src_addr, &texel)) {
                return SR_ERROR_INVALID_ARGUMENT;
            }

            if (!tmem_resolve_rgba32_address_raw(tile, stride, x, y, &dst) ||
                !tmem_write16(tmem, dst.byte, (uint16_t)(texel >> 16)) ||
                !tmem_write16(tmem, dst.byte2, (uint16_t)texel)) {
                return SR_ERROR_INVALID_ARGUMENT;
            }
        }
    }

    return SR_OK;
}

static sr_result tmem_load_tile_internal(tmem_state *tmem,
                                         sr_memory *memory,
                                         rdp_state *state,
                                         const rdp_command *cmd)
{
    if (!tmem || !memory || !state || !cmd) {
        return SR_ERROR_INVALID_ARGUMENT;
    }

    const uint32_t tile_index = cmd->decoded.load.tile_index;
    rdp_tile *tile = &state->tiles[tile_index];

    /* The RDP load edgewalker accepts inverted bounds. They produce no valid
     * spans, so the command is an empty load rather than an execution error.
     * Games use this naturally after clipping; rejecting it can skip a later
     * SyncFull and leave the emulated CPU waiting forever. */
    if (cmd->id != RDP_CMD_LOAD_BLOCK &&
        (cmd->decoded.load.sh < cmd->decoded.load.sl ||
         (cmd->id == RDP_CMD_LOAD_TILE &&
          cmd->decoded.load.th < cmd->decoded.load.tl))) {
        return SR_OK;
    }

    if (cmd->id == RDP_CMD_LOAD_TLUT) {
        return load_tlut(tmem, memory, state, tile, cmd);
    }

    if (cmd->id == RDP_CMD_LOAD_BLOCK) {
        /* LoadBlock transfers texel data into TMEM using the load tile's width.
        * A later render tile may interpret those same TMEM bytes using a
        * different format or texel size. */
        return load_block(tmem, memory, state, tile, cmd);
    }

    switch (state->texture_image.size) {
    case RDP_SIZE_8BPP:
        return load_8bpp_tile(tmem, memory, state, tile, cmd);
    case RDP_SIZE_16BPP:
        return tile->format == RDP_FORMAT_YUV
            ? load_yuv16_tile(tmem, memory, state, tile, cmd)
            : load_16bpp_tile(tmem, memory, state, tile, cmd);
    case RDP_SIZE_32BPP:
        return load_rgba32_tile(tmem, memory, state, tile, cmd);
    case RDP_SIZE_4BPP:
    default:
        return SR_ERROR_UNSUPPORTED;
    }
}

sr_result tmem_load_tile(tmem_state *tmem,
                         sr_memory *memory,
                         rdp_state *state,
                         const rdp_command *cmd)
{
    return tmem_load_tile_internal(tmem, memory, state, cmd);
}
