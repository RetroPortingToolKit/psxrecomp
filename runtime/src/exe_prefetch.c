/* exe_prefetch.c - one read-ahead request for the program's own pages.
 * See exe_prefetch.h.
 *
 * Windows: PrefetchVirtualMemory (8+, resolved at run time) over the image's
 * file-backed sections. Linux, Android, FreeBSD: madvise(MADV_WILLNEED) over
 * the loaded segments; macOS: the same over __TEXT and the data segments.
 * Other hosts report it as unsupported and run exactly as before. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1   /* dl_iterate_phdr */
#endif
#include "exe_prefetch.h"
#include "host_span_ring.h"

#include <stdatomic.h>
#include <stddef.h>

#define MAX_RANGES 32u
typedef struct { void *base; size_t bytes; } Range;

static _Atomic int s_state = EXE_PREFETCH_IDLE;
static uint32_t s_ranges, s_error;   /* published by s_state */
static uint64_t s_bytes, s_dur_us;

static unsigned program_ranges(Range *out);
static int prefetch_ranges(Range *ranges, unsigned count, uint32_t *error);

static void run(void) {
    Range ranges[MAX_RANGES];
    const unsigned count = program_ranges(ranges);
    uint64_t bytes = 0;
    for (unsigned i = 0; i < count; i++) bytes += ranges[i].bytes;
    uint32_t error = 0;
    const uint64_t t0 = host_span_begin();
    const int state = count ? prefetch_ranges(ranges, count, &error)
                            : EXE_PREFETCH_UNSUPPORTED;
    s_dur_us = host_clock_us() - t0;
    s_ranges = count; s_bytes = bytes; s_error = error;
    host_span_record(HSPAN_EXE_PREFETCH, t0, s_dur_us,
                     state == EXE_PREFETCH_DONE ? (uint32_t)(bytes >> 10) : 0u);
    atomic_store_explicit(&s_state, state, memory_order_release);
}

#if defined(_WIN32)
#include <windows.h>

static unsigned program_ranges(Range *out) {
    unsigned char *base = (unsigned char *)GetModuleHandleW(NULL);
    if (!base) return 0;
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    const IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    unsigned count = 0;
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections && count < MAX_RANGES; i++, s++) {
        /* Only what is stored in the file: zero-fill memory has nothing to
         * read, and relocation/debug sections are not used again. */
        DWORD bytes = s->Misc.VirtualSize;
        if (bytes > s->SizeOfRawData) bytes = s->SizeOfRawData;
        if (!bytes || (s->Characteristics & IMAGE_SCN_MEM_DISCARDABLE)) continue;
        out[count].base = base + s->VirtualAddress;
        out[count++].bytes = bytes;
    }
    return count;
}

static int prefetch_ranges(Range *ranges, unsigned count, uint32_t *error) {
    /* Range has the layout of WIN32_MEMORY_RANGE_ENTRY, which older SDK
     * targets do not declare. */
    typedef BOOL (WINAPI *PrefetchFn)(HANDLE, ULONG_PTR, Range *, ULONG);
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    PrefetchFn prefetch = kernel
        ? (PrefetchFn)(void (*)(void))GetProcAddress(kernel, "PrefetchVirtualMemory") : NULL;
    if (!prefetch) return EXE_PREFETCH_UNSUPPORTED;
    if (prefetch(GetCurrentProcess(), count, ranges, 0)) return EXE_PREFETCH_DONE;
    *error = (uint32_t)GetLastError();
    return EXE_PREFETCH_REFUSED;
}

static DWORD WINAPI thread_main(LPVOID arg) { (void)arg; run(); return 0; }
static int start_thread(void) {
    HANDLE thread = CreateThread(NULL, 0, thread_main, NULL, 0, NULL);
    if (!thread) return 0;
    CloseHandle(thread);
    return 1;
}

#elif defined(__linux__) || defined(__FreeBSD__) || (defined(__APPLE__) && defined(__LP64__))
#include <errno.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

static unsigned add_range(Range *out, unsigned count, uintptr_t start, size_t bytes) {
    if (!bytes || count >= MAX_RANGES) return count;
    const uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE);
    const uintptr_t first = start & ~(page - 1u);
    out[count].base = (void *)first;
    out[count].bytes = (size_t)(start + bytes - first);
    return count + 1u;
}

