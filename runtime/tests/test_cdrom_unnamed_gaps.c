/* One made-up disc, mounted with a cue that names its gaps (INDEX 00) and with
 * a copy that does not: GetlocP, GetTN, GetTD, the play reports, the samples
 * and the track end must be the same. Production cdrom.c and image reader.
 */
#include "../src/cdrom.c"
#include "cdrom_test_latency.h"

uint64_t psx_cycle_count, s_frame_count;
uint32_t i_stat, g_debug_current_func_addr, g_debug_last_store_pc;
uint32_t debug_guest_ra(void) { return 0; }
void psx_irq_raise(uint32_t a, uint32_t b) { (void)b; i_stat |= 1u << a; }
void event_ring_record(uint16_t a, uint8_t b) { (void)a; (void)b; }
void event_ring_record_aux(uint16_t a, uint8_t b, uint32_t c) { (void)a; (void)b; (void)c; }
void audio_trace_event(uint16_t a, uint32_t b, uint32_t c) { (void)a; (void)b; (void)c; }
uint32_t interrupts_get_cycles_since_vblank(void) { return 0; }
int dma_cdrom_transfer_active(void) { return 0; }
void spu_cd_audio_reset(void) {}
int psx_netplay_active(void) { return 0; }
int psx_netplay_cd_bisect_active(void) { return 0; }
int psx_netplay_is_resimulating(void) { return 0; }
uint32_t psx_netplay_sim_tick(void) { return 0; }
void savestate_set_disc_scope(int disc) { (void)disc; }
uint64_t host_span_begin(void) { return 0; }
void host_span_end(int kind, uint64_t t0, uint32_t arg) { (void)kind; (void)t0; (void)arg; }
int mod_runtime_cdda_track_count(void) { return 0; }
uint32_t mod_runtime_cdda_track_start(int track) { (void)track; return 0; }
int mod_runtime_read_cdda_sector(uint32_t lba, uint8_t *b, uint32_t n, uint32_t *src) {
    (void)lba; (void)b; (void)n; (void)src; return 0;
}
uint32_t mod_runtime_disc_extent_start(void) { return 0; }
uint32_t mod_runtime_disc_sector_count(uint32_t n) { return n; }
int mod_runtime_read_disc_extent(uint32_t lba, int raw, uint8_t *b, uint32_t n) {
    (void)lba; (void)raw; (void)b; (void)n; return 0;
}
void mod_runtime_patch_disc_sector(uint32_t lba, int raw, uint8_t *b, uint32_t n) {
    (void)lba; (void)raw; (void)b; (void)n;
}

#define BIN "cdrom_unnamed_gaps_test.bin"
#define CUE "cdrom_unnamed_gaps_test.cue"
#define SECTORS 1100

/* Everything the guest gets, in order. */
static uint8_t seen[2][1 << 22];
static size_t seen_size[2];
static int run;
static void note(const void *data, size_t size) {
    if (seen_size[run] + size > sizeof seen[run]) { fprintf(stderr, "FAIL: record full\n"); exit(1); }
    memcpy(seen[run] + seen_size[run], data, size);
    seen_size[run] += size;
}
void spu_cd_audio_push(const int16_t *pcm, int frames) { (void)frames; note(pcm, 4); }

static void answer(void) {
    uint8_t byte = irq_flag;
    note(&byte, 1);
    while (response_read < response_count) { byte = cdrom_read(0x1f801801); note(&byte, 1); }
    cdrom_write(0x1f801800,1); cdrom_write(0x1f801803,0x1f);
    cdrom_write(0x1f801800,0);
}
static void command(uint8_t c) {
    cdrom_write(0x1f801800,0); cdrom_write(0x1f801801,c); finish_command_latency();
    answer();
}
static void param(int value) { cdrom_write(0x1f801800,0); cdrom_write(0x1f801802,(uint8_t)value); }
static void setloc(int lba) {
    int m, s, f;
    lba_to_msf(lba, 150, &m, &s, &f);
    param(bin_to_bcd(m)); param(bin_to_bcd(s)); param(bin_to_bcd(f));
    command(0x02);
}
/* Data 0..299, gap, track 2 at 450..599, gap, track 3 at 750..899, gap, track 4. */
static int write_disc(void) {
    static uint8_t sector[RAW_SECTOR_SIZE];
    FILE *f = fopen(BIN, "wb");
    if (!f) return 0;
    for (int i = 0; i < SECTORS; i++) {
        const int gap = i >= 300 && (i - 300) % 300 < 150;
        memset(sector, gap ? 0 : 1 + i % 200, sizeof sector);
        if (fwrite(sector, 1, sizeof sector, f) != sizeof sector) { fclose(f); return 0; }
    }
    return fclose(f) == 0;
}
static int write_cue(int named) {
    FILE *f = fopen(CUE, "w");
    if (!f) return 0;
    fputs("FILE \"" BIN "\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n", f);
    for (int t = 2; t <= 4; t++) {
        const int start = 300 * t - 150;
        fprintf(f, "  TRACK %02d AUDIO\n", t);
        if (named) fprintf(f, "    INDEX 00 00:%02d:%02d\n", (start - 150) / 75, (start - 150) % 75);
        fprintf(f, "    INDEX 01 00:%02d:%02d\n", start / 75, start % 75);
    }
    return fclose(f) == 0;
}
static void play(int mode, int lba, int sectors) {
    param(mode); command(0x0E);
    setloc(lba); command(0x03);
    for (int i = 0; i < sectors; i++) {
        psx_cycle_count += CDROM_SINGLE_SPEED_SECTOR_CYCLES;
        cdrom_advance(CDROM_SINGLE_SPEED_SECTOR_CYCLES);
        answer();
        command(0x11);
    }
    note(&cdda_playing, sizeof cdda_playing);
    command(0x09); answer();
}
static void drive(void) {
    cdrom_init(CUE);
    if (!iso_handle) { fprintf(stderr, "FAIL: the test disc does not mount\n"); exit(1); }
    command(0x13);
    for (int t = 0; t <= 4; t++) { param(t); command(0x14); }
    for (int lba = 0; lba < SECTORS; lba += 7) {
        setloc(lba); command(0x16);
        for (int i = 0; i < 4000 && irq_flag != CDIRQ_COMPLETE; i++) {
            psx_cycle_count += 1000; cdrom_advance(1000);
        }
        answer(); command(0x11);
    }
    play(0x04, 440, 400);   /* reports, across a gap into the next track */
    play(0x06, 520, 200);   /* reports and autopause at the track end */
    play(0x02, 310, 400);   /* autopause, started inside a gap */
    iso_close(iso_handle);
    iso_handle = NULL;
}

int main(void) {
    int failed = 0;
    if (!write_disc()) { fprintf(stderr, "FAIL: cannot write the test disc\n"); return 1; }
    for (run = 0; run < 2; run++) {
        if (!write_cue(run == 0)) { fprintf(stderr, "FAIL: cannot write the cue\n"); return 1; }
        psx_cycle_count = 0;
        drive();
    }
    size_t at = 0;
    while (at < seen_size[0] && at < seen_size[1] && seen[0][at] == seen[1][at]) at++;
    if (seen_size[0] != seen_size[1] || at != seen_size[0]) {
        fprintf(stderr, "FAIL: the two cues differ at byte %zu of %zu / %zu\n", at, seen_size[0], seen_size[1]);
        failed = 1;
    }
    remove(CUE); remove(BIN);
    if (!failed) printf("CD cue without gap lines: ALL PASS (%zu bytes alike)\n", seen_size[0]);
    return failed;
}
