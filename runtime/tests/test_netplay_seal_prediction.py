#!/usr/bin/env python3
"""A rewind's sealed span ends past the newest received row. Execute the real
seal row source, history ring and wire reconcile, count the rewinds they cause
and check that no executed tick keeps an input the player did not give."""
import argparse
from pathlib import Path
import subprocess
import tempfile

from test_netplay_commit_lineage import function

ROOT = Path(__file__).resolve().parents[2]
FIXTURE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "psx_netplay.h"
#include "sio.h"
#include "netplay_hash_confirm.h"
#include "netplay_input_hist.h"
#include "recomp_net/session.h"
#define LAG 2u
#define END 200u
static const int local_slot = 0;
static struct {
    int rollback, slot_count, local_slot, pending_rewind, pending_rewind_slot, needs_advance;
    uint32_t pending_rewind_tick;
    RNetSession *session; NetplayInputHist ih; NetplayHashConfirm hc;
} g_np;
static struct { NetplayInputHist *ih; const int *local_slot; } g_b;
static uint32_t sim_tick, received;
static uint8_t type;
static uint32_t press_at, release_at, other_at;
static unsigned rewinds;
static RNetRbFrame executed[END + 8];
static RNetSession *sess(void) { return g_np.session; }
static rnet_u32 np_sched_wire_for_sim(rnet_u32 t) { return t; }
static PsxNetPad truth(uint32_t tick) {
    PsxNetPad p = {0xFFFFu,0x80,0x80,0x80,0x80,0,1};
    p.analog = type;
    if (type == SIO_PAD_NEGCON) p.ly = p.rx = p.ry = 0;
    if (tick >= other_at) p.buttons = 0xDFFFu;
    else if (tick >= press_at && tick < release_at) {
        p.buttons = 0xBFFFu;
        if (type == SIO_PAD_NEGCON) p.rx = 0x90;
        else if (type) p.rx = 0x10;
    }
    return p;
}
int rnet_session_peek_input(const RNetSession *s, int slot, rnet_u32 t, RNetInputSample *out) {
    (void)s; (void)slot;
    if (t > received) return 0;
    PsxNetPad p = truth(t);
    memset(out, 0, sizeof(*out));
    out->bytes[0] = (rnet_u8)p.buttons; out->bytes[1] = (rnet_u8)(p.buttons >> 8);
    out->bytes[2] = p.lx; out->bytes[3] = p.ly; out->bytes[4] = p.rx; out->bytes[5] = p.ry;
    out->bytes[6] = p.analog; out->bytes[7] = 1; out->size = PSX_NETPLAY_PAD_BYTES; out->valid = 1;
    return 1;
}
int rnet_session_peek_remote_input(const RNetSession *s, int slot, rnet_u32 t, RNetInputSample *out) {
    return rnet_session_peek_input(s, slot, t, out);
}
int rnet_session_is_running(const RNetSession *s) { return s != NULL; }
rnet_u32 rnet_session_sim_tick(const RNetSession *s) { (void)s; return sim_tick; }
static void decode_pad(const RNetInputSample *in, PsxNetPad *pad) {
    pad->buttons = (uint16_t)(in->bytes[0] | in->bytes[1] << 8);
    pad->lx = in->bytes[2]; pad->ly = in->bytes[3]; pad->rx = in->bytes[4]; pad->ry = in->bytes[5];
    pad->analog = in->bytes[6]; pad->connected = in->bytes[7];
}
int psx_netplay_rb_take_promote_sweep(void) { return 0; }
int psx_netplay_rb_rewind_suppressed(void) { return 0; }
int psx_netplay_rb_fmv_defer_rewind(void) { return 0; }
int psx_netplay_rb_lockstep_no_invent(void) { return 0; }
int psx_netplay_rb_fmv_unlock_grace_active(void) { return 0; }
int psx_netplay_rb_active(void) { return 0; }
int psx_netplay_rb_load_pending(void) { return 0; }
int psx_netplay_rb_tip_holding(void) { return 0; }
uint32_t psx_netplay_rb_episode_target(void) { return 0; }
uint32_t psx_netplay_rb_tip_runway(void) { return 0; }
void psx_netplay_rb_tip_hold_block_quiet(int on) { (void)on; }
int psx_netplay_collective_transfer_active(void) { return 0; }
static int s_deferred_rw_valid, s_deferred_rw_slot, s_deferred_rw_logged;
static uint32_t s_deferred_rw_tick;
static void np_invalidate_execution_from(uint32_t tick) { (void)tick; }
static void np_sched_note_mispredict(uint32_t depth) { (void)depth; }
static void np_tip_hold_coalesce_ahead(void) {}
static void np_flush_confirmed_frame_commits(void) {}
static void rewind_to(uint32_t load);
int psx_netplay_rb_begin_rewind(uint32_t tick, int slot) {
    (void)slot;
    ++rewinds; rewind_to(tick ? tick - 1 : 0);
    return 1;
}
@SOURCE@
/* Seal and replay [load, target]; ticks nobody has sent yet must stay predictions. */
static void rewind_to(uint32_t load) {
    uint32_t t, target = sim_tick + LAG;
    for (t = load; t <= target; ++t) {
        RNetRbFrame row;
        assert(host_get_input_row(NULL, 1, t, &row) && row.is_valid && row.tick == t);
        assert(row.is_predicted == (t > received));
        assert(netplay_ih_put(&g_np.ih, 1, &row));
        if (t > load) executed[t] = row; /* the load tick itself is restored, not run */
    }
    sim_tick = target;
}
/* force: a rewind from another cause (the other seat's input) at this tick.
 * silent: the peers' hashes agree through this tick, so its row needs no rewind. */
