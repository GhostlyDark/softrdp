#ifndef RDP_MEMORY_H
#define RDP_MEMORY_H

#include "sr_host.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * RDRAM carries a ninth bit per byte that the RDP uses as a side plane: the low
 * two coverage bits of a 16bpp pixel and the low two bits of the depth delta
 * live there, with the third bit in the stored halfword itself. RGBA5551 has no
 * spare bit for them, so without this plane a three-bit coverage survives a
 * framebuffer round trip as one bit, and the resulting overflow test misfires
 * along polygon edges.
 *
 * This uses a parallel host array rather than genuine 9-bit memory: one byte per
 * 16-bit word, indexed by the logical word number (no halfword swap - the swap
 * applies to the data array only).
 */
#define SR_HIDDEN_CLEAN 4u

typedef struct sr_memory {
    uint8_t *rdram;
    uint32_t rdram_size;
    uint8_t *dmem;
    uint8_t *hidden;
    uint32_t hidden_size;
} sr_memory;

void sr_memory_init(sr_memory *mem, const sr_host_interface *host);
void sr_memory_release(sr_memory *mem);

static inline uint32_t mask_addr(const sr_memory *mem, uint32_t addr)
{
    return addr & (mem->rdram_size - 1u);
}

/*
 * `word` is the halfword already read from the same address. Memory the RDP
 * never wrote coverage to - CPU stores, DMA, a framebuffer the game cleared
 * itself - keeps the clean marker, and the low bits are reconstructed from the
 * stored LSB so such a pixel reads back consistently covered or not.
 *
 * A null plane (a caller that built sr_memory itself, or a failed allocation)
 * takes the same reconstruction path, which is the pre-hidden-plane behaviour.
 */
static inline uint8_t sr_memory_read_hidden_fast(const sr_memory *mem,
                                                 uint32_t addr, uint16_t word)
{
    const uint8_t *hidden = mem->hidden;
    if (!hidden) return (word & 1u) ? 3u : 0u;
    const uint8_t stored = hidden[addr >> 1];
    if (stored & SR_HIDDEN_CLEAN) return (word & 1u) ? 3u : 0u;
    return (uint8_t)(stored & 3u);
}

static inline void sr_memory_write_hidden_fast(sr_memory *mem, uint32_t addr,
                                               uint8_t value)
{
    if (mem->hidden) mem->hidden[addr >> 1] = (uint8_t)(value & 3u);
}

static inline bool sr_memory_read_u8(const sr_memory *mem, uint32_t addr, uint8_t *value)
{
    if (!mem || !mem->rdram || !value) return false;
    addr = mask_addr(mem, addr);
    *value = mem->rdram[addr ^ 3u];
    return true;
}

static inline bool sr_memory_read_be16(const sr_memory *mem, uint32_t addr, uint16_t *value)
{
    if (!mem || !mem->rdram || !value) return false;
    addr = mask_addr(mem, addr);
    *value = *(const uint16_t *)(const void *)&mem->rdram[addr ^ 2u];
    return true;
}

/*
 * mask_addr() bounds the first byte of an access; a 32-bit one touches four.
 * An address in the last three bytes of RDRAM therefore reads or writes past
 * the end - which is exactly what a texture load from the top of memory does.
 * The 8- and 16-bit accessors are safe on their own: their ^3 and ^2 keep the
 * access inside the aligned word the masked address already lands in.
 *
 * RDRAM wraps, so the bytes that fall off the end come from the start rather
 * than being clamped. The byte order below reproduces the native load in the
 * aligned path, which this renderer's x86 target makes little-endian.
 */
static inline bool sr_addr32_crosses_end(const sr_memory *mem, uint32_t addr)
{
    return addr + 4u > mem->rdram_size;
}

static inline uint32_t sr_read32_wrapped(const sr_memory *mem, uint32_t addr)
{
    return (uint32_t)mem->rdram[mask_addr(mem, addr)] |
           ((uint32_t)mem->rdram[mask_addr(mem, addr + 1u)] << 8) |
           ((uint32_t)mem->rdram[mask_addr(mem, addr + 2u)] << 16) |
           ((uint32_t)mem->rdram[mask_addr(mem, addr + 3u)] << 24);
}

static inline void sr_write32_wrapped(sr_memory *mem, uint32_t addr, uint32_t value)
{
    mem->rdram[mask_addr(mem, addr)] = (uint8_t)value;
    mem->rdram[mask_addr(mem, addr + 1u)] = (uint8_t)(value >> 8);
    mem->rdram[mask_addr(mem, addr + 2u)] = (uint8_t)(value >> 16);
    mem->rdram[mask_addr(mem, addr + 3u)] = (uint8_t)(value >> 24);
}

static inline bool sr_memory_read_be32(const sr_memory *mem, uint32_t addr, uint32_t *value)
{
    if (!mem || !mem->rdram || !value) return false;
    addr = mask_addr(mem, addr);
    *value = sr_addr32_crosses_end(mem, addr)
        ? sr_read32_wrapped(mem, addr)
        : *(const uint32_t *)(const void *)&mem->rdram[addr];
    return true;
}

static inline bool sr_memory_write_u8(sr_memory *mem, uint32_t addr, uint8_t value)
{
    if (!mem || !mem->rdram) return false;
    addr = mask_addr(mem, addr);
    mem->rdram[addr ^ 3u] = value;
    return true;
}

static inline bool sr_memory_write_be16(sr_memory *mem, uint32_t addr, uint16_t value)
{
    if (!mem || !mem->rdram) return false;
    addr = mask_addr(mem, addr);
    *(uint16_t *)(void *)&mem->rdram[addr ^ 2u] = value;
    return true;
}

static inline bool sr_memory_write_be32(sr_memory *mem, uint32_t addr, uint32_t value)
{
    if (!mem || !mem->rdram) return false;
    addr = mask_addr(mem, addr);
    if (sr_addr32_crosses_end(mem, addr)) {
        sr_write32_wrapped(mem, addr, value);
    } else {
        *(uint32_t *)(void *)&mem->rdram[addr] = value;
    }
    return true;
}

/* For addresses already wrapped by mask_addr() during packet setup. */
static inline uint8_t sr_memory_read_u8_fast(const sr_memory *mem, uint32_t addr)
{
    return mem->rdram[addr ^ 3u];
}

static inline uint16_t sr_memory_read_be16_fast(const sr_memory *mem, uint32_t addr)
{
    return *(const uint16_t *)(const void *)&mem->rdram[addr ^ 2u];
}

/*
 * Requires a four-byte aligned address, which every caller has by construction:
 * both the color image and the VI origin are aligned to their pixel size where
 * they are latched, so base + pixel * 4 cannot straddle the end of RDRAM. That
 * makes the bounds check the general accessors need unnecessary here, which
 * matters because these run once per pixel.
 */
static inline uint32_t sr_memory_read_be32_fast(const sr_memory *mem, uint32_t addr)
{
    return *(const uint32_t *)(const void *)&mem->rdram[addr];
}

static inline void sr_memory_write_u8_fast(sr_memory *mem, uint32_t addr, uint8_t value)
{
    mem->rdram[addr ^ 3u] = value;
}

static inline void sr_memory_write_be16_fast(sr_memory *mem, uint32_t addr, uint16_t value)
{
    *(uint16_t *)(void *)&mem->rdram[addr ^ 2u] = value;
}

/* Aligned, like sr_memory_read_be32_fast. */
static inline void sr_memory_write_be32_fast(sr_memory *mem, uint32_t addr, uint32_t value)
{
    *(uint32_t *)(void *)&mem->rdram[addr] = value;
}

#endif
