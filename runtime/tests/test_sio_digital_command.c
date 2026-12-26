/* Plain digital pads shift their ID during every command byte.
 * Synthetic bus transactions over the real sio.c; no BIOS/disc/core fixture. */
#include "sio.h"
#include "latency_ring.h"
#include "digital_pad_snapshot.h"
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
uint8_t psx_host_read_byte(uint32_t addr) { (void)addr; return 0; }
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
int memcard_debug_info(int card, const char **path, uint8_t magic[2], int *present, int *dirty) {
    (void)card; (void)path; (void)magic; (void)present; (void)dirty; return -1;
}
uint64_t latency_ring_now_us(void) { return 0; }
void latency_ring_first(LatencyStage stage, uint32_t value) { (void)stage; (void)value; }


#define DATA 0x1F801040u
#define STAT 0x1F801044u
#define CTRL 0x1F80104Au
#define SELECT 2u
#define TXEN 1u
#define ACK 16u
#define IRQEN 0x1000u
#define SLOT 0x2000u
static unsigned failures, checks;
static unsigned irq;
static void expect(const char *what, unsigned expected, unsigned got) {
    ++checks;
    if (expected != got) {
        fprintf(stderr, "%s: expected %X, got %X\n", what, expected, got);
        ++failures;
    }
}
static uint8_t transfer(unsigned slot, uint8_t tx) {
    const uint16_t ctrl = TXEN | SELECT | IRQEN | (slot ? SLOT : 0);
    i_stat = 0;
    sio_write(CTRL, ctrl);
    sio_write(DATA, tx);
    sio_tick(2000);
    const uint8_t rx = (uint8_t)sio_read(DATA);
    irq = !!(i_stat & (1u << 7));
    sio_write(CTRL, ctrl | ACK);
    return rx;
}
static void setup(unsigned slot) {
    sio_set_multitap(0);
    sio_init();
    sio_connect_pad(slot);
    sio_set_pad_analog(slot, SIO_PAD_DIGITAL, 0x80, 0x80, 0x80, 0x80);
    sio_set_pad_config_capable(slot, 0);
    sio_set_pad_state_slot(slot, 0xABCD);
}
extern int g_psx_render_pass_active;
static void test_host_history(void) {
    setup(0);
    sio_set_pad_state_slot(0,0xffff);
    PSXResolvedDigitalPad a,b;
    expect("digital snapshot available",1,sio_get_resolved_digital_pad(0,&a));
    sio_set_pad_state_slot(0,0xffdf);sio_set_pad_state_slot(0,0xffff);
    expect("released snapshot available",1,sio_get_resolved_digital_pad(0,&b));
    expect("short tap counted",a.press[5]+1,b.press[5]);
    expect("short tap released",0,b.held);
    uint32_t size=sio_snapshot_bytes();uint8_t *bytes=malloc(size);
    if(!bytes)exit(1);
    sio_snapshot_write(bytes);
    a=b;g_psx_render_pass_active=1;
    expect("render checkpoint restore",1,sio_snapshot_read(bytes,size));
    g_psx_render_pass_active=0;
    expect("checkpoint history available",1,sio_get_resolved_digital_pad(0,&b));
    expect("checkpoint preserves history",a.generation,b.generation);
    expect("checkpoint preserves press",a.press[5],b.press[5]);
    expect("real state restore",1,sio_snapshot_read(bytes,size));free(bytes);
    expect("state-load history available",1,sio_get_resolved_digital_pad(0,&b));
    expect("state load invalidates reader",1,a.generation!=b.generation);
    sio_set_pad_connected(0,0);
    expect("disconnected has no snapshot",0,sio_get_resolved_digital_pad(0,&b));
    sio_set_pad_connected(0,1);
    expect("reconnected snapshot available",1,sio_get_resolved_digital_pad(0,&b));
    expect("reconnect advances generation",1,a.generation!=b.generation);
    sio_set_pad_type(0,SIO_PAD_DUALSHOCK,128,128,128,128);
    expect("analog has no digital snapshot",0,sio_get_resolved_digital_pad(0,&b));
}

#if PSX_MAX_PLAYERS >= 5
enum TapReply { SLOT_A, FULL, TRUNCATED };

