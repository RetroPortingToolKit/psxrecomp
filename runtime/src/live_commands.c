/* Runtime live-command file (PSX_LIVE_FILE). See live_commands.h. */
#include "live_commands.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/stat.h>
#endif

#define LIVE_MAX_KEYS   64
#define LIVE_KEY_CAP    64
#define LIVE_VALUE_CAP  256
#define LIVE_MAX_BYTES  65536
#define LIVE_POLL_MS    250

typedef struct { char key[LIVE_KEY_CAP]; psx_live_handler handler; } LiveKey;

static LiveKey  s_keys[LIVE_MAX_KEYS];
static int      s_nkeys;
static void   (*s_quit)(void);

static int      s_state;            /* 0 = not initialised, 1 = on, -1 = off */
static char     s_path[1024];
static uint64_t s_next_ms;
static uint64_t s_stamp_mtime;
static uint64_t s_stamp_size;
static int      s_have_stamp;
static char    *s_applied;          /* content already applied */
static size_t   s_applied_len;

/* ---- pure helpers ---- */

static void trim_copy(const char *b, const char *e, char *out, size_t cap, int *too_long) {
    while (b < e && isspace((unsigned char)*b)) b++;
    while (e > b && isspace((unsigned char)e[-1])) e--;
    size_t n = (size_t)(e - b);
    if (n + 1 > cap) { *too_long = 1; n = cap ? cap - 1 : 0; }
    if (cap) { memcpy(out, b, n); out[n] = '\0'; }
}

int psx_live_parse_line(const char *line, char *key, size_t key_cap,
                        char *value, size_t value_cap) {
    if (key_cap) key[0] = '\0';
    if (value_cap) value[0] = '\0';
    if (!line) return 0;
    const char *b = line;
    while (*b && isspace((unsigned char)*b)) b++;
    if (!*b || *b == '#' || *b == ';') return 0;
    const char *end = b + strlen(b);
    const char *eq = strchr(b, '=');
    int too_long = 0;
    if (eq) {
        trim_copy(b, eq, key, key_cap, &too_long);
        trim_copy(eq + 1, end, value, value_cap, &too_long);
    } else {
        trim_copy(b, end, key, key_cap, &too_long);
    }
    if (too_long || !key[0]) return -1;
    return 1;
}

size_t psx_live_resume_offset(const char *old_text, size_t old_len,
                              const char *new_text, size_t new_len) {
    if (old_text && old_len && old_len <= new_len && memcmp(old_text, new_text, old_len) == 0)
        return old_len;
    return 0;
}

int psx_live_parse_bool(const char *v) {
    if (!v) return -1;
    if (!strcmp(v, "1") || !strcmp(v, "on") || !strcmp(v, "ON") || !strcmp(v, "true")) return 1;
    if (!strcmp(v, "0") || !strcmp(v, "off") || !strcmp(v, "OFF") || !strcmp(v, "false")) return 0;
    return -1;
}

/* ---- registry ---- */

int psx_live_register(const char *key, psx_live_handler handler) {
    if (!key || !key[0] || strlen(key) >= LIVE_KEY_CAP || !handler) return -1;
    for (int i = 0; i < s_nkeys; i++)
        if (!strcmp(s_keys[i].key, key)) { s_keys[i].handler = handler; return 0; }
    if (s_nkeys >= LIVE_MAX_KEYS) {
        fprintf(stderr, "[live] registry full (%d keys): live key %s NOT registered%c", LIVE_MAX_KEYS, key, 10);
        return -1;
    }
    strcpy(s_keys[s_nkeys].key, key);
    s_keys[s_nkeys].handler = handler;
    s_nkeys++;
    return 0;
}

void psx_live_set_quit_handler(void (*quit)(void)) { s_quit = quit; }

int psx_live_apply(const char *key, const char *value, char *msg, size_t msg_cap) {
    char scratch[160];
    if (!msg || !msg_cap) { msg = scratch; msg_cap = sizeof scratch; }
    msg[0] = 0;
    if (!key || !value) return -2;
    for (int i = 0; i < s_nkeys; i++)
        if (!strcmp(s_keys[i].key, key))
            return s_keys[i].handler(value, msg, msg_cap) == 0 ? 0 : -1;
    return -2;
}

/* ---- file polling ---- */

static int file_stamp(uint64_t *mtime, uint64_t *size) {
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(s_path, GetFileExInfoStandard, &a)) return 0;
    *mtime = ((uint64_t)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    *size = ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
#else
    struct stat st;
    if (stat(s_path, &st) != 0) return 0;
    *mtime = (uint64_t)st.st_mtime;
    *size = (uint64_t)st.st_size;
#endif
    return 1;
}

