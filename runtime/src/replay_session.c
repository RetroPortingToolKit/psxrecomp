/* Player replay recorder and player. See replay_session.h. */
#include "replay_session.h"
#include "replay_identity.h"
#include "psx_sha256.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#define PATH_BYTES 1024u
/* A stick counts as input past this distance from centre (0x80). */
#define TAKEOVER_DEADZONE 0x30

static ReplayState s_state = REPLAY_IDLE;
static ReplayResult s_result = REPLAY_RESULT_NONE;

static ReplayStep *s_steps;
static uint32_t s_play_steps, s_play_frames, s_play_step, s_play_left, s_play_frame;
static ReplayCheckpoint s_end;
static int s_takeover_armed;
static int s_settings_switched;
static uint32_t (*s_digests)[5];
static uint32_t s_digest_count, s_digest_next;
static unsigned s_digests_checked, s_div_parts, s_div_parts_seen;
static uint32_t s_div_frame;
static int s_diverged;
static int s_power_on, s_cards_installed;
/* Playback of the CODE_LOG: when each native unit may run. */
typedef struct {
    uint32_t frame;
    char op;
    const char *unit;   /* into s_code_text */
} CodeEvent;
static char *s_code_text;
static CodeEvent *s_code_ev;
static uint32_t s_code_ev_n, s_code_ev_next;
static int s_code_admitting, s_code_log_events = -1;
static int s_code_paced, s_code_rebuild;
/* The code log's K event: its captures compiled the autocapture itself. */
static int s_code_autocapture_input;
static unsigned s_code_missing;
static char s_code_missing_unit[768];

static void code_play_end(void)
{
    if (s_code_admitting) replay_host_code_admit(0);
    if (s_code_paced) replay_host_code_capture_schedule(0);
    s_code_admitting = 0;
    s_code_paced = s_code_rebuild = 0;
    s_code_autocapture_input = 0;
    free(s_code_ev);
    s_code_ev = NULL;
    free(s_code_text);
    s_code_text = NULL;
    s_code_ev_n = s_code_ev_next = 0;
}

/* Unit names are paths relative to this game's native cache. */
static int code_unit_name_ok(const char *unit)
{
    const char *ext = strrchr(unit, '.');
    if (!ext || (strcmp(ext, ".dll") && strcmp(ext, ".so")) ||
        unit[0] == '/' || strlen(unit) >= 768 || strstr(unit, "..") ||
        strstr(unit, "/./") || !strncmp(unit, "./", 2) || strstr(unit, "//"))
        return 0;
    for (const char *p = unit; *p; ++p)
        if (!(*p >= 'a' && *p <= 'z') && !(*p >= 'A' && *p <= 'Z') &&
            !(*p >= '0' && *p <= '9') && *p != '_' && *p != '-' &&
            *p != '/' && *p != '.')
            return 0;
    return 1;
}

/* Splits a CODE_LOG ("<frame> <op> <unit>" lines) in place. NULL, or what
 * is wrong with it. */
static const char *code_log_parse(char *text, uint32_t frames)
{
    uint32_t n = 0, cap = 0, last = 0;
    int started = 0;
    for (char *p = text; *p;) {
        char *e = strchr(p, '\n'), *q = p;
        uint64_t frame = 0;
        if (!e) return "a line without its end";
        *e = 0;
        if (*q < '0' || *q > '9') return "a frame number";
        while (*q >= '0' && *q <= '9' && frame <= frames) frame = frame * 10u + (uint64_t)(*q++ - '0');
        if (frame > frames || frame < last || q[0] != ' ' || !q[1] || q[2] != ' ' || !q[3])
            return "a frame number";
        const char op = q[1];
        if (op != 'S' && op != 'L' && op != 'I' && op != 'R' && op != 'A' && op != 'K' && op != 'C')
            return "an operation";
        if (op == 'S' && (frame || started)) return "a start unit after the start";
        if (op == 'A') {
            if (frame || started || s_code_paced) return "capture schedule order";
            s_code_paced = 1;
        }
        if (op == 'K') {
            if (frame || !n || s_code_ev[n - 1].op != 'A') return "capture input order";
            s_code_autocapture_input = 1;
        }
        if (op == 'C' && !s_code_paced) return "capture without a schedule";
        if (op == 'R' || op == 'A' || op == 'K' || op == 'C') {
            if (strcmp(q + 3, "-")) return "a capture or scan operation with a unit";
        } else if (!code_unit_name_ok(q + 3)) {
            return "a native code unit name";
        }
        started |= q[1] != 'S';
        if (n == cap) {
            CodeEvent *grown;
            cap = cap ? cap * 2u : 64u;
            if (!(grown = (CodeEvent *)realloc(s_code_ev, cap * sizeof *grown))) return "out of memory";
            s_code_ev = grown;
        }
        s_code_ev[n].frame = (uint32_t)frame;
        s_code_ev[n].op = op;
        s_code_ev[n].unit = q + 3;
        last = (uint32_t)frame;
        ++n;
        p = e + 1;
    }
    s_code_ev_n = n;
    return NULL;
}

/* An anchor does not include capture history from before its state. Check
 * the dependencies before loading the guest or swapping its cards. */
static const char *check_code_dependencies(int power_on)
{
    int can_rebuild = 0;
    for (uint32_t i = 0; i < s_code_ev_n; ++i) {
        const CodeEvent *ev = &s_code_ev[i];
        if (ev->op == 'C') can_rebuild = 1;
        if (ev->op != 'S' && ev->op != 'L' && ev->op != 'I') continue;
        if (replay_host_code_unit(ev->unit, 0, 0) > 0) continue;
        if (power_on && can_rebuild) {
            s_code_rebuild = 1;
            continue;
        }
        if (!s_code_missing)
            snprintf(s_code_missing_unit, sizeof s_code_missing_unit, "%s", ev->unit);
        ++s_code_missing;
        fprintf(stderr, "replay: native code unit %s (frame %u) is missing from the cache\n",
                ev->unit, (unsigned)ev->frame);
    }
    if (!s_code_missing) return NULL;
    return power_on ? "a native unit from before the first capture is missing from the cache"
                    : "this anchored replay needs its recorded native units in the cache";
}

/* Units that became runnable before this boundary in the recording become
 * runnable now: a published one is loaded, an indexed one is callable after
 * the rescan, which runs where the recording's did. The local compiler may
 * still be writing a unit: the host waits. 0 when one is not there in time
 * or does not load. */
