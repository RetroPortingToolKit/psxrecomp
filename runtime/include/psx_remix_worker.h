/* psx_remix_worker.h -- a thread that runs copied calls in order.
 *
 * Used while a remix package is active: one draws the depth
 * (psx_remix_depth.c), one may run the core (psx_remix.c). There is no thread
 * and no memory otherwise. One producer each: only wait() may be called by
 * another thread than the one that hands the calls over. Every function takes
 * NULL, a worker that is not there. */
#ifndef PSX_REMIX_WORKER_H
#define PSX_REMIX_WORKER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PsxRemixWorker PsxRemixWorker;
/* Runs one call on the worker. */
typedef void (*PsxRemixRunFn)(const void *call);

/* ring_bytes: a power of two. NULL when there is no memory or thread. */
PsxRemixWorker *psx_remix_worker_start(PsxRemixRunFn run, size_t ring_bytes);
/* Finish every call given so far, end the thread and free the worker. */
void psx_remix_worker_stop(PsxRemixWorker *w);

/* Room for a call of this size, 16-byte aligned, or NULL when it can never fit
 * or nothing runs. Waits while the ring is full. commit() hands it over. */
void *psx_remix_worker_begin(PsxRemixWorker *w, size_t bytes);
void psx_remix_worker_commit(PsxRemixWorker *w);
/* Start on what is there. Without it a sleeping worker lets some calls collect. */
void psx_remix_worker_wake(PsxRemixWorker *w);
/* The place after the last call handed over, and a wait until the worker has
 * passed it; the writes of those calls are then visible here. */
uint64_t psx_remix_worker_mark(PsxRemixWorker *w);
void psx_remix_worker_wait(PsxRemixWorker *w, uint64_t mark);
/* Return once every call has run. */
void psx_remix_worker_join(PsxRemixWorker *w);
/* A steady clock. */
double psx_remix_worker_clock_ms(void);

#ifdef __cplusplus
}
#endif
#endif
