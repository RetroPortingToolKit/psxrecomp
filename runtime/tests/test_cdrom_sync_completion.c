/* Every CD command a game sends the way the common CD library does must complete,
 * whatever the VBlank phase (issues #1021, #1064).
 *
 * A small guest written for this test: a VBlank every frame, an interrupt handler
 * that takes each controller INT, reads its response, acknowledges it and keeps
 * looking until none is left, and one command in flight at a time. Waits run in
 * the main program or, from a callback, inside the handler. Synthetic sectors
 * only; no BIOS/game data. Includes the production unit.
 */
#include "../src/cdrom.c"
#include "psx_video_timing.h"

uint64_t psx_cycle_count, s_frame_count;
uint32_t i_stat, g_debug_current_func_addr, g_debug_last_store_pc;
uint32_t debug_guest_ra(void) { return 0; }
void psx_irq_raise(uint32_t a, uint32_t b) { (void)b; i_stat |= 1u << a; }
void event_ring_record(uint16_t a, uint8_t b) { (void)a; (void)b; }
void event_ring_record_aux(uint16_t a, uint8_t b, uint32_t c) { (void)a; (void)b; (void)c; }
void audio_trace_event(uint16_t a, uint32_t b, uint32_t c) { (void)a; (void)b; (void)c; }
uint32_t interrupts_get_cycles_since_vblank(void) { return 0; }
int dma_cdrom_transfer_active(void) { return 0; }
void spu_cd_audio_push(const int16_t *a, int b) { (void)a; (void)b; }
void spu_cd_audio_reset(void) {}
int psx_netplay_active(void) { return 0; }
int psx_netplay_cd_bisect_active(void) { return 0; }
int psx_netplay_is_resimulating(void) { return 0; }
uint32_t psx_netplay_sim_tick(void) { return 0; }
void *iso_open(const char *p) { (void)p; return (void *)1; }
void iso_close(void *p) { (void)p; }
int iso_read_sector(void *p, uint32_t lba, uint8_t *b, int n) {
    (void)p; memset(b, (int)(lba & 255u), (size_t)n); return 1;
}
int iso_read_raw_sector(void *p, uint32_t lba, uint8_t *b, int n) {
    (void)p; (void)lba; (void)b; (void)n; return 0;
}
int iso_read_subq(void *p, uint32_t lba, uint8_t *b, int n, int *v) {
    (void)p; (void)lba; (void)b; (void)n; *v = 0; return 0;
}
int iso_has_subq_replacements(void *p) { (void)p; return 0; }
uint32_t iso_sector_count(void *p) { (void)p; return 333000; }
int iso_track_count(void *p) { (void)p; return 1; }
uint32_t iso_track_start_lba(void *p, int t) { (void)p; (void)t; return 0; }
uint32_t iso_track_pregap_lba(void *p, int t) { (void)p; (void)t; return 0; }
int iso_track_is_audio(void *p, int t) { (void)p; (void)t; return 0; }
/* The CD-DA view of the synthetic disc is the same backing image. */
int iso_cdda_track_count(void *h) {return iso_track_count(h);}
uint32_t iso_cdda_track_start_lba(void *h,int t) {return iso_track_start_lba(h,t);}
uint32_t iso_cdda_track_pregap_lba(void *h,int t) {return iso_track_pregap_lba(h,t);}
int iso_cdda_track_is_audio(void *h,int t) {return iso_track_is_audio(h,t);}
uint32_t iso_cdda_sector_count(void *h) {return iso_sector_count(h);}
int iso_read_cdda_sector(void *h,uint32_t lba,uint8_t *p,int n) {return iso_read_raw_sector(h,lba,p,n);}
int iso_read_cdda_subq(void *h,uint32_t lba,uint8_t *p,int n,int *valid) {return iso_read_subq(h,lba,p,n,valid);}
void savestate_set_disc_scope(int disc) {(void)disc;}

enum { IDLE, ACKED, DONE = 2, FAILED = 5 };
#define FRAME PSX_VBLANK_CYCLES_NTSC
static uint64_t next_vblank, deadline;
static int in_handler, sync_state, last_command, drive_status, stuck, sectors;
static void (*on_vblank)(void), (*on_sync)(void);

static void handler(void);
static void spend(int cycles) {
    for (; cycles > 0; cycles -= 64) {
        const int n = cycles < 64 ? cycles : 64;
        psx_cycle_count += (uint32_t)n;
        cdrom_advance((uint32_t)n);
        if (psx_cycle_count >= next_vblank) { next_vblank += FRAME; i_stat |= 1u; }
        if (!in_handler && (i_stat & 5u)) handler();
    }
}
static uint8_t reg_read(int r) { spend(30); return (uint8_t)cdrom_read(0x1f801800u + (uint32_t)r); }
static void reg_write(int r, int v) { spend(20); cdrom_write(0x1f801800u + (uint32_t)r, (uint32_t)v); }

/* Commands with a second response. */
static int two_responses(int c) {
    return (c >= 0x07 && c <= 0x0A) || c == 0x15 || c == 0x16 || c == 0x1A || c == 0x1E;
}
static void send(int c, const uint8_t *params, int n);

