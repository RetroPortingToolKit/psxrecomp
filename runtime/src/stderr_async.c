/* PSX_X_LOG_ASYNC: stderr through an in-process pipe + reader thread. See stderr_async.h. */
#include "stderr_async.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#include <process.h>
#define SA_DUP   _dup
#define SA_DUP2  _dup2
#define SA_CLOSE _close
#define SA_READ  _read
#define SA_WRITE _write
#else
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#define SA_DUP   dup
#define SA_DUP2  dup2
#define SA_CLOSE close
#define SA_READ  read
#define SA_WRITE write
#endif

#define SA_PIPE_BYTES (4u << 20)   /* a burst of log lines never fills it */

static int s_orig_fd = -1;          /* the real stderr (file/console) */
static int s_read_fd = -1;          /* pipe read end, owned by the reader */
static volatile unsigned long long s_bytes;
static int s_started;
#ifdef _WIN32
static HANDLE s_thread;
#else
static pthread_t s_thread;
#endif

static void sa_copy_loop(void) {
    static char buf[65536];
    for (;;) {
        const int n = (int)SA_READ(s_read_fd, buf, (unsigned)sizeof buf);
        if (n <= 0) break;   /* EOF: every write end closed */
        int off = 0;
        while (off < n) {
            const int w = (int)SA_WRITE(s_orig_fd, buf + off, (unsigned)(n - off));
            if (w <= 0) { off = n; break; }   /* the real stderr is gone: drop */
            off += w;
        }
        s_bytes += (unsigned long long)n;
    }
}
#ifdef _WIN32
static unsigned __stdcall sa_thread(void *arg) { (void)arg; sa_copy_loop(); return 0; }
#else
static void *sa_thread(void *arg) { (void)arg; sa_copy_loop(); return NULL; }
#endif

int psx_stderr_async_start(void) {
    if (s_started) return 1;
    int fds[2];
    fflush(stderr);
#ifdef _WIN32
    if (_pipe(fds, SA_PIPE_BYTES, _O_BINARY | _O_NOINHERIT) != 0) return 0;
#else
    if (pipe(fds) != 0) return 0;
#ifdef F_SETPIPE_SZ
    (void)fcntl(fds[1], F_SETPIPE_SZ, (int)SA_PIPE_BYTES);
#endif
#endif
    const int orig = SA_DUP(2);
    if (orig < 0) { SA_CLOSE(fds[0]); SA_CLOSE(fds[1]); return 0; }
    s_orig_fd = orig; s_read_fd = fds[0];
#ifdef _WIN32
    s_thread = (HANDLE)_beginthreadex(NULL, 0, sa_thread, NULL, 0, NULL);
    const int thread_ok = s_thread != NULL;
#else
    const int thread_ok = pthread_create(&s_thread, NULL, sa_thread, NULL) == 0;
#endif
    if (!thread_ok) {
        SA_CLOSE(fds[0]); SA_CLOSE(fds[1]); SA_CLOSE(orig);
        s_orig_fd = s_read_fd = -1;
        return 0;
    }
    if (SA_DUP2(fds[1], 2) != 0) {
        /* Could not redirect: close the write end so the reader ends, keep stderr as it was. */
        SA_CLOSE(fds[1]);
#ifdef _WIN32
        WaitForSingleObject(s_thread, 1000); CloseHandle(s_thread); s_thread = NULL;
#else
        pthread_join(s_thread, NULL);
#endif
        SA_CLOSE(fds[0]); SA_CLOSE(orig);
        s_orig_fd = s_read_fd = -1;
        return 0;
    }
    SA_CLOSE(fds[1]);   /* fd 2 is now the only write end */
#ifdef _WIN32
    SetStdHandle(STD_ERROR_HANDLE, (HANDLE)_get_osfhandle(2));
#endif
    s_started = 1;
    atexit(psx_stderr_async_shutdown);
    return 1;
}

void psx_stderr_async_shutdown(void) {
    if (!s_started) return;
    s_started = 0;
    fflush(stderr);
    /* Put the real stderr back on fd 2: this closes the pipe's last write end
     * (unless a child process inherited it), so the reader drains and ends. */
    SA_DUP2(s_orig_fd, 2);
#ifdef _WIN32
    SetStdHandle(STD_ERROR_HANDLE, (HANDLE)_get_osfhandle(2));
    if (s_thread) {
        WaitForSingleObject(s_thread, 2000);
        CloseHandle(s_thread); s_thread = NULL;
    }
#else
    pthread_join(s_thread, NULL);
#endif
    SA_CLOSE(s_read_fd); s_read_fd = -1;
    SA_CLOSE(s_orig_fd); s_orig_fd = -1;
}

unsigned long long psx_stderr_async_bytes(void) { return s_bytes; }

int psx_stderr_async_init(void) {
    const char *e = getenv("PSX_X_LOG_ASYNC");
    const int want = e && e[0] && strcmp(e, "0") != 0;
    const int on = want && psx_stderr_async_start();
    fprintf(stderr, "[x] PSX_X_LOG_ASYNC=%s\n", on ? "ON (stderr via pipe + writer thread)"
                    : want ? "OFF (pipe/thread setup failed)" : "OFF (stderr written by the calling thread)");
    fflush(stderr);
    return on;
}