static char *read_file(size_t *len) {
    FILE *f = fopen(s_path, "rb");
    if (!f) return NULL;
    char *buf = (char *)malloc(LIVE_MAX_BYTES + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, LIVE_MAX_BYTES, f);
    fclose(f);
    buf[n] = '\0';
    *len = n;
    return buf;
}

static void live_log(uint64_t now_ms, const char *fmt, const char *a, const char *b) {
    /* Same clock as [frametime]/[frameslow] when now_ms = SDL_GetTicks(). */
    double t = (double)now_ms / 1000.0;
    fprintf(stderr, "[live] t=%.1fs ", t);
    fprintf(stderr, fmt, a ? a : "", b ? b : "");
    fputc('\n', stderr);
    fflush(stderr);
}

static void apply_line(const char *line, uint64_t now_ms) {
    char key[LIVE_KEY_CAP], value[LIVE_VALUE_CAP];
    int r = psx_live_parse_line(line, key, sizeof key, value, sizeof value);
    if (r == 0) return;
    if (r < 0) { live_log(now_ms, "malformed line ignored: %.120s%s", line, ""); return; }
    if (!strcmp(key, "quit")) {
        if (s_quit) { live_log(now_ms, "quit: graceful exit requested%s%s", "", ""); s_quit(); }
        else live_log(now_ms, "quit: no quit handler (ignored)%s%s", "", "");
        return;
    }
    if (!strcmp(key, "mark")) { live_log(now_ms, "mark %s%s", value, ""); return; }
    for (int i = 0; i < s_nkeys; i++) {
        if (strcmp(s_keys[i].key, key)) continue;
        char msg[160] = "";
        if (s_keys[i].handler(value, msg, sizeof msg) == 0) {
            char kv[LIVE_KEY_CAP + LIVE_VALUE_CAP + 2];
            snprintf(kv, sizeof kv, "%s=%s", key, value);
            live_log(now_ms, "%s -> %s", kv, msg);
        } else {
            live_log(now_ms, "%s: bad value '%s' (ignored)", key, value);
        }
        return;
    }
    live_log(now_ms, "unknown key %s (ignored; value '%s')", key, value);
}

void psx_live_poll(uint64_t now_ms) {
    if (s_state < 0) return;
    if (s_state == 0) {
        const char *p = getenv("PSX_LIVE_FILE");
        if (!p || !p[0] || strlen(p) >= sizeof s_path) {
            s_state = -1;
            fprintf(stderr, "[live] live-command file OFF (PSX_LIVE_FILE not set)\n");
            fflush(stderr);
            return;
        }
        strcpy(s_path, p);
        s_state = 1;
        s_next_ms = now_ms;
        fprintf(stderr, "[live] live-command file ON: %s (poll %d ms, %d keys + quit, mark)\n",
                s_path, LIVE_POLL_MS, s_nkeys);
        fflush(stderr);
    }
    if (now_ms < s_next_ms) return;
    s_next_ms = now_ms + LIVE_POLL_MS;

    uint64_t mt = 0, sz = 0;
    if (!file_stamp(&mt, &sz)) return;                 /* missing file: nothing to do */
    if (s_have_stamp && mt == s_stamp_mtime && sz == s_stamp_size) return;

    size_t len = 0;
    char *text = read_file(&len);
    if (!text) return;                                 /* busy (being written): retry next poll */
    s_stamp_mtime = mt; s_stamp_size = sz; s_have_stamp = 1;

    size_t off = psx_live_resume_offset(s_applied, s_applied_len, text, len);
    /* Only complete lines: stop after the last newline. */
    size_t done = off;
    for (size_t i = len; i > off; i--) if (text[i - 1] == '\n') { done = i; break; }
    if (done > off) {
        char *p = text + off, *e = text + done;
        while (p < e) {
            char *nl = (char *)memchr(p, '\n', (size_t)(e - p));
            if (!nl) break;
            *nl = '\0';
            if (nl > p && nl[-1] == '\r') nl[-1] = '\0';
            apply_line(p, now_ms);
            *nl = '\n';
            if (nl > p && nl[-1] == '\0') nl[-1] = '\r';
            p = nl + 1;
        }
    }
    /* Remember what was applied (complete lines only). */
    free(s_applied);
    s_applied = text;
    s_applied_len = done;
    /* A partial last line changes the size again when finished: the next poll
     * sees a new stamp and applies it. */
}