static int code_apply(uint32_t frame, const char **why)
{
    int rescan = 0;
    while (s_code_ev_next < s_code_ev_n && s_code_ev[s_code_ev_next].frame <= frame) {
        const CodeEvent *ev = &s_code_ev[s_code_ev_next++];
        int r;
        if (ev->op == 'A' || ev->op == 'K') continue;
        if (ev->op == 'C') {
            if (s_code_rebuild && !replay_host_code_capture()) {
                *why = "Replay stopped: the local compiler could not capture the recorded boundary";
                return 0;
            }
            continue;
        }
        if (ev->op == 'R') { rescan = 1; continue; }
        if (!replay_host_code_admit_unit(ev->unit)) { *why = "out of memory"; return 0; }
        r = replay_host_code_unit(ev->unit, ev->op == 'L', 1);
        if (r <= 0) {
            snprintf(s_code_missing_unit, sizeof s_code_missing_unit, "%s", ev->unit);
            fprintf(stderr, "replay: native code unit %s (frame %u) %s\n", ev->unit, (unsigned)ev->frame,
                    r ? "does not load" : "is unavailable after local compilation");
            *why = r ? "Replay stopped: a native code unit does not load"
                     : "Replay stopped: a native code unit is unavailable after local compilation";
            return 0;
        }
        rescan |= ev->op == 'I';
    }
    if (rescan) replay_host_code_rescan();
    return 1;
}


static int cmp_line(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* The CODE_SET entry for the host's code set now: count=, digest= (SHA-256
 * over the sorted unit lines, each followed by '\n') and, when all of them
 * fit as printable text, one unit= line each. 0 when the host names none. */
static int code_set_text(char *out, size_t cap)
{
    unsigned count = 0, n = 0;
    char *lines = replay_host_code_set(&count), *p, **v;
    psx_sha256_ctx c;
    uint8_t d[32];
    size_t used, need;
    int printable = 1;
    out[0] = 0;
    if (!lines) return 0;
    if (!(v = (char **)malloc((count ? count : 1u) * sizeof *v))) {
        free(lines);
        return 0;
    }
    for (p = lines; *p && n < count;) {
        char *e = strchr(p, '\n');
        if (!e) break;
        *e = 0;
        v[n++] = p;
        p = e + 1;
    }
    qsort(v, n, sizeof *v, cmp_line);
    psx_sha256_init(&c);
    for (unsigned i = 0; i < n; ++i) {
        psx_sha256_update(&c, (const uint8_t *)v[i], strlen(v[i]));
        psx_sha256_update(&c, (const uint8_t *)"\n", 1);
    }
    psx_sha256_final(&c, d);
    used = (size_t)snprintf(out, cap, "count=%u\ndigest=", n);
    for (unsigned k = 0; k < 32 && used < cap; ++k) used += (size_t)snprintf(out + used, cap - used, "%02x", d[k]);
    if (used < cap) used += (size_t)snprintf(out + used, cap - used, "\n");
    need = used;
    for (unsigned i = 0; i < n; ++i) {
        need += 6 + strlen(v[i]);
        for (const char *q = v[i]; *q; ++q)
            if ((unsigned char)*q < 0x20 || (unsigned char)*q > 0x7e) printable = 0;
    }
    if (printable && need < cap)
        for (unsigned i = 0; i < n; ++i) used += (size_t)snprintf(out + used, cap - used, "unit=%s\n", v[i]);
    free(v);
    free(lines);
    return 1;
}

/* What the verdict file reports. */
static char s_verdict_path[PATH_BYTES];
static char s_play_path[PATH_BYTES];
static char s_rec_build[REPLAY_FILE_TEXT], s_player_build[REPLAY_FILE_TEXT];
static char s_rec_exe[80], s_player_exe[80];
static char s_rec_platform[32], s_player_platform[32];
static char s_rec_codegen[16], s_player_codegen[16];
static int s_cross_platform;
static uint64_t s_end_cycle, s_end_recorded_cycle;
static unsigned s_end_pages;
static int s_end_reached;
/* The compiled-code sets: count and digest, "" when not named. */
static char s_rec_code_count[16], s_rec_code_digest[72], s_player_code_count[16], s_player_code_digest[72];
static int s_code_match = -1;   /* 1 same, 0 different, -1 not compared */

ReplayState replay_session_state(void) { return s_state; }
ReplayResult replay_session_last_result(void) { return s_result; }
int replay_session_owns_p1(void) { return s_state == REPLAY_PLAYING; }
unsigned replay_session_digests_checked(void) { return s_digests_checked; }

int replay_session_first_divergence(uint32_t *frame, unsigned *parts)
{
    if (!s_diverged) return 0;
    if (frame) *frame = s_div_frame;
    if (parts) *parts = s_div_parts;
    return 1;
}

void replay_session_set_verdict_path(const char *path)
{
    snprintf(s_verdict_path, sizeof s_verdict_path, "%s", path ? path : "");
}

static const char *digest_parts_text(unsigned parts, char *out, size_t cap)
{
    static const char *const names[4] = {"core", "av", "aux", "ext"};
    size_t n = 0;
    out[0] = 0;
    for (unsigned k = 0; k < 4; ++k)
        if (parts & (1u << k)) n += (size_t)snprintf(out + n, n < cap ? cap - n : 0, "%s%s", n ? "+" : "", names[k]);
    if (!out[0]) snprintf(out, cap, "none");
    return out;
}

static void json_string(FILE *f, const char *s)
{
    fputc('"', f);
    for (; s && *s; ++s) {
        const unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') fprintf(f, "\\%c", c);
        else if (c < 0x20) fprintf(f, "\\u%04x", c);
        else fputc(c, f);
    }
    fputc('"', f);
}