static void tap_poll(unsigned port, enum TapReply reply, uint8_t req,
                     uint8_t command, uint8_t buttons) {
    sio_write(CTRL, 0);
    expect("tap address", 0xFF, transfer(port, 0x01));
    expect("tap ID", reply == SLOT_A ? 0x41 : 0x80, transfer(port, 0x42));
    expect("tap marker", 0x5A, transfer(port, req));
    if (reply == FULL) {
        for (unsigned slot = 0; slot < 4; ++slot) {
            expect("pad ID", 0x41, transfer(port, command));
            expect("pad marker", 0x5A, transfer(port, 0));
            expect("pad buttons", buttons + 4 * port + slot, transfer(port, 0));
            expect("pad buttons high", 0xFF, transfer(port, 0));
            for (int i = 0; i < 4; ++i)
                expect("digital padding", 0xFF, transfer(port, 0));
        }
    } else if (reply == SLOT_A) {
        expect("slot A buttons", buttons + 4 * port, transfer(port, 0));
        expect("slot A buttons high", 0xFF, transfer(port, 0));
    } else {
        expect("truncated slot A ID", 0x41, transfer(port, command));
    }
    expect("end of tap reply", 0, irq);
}

static void test_repeated_tap_polls(void) {
    const unsigned ports = PSX_MAX_PLAYERS >= 8 ? 2 : 1;
    sio_init();
    sio_set_multitap(1);
    for (unsigned i = 0; i < 4 * ports; ++i) {
        sio_connect_pad(i);
        sio_set_pad_type(i, SIO_PAD_DIGITAL, 0x80, 0x80, 0x80, 0x80);
        sio_set_pad_state_slot(i, 0xFFF8u + i);
    }
    for (unsigned port = 0; port < ports; ++port)
        tap_poll(port, SLOT_A, 1, 0, 0xF8);

    /* Press, hold, release and press again. Clearing REQ affects only
     * the next poll, even when this one still returns all four pads. */
    const uint8_t states[] = { 0x78, 0x78, 0xF8, 0x78 };
    for (unsigned poll = 0; poll < sizeof(states); ++poll) {
        for (unsigned i = 0; i < 4 * ports; ++i)
            sio_set_pad_state_slot(i, 0xFF00u + states[poll] + i);
        for (unsigned port = 0; port < ports; ++port)
            tap_poll(port, FULL, poll != 3, 0x42, states[poll]);
    }

    /* Zero commands in a full exchange leave this port truncated until
     * REQ is cleared. The other port can still return a full report. */
    for (unsigned port = 0; port < ports; ++port)
        tap_poll(port, SLOT_A, 1, 0, 0x78);
    tap_poll(0, FULL, 1, 0, 0x78);
    if (ports == 2)
        tap_poll(1, FULL, 0, 0x42, 0x78);
    tap_poll(0, TRUNCATED, 1, 0, 0x78);
    tap_poll(0, TRUNCATED, 0, 0, 0x78);
    tap_poll(0, SLOT_A, 0, 0, 0x78);

    /* One other command (43h) truncates the next reply; the read command in
     * that reply brings full reports back, with REQ set all the time. */
    for (unsigned port = 0; port < ports; ++port) {
        tap_poll(port, SLOT_A, 1, 0, 0x78);
        tap_poll(port, FULL, 1, 0x43, 0x78);
        tap_poll(port, TRUNCATED, 1, 0x43, 0x78);
        tap_poll(port, TRUNCATED, 1, 0x42, 0x78);
        tap_poll(port, FULL, 1, 0x42, 0x78);
        tap_poll(port, FULL, 0, 0x42, 0x78);
        tap_poll(port, SLOT_A, 0, 0, 0x78);
    }
    sio_set_multitap(0);
}

/* A restored state answers the next poll as the saved one would have, both
 * between polls and in the middle of a transfer to seat C (address 03h). */
