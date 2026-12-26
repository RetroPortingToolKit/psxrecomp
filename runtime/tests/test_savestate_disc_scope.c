/* Save states of a game on several discs.
 *
 * A save state restores the drive's registers and buffers, not the image in
 * the drive, and its file name carries the disc it was taken on. This test
 * runs the real savestate.c against a stub serializer and a stub drive:
 *
 *   - the sequence a player runs on a multi-disc game: launch on disc 1,
 *     change to disc 2, save, relaunch on disc 1. The slot shows the disc 2
 *     state, and loading it mounts disc 2 first;
 *   - the mounted disc's own state wins over another disc's;
 *   - the load is refused, and disc 1 stays mounted, when disc 2 cannot be
 *     mounted, when the state is refused after the mount, or when its header
 *     is not this build's. Only a load that changed the machine is undone;
 *   - netplay, and a recorded input replay, see only the mounted disc;
 *   - a player's own load keeps the controllers that are plugged in; a load
 *     for netplay or a replay takes the ones of the state;
 *   - only a player's own load takes a state from another build, and the slot
 *     check gives the same answer;
 *   - a player's save or load waits while the game writes its memory card;
 *   - the BIOS folder is named after the booted image, and its old states
 *     move out of scph1001/ once (PS1B-291).
 *
 *   savestate_disc_scope_test DIR   (DIR must exist; the test works in a
 *                                    subfolder and removes its own files)
 */
#include "../src/savestate.c"

#include <sys/types.h>
#if defined(_WIN32)
#include <sys/utime.h>
#define set_file_time _utime
typedef struct _utimbuf file_times;
#else
#include <utime.h>
#define set_file_time utime
typedef struct utimbuf file_times;
#endif

static int s_fails;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); s_fails++; } } while (0)

#define BIOS_SUM  0x1234ABCDu
#define ENTRY_PC  0x80010008u
#define RESUME_PC 0x80012340u
#define T_OLD 1700000000L
#define T_MID 1701000000L
#define T_NEW 1702000000L

/* ---- stub serializer ------------------------------------------------------ */

static char s_loaded_path[700];
static int  s_load_result = 1;
static int  s_header_ok = 1;
static int  s_rollbacks;
static int  s_refuse_late, s_unfinished; /* refused once the state was applied */
static int  s_hd_live, s_hd_restores;
static const char kExternalState[] = "external state";
static int  s_saves;

int boot_state_save(const CPUState* cpu, uint32_t bios, uint32_t entry, const char* path) {
    (void)cpu; (void)bios; (void)entry; (void)path; s_saves++; return 1;
}
int boot_state_load_checked(const char* path, uint32_t bios, uint32_t entry,
                            CPUState* cpu, BootStateResumeAccept accept) {
    (void)bios; (void)entry; (void)accept;
    snprintf(s_loaded_path, sizeof(s_loaded_path), "%s", path);
    if (s_load_result || s_refuse_late) cpu->pc = RESUME_PC;
    if (s_refuse_late) { s_unfinished = 1; s_hd_live = 0; return 0; }
    return s_load_result;
}
int boot_state_load_buffer_checked(const uint8_t* data, size_t size, uint32_t bios,
                                   uint32_t entry, CPUState* cpu, BootStateResumeAccept accept) {
    if (bios != BIOS_SUM || entry != ENTRY_PC || size != sizeof(kExternalState) - 1 ||
        memcmp(data, kExternalState, size) != 0 || !accept(RESUME_PC)) return 0;
    cpu->pc = RESUME_PC;
    return 1;
}
int boot_state_load_buffer_quiet(const uint8_t* data, size_t size, uint32_t bios,
                                 uint32_t entry, CPUState* cpu) {
    (void)data; (void)size; (void)bios; (void)entry;
    s_rollbacks++;
    s_unfinished = 0;
    cpu->pc = 0x80010000u;
    return 1;
}
int boot_state_load_unfinished(void) { return s_unfinished; }
int boot_state_save_buffer_raw(const CPUState* cpu, uint32_t bios, uint32_t entry,
                               uint8_t** data, size_t* size) {
    (void)cpu; (void)bios; (void)entry;
    *data = (uint8_t*)malloc(1);
    *size = 1;
    return *data != NULL;
}
/* The replay recorder saves its anchors through the checked wrapper. */
int boot_state_save_buffer(const CPUState* cpu, uint32_t bios, uint32_t entry,
                           uint8_t** data, size_t* size) {
    return boot_state_save_buffer_raw(cpu, bios, entry, data, size);
}
int boot_state_check_buffer(const uint8_t* data, size_t size, uint32_t bios,
                            uint32_t entry, char* reason, size_t cap) {
    (void)data; (void)size; (void)bios; (void)entry;
    if (reason && cap) snprintf(reason, cap, "%s", s_header_ok ? "" : "codegen_hash");
    return s_header_ok;
}

