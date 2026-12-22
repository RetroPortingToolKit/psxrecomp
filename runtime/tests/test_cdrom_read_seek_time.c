/* ReadN/ReadS seek time: Beetle PS_CDC::CalcSeekTime before the first sector.
 * Synthetic sectors only; no BIOS/game data. Includes the production unit and
 * drives it through its real MMIO API.
 */
#include "../src/cdrom.c"
#include "cdrom_test_latency.h"

uint64_t psx_cycle_count, s_frame_count;
uint32_t i_stat, g_debug_current_func_addr, g_debug_last_store_pc;
uint32_t debug_guest_ra(void) { return 0; }
static int failures;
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

/* CDFA (tag + XA output resampler) follows CDF9 on the snapshot wire. */
#define CDROM_SNAP_CDFA_BYTES 17u
#define CDROM_SNAP_CDFB_BYTES 8u /* tag + seek spread generator */

#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

/* Beetle PS_CDC::CalcSeekTime written out from cdc.cpp without its random term,
 * plus the one sector period ReadBase waits after the seek and the spread the
 * drive just drew. The runtime must match it exactly. */
static int last_spread(void);
static int64_t beetle_read_start(int64_t from, int64_t to, int motor_on,
                                 int paused, int double_speed) {
    int64_t ret = 0;
    if (!motor_on) { from = 0; ret += 33868800; }
    int64_t dist = from > to ? from - to : to - from;
    int64_t travel = dist * 33868800 * 1000 / (72 * 60 * 75) / 1000;
    ret += travel > 20000 ? travel : 20000;
    if (dist >= 2250) ret += (int64_t)33868800 * 300 / 1000;
    else if (paused) ret += double_speed ? 1237952 : 1237952 * 2;
    ret += last_spread();
    return ret + 33868800 / (75 * (double_speed ? 2 : 1));
}

/* The value the drive drew for the last read start. xorshift32 is a bijection,
 * so replaying the sequence from the seed finds it. */
static int last_spread(void) {
    const uint32_t now = seek_spread_state;
    int v = 0;
    seek_spread_state = CDROM_SEEK_SPREAD_SEED;
    for (int i = 0; i < 100000 && seek_spread_state != now; i++) v = seek_spread_next();
    CHECK(seek_spread_state == now);
    return v;
}

static void ack(void) {
    cdrom_write(0x1f801800, 1); cdrom_write(0x1f801803, 0x1f);
    cdrom_write(0x1f801800, 0);
}
static void command(uint8_t c) {
    cdrom_write(0x1f801800, 0); cdrom_write(0x1f801801, c);
    finish_command_latency();
}
static void advance(int n) { psx_cycle_count += (uint32_t)n; cdrom_advance((uint32_t)n); }
static void setloc(int lba) {
    int n = lba + 150, m = n / 4500, s = n / 75 % 60, f = n % 75;
    cdrom_write(0x1f801800, 0);
    cdrom_write(0x1f801802, bin_to_bcd(m));
    cdrom_write(0x1f801802, bin_to_bcd(s));
    cdrom_write(0x1f801802, bin_to_bcd(f));
    command(0x02); ack();
}
static void set_mode(uint8_t mode) {
    cdrom_write(0x1f801800, 0); cdrom_write(0x1f801802, mode);
    command(0x0E); ack();
}
static void wait_complete(void) {
    for (int i = 0; i < 40000 && irq_flag != CDIRQ_COMPLETE; i++) advance(1000);
}
/* Read until `n` sectors have been delivered, acknowledging each INT1. */
static void read_sectors(int n) {
    for (int got = 0; got < n;) {
        advance(1000);
        if (irq_flag == CDIRQ_DATA_READY) { ack(); got++; }
    }
}
static void setup(void) {
    psx_cycle_count = 0;
    cdrom_init("synthetic");
}

/* Power-on: the pickup at sector 0, the drive paused. A near read pays the
 * resume delay; the first sector arrives after the seek and one period. */
static void near_read_from_pause(void) {
    setup(); set_mode(0x80);
    setloc(100); command(0x06);
    CHECK(read_delay == beetle_read_start(0, 100, 1, 1, 1));
    CHECK(drive_head_lba == 100 && !drive_paused);
    ack();
    int before = read_delay;
    advance(before - 1);
    CHECK(irq_flag != CDIRQ_DATA_READY);
    advance(1);
    CHECK(irq_flag == CDIRQ_DATA_READY && last_sector_lba == 100);
    CHECK(drive_head_lba == 101);
}

/* A far jump from a running read pays travel plus sled settling and no
 * resume delay; Pause then makes the next near read pay it again. */
static void far_and_resumed_reads(void) {
    setup(); set_mode(0x80);
    setloc(100); command(0x06); ack();
    read_sectors(3);                                /* 100..102; next is 103 */
    CHECK(drive_head_lba == 103);
    setloc(30000); command(0x06);
    CHECK(read_delay == beetle_read_start(103, 30000, 1, 0, 1));
    ack();
    read_sectors(1);
    command(0x09); ack(); wait_complete(); ack();   /* Pause */
    CHECK(drive_paused && drive_head_lba == 30001);
    /* ReadN without Setloc resumes at the next sector, from the pause. */
    command(0x06);
    CHECK(read_delay == beetle_read_start(30001, 30001, 1, 1, 1));
    ack();
    /* Single speed doubles the resume delay and the sector period. */
    command(0x09); ack(); wait_complete(); ack();
    set_mode(0x00);
    setloc(30100); command(0x06);
    CHECK(read_delay == beetle_read_start(30001, 30100, 1, 1, 0));
    ack();
}

/* A stopped motor seeks from sector 0 after a second of spin-up. A seek
 * leaves the drive in standby, so the read after it pays no resume delay. */