static unsigned play(uint32_t force, uint32_t silent) {
    uint32_t t;
    memset(&g_np, 0, sizeof(g_np)); memset(executed, 0, sizeof(executed));
    g_np.rollback = 1; g_np.slot_count = 2; g_np.local_slot = local_slot;
    g_np.session = (RNetSession *)&g_np;
    netplay_ih_reset(&g_np.ih, 2); netplay_hc_reset(&g_np.hc);
    g_b.ih = &g_np.ih; g_b.local_slot = &local_slot; received = 0; rewinds = 0;
    for (sim_tick = 1; sim_tick < END; ++sim_tick) {
        RNetRbFrame row;
        received = sim_tick > LAG ? sim_tick - LAG : 0;
        if (silent && received >= silent && !netplay_hc_confirm_through(&g_np.hc, silent)) {
            netplay_hc_prime_after(&g_np.hc, silent);
            assert(netplay_hc_confirm_through(&g_np.hc, silent) &&
                   !netplay_hc_confirm_through(&g_np.hc, silent + 1));
        }
        np_rollback_reconcile_wire();
        if (sim_tick == force) { force = 0; rewind_to(sim_tick - 4); }
        if (!netplay_ih_get(&g_np.ih, 1, sim_tick, &row))
            assert(netplay_ih_invent(&g_np.ih, 1, sim_tick, &row));
        executed[sim_tick] = row;
    }
    for (t = 1; t <= received; ++t) {
        PsxNetPad p = truth(t); RNetRbFrame real;
        netplay_ih_pad_to_frame(&p, t, 0, &real);
        if (t != silent && !netplay_ih_pad_payload_equal(&executed[t], &real)) {
            printf("FAIL pad type %u: tick %u ran with %04x, the player gave %04x\n",
                   type, t, executed[t].buttons, real.buttons);
            return ~0u;
        }
    }
    return rewinds;
}
static int check(const char *what, unsigned got, unsigned want) {
    if (got == want) return 0;
    printf("FAIL pad type %u: %s caused %d rewinds, expected %u\n", type, what, (int)got, want);
    return 1;
}
int main(void) {
    int failed = 0;
    for (type = 0; type <= PSX_NETPAD_TYPE_MAX; ++type) {
        /* A type other than digital is one genuine surprise: the first row names it. */
        unsigned first = type != SIO_PAD_DIGITAL;
        other_at = press_at = release_at = END + 8;
        failed += check("nothing pressed", play(60, 0), first);
        press_at = 0;
        failed += check("a button held across a rewind", play(60, 0), 1);
        release_at = 61;   /* sealed 56..62, received through 58 */
        failed += check("a button released inside the predicted ticks", play(60, 0), 2);
        press_at = 61; release_at = END + 8;
        failed += check("a button pressed inside the predicted ticks", play(60, 0), first + 1);
        /* The release needs no rewind (equal hashes), the press after it does:
         * the tick after the release was executed with the button still held. */
        press_at = 0; release_at = 90; other_at = 91;
        failed += check("another button right after a hash-confirmed release", play(0, 90),
                        type == SIO_PAD_DIGITAL ? 2 : 3);
    }
    if (!failed) puts("sealed span prediction PASS");
    return failed ? 1 : 0;
}
'''


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", required=True)
    parser.add_argument("--source", type=Path, default=ROOT)
    parser.add_argument("--recomp-net", type=Path, default=ROOT / "lib/recomp-net")
    args = parser.parse_args()
    runtime = args.source / "runtime"
    rb = (runtime / "src/psx_netplay_rb.c").read_text(encoding="utf-8")
    net = (runtime / "src/psx_netplay.c").read_text(encoding="utf-8")
    source = function(rb, "host_promote_from_session") + function(rb, "host_get_input_row")
    source += net[net.rindex("typedef struct", 0, net.index("} NpHcGateCtx;")):net.index("} NpHcGateCtx;")]
    source += "} NpHcGateCtx;\n"
    for name in ("np_hash_confirm_promote_gate", "np_digital_release_only", "np_digital_new_press",
                 "np_hc_silent_promote_enabled", "np_rollback_reconcile_wire"):
        source += function(net, name)
    with tempfile.TemporaryDirectory(prefix="psx-seal-prediction-") as directory:
        c, exe = Path(directory) / "test.c", Path(directory) / "test.exe"
        c.write_text(FIXTURE.replace("@SOURCE@", source), encoding="utf-8")
        subprocess.run([args.compiler, "-std=c11", "-O2", "-Wall", "-Wextra", "-DPSX_HAS_RECOMP_NET",
                        "-I", str(runtime / "include"), "-I", str(args.recomp_net / "include"), str(c),
                        str(runtime / "src/netplay_input_hist.c"), str(runtime / "src/psx_net_pad.c"),
                        str(args.recomp_net / "src/input/rnet_input_hist.c"),
                        str(args.recomp_net / "src/input/rnet_input_contract.c"),
                        str(args.recomp_net / "src/rollback/rnet_hash_confirm.c"), "-o", str(exe)], check=True)
        raise SystemExit(subprocess.run([str(exe)], stderr=subprocess.DEVNULL).returncode)


if __name__ == "__main__":
    main()
