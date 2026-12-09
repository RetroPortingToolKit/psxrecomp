#!/usr/bin/env python3
"""The ramread_* commands of debug_server.c, run against their own source.

Compiles the ramread section of debug_server.c (and its JSON helpers) with a
small harness that records the replies, then checks:

- ranges given through mirrors and segments fold to the physical bytes the
  hook records: lo in a mirror with hi in base RAM, a range crossing the end
  of RAM (split in two), a range of a whole RAM size or more (all of RAM);
  the dump and hist filters fold the same way;
- ramread_clear applies at once (total 0, empty dump and hist) and keeps
  sequence numbers monotonic, so `since` paging goes on across it;
- `ra` is recorded for native and interp loads only, 0 for dma and other.

Usage:  python test_ramread_commands.py [--cc gcc]
Exit 0 = PASS.
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SOURCE = (ROOT / "runtime/src/debug_server.c").read_text(encoding="utf-8")


def definition(name):
    """The definition (not a prototype) of a static function."""
    for m in re.finditer(r"(?m)^static[^\n;]*\b" + name + r"\(", SOURCE):
        brace = SOURCE.find("{", m.start())
        if SOURCE.find(";", m.start(), brace) != -1:
            continue   # a prototype
        # A top-level definition ends at the first column-0 brace (the body
        # of json_get_str has brace character literals).
        end = SOURCE.index("\n}\n", brace) + 3
        return SOURCE[m.start():end]
    raise SystemExit("no definition of " + name)


def section():
    start = SOURCE.index("/* ── ramread: who reads a main-RAM address")
    end = SOURCE.index("/* cop0: the 32 COP0 registers")
    return SOURCE[start:end]


HARNESS = r"""
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cpu_state.h"

#define PSX_HAS_DIAGNOSTIC_RINGS 1
uint32_t g_psx_ram_mask = 0x001FFFFFu;
int g_ram_read_watch_active;
int g_dma_exec_depth;
uint32_t g_dma_initiator_pc;
uint32_t g_debug_last_load_pc;
static uint64_t s_frame_count = 7;
static uint32_t s_rwatch_lo, s_rwatch_hi;
static CPUState s_cpu_state;
static CPUState *debug_cpu_ptr = &s_cpu_state;
static void ram_read_watch_record(uint32_t phys, uint32_t val, uint32_t pc, uint32_t ra)
{ (void)phys; (void)val; (void)pc; (void)ra; }

static char s_reply[1 << 20];
void debug_server_send_line(const char *json) { snprintf(s_reply, sizeof s_reply, "%s", json); }
void debug_server_send_fmt(const char *fmt, ...)
{ va_list ap; va_start(ap, fmt); vsnprintf(s_reply, sizeof s_reply, fmt, ap); va_end(ap); }
#define send_fmt debug_server_send_fmt
static void send_ok(int id) { send_fmt("{\"id\":%d,\"ok\":true}", id); }
static void send_err(int id, const char *msg) { send_fmt("{\"id\":%d,\"ok\":false,\"err\":\"%s\"}", id, msg); }
"""

DRIVER = r"""
static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %d: %s\n  reply: %.400s\n", \
    __LINE__, #c, s_reply); failures++; } } while (0)
#define HAS(s) (strstr(s_reply, s) != NULL)
static int count(const char *needle)
{ int n = 0; for (const char *p = s_reply; (p = strstr(p, needle)); p++) n++; return n; }