static int s_other_build_ok, s_any_build_loads;
int boot_state_check_buffer_any_build(const uint8_t* data, size_t size, uint32_t bios,
                                      uint32_t entry, char* reason, size_t cap) {
    return boot_state_check_buffer(data, size, bios, entry, reason, cap) || s_other_build_ok;
}
int boot_state_load_any_build(const char* path, uint32_t bios, uint32_t entry,
                              CPUState* cpu, BootStateResumeAccept accept) {
    s_any_build_loads++;
    return boot_state_load_checked(path, bios, entry, cpu, accept);
}
int boot_state_resume_pc_portable(uint32_t pc) { return (pc & 0x1FFFFFFFu) - 0x10000u < 0x1F0000u; }

/* ---- stub drive: the mounted disc and the restore mount ------------------- */

static int s_mounted = 1;
static int s_mount_open, s_mount_disc, s_mount_fail;
static int s_begin_calls, s_end_calls;

int cdrom_disc_restore_begin(int disc) {
    s_begin_calls++;
    if (s_mount_fail || s_mount_open) return 0;
    s_mount_open = 1;
    s_mount_disc = disc;
    return 1;
}
void cdrom_disc_restore_end(int keep) {
    s_end_calls++;
    if (!s_mount_open) return;
    s_mount_open = 0;
    if (keep) s_mounted = s_mount_disc;
}
void cdrom_accelerate_after_savestate(void) {}
static int s_pads_kept;
void sio_keep_host_pads(void) { s_pads_kept++; }

/* ---- stub machine and frontend ------------------------------------------- */

static int s_netplay;
static int s_rewind_discards, s_menu_notes, s_loaded_notes;
static int s_notify_failed;
static char s_refusal[200];