/* Take INTs until none is left; callbacks may send the next command. */
static void take_responses(void) {
    for (;;) {
        reg_write(0, 1);
        const int irq = reg_read(3) & 7;
        if (!irq) return;
        int first = 1;
        while (reg_read(0) & 0x20) {
            const int v = reg_read(1);
            if (first) drive_status = v;
            first = 0;
        }
        reg_write(3, 7); reg_write(2, 7);
        if (irq == CDIRQ_DATA_READY) {
            reg_write(0, 0); reg_write(3, 0x80);
            spend(3000);                                  /* the transfer */
            if (++sectors == 3) send(0x09, NULL, 0);
            continue;
        }
        if (irq == CDIRQ_ACK && two_responses(last_command)) { sync_state = ACKED; continue; }
        sync_state = irq == CDIRQ_ERROR ? FAILED : DONE;
        if (on_sync) on_sync();
    }
}
static void handler(void) {
    in_handler = 1;
    spend(700);
    while (i_stat & 5u) {
        if (i_stat & 1u) { i_stat &= ~1u; if (on_vblank) on_vblank(); }
        else             { i_stat &= ~4u; take_responses(); }
    }
    spend(500);
    in_handler = 0;
}

/* One wait limit for a whole case: 400 frames of guest time. */
static int out_of_time(void) { if (psx_cycle_count > deadline) stuck = 1; return stuck; }
static void sync_wait(void) {
    while (sync_state != DONE && sync_state != FAILED && !out_of_time()) {
        if (in_handler) take_responses();
        spend(120);
    }
}
static void send(int c, const uint8_t *params, int n) {
    sync_wait();
    if (stuck) return;
    sync_state = IDLE;
    reg_write(0, 0);
    for (int i = 0; i < n; i++) reg_write(2, params[i]);
    last_command = c;
    reg_write(1, c);
}
static void send_setloc(int lba) {
    const int n = lba + 150;
    const uint8_t p[3] = { bin_to_bcd(n / 4500), bin_to_bcd(n / 75 % 60), bin_to_bcd(n % 75) };
    send(0x02, p, 3);
}
static void send_double_speed(void) { const uint8_t mode = 0x80; send(0x0E, &mode, 1); }
static void wait_sectors(void) { while (sectors < 3 && !out_of_time()) spend(500); sync_wait(); }

/* Setloc, Setmode, SeekL, ReadN, three sectors, Pause: each waited for in turn. */
static void load_from_main(int lba) {
    sectors = 0;
    send_setloc(lba); send_double_speed();
    send(0x15, NULL, 0);
    send(0x06, NULL, 0);
    wait_sectors();
}
static void status_every_vblank(void) { send(0x01, NULL, 0); }

/* The same load, each step sent when the one before completes. */
static int step;
static void next_step(void) {
    switch (step++) {
    case 0: send_double_speed(); break;
    case 1: send(0x15, NULL, 0); break;
    case 2: send(0x06, NULL, 0); break;
    }
}
static void load_from_callbacks(int lba) {
    sectors = 0; step = 0; on_sync = next_step;
    send_setloc(lba);
    wait_sectors();
    on_sync = NULL;
}

/* Seek, then ask for the status until the drive neither seeks nor reads. */
static int idle_seen;
static void seek_then_poll(void) {
    if (step == 0) { step = 1; send(0x15, NULL, 0); }
    else if ((drive_status & (CDSTAT_SEEK | CDSTAT_READ)) && !out_of_time()) send(0x01, NULL, 0);
    else idle_seen = 1;
}
static void poll_from_callbacks(int lba) {
    step = 0; idle_seen = 0; on_sync = seek_then_poll;
    send_setloc(lba);
    while (!idle_seen && !out_of_time()) spend(500);
    on_sync = NULL;
}
static void poll_from_main(int lba) {
    send_setloc(lba);
    send(0x15, NULL, 0);
    do { send(0x01, NULL, 0); sync_wait(); spend(2000); }
    while ((drive_status & (CDSTAT_SEEK | CDSTAT_READ)) && !out_of_time());
}

int main(void) {
    static const struct { const char *name; void (*run)(int); void (*vblank)(void); } cases[] = {
        { "a load waited for step by step",        load_from_main,      NULL },
        { "a load with a status call each VBlank", load_from_main,      status_every_vblank },
        { "a load chained from callbacks",         load_from_callbacks, NULL },
        { "a seek polled from callbacks",          poll_from_callbacks, NULL },
        { "a seek polled from the main program",   poll_from_main,      NULL },
    };
    int failures = 0, phases = 0;
    for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        int bad = 0;
        phases = 0;
        for (int phase = 0; phase < (int)FRAME; phase += 23003, phases++) {
            psx_cycle_count = 0; i_stat = 0; irq_flag = 0; irq_enable = 7;
            cdrom_init("synthetic");
            in_handler = stuck = 0; on_vblank = NULL; on_sync = NULL;
            sync_state = DONE; last_command = 1; sectors = 0;
            next_vblank = FRAME; deadline = 400ull * FRAME;
            send(0x0A, NULL, 0); sync_wait();
            spend(phase);
            on_vblank = cases[c].vblank;
            cases[c].run(7050);
            cases[c].run(30000);
            on_vblank = NULL;
            sync_wait();
            bad += stuck;
        }
        if (bad) {
            fprintf(stderr, "FAIL %s: stuck at %d of %d VBlank phases\n", cases[c].name, bad, phases);
            failures++;
        }
    }
    if (failures) return 1;
    printf("PASS: every CD command completes at %d VBlank phases\n", phases);
    return 0;
}
