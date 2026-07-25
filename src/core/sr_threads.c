#include "sr_threads.h"

/* Win32 threading is isolated to this translation unit. */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

typedef struct sr_worker {
    HANDLE thread;
    HANDLE start;   /* auto-reset: signalled to release the worker */
    HANDLE done;    /* auto-reset: signalled when the worker finishes */
    uint32_t id;
} sr_worker;

static struct {
    sr_worker workers[SR_THREADS_MAX];  /* index 0 unused: worker 0 is the caller */
    uint32_t count;
    volatile LONG shutting_down;
    void (*fn)(void *, uint32_t, uint32_t);
    void *ctx;
} g_pool;

static DWORD WINAPI worker_main(LPVOID param)
{
    sr_worker *w = (sr_worker *)param;
    for (;;) {
        WaitForSingleObject(w->start, INFINITE);
        if (g_pool.shutting_down) {
            SetEvent(w->done);
            return 0;
        }
        /* g_pool.fn/ctx were published before start was signalled; the event
         * wait is an acquire barrier, so they are visible here. */
        g_pool.fn(g_pool.ctx, w->id, g_pool.count);
        SetEvent(w->done);
    }
}

void sr_threads_init(uint32_t worker_count)
{
    if (g_pool.count != 0u) return;  /* already initialised */
    if (worker_count < 1u) worker_count = 1u;
    if (worker_count > SR_THREADS_MAX) worker_count = SR_THREADS_MAX;

    /* Helper threads carry ids 1..count-1; worker 0 runs on the caller. */
    for (uint32_t i = 1u; i < worker_count; i++) {
        sr_worker *w = &g_pool.workers[i];
        w->id = i;
        w->start = CreateEvent(NULL, FALSE, FALSE, NULL);
        w->done = CreateEvent(NULL, FALSE, FALSE, NULL);
        if (!w->start || !w->done) {
            worker_count = i;  /* fall back to what we successfully built */
            break;
        }
        w->thread = CreateThread(NULL, 0, worker_main, w, 0, NULL);
        if (!w->thread) {
            CloseHandle(w->start);
            CloseHandle(w->done);
            worker_count = i;
            break;
        }
    }
    g_pool.count = worker_count;
}

uint32_t sr_threads_count(void)
{
    return g_pool.count == 0u ? 1u : g_pool.count;
}

void sr_threads_run(void (*fn)(void *ctx, uint32_t id, uint32_t count),
                    void *ctx)
{
    const uint32_t count = g_pool.count;
    if (count <= 1u) {
        fn(ctx, 0u, 1u);
        return;
    }

    g_pool.fn = fn;
    g_pool.ctx = ctx;

    /* Release helpers, run our own share, then wait for helpers to finish. */
    for (uint32_t i = 1u; i < count; i++)
        SetEvent(g_pool.workers[i].start);

    fn(ctx, 0u, count);

    for (uint32_t i = 1u; i < count; i++)
        WaitForSingleObject(g_pool.workers[i].done, INFINITE);
}
