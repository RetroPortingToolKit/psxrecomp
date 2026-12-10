/* PSX_X_LOG_ASYNC unit test: stderr lines written through the pipe reach the
 * original stderr file complete and in order, also a burst bigger than a
 * default pipe buffer, and fd 2 is the file again after shutdown.
 * Usage: stderr_async_test <scratch dir> */
#include "stderr_async.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(const char *what) { printf("FAIL: %s\n", what); return 1; }

int main(int argc, char **argv) {
    char path[1024];
    snprintf(path, sizeof path, "%s/stderr_async_test.log", argc > 1 ? argv[1] : ".");
    if (!freopen(path, "w", stderr)) return fail("freopen stderr");
    setvbuf(stderr, NULL, _IONBF, 0);
    fprintf(stderr, "before\n");
    if (!psx_stderr_async_start()) return fail("start");
    const int lines = 20000;   /* ~1 MB: more than a default pipe buffer */
    for (int i = 0; i < lines; ++i)
        fprintf(stderr, "line %06d abcdefghijklmnopqrstuvwxyz0123456789\n", i);
    psx_stderr_async_shutdown();
    fprintf(stderr, "after\n");
    fflush(stderr);
    const unsigned long long copied = psx_stderr_async_bytes();
    #ifdef _WIN32
    freopen("NUL", "w", stderr);
#else
    freopen("/dev/null", "w", stderr);
#endif

    FILE *f = fopen(path, "rb");
    if (!f) return fail("open log");
    char buf[256]; int n = 0, expect = 0, saw_before = 0, saw_after = 0;
    while (fgets(buf, sizeof buf, f)) {
        buf[strcspn(buf, "\r\n")] = 0;   /* text-mode stderr may write CRLF */
        if (!strcmp(buf, "before")) { saw_before = 1; continue; }
        if (!strcmp(buf, "after")) { saw_after = 1; continue; }
        int idx = -1;
        if (sscanf(buf, "line %d", &idx) != 1 || idx != expect) {
            fclose(f); printf("FAIL: line %d out of order or broken: %s", n, buf); return 1;
        }
        ++expect; ++n;
    }
    fclose(f);
    if (!saw_before) return fail("missing 'before'");
    if (!saw_after) return fail("missing 'after' (fd 2 not restored)");
    if (n != lines) { printf("FAIL: %d of %d lines\n", n, lines); return 1; }
    printf("PASS: %d lines in order, %llu bytes through the pipe, fd 2 restored\n", n, copied);
    return 0;
}
