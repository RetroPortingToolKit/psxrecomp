/* GetlocP names the track, index and relative time of the pickup, playing or
 * not. Synthetic cue with the real image reader; no BIOS/game data.
 * Includes the production unit and drives it through its real MMIO API.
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
void savestate_set_disc_scope(int disc) { (void)disc; }
uint64_t host_span_begin(void) { return 0; }
void host_span_end(int kind, uint64_t t0, uint32_t arg) { (void)kind; (void)t0; (void)arg; }

/* A mod's CD-DA playlist: its track 2 starts at LBA 150, among the data. */
static int playlist;
int mod_runtime_cdda_track_count(void) { return playlist ? 2 : 0; }
uint32_t mod_runtime_cdda_track_start(int track) { return track == 0 ? 400u : track == 2 ? 150u : 0u; }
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

#define BIN "cdrom_getlocp_track_test.bin"
#define CUE "cdrom_getlocp_track_test.cue"

static void ack(void) {
    cdrom_write(0x1f801800,1); cdrom_write(0x1f801803,0x1f);
    cdrom_write(0x1f801800,0);
}
static void command(uint8_t c) {
    cdrom_write(0x1f801800,0); cdrom_write(0x1f801801,c); finish_command_latency();
}
static void setloc(int lba) {
    int m, s, f;
    lba_to_msf(lba, 150, &m, &s, &f);
    cdrom_write(0x1f801800,0);
    cdrom_write(0x1f801802,bin_to_bcd(m));
    cdrom_write(0x1f801802,bin_to_bcd(s));
    cdrom_write(0x1f801802,bin_to_bcd(f));
    command(0x02); ack();
}
static void seekp(int lba) {
    setloc(lba);
    command(0x16); ack();
    for (int i = 0; i < 4000 && irq_flag != CDIRQ_COMPLETE; i++) {
        psx_cycle_count += 1000; cdrom_advance(1000);
    }
    ack();
}
static void expect(const char *what, int track, int index, int rel, int lba) {
    int m, s, f;
    uint8_t want[8];
    want[0] = bin_to_bcd(track); want[1] = (uint8_t)index;
    lba_to_msf(rel, 0, &m, &s, &f);
    want[2] = bin_to_bcd(m); want[3] = bin_to_bcd(s); want[4] = bin_to_bcd(f);
    lba_to_msf(lba, 150, &m, &s, &f);
    want[5] = bin_to_bcd(m); want[6] = bin_to_bcd(s); want[7] = bin_to_bcd(f);
    command(0x11);
    if (irq_flag != CDIRQ_ACK || response_count - response_read != 8) {
        fprintf(stderr, "FAIL %s: GetlocP is not an eight-byte INT3\n", what);
        failures++; ack(); return;
    }
    for (int i = 0; i < 8; i++) {
        uint8_t got = cdrom_read(0x1f801801);
        if (got != want[i]) {
            fprintf(stderr, "FAIL %s, byte %d: %02X != %02X\n", what, i, got, want[i]);
            failures++;
        }
    }
    ack();
}

/* Data 0..299, track 2 with INDEX 00 at 300 and INDEX 01 at 450, track 3 at
 * 600 without a pregap, end at 700. */
static int write_disc(void) {
    static uint8_t sector[RAW_SECTOR_SIZE];
    FILE *f = fopen(BIN, "wb");
    if (!f) return 0;
    for (int i = 0; i < 700; i++)
        if (fwrite(sector, 1, sizeof sector, f) != sizeof sector) { fclose(f); return 0; }
    fclose(f);
    f = fopen(CUE, "w");
    if (!f) return 0;
    fputs("FILE \"" BIN "\" BINARY\n"
          "  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n"
          "  TRACK 02 AUDIO\n    INDEX 00 00:04:00\n    INDEX 01 00:06:00\n"
          "  TRACK 03 AUDIO\n    INDEX 01 00:08:00\n", f);
    fclose(f);
    return 1;
}

int main(void) {
    if (!write_disc()) { fprintf(stderr, "FAIL: cannot write the test disc\n"); return 1; }
    cdrom_init(CUE);
    if (!iso_handle) { fprintf(stderr, "FAIL: the test disc does not mount\n"); return 1; }

    /* Nothing sought yet: the position is still 00:00:00, in front of LBA 0. */
    expect("power-on", 1, 1, 0, -150);

    seekp(200); expect("data", 1, 1, 200, 200);
    seekp(299); expect("last data sector", 1, 1, 299, 299);
    seekp(300); expect("first pregap sector", 2, 0, 150, 300);
    seekp(449); expect("last pregap sector", 2, 0, 1, 449);
    seekp(450); expect("start of track 2", 2, 1, 0, 450);
    seekp(610); expect("inside track 3", 3, 1, 10, 610);

    /* Playing from the pregap: the same answer. */
    setloc(400); command(0x03); ack();
    if (!cdda_playing) { fprintf(stderr, "FAIL: Play did not start\n"); failures++; }
    expect("playing in the pregap", 2, 0, 50, 400);
    setloc(460); command(0x03); ack();
    expect("playing in track 2", 2, 1, 10, 460);
    command(0x09); ack();

    /* A mod's playlist does not move the data track. */
    playlist = 1;
    seekp(200); expect("data with a playlist", 1, 1, 200, 200);

    iso_close(iso_handle);
    iso_handle = NULL;
    remove(CUE); remove(BIN);
    if (failures) { fprintf(stderr, "FAILED (%d)\n", failures); return 1; }
    puts("CD GetlocP track and index: ALL PASS");
    return 0;
}