int psx_mod_snapshot_ready(void) { return 1; }
/* Input record/replay hooks (input_replay.h); OFF here. */
int g_input_replay_on;
void input_replay_on_state_loaded(int slot, const char *path) { (void)slot; (void)path; }
void input_replay_on_state_saved(int slot, const char *path) { (void)slot; (void)path; }
int psx_netplay_active(void) { return s_netplay; }
int psx_netplay_is_host(void) { return 1; }
int psx_hle_scheduler_enabled(void) { return 1; }
int g_psx_guest_time_frozen;
int psx_mod_function_entry_active(void) { return 0; }
int func_override_active(void) { return 0; }
unsigned psx_snapshot_host_call_depth(void) { return 0; }
int psx_is_dispatchable(uint32_t pc) { return pc != 0; }
uint32_t psx_last_irq_check_pc(void) { return 0; }
uint32_t psx_compiled_irq_resume_pc(void) { return 0; }
uint32_t psx_irq_resume_context_snapshot_pc(void) { return 0; }
uint32_t psx_netplay_rb_sticky_bb_pc(void) { return 0; }
int psx_irq_resume_context_snapshot_safe_at(uint32_t pc) { (void)pc; return 1; }
int psx_irq_resume_context_snapshot_site(void) { return 0; }
void interrupts_resync_after_restore(void) {}
void psx_cycles_resync_after_restore(struct CPUState* cpu) { (void)cpu; }
/* The real one unwinds to the scheduler; here the poll simply returns. */
void psx_scheduler_resume_at(uint32_t pc) { (void)pc; }
uint32_t psx_rewind_discard_history(void) { s_rewind_discards++; return 0; }
void psx_savestate_menu_note_slots_changed(void) { s_menu_notes++; }
void psx_frontend_on_savestate_loaded(void) { s_loaded_notes++; }
void psx_frontend_on_savestate_notify(int load, int slot, int ok) {
    (void)slot;
    if (load && !ok) s_notify_failed++;
}
void psx_frontend_on_savestate_refused(int load, int slot, const char* reason) {
    (void)load; (void)slot;
    snprintf(s_refusal, sizeof(s_refusal), "%s", reason ? reason : "");
}
static int s_card_writing, s_waiting_notes;
int sio_card_write_running(void) { return s_card_writing; }
void psx_frontend_on_savestate_waiting(int load, int slot, const char* reason) {
    (void)load; (void)slot;
    if (reason && reason[0]) s_waiting_notes++;
}
void gpu_get_display_info(GpuDisplayInfo* out) { memset(out, 0, sizeof(*out)); out->disabled = 1; }
uint32_t gpu_display_pixel_argb(const GpuDisplayInfo* di, uint32_t x, uint32_t y) {
    (void)di; (void)x; (void)y; return 0;
}
int gpu_hd_textures_residency_save(uint8_t** data, size_t* size) {
    if (!s_hd_live) return 0;
    *data = (uint8_t*)malloc(1);
    *size = 1;
    return *data != NULL;
}
int gpu_hd_textures_residency_load(const uint8_t* data, size_t size) {
    (void)data; (void)size; s_hd_live = 1; s_hd_restores++; return 1;
}

/* ---- helpers --------------------------------------------------------------- */

static char s_work[600];

static void state_name(int disc, int slot, const char* ext, char* out, size_t cap) {
    char token[16] = "";
    if (disc >= 1) snprintf(token, sizeof(token), "_disc%d", disc);
    snprintf(out, cap, "%s/state_%08X%s_slot%02d.%s", s_work, (unsigned)ENTRY_PC,
             token, slot, ext);
}

static void plant(int disc, int slot, long when) {
    char path[700];
    FILE* f;
    file_times t;
    state_name(disc, slot, "pst", path, sizeof(path));
    f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "cannot write %s\n", path); exit(2); }
    fputs("stub state", f);
    fclose(f);
    t.actime = t.modtime = (time_t)when;
    set_file_time(path, &t);
}

static void plant_thumb(int disc, int slot, uint32_t pixel) {
    char path[700];
    SavestateThumbHeader hdr;
    static uint32_t pixels[SAVESTATE_THUMB_W * SAVESTATE_THUMB_H];
    FILE* f;
    size_t i;
    state_name(disc, slot, "thumb", path, sizeof(path));
    memset(&hdr, 0, sizeof(hdr));
    memcpy(hdr.magic, "PSTH", 4);
    hdr.w = SAVESTATE_THUMB_W;
    hdr.h = SAVESTATE_THUMB_H;
    for (i = 0; i < sizeof(pixels) / sizeof(pixels[0]); i++) pixels[i] = pixel;
    f = fopen(path, "wb");
    if (!f) exit(2);
    fwrite(&hdr, sizeof(hdr), 1, f);
    fwrite(pixels, sizeof(pixels), 1, f);
    fclose(f);
}

static void unplant(int disc, int slot) {
    char path[700];
    state_name(disc, slot, "pst", path, sizeof(path));
    remove(path);
    state_name(disc, slot, "thumb", path, sizeof(path));
    remove(path);
}

