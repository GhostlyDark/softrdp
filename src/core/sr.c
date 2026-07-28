#include "sr.h"

#include "rdp_commands.h"
#include "combiner.h"
#include "pipeline.h"
#include "rdp_memory.h"
#include "rdp_state.h"
#include "sr_threads.h"
#include "tmem.h"
#include "vi.h"

#include <stdlib.h>
#include <string.h>

struct sr_context {
    sr_host_interface host;
    sr_memory memory;
    rdp_state rdp;
    tmem_state tmem;
    vi_state vi;
    vi_scanout_plan vi_plan;
    bool vi_plan_prepared;
    sr_debug_stats debug;

    /* Command batch buffer (flushed at SYNC_FULL / sr_flush) */
    uint32_t *cmd_buffer;
    uint32_t cmd_buffer_words;
    uint32_t cmd_buffer_capacity;

    /* Framebuffer-into-texture read-after-write hazard tracking */
    uint32_t fb_addr;
    uint32_t fb_width;
    uint32_t fb_bpp;
    uint32_t fb_depth_addr;
    uint32_t tex_addr;
    uint32_t scissor_yhi;
    bool fb_color_write_pending;
    bool fb_depth_write_pending;
    bool fb_z_update;

    /* Secondary worker states are seeded on demand on first multi-threaded
     * dispatch, and thereafter updated in lockstep with the primary state by
     * having every worker replay every command in the batch. */
    bool workers_seeded;

    rdp_state rdp_worker[SR_THREADS_MAX];
    tmem_state tmem_worker[SR_THREADS_MAX];

    /* Stateful command reader */
    uint32_t cmd_words[SR_MAX_COMMAND_WORDS];
    uint32_t cmd_word_count;
    uint32_t cmd_words_loaded;
    uint32_t cmd_current_address;
    uint8_t cmd_id;
};

#define SR_STATE_SNAPSHOT_MAGIC 0x31535253u /* "SRS1" */
typedef struct sr_state_snapshot {
    uint32_t magic;
    uint32_t size;
    rdp_state rdp;
    tmem_state tmem;
} sr_state_snapshot;

/* SRS1 dumps made before chroma-key combiner state was retained. The new
 * fields were appended to rdp_state, so the old payload can be migrated
 * without interpreting its internal members. */
typedef struct sr_state_snapshot_legacy {
    uint32_t magic;
    uint32_t size;
    uint8_t rdp[offsetof(rdp_state, key_center)];
    tmem_state tmem;
} sr_state_snapshot_legacy;

#define DP_STATUS_XBUS_DMA 0x001u
#define DP_INTERRUPT 0x20u

static uint32_t read_reg(uint32_t *const *regs, uint32_t index)
{
    return regs[index] ? *regs[index] : 0;
}

size_t sr_state_snapshot_size(void)
{
    return sizeof(sr_state_snapshot);
}

sr_result sr_save_state(const sr_context *ctx, void *data, size_t size)
{
    if (!ctx || !data || size != sizeof(sr_state_snapshot)) return SR_ERROR_INVALID_ARGUMENT;
    sr_state_snapshot snapshot;
    memset(&snapshot, 0, sizeof(snapshot));
    snapshot.magic = SR_STATE_SNAPSHOT_MAGIC;
    snapshot.size = (uint32_t)sizeof(snapshot);
    snapshot.rdp = ctx->rdp;
    snapshot.tmem = ctx->tmem;
    memcpy(data, &snapshot, sizeof(snapshot));
    return SR_OK;
}

sr_result sr_load_state(sr_context *ctx, const void *data, size_t size)
{
    if (!ctx || !data) return SR_ERROR_INVALID_ARGUMENT;
    if (size == sizeof(sr_state_snapshot_legacy)) {
        sr_state_snapshot_legacy legacy;
        memcpy(&legacy, data, sizeof(legacy));
        if (legacy.magic != SR_STATE_SNAPSHOT_MAGIC || legacy.size != sizeof(legacy))
            return SR_ERROR_INVALID_ARGUMENT;
        memset(&ctx->rdp, 0, sizeof(ctx->rdp));
        memcpy(&ctx->rdp, legacy.rdp, sizeof(legacy.rdp));
        ctx->tmem = legacy.tmem;
        ctx->fb_z_update = ctx->rdp.other_modes.z_update;
        ctx->workers_seeded = false;
        pipeline_compile_cache_reset();
        return SR_OK;
    }
    if (size != sizeof(sr_state_snapshot)) return SR_ERROR_INVALID_ARGUMENT;
    sr_state_snapshot snapshot;
    memcpy(&snapshot, data, sizeof(snapshot));
    if (snapshot.magic != SR_STATE_SNAPSHOT_MAGIC || snapshot.size != sizeof(snapshot))
        return SR_ERROR_INVALID_ARGUMENT;
    ctx->rdp = snapshot.rdp;
    ctx->tmem = snapshot.tmem;
    ctx->fb_z_update = ctx->rdp.other_modes.z_update;
    ctx->workers_seeded = false;
    pipeline_compile_cache_reset();
    return SR_OK;
}

