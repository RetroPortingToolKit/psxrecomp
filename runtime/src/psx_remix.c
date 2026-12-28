/* SPDX-License-Identifier: MIT
 * psxrecomp host adapter for the versioned 3D remix plugin ABI (recomp_remix_abi.h).
 *
 * Dynamically loads an optional plugin via dlopen / LoadLibraryA when configured
 * with RECOMP_REMIX_LIB=/path/to/plugin (or a default plugin next to the host).
 * Zero overhead when inactive: GP0 observation and frame presentation each
 * short-circuit on a single static boolean check.
 */
#include "psx_remix.h"
#include "recomp_remix_abi.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#define PSX_REMIX_MAX_PRIMS 4096u
#define PSX_REMIX_BANDS 2u

typedef struct PsxRemixPrim {
    uint8_t opcode;
    uint8_t vert_count; /* 3=tri, 4=quad, 2=rect */
    uint8_t semi_trans;
    uint8_t semi_mode;
    uint8_t is_rect;
    uint8_t is_textured;
    int16_t vx[4];
    int16_t vy[4];
    int16_t bbox_x0;
    int16_t bbox_y0;
    int16_t bbox_x1;
    int16_t bbox_y1;
    uint32_t color_bgr;
    uint64_t texture_hash64;
    uint64_t mesh_hash64;
    uint32_t seq;
} PsxRemixPrim;

typedef struct PsxRemixBand {
    int origin_x;
    int origin_y;
    int valid;
    uint32_t prim_count;
    uint32_t poly_count;
    uint32_t seq_counter;
    PsxRemixPrim prims[PSX_REMIX_MAX_PRIMS];
} PsxRemixBand;

static void *g_remix_dl = NULL;
static RrmxPluginV1 g_remix_plugin;
static uint32_t g_remix_plugin_size = 0;
static bool g_remix_plugin_loaded = false;
static RrmxAbiContext *g_remix_ctx = NULL;
static bool g_remix_active = false;
static bool g_remix_netplay = false;
static char g_remix_game_id[128];
static char g_remix_display_name[128];

static PsxRemixBand g_bands[PSX_REMIX_BANDS];
static uint32_t *g_work_argb = NULL;
static float *g_depth_01 = NULL;
static uint32_t *g_hud_mask_argb = NULL;
static size_t g_buf_cap = 0;
static RrmxAbiDrawCall3D g_draws[RRMX_ABI_MAX_DRAWS_3D];

static bool psx_remix_file_exists(const char *path) {
    if (!path || !path[0]) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static uint64_t fnv1a_u64(uint64_t h, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        h ^= (v >> (i * 8)) & 0xFFu;
        h *= 1099511628211ull;
    }
    return h;
}

static int16_t psx_sign11(uint32_t v) {
    int32_t s = (int32_t)(v & 0x7FFu);
    if (s & 0x400) s |= ~0x7FF;
    return (int16_t)s;
}

static bool psx_remix_resolve_lib(char *out_path, size_t cap) {
    const char *env_lib = getenv("RECOMP_REMIX_LIB");
    if (env_lib && env_lib[0]) {
        snprintf(out_path, cap, "%s", env_lib);
        return true;
    }
#if defined(_WIN32)
    static const char *kDefaults[] = {"recomp_remix_plugin.dll", "plugins\\recomp_remix_plugin.dll"};
#elif defined(__APPLE__)
    static const char *kDefaults[] = {"librecomp_remix_plugin.dylib", "plugins/librecomp_remix_plugin.dylib"};
#else
    static const char *kDefaults[] = {"librecomp_remix_plugin.so", "plugins/librecomp_remix_plugin.so"};
#endif
    for (size_t i = 0; i < sizeof(kDefaults) / sizeof(kDefaults[0]); ++i) {
        if (psx_remix_file_exists(kDefaults[i])) {
            snprintf(out_path, cap, "%s", kDefaults[i]);
            return true;
        }
    }
    return false;
}