/* Launch on `disc` of a set of `count` discs, as main() and the drive do. */
static void launch(int disc, int count) {
    int discs[SAVESTATE_MAX_DISCS];
    int i;
    for (i = 0; i < count; i++) discs[i] = i + 1;
    savestate_set_disc_scope(count > 1 ? disc : 0);
    savestate_set_disc_roster(discs, count);
    savestate_set_cross_disc(1);
    s_mounted = disc;
    s_mount_open = 0;
    s_mount_fail = 0;
    s_netplay = 0;
    s_load_result = 1;
    s_header_ok = 1;
    s_begin_calls = s_end_calls = 0;
    s_rewind_discards = s_menu_notes = s_loaded_notes = 0;
    s_notify_failed = s_rollbacks = 0;
    s_refusal[0] = '\0';
    s_loaded_path[0] = '\0';
}

static int load(CPUState* cpu, int slot) {
    cpu->pc = 0x80010000u;
    if (!savestate_request_load(slot)) return 0;
    savestate_poll(cpu, 0x80010000u);
    return cpu->pc == RESUME_PC;
}

/* ---- tests ------------------------------------------------------------------ */

static void disc_change_then_relaunch(CPUState* cpu) {
    char path[700];
    int64_t when = 0;
    static uint32_t thumb[SAVESTATE_THUMB_W * SAVESTATE_THUMB_H];
    /* Launch on disc 1, change to disc 2 and save to slot 3 (index 2): the
     * drive re-scoped the names, so the file is disc 2's. */
    plant(2, 2, T_NEW);
    plant_thumb(2, 2, 0xFF00FF00u);
    /* Relaunch on disc 1. */
    launch(1, 2);
    CHECK(savestate_slot_disc(2) == 2);
    CHECK(savestate_slot_exists(2));
    CHECK(savestate_slot_mtime(2, &when) && when == T_NEW);
    CHECK(savestate_read_thumb(2, thumb, SAVESTATE_THUMB_W, SAVESTATE_THUMB_H) &&
          thumb[0] == 0xFF00FF00u);
    CHECK(savestate_slot_disc(5) == 0 && !savestate_slot_exists(5));
    {
        char reason[160]; uint8_t* current=NULL; size_t size=0;
        CHECK(savestate_slot_compatible(2,reason,sizeof(reason)));
        CHECK(!savestate_read_slot(2,&current,&size)); /* public read stays current-disc */
        free(current);
    }

    CHECK(load(cpu, 2));
    CHECK(s_begin_calls == 1 && s_end_calls == 1 && s_mounted == 2);
    CHECK(strstr(s_loaded_path, "_disc2_slot02.pst") != NULL);
    CHECK(savestate_disc_scope() == 2);
    CHECK(s_rewind_discards == 1 && s_menu_notes == 1 && s_loaded_notes == 1);
    CHECK(s_rollbacks == 0 && !s_notify_failed);
    /* What is saved next is named for the disc now in the drive. */
    CHECK(savestate_slot_path(2, path, sizeof(path)) && strstr(path, "_disc2_slot02.pst"));
    unplant(2, 2);
}

static void host_side_of_a_load(CPUState* cpu) {
    const uint8_t* blob = (const uint8_t*)kExternalState;
    plant(0, 3, T_NEW);
    launch(1, 1);
    s_pads_kept = 0;
    CHECK(load(cpu, 3) && s_pads_kept == 1);
    s_load_result = 0;
    CHECK(!load(cpu, 3) && s_pads_kept == 1);
    s_load_result = 1;
    g_input_replay_on = 1;
    CHECK(load(cpu, 3) && s_pads_kept == 1);
    g_input_replay_on = 0;
    cpu->pc = 0x80010000u;
    CHECK(savestate_request_load_protocol(3));
    savestate_poll(cpu, cpu->pc);
    CHECK(cpu->pc == RESUME_PC && s_pads_kept == 1);
    CHECK(load(cpu, 3) && s_pads_kept == 2);
    cpu->pc = 0x80010000u;
    CHECK(savestate_request_load_blob_protocol(blob, sizeof(kExternalState) - 1));
    savestate_poll(cpu, cpu->pc);
    CHECK(cpu->pc == RESUME_PC && s_pads_kept == 2);
    unplant(0, 3);
}

