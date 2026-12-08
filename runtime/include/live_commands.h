/* Runtime live-command file (PSX_LIVE_FILE).
 *
 * OFF unless the environment variable PSX_LIVE_FILE names a file. When set, the
 * runtime checks that file's modification time / size about 4x per second
 * (one stat() per check, nothing else) and, when it changed, applies the new
 * lines as simple commands:
 *
 *     KEY=VALUE      set a registered live switch (e.g. PSX_VK_SEMI_BATCH=0)
 *     quit           graceful exit (same path as closing the window)
 *     mark=TEXT      only logs a marker line (to split a run into phases)
 *     # comment      ignored; blank lines ignored
 *
 * Lines are applied once: if the new content starts with the content already
 * applied (the usual case: a tool appends lines), only the new lines run; if
 * the file was rewritten, every line runs again. Only complete lines (ending in
 * a newline) are applied. Every command logs exactly one stderr line starting
 * with "[live]". */
#ifndef PSX_LIVE_COMMANDS_H
#define PSX_LIVE_COMMANDS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A switch handler: apply VALUE, write a short human-readable result
 * ("ON (was OFF)") into msg. Return 0 on success, -1 for a bad value. */
typedef int (*psx_live_handler)(const char *value, char *msg, size_t msg_cap);

/* Register a live switch (key compared case-sensitively). Up to 64 keys;
 * re-registering a key replaces its handler. Returns 0 on success. */
int psx_live_register(const char *key, psx_live_handler handler);

/* Apply VALUE to a registered key from code (same handler as a live.txt line,
 * nothing logged: the caller logs). Used to push a mod default into a switch
 * that was read once at static init. Returns 0 = applied, -1 = bad value,
 * -2 = no such key. msg may be NULL. */
int psx_live_apply(const char *key, const char *value, char *msg, size_t msg_cap);

/* Called once per frame. Cheap: returns at once unless PSX_LIVE_FILE is set
 * and >= 250 ms passed since the last check. now_ms = any monotonic ms clock. */
void psx_live_poll(uint64_t now_ms);

/* The quit callback (default: none -> "quit" logs that it is unsupported). */
void psx_live_set_quit_handler(void (*quit)(void));

/* ---- pure helpers (unit-tested) ---- */

/* Parse one line (no newline). Returns 1 = command (key/value filled; value ""
 * when there is no '='), 0 = blank/comment, -1 = malformed (key too long, empty
 * key). Leading/trailing spaces around key and value are trimmed. */
int psx_live_parse_line(const char *line, char *key, size_t key_cap,
                        char *value, size_t value_cap);

/* Given the content already applied (old, old_len) and the new content, return
 * the offset in new content where unapplied lines start: old_len if new starts
 * with old, else 0. */
size_t psx_live_resume_offset(const char *old_text, size_t old_len,
                              const char *new_text, size_t new_len);

/* Parse a boolean switch value: "1"/"on"/"true" -> 1, "0"/"off"/"false" -> 0,
 * anything else -> -1. */
int psx_live_parse_bool(const char *value);

#ifdef __cplusplus
}
#endif

#endif