static bool psx_remix_resolve_config(char *out_path, size_t cap) {
    const char *env_cfg = getenv("RECOMP_REMIX_CONFIG");
    if (env_cfg && env_cfg[0]) {
        snprintf(out_path, cap, "%s", env_cfg);
        return true;
    }
    if (!g_remix_game_id[0]) return false;
    static const char *kPrefixes[] = {"mods/visual-remix/", "plugins/", ""};
    static const char *kExts[] = {".gamegameplugin", ".remix.json"};
    char candidate[512];
    for (size_t i = 0; i < sizeof(kPrefixes) / sizeof(kPrefixes[0]); ++i) {
        for (size_t j = 0; j < sizeof(kExts) / sizeof(kExts[0]); ++j) {
            int n = snprintf(candidate, sizeof(candidate), "%s%s%s", kPrefixes[i], g_remix_game_id, kExts[j]);
            if (n > 0 && (size_t)n < sizeof(candidate) && psx_remix_file_exists(candidate)) {
                snprintf(out_path, cap, "%s", candidate);
                return true;
            }
        }
    }
    return false;
}

static bool psx_remix_should_enable(void) {
    const char *en = getenv("RECOMP_REMIX_ENABLED");
    if (en && en[0]) return en[0] != '0';
    const char *env_lib = getenv("RECOMP_REMIX_LIB");
    return (env_lib && env_lib[0]);
}

static bool psx_remix_load_plugin(void) {
    if (g_remix_plugin_loaded) return true;
    char lib_path[1024];
    if (!psx_remix_resolve_lib(lib_path, sizeof(lib_path))) return false;

    memset(&g_remix_plugin, 0, sizeof(g_remix_plugin));
    g_remix_plugin.struct_size = (uint32_t)sizeof(g_remix_plugin);
    RrmxAbiGetV1Fn get_fn = NULL;
#if defined(_WIN32)
    HMODULE mod = LoadLibraryA(lib_path);
    if (!mod) {
        fprintf(stderr, "[psx_remix] LoadLibraryA failed for '%s'\n", lib_path);
        return false;
    }
    get_fn = (RrmxAbiGetV1Fn)(void *)GetProcAddress(mod, RRMX_ABI_ENTRYPOINT_NAME);
    g_remix_dl = (void *)mod;
#else
    void *mod = dlopen(lib_path, RTLD_NOW | RTLD_LOCAL);
    if (!mod) {
        fprintf(stderr, "[psx_remix] dlopen failed for '%s': %s\n", lib_path, dlerror());
        return false;
    }
    *(void **)(&get_fn) = dlsym(mod, RRMX_ABI_ENTRYPOINT_NAME);
    g_remix_dl = mod;
#endif
    if (!get_fn || !get_fn(&g_remix_plugin) ||
        g_remix_plugin.struct_size < RRMX_PLUGIN_V1_MIN_SIZE ||
        g_remix_plugin.abi_version != RRMX_ABI_VERSION ||
        (g_remix_plugin.supported_modes & RRMX_ABI_MODE_3D) == 0) {
        fprintf(stderr, "[psx_remix] invalid or incompatible 3D remix plugin '%s'\n", lib_path);
#if defined(_WIN32)
        FreeLibrary((HMODULE)g_remix_dl);
#else
        dlclose(g_remix_dl);
#endif
        g_remix_dl = NULL;
        memset(&g_remix_plugin, 0, sizeof(g_remix_plugin));
        return false;
    }
    g_remix_plugin_size = g_remix_plugin.struct_size;
    g_remix_plugin_loaded = true;
    return true;
}

static bool psx_remix_has_submit_3d(void) {
    return g_remix_plugin_size >=
               (uint32_t)(offsetof(RrmxPluginV1, submit_frame_3d) +
                          sizeof(g_remix_plugin.submit_frame_3d)) &&
           g_remix_plugin.submit_frame_3d != NULL;
}

static bool psx_remix_has_set_netplay(void) {
    return g_remix_plugin_size >=
               (uint32_t)(offsetof(RrmxPluginV1, set_netplay_active) +
                          sizeof(g_remix_plugin.set_netplay_active)) &&
           g_remix_plugin.set_netplay_active != NULL;
}