static void write_verdict(ReplayResult result, const char *reason)
{
    static const char *const names[] = {"incomplete", "in_sync", "diverged", "stopped_by_input", "failed"};
    char parts[32];
    FILE *f;
    if (!s_verdict_path[0] || !(f = fopen(s_verdict_path, "wb"))) return;
    fprintf(f, "{\n  \"schema\": \"psxrecomp-replay-verdict/1\",\n  \"result\": \"%s\",\n",
            names[result <= REPLAY_RESULT_FAILED ? result : 0]);
    fprintf(f, "  \"frames_played\": %u,\n  \"frames_total\": %u,\n", (unsigned)s_play_frame,
            (unsigned)s_play_frames);
    if (s_diverged)
        fprintf(f, "  \"first_divergence_frame\": %u,\n  \"divergence_parts\": \"%s\",\n", (unsigned)s_div_frame,
                digest_parts_text(s_div_parts, parts, sizeof parts));
    else
        fprintf(f, "  \"first_divergence_frame\": null,\n  \"divergence_parts\": null,\n");
    fprintf(f, "  \"divergence_parts_seen\": \"%s\",\n",
            digest_parts_text(s_div_parts_seen, parts, sizeof parts));
    fprintf(f, "  \"digests_checked\": %u,\n", s_digests_checked);
    if (s_end_reached)
        fprintf(f, "  \"end_cycle\": %llu,\n  \"recorded_end_cycle\": %llu,\n  \"differing_ram_pages\": %u,\n",
                (unsigned long long)s_end_cycle, (unsigned long long)s_end_recorded_cycle, s_end_pages);
    fputs("  \"recorded_build\": ", f); json_string(f, s_rec_build);
    fputs(",\n  \"player_build\": ", f); json_string(f, s_player_build);
    fputs(",\n  \"recorded_exe_sha256\": ", f); json_string(f, s_rec_exe);
    fputs(",\n  \"player_exe_sha256\": ", f); json_string(f, s_player_exe);
    fputs(",\n  \"recorded_platform\": ", f); json_string(f, s_rec_platform);
    fputs(",\n  \"player_platform\": ", f); json_string(f, s_player_platform);
    fputs(",\n  \"recorded_codegen\": ", f); json_string(f, s_rec_codegen);
    fputs(",\n  \"player_codegen\": ", f); json_string(f, s_player_codegen);
    fprintf(f, ",\n  \"cross_platform\": %s", s_cross_platform ? "true" : "false");
    fprintf(f, ",\n  \"power_on\": %s", s_power_on ? "true" : "false");
    fprintf(f, ",\n  \"recorded_code_units\": %s", s_rec_code_count[0] ? s_rec_code_count : "null");
    fputs(",\n  \"recorded_code_digest\": ", f);
    if (s_rec_code_digest[0]) json_string(f, s_rec_code_digest); else fputs("null", f);
    fprintf(f, ",\n  \"player_code_units\": %s", s_player_code_count[0] ? s_player_code_count : "null");
    fputs(",\n  \"player_code_digest\": ", f);
    if (s_player_code_digest[0]) json_string(f, s_player_code_digest); else fputs("null", f);
    fprintf(f, ",\n  \"code_set_match\": %s", s_code_match < 0 ? "null" : s_code_match ? "true" : "false");
    if (s_code_log_events < 0) fputs(",\n  \"code_log_events\": null", f);
    else fprintf(f, ",\n  \"code_log_events\": %d", s_code_log_events);
    fprintf(f, ",\n  \"code_units_missing_at_start\": %u", s_code_missing);
    fputs(",\n  \"native_unit_unavailable\": ", f);
    if (s_code_missing_unit[0]) json_string(f, s_code_missing_unit); else fputs("null", f);
    fputs(",\n  \"replay\": ", f); json_string(f, s_play_path);
    fputs(",\n  \"reason\": ", f); json_string(f, reason ? reason : "");
    fputs("\n}\n", f);
    fclose(f);
}

static void end_playback(ReplayResult result, const char *osd)
{
    write_verdict(result, osd);
    code_play_end();
    if (s_settings_switched) replay_host_settings_restore();
    s_settings_switched = 0;
    if (s_cards_installed) replay_host_cards_restore();
    s_cards_installed = 0;
    free(s_steps);
    s_steps = NULL;
    free(s_digests);
    s_digests = NULL;
    s_digest_count = s_digest_next = 0;
    s_state = REPLAY_IDLE;
    s_result = result;
    if (osd) replay_host_osd(osd, 2400);
}

static int refuse_play(const char *why)
{
    char msg[320];
    snprintf(msg, sizeof msg, "Replay not played: %s", why);
    fprintf(stderr, "replay: %s\n", msg);
    replay_host_osd(msg, 2600);
    s_result = REPLAY_RESULT_FAILED;
    write_verdict(REPLAY_RESULT_FAILED, msg);
    return 0;
}

/* Reads `n` bytes at `offset` into a new buffer. */
static void *read_at(FILE *f, long offset, size_t n)
{
    void *p = malloc(n ? n : 1);
    if (p && (fseek(f, offset, SEEK_SET) || fread(p, 1, n, f) != n)) {
        free(p);
        p = NULL;
    }
    return p;
}

/* The count and digest of a CODE_SET entry; both "" unless well formed. */
static void code_set_values(const char *text, char *count, size_t ccap, char *digest, size_t dcap)
{
    int ok;
    replay_identity_line_value(text, "count", count, ccap);
    replay_identity_line_value(text, "digest", digest, dcap);
    ok = count[0] && strlen(count) < 10 && strlen(digest) == 64;
    for (const char *q = count; ok && *q; ++q) ok = *q >= '0' && *q <= '9';
    for (const char *q = digest; ok && *q; ++q) ok = (*q >= '0' && *q <= '9') || (*q >= 'a' && *q <= 'f');
    if (!ok) count[0] = digest[0] = 0;
}

/* After the freeze: the code set the recording ran with against the one
 * this player holds. A difference is reported and the replay plays on: a
 * unit the replay never reaches changes nothing, and refusing would stop
 * every replay between hosts whose caches grew differently. */
static void compare_code_sets(const char *recorded)
{
    char now[REPLAY_FILE_CODE_SET_MAX + 1];
    if (recorded && recorded[0])
        code_set_values(recorded, s_rec_code_count, sizeof s_rec_code_count, s_rec_code_digest,
                        sizeof s_rec_code_digest);
    if (code_set_text(now, sizeof now))
        code_set_values(now, s_player_code_count, sizeof s_player_code_count, s_player_code_digest,
                        sizeof s_player_code_digest);
    s_code_match = !s_rec_code_digest[0] || !s_player_code_digest[0] ? -1
                   : !strcmp(s_rec_code_digest, s_player_code_digest);
    fprintf(stdout, "replay_code_set: recorded=%s:%s player=%s:%s match=%s\n",
            s_rec_code_count[0] ? s_rec_code_count : "-", s_rec_code_digest[0] ? s_rec_code_digest : "-",
            s_player_code_count[0] ? s_player_code_count : "-",
            s_player_code_digest[0] ? s_player_code_digest : "-",
            s_code_match < 0 ? "-" : s_code_match ? "1" : "0");
    if (s_code_match == 0)
        fprintf(stderr,
                "replay: compiled code differs from the recording: recorded %s units (digest %s), "
                "this player %s units (digest %s); playing on, it may go out of sync\n",
                s_rec_code_count, s_rec_code_digest, s_player_code_count, s_player_code_digest);
}

