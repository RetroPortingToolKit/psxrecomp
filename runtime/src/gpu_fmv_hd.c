/* gpu_fmv_hd.c -- HD replacement of FMV movies (see gpu_fmv_hd.h).
 *
 * Recognition: a sig_w x sig_h luminance signature of the presented 24-bit frame,
 * compared (mean absolute difference) around the last recognised frame first, then over
 * the whole pack when tracking is lost. Decoding: worker threads read and decode the
 * JPEG/PNG of the upcoming frames ahead into a small ring of RGBA images.
 * Playback uses the guest cycle captured with each scanout, never host time.
 */
#include "gpu_fmv_hd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <stddef.h>

#include "psx_sdl.h"

#define STBI_NO_STDIO
#include "../third_party/stb_image.h"

#ifdef PSX_FMV_HD_TESTING
extern void *fmv_hd_test_malloc(size_t);
extern void *fmv_hd_test_realloc(void *, size_t);
extern SDL_Thread *fmv_hd_test_start_thread(SDL_ThreadFunction, void *);
#define malloc fmv_hd_test_malloc
#define realloc fmv_hd_test_realloc
#endif

#define FMV_RING         32
#define FMV_WORKERS      6
#define FMV_FILE_MAX     (64u * 1024u * 1024u)
#define FMV_DECODE_MAX   (256u * 1024u * 1024u)
#define FMV_GUEST_HZ     33868800ull
#define FMV_LOCAL_BACK   3
#define FMV_LOCAL_AHEAD  16
#define FMV_ACCEPT_LOCAL 14     /* mean difference accepted near the last frame */
#define FMV_ACCEPT_GLOBAL 9     /* mean difference accepted in a global search */
#define FMV_NEAR_GLOBAL  27     /* difference under which a vertical re-alignment is tried */

typedef struct Movie {
    char dir[1024];
    FmvHdIndexHeader h;
    uint8_t *sigs;              /* frames * sig_w * sig_h */
    int32_t *frame_lbas;        /* FMVHD003: guest sector interval per frame */
    int dy;                     /* learnt vertical offset (native lines) */
    int bound_stream;
} Movie;

typedef struct Slot {
    int movie, frame;           /* frame = HD index (source * sub + k); -1 free */
    int state;                  /* 0 free, 1 requested, 2 ready, 3 failed */
    uint8_t *rgba;
    int w, h;
    uint64_t used;
    size_t bytes;
} Slot;

static int s_init = 0, s_enabled = 0;
/* Grows while the pack loads and is fixed before the workers start: they index
 * it without the lock. FMV_FILE_MAX bounds what all the indexes may hold. */
static Movie *s_movies = NULL;
static int s_nmovies = 0, s_movies_cap = 0;
static Slot s_ring[FMV_RING];
static SDL_mutex *s_mutex;
static SDL_cond *s_cond;
static SDL_Thread *s_workers[FMV_WORKERS];
static int s_stopping;
static size_t s_decoded_bytes;
static size_t s_index_bytes;
static uint64_t s_clock = 0;
static int s_cur_movie = -1, s_cur_src = -1;
static uint64_t s_cur_since = 0;          /* guest cycle at the last source-frame change */
static FmvHdTimeline s_last_timeline;
static int s_have_timeline;
static uint64_t s_hd_frames = 0, s_queries = 0, s_misses = 0;
static uint8_t *s_tile_pixels;
static size_t s_tile_cap;
static uint8_t *s_shown = NULL;           /* copy of the presented HD frame */
static size_t s_shown_cap = 0;
static int s_shown_w = 0, s_shown_h = 0;
static int s_shown_movie = -1, s_shown_frame = -1;
static uint64_t s_shown_serial = 0;

static void reset_tracking(void) {
    s_cur_movie = s_cur_src = s_shown_movie = s_shown_frame = -1;
    s_cur_since = 0;
}

void gpu_fmv_hd_reset_tracking(void) { reset_tracking(); }

static int read_file(const char *path, uint8_t **out, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || (unsigned long)n > FMV_FILE_MAX) { fclose(f); return 0; }
    uint8_t *b = (uint8_t *)malloc((size_t)n);
    if (!b) { fclose(f); return 0; }
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return 0; }
    fclose(f);
    *out = b; *len = (size_t)n;
    return 1;
}

