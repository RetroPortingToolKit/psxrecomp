#ifndef PSX_WS_CULL_DETECT_H
#define PSX_WS_CULL_DETECT_H
/* ============================================================================
 * Generic widescreen SCREEN-EXTENT CULL detector ([widescreen.cull]
 * auto_screen_x)
 *
 * Self-contained (depends only on <stdint.h>) so ONE implementation is shared
 * verbatim by the recompiler (C++) and the runtime interpreter
 * (C) — the widen must be identical on every execution path or the backends
 * diverge (same contract as ws_backdrop_detect.h).
 *
 * WHAT IT FINDS
 * -------------
 * A GTE render funnel trivially rejects a primitive whose projected vertices
 * all fall outside the screen. Titles express the horizontal reject three ways
 * (immediates are per-game: Tomba tests X < 0x140/0x141 on a 320 display, Ape
 * Escape tests X < 0x181 on its 368 display — configured via
 * [widescreen.cull] screen_w_imms / screen_h_imms):
 *
 *  (1) UNSIGNED PER-VERTEX (Tomba, Ape sprite path):
 *          sltiu v, SX, W          ; SX loaded lhu / masked andi 0xFFFF
 *      One compare covers both edges (off-left SX wraps to a large unsigned).
 *      Widened by psx_ws_cull_sltiu(): window [-m, W+m).
 *
 *  (2) SIGNED MIN/MAX (Ape tri/quad funnel):
 *          bltz maxSX, reject      ; all verts left of 0
 *          _slti v, minSX, W       ; (delay slot) all verts right of W-1
 *      The right bound widens via psx_ws_cull_slti() (W+m); the LEFT bound is
 *      the bare bltz, widened via psx_ws_cull_bltz() (reject only when
 *      maxSX < -m). The X pair is discriminated from the identically-shaped Y
 *      pair by the delay-slot immediate (W-set vs H-set).
 *
 *  (3) SIGNED CENTER±HALFWIDTH (Ape billboard funnel):
 *          addu t, cx, r
 *          bltz t, reject          ; cx + r < 0   (fully left)
 *          _<any>
 *          subu t, cx, r
 *          slti v, t, W            ; cx - r >= W  (fully right)
 *      The bltz is recognised by the addu immediately before it whose (rs,rt)
 *      pair reappears in a subu feeding a W-immediate slti a few words later.
 *
 * A function/window QUALIFIES only when it contains BOTH a width compare
 * (slti/sltiu, imm in the W set) and a height compare (imm in the H set) — the
 * screen-extent signature. A lone width-immediate compare elsewhere stays
 * vanilla.
 *
 * All widen helpers are identity at margin 0 (4:3 / boot / menu / FMV), so the
 * transformed code is bit-for-bit the vanilla verdict outside native-wide.
 * ========================================================================== */
#include <stdint.h>

static inline int psx_ws_cull_imm_in(uint32_t imm, const uint32_t *set, int n) {
    for (int i = 0; i < n; i++)
        if (set[i] == imm) return 1;
    return 0;
}

/* is words[i] a slti (0x0A) or sltiu (0x0B) with an immediate in `set`? */
static inline int psx_ws_cull_is_slt_imm(uint32_t w, const uint32_t *set, int n) {
    uint32_t op = w >> 26;
    if (op != 0x0Au && op != 0x0Bu) return 0;
    return psx_ws_cull_imm_in(w & 0xFFFFu, set, n);
}

/* ---- Loop bounds ----------------------------------------------------------
 * `for (x = 0; x < 320; x += 16)` ends with the same compare as a reject:
 *
 *          addiu v, x, 16
 *          move  x, v
 *          slti  v, x, W
 *          bnez  v, top
 *
 * Widening that one runs extra passes, and the loop then writes past whatever
 * it fills (Vigilante 8's screen fade builds 2 * 20 * 15 tiles in a buffer of
 * exactly that size). A projected X is loaded or computed from a vertex. It is
 * never the loop's own counter, so the compare is a loop bound, and stays
 * vanilla, when
 *   - its result decides whether the loop goes round again, and
 *   - the compared value is a register that this loop only ever moves on by a
 *     constant (through copies and 16-bit narrowing as well).
 * The search reaches PSX_WS_LOOP_REACH words each way, so the recompiler (whole
 * function) and the interpreter (window) give the same answer. */