static void write_reg(uint32_t *const *regs, uint32_t index, uint32_t value)
{
    if (regs[index]) {
        *regs[index] = value;
    }
}

static void capture_texture_debug(sr_debug_stats *debug, const rdp_state *state,
                                  const rdp_command *cmd);

static sr_result execute_rdp_command(sr_context *ctx, rdp_command *cmd)
{
    sr_result result = rdp_decode_command(cmd);
    if (result == SR_OK)
        result = rdp_execute_command(&ctx->memory, &ctx->tmem, &ctx->rdp, cmd);
    if (result != SR_OK) {
        capture_texture_debug(&ctx->debug, &ctx->rdp, cmd);
        return result;
    }
    ctx->debug.color_image_format = (uint32_t)ctx->rdp.color_image.format;
    ctx->debug.color_image_size = (uint32_t)ctx->rdp.color_image.size;
    ctx->debug.color_image_width = ctx->rdp.color_image.width;
    ctx->debug.color_image_address = ctx->rdp.color_image.address;
    capture_texture_debug(&ctx->debug, &ctx->rdp, cmd);
    return SR_OK;
}

static bool read_command_word(const sr_context *ctx, bool xbus_dma, uint32_t word_index, uint32_t *word)
{
    if (xbus_dma) {
        const uint32_t byte_addr = (word_index & 0x3ffu) << 2;
        const uint8_t *dmem = ctx->host.dmem;
        if (!dmem || byte_addr + 3u >= SR_DMEM_SIZE) {
            return false;
        }

        *word = ((uint32_t)dmem[byte_addr ^ 3u] << 24) |
                ((uint32_t)dmem[(byte_addr + 1u) ^ 3u] << 16) |
                ((uint32_t)dmem[(byte_addr + 2u) ^ 3u] << 8) |
                ((uint32_t)dmem[(byte_addr + 3u) ^ 3u]);
        return true;
    }

    return sr_memory_read_be32(&ctx->memory, word_index << 2, word);
}

static void raise_dp_interrupt(sr_context *ctx)
{
    if (ctx->host.mi_intr_reg) {
        *ctx->host.mi_intr_reg |= DP_INTERRUPT;
    }
    if (ctx->host.raise_mi_interrupt) {
        ctx->host.raise_mi_interrupt(ctx->host.userdata);
    }
}

static void finish_rdp_list(sr_context *ctx)
{
    /* DPC_END is owned by the command producer and may change in the
     * SyncFull interrupt callback. Match the RDP/reference implementation:
     * acknowledge the list using the current END value, but never overwrite it.
     */
    const uint32_t end = read_reg(ctx->host.dp_regs, SR_DP_END);
    write_reg(ctx->host.dp_regs, SR_DP_START, end);
    write_reg(ctx->host.dp_regs, SR_DP_CURRENT, end);
}

typedef struct replay_job {
    sr_context *ctx;
    const uint32_t *words;
    uint32_t word_count;
    rdp_state *rdp[SR_THREADS_MAX];
    tmem_state *tmem[SR_THREADS_MAX];
    sr_result result[SR_THREADS_MAX];
} replay_job;

