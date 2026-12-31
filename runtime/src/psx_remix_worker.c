/* psx_remix_worker.c -- a thread that runs copied calls in order.
 *
 * A single-producer, single-consumer ring of bytes. head and tail count bytes
 * and never wrap; a call is never split across the end of the ring. The lock
 * guards sleeping and waking only. A sleeper announces itself before it looks
 * at the counters again, and the other side moves its counter before it looks
 * for a sleeper, so no wake is lost. */
#include "psx_remix_worker.h"

#include <stdatomic.h>
#include <stdlib.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef SRWLOCK Lock;
typedef CONDITION_VARIABLE Cond;
typedef HANDLE Thread;
static void sync_init(Lock *l, Cond *a, Cond *b) {
    InitializeSRWLock(l);
    InitializeConditionVariable(a);
    InitializeConditionVariable(b);
}
static void sync_free(Lock *l, Cond *a, Cond *b) { (void)l; (void)a; (void)b; }
static void lock(Lock *l) { AcquireSRWLockExclusive(l); }
static void unlock(Lock *l) { ReleaseSRWLockExclusive(l); }
static void wait_on(Cond *c, Lock *l) { SleepConditionVariableSRW(c, l, INFINITE, 0); }
static void signal_to(Cond *c) { WakeAllConditionVariable(c); }
double psx_remix_worker_clock_ms(void) {
    LARGE_INTEGER now, rate;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&rate);
    return (double)now.QuadPart * 1e3 / (double)rate.QuadPart;
}
#else
#include <pthread.h>
#include <time.h>
#ifdef __APPLE__
#include <pthread/qos.h>
#endif
typedef pthread_mutex_t Lock;
typedef pthread_cond_t Cond;
typedef pthread_t Thread;
static void sync_init(Lock *l, Cond *a, Cond *b) {
    pthread_mutex_init(l, NULL);
    pthread_cond_init(a, NULL);
    pthread_cond_init(b, NULL);
}
static void sync_free(Lock *l, Cond *a, Cond *b) {
    pthread_cond_destroy(b);
    pthread_cond_destroy(a);
    pthread_mutex_destroy(l);
}
static void lock(Lock *l) { pthread_mutex_lock(l); }
static void unlock(Lock *l) { pthread_mutex_unlock(l); }
static void wait_on(Cond *c, Lock *l) { pthread_cond_wait(c, l); }
static void signal_to(Cond *c) { pthread_cond_broadcast(c); }
double psx_remix_worker_clock_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec * 1e3 + (double)now.tv_nsec / 1e6;
}
#endif

#define ALIGN 16u
#define COLLECT 16384u             /* bytes that wake a sleeping worker */
typedef struct Header { uint32_t bytes, skip; } Header;   /* skip: the unused end of the ring */

struct PsxRemixWorker {
    PsxRemixRunFn run;
    unsigned char *ring;
    size_t size;
    uint64_t next;                 /* the producer's: the end of the call being written */
    _Atomic uint64_t head, tail;
    atomic_int asleep, waiting, quit;
    Lock guard;
    Cond wake, done;
    Thread thread;
};

static void work(PsxRemixWorker *w) {
    uint64_t tail = 0;
    for (;;) {
        if (atomic_load(&w->head) == tail) {
            lock(&w->guard);
            atomic_store(&w->asleep, 1);
            while (atomic_load(&w->head) == tail && !atomic_load(&w->quit))
                wait_on(&w->wake, &w->guard);
            atomic_store(&w->asleep, 0);
            unlock(&w->guard);
            if (atomic_load(&w->head) == tail) return;    /* asked to quit, all done */
        }
        const Header *h = (const Header *)(w->ring + (tail & (w->size - 1)));
        if (!h->skip) w->run((const unsigned char *)h + ALIGN);
        tail += h->bytes;
        atomic_store(&w->tail, tail);
        if (atomic_load(&w->waiting)) {
            lock(&w->guard);
            signal_to(&w->done);
            unlock(&w->guard);
        }
    }
}