static void nonidentity_program_tokens(CPUState* cpu) {
    const int tokens[2]={2,4};
    plant(4,7,T_NEW);
    launch(1,2);
    savestate_set_disc_scope(2);
    savestate_set_disc_roster(tokens,2);
    CHECK(savestate_slot_disc(7)==4);
    CHECK(load(cpu,7));
    CHECK(s_mounted==2 && s_mount_disc==2 && savestate_disc_scope()==4);
    launch(1,2);
    savestate_set_disc_scope(2);
    savestate_set_disc_roster(tokens,2);
    s_load_result=0;
    CHECK(!load(cpu,7));
    CHECK(s_mounted==1 && s_mount_disc==2 && savestate_disc_scope()==2);
    CHECK(s_rollbacks==0 && s_rewind_discards==0);
    unplant(4,7);
}

static void own_disc_wins(CPUState* cpu) {
    plant(1, 4, T_OLD);
    plant(2, 4, T_NEW);
    launch(1, 2);
    CHECK(savestate_slot_disc(4) == 1);
    CHECK(load(cpu, 4));
    CHECK(s_begin_calls == 0 && s_mounted == 1 && savestate_disc_scope() == 1);
    CHECK(strstr(s_loaded_path, "_disc1_slot04.pst") != NULL);
    CHECK(s_rewind_discards == 0);
    unplant(1, 4);
    unplant(2, 4);
}

static void newest_other_disc(void) {
    plant(2, 5, T_OLD);
    plant(3, 5, T_MID);
    launch(1, 3);
    CHECK(savestate_slot_disc(5) == 3);
    launch(3, 3);
    CHECK(savestate_slot_disc(5) == 3);      /* disc 3's own state */
    unplant(2, 5);
    unplant(3, 5);
}

static void refusals_keep_the_disc(CPUState* cpu) {
    plant(2, 6, T_NEW);

    /* Disc 2 cannot be mounted. */
    launch(1, 2);
    s_mount_fail = 1;
    CHECK(!load(cpu, 6));
    CHECK(s_mounted == 1 && savestate_disc_scope() == 1 && s_end_calls == 0);
    CHECK(strstr(s_refusal, "needs disc 2") != NULL);
    CHECK(s_rollbacks == 0 && s_rewind_discards == 0);

    /* Disc 2 mounts, then the state is refused: disc 1 goes back. */
    launch(1, 2);
    s_load_result = 0;
    CHECK(!load(cpu, 6));
    CHECK(s_begin_calls == 1 && s_end_calls == 1 && s_mounted == 1);
    CHECK(savestate_disc_scope() == 1 && s_rewind_discards == 0);
    CHECK(s_notify_failed == 1 && s_rollbacks == 0);

    /* Refused once it is applied: the machine and its replacement pictures
     * go back to what they were. */
    launch(1, 2);
    s_refuse_late = s_hd_live = 1;
    s_hd_restores = 0;
    CHECK(!load(cpu, 6));
    CHECK(s_rollbacks == 1 && cpu->pc == 0x80010000u && s_mounted == 1);
    CHECK(s_hd_live && s_hd_restores == 1);
    s_refuse_late = s_hd_live = 0;

    /* Not a state of this build: nothing is mounted, and the player is told. */
    launch(1, 2);
    s_header_ok = 0;
    s_refusal[0] = '\0';
    CHECK(!load(cpu, 6));
    CHECK(s_begin_calls == 0 && s_mounted == 1 && s_notify_failed == 0);
    CHECK(strstr(s_refusal, "does not fit this version") != NULL);
    unplant(2, 6);
}

static void mounted_disc_only(void) {
    plant(2, 7, T_NEW);
    launch(1, 2);
    s_netplay = 1;
    CHECK(savestate_slot_disc(7) == 0 && !savestate_slot_exists(7));
    s_netplay = 0;
    savestate_set_cross_disc(0);               /* a recorded replay plays */
    CHECK(savestate_slot_disc(7) == 0 && !savestate_slot_exists(7));
    savestate_set_cross_disc(1);
    CHECK(savestate_slot_disc(7) == 2);
    unplant(2, 7);
}