static void replay_run(void *user, uint32_t worker_id, uint32_t worker_count)
{
    replay_job *j = (replay_job *)user;
    sr_context *ctx = j->ctx;
    rdp_state *rdp = j->rdp[worker_id];
    tmem_state *tmem = j->tmem[worker_id];
    rdp->worker_offset = worker_id;
    rdp->worker_stride = worker_count;

    uint32_t word = 0u;
    const uint32_t end_word = j->word_count;
    sr_result result = SR_OK;

    while (word < end_word) {
        const uint32_t first_word = j->words[word];
        const uint8_t cid = (uint8_t)((first_word >> 24) & 0x3fu);
        const uint32_t wc = rdp_command_word_count((rdp_command_id)cid);
        if (wc == 0u || wc > SR_MAX_COMMAND_WORDS || word + wc > end_word) {
            break;
        }

        rdp_command cmd;
        cmd.id = (rdp_command_id)cid;
        cmd.word_count = (uint8_t)wc;
        for (uint32_t w = 0u; w < wc; w++)
            cmd.words[w] = j->words[word + w];
        word += wc;

        sr_result r;
        if (worker_id == 0u) {
            /* Lead worker owns the canonical state and debug side effects,
             * matching the single-threaded path exactly. */
            ctx->debug.last_command_id = (uint32_t)cid;
            r = execute_rdp_command(ctx, &cmd);
            ctx->debug.last_result = r;
        } else {
            r = rdp_decode_command(&cmd);
            if (r == SR_OK)
                r = rdp_execute_command(&ctx->memory, tmem, rdp, &cmd);
        }
        if (r != SR_OK)
            result = r;
    }
    j->result[worker_id] = result;
}

static bool cmdbuf_append(sr_context *ctx, const uint32_t *words, uint32_t count)
{
    if (ctx->cmd_buffer_words + count > ctx->cmd_buffer_capacity) {
        uint32_t cap = ctx->cmd_buffer_capacity ? ctx->cmd_buffer_capacity : 4096u;
        while (cap < ctx->cmd_buffer_words + count) cap *= 2u;
        uint32_t *grown = realloc(ctx->cmd_buffer, cap * sizeof(uint32_t));
        if (!grown) return false;
        ctx->cmd_buffer = grown;
        ctx->cmd_buffer_capacity = cap;
    }
    for (uint32_t w = 0u; w < count; w++)
        ctx->cmd_buffer[ctx->cmd_buffer_words + w] = words[w];
    ctx->cmd_buffer_words += count;
    return true;
}

static inline uint32_t image_bytes_per_pixel(rdp_texture_size size)
{
    switch (size) {
    case RDP_SIZE_8BPP: return 1u;
    case RDP_SIZE_16BPP: return 2u;
    case RDP_SIZE_32BPP: return 4u;
    default: return 0u;
    }
}

static void fb_note_draw(sr_context *ctx)
{
    ctx->fb_color_write_pending = true;
    if (ctx->fb_z_update) ctx->fb_depth_write_pending = true;
}

/* Height of the buffer, not of what has been drawn into it: the scissor is
 * the region the game declares it draws in, so the target is at least that
 * tall. Capped so a bogus scissor cannot widen the window arbitrarily. */
#define SR_FB_MAX_ROWS 512u

static bool tmem_load_needs_flush(const sr_context *ctx)
{
    const uint32_t mask = ctx->memory.rdram_size ? ctx->memory.rdram_size - 1u : 0u;
    uint32_t rows = ctx->scissor_yhi >> 2;
    if (rows == 0u) rows = 1u;
    if (rows > SR_FB_MAX_ROWS) rows = SR_FB_MAX_ROWS;

    if (ctx->fb_color_write_pending && ctx->fb_width != 0u && ctx->fb_bpp != 0u) {
        const uint32_t span = ctx->fb_width * rows * ctx->fb_bpp;
        if (((ctx->tex_addr - ctx->fb_addr) & mask) < span) return true;
    }
    if (ctx->fb_depth_write_pending && ctx->fb_width != 0u) {
        const uint32_t span = ctx->fb_width * rows * 2u;
        if (((ctx->tex_addr - ctx->fb_depth_addr) & mask) < span) return true;
    }
    return false;
}

/* Threaded batch replay. Commands accumulate into a batch buffer and are
 * replayed at SYNC_FULL. The replay is split across the worker pool: every
 * worker replays every command of every batch from its own rdp/tmem state (so
 * state stays consistent) and renders only its interleaved scanlines. In-order
 * replay preserves the temporal coupling between texture loads and later draws.
 *
 * Set to 0 to always replay serially. The dispatch also collapses on its own
 * when the pool has a single worker, so this switch is for isolating the
 * threading during debugging, not something a single-core machine needs.
 * Command buffering applies either way. */