#ifdef _WIN32
static DWORD WINAPI thread_main(LPVOID user) { work((PsxRemixWorker *)user); return 0; }
#else
static void *thread_main(void *user) {
#ifdef __APPLE__
    /* The picture waits for this thread: keep it off the efficiency cores. */
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    work((PsxRemixWorker *)user);
    return NULL;
}
#endif

static void worker_free(PsxRemixWorker *w) {
    sync_free(&w->guard, &w->wake, &w->done);
    free(w->ring);
    free(w);
}

PsxRemixWorker *psx_remix_worker_start(PsxRemixRunFn run, size_t ring_bytes) {
    PsxRemixWorker *w = (PsxRemixWorker *)calloc(1, sizeof(*w));
    if (!w) return NULL;
    sync_init(&w->guard, &w->wake, &w->done);
    w->ring = (unsigned char *)malloc(ring_bytes);
    w->run = run;
    w->size = ring_bytes;
    int running = 0;
    if (w->ring) {
#ifdef _WIN32
        w->thread = CreateThread(NULL, 0, thread_main, w, 0, NULL);
        running = w->thread != NULL;
#else
        running = pthread_create(&w->thread, NULL, thread_main, w) == 0;
#endif
    }
    if (running) return w;
    worker_free(w);
    return NULL;
}

void psx_remix_worker_stop(PsxRemixWorker *w) {
    if (!w) return;
    lock(&w->guard);
    atomic_store(&w->quit, 1);
    signal_to(&w->wake);
    unlock(&w->guard);
#ifdef _WIN32
    WaitForSingleObject(w->thread, INFINITE);
    CloseHandle(w->thread);
#else
    pthread_join(w->thread, NULL);
#endif
    worker_free(w);
}

void psx_remix_worker_wake(PsxRemixWorker *w) {
    if (!w || !atomic_load(&w->asleep)) return;
    lock(&w->guard);
    signal_to(&w->wake);
    unlock(&w->guard);
}

uint64_t psx_remix_worker_mark(PsxRemixWorker *w) { return w ? atomic_load(&w->head) : 0; }

void psx_remix_worker_wait(PsxRemixWorker *w, uint64_t mark) {
    if (!w || atomic_load(&w->tail) >= mark) return;
    psx_remix_worker_wake(w);
    lock(&w->guard);
    atomic_fetch_add(&w->waiting, 1);
    while (atomic_load(&w->tail) < mark) wait_on(&w->done, &w->guard);
    atomic_fetch_sub(&w->waiting, 1);
    unlock(&w->guard);
}

void psx_remix_worker_join(PsxRemixWorker *w) {
    psx_remix_worker_wait(w, psx_remix_worker_mark(w));
}

void *psx_remix_worker_begin(PsxRemixWorker *w, size_t bytes) {
    if (!w || bytes > w->size / 2 - 2 * ALIGN) return NULL;
    const uint64_t need = (bytes + ALIGN + ALIGN - 1) & ~(uint64_t)(ALIGN - 1);
    uint64_t head = atomic_load(&w->head);
    const uint64_t left = w->size - (head & (w->size - 1));
    const uint64_t skip = left < need ? left : 0;
    if (head + skip + need > w->size) psx_remix_worker_wait(w, head + skip + need - w->size);
    if (skip) {
        *(Header *)(w->ring + (head & (w->size - 1))) = (Header){ (uint32_t)skip, 1 };
        head += skip;
        atomic_store(&w->head, head);
    }
    Header *h = (Header *)(w->ring + (head & (w->size - 1)));
    *h = (Header){ (uint32_t)need, 0 };
    w->next = head + need;
    return (unsigned char *)h + ALIGN;
}

void psx_remix_worker_commit(PsxRemixWorker *w) {
    atomic_store(&w->head, w->next);
    if (atomic_load(&w->asleep) && w->next - atomic_load(&w->tail) >= COLLECT)
        psx_remix_worker_wake(w);
}
