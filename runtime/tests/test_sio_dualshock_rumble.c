/* DualShock rumble protocol regression: 0x4D map negotiation must feed the
 * small/large motor bytes from later 0x42 polls to the frontend-facing state. */

#include "sio.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t sio_snapshot_bytes(void);
void sio_snapshot_write(uint8_t *p);
int sio_snapshot_read(const uint8_t *p, uint32_t len);

uint32_t i_stat = 0;
uint32_t i_mask = 0;
uint32_t g_debug_current_func_addr = 0;
uint32_t g_debug_last_store_pc = 0;
int psx_get_in_exception(void) { return 0; }
uint8_t psx_read_byte(uint32_t addr) { (void)addr; return 0; }
uint32_t psx_read_word(uint32_t addr) { (void)addr; return 0; }

/* sio.c gates card-transfer deferral on `psx_get_cycle_count() < deadline`, so
 * a constant clock would defer forever. Advance monotonically. */
uint64_t psx_get_cycle_count(void) {
    static uint64_t t;
    return t += 64;
}
uint32_t memory_get_sr(void) { return 0; }
void debug_server_poll(void) {}
void debug_server_log_sio_write(uint32_t a, uint32_t v, uint8_t w) {
    (void)a; (void)v; (void)w;
}
void starvation_ring_record(uint8_t k, uint8_t tx, uint8_t rx, uint16_t c,
                            uint16_t st, uint8_t d, uint8_t ss, uint16_t ms,
                            uint8_t mc, uint16_t sec, uint8_t di, uint32_t f) {
    (void)k; (void)tx; (void)rx; (void)c; (void)st; (void)d; (void)ss;
    (void)ms; (void)mc; (void)sec; (void)di; (void)f;
}
void card_read_summary_record(uint8_t s, uint8_t c, uint16_t sec, uint8_t e,
                              uint8_t chk, uint8_t d0, uint8_t d1, uint32_t f) {
    (void)s; (void)c; (void)sec; (void)e; (void)chk; (void)d0; (void)d1; (void)f;
}
void card_data_writes_arm(uint8_t v, uint16_t s, uint8_t i, uint8_t sl) {
    (void)v; (void)s; (void)i; (void)sl;
}
void event_ring_record_aux(uint16_t k, uint8_t d, uint32_t a) {
    (void)k; (void)d; (void)a;
}
void psx_irq_raise(uint32_t bit, uint32_t detail) {
    (void)detail; i_stat |= 1u << bit;
}
int memcard_is_present(int card) { (void)card; return 0; }
int memcard_read_sector(int card, int sector, uint8_t *buf) {
    (void)card; (void)sector; memset(buf, 0, 128); return -1;
}
int memcard_write_sector(int card, int sector, const uint8_t *buf) {
    (void)card; (void)sector; (void)buf; return -1;
}
void memcard_flush(int card) { (void)card; }

#define SIO_TX_DATA 0x1F801040u
#define SIO_RX_DATA 0x1F801040u
#define SIO_CTRL    0x1F80104Au
#define CTRL_TX_EN      (1u << 0)
#define CTRL_SELECT     (1u << 1)
#define CTRL_ACK        (1u << 4)
#define CTRL_ACK_IRQ_EN (1u << 12)
#define CTRL_SLOT       (1u << 13)

static int failures;

#define EXPECT(label, expected, actual) do {                                  \
    unsigned e_ = (unsigned)(expected), a_ = (unsigned)(actual);              \
    if (e_ != a_) {                                                           \
        fprintf(stderr, "FAIL %s: expected=0x%X actual=0x%X\n",             \
                label, e_, a_);                                               \
        failures++;                                                           \
    }                                                                         \
} while (0)

static uint8_t xchg(int slot, uint8_t tx) {
    const uint16_t ctrl = (uint16_t)(CTRL_TX_EN | CTRL_SELECT |
        CTRL_ACK_IRQ_EN | (slot ? CTRL_SLOT : 0));
    sio_write(SIO_CTRL, ctrl);
    sio_write(SIO_TX_DATA, tx);
    sio_tick(2000);
    const uint8_t rx = (uint8_t)sio_read(SIO_RX_DATA);
    sio_write(SIO_CTRL, ctrl | CTRL_ACK);
    return rx;
}

