/* psx_remix_worker.c -- one thread that runs copied calls in order.
 *
 * A single-producer, single-consumer ring of bytes. s_head and s_tail count
 * bytes and never wrap; a call is never split across the end of the ring. The
 * lock guards sleeping and waking only. A sleeper announces itself before it
 * looks at the counters again, and the other side moves its counter before it
 * looks for a sleeper, so no wake is lost. */
#include "psx_remix_worker.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static SRWLOCK s_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE s_wake = CONDITION_VARIABLE_INIT, s_done = CONDITION_VARIABLE_INIT;
static HANDLE s_thread;
static void lock(void) { AcquireSRWLockExclusive(&s_lock); }
static void unlock(void) { ReleaseSRWLockExclusive(&s_lock); }
static void wait_on(CONDITION_VARIABLE *c) { SleepConditionVariableSRW(c, &s_lock, INFINITE, 0); }
static void signal_to(CONDITION_VARIABLE *c) { WakeConditionVariable(c); }
#else
#include <pthread.h>
#ifdef __APPLE__
#include <pthread/qos.h>
#endif
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_wake = PTHREAD_COND_INITIALIZER, s_done = PTHREAD_COND_INITIALIZER;
static pthread_t s_thread;
static void lock(void) { pthread_mutex_lock(&s_lock); }
static void unlock(void) { pthread_mutex_unlock(&s_lock); }
static void wait_on(pthread_cond_t *c) { pthread_cond_wait(c, &s_lock); }
static void signal_to(pthread_cond_t *c) { pthread_cond_signal(c); }
#endif

#define ALIGN 16u
#define COLLECT 16384u             /* bytes that wake a sleeping worker */
typedef struct Header { uint32_t bytes, skip; } Header;   /* skip: the unused end of the ring */

static int s_running;              /* the producer's */
static PsxRemixRunFn s_run;
static unsigned char *s_ring;
static size_t s_size;
static uint64_t s_next;            /* the producer's: the end of the call being written */
static _Atomic uint64_t s_head, s_tail;
static atomic_int s_asleep, s_waiting, s_quit;

static void work(void) {
    uint64_t tail = 0;
    for (;;) {
        if (atomic_load(&s_head) == tail) {
            lock();
            atomic_store(&s_asleep, 1);
            while (atomic_load(&s_head) == tail && !atomic_load(&s_quit)) wait_on(&s_wake);
            atomic_store(&s_asleep, 0);
            unlock();
            if (atomic_load(&s_head) == tail) return;     /* asked to quit, all done */
        }
        const Header *h = (const Header *)(s_ring + (tail & (s_size - 1)));
        if (!h->skip) s_run((const unsigned char *)h + ALIGN);
        tail += h->bytes;
        atomic_store(&s_tail, tail);
        if (atomic_load(&s_waiting)) {
            lock();
            signal_to(&s_done);
            unlock();
        }
    }
}

#ifdef _WIN32
static DWORD WINAPI thread_main(LPVOID user) { (void)user; work(); return 0; }
#else
static void *thread_main(void *user) {
    (void)user;
#ifdef __APPLE__
    /* The picture waits for this thread: keep it off the efficiency cores. */
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    work();
    return NULL;
}
#endif

int psx_remix_worker_start(PsxRemixRunFn run, size_t ring_bytes) {
    psx_remix_worker_stop();
    s_ring = (unsigned char *)malloc(ring_bytes);
    if (!s_ring) return 0;
    s_run = run;
    s_size = ring_bytes;
    s_next = 0;
    atomic_store(&s_head, 0);
    atomic_store(&s_tail, 0);
    atomic_store(&s_asleep, 0);
    atomic_store(&s_quit, 0);
#ifdef _WIN32
    s_thread = CreateThread(NULL, 0, thread_main, NULL, 0, NULL);
    s_running = s_thread != NULL;
#else
    s_running = pthread_create(&s_thread, NULL, thread_main, NULL) == 0;
#endif
    if (!s_running) {
        free(s_ring);
        s_ring = NULL;
    }
    return s_running;
}

void psx_remix_worker_stop(void) {
    if (!s_running) return;
    lock();
    atomic_store(&s_quit, 1);
    signal_to(&s_wake);
    unlock();
#ifdef _WIN32
    WaitForSingleObject(s_thread, INFINITE);
    CloseHandle(s_thread);
#else
    pthread_join(s_thread, NULL);
#endif
    s_running = 0;
    free(s_ring);
    s_ring = NULL;
}

void psx_remix_worker_wake(void) {
    if (!s_running || !atomic_load(&s_asleep)) return;
    lock();
    signal_to(&s_wake);
    unlock();
}

/* Until the worker has reached this count. */
static void wait_for(uint64_t tail) {
    if (atomic_load(&s_tail) >= tail) return;
    psx_remix_worker_wake();
    lock();
    atomic_store(&s_waiting, 1);
    while (atomic_load(&s_tail) < tail) wait_on(&s_done);
    atomic_store(&s_waiting, 0);
    unlock();
}

void psx_remix_worker_join(void) {
    if (s_running) wait_for(atomic_load(&s_head));
}

void *psx_remix_worker_begin(size_t bytes) {
    if (!s_running || bytes > s_size / 2 - 2 * ALIGN) return NULL;
    const uint64_t need = (bytes + ALIGN + ALIGN - 1) & ~(uint64_t)(ALIGN - 1);
    uint64_t head = atomic_load(&s_head);
    const uint64_t left = s_size - (head & (s_size - 1));
    const uint64_t skip = left < need ? left : 0;
    if (head + skip + need > s_size) wait_for(head + skip + need - s_size);
    if (skip) {
        *(Header *)(s_ring + (head & (s_size - 1))) = (Header){ (uint32_t)skip, 1 };
        head += skip;
        atomic_store(&s_head, head);
    }
    Header *h = (Header *)(s_ring + (head & (s_size - 1)));
    *h = (Header){ (uint32_t)need, 0 };
    s_next = head + need;
    return (unsigned char *)h + ALIGN;
}

void psx_remix_worker_commit(void) {
    atomic_store(&s_head, s_next);
    if (atomic_load(&s_asleep) && s_next - atomic_load(&s_tail) >= COLLECT) psx_remix_worker_wake();
}