#define SOFTRDP_THREADED_REPLAY 1

/* How wide to build the pool. The compile-time switch is a policy input here
 * rather than a second code path: with threading off the pool is simply built
 * one worker wide, which is the same shape a single-core machine produces, so
 * the dispatch below stays one code path for every configuration. */
static uint32_t replay_worker_count(void)
{
#if SOFTRDP_THREADED_REPLAY
    /* One worker per physical core. Hyperthread siblings share the cache and
     * the vector units the span loops lean on, and every worker additionally
     * replays the whole batch's setup work, so pairing workers onto one core
     * costs more in duplicated replay than it wins in occupancy. */
    return sr_threads_physical_cores();
#else
    return 1u;
#endif
}

/* Render the accumulated batch: replay it across the worker pool, then reset. */
static void cmdbuf_flush(sr_context *ctx)
{
    if (ctx->cmd_buffer_words == 0u) return;

    replay_job job;
    job.ctx = ctx;
    job.words = ctx->cmd_buffer;
    job.word_count = ctx->cmd_buffer_words;
    job.rdp[0] = &ctx->rdp;
    job.tmem[0] = &ctx->tmem;
    job.result[0] = SR_OK;

    sr_threads_init(replay_worker_count());
    const uint32_t workers = sr_threads_count();

    /* Seed the helper replicas once. Every worker then replays every command of
     * every batch from the same state, so they stay identical on their own.
     * Empty at one worker: there are no helpers, and worker 0 renders straight
     * from the canonical rdp/tmem installed above. */
    for (uint32_t i = 1u; i < workers; i++) {
        job.result[i] = SR_OK;
        if (!ctx->workers_seeded) {
            ctx->rdp_worker[i] = ctx->rdp;
            ctx->tmem_worker[i] = ctx->tmem;
        }
        job.rdp[i] = &ctx->rdp_worker[i];
        job.tmem[i] = &ctx->tmem_worker[i];
    }
    /* Only claim the replicas are seeded if there were any to seed, so the flag
     * keeps meaning "the helper replicas hold a valid copy". */
    if (workers > 1u) ctx->workers_seeded = true;

    /* Collapses to a direct call on the caller when the pool is one wide, so
     * this costs no events and no waits in the serial configurations. */
    sr_threads_run(replay_run, &job);

    /* replay_run leaves worker 0's split on the canonical state; restore the
     * whole-frame stride for anything reading rdp outside a replay. */
    ctx->rdp.worker_offset = 0u;
    ctx->rdp.worker_stride = 1u;
    for (uint32_t i = 0u; i < workers; i++)
        if (job.result[i] != SR_OK) ctx->debug.last_result = job.result[i];

    ctx->cmd_buffer_words = 0u;
    ctx->fb_color_write_pending = false;
    ctx->fb_depth_write_pending = false;
}

static bool hazard_track(sr_context *ctx, const rdp_command *cmd)
{
    switch (cmd->id) {
    case RDP_CMD_SET_COLOR_IMAGE: {
        /* Switching render targets is itself a flush point; that is what lets a
         * single tracked framebuffer suffice, since pending writes then always
         * belong to the current target. */
        const uint32_t addr = cmd->decoded.set_color_image.address;
        const uint32_t width = cmd->decoded.set_color_image.width;
        const uint32_t bpp = image_bytes_per_pixel(cmd->decoded.set_color_image.size);
        const bool changed = addr != ctx->fb_addr || width != ctx->fb_width ||
                             bpp != ctx->fb_bpp;
        ctx->fb_addr = addr;
        ctx->fb_width = width;
        ctx->fb_bpp = bpp;
        return changed;
    }
    case RDP_CMD_SET_TEXTURE_IMAGE:
        ctx->tex_addr = cmd->decoded.set_texture_image.address;
        return false;
    case RDP_CMD_SET_MASK_IMAGE:
        ctx->fb_depth_addr = cmd->decoded.set_mask_image.address;
        return false;
    case RDP_CMD_SET_SCISSOR:
        ctx->scissor_yhi = cmd->decoded.set_scissor.y1;
        return false;
    case RDP_CMD_SET_OTHER_MODES:
        ctx->fb_z_update = cmd->decoded.set_other_modes.z_update;
        return false;

    case RDP_CMD_FILL_TRIANGLE:
    case RDP_CMD_FILL_ZBUFFER_TRIANGLE:
    case RDP_CMD_TEXTURE_TRIANGLE:
    case RDP_CMD_TEXTURE_ZBUFFER_TRIANGLE:
    case RDP_CMD_SHADE_TRIANGLE:
    case RDP_CMD_SHADE_ZBUFFER_TRIANGLE:
    case RDP_CMD_SHADE_TEXTURE_TRIANGLE:
    case RDP_CMD_SHADE_TEXTURE_ZBUFFER_TRIANGLE:
    case RDP_CMD_TEXTURE_RECTANGLE:
    case RDP_CMD_TEXTURE_RECTANGLE_FLIP:
    case RDP_CMD_FILL_RECTANGLE:
        fb_note_draw(ctx);
        return false;

    case RDP_CMD_LOAD_TILE:
    case RDP_CMD_LOAD_BLOCK:
    case RDP_CMD_LOAD_TLUT:
        return tmem_load_needs_flush(ctx);

    default:
        return false;
    }
}

