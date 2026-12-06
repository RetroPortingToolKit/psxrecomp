/* Unit test: input record/replay file format and player (input_replay_format.c). */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "input_replay.h"

static char s_dir[512];

static void path_for(char *out, size_t cap, const char *name) {
    snprintf(out, cap, "%s/%s", s_dir, name);
}

static IrPad pad_for(uint32_t f) {
    IrPad p;
    p.buttons = (uint16_t)(0xFFFFu ^ (f & 0xFFu));
    p.sticks[0] = (uint8_t)f; p.sticks[1] = (uint8_t)(f >> 1);
    p.sticks[2] = (uint8_t)(255 - f); p.sticks[3] = 0x80;
    p.type = 7;   /* SIO_PAD_DUALSHOCK value does not matter here */
    return p;
}

static void hashes_for(uint32_t f, uint64_t h[IR_REGIONS]) {
    for (unsigned r = 0; r < IR_REGIONS; ++r) h[r] = (uint64_t)f * 1000003u + r;
}

/* Writes a recording: segment 0 at frame 0 (id 0xA0), segment 1 at frame 100
 * (id 0xB1), 150 frames, hashes every 60 frames; `end` = write the 'E' mark. */
static void write_rec(const char *path, int end) {
    FILE *f = fopen(path, "wb");
    assert(f);
    IrHeader h;
    memset(&h, 0, sizeof h);
    h.version = IR_VERSION; h.hash_interval = IR_HASH_INTERVAL; h.regions = IR_REGIONS;
    for (int i = 0; i < 32; ++i) h.exe_sha256[i] = (uint8_t)i;
    snprintf(h.stage, sizeof h.stage, "fossil-field");
    memset(h.exec_id, 'a', 64); h.exec_id[64] = 0;
    assert(ir_write_header(f, &h));
    IrSegment s0 = { 0, 3, 0xA0 }, s1 = { 100, 4, 0xB1 };
    assert(ir_write_segment(f, &s0, 0));
    for (uint32_t fr = 0; fr < 150; ++fr) {
        if (fr == 100) assert(ir_write_segment(f, &s1, 1));
        if (fr % IR_HASH_INTERVAL == 0) {
            uint64_t hh[IR_REGIONS]; hashes_for(fr, hh);
            assert(ir_write_hashes(f, fr, hh));
        }
        IrPad p = pad_for(fr);
        assert(ir_write_pad(f, fr, &p));
    }
    if (end) assert(ir_write_end(f, 150));
    fclose(f);
}

static const char *read_path(const char *path, IrRecording *r) {
    FILE *f = fopen(path, "rb");
    assert(f);
    const char *why = ir_read(f, r);
    fclose(f);
    return why;
}

static void patch_u32(const char *path, long off, uint32_t v) {
    FILE *f = fopen(path, "r+b");
    assert(f);
    unsigned char b[4] = { (unsigned char)v, (unsigned char)(v >> 8), (unsigned char)(v >> 16), (unsigned char)(v >> 24) };
    assert(fseek(f, off, SEEK_SET) == 0);
    assert(fwrite(b, 1, 4, f) == 4);
    fclose(f);
}

static void test_round_trip(void) {
    char p[600]; path_for(p, sizeof p, "ir_round.rec");
    write_rec(p, 1);
    IrRecording r;
    const char *why = read_path(p, &r);
    assert(why == NULL);
    assert(r.ended);
    assert(r.frames == 150);
    assert(r.hdr.version == IR_VERSION && r.hdr.regions == IR_REGIONS);
    assert(!strcmp(r.hdr.stage, "fossil-field"));
    assert(strlen(r.hdr.exec_id) == 64 && r.hdr.exec_id[63] == 'a');
    assert(r.hdr.exe_sha256[31] == 31);
    for (uint32_t fr = 0; fr < 150; ++fr) {
        IrPad a = pad_for(fr), b = r.pads[fr];
        assert(a.buttons == b.buttons && a.type == b.type && !memcmp(a.sticks, b.sticks, 4));
    }
    assert(r.seg_count == 2 && r.segs[1].frame == 100 && r.segs[1].slot == 4 && r.segs[1].state_id == 0xB1);
    assert(r.hash_count == 3 && r.hashes[2].frame == 120 && r.hashes[2].have == 0xFFFFu);
    ir_free(&r);

    /* Cut short (no end mark, half a record at the tail): readable, not ended. */
    write_rec(p, 0);
    FILE *f = fopen(p, "ab"); assert(f); fwrite("PPPPPPP", 1, 7, f); fclose(f);
    why = read_path(p, &r);
    assert(why == NULL && !r.ended && r.frames == 150);
    ir_free(&r);
    remove(p);
}