static void frame_path(const Movie *m, int frame, char *out, size_t cap) {
    snprintf(out, cap, "%s/frames/%06d.jpg", m->dir, frame);
    FILE *f = fopen(out, "rb");
    if (f) { fclose(f); return; }
    snprintf(out, cap, "%s/frames/%06d.png", m->dir, frame);
}

static int worker(void *arg) {
    (void)arg;
    for (;;) {
        SDL_LockMutex(s_mutex);
        Slot *job = NULL;
        while (!job) {
            if (s_stopping) { SDL_UnlockMutex(s_mutex); return 0; }
            for (int i = 0; i < FMV_RING; ++i)
                if (s_ring[i].state == 1) { job = &s_ring[i]; break; }
            if (!job) SDL_CondWait(s_cond, s_mutex);
        }
        job->state = 4;                    /* in progress */
        const int movie = job->movie, frame = job->frame;
        SDL_UnlockMutex(s_mutex);

        char path[1100];
        frame_path(&s_movies[movie], frame, path, sizeof path);
        uint8_t *file = NULL; size_t len = 0;
        int w = 0, h = 0, n = 0;
        uint8_t *rgba = NULL;
        size_t reserved = 0;
        if (read_file(path, &file, &len)) {
            if (stbi_info_from_memory(file, (int)len, &w, &h, &n) &&
                w > 0 && h > 0 && w <= 8192 && h <= 8192 &&
                (uint64_t)w * h * 4 <= FMV_DECODE_MAX) {
                const size_t need = (size_t)w * h * 4;
                SDL_LockMutex(s_mutex);
                if (!s_stopping && need <= FMV_DECODE_MAX - s_decoded_bytes) {
                    s_decoded_bytes += need;
                    reserved = need;
                }
                SDL_UnlockMutex(s_mutex);
                if (reserved) {
                    int actual_w, actual_h;
                    rgba = stbi_load_from_memory(file, (int)len, &actual_w, &actual_h, &n, 4);
                    if (rgba && (actual_w != w || actual_h != h)) {
                        stbi_image_free(rgba); rgba = NULL;
                    }
                }
            }
            free(file);
        }
        SDL_LockMutex(s_mutex);
        if (!s_stopping && job->movie == movie && job->frame == frame && job->state == 4) {
            job->rgba = rgba; job->w = w; job->h = h;
            job->bytes = rgba ? reserved : 0;
            job->state = rgba ? 2 : 3;
        } else if (rgba) {
            stbi_image_free(rgba);
            rgba = NULL;
        }
        if (!rgba) s_decoded_bytes -= reserved;
        SDL_UnlockMutex(s_mutex);
    }
    return 0;
}

