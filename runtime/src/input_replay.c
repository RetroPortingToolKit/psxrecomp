/* Input record / replay: runtime glue. See input_replay.h. */
#include "input_replay.h"
#include "execution_profile.h"
#include "host_executable_identity.h"
#include "psx_sha256.h"
#include "savestate.h"
#include "sio.h"
#include <stdlib.h>
#include <string.h>

extern uint8_t *g_psx_ram;
extern void (*g_sio_pad_read_hook)(uint16_t *buttons, uint8_t sticks[4], uint8_t type);
#define IR_RAM_BYTES (2u << 20)

int g_input_replay_on = 0;

enum { IR_OFF = 0, IR_RECORD = 1, IR_REPLAY = 2 };
static int s_init = 0;
static int s_mode = IR_OFF;
static char s_path[1024];
static void (*s_quit)(void) = NULL;

/* record */
static FILE *s_out = NULL;
static int s_recording = 0;          /* a segment has started */
static uint32_t s_frame = 0;
static uint32_t s_segments = 0;
static int s_reload_after_save = 1;
static int s_closed = 0;

/* replay */
static IrRecording s_rec;
static IrPlayer s_player;
static int s_playing = 0;
static int s_exe_match = 0;
static int s_exit_at_end = 0;
static uint32_t s_type_mismatch = 0;
static uint8_t s_play_type = 0;

static int env_flag(const char *name, int dflt)
{
    const char *v = getenv(name);
    if (!v || !*v) return dflt;
    return !(v[0] == '0' || v[0] == 'n' || v[0] == 'N' || v[0] == 'f' || v[0] == 'F');
}

static void hex8(const uint8_t *b, char *out)   /* first 8 bytes as hex */
{
    static const char d[] = "0123456789abcdef";
    for (int i = 0; i < 8; ++i) { out[2 * i] = d[b[i] >> 4]; out[2 * i + 1] = d[b[i] & 15]; }
    out[16] = 0;
}

/* Reads a whole file. Caller frees. */
static uint8_t *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t *buf = NULL;
    size_t cap = 0, n = 0;
    for (;;) {
        if (n == cap) {
            cap = cap ? cap * 2 : (2u << 20);
            uint8_t *nb = (uint8_t *)realloc(buf, cap);
            if (!nb) { free(buf); fclose(f); return NULL; }
            buf = nb;
        }
        size_t got = fread(buf + n, 1, cap - n, f);
        n += got;
        if (got == 0) break;
    }
    fclose(f);
    *len = n;
    return buf;
}

static void default_stage(char *out, size_t cap)
{
    const char *base = s_path;
    for (const char *p = s_path; *p; ++p) if (*p == '/' || *p == '\\') base = p + 1;
    snprintf(out, cap, "%s", base);
    char *dot = strrchr(out, '.');
    if (dot) *dot = 0;
}