static void test_header_mismatch(void) {
    char p[600]; path_for(p, sizeof p, "ir_bad.rec");
    IrRecording r;
    write_rec(p, 1);
    FILE *f = fopen(p, "r+b"); assert(f); fputc('X', f); fclose(f);   /* magic */
    assert(read_path(p, &r) != NULL);
    write_rec(p, 1); patch_u32(p, 8, 99);                             /* version */
    assert(read_path(p, &r) != NULL);
    write_rec(p, 1); patch_u32(p, 12, 64);                            /* header size */
    assert(read_path(p, &r) != NULL);
    write_rec(p, 1); patch_u32(p, 20, 8);                             /* region count */
    assert(read_path(p, &r) != NULL);
    /* A pad frame gap is refused: frame of the first pad record 0 -> 5. */
    write_rec(p, 1);
    patch_u32(p, (long)IR_HEADER_BYTES + (1 + IR_REGIONS) * IR_RECORD_BYTES + 4, 5);  /* S, 16 H, then P#0 */
    assert(read_path(p, &r) != NULL);
    /* Unknown record kind refused. */
    write_rec(p, 1);
    f = fopen(p, "r+b"); assert(f); fseek(f, (long)IR_HEADER_BYTES, SEEK_SET); fputc('Z', f); fclose(f);
    assert(read_path(p, &r) != NULL);
    remove(p);
}

static void test_player_divergence(void) {
    char p[600]; path_for(p, sizeof p, "ir_play.rec");
    write_rec(p, 1);
    IrRecording r;
    assert(read_path(p, &r) == NULL);
    IrPlayer pl;
    assert(ir_player_start(&pl, &r, 0x1234) == -1);

    /* Segment 0: frames 0..99, hashes at 0 and 60. Matching run: ok. */
    assert(ir_player_start(&pl, &r, 0xA0) == 0);
    uint32_t n = 0;
    IrPad got;
    for (;;) {
        if (ir_player_wants_hash(&pl)) {
            uint64_t hh[IR_REGIONS]; hashes_for(pl.frame, hh);
            assert(ir_player_check_hash(&pl, hh) == 0);
        }
        if (!ir_player_next(&pl, &got)) break;
        IrPad want = pad_for(n);
        assert(got.buttons == want.buttons && !memcmp(got.sticks, want.sticks, 4));
        ++n;
    }
    assert(n == 100 && pl.done && !pl.diverged && pl.checks == 2);

    /* Segment 1 starts at frame 100 and ends at 150; hash at 120 differs in
     * region 5 -> diverged at frame 120, reported once. */
    assert(ir_player_start(&pl, &r, 0xB1) == 1);
    assert(pl.frame == 100);
    n = 0;
    int reports = 0;
    for (;;) {
        if (ir_player_wants_hash(&pl)) {
            uint64_t hh[IR_REGIONS]; hashes_for(pl.frame, hh);
            if (pl.frame >= 120) hh[5] ^= 1;
            reports += ir_player_check_hash(&pl, hh);
        }
        if (!ir_player_next(&pl, &got)) break;
        ++n;
    }
    assert(n == 50 && reports == 1 && pl.diverged && pl.diverge_frame == 120 && pl.diverge_mask == (1u << 5));
    ir_free(&r);
    remove(p);
}

static void test_ram_hash(void) {
    static uint8_t ram[2u << 20];
    uint64_t a[IR_REGIONS], b[IR_REGIONS];
    memset(ram, 0x11, sizeof ram);
    ir_ram_hash(ram, sizeof ram, a);
    ram[3u * (128u << 10) + 77] ^= 0x40;               /* region 3 */
    ir_ram_hash(ram, sizeof ram, b);
    for (unsigned r = 0; r < IR_REGIONS; ++r) assert((a[r] == b[r]) == (r != 3));
    uint8_t sha[32]; for (int i = 0; i < 32; ++i) sha[i] = (uint8_t)(i + 1);
    assert(ir_state_id(sha) == 0x0807060504030201ull);
}

int main(int argc, char **argv) {
    snprintf(s_dir, sizeof s_dir, "%s", argc > 1 ? argv[1] : ".");
    test_round_trip();
    test_header_mismatch();
    test_player_divergence();
    test_ram_hash();
    printf("input_replay_test OK\n");
    return 0;
}
