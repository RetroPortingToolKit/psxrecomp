/* Diagnostic-ring policy, compiled twice: PSX_HAS_DIAGNOSTIC_RINGS=1 (development
 * or an opted-in player build) records and serves history; =0 (player build)
 * keeps one inert slot, ignores arming and records nothing. */
#include "device_trace.h"
#include "guest_tty.h"
#include "parity_trace.h"
#include "psx_diagnostics_policy.h"
#include <stdio.h>
#include <string.h>

uint32_t parity_host_frame(void) { return 7u; }
uint64_t parity_host_cycle(void) { return 1234u; }
static uint32_t read_word(void *ctx, uint32_t addr) { (void)ctx; return addr; }

static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

int main(void)
{
    DevEvent dev[4];
    ParityEntry par[4];
    uint8_t tty[8];
    uint64_t tty_total = 99;

    device_trace_arm(1);
    device_trace_note(DEV_IRQ_VBLANK, 1u);
    parity_trace_config(0u, 0u, 0x88u, 0u, NULL, 0);
    parity_trace_arm(1);
    parity_trace_record(PARITY_KIND_DISPATCH, 0x80010000u, 0u, 0u, 0x80010000u, read_word, NULL);
    psx_guest_tty_putchar('o');
    psx_guest_tty_putchar('k');
    psx_guest_tty_putchar('\n');
    size_t tty_n = psx_guest_tty_snapshot(tty, sizeof tty, &tty_total);

#if PSX_HAS_DIAGNOSTIC_RINGS
    CHECK(PSX_DIAGNOSTIC_RING_CAP(4096u) == 4096u);
    CHECK(device_trace_is_armed() && device_trace_total() == 1u);
    CHECK(device_trace_get(dev, 4) == 1u && dev[0].cycle == 1234u && dev[0].frame == 7u);
    CHECK(parity_trace_is_armed() && parity_trace_total() == 1u);
    CHECK(parity_trace_get(par, 4) == 1u && par[0].target == 0x80010000u);
    CHECK(tty_n == 3u && tty_total == 3u && !memcmp(tty, "ok\n", 3));
    if (!failures) puts("PASS diagnostic rings compiled in: arm, record and read back");
#else
    CHECK(PSX_DIAGNOSTIC_RING_CAP(4096u) == 1);
    CHECK(!device_trace_is_armed() && device_trace_total() == 0u);
    CHECK(device_trace_get(dev, 4) == 0u);
    CHECK(!parity_trace_is_armed() && parity_trace_total() == 0u);
    CHECK(parity_trace_get(par, 4) == 0u);
    CHECK(tty_n == 0u && tty_total == 0u);
    CHECK(!strcmp(PSX_DIAGNOSTICS_UNAVAILABLE, "diagnostic histories are unavailable in player builds"));
    if (!failures) puts("PASS diagnostic rings compiled out: arming ignored, nothing recorded");
#endif
    return failures ? 1 : 0;
}