#define PSX_WS_LOOP_REACH 120

/* The register an instruction writes, 0 for none that matters here. */
static inline uint32_t psx_ws_insn_dest(uint32_t w) {
    uint32_t op = w >> 26, rt = (w >> 16) & 0x1Fu;
    if (op == 0x00u) {
        uint32_t fn = w & 0x3Fu;
        return fn == 0x08u || (fn >= 0x18u && fn <= 0x1Bu) ? 0u : (w >> 11) & 0x1Fu;
    }
    if (op == 0x01u) return (rt & 0x10u) ? 31u : 0u;                /* bltzal, bgezal */
    if (op == 0x03u) return 31u;                                    /* jal */
    if (op >= 0x08u && op <= 0x0Fu) return rt;                      /* immediate forms */
    if (op >= 0x10u && op <= 0x13u) return (w & 0x02000000u) || ((w >> 21) & 0x1Cu) ? 0u : rt;
    return op >= 0x20u && op <= 0x26u ? rt : 0u;                    /* loads */
}

/* Index a PC-relative branch or `j` at words[i] goes to; -1 when it is neither. */
static inline int psx_ws_branch_target(const uint32_t *words, int i, uint32_t base_pc) {
    uint32_t w = words[i], op = w >> 26;
    if (op == 0x02u)
        return (int)(((w & 0x03FFFFFFu) << 2) - (base_pc & 0x0FFFFFFCu)) / 4;
    if (op == 0x01u || (op >= 0x04u && op <= 0x07u))
        return i + 1 + (int)(int16_t)(uint16_t)w;
    return -1;
}

/* Follow `reg`, as it stands before words[at], back to the value it had on entry
 * to the pass that starts at `top`. Returns the register that held it, with the
 * constants added on the way in *step, or 0 when anything else went into it. */
static inline uint32_t psx_ws_loop_origin(const uint32_t *words, int top, int at,
                                          uint32_t reg, int32_t *step) {
    *step = 0;
    for (int i = at - 1; reg && i >= top; i--) {
        uint32_t w = words[i], op = w >> 26, fn = w & 0x3Fu;
        uint32_t rs = (w >> 21) & 0x1Fu, rt = (w >> 16) & 0x1Fu;
        if (psx_ws_insn_dest(w) != reg) continue;
        if (op == 0x08u || op == 0x09u) {                           /* addi, addiu */
            *step += (int32_t)(int16_t)(uint16_t)w;
            reg = rs;
        } else if (op == 0x00u && (fn == 0x21u || fn == 0x25u) && (!rs || !rt)) {
            reg = rs | rt;                                          /* move */
        } else if (op == 0x00u && (fn == 0x00u || fn == 0x02u || fn == 0x03u) &&
                   ((w >> 6) & 0x1Fu) == 16u) {
            reg = rt;                                               /* sll, srl, sra 16 */
        } else if (op == 0x0Cu && (w & 0xFFFFu) == 0xFFFFu) {
            reg = rs;                                               /* andi 0xFFFF */
        } else {
            return 0;
        }
    }
    return reg;
}