void psx_remix_init(const char *game_id, const char *display_name) {
    if (g_remix_ctx) return;
    snprintf(g_remix_game_id, sizeof(g_remix_game_id), "%s",
             (game_id && game_id[0]) ? game_id : "psx");
    snprintf(g_remix_display_name, sizeof(g_remix_display_name), "%s",
             (display_name && display_name[0]) ? display_name : g_remix_game_id);

    if (!psx_remix_should_enable()) return;
    if (!psx_remix_load_plugin()) return;

    char cfg_path[1024];
    const char *cfg_ptr = psx_remix_resolve_config(cfg_path, sizeof(cfg_path)) ? cfg_path : NULL;

    RrmxAbiConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.struct_size = (uint32_t)sizeof(cfg);
    cfg.abi_version = RRMX_ABI_VERSION;
    cfg.mode = RRMX_ABI_MODE_3D;
    cfg.engine = "psxrecomp";
    cfg.platform = "psx";
    cfg.game_id = g_remix_game_id;
    cfg.display_name = g_remix_display_name;
    cfg.config_path = cfg_ptr;
    cfg.allow_dev_control = false;

    g_remix_ctx = g_remix_plugin.create_from_env(&cfg);
    if (!g_remix_ctx) {
        fprintf(stderr, "[psx_remix] plugin create_from_env returned NULL\n");
        return;
    }
    if (psx_remix_has_set_netplay()) {
        g_remix_plugin.set_netplay_active(g_remix_ctx, g_remix_netplay);
    }
    memset(g_bands, 0, sizeof(g_bands));
    g_remix_active = true;
    fprintf(stderr, "[psx_remix] active (MODE_3D, game=%s, config=%s)\n",
            g_remix_game_id, cfg_ptr ? cfg_ptr : "<none>");
}

void psx_remix_shutdown(void) {
    g_remix_active = false;
    if (g_remix_ctx && g_remix_plugin.destroy) {
        g_remix_plugin.destroy(g_remix_ctx);
    }
    g_remix_ctx = NULL;
    if (g_remix_dl) {
#if defined(_WIN32)
        FreeLibrary((HMODULE)g_remix_dl);
#else
        dlclose(g_remix_dl);
#endif
        g_remix_dl = NULL;
    }
    g_remix_plugin_loaded = false;
    g_remix_plugin_size = 0;
    memset(&g_remix_plugin, 0, sizeof(g_remix_plugin));
    free(g_work_argb); g_work_argb = NULL;
    free(g_depth_01); g_depth_01 = NULL;
    free(g_hud_mask_argb); g_hud_mask_argb = NULL;
    g_buf_cap = 0;
}

bool psx_remix_is_active(void) {
    return g_remix_active && g_remix_ctx != NULL;
}

void psx_remix_set_netplay_active(bool active) {
    g_remix_netplay = active;
    if (g_remix_ctx && psx_remix_has_set_netplay()) {
        g_remix_plugin.set_netplay_active(g_remix_ctx, active);
    }
}

static PsxRemixBand *psx_remix_pick_band(int origin_x, int origin_y) {
    /* PS1 double-buffering places front/back buffers in upper (y < 200) and
     * lower (y >= 200) VRAM bands, or side-by-side horizontally. */
    int idx = (origin_y >= 200 || origin_x >= 320) ? 1 : 0;
    PsxRemixBand *b = &g_bands[idx];
    if (!b->valid) {
        b->origin_x = origin_x;
        b->origin_y = origin_y;
        b->valid = 1;
    } else if (abs(b->origin_x - origin_x) > 32 || abs(b->origin_y - origin_y) > 32) {
        b->origin_x = origin_x;
        b->origin_y = origin_y;
    }
    return b;
}