int replay_session_play_file(const char *path)
{
    ReplayFileInfo *info = NULL;
    ReplayStep *steps = NULL;
    ReplayIdentity player;
    ReplayIdentityMatch match = REPLAY_IDENTITY_REFUSE;
    uint8_t *anchor = NULL, *cards = NULL;
    unsigned char *dig = NULL;
    uint32_t (*digests)[5] = NULL;
    const char *error = NULL;
    char why[256] = "", product[REPLAY_FILE_PRODUCT_MAX + 1] = "", differs[512] = "";
    FILE *f;
    if (s_state != REPLAY_IDLE) return refuse_play("a replay is already playing or recording");
    snprintf(s_play_path, sizeof s_play_path, "%s", path ? path : "");
    s_rec_build[0] = s_player_build[0] = s_rec_exe[0] = s_player_exe[0] = 0;
    s_rec_platform[0] = s_player_platform[0] = s_rec_codegen[0] = s_player_codegen[0] = 0;
    s_cross_platform = s_power_on = s_diverged = s_end_reached = 0;
    s_play_frame = s_play_frames = 0;
    s_digests_checked = s_div_parts = s_div_parts_seen = 0;
    s_rec_code_count[0] = s_rec_code_digest[0] = s_player_code_count[0] = s_player_code_digest[0] = 0;
    s_code_match = -1;
    s_code_log_events = -1;
    s_code_missing = 0;
    s_code_missing_unit[0] = 0;
    code_play_end();
    if (!path || !(f = fopen(path, "rb"))) return refuse_play("cannot open the file");
    info = (ReplayFileInfo *)malloc(sizeof *info);
    steps = (ReplayStep *)calloc(REPLAY_FILE_MAX_STEPS, sizeof *steps);
    error = !info || !steps ? "out of memory" : replay_file_read(f, info, steps, REPLAY_FILE_MAX_STEPS);
    if (!error && info->power_on) {
        s_power_on = 1;
        if (!replay_host_at_power_on()) error = "it starts at power-on: play it from startup";
    }
    /* An anchor does not contain native card images. Every explicit playback
     * isolates recorded cards before loading or executing guest state. Older
     * incomplete anchors refuse safely rather than writing the player's files. */
    if (!error && !info->cards_offset) error = "its memory card images are missing";
    if (!error) {
        cards = (uint8_t *)calloc(2, REPLAY_FILE_CARD_BYTES);
        if (!cards) error = "out of memory";
        else if (fseek(f, info->cards_offset, SEEK_SET)) error = "cannot read the memory cards";
        for (uint32_t c = 0; !error && c < 2; ++c)
            if ((info->cards_mask >> c & 1u) &&
                fread(cards + c * REPLAY_FILE_CARD_BYTES, 1, REPLAY_FILE_CARD_BYTES, f) != REPLAY_FILE_CARD_BYTES)
                error = "cannot read the memory cards";
    }
    if (!error && !info->power_on && !(anchor = (uint8_t *)read_at(f, info->anchor_offset, info->anchor_length)))
        error = "cannot read the anchor";
    if (!error && info->digest_count) {
        const size_t n = (size_t)info->digest_count * REPLAY_FILE_DIGEST_BYTES;
        digests = (uint32_t(*)[5])malloc(info->digest_count * sizeof *digests);
        if (!digests || !(dig = (unsigned char *)read_at(f, info->digest_offset, n)))
            error = "cannot read the state digests";
        for (uint32_t i = 0; !error && i < info->digest_count; ++i)
            for (uint32_t k = 0; k < 5; ++k)
                digests[i][k] = replay_file_le32(dig + i * REPLAY_FILE_DIGEST_BYTES + 4 * k);
        for (uint32_t i = 0; !error && i < info->digest_count; ++i)
            if (digests[i][0] > info->frames || (i && digests[i][0] <= digests[i - 1][0]))
                error = "state digest order";
    }
    if (!error && info->code_log_length) {
        char *text = (char *)read_at(f, info->code_log_offset, info->code_log_length);
        if (text && !(s_code_text = (char *)realloc(text, (size_t)info->code_log_length + 1u))) free(text);
        if (!s_code_text) {
            error = "cannot read the code log";
        } else {
            s_code_text[info->code_log_length] = 0;
            if (strlen(s_code_text) != info->code_log_length ||
                code_log_parse(s_code_text, info->frames))
                error = "its code log is damaged";
        }
    }
    free(dig);
    fclose(f);
    if (!error && !replay_host_identity(&player, why, sizeof why)) error = why;
    if (!error) {
        replay_host_product(product, sizeof product);
        match = replay_identity_check(&info->id, info->product, &player, product, why, sizeof why);
        if (match == REPLAY_IDENTITY_REFUSE) error = why;
#ifdef PSX_SPEEDRUN
        char expected[80], recorded[80];
        replay_identity_line_value(product, "exe_sha256", expected, sizeof expected);
        replay_identity_line_value(info->product, "exe_sha256", recorded, sizeof recorded);
        if (!info->power_on || !expected[0] || strcmp(expected, recorded))
            error = "choose a power-on run from this exact speedrun executable";
#endif
    }
    if (!error && s_code_paced) {
        s_code_log_events = (int)s_code_ev_n;
        s_play_frames = info->frames;
        error = check_code_dependencies(s_power_on);
    }
    if (error) {
        char e[256];
        snprintf(e, sizeof e, "%s", error);
        free(info); free(steps); free(anchor); free(cards); free(digests);
        code_play_end();
        return refuse_play(e);
    }
    compare_code_sets(info->code_set);
    if (s_code_text) {
        /* Native code runs from the frame it could in the recording: the
         * units the recording started with now, the rest at their frames. */
        replay_host_code_admit(1);
        s_code_admitting = 1;
        if (s_code_paced)
            replay_host_code_capture_schedule(s_code_autocapture_input ? REPLAY_CAPTURE_INPUT_AUTOCAPTURE
                                                                       : REPLAY_CAPTURE_INPUT_LATEST);
        s_code_log_events = (int)s_code_ev_n;
        /* No rescan here: the recording started with no rescan either, and
         * a rescan changes which indexed units the guest can call. */
        for (; s_code_ev_next < s_code_ev_n && s_code_ev[s_code_ev_next].op == 'S'; ++s_code_ev_next) {
            (void)replay_host_code_admit_unit(s_code_ev[s_code_ev_next].unit);
            s_code_missing += replay_host_code_unit(s_code_ev[s_code_ev_next].unit, 0, 0) <= 0;
        }
        fprintf(stdout, "replay_code_log: events=%u start_units=%u missing=%u\n", (unsigned)s_code_ev_n,
                (unsigned)s_code_ev_next, s_code_missing);
        if (s_code_paced)
            fprintf(stdout, "replay_capture_input: %s\n", s_code_autocapture_input ? "autocapture" : "latest");
        if (s_code_missing)
            fprintf(stderr, "replay: %u native code units the recording started with are not in this cache; "
                            "playing on, it may go out of sync\n", s_code_missing);
    } else {
        fprintf(stderr, "replay: the file has no code log: native code may start at other frames\n");
    }
    snprintf(s_rec_build, sizeof s_rec_build, "%s", info->id.build);
    snprintf(s_player_build, sizeof s_player_build, "%s", player.build);
    replay_identity_line_value(info->product, "exe_sha256", s_rec_exe, sizeof s_rec_exe);
    replay_identity_line_value(product, "exe_sha256", s_player_exe, sizeof s_player_exe);
    replay_identity_line_value(info->product, "platform", s_rec_platform, sizeof s_rec_platform);
    replay_identity_line_value(product, "platform", s_player_platform, sizeof s_player_platform);
    replay_identity_line_value(info->product, "codegen", s_rec_codegen, sizeof s_rec_codegen);
    replay_identity_line_value(product, "codegen", s_player_codegen, sizeof s_player_codegen);
    /* The same commit built for another platform has another exe by
     * construction: the same build, not a different one. */
    s_cross_platform = !strcmp(s_rec_build, s_player_build) && s_rec_platform[0] && s_player_platform[0] &&
                       strcmp(s_rec_platform, s_player_platform);
    replay_host_settings_apply(info->settings, differs, sizeof differs);
    s_settings_switched = 1;
    s_steps = steps;
    s_digests = digests;
    s_cards_installed = replay_host_cards_install(cards, info->cards_mask);
    free(cards);
    if (!s_cards_installed) {
        free(info); free(anchor);
        end_playback(REPLAY_RESULT_FAILED, "Replay not played: its memory cards cannot be inserted");
        return 0;
    }
    if (!s_power_on && !replay_host_load_anchor(anchor, info->anchor_length)) {
        free(info); free(anchor);
        end_playback(REPLAY_RESULT_FAILED, "Replay not played: the anchor state cannot be loaded");
        return 0;
    }
    free(anchor);
    s_end = info->end;
    s_play_steps = info->steps;
    s_play_frames = info->frames;
    s_play_step = 0;
    s_play_left = s_play_steps ? steps[0].frames : 0;
    s_takeover_armed = 0;
    s_digest_count = info->digest_count;
    s_digest_next = 0;
    s_result = REPLAY_RESULT_NONE;
    /* A power-on replay feeds record 1 at this boundary, as it was recorded. */
    s_state = s_power_on ? REPLAY_PLAYING : REPLAY_LOADING;
    if (s_cross_platform) {
        char msg[160];
        snprintf(msg, sizeof msg, "Replay from the same build on another platform (%s)", s_rec_platform);
        replay_host_osd(msg, 2600);
    } else if (match == REPLAY_IDENTITY_OTHER_BUILD) {
        replay_host_osd("Replay from a different build: it may go out of sync", 2600);
        fprintf(stderr, "replay: recorded on build %s (exe %s), this is %s (exe %s)\n", s_rec_build,
                s_rec_exe[0] ? s_rec_exe : "?", s_player_build, s_player_exe[0] ? s_player_exe : "?");
    } else if (s_code_match == 0) {
        replay_host_osd("Replay recorded with other compiled code: it may go out of sync", 2600);
    } else if (differs[0]) {
        char msg[640];
        snprintf(msg, sizeof msg, "Replay may go out of sync: different %s", differs);
        replay_host_osd(msg, 2600);
    } else {
        replay_host_osd("Replay playing", 1200);
    }
    if (differs[0]) fprintf(stderr, "replay: settings this build cannot switch: %s\n", differs);
    fprintf(stdout, "replay_playing: path=%s frames=%u other_build=%d power_on=%d cross_platform=%d\n", path,
            (unsigned)info->frames, match == REPLAY_IDENTITY_OTHER_BUILD, s_power_on, s_cross_platform);
    fflush(stdout);
    free(info);
    return 1;
}