/* Returns NULL, or why the movie stays native. */
static const char *load_movie(const char *dir) {
    const size_t dir_len = strlen(dir);
    if (dir_len >= sizeof ((Movie *)0)->dir) return "path too long";
    char path[1100];
    snprintf(path, sizeof path, "%s/index.bin", dir);
    uint8_t *b = NULL; size_t len = 0;
    if (!read_file(path, &b, &len)) return "index.bin missing or too large";
    FmvHdIndexHeader h;
    const size_t v2_size = offsetof(FmvHdIndexHeader, stream_lba_lo);
    if (len < v2_size) { free(b); return "index.bin truncated"; }
    memset(&h, 0, sizeof h);
    memcpy(&h, b, len >= sizeof h ? sizeof h : v2_size);
    const int v3 = memcmp(h.magic, "FMVHD003", 8) == 0;
    if (v3 && len < sizeof h) { free(b); return "index.bin truncated"; }
    /* Legacy indexes have no guest stream binding. Refuse by default: two
     * movies with the same image must never select each other's HD frame. */
    if (!v3) {
        const char *legacy = getenv("PSX_FMV_HD_LEGACY");
        if (!legacy || strcmp(legacy, "1") != 0) {
            free(b);
            return "not an FMVHD003 index";
        }
    }
    const size_t header_bytes = v3 ? sizeof h : v2_size;
    const uint64_t sig = (uint64_t)h.sig_w * h.sig_h;
    const uint64_t bytes = sig * h.frames;
    const uint64_t lba_bytes = v3 ? (uint64_t)h.frames * sizeof(int32_t) : 0;
    if ((!v3 && memcmp(h.magic, "FMVHD002", 8) != 0) || !h.frames || !h.sub ||
        (v3 && (h.stream_lba_lo < 0 || h.stream_lba_hi < h.stream_lba_lo)) ||
        !h.sig_w || h.sig_w > 64 || !h.sig_h || h.sig_h > 64 ||
        h.sub > INT_MAX / 2 || (uint64_t)h.frames * h.sub > INT_MAX - FMV_RING ||
        h.src_w > 8192 || h.src_h > 8192 || h.disp_w > 8192 || h.disp_h > 8192 ||
        h.off_x < -1 || h.off_x > 8192 || h.off_y < -1 || h.off_y > 8192 ||
        bytes > FMV_FILE_MAX - header_bytes ||
        lba_bytes > FMV_FILE_MAX - header_bytes - bytes ||
        bytes + lba_bytes > len - header_bytes) { free(b); return "invalid index.bin"; }
    if (bytes + lba_bytes > FMV_FILE_MAX - s_index_bytes) { free(b); return "pack indexes too large"; }
    if (v3) {
        for (uint32_t i = 0; i < h.frames; ++i) {
            int32_t lba;
            memcpy(&lba, b + header_bytes + (size_t)bytes + (size_t)i * sizeof lba, sizeof lba);
            /* SetLoc names the stream start; decoded frames arrive at later
             * delivered sectors, potentially far beyond that target. */
            if (lba < 0 || lba > (1 << 30)) { free(b); return "invalid sector table"; }
            if (i) {
                int32_t previous;
                memcpy(&previous, b + header_bytes + (size_t)bytes + (size_t)(i - 1) * sizeof previous,
                       sizeof previous);
                if (lba <= previous) { free(b); return "invalid sector table"; }
            }
        }
    }
    if (s_nmovies == s_movies_cap) {
        const int cap = s_movies_cap ? s_movies_cap * 2 : 16;
        Movie *grown = (Movie *)realloc(s_movies, (size_t)cap * sizeof *grown);
        if (!grown) { free(b); return "out of memory"; }
        s_movies = grown;
        s_movies_cap = cap;
    }
    Movie *m = &s_movies[s_nmovies];
    memset(m, 0, sizeof *m);
    memcpy(m->dir, dir, dir_len + 1);
    m->h = h;
    m->bound_stream = v3;
    m->sigs = (uint8_t *)malloc((size_t)bytes);
    if (!m->sigs) { free(b); return "out of memory"; }
    memcpy(m->sigs, b + header_bytes, (size_t)bytes);
    if (v3) {
        m->frame_lbas = (int32_t *)malloc((size_t)lba_bytes);
        if (!m->frame_lbas) { free(m->sigs); free(b); return "out of memory"; }
        memcpy(m->frame_lbas, b + header_bytes + (size_t)bytes, (size_t)lba_bytes);
    }
    s_index_bytes += (size_t)(bytes + lba_bytes);
    free(b);
    ++s_nmovies;
    return NULL;
}

