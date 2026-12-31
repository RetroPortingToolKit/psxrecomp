/* psx_remix_worker.h -- one thread that runs copied calls in order.
 *
 * Used by psx_remix_depth.c while a remix package is active; there is no
 * thread and no memory otherwise. One producer: every function here is called
 * by one thread at a time, the one that draws. */
#ifndef PSX_REMIX_WORKER_H
#define PSX_REMIX_WORKER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Runs one call on the worker. */
typedef void (*PsxRemixRunFn)(const void *call);

/* ring_bytes: a power of two. Returns 0 when there is no memory or thread. */
int psx_remix_worker_start(PsxRemixRunFn run, size_t ring_bytes);
/* Finish every call given so far and end the thread. Safe when not running. */
void psx_remix_worker_stop(void);

/* Room for a call of this size, 16-byte aligned, or NULL when it can never fit
 * or nothing runs. Waits while the ring is full. commit() hands it over. */
void *psx_remix_worker_begin(size_t bytes);
void psx_remix_worker_commit(void);
/* Start on what is there. Without it a sleeping worker lets some calls collect. */
void psx_remix_worker_wake(void);
/* Return once every call has run; its writes are then visible here. */
void psx_remix_worker_join(void);

#ifdef __cplusplus
}
#endif
#endif