static void rdp_state_init(rdp_state *state)
{
    memset(state, 0, sizeof(*state));

    state->color_image.format = RDP_FORMAT_RGBA;
    state->color_image.size = RDP_SIZE_16BPP;
    state->color_image.width = 320;

    state->texture_image.format = RDP_FORMAT_RGBA;
    state->texture_image.size = RDP_SIZE_16BPP;
    state->texture_image.width = 1;

    state->scissor_x1 = 640u << 2;
    state->scissor_y1 = 480u << 2;
    state->worker_offset = 0u;
    state->worker_stride = 1u;
    state->other_modes.cycle_type = RDP_CYCLE_1;
    rdp_combiner_make_passthrough(&state->combiner,
                                  RDP_COMBINER_TEXEL0_RGB,
                                  RDP_COMBINER_TEXEL0_ALPHA);
}

static void capture_texture_debug(sr_debug_stats *debug, const rdp_state *state, const rdp_command *cmd)
{
    if (!debug || !state || !cmd) {
        return;
    }

    uint32_t tile_index = 0;
    debug->last_texture_image_format = (uint32_t)state->texture_image.format;
    debug->last_texture_image_size = (uint32_t)state->texture_image.size;
    debug->last_texture_image_width = state->texture_image.width;
    debug->last_texture_image_address = state->texture_image.address;
    debug->last_load_sl = 0;
    debug->last_load_tl = 0;
    debug->last_load_sh = 0;
    debug->last_load_th = 0;
    debug->last_rect_s0 = 0;
    debug->last_rect_t0 = 0;
    debug->last_rect_dsdx = 0;
    debug->last_rect_dtdy = 0;

    switch (cmd->id) {
    case RDP_CMD_LOAD_TLUT:
    case RDP_CMD_LOAD_BLOCK:
    case RDP_CMD_LOAD_TILE:
        tile_index = cmd->decoded.load.tile_index;
        debug->last_load_sl = cmd->decoded.load.sl;
        debug->last_load_tl = cmd->decoded.load.tl;
        debug->last_load_sh = cmd->decoded.load.sh;
        debug->last_load_th = cmd->decoded.load.th;
        break;
    case RDP_CMD_TEXTURE_RECTANGLE:
    case RDP_CMD_TEXTURE_RECTANGLE_FLIP:
        tile_index = cmd->decoded.rect.tile_index;
        debug->last_rect_s0 = cmd->decoded.rect.s0;
        debug->last_rect_t0 = cmd->decoded.rect.t0;
        debug->last_rect_dsdx = cmd->decoded.rect.dsdx;
        debug->last_rect_dtdy = cmd->decoded.rect.dtdy;
        break;
    case RDP_CMD_TEXTURE_TRIANGLE:
    case RDP_CMD_TEXTURE_ZBUFFER_TRIANGLE:
    case RDP_CMD_SHADE_TEXTURE_TRIANGLE:
    case RDP_CMD_SHADE_TEXTURE_ZBUFFER_TRIANGLE:
        tile_index = cmd->decoded.triangle.position.tile & 7u;
        break;
    default:
        return;
    }

    tile_index &= 7u;
    const rdp_tile *tile = &state->tiles[tile_index];
    debug->last_tile_index = tile_index;
    debug->last_tile_format = (uint32_t)tile->format;
    debug->last_tile_size = (uint32_t)tile->size;
    debug->last_tile_tmem = tile->tmem;
    debug->last_tile_line = tile->line;
    debug->last_tile_sl = tile->sl;
    debug->last_tile_tl = tile->tl;
    debug->last_tile_sh = tile->sh;
    debug->last_tile_th = tile->th;
}