static int live_input(uint16_t buttons, const uint8_t sticks[4])
{
    if (buttons != 0xFFFFu) return 1;
    for (int i = 0; i < 4; ++i) {
        const int d = (int)sticks[i] - 0x80;
        if (d > TAKEOVER_DEADZONE || d < -TAKEOVER_DEADZONE) return 1;
    }
    return 0;
}

/* Compares the state digest recorded for this boundary, if any. */
static void check_digest(void)
{
    uint32_t d[4];
    unsigned parts = 0;
    char text[32];
    const uint32_t *want;
    if (s_digest_next >= s_digest_count || s_digests[s_digest_next][0] != s_play_frame) return;
    want = &s_digests[s_digest_next++][1];
    if (!replay_host_state_digest(d)) return;
    s_digests_checked++;
    for (unsigned k = 0; k < 4; ++k) parts |= (unsigned)(d[k] != want[k]) << k;
    /* Keep the first observed difference for diagnostics, and retain later
     * state differences for the verdict even after an AV-only warning. */
    s_div_parts_seen |= parts;
    if (!parts || s_diverged) return;
    s_diverged = 1;
    s_div_frame = s_play_frame;
    s_div_parts = parts;
    fprintf(stdout, "replay_diverged: frame=%u parts=%s core=%08x/%08x av=%08x/%08x aux=%08x/%08x ext=%08x/%08x\n",
            (unsigned)s_play_frame, digest_parts_text(parts, text, sizeof text), d[0], want[0], d[1], want[1],
            d[2], want[2], d[3], want[3]);
    fflush(stdout);
}

static void finish(void)
{
    ReplayCheckpoint *now = (ReplayCheckpoint *)malloc(sizeof *now);
    unsigned differing = 0;
    int ram, cyc, state;
    char text[32];
    if (!now) {
        end_playback(REPLAY_RESULT_FAILED, "Replay stopped: out of memory");
        return;
    }
    replay_file_checkpoint(s_play_frame, replay_host_ram(), replay_host_cycle(), now);
    ram = !memcmp(now->ram_sha256, s_end.ram_sha256, 32);
    cyc = now->cycle == s_end.cycle;
    for (uint32_t p = 0; p < REPLAY_FILE_RAM_PAGES; ++p) differing += now->pages[p] != s_end.pages[p];
    /* AV alone does not fail a replay (see REPLAY_DIGEST_AV). */
    state = !(s_div_parts_seen & ~REPLAY_DIGEST_AV);
    s_end_reached = 1;
    s_end_cycle = now->cycle;
    s_end_recorded_cycle = s_end.cycle;
    s_end_pages = differing;
    free(now);
    fprintf(stdout,
            "replay_end: frames=%u result=%s cycle=%llu recorded_cycle=%llu differing_pages=%u "
            "digests_checked=%u first_divergence=%d divergence_parts=%s\n",
            (unsigned)s_play_frame, ram && cyc && state ? "in_sync" : "out_of_sync",
            (unsigned long long)s_end_cycle, (unsigned long long)s_end.cycle, differing, s_digests_checked,
            s_diverged ? (int)s_div_frame : -1, digest_parts_text(s_diverged ? s_div_parts : 0, text, sizeof text));
    fflush(stdout);
    if (ram && cyc && state) {
        end_playback(REPLAY_RESULT_IN_SYNC, "Replay finished (in sync)");
    } else {
        char msg[160];
        snprintf(msg, sizeof msg, "Replay finished (out of sync: %u RAM pages, cycle %+lld)", differing,
                 (long long)(s_end_cycle - s_end.cycle));
        end_playback(REPLAY_RESULT_OUT_OF_SYNC, msg);
    }
}

