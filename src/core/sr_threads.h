#ifndef SR_THREADS_H
#define SR_THREADS_H

#include <stdint.h>

/* Persistent worker pool for scanline-parallel rendering. The platform
 * threading API (Win32) is confined to sr_threads.c; the rest of the core
 * calls only this interface. Workers are created once and reused for every
 * dispatch, so there is no per-primitive thread creation cost. */

/* Hard upper bound on workers, whatever the machine reports. Also sizes the
 * per-worker replica arrays in sr.c, so raising it costs memory in every
 * renderer context. Past roughly this width the batch replay each worker
 * duplicates (texture loads, primitive compiles, edge walking over every
 * scanline) outweighs what another core adds. */
#define SR_THREADS_MAX 12u

/* Idempotent. Creates worker_count workers (clamped to [1, SR_THREADS_MAX]) on
 * first call; later calls are no-ops. Worker 0 always runs on the caller. */
void sr_threads_init(uint32_t worker_count);

/* Number of workers the pool dispatches to (1 if uninitialized). */
uint32_t sr_threads_count(void);

/* Physical cores, counting SMT/hyperthread siblings on one core only once.
 * Returns 1 if the topology cannot be queried - never a logical-CPU count, so
 * a failed query degrades to single-threaded rather than oversubscribing. */
uint32_t sr_threads_physical_cores(void);

/* Run fn on every worker id in [0, count) and block until all return. Worker 0
 * executes on the calling thread. fn must be reentrant across workers: the
 * common ctx is shared read-only and any writes must target worker-disjoint
 * memory. */
void sr_threads_run(void (*fn)(void *ctx, uint32_t id, uint32_t count),
                    void *ctx);

#endif