int main(void)
{
    /* lo in the second mirror, hi in base RAM: the folded [0x100, 0x200). */
    handle_ramread_arm(1, "{\"lo\":\"0x80200100\",\"hi\":\"0x80000200\"}");
    CHECK(HAS("\"ok\":true") && HAS("\"spans\":[{\"lo\":\"0x00000100\",\"hi\":\"0x00000200\"}]"));
    /* A range across the end of RAM continues at its start. */
    handle_ramread_arm(2, "{\"lo\":\"0x801FFFF0\",\"hi\":\"0x80200010\"}");
    CHECK(HAS("{\"lo\":\"0x001FFFF0\",\"hi\":\"0x00200000\"},{\"lo\":\"0x00000000\",\"hi\":\"0x00000010\"}"));
    /* Two RAM sizes from the middle: all of RAM, once. */
    handle_ramread_arm(3, "{\"lo\":\"0x00100000\",\"hi\":\"0x00500000\"}");
    CHECK(HAS("\"spans\":[{\"lo\":\"0x00000000\",\"hi\":\"0x00200000\"}]"));
    handle_ramread_arm(4, "{\"lo\":\"0x80000200\",\"hi\":\"0x80000100\"}");
    CHECK(HAS("\"ok\":false"));
    handle_ramread_disarm(5, "{\"slot\":2}");
    handle_ramread_disarm(6, "{\"slot\":1}");
    handle_ramread_arm(7, "{\"lo\":\"0x00000004\"}");   /* default: 4 bytes */
    CHECK(HAS("\"spans\":[{\"lo\":\"0x00000004\",\"hi\":\"0x00000008\"}]"));
    CHECK(g_ram_read_watch_active);

    /* Loads: native, interp, dma and other. */
    s_cpu_state.gpr[31] = 0x80011110u;
    debug_server_trace_ram_read(0x80000100u, 0x11u, 4, 0x80020000u);                   /* native */
    debug_server_trace_ram_read(0xA0200104u, 0x22u, 2, 0x80020004u | PSX_LOAD_PC_INTERP); /* interp */
    g_dma_exec_depth = 1; g_dma_initiator_pc = 0x80030000u;
    debug_server_trace_ram_read(0x00000108u, 0x33u, 4, 0u);                             /* dma */
    g_dma_exec_depth = 0;
    debug_server_trace_ram_read(0x00000004u, 0x44u, 4, 0u);                             /* other */
    debug_server_trace_ram_read(0x00000300u, 0x55u, 4, 0x80020008u);                   /* no range */

    handle_ramread_stats(10, "{}");
    CHECK(HAS("\"total\":4") && HAS("\"next_seq\":4") && HAS("\"oldest_seq\":0"));
    handle_ramread_dump(11, "{}");
    CHECK(count("\"seq\":") == 4);
    CHECK(HAS("\"addr\":\"0x00000104\",\"size\":2,\"val\":\"0x0022\",\"pc\":\"0x80020004\","
              "\"src\":\"interp\",\"ra\":\"0x80011110\""));
    CHECK(HAS("\"pc\":\"0x80020000\",\"src\":\"native\",\"ra\":\"0x80011110\""));
    CHECK(HAS("\"pc\":\"0x80030000\",\"src\":\"dma\",\"ra\":\"0x00000000\""));
    CHECK(HAS("\"pc\":\"0x00000000\",\"src\":\"other\",\"ra\":\"0x00000000\""));
    handle_ramread_hist(12, "{}");
    CHECK(count("\"pc\":") == 4 && HAS("\"src\":\"dma\",\"n\":1,") && HAS("\"last_ra\":\"0x00000000\""));

    /* Filters fold like arm: a mirror lo with a base-RAM hi. */
    handle_ramread_dump(13, "{\"lo\":\"0x80200100\",\"hi\":\"0x80000108\"}");
    CHECK(count("\"seq\":") == 2);
    handle_ramread_hist(14, "{\"lo\":\"0xA0200100\",\"hi\":\"0x00000102\"}");
    CHECK(count("\"pc\":") == 1 && HAS("\"src\":\"native\""));
    handle_ramread_dump(15, "{\"lo\":\"0x801FFFFC\",\"hi\":\"0x80200008\"}");   /* end + start */
    CHECK(count("\"seq\":") == 1 && HAS("\"src\":\"other\""));

    /* Clear: at once, with sequence numbers going on. */
    handle_ramread_clear(20, "{}");
    handle_ramread_stats(21, "{}");
    CHECK(HAS("\"total\":0") && HAS("\"next_seq\":4") && HAS("\"oldest_seq\":4") &&
          HAS("\"hist_entries\":0"));
    handle_ramread_dump(22, "{}");
    CHECK(count("\"seq\":") == 0 && HAS("\"total\":0"));
    handle_ramread_dump(23, "{\"since\":0}");
    CHECK(count("\"seq\":") == 0 && HAS("\"next_seq\":4"));
    handle_ramread_hist(24, "{}");
    CHECK(count("\"pc\":") == 0 && HAS("\"total\":0"));

    debug_server_trace_ram_read(0x80000100u, 0x66u, 4, 0x80020000u);
    debug_server_trace_ram_read(0x80000004u, 0x77u, 1, 0x8002000Cu);
    handle_ramread_dump(25, "{\"since\":2}");   /* a since from before the clear */
    CHECK(count("\"seq\":") == 2 && HAS("{\"seq\":4,") && HAS("{\"seq\":5,") &&
          HAS("\"next_seq\":6") && HAS("\"total\":2"));
    handle_ramread_dump(26, "{\"since\":6}");
    CHECK(count("\"seq\":") == 0 && HAS("\"next_seq\":6"));
    handle_ramread_hist(27, "{}");
    CHECK(count("\"pc\":") == 2 && HAS("\"total\":2"));

    if (failures) { fprintf(stderr, "%d check(s) failed\n", failures); return 1; }
    puts("PASS ramread commands: folded ranges and filters, immediate clear, monotonic seq, ra");
    return 0;
}
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", default="gcc")
    args = ap.parse_args()
    unit = HARNESS
    for name in ("json_get_str", "json_get_int", "hex_to_u32"):
        unit += definition(name)
    unit += section() + DRIVER
    with tempfile.TemporaryDirectory(prefix="psx-ramread-") as td:
        src = Path(td) / "ramread_unit.c"
        exe = Path(td) / "ramread_unit"
        src.write_text(unit, encoding="utf-8")
        for opt in ("-O0", "-O2"):
            subprocess.run([args.cc, "-std=gnu11", opt, "-Wall", "-Wno-unused-function",
                            "-I", str(ROOT / "runtime/include"), str(src), "-o", str(exe)],
                           check=True)
            subprocess.run([str(exe)], check=True)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except subprocess.CalledProcessError as exc:
        print("FAIL: command exited %d" % exc.returncode)
        sys.exit(1)
