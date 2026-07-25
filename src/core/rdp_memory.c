#include "rdp_memory.h"

#include <stdlib.h>
#include <string.h>

void sr_memory_init(sr_memory *mem, const sr_host_interface *host)
{
    mem->rdram = host ? host->rdram : NULL;
    mem->rdram_size = host ? host->rdram_size : 0;
    mem->dmem = host ? host->dmem : NULL;

    /* One hidden byte per 16-bit word. mask_addr() wraps every address to
     * rdram_size, so `addr >> 1` lands in range by construction and the
     * per-pixel accessors need no bounds check of their own. Reallocated only
     * when the host hands us a differently sized RDRAM. */
    const uint32_t needed = mem->rdram_size >> 1;
    if (needed != mem->hidden_size) {
        free(mem->hidden);
        mem->hidden = needed ? (uint8_t *)malloc(needed) : NULL;
        mem->hidden_size = mem->hidden ? needed : 0u;
    }
    if (mem->hidden) memset(mem->hidden, SR_HIDDEN_CLEAN, mem->hidden_size);
}

void sr_memory_release(sr_memory *mem)
{
    if (!mem) return;
    free(mem->hidden);
    mem->hidden = NULL;
    mem->hidden_size = 0u;
}
