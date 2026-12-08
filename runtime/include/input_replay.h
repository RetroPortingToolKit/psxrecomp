/* Input record / replay for test runs (PSX_X_INPUT_RECORD / PSX_X_INPUT_REPLAY).
 *
 * OFF unless one of the environment variables is set; one boot line says
 * "[replay] input record/replay OFF" or which mode is ON.
 *
 *   PSX_X_INPUT_RECORD=<file.rec>   record port 1 as the guest reads it
 *   PSX_X_INPUT_REPLAY=<file.rec>   feed port 1 from a recording
 *   PSX_X_INPUT_STAGE=<name>        stage name stored in the header (record;
 *                                   default: the file name without extension)
 *   PSX_X_INPUT_RECORD_RELOAD=0     do not reload after a save (see segments)
 *   PSX_X_INPUT_REPLAY_EXIT=1       quit the runtime when the replay ends
 *
 * Frames. The unit is one guest pad read of port 1 (SIO 0x42 poll, or the live
 * frame of a 0x43 enter-config command): the hook sits where sio.c builds the
 * reply, so a recording holds exactly what the game read, buttons + the four
 * analog axes + the pad type, independent of the host input path. Ape Escape
 * reads the pad once per VBlank, so a frame is ~1/60 s.
 *
 * Segments. A recording starts at a save-state load (normally PSX_LOAD_SLOT at
 * boot). Every state load while recording starts a new segment: the loaded
 * .pst is copied next to the recording as <file>.seg<K>.pst and a segment
 * record stores the frame and the state's SHA-256 prefix. A quick save while
 * recording (F5) is followed by a reload of that slot (unless
 * PSX_X_INPUT_RECORD_RELOAD=0), so every save becomes a segment start that a
 * replay can reproduce exactly.
 *
 * Replay. Playback starts when a state is loaded whose file hash matches a
 * segment start; it plays that segment to its end. Every 60 frames the
 * recording holds 16 hashes of main RAM (128 KiB regions); the replay compares
 * them and logs the first mismatch:
 *   [replay] diverged at frame N (...)
 *   [replay] ok N frames (...)         or  [replay] done N frames, diverged at frame F
 * A recording made by another exe is still played; the end line then says
 * "recorded on another exe" so a drift is not counted as a fix failure.
 */
#ifndef PSX_INPUT_REPLAY_H
#define PSX_INPUT_REPLAY_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- runtime glue (input_replay.c) ---- */

/* Non-zero while recording or replay is armed; the sio hook tests only this. */
extern int g_input_replay_on;

/* Once at startup (idempotent): reads the environment, logs the boot line. */
void input_replay_init(void);
/* sio.c, logical pad 0, when a poll reply is built. May replace buttons and
 * sticks (lx, ly, rx, ry). type = the SIO_PAD_* type the reply uses. */
void input_replay_on_pad_read(uint16_t *buttons, uint8_t sticks[4], uint8_t type);
/* savestate.c after a successful save / load of `path`. */
void input_replay_on_state_saved(int slot, const char *path);
void input_replay_on_state_loaded(int slot, const char *path);
/* 1 while a replay feeds port 1 (host input should keep port 1 connected as
 * the recorded pad type); *type gets that type. */
int input_replay_playing(uint8_t *type);
/* 1 while a recording segment is running (port 1 is kept connected). */
int input_replay_recording(void);
/* Called by the runtime when it exits: closes the recording with an end mark. */
void input_replay_shutdown(void);
/* How the runtime quits (PSX_X_INPUT_REPLAY_EXIT=1). */
void input_replay_set_quit_handler(void (*quit)(void));