static int play_boundary(uint16_t live, const uint8_t live_sticks[4], uint16_t *out_buttons,
                         uint8_t out_sticks[4])
{
    const ReplayStep *s;
    const char *why = NULL;
    if (s_code_admitting && !code_apply(s_play_frame, &why)) {
        end_playback(REPLAY_RESULT_FAILED, why);
        return 0;
    }
    check_digest();
    if (s_play_frame == s_play_frames) {
        finish();
        return 0;
    }
    /* Live input takes over once the pad has been neutral after the start
     * (the press that started playback does not count). */
    if (live_input(live, live_sticks)) {
        if (s_takeover_armed) {
            end_playback(REPLAY_RESULT_TAKEN_OVER, "Playback stopped: you have control");
            return 0;
        }
    } else {
        s_takeover_armed = 1;
    }
    s = &s_steps[s_play_step];
    *out_buttons = s->buttons;
    /* File order LY,LX,RY,RX; host order LX,LY,RX,RY. */
    out_sticks[0] = s->axes_ly_lx_ry_rx[1];
    out_sticks[1] = s->axes_ly_lx_ry_rx[0];
    out_sticks[2] = s->axes_ly_lx_ry_rx[3];
    out_sticks[3] = s->axes_ly_lx_ry_rx[2];
    s_play_frame++;
    if (--s_play_left == 0 && ++s_play_step < s_play_steps) s_play_left = s_steps[s_play_step].frames;
    return 1;
}

/* ---- Recording ---- */

#define RAM_BYTES (2u << 20)
#define REC_DIGEST_CAP (REPLAY_FILE_MAX_FRAMES / REPLAY_DIGEST_INTERVAL + 2u)

static char s_rec_path[PATH_BYTES];
static int s_stop_requested;
static ReplayWord *s_words;
static uint32_t s_frames, s_rec_steps;
static ReplayIdentity s_rec_id;
static char s_rec_settings[REPLAY_FILE_SETTINGS_MAX + 1];
static char s_rec_product[REPLAY_FILE_PRODUCT_MAX + 1];
static char s_rec_code_set[REPLAY_FILE_CODE_SET_MAX + 1];
static char *s_rec_code_log;
static size_t s_rec_code_log_len, s_rec_code_log_cap;
static size_t s_rec_code_log_committed;
static int s_rec_code_log_full;
static uint8_t *s_anchor;
static size_t s_anchor_size;
/* Most recent safe END checkpoint, with no staged copy of guest RAM. */
static ReplayCheckpoint s_record_end;
static uint32_t (*s_rec_digests)[5];
static uint32_t s_rec_digest_count;
static int s_rec_power_on;
static uint8_t *s_rec_cards;
static uint32_t s_rec_cards_mask;
static uint64_t s_input_profile;
static int s_record_prepared;

static void free_recording(void)
{
    free(s_words); s_words = NULL;
    free(s_anchor); s_anchor = NULL; s_anchor_size = 0;
    free(s_rec_digests); s_rec_digests = NULL; s_rec_digest_count = 0;
    free(s_rec_cards); s_rec_cards = NULL; s_rec_cards_mask = 0;
    s_rec_power_on = 0;
    s_rec_code_set[0] = 0;
    replay_host_code_watch(NULL);
    free(s_rec_code_log); s_rec_code_log = NULL;
    s_rec_code_log_len = s_rec_code_log_cap = s_rec_code_log_committed = 0;
    s_rec_code_log_full = 0;
    s_frames = s_rec_steps = 0;
    s_record_end.frame = 0;
    s_stop_requested = 0;
    s_record_prepared = 0;
}

/* One CODE_LOG line. Past REPLAY_FILE_CODE_LOG_MAX the log is dropped. */
static void code_log_add(uint32_t frame, char op, const char *unit)
{
    char head[24];
    const int hn = snprintf(head, sizeof head, "%u %c ", (unsigned)frame, op);
    const size_t need = (size_t)hn + strlen(unit) + 1u;
    if (s_rec_code_log_full) return;
    if ((op != 'R' && op != 'A' && op != 'K' && op != 'C' && !code_unit_name_ok(unit)) ||
        s_rec_code_log_len + need > REPLAY_FILE_CODE_LOG_MAX) {
        s_rec_code_log_full = 1;
        fprintf(stderr, "replay: cannot represent another native code event\n");
        return;
    }
    if (s_rec_code_log_len + need + 1u > s_rec_code_log_cap) {
        size_t cap = s_rec_code_log_cap ? s_rec_code_log_cap : 4096u;
        char *grown;
        while (cap < s_rec_code_log_len + need + 1u) cap *= 2u;
        if (!(grown = (char *)realloc(s_rec_code_log, cap))) {
            s_rec_code_log_full = 1;
            return;
        }
        s_rec_code_log = grown;
        s_rec_code_log_cap = cap;
    }
    s_rec_code_log_len += (size_t)snprintf(s_rec_code_log + s_rec_code_log_len, need + 1u, "%s%s\n", head, unit);
}

/* A unit became runnable before the boundary s_frames records next, or
 * (op 'R', no unit) the host rescanned its code cache. */
static void code_watch(char op, const char *unit)
{
    if (s_state == REPLAY_RECORDING) code_log_add(s_frames, op, unit ? unit : "-");
}

/* At the recording's first boundary: the units it starts with, and from
 * now each one that becomes runnable. The compiler keeps running. */
static void code_log_start(void)
{
    unsigned count = 0;
    char *lines = replay_host_code_set(&count);
    if (code_set_text(s_rec_code_set, sizeof s_rec_code_set)) {
        char n[16], digest[72];
        code_set_values(s_rec_code_set, n, sizeof n, digest, sizeof digest);
        fprintf(stdout, "replay_code_set: recorded=%s:%s\n", n, digest);
    }
    for (char *p = lines; p && *p;) {
        char *e = strchr(p, '\n');
        if (!e) break;
        *e = 0;
        code_log_add(0, 'S', p);
        p = e + 1;
    }
    free(lines);
    code_log_add(0, 'A', "-");
    /* A recording compiles each capture itself (overlay_autocapture_watch);
     * K tells its playback to do the same. */
    code_log_add(0, 'K', "-");
    replay_host_code_watch(code_watch);
}

