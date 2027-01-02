#include "gpu_embedded_fmv.hpp"
#include "cdrom.h"
#include "gpu_fmv_hd.h"
#include "gpu_gl_renderer.h"
#include "gpu_render.h"
#include "mdec.h"

#include <array>
#include <atomic>
#include <bitset>
#include <cstring>
#include <memory>
#include <new>
#include <utility>
#include <vector>

namespace embedded_fmv {
struct Decode {
    FmvHdTile id;
    uint64_t stream, first_upload;
    std::vector<uint8_t> bytes;
};
struct Placement {
    int x = 0, y = 0;
    std::shared_ptr<const Decode> decode;
    bool unavailable = false;
    bool drawn = false;
};

static bool observing;
// Only the emulation thread changes authority. A manifest, preload or
// unrelated stream must never switch the native colour / feedback path.
static bool active;
static uint64_t matched_stream;
static std::atomic<bool> drew_movie{false};
static std::atomic<bool> restored{false};

bool enabled() { return observing; }
bool armed() { return active; }

static void set_armed(bool on) {
    if (active == on) return;
    if (!gpu_hd_textures_replacements_enabled() && !gpu_hd_textures_dump_enabled())
        gl_renderer_set_hd_texture_mode(on ? GL_HD_TEXTURE_MOVIE_ONLY : 0);
    active = on;
}

static std::atomic<uint64_t> current_stream{0};
static std::array<std::shared_ptr<const Decode>, 4> pending;
static std::array<Placement, 4> valid, copying;
static unsigned next_pending, next_slot;
struct Upload { int x, y, w, h; };
static std::array<Upload, 256> uploads;
static uint64_t upload_count;
static uint64_t warmed_stream = UINT64_MAX;
static std::atomic<int> stream_start{-1};

/* A game can seed both movie buffers with a copy of a menu still before
 * the first decode. Keep these placements separate from the movie clock
 * and from the pack's upload history. Never fabricate an upload. */
static StillCopy seed{};
static std::array<StillCopy, 4> stills{};
static unsigned next_still;

static void clear_movie() {
    pending = {};
    valid = {};
    copying = {};
    next_pending = next_slot = 0;
    upload_count = 0;
    drew_movie.store(false);
}

void reset() {
    // Restages may occur while replaying GPU commands. Leave the mode
    // switch to the guest thread at its next safe boundary.
    clear_movie();
    restored.store(true);
    seed = {};
    stills = {};
    next_still = 0;
}

/* Emulation thread, before the guest can DMA out the first macroblock.
 * Identification only schedules existing FMVHD003 PNG/JPEG workers. */
static void decoded(const uint8_t *data, uint32_t size) {
    if (gr_backend() != GR_BACKEND_OPENGL) return;
    const uint64_t stream = cdrom_get_stream_generation();
    const int start = cdrom_get_stream_start_lba();
    // An unrelated decode after a seek can precede the next vblank.
    current_stream.store(stream);
    stream_start.store(start);
    FmvHdTile id{};
    if (!gpu_fmv_hd_identify_tile(data, size, start, cdrom_get_delivered_lba(), &id)) return;
    try {
        auto item = std::make_shared<Decode>();
        item->id = id;
        item->stream = stream;
        item->bytes.assign(data, data + size);
        // An upload submitted before this decode must never count toward
        // its coverage, even when it contains identical words. Acquire the
        // renderer only for a matched command, before reading upload_count.
        gl_renderer_render_thread_sync("embedded_fmv_decode");
        set_armed(true);
        restored.store(false);
        matched_stream = stream;
        item->first_upload = upload_count;
        pending[next_pending++ % pending.size()] = std::move(item);
    } catch (const std::bad_alloc&) {
        /* A display enhancement must not affect MDEC or guest timing. */
    }
}

void attach(bool have_vram) {
    warmed_stream = UINT64_MAX;
    stream_start.store(-1);
    set_armed(false);
    drew_movie.store(false);
    observing = have_vram && gr_backend() == GR_BACKEND_OPENGL && gpu_fmv_hd_has_tiles();
    mdec_set_rgb555_observer(observing ? decoded : nullptr);
}

static bool overlaps(int start, int length, int pos, int size, int span) {
    start &= span - 1;
    return length >= span || (start < pos + size && start + length > pos) ||
           start + length > pos + span;
}

void invalidate(int x, int y, int w, int h) {
    if (!observing || w <= 0 || h <= 0) return;
    if (w > 1024 || h > 512) {
        reset();
        return;
    }
    for (auto& s : stills) {
        if (!s.w) continue;
        if ((overlaps(x, w, s.x, s.w, 1024) && overlaps(y, h, s.y, s.h, 512)) ||
            (overlaps(x, w, s.sx, s.w, 1024) && overlaps(y, h, s.sy, s.h, 512))) s = {};
    }
    for (auto& p : valid) {
        if (!p.decode) continue;
        const auto& id = p.decode->id;
        if (overlaps(x, w, p.x, id.width, 1024) && overlaps(y, h, p.y, id.height, 512))
            p = {};
    }
}

/* A signature alone never authorizes a draw. Require every word, including
 * STP and the unsampled border, to agree with the actual decoder output. */
static bool identical(const Decode& d, int x, int y, const uint16_t *vram) {
    const auto& id = d.id;
    if (!vram || x < 0 || y < 0 || x > 1024 - id.width || y > 512 - id.height)
        return false;
    for (int v = 0; v < id.height; ++v) {
        const uint16_t *row = vram + (y + v) * 1024 + x;
        for (int u = 0; u < id.width; ++u) {
            const int block = id.row_major ? v / 16 * ((id.width + 15) / 16) + u / 16
                                           : u / 16 * ((id.height + 15) / 16) + v / 16;
            const int at = 2 * (block * 256 + (v & 15) * 16 + (u & 15));
            if (row[u] != (d.bytes[at] | (d.bytes[at + 1] << 8))) return false;
        }
    }
    return true;
}

static void admit(Placement p) {
    invalidate(p.x, p.y, p.decode->id.width, p.decode->id.height);
    valid[next_slot++ % valid.size()] = std::move(p);
}

/* The next decode may be byte-identical to the previous occupant.
 * Never consume a pending decode on the first strip of a repeated pose. */
static bool complete(const Decode& d, int x, int y) {
    const int width = d.id.width, height = d.id.height;
    // The last upload is already anchored at a corner of this placement.
    const auto& last = uploads[(upload_count - 1) % uploads.size()];
    if (last.w == width && last.h == height) return true;
    std::array<std::bitset<256>, 256> written{};
    for (uint64_t i = upload_count; i > d.first_upload && upload_count - i < uploads.size();) {
        const Upload& a = uploads[--i % uploads.size()];
        if (a.x < x || a.y < y || a.x + a.w > x + width || a.y + a.h > y + height) continue;
        std::bitset<256> columns;
        columns.set();
        columns >>= columns.size() - a.w;
        columns <<= a.x - x;
        for (int j = 0; j < a.h; ++j) written[a.y - y + j] |= columns;
    }
    for (int j = 0; j < height; ++j)
        if (written[j].count() != size_t(width)) return false;
    return true;
}

/* Observe canonical post-mask VRAM. Anchor on either end of an upload so
 * whole frames, horizontal strips, vertical strips and final tiles work. */
void uploaded(int x, int y, int w, int h, const uint16_t *vram) {
    if (!observing) return;
    if (w < 1 || h < 1 || w > 1024 || h > 512 || (w == 1024 && h == 512)) {
        reset();
        return;
    }
    invalidate(x, y, w, h);
    const uint64_t stream = current_stream.load();
    if (x < 0 || y < 0 || x > 1024 - w || y > 512 - h) return;
    uploads[upload_count++ % uploads.size()] = {x, y, w, h};
    for (unsigned age = 1; age <= pending.size(); ++age) {
        auto& d = pending[(next_pending - age) % pending.size()];
        if (!d) continue;
        if (d->stream != stream || upload_count - d->first_upload > uploads.size()) {
            d.reset();
            continue;
        }
        if (w > d->id.width || h > d->id.height) continue;
        for (int top : {y + h - d->id.height, y})
            for (int left : {x + w - d->id.width, x})
                if (identical(*d, left, top, vram) && complete(*d, left, top)) {
                    // The latest matching decode wins. Do not resurrect an
                    // older copy of the same pose on a later upload.
                    for (unsigned i = age + 1; i <= pending.size(); ++i) {
                        auto& old = pending[(next_pending - i) % pending.size()];
                        if (old && old->bytes == d->bytes) old.reset();
                    }
                    admit({left, top, std::move(d)});
                    return;
                }
    }
}

void begin_copy(int sx, int sy, int dx, int dy, int w, int h, bool track_still) {
    if (!observing) return;
    if (w < 1 || h < 1 || w > 1024 || h > 512) {
        reset();
        return;
    }
    seed = {};
    copying = {};
    if (sx < 0 || sy < 0 || dx < 0 || dy < 0 ||
        sx > 1024 - w || dx > 1024 - w || sy > 512 - h || dy > 512 - h) {
        invalidate(dx, dy, w, h);
        return;
    }
    if (track_still && w <= 256 && h <= 256 &&
        (sx + w <= dx || dx + w <= sx || sy + h <= dy || dy + h <= sy))
        seed = {sx, sy, dx, dy, w, h};
    size_t n = 0;
    for (const auto& p : valid)
        if (p.decode && sx <= p.x && sy <= p.y && sx + w >= p.x + p.decode->id.width &&
            sy + h >= p.y + p.decode->id.height)
            copying[n++] = {dx + p.x - sx, dy + p.y - sy, p.decode, p.unavailable, p.drawn};
    invalidate(dx, dy, w, h);
}

void end_copy(const uint16_t *vram) {
    if (!observing) return;
    if (seed.w && vram) {
        const auto s = seed;
        seed = {};
        int v = 0;
        for (; v < s.h; ++v)
            if (std::memcmp(vram + (s.sy + v) * 1024 + s.sx,
                            vram + (s.y + v) * 1024 + s.x, 2 * s.w)) break;
        if (v == s.h) stills[next_still++ % stills.size()] = s;
    }
    for (auto& p : copying)
        if (p.decode && (p.drawn || p.decode->stream == current_stream.load()) &&
            identical(*p.decode, p.x, p.y, vram))
            admit(std::move(p));
    copying = {};
}

/* Only replace a draw fully contained in a proven C16 region. Keep
 * rasterization, texture coordinates, masking and primitive order intact. */
int acquire(uint16_t tp, const int *uv, uint32_t window, int semi,
            const uint16_t *vram, uint64_t generation, GpuHdTextureImage *out) {
    if (!observing || !out || !uv || ((tp >> 7) & 3) != 2 || (window & 1023) ||
        uv[0] < 0 || uv[1] < 0 || uv[2] > 255 || uv[3] > 255 || uv[0] > uv[2] || uv[1] > uv[3])
        return 0;
    const int bx = (tp & 15) * 64, by = (tp & 16) * 16;
    for (auto& p : valid) {
        if (!p.decode || p.unavailable) continue;
        const auto& id = p.decode->id;
        if (bx + uv[0] < p.x || by + uv[1] < p.y ||
            bx + uv[2] >= p.x + id.width || by + uv[3] >= p.y + id.height) continue;
        // A seek retires pending work. The guest may still draw the old
        // occupant until the next upload, including a verified copy of it.
        if (p.decode->stream != current_stream.load() &&
            (!p.drawn || !identical(*p.decode, p.x, p.y, vram))) continue;
        *out = {};
        out->cache_key = (uint64_t(id.movie) << 32) | uint32_t(id.source);
        out->generation = ~generation; // Disjoint from static pack generations.
        if (!gl_renderer_hd_texture_cached(out->cache_key, out->generation, &out->width, &out->height)) {
            FmvHdImage image{};
            if (!gpu_fmv_hd_tile_image(&id, &image)) {
                /* Keep both triangles native if the decoder misses the draw.
                 * The next verified upload gets a fresh readiness decision. */
                p.unavailable = true;
                return 0;
            }
            out->rgba = image.rgba;
            out->width = image.w;
            out->height = image.h;
        }
        out->stride = 4 * out->width;
        out->source_width = id.width;
        out->source_height = id.height;
        out->origin_u = p.x - bx;
        out->origin_v = p.y - by;
        out->alpha_mode = 1; // Native STP for each sampled word.
        p.drawn = true;
        drew_movie.store(true);
        return 1;
    }
    // A copy may precede SetLoc. Its dimensions alone are not proof.
    for (const auto& s : stills) {
        if (!s.w || bx + uv[0] < s.x || by + uv[1] < s.y ||
            bx + uv[2] >= s.x + s.w || by + uv[3] >= s.y + s.h) continue;
        if (gpu_fmv_hd_matches_tile_size(stream_start.load(), s.w, s.h))
            return acquire_still(s, bx, by, semi, out);
    }
    return 0;
}

static void tick() {
    if (!observing || gr_backend() != GR_BACKEND_OPENGL) return;
    const uint64_t stream = cdrom_get_stream_generation();
    current_stream.store(stream);
    const int start = cdrom_get_stream_start_lba();
    stream_start.store(start);
    // A verified image may still be displayed during a seek. Return
    // authority on the first idle vblank after leaving its stream. Recheck
    // after draining the worker so queued draws count as well.
    const bool drawn = drew_movie.exchange(false);
    if (active && (stream != matched_stream || restored.load()) && !drawn) {
        gl_renderer_render_thread_sync("embedded_fmv_retire");
        if (!drew_movie.exchange(false)) {
            set_armed(false);
            // A texture pack can remain active past the lifetime of the movie.
            clear_movie();
        }
    }
    if (stream != warmed_stream) {
        warmed_stream = stream;
        gpu_fmv_hd_preload_tiles(start);
    }
}
} // namespace embedded_fmv

extern "C" void gpu_hd_textures_movie_tick(void) {
    embedded_fmv::tick();
}