static void single_disc_unchanged(void) {
    char path[700];
    plant(0, 8, T_NEW);
    launch(1, 1);
    CHECK(savestate_slot_disc(8) == 0);
    CHECK(savestate_slot_exists(8));
    CHECK(savestate_slot_path(8, path, sizeof(path)) &&
          strstr(path, "/state_80010008_slot08.pst"));
    unplant(0, 8);
}

static void file_load_preserves_slot(CPUState* cpu) {
    char path[700];
    uint8_t* slot = NULL;
    size_t slot_size = 0;
    launch(1, 1);
    plant(0, 0, T_NEW);
    snprintf(path, sizeof(path), "%s/external.pst", s_work);
    FILE* f = fopen(path, "wb");
    if (!f) exit(2);
    fputs(kExternalState, f);
    fclose(f);

    CHECK(savestate_request_load_file_quiet(path));
    CHECK(savestate_pending() && s_load_blob_quiet);
    CHECK(s_load_blob_len == sizeof(kExternalState) - 1 &&
          !memcmp(s_load_blob, kExternalState, sizeof(kExternalState) - 1));
    savestate_poll(cpu, 0x80010000u);
    CHECK(!savestate_pending() && savestate_take_load_completed() && cpu->pc == RESUME_PC);
    CHECK(savestate_read_slot(0, &slot, &slot_size) && slot_size == 10 &&
          !memcmp(slot, "stub state", 10));
    free(slot);

    s_header_ok = 0;
    CHECK(!savestate_request_load_file_quiet(path) && !savestate_pending());
    s_header_ok = 1;
    CHECK(remove(path) == 0);
    CHECK(!savestate_request_load_file_quiet(path) && !savestate_pending());
    unplant(0, 0);
}

static void state_from_another_build(CPUState* cpu) {
    char reason[160];
    double start;
    plant(2, 6, T_NEW);

    /* A player's load takes it, disc change included, and the menu says so. */
    launch(1, 2);
    s_header_ok = 0;
    s_other_build_ok = 1;
    s_any_build_loads = 0;
    CHECK(savestate_slot_compatible(6, reason, sizeof(reason)));
    CHECK(load(cpu, 6) && s_any_build_loads == 1 && s_mounted == 2);

    /* One that does not fit is refused by both, before the disc changes. */
    launch(1, 2);
    s_header_ok = s_other_build_ok = 0;
    CHECK(!savestate_slot_compatible(6, reason, sizeof(reason)));
    CHECK(!load(cpu, 6) && s_mounted == 1 && s_begin_calls == 0);

    /* Netplay and a recording ask for this exact build. */
    s_other_build_ok = 1;
    s_any_build_loads = 0;
    g_input_replay_on = 1;
    CHECK(!savestate_slot_compatible(6, reason, sizeof(reason)));
    CHECK(!load(cpu, 6) && s_any_build_loads == 0);
    g_input_replay_on = 0;
    CHECK(savestate_request_load(6));       /* an earlier request leaves no trace */
    s_load_pending = -1;
    s_netplay = 1;
    CHECK(!savestate_slot_compatible(6, reason, sizeof(reason)));
    CHECK(savestate_request_load_protocol(6) && !load_any_build());
    s_netplay = 0;
    CHECK(!load_any_build());
    s_load_pending = -1;
    g_psx_savestate_pending = 0;
    unplant(2, 6);

    /* A save inside the BIOS waits for game code, but not for long. */
    launch(1, 1);
    s_saves = 0;
    CHECK(savestate_request_save(1));
    cpu->pc = 0xBFC01000u;
    savestate_poll(cpu, cpu->pc);
    CHECK(s_saves == 0 && savestate_pending());
    cpu->pc = 0x80012000u;
    savestate_poll(cpu, cpu->pc);
    CHECK(s_saves == 1 && !savestate_pending());

    CHECK(savestate_request_save(1));
    cpu->pc = 0xBFC01000u;
    start = savestate_mono_ms();
    while (savestate_pending()) savestate_poll(cpu, cpu->pc);
    CHECK(s_saves == 2 && savestate_mono_ms() - start >= 499.0);
}