static void test_tap_state_restore(void) {
    const uint32_t size = sio_snapshot_bytes();
    uint8_t *saved = malloc(size), *again = malloc(size);
    if (!saved || !again) { ++failures; free(saved); free(again); return; }
    sio_init();
    sio_set_multitap(1);
    for (unsigned i = 0; i < 4; ++i) {
        sio_connect_pad(i);
        sio_set_pad_type(i, SIO_PAD_DIGITAL, 0x80, 0x80, 0x80, 0x80);
        sio_set_pad_config_capable(i, 0);
        sio_set_pad_state_slot(i, 0xFFF8u + i);
    }
    tap_poll(0, SLOT_A, 1, 0, 0xF8);
    sio_snapshot_write(saved);
    tap_poll(0, FULL, 0, 0, 0xF8);
    tap_poll(0, SLOT_A, 0, 0, 0xF8);
    expect("restore an armed tap", 1, sio_snapshot_read(saved, size));
    sio_snapshot_write(again);
    expect("armed tap round trip", 0, !!memcmp(saved, again, size));
    tap_poll(0, FULL, 0, 0, 0xF8);

    sio_write(CTRL, 0);
    expect("seat C address", 0xFF, transfer(0, 0x03));
    sio_snapshot_write(saved);
    sio_write(CTRL, 0);
    expect("seat A address", 0xFF, transfer(0, 0x01));
    expect("restore a seat C transfer", 1, sio_snapshot_read(saved, size));
    expect("seat C ID", 0x41, transfer(0, 0x42));
    expect("seat C marker", 0x5A, transfer(0, 0));
    expect("seat C buttons", 0xFA, transfer(0, 0));
    sio_write(CTRL, 0);
    sio_set_multitap(0);
    free(saved); free(again);
}
#endif

int main(void) {
#if PSX_MAX_PLAYERS >= 5
    test_repeated_tap_polls();
    test_tap_state_restore();
#endif
    test_host_history();
    for (unsigned slot = 0; slot < 2; ++slot) {
        for (unsigned cmd = 0; cmd < 256; ++cmd) {
            setup(slot);
            expect("address", 0xFF, transfer(slot, 0x01));
            expect("address ACK", 1, irq);
            expect("command ID", 0x41, transfer(slot, (uint8_t)cmd));
            expect("command ACK", cmd == 0x42, irq);
            if (cmd == 0x42) {
                expect("poll marker", 0x5A, transfer(slot, 0));
                expect("marker ACK", 1, irq);
                expect("buttons low", 0xCD, transfer(slot, 0));
                expect("low ACK", 1, irq);
                expect("buttons high", 0xAB, transfer(slot, 0));
                expect("last byte has no ACK", 0, irq);
            }
        }
        /* Config-capable digital and analog devices keep their own replies. */
        for (unsigned type = SIO_PAD_DIGITAL; type <= SIO_PAD_JOGCON; ++type) {
            sio_init(); sio_connect_pad(slot);
            sio_set_pad_type(slot, type, 0x80, 0x80, 0x80, 0x80);
            sio_set_pad_config_capable(slot, 1);
            expect("capable address", 0xFF, transfer(slot, 0x01));
            expect("capable unknown command", 0xFF, transfer(slot, 0x99));
            expect("capable unknown ACK", 0, irq);
        }
#if PSX_MAX_PLAYERS >= 5
        /* The tap's own non-poll-command behavior is deliberately unchanged. */
        sio_init(); sio_set_multitap(1); sio_set_multitap_port(slot);
#if PSX_MAX_PLAYERS >= 8
        const unsigned logical = slot ? 4u : 0u;
#else
        const unsigned logical = slot ? 1u : 0u;
#endif
        sio_connect_pad(logical);
        sio_set_pad_type(logical, SIO_PAD_DIGITAL, 0x80, 0x80, 0x80, 0x80);
        sio_set_pad_config_capable(logical, 0);
        sio_set_pad_state_slot(logical, 0xABCD);
        expect("tap poll address", 0xFF, transfer(slot, 0x01));
        expect("tap poll ID", 0x41, transfer(slot, 0x42));
        expect("tap poll ID ACK", 1, irq);
        expect("tap poll marker", 0x5A, transfer(slot, 0));
        expect("tap poll low", 0xCD, transfer(slot, 0));
        expect("tap poll high", 0xAB, transfer(slot, 0));
        expect("tap poll final ACK", 0, irq);
        sio_write(CTRL, 0); /* New DTR session for the rejected command. */
        expect("tap address", 0xFF, transfer(slot, 0x01));
        expect("tap unknown command", 0xFF, transfer(slot, 0x99));
        expect("tap unknown ACK", 0, irq);
#endif
        /* sio_init preserves multitap preferences; return to standalone. */
        sio_set_multitap(0);
        /* A disconnected port still floats; do not manufacture an ID. */
        sio_init();
        expect("empty address", 0xFF, transfer(slot, 0x01));
        expect("empty command", 0xFF, transfer(slot, 0x43));
        expect("empty ACK", 0, irq);
    }
    printf("digital command: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

/* Standalone device test: not executing a render-only checkpoint. */
int g_psx_render_pass_active;

/* Match the current SIO flush-status query in this no-file fixture. */
int memcard_last_flush_result(int card) { (void)card;return 0; }