#if defined(__APPLE__)
#include <dlfcn.h>
#include <mach-o/getsect.h>
#include <mach-o/loader.h>
static unsigned program_ranges(Range *out) {
    static const char *const names[] = { "__TEXT", "__DATA_CONST", "__DATA" };
    Dl_info info;
    if (!dladdr((const void *)&s_state, &info) || !info.dli_fbase) return 0;
    unsigned count = 0;
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
        unsigned long bytes = 0;
        const uint8_t *data = getsegmentdata(
            (const struct mach_header_64 *)info.dli_fbase, names[i], &bytes);
        if (data) count = add_range(out, count, (uintptr_t)data, (size_t)bytes);
    }
    return count;
}
#else
#include <link.h>
typedef struct { Range *out; unsigned count; } Found;
static int visit(struct dl_phdr_info *info, size_t size, void *user) {
    (void)size;
    Found *found = (Found *)user;
    const uintptr_t here = (uintptr_t)&s_state;
    int ours = 0;
    for (unsigned i = 0; i < info->dlpi_phnum; i++) {
        const uintptr_t start = (uintptr_t)info->dlpi_addr + info->dlpi_phdr[i].p_vaddr;
        if (info->dlpi_phdr[i].p_type == PT_LOAD && here >= start &&
            here - start < info->dlpi_phdr[i].p_memsz) ours = 1;
    }
    if (!ours) return 0;
    for (unsigned i = 0; i < info->dlpi_phnum; i++)
        if (info->dlpi_phdr[i].p_type == PT_LOAD)
            found->count = add_range(found->out, found->count,
                (uintptr_t)info->dlpi_addr + info->dlpi_phdr[i].p_vaddr,
                (size_t)info->dlpi_phdr[i].p_filesz);
    return 1;
}
static unsigned program_ranges(Range *out) {
    Found found = { out, 0 };
    dl_iterate_phdr(visit, &found);
    return found.count;
}
#endif

static int prefetch_ranges(Range *ranges, unsigned count, uint32_t *error) {
    int state = EXE_PREFETCH_DONE;
    for (unsigned i = 0; i < count; i++)
        if (madvise(ranges[i].base, ranges[i].bytes, MADV_WILLNEED) != 0) {
            *error = (uint32_t)errno;
            state = EXE_PREFETCH_REFUSED;
        }
    return state;
}

static void *thread_main(void *arg) { (void)arg; run(); return NULL; }
static int start_thread(void) {
    pthread_t thread;
    if (pthread_create(&thread, NULL, thread_main, NULL) != 0) return 0;
    pthread_detach(thread);
    return 1;
}

#else
static unsigned program_ranges(Range *out) { (void)out; return 0; }
static int prefetch_ranges(Range *ranges, unsigned count, uint32_t *error) {
    (void)ranges; (void)count; (void)error;
    return EXE_PREFETCH_UNSUPPORTED;
}
static int start_thread(void) { run(); return 1; }   /* only records that */
#endif

void exe_prefetch_start(void) {
    int idle = EXE_PREFETCH_IDLE;
    if (!atomic_compare_exchange_strong(&s_state, &idle, EXE_PREFETCH_RUNNING)) return;
    /* No thread: leave the pages to load on use rather than hold the caller. */
    if (!start_thread())
        atomic_store_explicit(&s_state, EXE_PREFETCH_UNSUPPORTED, memory_order_release);
}

void exe_prefetch_stats(ExePrefetchStats *out) {
    if (!out) return;
    const ExePrefetchStats none = { EXE_PREFETCH_IDLE, 0, 0, 0, 0 };
    *out = none;
    out->state = (ExePrefetchState)atomic_load_explicit(&s_state, memory_order_acquire);
    if (out->state == EXE_PREFETCH_IDLE || out->state == EXE_PREFETCH_RUNNING) return;
    out->ranges = s_ranges; out->bytes = s_bytes;
    out->dur_us = s_dur_us; out->error = s_error;
}

const char *exe_prefetch_state_name(ExePrefetchState state) {
    static const char *const names[] = { "idle", "running", "done", "refused", "unsupported" };
    return (unsigned)state < sizeof names / sizeof names[0] ? names[state] : "?";
}