/* ---- file format and player (input_replay_format.c, unit-tested) ----
 *
 * Little-endian. Header (IR_HEADER_BYTES):
 *   u8[8] "APEINRP\0", u32 version, u32 header_bytes, u32 hash_interval,
 *   u32 regions, u8[32] exe SHA-256, char[64] stage (NUL padded),
 *   char[64] execution identity (PSX_EXECUTION_ID: save states only load on a
 *   build with the same one), u8[40] 0
 * Then 16-byte records: u8 kind, u8 a, u16 b, u32 frame, u64 data
 *   'P' pad      a = pad type, b = buttons (active low), data = lx|ly<<8|rx<<16|ry<<24
 *   'H' hash     a = region (0..regions-1), data = FNV-style 64-bit hash
 *   'S' segment  a = slot, b = segment index, data = first 8 bytes of the state SHA-256
 *   'E' end      frame = total frames
 * Pad records have frames 0,1,2,... without gaps. A file cut short (no 'E')
 * is still readable up to its last whole record. */

#define IR_MAGIC "APEINRP"
#define IR_VERSION 1u
#define IR_HEADER_BYTES 224u
#define IR_RECORD_BYTES 16u
#define IR_REGIONS 16u
#define IR_HASH_INTERVAL 60u
#define IR_STAGE_MAX 64u
#define IR_MAX_FRAMES (60u * 60u * 60u * 4u)   /* 4 hours */
#define IR_MAX_SEGMENTS 4096u

typedef struct {
    uint32_t version, hash_interval, regions;
    uint8_t exe_sha256[32];
    char stage[IR_STAGE_MAX];
    char exec_id[IR_STAGE_MAX + 1];
} IrHeader;

typedef struct {
    uint16_t buttons;
    uint8_t sticks[4];          /* lx, ly, rx, ry */
    uint8_t type;
} IrPad;

typedef struct {
    uint32_t frame;
    uint32_t slot;
    uint64_t state_id;          /* first 8 bytes of the state file SHA-256 */
} IrSegment;

typedef struct {
    uint32_t frame;
    uint32_t have;              /* bit r = region r present */
    uint64_t region[IR_REGIONS];
} IrHashSet;

typedef struct {
    IrHeader hdr;
    IrPad *pads; uint32_t frames;
    IrHashSet *hashes; uint32_t hash_count;
    IrSegment *segs; uint32_t seg_count;
    int ended;                  /* 'E' record present */
} IrRecording;

int ir_write_header(FILE *f, const IrHeader *h);
int ir_write_pad(FILE *f, uint32_t frame, const IrPad *p);
int ir_write_hashes(FILE *f, uint32_t frame, const uint64_t region[IR_REGIONS]);
int ir_write_segment(FILE *f, const IrSegment *s, uint32_t index);
int ir_write_end(FILE *f, uint32_t frames);

/* Reads a whole recording. NULL on success, else the reason it was refused
 * (bad magic, version, header size, region count, pad frame gap, ...). */
const char *ir_read(FILE *f, IrRecording *out);
void ir_free(IrRecording *r);

/* 16 region hashes of `len` bytes of RAM (len a multiple of 16*8). */
void ir_ram_hash(const uint8_t *ram, size_t len, uint64_t out[IR_REGIONS]);
/* First 8 bytes of a SHA-256 as a little-endian u64. */
uint64_t ir_state_id(const uint8_t sha256[32]);

typedef struct {
    const IrRecording *rec;
    int segment;
    uint32_t start_frame, end_frame, frame;
    uint32_t hash_idx;
    uint32_t checks;
    int diverged;
    uint32_t diverge_frame, diverge_mask;
    int done;
} IrPlayer;

/* Starts at the segment whose state_id matches. Returns the segment index, or
 * -1 (no match: player left idle). */
int ir_player_start(IrPlayer *p, const IrRecording *rec, uint64_t state_id);
/* 1 if the recording holds RAM hashes for the current frame. */
int ir_player_wants_hash(IrPlayer *p);
/* Compares the current frame's hashes. Returns 1 the first time a mismatch is
 * seen (diverge_frame/diverge_mask set), else 0. */
int ir_player_check_hash(IrPlayer *p, const uint64_t region[IR_REGIONS]);
/* The pad for the current frame and advance. Returns 0 (and sets done) when
 * the segment has no more frames. */
int ir_player_next(IrPlayer *p, IrPad *out);

#ifdef __cplusplus
}
#endif
#endif