static int s_checkpoints;
static void take_checkpoint(const CPUState* snap, uint32_t bios, uint32_t entry) {
    (void)snap; (void)bios; (void)entry;
    s_checkpoints++;
}

/* A state between two sectors of the game's own save would tear that save. */
static void card_write_finishes_first(CPUState* cpu) {
    char json[256];
    launch(1, 1);
    plant(0, 9, T_NEW);
    s_saves = s_waiting_notes = 0;
    s_card_writing = 1;
    CHECK(!load(cpu, 9) && savestate_pending() && !s_loaded_path[0]);
    savestate_status_json(json, sizeof(json));
    CHECK(strstr(json, "\"wait\":\"card_write\"") != NULL);
    CHECK(strstr(json, "\"pending\":1") != NULL && !g_psx_savestate_pending);  /* the game keeps its speed */
    CHECK(savestate_request_save(1));
    savestate_poll(cpu, cpu->pc);
    savestate_poll(cpu, cpu->pc);
    CHECK(s_saves == 0 && s_save_pending == 1 && s_load_pending == 9);
    CHECK(s_waiting_notes == 2);               /* once for each request */
    CHECK(!g_psx_savestate_pending);
    s_card_writing = 0;
    savestate_poll(cpu, cpu->pc);
    CHECK(s_saves == 1 && s_loaded_path[0] && cpu->pc == RESUME_PC && !savestate_pending());

    /* Netplay, recordings, anchors and checkpoints keep their exact moment. */
    s_card_writing = 1;
    s_netplay = 1;
    s_saves = 0;
    CHECK(savestate_request_save_protocol(1));
    savestate_poll(cpu, cpu->pc);
    CHECK(s_saves == 1);
    s_netplay = 0;
    g_input_replay_on = 1;
    CHECK(load(cpu, 9));
    g_input_replay_on = 0;
    CHECK(savestate_request_load_blob_quiet(kExternalState, sizeof(kExternalState) - 1));
    savestate_poll(cpu, cpu->pc);
    CHECK(!savestate_pending() && savestate_take_load_completed());
    s_checkpoints = 0;
    CHECK(savestate_request_save(1) && savestate_request_checkpoint(take_checkpoint));
    savestate_poll(cpu, cpu->pc);
    CHECK(s_checkpoints == 1 && s_saves == 1 && savestate_pending());
    s_card_writing = 0;
    savestate_poll(cpu, cpu->pc);
    CHECK(s_saves == 2 && !savestate_pending());
    unplant(0, 9);
}

/* PS1B-291: the BIOS folder is named after the booted image, and that image's
 * older build snapshots stay untouched in the old folder. */
static void plant_header(const char* path, uint32_t cksum) {
    uint8_t hdr[16];
    uint32_t words[3];
    int i;
    FILE* f;
    words[0] = BOOT_STATE_MAGIC;
    words[1] = BOOT_STATE_VERSION;
    words[2] = cksum;
    for (i = 0; i < 12; ++i) hdr[i] = (uint8_t)(words[i / 4] >> ((i % 4) * 8));
    memset(hdr + 12, 0, 4);
    f = fopen(path, "wb");
    if (!f) { CHECK(!"cannot plant a header"); return; }
    fwrite(hdr, 1, sizeof(hdr), f);
    fclose(f);
}

static int bios_file_exists(const char* path) {
    FILE* f = fopen(path, "rb");
    if (f) fclose(f);
    return f != NULL;
}