static void motor_off_and_standby(void) {
    setup(); set_mode(0x80);
    command(0x08); ack(); wait_complete(); ack();   /* Stop */
    CHECK(!(stat_reg & CDSTAT_MOTOR) && !drive_paused);
    setloc(5000); command(0x06);
    CHECK(read_delay == beetle_read_start(0, 5000, 0, 0, 1));
    ack();
    command(0x09); ack(); wait_complete(); ack();
    setloc(6000); command(0x15); ack(); wait_complete(); ack();  /* SeekL */
    CHECK(drive_head_lba == 6000 && !drive_paused);
    setloc(6010); command(0x06);
    CHECK(read_delay == beetle_read_start(6000, 6010, 1, 0, 1));
    ack();
}

/* Init resets the pickup to sector 0 in the pause state. */
static void init_resets_the_pickup(void) {
    setup(); set_mode(0x80);
    setloc(20000); command(0x06); ack(); read_sectors(1);
    command(0x0A); ack(); wait_complete(); ack();
    CHECK(drive_head_lba == 0 && drive_paused);
    set_mode(0x80);
    setloc(10); command(0x06);
    CHECK(read_delay == beetle_read_start(0, 10, 1, 1, 1));
    ack();
}

/* CDF9 carries the pickup and the pause state. */
static void snapshot_keeps_the_pickup(void) {
    setup(); set_mode(0x80);
    setloc(8000); command(0x06); ack(); read_sectors(2);
    command(0x09); ack(); wait_complete(); ack();
    CHECK(drive_head_lba == 8002 && drive_paused);
    const uint32_t size = cdrom_snapshot_bytes();
    uint8_t *wire = malloc(size);
    CHECK(wire != NULL);
    cdrom_snapshot_write(wire);

    setup();
    CHECK(cdrom_snapshot_read(wire, size));
    CHECK(drive_head_lba == 8002 && drive_paused);

    /* An impossible pause flag is rejected before the controller changes. */
    wire[size - 1 - CDROM_SNAP_CDFA_BYTES - CDROM_SNAP_CDFB_BYTES] = 2;
    CHECK(!cdrom_snapshot_validate(wire, size));
    wire[size - 1 - CDROM_SNAP_CDFA_BYTES - CDROM_SNAP_CDFB_BYTES] = 1;

    free(wire);
}

/* SetLoc accepts 00:00:00, so a seek into the pregap leaves the pickup below
 * LBA 0; the machine's own state must still load. */
static void snapshot_keeps_a_pregap_pickup(void) {
    setup(); set_mode(0x80);
    setloc(-150); command(0x15); ack(); wait_complete(); ack();  /* SeekL */
    CHECK(drive_head_lba == -150);
    const uint32_t size = cdrom_snapshot_bytes();
    uint8_t *wire = malloc(size);
    CHECK(wire != NULL);
    cdrom_snapshot_write(wire);
    CHECK(cdrom_snapshot_validate(wire, size));

    setup();
    CHECK(cdrom_snapshot_read(wire, size));
    CHECK(drive_head_lba == -150);
    free(wire);
}

/* One retry loop: the same Setloc, ReadN and Pause again and again. */
enum { RETRIES = 200 };
static void retry_read(int *delays, int n) {
    for (int i = 0; i < n; i++) {
        setloc(7050); command(0x06);
        delays[i] = read_delay;
        ack();
        command(0x09); ack(); wait_complete(); ack();
    }
}

/* Issue #1149: identical retries must not take identical times. The sequence
 * is the drive's own: the same after a reset and after a restore. */
static void retries_spread_and_replay(void) {
    static int first[RETRIES], again[RETRIES];
    setup(); set_mode(0x80);
    retry_read(first, 1);                    /* later ones start on the target */
    retry_read(first, RETRIES);
    int lo = first[0], hi = first[0], same = 0;
    for (int i = 1; i < RETRIES; i++) {
        if (first[i] < lo) lo = first[i];
        if (first[i] > hi) hi = first[i];
        same += first[i] == first[i - 1];
    }
    CHECK(same < 3);
    CHECK(hi - lo > CDROM_SEEK_SPREAD_CYCLES / 2 && hi - lo <= CDROM_SEEK_SPREAD_CYCLES);

    setup(); set_mode(0x80);
    psx_cycle_count = 987654321;             /* other clock, same sequence */
    retry_read(again, 1);
    retry_read(again, 20);
    CHECK(!memcmp(first, again, 20 * sizeof first[0]));
    const uint32_t size = cdrom_snapshot_bytes();
    uint8_t *wire = malloc(size);
    CHECK(wire != NULL);
    cdrom_snapshot_write(wire);
    retry_read(again, RETRIES - 20);
    CHECK(!memcmp(first + 20, again, (RETRIES - 20) * sizeof first[0]));
    CHECK(cdrom_snapshot_read(wire, size));
    retry_read(again, RETRIES - 20);
    CHECK(!memcmp(first + 20, again, (RETRIES - 20) * sizeof first[0]));

    /* Zero would stop the generator; a state cannot carry it. */
    memset(wire + size - 4, 0, 4);
    CHECK(!cdrom_snapshot_validate(wire, size));
    free(wire);
}

int main(void) {
    near_read_from_pause();
    retries_spread_and_replay();
    far_and_resumed_reads();
    motor_off_and_standby();
    init_resets_the_pickup();
    snapshot_keeps_the_pickup();
    snapshot_keeps_a_pregap_pickup();
    if (failures) { fprintf(stderr, "FAILED (%d)\n", failures); return 1; }
    puts("PASS: CD read seek time follows the drive model and spreads");
    return 0;
}