static void init_once(void) {
    if (s_init) return;
    s_init = 1;
    char root[1024];
    const char *env = getenv("PSX_FMV_HD_DIR");
    if (env && env[0] == '0' && env[1] == 0) return;
    int root_len;
    if (env && env[0]) root_len = snprintf(root, sizeof root, "%s", env);
    else {
        const char *base = SDL_GetBasePath();
        root_len = snprintf(root, sizeof root, "%sfmv_hd", base ? base : "");
#if !defined(PSX_SDL3)
        SDL_free((void *)base);
#endif
    }
    if (root_len < 0 || (size_t)root_len >= sizeof root) return;
    /* Movie folders: liste.txt (one name per line), portable without dirent. */
    char list[1100];
    snprintf(list, sizeof list, "%s/liste.txt", root);
    uint8_t *b = NULL; size_t len = 0;
    if (!read_file(list, &b, &len)) {
        return;
    }
    char *txt = (char *)realloc(b, len + 1);
    if (!txt) { free(b); return; }
    txt[len] = 0;
    for (char *line = strtok(txt, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        if (!line[0] || line[0] == '#') continue;
        if (strchr(line, '/') || strchr(line, '\\') || strchr(line, ':') ||
            !strcmp(line, ".") || !strcmp(line, "..")) continue;
        char dir[1100];
        int dir_len = snprintf(dir, sizeof dir, "%s/%s", root, line);
        if (dir_len < 0 || (size_t)dir_len >= sizeof dir) continue;
        const char *refused = load_movie(dir);
        if (refused) fprintf(stderr, "[fmv-hd] %s stays native: %s\n", line, refused);
    }
    free(txt);
    if (!s_nmovies) return;
    s_mutex = SDL_CreateMutex();
    s_cond = SDL_CreateCond();
    if (!s_mutex || !s_cond) { gpu_fmv_hd_shutdown(); s_init = 1; return; }
    for (int i = 0; i < FMV_RING; ++i) { s_ring[i].movie = -1; s_ring[i].frame = -1; }
    for (int i = 0; i < FMV_WORKERS; ++i) {
#ifdef PSX_FMV_HD_TESTING
        s_workers[i] = fmv_hd_test_start_thread(worker, NULL);
#else
        s_workers[i] = SDL_CreateThread(worker, "psx-fmv-hd", NULL);
#endif
        if (!s_workers[i]) { gpu_fmv_hd_shutdown(); s_init = 1; return; }
    }
    s_enabled = 1;
}

void gpu_fmv_hd_shutdown(void) {
    s_enabled = 0;
    if (s_mutex) {
        SDL_LockMutex(s_mutex);
        s_stopping = 1;
        if (s_cond) SDL_CondBroadcast(s_cond);
        SDL_UnlockMutex(s_mutex);
    }
    for (int i = 0; i < FMV_WORKERS; ++i) if (s_workers[i]) {
        SDL_WaitThread(s_workers[i], NULL); s_workers[i] = NULL;
    }
    for (int i = 0; i < FMV_RING; ++i) {
        if (s_ring[i].rgba) stbi_image_free(s_ring[i].rgba);
    }
    for (int i = 0; i < s_nmovies; ++i) {
        free(s_movies[i].sigs);
        free(s_movies[i].frame_lbas);
    }
    memset(s_ring, 0, sizeof s_ring);
    free(s_movies);
    s_movies = NULL;
    s_movies_cap = 0;
    if (s_cond) SDL_DestroyCond(s_cond);
    if (s_mutex) SDL_DestroyMutex(s_mutex);
    s_cond = NULL; s_mutex = NULL;
    free(s_tile_pixels); s_tile_pixels = NULL; s_tile_cap = 0;
    free(s_shown); s_shown = NULL;
    s_shown_cap = s_decoded_bytes = s_index_bytes = 0;
    s_shown_w = s_shown_h = s_nmovies = s_init = s_stopping = 0;
    s_cur_movie = s_cur_src = s_shown_movie = s_shown_frame = -1;
    s_cur_since = s_shown_serial = s_clock = 0;
    s_have_timeline = 0;
    memset(&s_last_timeline, 0, sizeof s_last_timeline);
}

static void signature(const uint32_t *bgra, int src_w, int x0, int y0, int w, int h,
                      int sw, int sh, uint8_t *out) {
    for (int gy = 0; gy < sh; ++gy) {
        const int ya = y0 + gy * h / sh, yb = y0 + (gy + 1) * h / sh;
        for (int gx = 0; gx < sw; ++gx) {
            const int xa = x0 + gx * w / sw, xb = x0 + (gx + 1) * w / sw;
            uint64_t sum = 0;
            uint32_t n = 0;
            for (int y = ya; y < yb; ++y)
                for (int x = xa; x < xb; ++x) {
                    const uint32_t p = bgra[(size_t)y * src_w + x];
                    const uint32_t r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
                    sum += (r * 77 + g * 150 + b * 29) >> 8;
                    ++n;
                }
            out[gy * sw + gx] = (uint8_t)(n ? sum / n : 0);
        }
    }
}

static unsigned distance(const uint8_t *a, const uint8_t *b, size_t n) {
    unsigned d = 0;
    for (size_t i = 0; i < n; ++i) d += (unsigned)abs((int)a[i] - (int)b[i]);
    return (unsigned)(d / n);
}

static Slot *slot_for(int movie, int frame, int request) {
    for (int i = 0; i < FMV_RING; ++i)
        if (s_ring[i].movie == movie && s_ring[i].frame == frame) { s_ring[i].used = ++s_clock; return &s_ring[i]; }
    if (!request) return NULL;
    int victim = -1;
    for (int i = 0; i < FMV_RING; ++i) {
        if (s_ring[i].state == 4 || s_ring[i].state == 1) continue;
        if (victim < 0 || s_ring[i].used < s_ring[victim].used) victim = i;
    }
    if (victim < 0) return NULL;
    Slot *s = &s_ring[victim];
    if (s->rgba) { stbi_image_free(s->rgba); s->rgba = NULL; }
    s_decoded_bytes -= s->bytes; s->bytes = 0;
    s->movie = movie; s->frame = frame; s->state = 1; s->used = ++s_clock;
    SDL_CondSignal(s_cond);
    return s;
}

/* Only bound, smaller-than-display sources on a single texture page. */
static int tile_eligible(const Movie *m) {
    const FmvHdIndexHeader *h = &m->h;
    return m->bound_stream && h->src_w && h->src_w <= 256 &&
        h->src_h && h->src_h <= 256 && h->sig_w <= h->src_w && h->sig_h <= h->src_h &&
        h->disp_w >= h->src_w && h->disp_h >= h->src_h &&
        (h->disp_w > h->src_w || h->disp_h > h->src_h);
}

int gpu_fmv_hd_has_tiles(void) {
    init_once();
    if (s_enabled)
        for (int i = 0; i < s_nmovies; ++i)
            if (tile_eligible(&s_movies[i])) return 1;
    return 0;
}

int gpu_fmv_hd_matches_tile_size(int stream_lba, int width, int height) {
    if (!s_enabled || width <= 0 || width > 256 || height <= 0 || height > 256) return 0;
    int count = 0;
    for (int i = 0; i < s_nmovies; ++i) {
        const Movie *m = &s_movies[i];
        if (tile_eligible(m) && m->h.src_w == (unsigned)width && m->h.src_h == (unsigned)height &&
            stream_lba >= m->h.stream_lba_lo && stream_lba <= m->h.stream_lba_hi)
            ++count;
    }
    return count == 1;
}

/* Bound search work and tolerate half a second of decoder lag at 2x. */
enum { TILE_LOOKBACK = 8, TILE_MAX_LAG_SECTORS = 75 };

/* Queue subframe zero only. A seek can hide the initial decode latency,
 * but cannot establish a match or authorize a draw. */
static void queue_tiles(int movie, int first) {
    const FmvHdIndexHeader *h = &s_movies[movie].h;
    SDL_LockMutex(s_mutex);
    for (int i = first; i < (int)h->frames && i < first + FMV_RING / 4; ++i)
        slot_for(movie, i * (int)h->sub, 1);
    SDL_UnlockMutex(s_mutex);
}

void gpu_fmv_hd_preload_tiles(int stream_lba) {
    if (!s_enabled || stream_lba < 0) return;
    int match = -1;
    for (int i = 0; i < s_nmovies; ++i) {
        const Movie *m = &s_movies[i];
        if (!tile_eligible(m) || stream_lba < m->h.stream_lba_lo ||
            stream_lba > m->h.stream_lba_hi) continue;
        if (match >= 0) return;
        match = i;
    }
    if (match >= 0) queue_tiles(match, 0);
}

/* MDEC emits complete 16x16 macroblocks, including padding. Some uploaders
 * consume columns, others rows. Retain the successful layout for VRAM proof. */
static void tile_signature(const uint8_t *blocks, const FmvHdIndexHeader *h,
                           int rows, uint8_t *out) {
    const unsigned w = h->src_w, height = h->src_h;
    const unsigned nx = (w + 15) / 16, ny = (height + 15) / 16;
    for (unsigned j = 0; j < h->sig_h; ++j) {
        unsigned top = j * height / h->sig_h, bottom = (j + 1) * height / h->sig_h;
        for (unsigned i = 0; i < h->sig_w; ++i) {
            unsigned left = i * w / h->sig_w, right = (i + 1) * w / h->sig_w;
            unsigned sum = 0;
            for (unsigned y = top; y < bottom; ++y)
                for (unsigned x = left; x < right; ++x) {
                    unsigned mb = rows ? y / 16 * nx + x / 16 : x / 16 * ny + y / 16;
                    unsigned at = 2 * (mb * 256 + (y & 15) * 16 + (x & 15));
                    unsigned p = blocks[at] | (unsigned)blocks[at + 1] << 8;
                    sum += (77 * (p & 31) + 150 * ((p >> 5) & 31) + 29 * ((p >> 10) & 31)) >> 5;
                }
            *out++ = (uint8_t)(sum / ((right - left) * (bottom - top)));
        }
    }
}

/* The CD reader can run ahead of the decoder. Only consider already
 * delivered starts from this SetLoc, at most eight frames / 0.5 s at 2x.
 * Keep full precision: rounding the mean first loses subtle motion. */
int gpu_fmv_hd_identify_tile(const uint8_t *blocks, uint32_t bytes,
                             int stream_lba, int delivered_lba, FmvHdTile *tile) {
    if (!s_enabled || !blocks || !tile || stream_lba < 0 || delivered_lba < stream_lba)
        return 0;
    int found = 0;
    for (int m = 0; m < s_nmovies; ++m) {
        const Movie *movie = &s_movies[m];
        const FmvHdIndexHeader *h = &movie->h;
        if (!tile_eligible(movie) || stream_lba < h->stream_lba_lo ||
            stream_lba > h->stream_lba_hi ||
            ((h->src_w + 15) / 16) * ((h->src_h + 15) / 16) * 512 != bytes) continue;
        int lo = 0, hi = (int)h->frames;
        while (lo < hi) {
            int mid = lo + (hi - lo) / 2;
            if (movie->frame_lbas[mid] <= delivered_lba) lo = mid + 1;
            else hi = mid;
        }
        const unsigned n = h->sig_w * h->sig_h;
        unsigned best = FMV_ACCEPT_GLOBAL * n + 1;
        int frame = -1, layout = 0;
        for (int rows = 0; rows < 2; ++rows) {
            uint8_t sig[64 * 64];
            tile_signature(blocks, h, rows, sig);
            /* When identical poses repeat, prefer the latest delivered
             * start. Never look ahead to a sector the guest has not read. */
            for (int i = lo - 1; i >= 0 && i >= lo - TILE_LOOKBACK; --i) {
                if (delivered_lba - movie->frame_lbas[i] > TILE_MAX_LAG_SECTORS) break;
                const uint8_t *ref = movie->sigs + (size_t)i * n;
                unsigned error = 0;
                for (unsigned k = 0; k < n; ++k) error += (unsigned)abs(sig[k] - ref[k]);
                if (error < best) { best = error; frame = i; layout = rows; }
            }
        }
        if (frame < 0) continue;
        if (found) return 0; /* multiple movies with overlapping stream keys */
        found = 1;
        *tile = (FmvHdTile){m, frame, (int)h->src_w, (int)h->src_h, layout};
    }
    if (!found) return 0;
    queue_tiles(tile->movie, tile->source);
    return 1;
}

int gpu_fmv_hd_tile_image(const FmvHdTile *tile, FmvHdImage *out) {
    if (!s_enabled || !out || !tile || tile->movie < 0 || tile->movie >= s_nmovies)
        return 0;
    const Movie *m = &s_movies[tile->movie];
    if (tile->source < 0 || (unsigned)tile->source >= m->h.frames) return 0;
    int frame = tile->source * (int)m->h.sub;
    SDL_LockMutex(s_mutex);
    Slot *slot = slot_for(tile->movie, frame, 1);
    int ok = 0;
    if (slot && slot->state == 2 && slot->rgba) {
        /* Do not return a worker-owned pointer across the mutex boundary. */
        size_t count = (size_t)slot->w * slot->h * 4;
        if (count > s_tile_cap) {
            uint8_t *next = (uint8_t *)realloc(s_tile_pixels, count);
            if (next) { s_tile_pixels = next; s_tile_cap = count; }
        }
        if (count <= s_tile_cap) {
            memcpy(s_tile_pixels, slot->rgba, count);
            *out = (FmvHdImage){s_tile_pixels, slot->w, slot->h, 0};
            ok = 1;
        }
    }
    SDL_UnlockMutex(s_mutex);
    return ok;
}

static unsigned s_dbg_best = ~0u;
static int s_dbg_src_w, s_dbg_src_h, s_dbg_frame = -1;

int gpu_fmv_hd_lookup(const uint32_t *bgra, int src_w, int src_h, int content_w,
                      FmvHdTimeline timeline, FmvHdImage *out) {
    init_once();
    if (!s_enabled || !bgra || src_w <= 0 || src_h <= 0 ||
        src_w > 16384 || src_h > 16384 || !out) return 0;
    const int new_decode = !s_have_timeline ||
        timeline.decode_serial != s_last_timeline.decode_serial;
    if (s_have_timeline && (timeline.epoch != s_last_timeline.epoch ||
        timeline.stream_generation != s_last_timeline.stream_generation ||
        timeline.cycle < s_last_timeline.cycle || timeline.frame < s_last_timeline.frame))
        reset_tracking();
    s_last_timeline = timeline;
    s_have_timeline = 1;
    ++s_queries;
    s_dbg_src_w = src_w; s_dbg_src_h = src_h; s_dbg_best = ~0u;
    const int cw = (content_w > 0 && content_w < src_w) ? content_w : src_w;

    /* Local search, then global. In a global search a nearly recognised movie is also tried
     * shifted by a few lines (each movie has its own position on screen); the offset found
     * is kept for the frames that follow. */
    static const int k_dys[] = { 0, -8, 8, -16, 16, -4, 4 };
    int best_m = -1, best_f = -1; unsigned best_d = ~0u;
    uint8_t sig[64 * 64];
    for (int pass = 0; pass < 2 && best_m < 0; ++pass) {
        for (int m = 0; m < s_nmovies; ++m) {
            Movie *mv = &s_movies[m];
            if (mv->bound_stream &&
                (timeline.stream_lba < mv->h.stream_lba_lo ||
                 timeline.stream_lba > mv->h.stream_lba_hi)) continue;
            const size_t n = (size_t)mv->h.sig_w * mv->h.sig_h;
            if (n > sizeof sig) continue;
            int lo = 0, hi = (int)mv->h.frames - 1;
            if (pass == 0) {
                if (m != s_cur_movie || s_cur_src < 0) continue;
                lo = s_cur_src - FMV_LOCAL_BACK; hi = s_cur_src + FMV_LOCAL_AHEAD;
                if (lo < 0) lo = 0;
                if (hi > (int)mv->h.frames - 1) hi = (int)mv->h.frames - 1;
            }
            const int ntry = pass == 0 ? 1 : (int)(sizeof k_dys / sizeof k_dys[0]);
            unsigned m_d = ~0u; int m_f = -1, m_dy = mv->dy;
            for (int t = 0; t < ntry; ++t) {
                if (t == 1 && m_d > FMV_NEAR_GLOBAL) break;
                if (t > 0 && m_d <= FMV_ACCEPT_GLOBAL / 2) break;
                const int dy = mv->dy + k_dys[t];
                /* A src_w x src_h movie placed at (off_x, off_y) of a native disp_w x disp_h
                 * display, presented here scaled to cw x src_h. */
                const int dw = mv->h.disp_w ? (int)mv->h.disp_w : cw;
                const int dh = mv->h.disp_h ? (int)mv->h.disp_h : src_h;
                int fw = (int)mv->h.src_w * cw / dw, fh = (int)mv->h.src_h * src_h / dh;
                if (fw <= 0 || fw > cw) fw = cw;
                if (fh <= 0 || fh > src_h) fh = src_h;
                const int oy = (mv->h.off_y < 0 ? ((int)dh - (int)mv->h.src_h) / 2 : mv->h.off_y) + dy;
                int x0 = mv->h.off_x < 0 ? (cw - fw) / 2 : mv->h.off_x * cw / dw;
                int y0 = oy * src_h / dh;
                if (x0 + fw > cw) x0 = cw - fw;
                if (y0 + fh > src_h || y0 < 0) continue;
                signature(bgra, src_w, x0, y0, fw, fh, (int)mv->h.sig_w, (int)mv->h.sig_h, sig);
                for (int f = lo; f <= hi; ++f) {
                    if (mv->bound_stream && (timeline.delivered_lba < mv->frame_lbas[f] ||
                        (f + 1 < (int)mv->h.frames && timeline.delivered_lba >= mv->frame_lbas[f + 1])))
                        continue;
                    const unsigned d = distance(sig, mv->sigs + (size_t)f * n, n);
                    if (d < m_d) { m_d = d; m_f = f; m_dy = dy; }
                }
            }
            if (m_d < s_dbg_best) { s_dbg_best = m_d; s_dbg_frame = m_f; }
            if (m_d <= (unsigned)(pass == 0 ? FMV_ACCEPT_LOCAL : FMV_ACCEPT_GLOBAL) && m_d < best_d) {
                best_d = m_d; best_m = m; best_f = m_f; mv->dy = m_dy;
            }
        }
    }
    if (best_m < 0) { ++s_misses; reset_tracking(); return 0; }

    const uint64_t now = timeline.cycle;
    if (best_m != s_cur_movie || best_f != s_cur_src || new_decode) {
        s_cur_movie = best_m; s_cur_src = best_f; s_cur_since = now;
        s_shown_movie = s_shown_frame = -1;
    }
    const Movie *mv = &s_movies[best_m];
    int k = 0;
    if (mv->h.sub > 1 && mv->h.fps_num) {
        const double t = (double)(now - s_cur_since) / (double)FMV_GUEST_HZ;
        const double phase = t * mv->h.fps_num / (mv->h.fps_den ? mv->h.fps_den : 1) * mv->h.sub;
        if (phase >= mv->h.sub) k = (int)mv->h.sub - 1;
        else if (phase > 0) k = (int)phase;
    }
    const int hd = best_f * (int)mv->h.sub + k;
    const int last = (int)(mv->h.frames * mv->h.sub) - 1;

    SDL_LockMutex(s_mutex);
    /* Request the next frames ahead. */
    for (int a = 0; a < FMV_RING - 4 && hd + a <= last; ++a) slot_for(best_m, hd + a, 1);
    Slot *s = slot_for(best_m, hd, 0);
    /* Exact frame not ready yet: the previous decoded one, else the original. */
    for (int back = 0; (!s || s->state != 2) && back < (int)mv->h.sub * 2 && hd - back > 0; ++back)
        s = slot_for(best_m, hd - back - 1, 0);
    int ok = 0;
    if (s && s->state == 2 && s->rgba) {
        const size_t need = (size_t)s->w * s->h * 4;
        if (s->movie == s_shown_movie && s->frame == s_shown_frame && s_shown) {
            ok = 1;            /* same frame as the previous refresh: no copy */
        } else {
            if (need > s_shown_cap) {
                uint8_t *next = (uint8_t *)realloc(s_shown, need);
                if (next) { s_shown = next; s_shown_cap = need; }
                else { SDL_UnlockMutex(s_mutex); return 0; }
            }
            if (s_shown) {
                memcpy(s_shown, s->rgba, need);
                s_shown_w = s->w; s_shown_h = s->h;
                s_shown_movie = s->movie; s_shown_frame = s->frame; ++s_shown_serial;
                ok = 1;
            }
        }
        if (ok) {
            out->rgba = s_shown; out->w = s_shown_w; out->h = s_shown_h; out->serial = s_shown_serial;
        }
    }
    SDL_UnlockMutex(s_mutex);
    if (ok) { ++s_hd_frames; return 1; }
    return 0;
}

void gpu_fmv_hd_stats(uint64_t *hd_frames, uint64_t *queries, uint64_t *misses) {
    if (hd_frames) *hd_frames = s_hd_frames;
    if (queries) *queries = s_queries;
    if (misses) *misses = s_misses;
}

int gpu_fmv_hd_debug_json(char *out, size_t cap) {
    return snprintf(out, cap,
        "\"init\":%d,\"enabled\":%d,\"movies\":%d,\"queries\":%llu,\"hd_frames\":%llu,"
        "\"misses\":%llu,\"last_src\":[%d,%d],\"last_best_dist\":%u,\"last_best_frame\":%d,"
        "\"cur_src\":%d,\"dy\":%d,\"guest_cycle\":%llu,\"epoch\":%llu,"
        "\"stream_generation\":%llu,\"stream_lba\":%d,\"delivered_lba\":%d,"
        "\"decode_serial\":%u",
        s_init, s_enabled, s_nmovies, (unsigned long long)s_queries, (unsigned long long)s_hd_frames,
        (unsigned long long)s_misses, s_dbg_src_w, s_dbg_src_h, s_dbg_best, s_dbg_frame, s_cur_src,
        s_cur_movie >= 0 ? s_movies[s_cur_movie].dy : 0,
        (unsigned long long)s_last_timeline.cycle,
        (unsigned long long)s_last_timeline.epoch,
        (unsigned long long)s_last_timeline.stream_generation,
        s_last_timeline.stream_lba, s_last_timeline.delivered_lba,
        s_last_timeline.decode_serial);
}