void input_replay_init(void)
{
#ifdef PSX_SPEEDRUN
    /* Do not mix legacy development streams with the file controller. */
    return;
#endif
    if (s_init) return;
    s_init = 1;
    const char *rec = getenv("PSX_X_INPUT_RECORD");
    const char *rep = getenv("PSX_X_INPUT_REPLAY");
    if (rec && *rec && rep && *rep) {
        fprintf(stderr, "[replay] input record/replay OFF: both PSX_X_INPUT_RECORD and PSX_X_INPUT_REPLAY set\n");
        return;
    }
    uint8_t exe[32];
    memset(exe, 0, sizeof exe);
    const int have_exe = psx_running_executable_sha256(exe);
    char exe_hex[17];
    hex8(exe, exe_hex);
    if (rec && *rec) {
        snprintf(s_path, sizeof s_path, "%s", rec);
        s_out = fopen(s_path, "wb");
        if (!s_out) {
            fprintf(stderr, "[replay] input RECORD OFF: cannot create %s\n", s_path);
            return;
        }
        IrHeader h;
        memset(&h, 0, sizeof h);
        h.version = IR_VERSION;
        h.hash_interval = IR_HASH_INTERVAL;
        h.regions = IR_REGIONS;
        memcpy(h.exe_sha256, exe, 32);
        snprintf(h.exec_id, sizeof h.exec_id, "%s", PSX_EXECUTION_ID);
        const char *stage = getenv("PSX_X_INPUT_STAGE");
        if (stage && *stage) snprintf(h.stage, sizeof h.stage, "%s", stage);
        else default_stage(h.stage, sizeof h.stage);
        ir_write_header(s_out, &h);
        fflush(s_out);
        s_reload_after_save = env_flag("PSX_X_INPUT_RECORD_RELOAD", 1);
        s_mode = IR_RECORD;
        g_input_replay_on = 1;
        g_sio_pad_read_hook = input_replay_on_pad_read;
        atexit(input_replay_shutdown);
        fprintf(stderr, "[replay] input RECORD ON -> %s (stage=%s exe=%s%s exec_id=%.16s; starts at the next "
                        "state load; quick save = new segment%s)\n",
                s_path, h.stage, have_exe ? exe_hex : "?", have_exe ? "" : " unknown", h.exec_id,
                s_reload_after_save ? " + reload" : "");
        return;
    }
    if (rep && *rep) {
        snprintf(s_path, sizeof s_path, "%s", rep);
        FILE *f = fopen(s_path, "rb");
        if (!f) {
            fprintf(stderr, "[replay] input REPLAY OFF: cannot open %s\n", s_path);
            return;
        }
        const char *why = ir_read(f, &s_rec);
        fclose(f);
        if (why) {
            fprintf(stderr, "[replay] input REPLAY OFF: %s refused: %s\n", s_path, why);
            return;
        }
        s_exe_match = have_exe && memcmp(exe, s_rec.hdr.exe_sha256, 32) == 0;
        char rec_hex[17];
        hex8(s_rec.hdr.exe_sha256, rec_hex);
        s_exit_at_end = env_flag("PSX_X_INPUT_REPLAY_EXIT", 0);
        const int exec_match = strcmp(s_rec.hdr.exec_id, PSX_EXECUTION_ID) == 0;
        s_mode = IR_REPLAY;
        g_input_replay_on = 1;
        g_sio_pad_read_hook = input_replay_on_pad_read;
        fprintf(stderr, "[replay] input REPLAY ON <- %s (stage=%s frames=%u segments=%u hashes=%u%s; "
                        "recorded exe=%s this exe=%s: %s; execution identity %s; exit at end=%d)\n",
                s_path, s_rec.hdr.stage, s_rec.frames, s_rec.seg_count, s_rec.hash_count,
                s_rec.ended ? "" : " not closed", rec_hex, exe_hex,
                s_exe_match ? "same build" : "OTHER BUILD (drift = not a fix failure)",
                exec_match ? "same" : "DIFFERS (its save states will be rejected by this build)", s_exit_at_end);
        return;
    }
    fprintf(stderr, "[replay] input record/replay OFF (PSX_X_INPUT_RECORD / PSX_X_INPUT_REPLAY not set)\n");
}

void input_replay_set_quit_handler(void (*quit)(void)) { s_quit = quit; }

int input_replay_recording(void) { return s_mode == IR_RECORD && s_recording; }

int input_replay_playing(uint8_t *type)
{
    if (!s_playing) return 0;
    if (type) *type = s_play_type;
    return 1;
}

static void hash_ram(uint64_t out[IR_REGIONS])
{
    if (g_psx_ram) ir_ram_hash(g_psx_ram, IR_RAM_BYTES, out);
    else memset(out, 0, sizeof(uint64_t) * IR_REGIONS);
}

static void replay_finish(const char *why)
{
    const IrPlayer *p = &s_player;
    const uint32_t played = p->frame - p->start_frame;
    if (p->diverged)
        fprintf(stderr, "[replay] done %u frames (segment %d, frames %u..%u, %s), diverged at frame %u "
                        "(+%u after start, regions 0x%04x), %u hash checks, type mismatches %u%s\n",
                played, p->segment, p->start_frame, p->frame, why, p->diverge_frame,
                p->diverge_frame - p->start_frame, p->diverge_mask, p->checks, s_type_mismatch,
                s_exe_match ? "" : "; recorded on another exe");
    else
        fprintf(stderr, "[replay] ok %u frames (segment %d, frames %u..%u, %s), %u hash checks, "
                        "type mismatches %u%s\n",
                played, p->segment, p->start_frame, p->frame, why, p->checks, s_type_mismatch,
                s_exe_match ? "" : "; recorded on another exe");
    s_playing = 0;
}