/* Live renderer contexts. The worker pool is process-wide but exists only to
 * serve them, so it is torn down with the last one. This counts create/destroy
 * pairs - e.g. a plugin rebuilding its context on ROM switch - not concurrent
 * use; a context is not thread-safe to begin with. */
static uint32_t g_live_contexts;

sr_context *sr_create(const sr_host_interface *host)
{
    sr_context *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        return NULL;
    }

    sr_set_host(ctx, host);
    rdp_state_init(&ctx->rdp);
    tmem_init(&ctx->tmem);
    vi_init(&ctx->vi);
    ctx->scissor_yhi = 480u << 2;  /* matches rdp_state_init's scissor default */
    pipeline_compile_cache_reset();
    g_live_contexts++;
    return ctx;
}

void sr_flush(sr_context *ctx)
{
    if (!ctx) return;
    cmdbuf_flush(ctx);
}

void sr_destroy(sr_context *ctx)
{
    if (!ctx) return;
    free(ctx->cmd_buffer);
    sr_memory_release(&ctx->memory);
    free(ctx);

    /* Join the workers once nothing is left to render. Letting them run to
     * process exit is survivable on Windows, but this code ships as a plugin
     * that the host can unload: a worker parked in a library that has just been
     * unmapped takes the process down on the next plugin swap. */
    if (g_live_contexts > 0u && --g_live_contexts == 0u)
        sr_threads_shutdown();
}

void sr_set_host(sr_context *ctx, const sr_host_interface *host)
{
    if (!ctx) {
        return;
    }

    if (host) {
        ctx->host = *host;
    } else {
        memset(&ctx->host, 0, sizeof(ctx->host));
    }

    sr_memory_init(&ctx->memory, &ctx->host);
}