static int refuse_record(const char *why)
{
    char msg[320];
    snprintf(msg, sizeof msg, "Replay not recorded: %s", why);
    replay_host_osd(msg, 2200);
    fprintf(stderr, "replay: %s\n", msg);
    return 0;
}

static int file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f) fclose(f);
    return f != NULL;
}

static int create_exclusive(const char *path, FILE **out)
{
#ifdef _WIN32
    int fd = _open(path, _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
    *out = fd < 0 ? NULL : _fdopen(fd, "wb");
    if (!*out && fd >= 0) _close(fd);
#else
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    *out = fd < 0 ? NULL : fdopen(fd, "wb");
    if (!*out && fd >= 0) close(fd);
#endif
    return *out != NULL;
}

/* An anchored recording arms here and starts at the boundary after its
 * anchor reloads; a power-on recording starts at this boundary. */
static int begin_recording(const char *path, int power_on)
{
    char why[256] = "";
    if (!path || !path[0] || strlen(path) >= PATH_BYTES) return refuse_record("no file name");
    if (s_state != REPLAY_IDLE) return refuse_record("a replay is playing or recording");
    if (file_exists(path)) return refuse_record("the file already exists");
    if (power_on && !replay_host_at_power_on()) return refuse_record("a replay from power-on must start at boot");
    if (!replay_host_can_record(why, sizeof why)) return refuse_record(why);
    if (!replay_host_recording_input_contract(&s_input_profile, why, sizeof why)) return refuse_record(why);
    memset(&s_rec_id, 0, sizeof s_rec_id);
    if (!replay_host_identity(&s_rec_id, why, sizeof why)) return refuse_record(why);
    s_words = (ReplayWord *)malloc(REPLAY_FILE_MAX_FRAMES * sizeof *s_words);
    s_rec_digests = (uint32_t (*)[5])malloc(REC_DIGEST_CAP * sizeof *s_rec_digests);
    s_rec_cards = (uint8_t *)calloc(2, REPLAY_FILE_CARD_BYTES);
    if (!s_words || !s_rec_digests || !s_rec_cards) {
        free_recording();
        return refuse_record("out of memory");
    }
    if (power_on && !replay_host_cards_capture(s_rec_cards, &s_rec_cards_mask)) {
        free_recording();
        return refuse_record("the memory cards cannot be read");
    }
    if (!power_on && !replay_host_request_anchor()) {
        free_recording();
        return refuse_record("the anchor state cannot be saved now");
    }
    replay_host_settings_capture(s_rec_settings, sizeof s_rec_settings);
    replay_host_product(s_rec_product, sizeof s_rec_product);
    snprintf(s_rec_path, sizeof s_rec_path, "%s", path);
    s_result = REPLAY_RESULT_NONE;
    if (!power_on) {
        s_state = REPLAY_ARMING;
        return 1;
    }
    s_rec_power_on = 1;
    s_state = REPLAY_RECORDING;
    code_log_start();
    replay_host_osd("Recording replay from power-on", 1600);
    fprintf(stdout, "replay_recording: path=%s power_on=1 cards=%u\n", s_rec_path, (unsigned)s_rec_cards_mask);
    fflush(stdout);
    return 1;
}

int replay_session_record_to(const char *path) { return begin_recording(path, 0); }
int replay_session_record_power_on(const char *path) { return begin_recording(path, 1); }

void replay_session_stop_record(void)
{
    if (s_state == REPLAY_ARMING || s_state == REPLAY_RECORDING) s_stop_requested = 1;
}

/* Writes the recording through its retained checkpoint to the new file
 * `path` and reads it back with the reader playback uses. Returns NULL, or
 * the reason; a file this call created is removed on failure. */
static const char *write_recording(const char *path)
{
    const char *error = NULL;
    FILE *f = NULL;
    if (!create_exclusive(path, &f)) error = "the file already exists or cannot be created";
    if (!error) {
        ReplayFileOut o;
        memset(&o, 0, sizeof o);
        o.id = &s_rec_id;
        o.words = s_words;
        o.frames = s_record_end.frame;
        o.end = &s_record_end;
        o.anchor = s_anchor;
        o.anchor_length = (uint32_t)s_anchor_size;
        o.settings = s_rec_settings;
        o.digests = (const uint32_t (*)[5])s_rec_digests;
        o.digest_count = s_rec_digest_count;
        o.product = s_rec_product[0] ? s_rec_product : NULL;
        o.code_set = s_rec_code_set[0] ? s_rec_code_set : NULL;
        if (s_rec_code_log_committed) {
            s_rec_code_log[s_rec_code_log_committed] = '\0';
            o.code_log = s_rec_code_log;
        }
        o.power_on = s_rec_power_on;
        o.cards_mask = s_rec_cards_mask;
        /* Inserted images in slot order, for both supported starting points. */
        o.cards = s_rec_cards_mask == 2u ? s_rec_cards + REPLAY_FILE_CARD_BYTES : s_rec_cards;
        error = replay_file_write(f, &o);
        if (fclose(f) && !error) error = "close error";
        if (error) remove(path);
    }
    if (!error) {
        ReplayFileInfo *info = (ReplayFileInfo *)malloc(sizeof *info);
        ReplayStep *steps = (ReplayStep *)malloc(REPLAY_FILE_MAX_STEPS * sizeof *steps);
        FILE *r = fopen(path, "rb");
        error = !info || !steps || !r ? "cannot reopen the replay" : replay_file_read(r, info, steps, REPLAY_FILE_MAX_STEPS);
        if (r) fclose(r);
        if (!error && (info->frames != s_record_end.frame || info->anchor_length != s_anchor_size ||
                       info->digest_count != s_rec_digest_count || info->power_on != s_rec_power_on ||
                       info->cards_mask != s_rec_cards_mask || strcmp(info->code_set, s_rec_code_set) ||
                       info->code_log_length != s_rec_code_log_committed))
            error = "the replay does not read back identically";
        free(info);
        free(steps);
        if (error) remove(path);
    }
    return error;
}

/* Writes the recording through its last verified guest boundary. */
static void finish_recording(void)
{
    char msg[PATH_BYTES + 64];
    const char *error;
    s_state = REPLAY_IDLE;
    if (!s_record_end.frame) {
        replay_host_osd("Replay not saved: nothing was recorded", 2000);
        free_recording();
        return;
    }
    error = write_recording(s_rec_path);
    if (error) {
        snprintf(msg, sizeof msg, "Replay not saved: %s", error);
        fprintf(stderr, "replay: %s (%s)\n", msg, s_rec_path);
    } else {
        snprintf(msg, sizeof msg, "Replay saved");
        fprintf(stdout, "replay_recorded: path=%s frames=%u\n", s_rec_path, (unsigned)s_record_end.frame);
        fflush(stdout);
    }
    replay_host_osd(msg, 2200);
    free_recording();
}

void replay_session_checkpoint_at_boundary(void)
{
    if (s_state != REPLAY_RECORDING || !s_frames || s_rec_code_log_full ||
        s_record_end.frame == s_frames)
        return;
    replay_file_checkpoint(s_frames, replay_host_ram(), replay_host_cycle(),
                           &s_record_end);
    s_rec_code_log_committed = s_rec_code_log_len;
}

void replay_session_on_state_restore(void)
{
    if (s_state != REPLAY_RECORDING) return;
    fprintf(stderr, "replay_recording_stopped: a save state was restored; valid_frames=%u\n", (unsigned)s_record_end.frame);
    finish_recording();
    replay_host_osd("Replay recording stopped: a save state was restored", 3000);
}

/* Called after all ordinary samplers, before the guest consumes this input.
 * The format carries only P1. Keep the previous completed prefix rather than
 * claiming to record a frame with unrepresented input or device changes. */
static int recording_input_supported(void)
{
    uint64_t profile;
    char why[256] = "";
    char message[320];
    if (replay_host_recording_input_contract(&profile, why, sizeof why) && profile == s_input_profile) return 1;
    if (!why[0]) snprintf(why, sizeof why, "the controller configuration changed");
    replay_session_checkpoint_at_boundary();
    fprintf(stderr, "replay_recording_stopped: %s; valid_frames=%u\n", why, (unsigned)s_record_end.frame);
    finish_recording();
    snprintf(message, sizeof message, "Replay recording stopped: %s", why);
    replay_host_osd(message, 3000);
    return 0;
}

/* At boundary s_frames, record the word P1 gets after checking that recording
 * can continue. A stop at this boundary retains its exact checkpoint. */
static void record_boundary(uint16_t b, const uint8_t sticks[4])
{
    ReplayWord w;
    int new_step;
    /* Standalone hosts/tests may combine the pre-sample and observation call
     * at one boundary. main prepares before the real sampler mutates SIO. */
    if (!s_record_prepared) replay_session_prepare_record_boundary();
    if (s_state != REPLAY_RECORDING) return;
    if (!recording_input_supported()) return;
    if (s_stop_requested) {
        replay_session_checkpoint_at_boundary();
        finish_recording();
        return;
    }
    w.buttons = b;
    /* File order LY,LX,RY,RX; host order LX,LY,RX,RY. */
    w.axes_ly_lx_ry_rx[0] = sticks[1]; w.axes_ly_lx_ry_rx[1] = sticks[0];
    w.axes_ly_lx_ry_rx[2] = sticks[3]; w.axes_ly_lx_ry_rx[3] = sticks[2];
    new_step = !s_frames || s_words[s_frames - 1].buttons != w.buttons ||
               memcmp(s_words[s_frames - 1].axes_ly_lx_ry_rx, w.axes_ly_lx_ry_rx, 4);
    if (s_frames == REPLAY_FILE_MAX_FRAMES || (new_step && s_rec_steps == REPLAY_FILE_MAX_STEPS)) {
        replay_host_osd("Replay stopped: length limit reached", 2200);
        replay_session_checkpoint_at_boundary();
        finish_recording();
        return;
    }
    s_rec_steps += (uint32_t)new_step;
    s_words[s_frames++] = w;
    s_record_prepared = 0;
}

static int arm_boundary(void)
{
    uint8_t *data = NULL;
    size_t size = 0;
    const int r = replay_host_take_anchor(&data, &size, s_rec_cards, &s_rec_cards_mask);
    if (r == 0) return 0;
    if (r < 0 || !data || !size || size > REPLAY_FILE_MAX_EXT / 2) {
        free(data);
        free_recording();
        s_state = REPLAY_IDLE;
        replay_host_osd("Replay not recorded: the anchor state could not be saved", 2400);
        return 0;
    }
    s_anchor = data;
    s_anchor_size = size;
    if (s_stop_requested) {
        free_recording();
        s_state = REPLAY_IDLE;
        replay_host_osd("Replay cancelled", 1200);
        return 0;
    }
    s_state = REPLAY_RECORDING;
    code_log_start();
    replay_host_osd("Recording replay", 1200);
    fprintf(stdout, "replay_recording: path=%s power_on=0\n", s_rec_path);
    fflush(stdout);
    return 1;
}

void replay_session_prepare_record_boundary(void)
{
    if (s_state == REPLAY_ARMING && !arm_boundary()) return;
    if (s_state != REPLAY_RECORDING || s_record_prepared) return;
    if (s_rec_code_log_full) {
        finish_recording();
        replay_host_osd("Replay recording stopped: native code log is full", 3000);
        return;
    }
    if (s_frames == 1 || s_frames % REPLAY_DIGEST_INTERVAL == 0)
        replay_session_checkpoint_at_boundary();
    if (s_frames % REPLAY_DIGEST_INTERVAL == 0 && s_rec_digest_count < REC_DIGEST_CAP) {
        uint32_t d[4];
        if (replay_host_state_digest(d)) {
            s_rec_digests[s_rec_digest_count][0] = s_frames;
            memcpy(&s_rec_digests[s_rec_digest_count][1], d, sizeof d);
            s_rec_digest_count++;
        }
    }
    s_record_prepared = 1;
}

int replay_session_boundary(uint16_t live, const uint8_t live_sticks[4], uint16_t *out_buttons,
                            uint8_t out_sticks[4])
{
    switch (s_state) {
    case REPLAY_IDLE:
        return 0;
    case REPLAY_ARMING:
        if (!arm_boundary()) return 0;
        /* Boundary 0 records its input. */
        /* fall through */
    case REPLAY_RECORDING:
        record_boundary(live, live_sticks);
        if (s_state != REPLAY_RECORDING) return 0;
        /* Recording observes the ordinary sampler; it never owns input. */
        return 0;
    case REPLAY_LOADING: {
        const int r = replay_host_take_load_result();
        if (r == 0) return 0;
        if (r < 0) {
            end_playback(REPLAY_RESULT_FAILED, "Replay not played: its anchor state does not load in this build");
            return 0;
        }
        s_state = REPLAY_PLAYING;
        return play_boundary(live, live_sticks, out_buttons, out_sticks);
    }
    case REPLAY_PLAYING:
        return play_boundary(live, live_sticks, out_buttons, out_sticks);
    }
    return 0;
}

void replay_session_shutdown(void)
{
    if (s_state == REPLAY_RECORDING) {
        finish_recording();
    } else if (s_state == REPLAY_ARMING) {
        free_recording();
        s_state = REPLAY_IDLE;
    } else if (s_state != REPLAY_IDLE) {
        end_playback(REPLAY_RESULT_NONE, NULL);
    }
}