void input_replay_on_pad_read(uint16_t *buttons, uint8_t sticks[4], uint8_t type)
{
    if (s_mode == IR_RECORD) {
        if (!s_recording || !s_out) return;
        if (s_frame % IR_HASH_INTERVAL == 0) {
            uint64_t h[IR_REGIONS];
            hash_ram(h);
            ir_write_hashes(s_out, s_frame, h);
        }
        IrPad p;
        p.buttons = *buttons;
        memcpy(p.sticks, sticks, 4);
        p.type = type;
        ir_write_pad(s_out, s_frame, &p);
        s_frame++;
        if (s_frame % IR_HASH_INTERVAL == 0) fflush(s_out);
        if (s_frame % (IR_HASH_INTERVAL * 60u) == 0)
            fprintf(stderr, "[replay] recording frame %u (segment %u)\n", s_frame, s_segments - 1);
        return;
    }
    if (s_mode != IR_REPLAY || !s_playing) return;
    if (ir_player_wants_hash(&s_player)) {
        uint64_t h[IR_REGIONS];
        hash_ram(h);
        if (ir_player_check_hash(&s_player, h))
            fprintf(stderr, "[replay] diverged at frame %u (+%u after segment %d start, regions 0x%04x)%s\n",
                    s_player.diverge_frame, s_player.diverge_frame - s_player.start_frame,
                    s_player.segment, s_player.diverge_mask,
                    s_exe_match ? "" : " [recorded on another exe]");
    }
    IrPad p;
    if (!ir_player_next(&s_player, &p)) {
        replay_finish("segment end");
        if (s_exit_at_end && s_quit) {
            fprintf(stderr, "[replay] PSX_X_INPUT_REPLAY_EXIT=1: quitting\n");
            s_quit();
        }
        return;
    }
    if (p.type != type && s_type_mismatch++ == 0)
        fprintf(stderr, "[replay] pad type differs at frame %u (recorded %u, now %u)\n",
                s_player.frame - 1, (unsigned)p.type, (unsigned)type);
    s_play_type = p.type;
    *buttons = p.buttons;
    memcpy(sticks, p.sticks, 4);
}

void input_replay_on_state_saved(int slot, const char *path)
{
    (void)path;
    if (s_mode != IR_RECORD || !s_recording || !s_reload_after_save) return;
    fprintf(stderr, "[replay] state saved in slot %d at frame %u: reloading it to start segment %u\n",
            slot, s_frame, s_segments);
    savestate_request_load(slot);
}

void input_replay_on_state_loaded(int slot, const char *path)
{
    if (s_mode == IR_OFF) return;
    size_t len = 0;
    uint8_t *data = (path && *path) ? read_file(path, &len) : NULL;
    uint8_t sha[32];
    memset(sha, 0, sizeof sha);
    if (data) psx_sha256_compute(data, len, sha);
    const uint64_t id = ir_state_id(sha);
    char id_hex[17];
    hex8(sha, id_hex);

    if (s_mode == IR_RECORD) {
        if (!s_out) { free(data); return; }
        char seg_path[1100];
        snprintf(seg_path, sizeof seg_path, "%s.seg%u.pst", s_path, s_segments);
        int copied = 0;
        if (data) {
            FILE *f = fopen(seg_path, "wb");
            if (f) { copied = fwrite(data, 1, len, f) == len; fclose(f); }
        }
        IrSegment s = { s_frame, (uint32_t)slot, id };
        ir_write_segment(s_out, &s, s_segments);
        fflush(s_out);
        fprintf(stderr, "[replay] record segment %u starts at frame %u (slot %d state %s -> %s%s)\n",
                s_segments, s_frame, slot, id_hex, seg_path, copied ? "" : " COPY FAILED");
        s_segments++;
        s_recording = 1;
        /* Same as replay: port 1 answers from the first poll of the segment
         * (a copy without a host pad would otherwise start disconnected). */
        sio_set_pad_connected(0, 1);
        free(data);
        return;
    }
    free(data);
    if (s_playing) replay_finish("interrupted by a state load");
    s_type_mismatch = 0;
    const int seg = ir_player_start(&s_player, &s_rec, id);
    if (seg < 0) {
        fprintf(stderr, "[replay] loaded slot %d state %s matches no segment of the recording: replay idle\n",
                slot, id_hex);
        return;
    }
    s_playing = !s_player.done;
    s_play_type = s_player.frame < s_rec.frames ? s_rec.pads[s_player.frame].type : 0;
    if (s_playing) {
        /* Port 1 must answer from the first poll on, also with no host pad
         * (the runtime's per-VBlank sampler then keeps it so). */
        sio_set_pad_connected(0, 1);
        if (s_play_type != SIO_PAD_DIGITAL) sio_set_pad_config_capable(0, 1);
        sio_request_pad_type(0, s_play_type);
    }
    fprintf(stderr, "[replay] start segment %d (slot %d state %s): frames %u..%u (%u frames)\n",
            seg, slot, id_hex, s_player.start_frame, s_player.end_frame,
            s_player.end_frame - s_player.start_frame);
}

void input_replay_shutdown(void)
{
    if (s_mode != IR_RECORD || s_closed) return;
    s_closed = 1;
    s_recording = 0;                 /* the pad hook stops writing first */
    if (!s_out) return;
    ir_write_end(s_out, s_frame);
    fclose(s_out);
    s_out = NULL;
    fprintf(stderr, "[replay] recording closed: %u frames, %u segments -> %s\n", s_frame, s_segments, s_path);
}