static sr_result sr_process_rdp_list_internal(sr_context *ctx)
{
    uint32_t current;
    uint32_t end;
    bool xbus_dma;

    current = read_reg(ctx->host.dp_regs, SR_DP_CURRENT) & ~7u;
    end = read_reg(ctx->host.dp_regs, SR_DP_END) & ~7u;
    xbus_dma = (read_reg(ctx->host.dp_regs, SR_DP_STATUS) & DP_STATUS_XBUS_DMA) != 0;
    ctx->debug.last_list_current = current;
    ctx->debug.last_list_end = end;
    ctx->debug.last_list_bytes = end > current ? end - current : 0u;
    ctx->debug.last_command_address = current;
    ctx->debug.last_command_id = 0u;
    ctx->debug.last_result = SR_OK;

    if (end <= current) {
        return SR_OK;
    }

    /* Accumulate complete commands into the batch buffer; the stateful reader
     * carries a command split across list boundaries. Rendering is deferred to
     * cmdbuf_flush, triggered by SYNC_FULL (or an explicit sr_flush). */
    while (current < end) {
        if (ctx->cmd_words_loaded == 0) {
            uint32_t first_word = 0;
            if (!read_command_word(ctx, xbus_dma, current >> 2, &first_word)) {
                ctx->debug.last_command_address = current;
                ctx->debug.last_result = SR_ERROR_BAD_COMMAND;
                finish_rdp_list(ctx);
                return SR_ERROR_BAD_COMMAND;
            }

            ctx->cmd_id = (uint8_t)((first_word >> 24) & 0x3fu);
            ctx->cmd_word_count = rdp_command_word_count((rdp_command_id)ctx->cmd_id);
            if (ctx->cmd_word_count == 0 || ctx->cmd_word_count > SR_MAX_COMMAND_WORDS) {
                ctx->debug.last_result = SR_ERROR_BAD_COMMAND;
                finish_rdp_list(ctx);
                return SR_ERROR_BAD_COMMAND;
            }

            ctx->cmd_words[0] = first_word;
            ctx->cmd_words_loaded = 1;
            ctx->cmd_current_address = current;
            ctx->debug.last_command_address = ctx->cmd_current_address;
            ctx->debug.last_command_id = (uint32_t)ctx->cmd_id;
            current += 4u;
        }

        while (ctx->cmd_words_loaded < ctx->cmd_word_count) {
            if (current >= end) {
                /* Command is truncated in this list. Wait for the next list. */
                finish_rdp_list(ctx);
                return SR_OK;
            }

            uint32_t word = 0;
            if (!read_command_word(ctx, xbus_dma, current >> 2, &word)) {
                ctx->debug.last_result = SR_ERROR_BAD_COMMAND;
                finish_rdp_list(ctx);
                return SR_ERROR_BAD_COMMAND;
            }

            ctx->cmd_words[ctx->cmd_words_loaded++] = word;
            current += 4u;
        }

        const rdp_command_id id = (rdp_command_id)ctx->cmd_id;

        /* Decode a copy purely to inspect it: hazard tracking must see the
         * command before it is buffered, since the workers only execute it at
         * flush time. */
        rdp_command probe;
        probe.id = id;
        probe.word_count = (uint8_t)ctx->cmd_word_count;
        memcpy(probe.words, ctx->cmd_words, ctx->cmd_word_count * sizeof(uint32_t));
        if (rdp_decode_command(&probe) == SR_OK && hazard_track(ctx, &probe)) {
            cmdbuf_flush(ctx);
        }

        if (!cmdbuf_append(ctx, ctx->cmd_words, ctx->cmd_word_count)) {
            /* Out of memory: render what we have to bound the buffer, then
             * retry the append. */
            cmdbuf_flush(ctx);
            if (!cmdbuf_append(ctx, ctx->cmd_words, ctx->cmd_word_count)) {
                ctx->cmd_words_loaded = 0;
                ctx->debug.last_result = SR_ERROR_INVALID_ARGUMENT;
                finish_rdp_list(ctx);
                return SR_ERROR_INVALID_ARGUMENT;
            }
        }
        ctx->cmd_words_loaded = 0;

        if (id == RDP_CMD_SYNC_FULL) {
            /* SYNC_FULL is the LOW-profile flush point: render the batch, then
             * raise the interrupt so the CPU sees completed rendering. */
            cmdbuf_flush(ctx);
            raise_dp_interrupt(ctx);
        }
    }

    finish_rdp_list(ctx);
    return SR_OK;
}

sr_result sr_process_rdp_list(sr_context *ctx)
{
    if (!ctx) {
        return SR_ERROR_INVALID_ARGUMENT;
    }

    sr_result result = sr_process_rdp_list_internal(ctx);
    if (result == SR_OK) {
        vi_latch_registers(&ctx->vi, &ctx->host);
    }

    return result;
}

sr_result sr_update_screen(sr_context *ctx, sr_framebuffer *out)
{
    if (!ctx || !out) {
        return SR_ERROR_INVALID_ARGUMENT;
    }

    if (!ctx->vi_plan_prepared) {
        vi_latch_registers(&ctx->vi, &ctx->host);
        vi_build_scanout_plan(&ctx->vi, &ctx->memory, &ctx->vi_plan);
    }
    ctx->vi_plan_prepared = false;

    sr_result result = vi_execute_scanout(&ctx->vi_plan, &ctx->memory, out);

    return result;
}

sr_result sr_get_vi_frame_info(sr_context *ctx, sr_vi_frame_info *info)
{
    if (!ctx || !info) return SR_ERROR_INVALID_ARGUMENT;
    vi_latch_registers(&ctx->vi, &ctx->host);
    vi_build_scanout_plan(&ctx->vi, &ctx->memory, &ctx->vi_plan);
    ctx->vi_plan_prepared = true;
    info->width = ctx->vi_plan.output_width;
    info->height = ctx->vi_plan.output_height;
    info->display_width = ctx->vi_plan.display_width;
    info->display_height = ctx->vi_plan.display_height;
    info->display = ctx->vi_plan.state == VI_SCANOUT_READY;
    info->hold = ctx->vi_plan.state == VI_SCANOUT_HOLD ||
                 ctx->vi_plan.state == VI_SCANOUT_INVALID_MEMORY;
    return SR_OK;
}

sr_debug_stats sr_get_debug_stats(const sr_context *ctx)
{
    sr_debug_stats stats = {0};

    if (ctx) {
        stats = ctx->debug;
    }

    return stats;
}