void psx_remix_note_gp0(uint8_t opcode, const uint32_t *words, int word_count,
                        int32_t draw_off_x, int32_t draw_off_y,
                        uint32_t draw_left, uint32_t draw_top,
                        uint32_t draw_right, uint32_t draw_bottom,
                        uint32_t tpage_x, uint32_t tpage_y,
                        uint32_t tpage_colors, uint32_t semi_mode,
                        uint32_t src_addr) {
    if (!g_remix_active || !words || word_count <= 0) return;

    /* FillRect (0x02): clear the matching buffer band when a large clear occurs. */
    if (opcode == 0x02 && word_count >= 3) {
        int fx = (int)(words[1] & 0x3FFu);
        int fy = (int)((words[1] >> 16) & 0x1FFu);
        int fw = (int)(words[2] & 0x3FFu);
        int fh = (int)((words[2] >> 16) & 0x1FFu);
        if (fw >= 160 && fh >= 120) {
            PsxRemixBand *b = psx_remix_pick_band(fx, fy);
            b->prim_count = 0;
            b->poly_count = 0;
            b->seq_counter = 0;
            b->origin_x = fx;
            b->origin_y = fy;
            b->valid = 1;
        }
        return;
    }

    if (opcode < 0x20 || opcode > 0x7F) return;
    if (opcode >= 0x40 && opcode <= 0x5F) return; /* ignore lines */

    PsxRemixBand *band = psx_remix_pick_band((int)draw_left, (int)draw_top);
    if (band->prim_count >= PSX_REMIX_MAX_PRIMS) return;

    PsxRemixPrim p;
    memset(&p, 0, sizeof(p));
    p.opcode = opcode;
    p.color_bgr = words[0] & 0xFFFFFFu;
    p.semi_trans = (uint8_t)((opcode >> 1) & 1u);
    p.semi_mode = (uint8_t)(semi_mode & 3u);

    uint16_t clut = 0;
    uint16_t tpage = (uint16_t)((tpage_x & 0xFu) | ((tpage_y & 1u) << 4) |
                                ((semi_mode & 3u) << 5) | ((tpage_colors & 3u) << 7));
    uint32_t uv_acc = 0;

    if (opcode >= 0x20 && opcode <= 0x3F) {
        /* Polygons: bit 2 = textured, bit 3 = quad (4 verts), bit 4 = shaded */
        const int is_tex = (opcode >> 2) & 1;
        const int is_quad = (opcode >> 3) & 1;
        const int is_shaded = (opcode >> 4) & 1;
        const int nverts = is_quad ? 4 : 3;
        p.vert_count = (uint8_t)nverts;
        p.is_textured = (uint8_t)is_tex;
        p.is_rect = 0;

        int idx = 1;
        for (int i = 0; i < nverts; ++i) {
            if (i > 0 && is_shaded) {
                if (idx >= word_count) return;
                idx++; /* vertex color */
            }
            if (idx >= word_count) return;
            uint32_t vw = words[idx++];
            int32_t vx = (int32_t)psx_sign11(vw) + draw_off_x - (int32_t)draw_left;
            int32_t vy = (int32_t)psx_sign11(vw >> 16) + draw_off_y - (int32_t)draw_top;
            p.vx[i] = (int16_t)vx;
            p.vy[i] = (int16_t)vy;
            if (is_tex) {
                if (idx >= word_count) return;
                uint32_t tw = words[idx++];
                if (i == 0) clut = (uint16_t)(tw >> 16);
                else if (i == 1) {
                    tpage = (uint16_t)(tw >> 16);
                    p.semi_mode = (uint8_t)((tpage >> 5) & 3u);
                }
                uint32_t u = (tw & 0xFFu) >> 4;
                uint32_t v = ((tw >> 8) & 0xFFu) >> 4;
                uv_acc = (uv_acc * 31u) ^ (u | (v << 4));
            }
        }
    } else if (opcode >= 0x60 && opcode <= 0x7F) {
        /* Rectangles / Sprites */
        if (word_count < 2) return;
        const int is_tex = (opcode >> 2) & 1;
        const int size_code = (opcode >> 3) & 3;
        p.is_rect = 1;
        p.is_textured = (uint8_t)is_tex;
        p.vert_count = 2;

        int32_t x0 = (int32_t)psx_sign11(words[1]) + draw_off_x - (int32_t)draw_left;
        int32_t y0 = (int32_t)psx_sign11(words[1] >> 16) + draw_off_y - (int32_t)draw_top;
        int idx = 2;
        if (is_tex) {
            if (idx >= word_count) return;
            uint32_t tw = words[idx++];
            clut = (uint16_t)(tw >> 16);
            uv_acc = ((tw & 0xFFu) >> 3) | (((tw >> 8) & 0xFFu) >> 3 << 5);
        }
        int32_t rw = 0, rh = 0;
        if (size_code == 0) {
            if (idx >= word_count) return;
            rw = (int32_t)(words[idx] & 0x3FFu);
            rh = (int32_t)((words[idx] >> 16) & 0x1FFu);
        } else if (size_code == 1) {
            rw = 1; rh = 1;
        } else if (size_code == 2) {
            rw = 8; rh = 8;
        } else {
            rw = 16; rh = 16;
        }
        if (rw <= 0 || rh <= 0) return;
        p.vx[0] = (int16_t)x0;
        p.vy[0] = (int16_t)y0;
        p.vx[1] = (int16_t)(x0 + rw);
        p.vy[1] = (int16_t)(y0 + rh);
    } else {
        return;
    }

    int16_t minx = p.vx[0], maxx = p.vx[0];
    int16_t miny = p.vy[0], maxy = p.vy[0];
    for (int i = 1; i < p.vert_count; ++i) {
        if (p.vx[i] < minx) minx = p.vx[i];
        if (p.vx[i] > maxx) maxx = p.vx[i];
        if (p.vy[i] < miny) miny = p.vy[i];
        if (p.vy[i] > maxy) maxy = p.vy[i];
    }
    int draw_w = (int)(draw_right >= draw_left ? (draw_right - draw_left + 1u) : 320u);
    int draw_h = (int)(draw_bottom >= draw_top ? (draw_bottom - draw_top + 1u) : 240u);
    if (maxx < 0 || maxy < 0 || minx >= draw_w || miny >= draw_h) return;

    p.bbox_x0 = minx;
    p.bbox_y0 = miny;
    p.bbox_x1 = maxx;
    p.bbox_y1 = maxy;

    if (p.is_textured) {
        uint64_t th = 14695981039346656037ull;
        th = fnv1a_u64(th, (uint64_t)(tpage & 0x1FFu));
        th = fnv1a_u64(th, (uint64_t)clut);
        th = fnv1a_u64(th, (uint64_t)uv_acc);
        p.texture_hash64 = th ? th : 1ull;
    }
    uint64_t mh = 14695981039346656037ull;
    mh = fnv1a_u64(mh, (uint64_t)opcode);
    mh = fnv1a_u64(mh, (uint64_t)(src_addr & 0x1FFF00u));
    mh = fnv1a_u64(mh, p.texture_hash64);
    p.mesh_hash64 = mh ? mh : 1ull;

    p.seq = band->seq_counter++;
    if (!p.is_rect) band->poly_count++;
    band->prims[band->prim_count++] = p;
}