static void bios_folder_named_after_image(void) {
    char token[32], root[700], dir[720], a[800], b[800], c[800], other[800];
    char current[800];
    const char* sd;
    size_t sl;

    savestate_bios_token_for_image("SCPH-5552", 0, token, sizeof(token));
    CHECK(strcmp(token, "scph5552") == 0);
    savestate_bios_token_for_image("SCPH-1001", 0, token, sizeof(token));
    CHECK(strcmp(token, "scph1001") == 0);
    savestate_bios_token_for_image("SCPH-5500", 0, token, sizeof(token));
    CHECK(strcmp(token, "scph5500") == 0);
    savestate_bios_token_for_image("SCPH-5552", 1, token, sizeof(token));
    CHECK(strcmp(token, "openbios") == 0);
    savestate_bios_token_for_image(NULL, 0, token, sizeof(token));
    CHECK(strcmp(token, "scph1001") == 0);
    savestate_bios_token_for_image("", 0, token, sizeof(token));
    CHECK(strcmp(token, "scph1001") == 0);

    snprintf(root, sizeof(root), "%s/bios_token", s_work);
    savestate_set_disc_scope(0);
    savestate_set_disc_roster(NULL, 0);
    /* An earlier build: every retail state under scph1001/. */
    savestate_configure(root, BIOS_SUM, ENTRY_PC, "scph1001", 0);
    snprintf(dir, sizeof(dir), "%s/scph1001", root);
    snprintf(a, sizeof(a), "%s/state_%08X_slot00.pst", dir, (unsigned)ENTRY_PC);
    snprintf(b, sizeof(b), "%s/state_%08X_slot00.thumb", dir, (unsigned)ENTRY_PC);
    snprintf(c, sizeof(c), "%s/state_%08X_disc2_slot03.pst", dir, (unsigned)ENTRY_PC);
    snprintf(other, sizeof(other), "%s/state_%08X_slot01.pst", dir, (unsigned)ENTRY_PC);
    plant_header(a, BIOS_SUM);
    plant_header(b, 0);               /* thumb: no header, moves with its state */
    plant_header(c, BIOS_SUM);
    plant_header(other, 0x0BADF00Du); /* another image's state: stays */

    savestate_configure(root, BIOS_SUM, ENTRY_PC, "scph5552", 0);
    sd = savestate_dir();
    sl = strlen(sd);
    CHECK(sl > 9 && strcmp(sd + sl - 9, "/scph5552") == 0);
    snprintf(current, sizeof(current), "%s/scph5552/state_%08X_slot00.pst", root, (unsigned)ENTRY_PC);
    CHECK(!bios_file_exists(current));
    CHECK(bios_file_exists(a) && bios_file_exists(b));
    CHECK(bios_file_exists(c) && bios_file_exists(other));
    remove(a); remove(b); remove(c); remove(other);

}

int main(int argc, char** argv) {
    CPUState cpu;
    if (argc < 2) {
        fprintf(stderr, "usage: savestate_disc_scope_test DIR\n");
        return 2;
    }
    snprintf(s_work, sizeof(s_work), "%s/savestate_disc_scope", argv[1]);
    ensure_dir(s_work);
    memset(&cpu, 0, sizeof(cpu));
    /* The real configure; an empty BIOS token keeps the folder as given. */
    savestate_configure(s_work, BIOS_SUM, ENTRY_PC, NULL, 0);
    CHECK(savestate_set_content_scope(NULL));

    disc_change_then_relaunch(&cpu);
    own_disc_wins(&cpu);
    host_side_of_a_load(&cpu);
    nonidentity_program_tokens(&cpu);
    newest_other_disc();
    refusals_keep_the_disc(&cpu);
    mounted_disc_only();
    single_disc_unchanged();
    file_load_preserves_slot(&cpu);
    state_from_another_build(&cpu);
    card_write_finishes_first(&cpu);
    bios_folder_named_after_image();

    if (s_fails) {
        fprintf(stderr, "savestate_disc_scope_test: %d check(s) failed\n", s_fails);
        return 1;
    }
    puts("savestate_disc_scope_test: cross-disc slot lookup, mount, refusals and scope passed");
    return 0;
}