static void finish_six_data_bytes(int slot, unsigned already_sent) {
    while (already_sent++ < 6) (void)xchg(slot, 0x00);
}

static void enter_config(int slot) {
    EXPECT("enter.prefix", 0xFF, xchg(slot, 0x01));
    EXPECT("enter.id", 0x73, xchg(slot, 0x43));
    EXPECT("enter.ack", 0x5A, xchg(slot, 0x00));
    (void)xchg(slot, 0x01);
    finish_six_data_bytes(slot, 1);
}

static void set_rumble_map(int slot, const uint8_t map[6],
                           const uint8_t expected_old[6]) {
    EXPECT("map.prefix", 0xFF, xchg(slot, 0x01));
    EXPECT("map.id", 0xF3, xchg(slot, 0x4D));
    EXPECT("map.ack", 0x5A, xchg(slot, 0x00));
    for (int i = 0; i < 6; i++)
        EXPECT("map.echo", expected_old[i], xchg(slot, map[i]));
}

static void exit_config(int slot) {
    EXPECT("exit.prefix", 0xFF, xchg(slot, 0x01));
    EXPECT("exit.id", 0xF3, xchg(slot, 0x43));
    EXPECT("exit.ack", 0x5A, xchg(slot, 0x00));
    (void)xchg(slot, 0x00);
    finish_six_data_bytes(slot, 1);
}

static void poll_with_motors(int slot, uint8_t small, uint8_t large) {
    EXPECT("poll.prefix", 0xFF, xchg(slot, 0x01));
    EXPECT("poll.id", 0x73, xchg(slot, 0x42));
    EXPECT("poll.ack", 0x5A, xchg(slot, 0x00));
    (void)xchg(slot, small);
    (void)xchg(slot, large);
    finish_six_data_bytes(slot, 2);
}

static const uint8_t unassigned[6] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
};
static const uint8_t standard[6] = {
    0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xFF
};

/* The controller id a console port answers with; 0xFF when nothing is in. */
static unsigned port_id(int slot) {
    sio_write(SIO_CTRL, 0);
    (void)xchg(slot, 0x01);
    const unsigned id = xchg(slot, 0x42);
    sio_write(SIO_CTRL, 0);
    return id;
}

/* A state brings back the plugs of the day it was made; the player's own
 * controllers stay in after a load. */
static void host_pads_after_load(void) {
    const uint32_t len = sio_snapshot_bytes();
    uint8_t *alone = (uint8_t *)malloc(len), *mouse = (uint8_t *)malloc(len);
    uint8_t small = 0, large = 0;
    if (!alone || !mouse) exit(2);

    /* Made while playing alone, with the analog mode and motors set up. */
    sio_init();
    sio_connect_pad(0);
    sio_set_pad_config_capable(0, 1);
    sio_set_pad_analog(0, 1, 0x80, 0x80, 0x80, 0x80);
    enter_config(0);
    set_rumble_map(0, standard, unassigned);
    exit_config(0);
    poll_with_motors(0, 0x01, 0x80);
    sio_snapshot_write(alone);
    /* Made with a mouse in port 1. */
    sio_set_port_device(0, SIO_DEVICE_MOUSE);
    sio_snapshot_write(mouse);

    /* Two players now, pad 1 digital again. */
    sio_set_port_device(0, SIO_DEVICE_PAD);
    sio_reset_dualshock(0);
    sio_connect_pad(1);
    sio_reset_dualshock(1);
    EXPECT("load.before.port2", 0x41, port_id(1));
    EXPECT("load.alone", 1, sio_snapshot_read(alone, len));
    sio_keep_host_pads();
    EXPECT("load.port2.stays.in", 0x41, port_id(1));
    EXPECT("load.port1.analog.as.saved", 0x73, port_id(0));
    sio_get_pad_rumble(0, &small, &large);
    EXPECT("load.port1.rumble.as.saved", 0x0180, small << 8 | large);
    poll_with_motors(0, 0x01, 0x40);
    sio_get_pad_rumble(0, &small, &large);
    EXPECT("load.port1.motors.still.mapped", 0x0140, small << 8 | large);

    /* The state's mouse gives way to the pad, plugged in just now. */
    EXPECT("load.mouse", 1, sio_snapshot_read(mouse, len));
    sio_keep_host_pads();
    EXPECT("load.pad.not.mouse", 0x73, port_id(0));
    enter_config(0);
    set_rumble_map(0, standard, unassigned);
    exit_config(0);
    EXPECT("load.port2.again", 0x41, port_id(1));

    /* A pad pulled out since stays out. */
    sio_snapshot_write(alone);
    sio_set_pad_connected(1, 0);
    EXPECT("load.two", 1, sio_snapshot_read(alone, len));
    sio_keep_host_pads();
    EXPECT("load.port2.stays.out", 0xFF, port_id(1));

    free(alone);
    free(mouse);
}