static inline float edge_fn(float ax, float ay, float bx, float by, float cx, float cy) {
    return (cx - ax) * (by - ay) - (cy - ay) * (bx - ax);
}

static void raster_tri_depth(float *depth_buf, int w, int h,
                             int x0, int y0, int x1, int y1, int x2, int y2,
                             float dval) {
    int minx = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    int maxx = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    int miny = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    int maxy = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    if (minx < 0) minx = 0;
    if (miny < 0) miny = 0;
    if (maxx >= w) maxx = w - 1;
    if (maxy >= h) maxy = h - 1;
    if (minx > maxx || miny > maxy) return;

    float area = edge_fn((float)x0, (float)y0, (float)x1, (float)y1, (float)x2, (float)y2);
    if (fabsf(area) < 0.5f) return;
    float sgn = (area > 0.0f) ? 1.0f : -1.0f;

    for (int y = miny; y <= maxy; ++y) {
        float py = (float)y + 0.5f;
        float *row = depth_buf + (size_t)y * (size_t)w;
        for (int x = minx; x <= maxx; ++x) {
            float px = (float)x + 0.5f;
            float e0 = edge_fn((float)x0, (float)y0, (float)x1, (float)y1, px, py) * sgn;
            float e1 = edge_fn((float)x1, (float)y1, (float)x2, (float)y2, px, py) * sgn;
            float e2 = edge_fn((float)x2, (float)y2, (float)x0, (float)y0, px, py) * sgn;
            if (e0 >= -0.25f && e1 >= -0.25f && e2 >= -0.25f) {
                row[x] = dval;
            }
        }
    }
}

static bool psx_remix_ensure_buffers(int w, int h) {
    size_t n = (size_t)w * (size_t)h;
    if (n <= g_buf_cap) return true;
    uint32_t *wb = (uint32_t *)realloc(g_work_argb, n * sizeof(uint32_t));
    float *db = (float *)realloc(g_depth_01, n * sizeof(float));
    uint32_t *hm = (uint32_t *)realloc(g_hud_mask_argb, n * sizeof(uint32_t));
    if (!wb || !db || !hm) return false;
    g_work_argb = wb;
    g_depth_01 = db;
    g_hud_mask_argb = hm;
    g_buf_cap = n;
    return true;
}

