/* ReadN/ReadS seek time (docs/CD_SEEK_TIME.md) before the first sector.
 * Synthetic sectors only; no BIOS/game data. Includes the production unit and
 * drives it through its real MMIO API.
 */
#include "../src/cdrom.c"
#include "cdrom_test_latency.h"
#include <math.h>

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

/* The delay docs/CD_SEEK_TIME.md describes, worked out in floating point from
 * the published figures, plus one sector and the spread the drive just drew.
 * The runtime's integers must land within a few microseconds of it. */
static int last_spread(void);
static double radius_mm(double lba) {
    return sqrt(25.0 * 25.0 + (lba > 0 ? lba : 0) * (1200.0 / 75) * 0.0016 / 3.14159265358979);
}
static double seek_ms(int64_t from, int64_t to, int motor_on, int paused, int x2) {
    const double ms = 33868.8;
    double t = 0;
    if (!motor_on) { t = (x2 ? 0x18A6076 : 0x0D38ACA) / ms; from = 0; paused = 1; }
    if (from == to && !paused) return t;
    const double mm = fabs(radius_mm((double)to) - radius_mm((double)from));
    if (mm <= 0.5) return t + (x2 ? 865244.8 - 222288.6 : 784104.0 - 446131.2) / ms;
    const double stroke = (116 - 50.0) / 2;
    return t + 340 + (mm - stroke / 3) * (530 - 340) / (stroke * 2 / 3);
}
static int takes(int cycles, int64_t from, int64_t to, int motor_on, int paused, int x2) {
    const double want = seek_ms(from, to, motor_on, paused, x2) * 33868.8 + last_spread();
    if (fabs(cycles - want) < 100) return 1;
    fprintf(stderr, "seek %lld to %lld: %d, expected %.0f\n",
            (long long)from, (long long)to, cycles, want);
    return 0;
}
static int starts_after(int64_t from, int64_t to, int motor_on, int paused, int x2) {
    return takes(read_delay - 33868800 / (x2 ? 150 : 75), from, to, motor_on, paused, x2);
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

/* The published figures themselves, and the shape between them. */
static void the_model(void) {
    const double ms = 33868.8;
    /* A full disc is nearly the full stroke: 0.53 s. */
    const double full = cdrom_seek_time(0, 74 * 60 * 75, 1, 1, 1) / ms;
    CHECK(full > 525 && full <= 530);
    /* The lens alone, until its reach ends. */
    CHECK(cdrom_seek_time(0, 3000, 1, 1, 1) == cdrom_seek_time(0, 1, 1, 1, 1));
    CHECK(cdrom_seek_time(0, 3000, 1, 1, 1) == cdrom_seek_time(3000, 0, 1, 1, 1));
    CHECK(cdrom_seek_time(0, 3300, 1, 1, 1) > (int64_t)(240 * ms));
    CHECK(cdrom_seek_time(320000, 327000, 1, 1, 1) == cdrom_seek_time(0, 1, 1, 1, 1));
    /* The same play time is a shorter way further out. */
    CHECK(cdrom_seek_time(0, 30000, 1, 1, 1) > cdrom_seek_time(300000, 330000, 1, 1, 1));
    /* Longer is never faster, in either direction, and nothing overflows. */
    int64_t last = 0;
    for (int64_t to = 0; to <= 360000; to += 137) {
        const int64_t t = cdrom_seek_time(0, to, 1, 1, 1);
        CHECK(t >= last && t < (int64_t)(600 * ms) && t == cdrom_seek_time(to, 0, 1, 1, 1));
        last = t;
    }
    CHECK(cdrom_seek_time(500, 500, 1, 0, 1) == 0);
    CHECK(cdrom_seek_time(-150, 0, 1, 1, 1) == cdrom_seek_time(0, 0, 1, 1, 1));
}

/* Issue #1135: reads that jump far used to start within one frame. */
static void far_reads_take_many_frames(void) {
    setup(); set_mode(0x80);
    setloc(100); command(0x06); ack(); read_sectors(1);
    setloc(5 * 60 * 75); command(0x06); ack();
    CHECK(read_delay > 15 * (33868800 / 60) && read_delay < 20 * (33868800 / 60));
}

/* Power-on: the pickup at sector 0, the drive paused. The first sector
 * arrives after the seek and one period. */
static void near_read_from_pause(void) {
    setup(); set_mode(0x80);
    setloc(100); command(0x06);
    CHECK(starts_after(0, 100, 1, 1, 1));
    CHECK(drive_head_lba == 100 && !drive_paused);
    ack();
    int before = read_delay;
    advance(before - 1);
    CHECK(irq_flag != CDIRQ_DATA_READY);
    advance(1);
    CHECK(irq_flag == CDIRQ_DATA_READY && last_sector_lba == 100);
    CHECK(drive_head_lba == 101);
}

/* A far jump from a running read moves the sled. Reading on from a pause at the
 * same place still has to find the sector again. */
static void far_and_resumed_reads(void) {
    setup(); set_mode(0x80);
    setloc(100); command(0x06); ack();
    read_sectors(3);                                /* 100..102; next is 103 */
    CHECK(drive_head_lba == 103);
    setloc(30000); command(0x06);
    CHECK(starts_after(103, 30000, 1, 0, 1));
    ack();
    read_sectors(1);
    command(0x09); ack(); wait_complete(); ack();   /* Pause */
    CHECK(drive_paused && drive_head_lba == 30001);
    /* ReadN without Setloc resumes at the next sector, from the pause. */
    command(0x06);
    CHECK(starts_after(30001, 30001, 1, 1, 1));
    ack();
    /* Single speed has its own short seek and sector period. */
    command(0x09); ack(); wait_complete(); ack();
    set_mode(0x00);
    setloc(30100); command(0x06);
    CHECK(starts_after(30001, 30100, 1, 1, 0));
    ack();
}

/* A stopped motor spins up first, with the pickup at sector 0. A seek leaves
 * the drive holding its target, so a read of it starts at once. */
static void motor_off_and_standby(void) {
    setup(); set_mode(0x80);
    command(0x08); ack(); wait_complete(); ack();   /* Stop */
    CHECK(!(stat_reg & CDSTAT_MOTOR) && !drive_paused);
    setloc(5000); command(0x06);
    CHECK(starts_after(0, 5000, 0, 0, 1));
    ack();
    command(0x09); ack(); wait_complete(); ack();
    setloc(6000); command(0x15); ack(); wait_complete(); ack();  /* SeekL */
    CHECK(drive_head_lba == 6000 && !drive_paused);
    setloc(6000); command(0x06);
    CHECK(starts_after(6000, 6000, 1, 0, 1));
    ack();
    setloc(6010); command(0x06);
    CHECK(starts_after(6000, 6010, 1, 0, 1));
    ack();
}

/* SeekL and SeekP take the time a read's own seek takes over that distance.
 * They used to end after 2048 cycles, or four sectors for any far target. */
static void explicit_seeks_use_the_same_time(void) {
    static const int targets[] = { 100, 1500, 60000, 300000 };
    for (uint8_t cmd = 0x15; cmd <= 0x16; cmd++) {
        for (int i = 0; i < 4; i++) {
            setup(); set_mode(0x80);
            setloc(targets[i]);
            command(cmd);
            const int want = pending_rem_cycles();
            CHECK(pending.pending && takes(want, 0, targets[i], 1, 1, 1));
            CHECK(stat_reg & CDSTAT_SEEK);
            ack();
            advance(want - 1);
            CHECK(irq_flag != CDIRQ_COMPLETE);
            advance(1);
            CHECK(irq_flag == CDIRQ_COMPLETE && !(stat_reg & CDSTAT_SEEK));
            ack();
        }
    }
    /* From a stopped motor: the spin-up is paid once, not again by the read. */
    setup(); set_mode(0x80);
    command(0x08); ack(); wait_complete(); ack();
    setloc(5000); command(0x15);
    CHECK(takes(pending_rem_cycles(), 0, 5000, 0, 0, 1));
    ack(); wait_complete(); ack();
    CHECK(stat_reg & CDSTAT_MOTOR);
    setloc(5000); command(0x06);
    CHECK(starts_after(5000, 5000, 1, 0, 1));
    ack();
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

/* With a loading mod on, a seek for data takes no disc time: SeekL/SeekP are
 * answered at once and a read starts with its first sector's own period. Films,
 * XA and CD audio are not loads and keep the drive's time. */
static int s_mod_on;
static int mod_on(void) { return s_mod_on; }
static int seek_time(uint8_t mode, uint8_t cmd, int target) {
    setup(); set_mode(mode);
    setloc(target);
    command(cmd);
    const int rem = pending_rem_cycles();
    CHECK(stat_reg & CDSTAT_MOTOR);
    ack(); wait_complete(); ack();
    CHECK(drive_head_lba == target);
    return rem;
}
static int read_time(uint8_t mode, int target) {
    setup(); set_mode(mode);
    setloc(target); command(0x06);
    const int rem = read_delay;
    ack();
    return rem;
}
static void seeks_in_covered_loads_are_free(void) {
    static const uint8_t media[] = { 0xC0, 0xE0, 0x88, 0xC8 };
    const int period = CDROM_SINGLE_SPEED_SECTOR_CYCLES / 2;
    cdrom_set_loading_mod_query(mod_on);
    for (s_mod_on = 0; s_mod_on < 2; s_mod_on++) {
        for (uint8_t cmd = 0x15; cmd <= 0x16; cmd++) {
            const int t = seek_time(0x80, cmd, 60000);
            CHECK(s_mod_on ? t == CDROM_FREE_SEEK_ANSWER : takes(t, 0, 60000, 1, 1, 1));
            for (int i = 0; i < 4; i++)
                CHECK(takes(seek_time(media[i], cmd, 60000), 0, 60000, 1, 1, 1));
            CHECK(takes(seek_time(0x81, cmd, 60000), 0, 60000, 1, 1, 1));   /* CD audio */
        }
        const int r = read_time(0x80, 60000);
        if (s_mod_on) CHECK(r >= period && r <= period + CDROM_SEEK_SPREAD_CYCLES);
        else CHECK(r > period + CDROM_SEEK_SPREAD_CYCLES);
        for (int i = 0; i < 4; i++)
            CHECK(read_time(media[i], 60000) > period + CDROM_SEEK_SPREAD_CYCLES);
    }
    s_mod_on = 1;                                      /* a stopped motor costs nothing either */
    setup(); set_mode(0x80);
    command(0x08); ack(); wait_complete(); ack();
    setloc(5000); command(0x06);
    CHECK(read_delay >= period && read_delay <= period + CDROM_SEEK_SPREAD_CYCLES);
    ack();

    static int delays[20];                             /* #1149: retries still spread */
    setup(); set_mode(0x80);
    retry_read(delays, 20);
    int same = 0;
    for (int i = 1; i < 20; i++) same += delays[i] == delays[i - 1];
    CHECK(same < 3);
    s_mod_on = 0;
    cdrom_set_loading_mod_query(NULL);

    for (int divisor = 0; divisor <= 32; divisor = divisor ? divisor * 2 : 2) {   /* CD Speed */
        setup(); set_mode(0x80);
        cdrom_set_speed(divisor);
        setloc(60000); command(0x15);
        CHECK(pending_rem_cycles() == CDROM_FREE_SEEK_ANSWER);
        ack(); wait_complete(); ack();
        cdrom_set_speed(1);
    }
    cdrom_set_game_speed(4);                           /* it starts after the BIOS */
    CHECK(takes(seek_time(0x80, 0x15, 60000), 0, 60000, 1, 1, 1));
    cdrom_set_game_speed(1);
}

/* Init resets the pickup to sector 0 in the pause state. */
static void init_resets_the_pickup(void) {
    setup(); set_mode(0x80);
    setloc(20000); command(0x06); ack(); read_sectors(1);
    command(0x0A); ack(); wait_complete(); ack();
    CHECK(drive_head_lba == 0 && drive_paused);
    set_mode(0x80);
    setloc(10); command(0x06);
    CHECK(starts_after(0, 10, 1, 1, 1));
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

/* Issue #1149 at every CD Speed, and in a warm route: a flat fast pace must not
 * give every retry the same time either. The spread is sped up with the disc, so
 * a load gains at most that share of one sector's pace. */
static void fast_retries_spread_too(void) {
    static int delays[RETRIES];
    const int real = CDROM_SINGLE_SPEED_SECTOR_CYCLES / 2;
    for (int divisor = 0; divisor <= 33; divisor = divisor ? divisor * 2 : 1) {
        const int warm = divisor == 32;          /* last round: the route's own pace */
        setup(); set_mode(0x80);
        if (warm) {
            const int lba = 7050;
            cdrom_register_warm_route(16, &lba, 1, 32);
            setloc(16);
        } else {
            cdrom_set_speed(divisor);
        }
        retry_read(delays, 1);
        retry_read(delays, RETRIES);
        CHECK(!warm || s_warm_route_active);
        const int pace = sector_delay_cycles();
        const int most = (int)((int64_t)CDROM_SEEK_SPREAD_CYCLES * pace / real);
        int lo = delays[0], hi = delays[0], same = 0;
        for (int i = 1; i < RETRIES; i++) {
            if (delays[i] < lo) lo = delays[i];
            if (delays[i] > hi) hi = delays[i];
            same += delays[i] == delays[i - 1];
        }
        CHECK(same < 3);
        CHECK(hi - lo > most / 2 && hi - lo <= most + 1);
        if (divisor != 1) CHECK(lo >= pace && hi <= pace + most + 1);
        cdrom_set_speed(1);
        cdrom_warm_route_set_enabled(0);
    }
}

int main(void) {
    the_model();
    far_reads_take_many_frames();
    near_read_from_pause();
    retries_spread_and_replay();
    fast_retries_spread_too();
    far_and_resumed_reads();
    motor_off_and_standby();
    explicit_seeks_use_the_same_time();
    seeks_in_covered_loads_are_free();
    init_resets_the_pickup();
    snapshot_keeps_the_pickup();
    snapshot_keeps_a_pregap_pickup();
    if (failures) { fprintf(stderr, "FAILED (%d)\n", failures); return 1; }
    puts("PASS: CD read seek time follows the drive model and spreads");
    return 0;
}