int main(void) {
    uint8_t small = 0, large = 0;

    sio_init();
    sio_connect_pad(0);
    sio_set_pad_analog(0, 1, 0x80, 0x80, 0x80, 0x80);
    sio_set_pad_config_capable(0, 1);

    enter_config(0);
    set_rumble_map(0, standard, unassigned);
    set_rumble_map(0, standard, standard);
    exit_config(0);

    poll_with_motors(0, 0x01, 0x80);
    sio_get_pad_rumble(0, &small, &large);
    EXPECT("rumble.small.on", 0x01, small);
    EXPECT("rumble.large.strength", 0x80, large);

    const uint32_t snapshot_len = sio_snapshot_bytes();
    uint8_t *snapshot = (uint8_t *)malloc(snapshot_len);
    if (!snapshot) {
        fprintf(stderr, "FAIL snapshot allocation\n");
        return 1;
    }
    sio_snapshot_write(snapshot);

    poll_with_motors(0, 0x00, 0x00);
    sio_get_pad_rumble(0, &small, &large);
    EXPECT("rumble.small.off", 0x00, small);
    EXPECT("rumble.large.off", 0x00, large);

    EXPECT("snapshot.current.read", 1,
           sio_snapshot_read(snapshot, snapshot_len));
    sio_get_pad_rumble(0, &small, &large);
    EXPECT("snapshot.current.small", 0x01, small);
    EXPECT("snapshot.current.large", 0x80, large);

    /* Snapshots are build-specific. Truncating an older trailing section
     * must reject the input without changing any live controller state. */
    uint8_t *unchanged = (uint8_t *)malloc(snapshot_len);
    if (!unchanged) return 2;
    static const uint32_t cuts[] = { 1, 4, 8, 24 };
    for (unsigned k = 0; k < sizeof(cuts) / sizeof(cuts[0]); ++k) {
        EXPECT("snapshot.truncated.reject", 0,
               sio_snapshot_read(snapshot, snapshot_len - cuts[k]));
        sio_snapshot_write(unchanged);
        EXPECT("snapshot.truncated.unchanged", 0,
               memcmp(snapshot, unchanged, snapshot_len));
        sio_get_pad_rumble(0, &small, &large);
        EXPECT("snapshot.truncated.small", 0x01, small);
        EXPECT("snapshot.truncated.large", 0x80, large);
    }
    free(unchanged);
    free(snapshot);

    poll_with_motors(0, 0x01, 0xFF);
    sio_set_pad_connected(0, 0);
    sio_get_pad_rumble(0, &small, &large);
    EXPECT("rumble.disconnect.small", 0x00, small);
    EXPECT("rumble.disconnect.large", 0x00, large);

    host_pads_after_load();

    if (failures) {
        fprintf(stderr, "DualShock rumble protocol: %d failure(s)\n", failures);
        return 1;
    }
    fprintf(stderr, "DualShock rumble protocol: passed\n");
    return 0;
}

/* Standalone device test: not executing a render-only checkpoint. */
int g_psx_render_pass_active;

/* Match the current SIO flush-status query in this no-file fixture. */
int memcard_last_flush_result(int card) { (void)card;return 0; }