const uint32_t *psx_remix_present(const uint32_t *base_argb, int w, int h,
                                  int disp_x, int disp_y,
                                  int *out_w, int *out_h) {
    if (!g_remix_active || !g_remix_ctx || !base_argb || w <= 0 || h <= 0) return NULL;
    if (!psx_remix_ensure_buffers(w, h)) return NULL;

    if (g_remix_plugin.poll) {
        bool paused = false;
        g_remix_plugin.poll(g_remix_ctx, &paused);
    }

    const size_t n = (size_t)w * (size_t)h;
    memcpy(g_work_argb, base_argb, n * sizeof(uint32_t));

    /* Pick the VRAM band matching the currently displayed buffer. */
    int bidx = (disp_y >= 200 || disp_x >= 320) ? 1 : 0;
    PsxRemixBand *band = &g_bands[bidx];
    if (band->prim_count == 0 && g_bands[1 - bidx].prim_count > 0) {
        /* Fallback if game single-buffers or flipped right before present. */
        band = &g_bands[1 - bidx];
    }

    /* Synthesize per-pixel painter-order depth_01 + HUD mask + draw list.
     * Unwritten sky/background stays at 0.999 (>= 0.996 is_sky threshold). */
    for (size_t i = 0; i < n; ++i) g_depth_01[i] = 0.999f;
    memset(g_hud_mask_argb, 0, n * sizeof(uint32_t));

    size_t draw_count = 0;
    const float inv_seq = (band->seq_counter > 1u)
                              ? (1.0f / (float)(band->seq_counter - 1u))
                              : 1.0f;
    const bool has_3d_scene = (band->poly_count >= 24u);

    for (uint32_t i = 0; i < band->prim_count; ++i) {
        const PsxRemixPrim *p = &band->prims[i];
        float t = (float)p->seq * inv_seq; /* 0 = earliest (far), 1 = latest (near) */
        /* Painter's back-to-front ordering table depth mapping:
         * earliest polygons -> 0.84 (distant terrain), latest -> 0.10 (foreground). */
        float dval = 0.84f - 0.74f * powf(t, 0.90f);
        if (dval < 0.08f) dval = 0.08f;
        if (dval > 0.88f) dval = 0.88f;

        int bw = (int)p->bbox_x1 - (int)p->bbox_x0 + 1;
        int bh = (int)p->bbox_y1 - (int)p->bbox_y0 + 1;
        bool is_fullscreen = (bw >= (w * 7) / 8 && bh >= (h * 7) / 8);
        bool is_sky_backdrop = (!p->is_rect && is_fullscreen && t < 0.15f);
        bool in_top_hud_corner = (p->bbox_y1 < (h * 38) / 100 &&
                                  (p->bbox_x1 < (w * 26) / 100 || p->bbox_x0 > (w * 70) / 100));
        bool is_hud_rect = ((p->is_rect && !is_fullscreen &&
                             (t > 0.72f || p->bbox_y0 < (h / 5) || p->bbox_y1 > (h * 4) / 5)) ||
                            (!p->is_rect && !is_fullscreen && t > 0.88f && in_top_hud_corner &&
                             bw < w / 3 && bh < h / 3));

        if (is_sky_backdrop) {
            dval = 0.999f;
        } else if (is_hud_rect && has_3d_scene) {
            int x0 = p->bbox_x0 < 0 ? 0 : (int)p->bbox_x0;
            int y0 = p->bbox_y0 < 0 ? 0 : (int)p->bbox_y0;
            int x1 = p->bbox_x1 >= w ? (w - 1) : (int)p->bbox_x1;
            int y1 = p->bbox_y1 >= h ? (h - 1) : (int)p->bbox_y1;
            for (int y = y0; y <= y1; ++y) {
                uint32_t *row = g_hud_mask_argb + (size_t)y * (size_t)w;
                for (int x = x0; x <= x1; ++x) row[x] = 0xFFFFFFFFu;
            }
        } else if (!p->is_rect && !is_fullscreen && has_3d_scene) {
            if (!p->semi_trans) {
                if (p->vert_count == 3) {
                    raster_tri_depth(g_depth_01, w, h,
                                     p->vx[0], p->vy[0], p->vx[1], p->vy[1],
                                     p->vx[2], p->vy[2], dval);
                } else if (p->vert_count == 4) {
                    /* PS1 quad vertex order is 0-1-2-3 (strip: 0-1-2 and 1-2-3). */
                    raster_tri_depth(g_depth_01, w, h,
                                     p->vx[0], p->vy[0], p->vx[1], p->vy[1],
                                     p->vx[2], p->vy[2], dval);
                    raster_tri_depth(g_depth_01, w, h,
                                     p->vx[1], p->vy[1], p->vx[2], p->vy[2],
                                     p->vx[3], p->vy[3], dval);
                }
            }
        }

        /* Emit draw metadata for HUD, skybox, translucent/additive glow, or sampled 3D draws. */
        bool is_additive_glow = (p->semi_trans && p->semi_mode == 1u && !is_fullscreen &&
                                 bw >= 3 && bh >= 3 && bw <= w / 2 && bh <= h / 2);
        bool keep_draw = is_hud_rect || is_sky_backdrop || is_additive_glow ||
                         (!p->is_rect && bw >= 6 && bh >= 6 && draw_count < RRMX_ABI_MAX_DRAWS_3D);
        if (keep_draw && draw_count < RRMX_ABI_MAX_DRAWS_3D) {
            RrmxAbiDrawCall3D *dr = &g_draws[draw_count++];
            memset(dr, 0, sizeof(*dr));
            dr->struct_size = (uint32_t)sizeof(*dr);
            dr->mesh_hash64 = p->mesh_hash64;
            dr->texture_hash64 = p->texture_hash64;
            dr->bbox_x = p->bbox_x0;
            dr->bbox_y = p->bbox_y0;
            dr->bbox_w = (int16_t)bw;
            dr->bbox_h = (int16_t)bh;
            dr->depth_min = dval;
            dr->depth_max = dval + 0.01f;
            if (p->semi_trans) dr->flags |= RRMX_3D_DRAW_TRANSLUCENT;
            if (is_hud_rect) dr->flags |= RRMX_3D_DRAW_HUD;
            if (is_sky_backdrop) dr->flags |= RRMX_3D_DRAW_SKYBOX;
            if (is_additive_glow) {
                float r = (float)(p->color_bgr & 0xFFu) * (1.0f / 255.0f);
                float g = (float)((p->color_bgr >> 8) & 0xFFu) * (1.0f / 255.0f);
                float b = (float)((p->color_bgr >> 16) & 0xFFu) * (1.0f / 255.0f);
                if (r + g + b > 0.35f) {
                    dr->flags |= RRMX_3D_DRAW_EMISSIVE_HINT;
                    dr->light_rgb[0] = r;
                    dr->light_rgb[1] = g;
                    dr->light_rgb[2] = b;
                }
            }
        }
    }

    if (psx_remix_has_submit_3d()) {
        RrmxAbiFrame3D f3d;
        memset(&f3d, 0, sizeof(f3d));
        f3d.struct_size = (uint32_t)sizeof(f3d);
        f3d.width = w;
        f3d.height = h;
        f3d.depth_01 = has_3d_scene ? g_depth_01 : NULL;
        f3d.depth_stride_floats = has_3d_scene ? (size_t)w : 0u;
        f3d.draws = draw_count > 0 ? g_draws : NULL;
        f3d.draw_count = draw_count;
        f3d.draw_stride_bytes = (uint32_t)sizeof(RrmxAbiDrawCall3D);
        f3d.hud_mask_argb = has_3d_scene ? g_hud_mask_argb : NULL;
        g_remix_plugin.submit_frame_3d(g_remix_ctx, &f3d);
    }

    /* Reset band after consuming so the next frame drawn into it starts fresh. */
    band->prim_count = 0;
    band->poly_count = 0;
    band->seq_counter = 0;

    if (!g_remix_plugin.on_frame_argb ||
        !g_remix_plugin.on_frame_argb(g_remix_ctx, g_work_argb, (size_t)w, w, h)) {
        return NULL;
    }

    if (g_remix_plugin.get_hd_frame_argb) {
        const uint32_t *hd_px = NULL;
        int hd_w = 0, hd_h = 0, hd_scale = 1;
        if (g_remix_plugin.get_hd_frame_argb(g_remix_ctx, &hd_px, &hd_w, &hd_h, &hd_scale) &&
            hd_px && hd_w > 0 && hd_h > 0) {
            if (out_w) *out_w = hd_w;
            if (out_h) *out_h = hd_h;
            return hd_px;
        }
    }

    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return g_work_argb;
}
