/* PSX_X_LOG_ASYNC: stderr writes off the calling thread (OFF by default).
 *
 * Problem (sweep 2026-12-06, round 2, hot_springs): the test-build diagnostics
 * (PSX_RUNTIME_PERF_DIAG=1) print their 5 s window lines with fprintf(stderr)
 * on the emulation thread, inside the interp snapshot and prepare_live. stderr
 * is a file; a write to it occasionally blocks 2-12 ms (wall time, almost no
 * CPU), which shows up as a snapshot/interp stall and a late native present.
 *
 * ON: fd 2 becomes the write end of an in-process pipe with a large buffer; a
 * reader thread copies everything to the original stderr. A fprintf(stderr)
 * then only copies into the pipe buffer. Order is preserved. Shutdown (atexit
 * or psx_stderr_async_shutdown) restores fd 2 and drains the pipe. Lines
 * written in the last moment of a hard crash may be lost (whatever the reader
 * had not copied yet).
 *
 * psx_stderr_async_init() reads PSX_X_LOG_ASYNC once (unset/0 = OFF) and
 * prints one line saying ON/OFF. Returns 1 when ON. */
#ifndef PSX_STDERR_ASYNC_H
#define PSX_STDERR_ASYNC_H
#ifdef __cplusplus
extern "C" {
#endif

int  psx_stderr_async_init(void);
/* Same as init but ignores the environment (tests): 1 = started. */
int  psx_stderr_async_start(void);
void psx_stderr_async_shutdown(void);
/* Bytes copied by the reader so far (tests / diagnostics). */
unsigned long long psx_stderr_async_bytes(void);

#ifdef __cplusplus
}
#endif
#endif
