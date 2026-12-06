/* Input record/replay: file format and player logic. See input_replay.h.
 * Pure (no runtime state), unit-tested by tests/test_input_replay.c. */
#include "input_replay.h"
#include <stdlib.h>
#include <string.h>

static void put16(unsigned char *p, uint16_t v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void put32(unsigned char *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (unsigned char)(v >> (8 * i)); }
static void put64(unsigned char *p, uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = (unsigned char)(v >> (8 * i)); }
static uint16_t get16(const unsigned char *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t get32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t get64(const unsigned char *p) { return (uint64_t)get32(p) | ((uint64_t)get32(p + 4) << 32); }

int ir_write_header(FILE *f, const IrHeader *h)
{
    unsigned char b[IR_HEADER_BYTES];
    memset(b, 0, sizeof b);
    memcpy(b, IR_MAGIC, sizeof IR_MAGIC);          /* 7 chars + NUL */
    put32(b + 8, h->version);
    put32(b + 12, IR_HEADER_BYTES);
    put32(b + 16, h->hash_interval);
    put32(b + 20, h->regions);
    memcpy(b + 24, h->exe_sha256, 32);
    size_t n = strlen(h->stage);
    if (n >= IR_STAGE_MAX) n = IR_STAGE_MAX - 1;
    memcpy(b + 56, h->stage, n);
    n = strlen(h->exec_id);
    if (n > 64) n = 64;
    memcpy(b + 120, h->exec_id, n);
    return fwrite(b, 1, sizeof b, f) == sizeof b;
}

static int write_rec(FILE *f, char kind, uint8_t a, uint16_t bval, uint32_t frame, uint64_t data)
{
    unsigned char b[IR_RECORD_BYTES];
    b[0] = (unsigned char)kind;
    b[1] = a;
    put16(b + 2, bval);
    put32(b + 4, frame);
    put64(b + 8, data);
    return fwrite(b, 1, sizeof b, f) == sizeof b;
}

int ir_write_pad(FILE *f, uint32_t frame, const IrPad *p)
{
    const uint64_t st = (uint64_t)p->sticks[0] | ((uint64_t)p->sticks[1] << 8) |
                        ((uint64_t)p->sticks[2] << 16) | ((uint64_t)p->sticks[3] << 24);
    return write_rec(f, 'P', p->type, p->buttons, frame, st);
}

int ir_write_hashes(FILE *f, uint32_t frame, const uint64_t region[IR_REGIONS])
{
    for (unsigned r = 0; r < IR_REGIONS; ++r)
        if (!write_rec(f, 'H', (uint8_t)r, 0, frame, region[r])) return 0;
    return 1;
}

int ir_write_segment(FILE *f, const IrSegment *s, uint32_t index)
{
    return write_rec(f, 'S', (uint8_t)s->slot, (uint16_t)index, s->frame, s->state_id);
}

int ir_write_end(FILE *f, uint32_t frames)
{
    return write_rec(f, 'E', 0, 0, frames, 0);
}

void ir_free(IrRecording *r)
{
    if (!r) return;
    free(r->pads);
    free(r->hashes);
    free(r->segs);
    memset(r, 0, sizeof *r);
}

static const char *fail(IrRecording *r, const char *why)
{
    ir_free(r);
    return why;
}

const char *ir_read(FILE *f, IrRecording *out)
{
    memset(out, 0, sizeof *out);
    unsigned char b[IR_HEADER_BYTES];
    if (fread(b, 1, sizeof b, f) != sizeof b) return "short header";
    if (memcmp(b, IR_MAGIC, sizeof IR_MAGIC) != 0) return "bad magic (not an input recording)";
    out->hdr.version = get32(b + 8);
    if (out->hdr.version != IR_VERSION) return "unsupported version";
    if (get32(b + 12) != IR_HEADER_BYTES) return "header size mismatch";
    out->hdr.hash_interval = get32(b + 16);
    out->hdr.regions = get32(b + 20);
    if (out->hdr.regions != IR_REGIONS) return "RAM hash region count mismatch";
    if (out->hdr.hash_interval == 0) return "hash interval 0";
    memcpy(out->hdr.exe_sha256, b + 24, 32);
    memcpy(out->hdr.stage, b + 56, IR_STAGE_MAX);
    out->hdr.stage[IR_STAGE_MAX - 1] = 0;
    memcpy(out->hdr.exec_id, b + 120, 64);
    out->hdr.exec_id[64] = 0;

    uint32_t pad_cap = 0, hash_cap = 0, seg_cap = 0;
    unsigned char rec[IR_RECORD_BYTES];
    while (fread(rec, 1, sizeof rec, f) == sizeof rec) {
        const char kind = (char)rec[0];
        const uint8_t a = rec[1];
        const uint16_t bv = get16(rec + 2);
        const uint32_t frame = get32(rec + 4);
        const uint64_t data = get64(rec + 8);
        if (out->ended) return fail(out, "record after end mark");
        if (kind == 'P') {
            if (frame != out->frames) return fail(out, "pad frame gap");
            if (out->frames >= IR_MAX_FRAMES) return fail(out, "too many frames");
            if (out->frames == pad_cap) {
                pad_cap = pad_cap ? pad_cap * 2 : 4096;
                IrPad *np = (IrPad *)realloc(out->pads, pad_cap * sizeof *np);
                if (!np) return fail(out, "out of memory");
                out->pads = np;
            }
            IrPad *p = &out->pads[out->frames++];
            p->type = a;
            p->buttons = bv;
            for (int i = 0; i < 4; ++i) p->sticks[i] = (uint8_t)(data >> (8 * i));
        } else if (kind == 'H') {
            if (a >= IR_REGIONS) return fail(out, "hash region out of range");
            if (frame != out->frames) return fail(out, "hash not at the next pad frame");
            IrHashSet *h = out->hash_count ? &out->hashes[out->hash_count - 1] : NULL;
            if (!h || h->frame != frame) {
                if (out->hash_count == hash_cap) {
                    hash_cap = hash_cap ? hash_cap * 2 : 256;
                    IrHashSet *nh = (IrHashSet *)realloc(out->hashes, hash_cap * sizeof *nh);
                    if (!nh) return fail(out, "out of memory");
                    out->hashes = nh;
                }
                h = &out->hashes[out->hash_count++];
                memset(h, 0, sizeof *h);
                h->frame = frame;
            }
            h->region[a] = data;
            h->have |= 1u << a;
        } else if (kind == 'S') {
            if (frame != out->frames) return fail(out, "segment not at the next pad frame");
            if (bv != out->seg_count) return fail(out, "segment index out of order");
            if (out->seg_count >= IR_MAX_SEGMENTS) return fail(out, "too many segments");
            if (out->seg_count == seg_cap) {
                seg_cap = seg_cap ? seg_cap * 2 : 16;
                IrSegment *ns = (IrSegment *)realloc(out->segs, seg_cap * sizeof *ns);
                if (!ns) return fail(out, "out of memory");
                out->segs = ns;
            }
            IrSegment *s = &out->segs[out->seg_count++];
            s->frame = frame;
            s->slot = a;
            s->state_id = data;
        } else if (kind == 'E') {
            if (frame != out->frames) return fail(out, "end mark frame mismatch");
            out->ended = 1;
        } else {
            return fail(out, "unknown record kind");
        }
    }
    if (out->seg_count == 0) return fail(out, "no segment (recording never started)");
    return NULL;
}

void ir_ram_hash(const uint8_t *ram, size_t len, uint64_t out[IR_REGIONS])
{
    const size_t region = len / IR_REGIONS;
    for (unsigned r = 0; r < IR_REGIONS; ++r) {
        const uint8_t *p = ram + (size_t)r * region;
        uint64_t h = 0xcbf29ce484222325ull ^ (uint64_t)r;
        for (size_t i = 0; i + 8 <= region; i += 8) {
            uint64_t w;
            memcpy(&w, p + i, 8);
            h = (h ^ w) * 0x100000001b3ull;
            h ^= h >> 29;
        }
        out[r] = h;
    }
}

uint64_t ir_state_id(const uint8_t sha256[32])
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | sha256[i];
    return v;
}

int ir_player_start(IrPlayer *p, const IrRecording *rec, uint64_t state_id)
{
    memset(p, 0, sizeof *p);
    p->segment = -1;
    p->done = 1;
    for (uint32_t i = 0; i < rec->seg_count; ++i) {
        if (rec->segs[i].state_id != state_id) continue;
        p->rec = rec;
        p->segment = (int)i;
        p->start_frame = p->frame = rec->segs[i].frame;
        p->end_frame = (i + 1 < rec->seg_count) ? rec->segs[i + 1].frame : rec->frames;
        p->done = p->frame >= p->end_frame;
        while (p->hash_idx < rec->hash_count && rec->hashes[p->hash_idx].frame < p->frame) p->hash_idx++;
        return (int)i;
    }
    return -1;
}

int ir_player_wants_hash(IrPlayer *p)
{
    if (!p->rec || p->done) return 0;
    while (p->hash_idx < p->rec->hash_count && p->rec->hashes[p->hash_idx].frame < p->frame) p->hash_idx++;
    return p->hash_idx < p->rec->hash_count && p->rec->hashes[p->hash_idx].frame == p->frame;
}

int ir_player_check_hash(IrPlayer *p, const uint64_t region[IR_REGIONS])
{
    if (!ir_player_wants_hash(p)) return 0;
    const IrHashSet *h = &p->rec->hashes[p->hash_idx];
    uint32_t mask = 0;
    for (unsigned r = 0; r < IR_REGIONS; ++r)
        if ((h->have & (1u << r)) && h->region[r] != region[r]) mask |= 1u << r;
    p->checks++;
    if (!mask || p->diverged) return 0;
    p->diverged = 1;
    p->diverge_frame = p->frame;
    p->diverge_mask = mask;
    return 1;
}

int ir_player_next(IrPlayer *p, IrPad *out)
{
    if (!p->rec || p->done || p->frame >= p->end_frame) {
        p->done = 1;
        return 0;
    }
    *out = p->rec->pads[p->frame++];
    return 1;
}