/* Is the slti/sltiu at words[idx] the bound of a counted loop? */
static inline int psx_ws_is_loop_bound(const uint32_t *words, int n, int idx,
                                       uint32_t base_pc) {
    int lo = idx > PSX_WS_LOOP_REACH ? idx - PSX_WS_LOOP_REACH : 0;
    int hi = n - idx > PSX_WS_LOOP_REACH ? idx + PSX_WS_LOOP_REACH : n - 1;
    uint32_t flag = (words[idx] >> 16) & 0x1Fu, x = (words[idx] >> 21) & 0x1Fu;
    int top = -1, last = -1;
    for (int b = idx + 1; flag && b <= idx + 3 && b < hi; b++) {
        uint32_t w = words[b], op = w >> 26;
        if ((op == 0x04u || op == 0x05u) && (w & 0x03FF0000u) == (flag << 21)) {
            int to = psx_ws_branch_target(words, b, base_pc);
            if (op == 0x05u && to <= idx) {                         /* bnez flag, top */
                top = to;
                last = b + 1;
            } else if (op == 0x04u && to > b) {                     /* beqz flag, out */
                for (int k = b + 1; k < hi && k < to; k++) {
                    int back = psx_ws_branch_target(words, k, base_pc);
                    if (back >= lo && back <= idx) { top = back; last = k + 1; }
                }
            }
            break;
        }
        if (psx_ws_insn_dest(w) == flag) break;
    }
    if (top < lo) return 0;
    int32_t step;
    x = psx_ws_loop_origin(words, top, idx, x, &step);
    if (!x) return 0;
    int counts = 0;
    for (int i = top; i <= last; i++) {
        if (psx_ws_insn_dest(words[i]) != x) continue;
        if (psx_ws_loop_origin(words, top, i + 1, x, &step) != x) return 0;
        counts |= step != 0;
    }
    return counts;
}

/* Screen-extent signature over an instruction window: at least one W compare
 * AND one H compare (slti or sltiu). Pure — identical verdicts on the
 * recompiler's full-function scan and the runtime's ±window scan. */
static inline int psx_ws_cull_scan(const uint32_t *words, int n,
                                   const uint32_t *w_imms, int nw,
                                   const uint32_t *h_imms, int nh) {
    int has_x = 0, has_y = 0;
    for (int i = 0; i < n; i++) {
        uint32_t w = words[i];
        uint32_t op = w >> 26;
        if (op != 0x0Au && op != 0x0Bu) continue;
        uint32_t im = w & 0xFFFFu;
        if (psx_ws_cull_imm_in(im, w_imms, nw)) has_x = 1;
        else if (psx_ws_cull_imm_in(im, h_imms, nh)) has_y = 1;
        if (has_x && has_y) return 1;
    }
    return 0;
}

/* Classify words[idx] as an X LEFT-EDGE reject bltz (idiom 2 or 3 above).
 * Caller must already have qualified the surrounding window via
 * psx_ws_cull_scan. Returns 1 iff the bltz belongs to a width reject. */
static inline int psx_ws_cull_bltz_here(const uint32_t *words, int n, int idx,
                                        const uint32_t *w_imms, int nw) {
    if (idx < 0 || idx >= n) return 0;
    uint32_t w = words[idx];
    if ((w >> 26) != 0x01u || ((w >> 16) & 0x1Fu) != 0x00u) return 0;  /* bltz only */
    uint32_t bltz_rs = (w >> 21) & 0x1Fu;

    /* Idiom 2: the width slti/sltiu sits in the bltz's delay slot. (The Y pair
     * has the same shape with an H immediate — excluded by the W-set test.) */
    if (idx + 1 < n && psx_ws_cull_is_slt_imm(words[idx + 1], w_imms, nw))
        return 1;

    /* Idiom 3: addu t,x,y immediately before; a subu with the same (x,y) pair
     * within the next few words feeds a W-immediate slti/sltiu right after. */
    if (idx >= 1) {
        uint32_t p = words[idx - 1];
        if ((p >> 26) == 0x00u && (p & 0x3Fu) == 0x21u &&          /* addu */
            ((p >> 11) & 0x1Fu) == bltz_rs) {                       /* rd feeds bltz */
            uint32_t ax = (p >> 21) & 0x1Fu, ay = (p >> 16) & 0x1Fu;
            for (int j = idx + 1; j <= idx + 4 && j < n; j++) {
                uint32_t s = words[j];
                if ((s >> 26) == 0x00u && (s & 0x3Fu) == 0x23u &&   /* subu */
                    ((s >> 21) & 0x1Fu) == ax && ((s >> 16) & 0x1Fu) == ay) {
                    for (int k = j + 1; k <= j + 2 && k < n; k++)
                        if (psx_ws_cull_is_slt_imm(words[k], w_imms, nw))
                            return 1;
                }
            }
        }
    }
    return 0;
}

#endif /* PSX_WS_CULL_DETECT_H */
