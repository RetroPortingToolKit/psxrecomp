/* White-box policy coverage against the real user/protocol request handlers.
 * Device/serializer stubs must never be reached; no slot files are written. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include "../src/savestate.c"

static int refusals;
static char refusal_reason[128];
static int snapshot_ready = 1;
static int context_safe = 1;
int psx_mod_snapshot_ready(void) { return snapshot_ready; }
int sio_card_write_running(void) { return 0; }
void psx_frontend_on_savestate_waiting(int load, int slot, const char* reason) {
    (void)load; (void)slot; (void)reason; assert(0);
}
void psx_frontend_on_savestate_refused(int load, int slot, const char* reason) {
    (void)load; (void)slot;
    ++refusals;
    snprintf(refusal_reason, sizeof(refusal_reason), "%s", reason);
}
/* Input record/replay hooks (input_replay.h); OFF here. */
int g_input_replay_on;
void input_replay_on_state_loaded(int slot, const char *path) { (void)slot; (void)path; }
void input_replay_on_state_saved(int slot, const char *path) { (void)slot; (void)path; }
int psx_netplay_active(void) { return 0; }
int psx_netplay_is_host(void) { return 1; }
int psx_hle_scheduler_enabled(void) { return 1; }
static int mod_callback, override_callback;
static unsigned host_depth;
int g_psx_guest_time_frozen;
int psx_mod_function_entry_active(void) { return mod_callback; }
int func_override_active(void) { return override_callback; }
unsigned psx_snapshot_host_call_depth(void) { return host_depth; }
int psx_is_dispatchable(uint32_t pc) { return pc != 0; }
uint32_t psx_last_irq_check_pc(void) { return 0; }
uint32_t psx_compiled_irq_resume_pc(void) { return 0; }
uint32_t psx_irq_resume_context_snapshot_pc(void) { return 0; }
uint32_t psx_netplay_rb_sticky_bb_pc(void) { return 0; }
int psx_irq_resume_context_snapshot_safe_at(uint32_t pc) { (void)pc; return context_safe; }
int psx_irq_resume_context_snapshot_site(void) { return 0; }
void interrupts_resync_after_restore(void) { assert(0); }
void psx_cycles_resync_after_restore(struct CPUState* cpu) { (void)cpu; assert(0); }
void cdrom_accelerate_after_savestate(void) { assert(0); }
void sio_keep_host_pads(void) { assert(0); }
int cdrom_disc_restore_begin(int disc) { (void)disc; assert(0); return 0; }
void cdrom_disc_restore_end(int keep) { (void)keep; assert(0); }
uint32_t psx_rewind_discard_history(void) { assert(0); return 0; }
void psx_savestate_menu_note_slots_changed(void) { assert(0); }
void psx_scheduler_resume_at(uint32_t pc) { (void)pc; assert(0); }
void psx_frontend_on_savestate_loaded(void) { assert(0); }
void psx_frontend_on_savestate_notify(int load, int slot, int ok) {
    (void)load; (void)slot; (void)ok; assert(0);
}
void gpu_get_display_info(GpuDisplayInfo* out) { (void)out; assert(0); }
int gpu_hd_textures_residency_save(uint8_t **data, size_t *size) {
    (void)data; (void)size; assert(0); return 0;
}
int gpu_hd_textures_residency_load(const uint8_t *data, size_t size) {
    (void)data; (void)size; assert(0); return 0;
}
uint32_t gpu_display_pixel_argb(const GpuDisplayInfo* out, uint32_t x, uint32_t y) {
    (void)out; (void)x; (void)y; assert(0); return 0;
}
int boot_state_save(const CPUState* cpu, uint32_t bios, uint32_t entry, const char* path) {
    (void)cpu; (void)bios; (void)entry; (void)path; assert(0); return 0;
}
int boot_state_load_checked(const char* path, uint32_t bios, uint32_t entry,
                           CPUState* cpu, BootStateResumeAccept accept) {
    (void)path; (void)bios; (void)entry; (void)cpu; (void)accept; assert(0); return 0;
}
int boot_state_load_buffer_checked(const uint8_t* data, size_t size, uint32_t bios,
                            uint32_t entry, CPUState* cpu, BootStateResumeAccept accept) {
    (void)data; (void)size; (void)bios; (void)entry; (void)cpu; (void)accept; assert(0); return 0;
}
int boot_state_load_buffer_quiet(const uint8_t* data, size_t size, uint32_t bios,
                                 uint32_t entry, CPUState* cpu) {
    (void)data; (void)size; (void)bios; (void)entry; (void)cpu; assert(0); return 0;
}
int boot_state_load_unfinished(void) { assert(0); return 0; }
int boot_state_save_buffer(const CPUState* cpu, uint32_t bios, uint32_t entry,
                           uint8_t** data, size_t* size) {
    (void)cpu; (void)bios; (void)entry; (void)data; (void)size; assert(0); return 0;
}
int boot_state_save_buffer_raw(const CPUState* cpu, uint32_t bios, uint32_t entry,
                                uint8_t** data, size_t* size) {
    (void)cpu; (void)bios; (void)entry; (void)data; (void)size; assert(0); return 0;
}
int boot_state_check_buffer(const uint8_t* data, size_t size, uint32_t bios,
                             uint32_t entry, char* reason, size_t cap) {
    (void)data; (void)size; (void)bios; (void)entry; (void)reason; (void)cap;
    assert(0); return 0;
}

int boot_state_check_buffer_any_build(const uint8_t* data, size_t size, uint32_t bios,
                                      uint32_t entry, char* reason, size_t cap) {
    return boot_state_check_buffer(data, size, bios, entry, reason, cap);
}
int boot_state_load_any_build(const char* path, uint32_t bios, uint32_t entry,
                              CPUState* cpu, BootStateResumeAccept accept) {
    return boot_state_load_checked(path, bios, entry, cpu, accept);
}
int boot_state_resume_pc_portable(uint32_t pc) { (void)pc; return 1; }

static int checkpoint_calls;
static uint32_t checkpoint_pc;
static void checkpoint_probe(const CPUState* snap, uint32_t bios, uint32_t entry) {
    (void)bios; (void)entry;
    ++checkpoint_calls;
    checkpoint_pc = snap->pc;
}

static void check_pending_status(int pending) {
    PSXSavestateStatus status;
    char json[512], expected[32];
    savestate_get_status(&status);
    assert(status.pending == pending);
    savestate_status_json(json, sizeof(json));
    snprintf(expected, sizeof(expected), "\"pending\":%d", pending);
    assert(strstr(json, expected));
    if (!pending) assert(strstr(json, "\"wait\":\"\""));
}

int main(void) {
    CPUState cpu;
    const uint8_t blob = 1;
    static const PSXModNetplayProfile profile = {
        "test.simulation", "test-no-snapshots-v1", 0, 0, 0, 1u, NULL, NULL, 0
    };
    memset(&cpu, 0, sizeof(cpu));
    s_configured = 1; /* No configure/filesystem needed to test request staging. */
    {
        char quick[700], manual[700], sidecar[700];
        assert(savestate_slot_path(SAVESTATE_QUICK_SLOT, quick, sizeof quick));
        assert(strstr(quick, "_quick.pst"));
        for (int slot = 0; slot < SAVESTATE_SLOTS; ++slot) {
            assert(savestate_slot_path(slot, manual, sizeof manual));
            assert(strcmp(manual, quick));
        }
        assert(savestate_thumb_path(SAVESTATE_QUICK_SLOT, sidecar, sizeof sidecar));
        assert(strstr(sidecar, "_quick.thumb"));
        assert(savestate_request_save(SAVESTATE_QUICK_SLOT) &&
               s_save_pending == SAVESTATE_QUICK_SLOT);
        assert(savestate_request_load(SAVESTATE_QUICK_SLOT) &&
               s_load_pending == SAVESTATE_QUICK_SLOT);
        savestate_set_title_blocked(1);
        assert(!savestate_pending());
        assert(!savestate_request_save(SAVESTATE_QUICK_SLOT));
        assert(!savestate_request_load(SAVESTATE_QUICK_SLOT));
        savestate_set_title_blocked(0);
        assert(!savestate_slot_path(SAVESTATE_QUICK_SLOT + 1, quick, sizeof quick));
        assert(!savestate_request_save(SAVESTATE_QUICK_SLOT + 1));
        refusals = 0;
    }
    assert(!savestate_title_blocked());
    assert(savestate_request_save(2) && savestate_pending());
    check_pending_status(1);
    snapshot_ready = 0;
    savestate_poll(&cpu, 0x80010000); /* Defer without touching the serializer. */
    assert(savestate_pending() && s_save_pending == 2);
    snapshot_ready = 1;
    context_safe = 0;
    savestate_poll(&cpu, 0x80010000);
    assert(s_save_pending == 2 && savestate_pending());
    context_safe = 1;
    savestate_set_title_blocked(1);
    assert(savestate_title_blocked() && !savestate_pending());
    check_pending_status(0);
    assert(savestate_take_save_failed());
    assert(!savestate_request_save(2));
    assert(!savestate_request_load(2));
    assert(!savestate_request_save_protocol(2));
    assert(!savestate_request_load_protocol(2));
    assert(!savestate_request_load_blob_protocol(&blob, 1));
    assert(refusals == 5 && strstr(refusal_reason, "game mode"));
    savestate_poll(&cpu, 0x80010000); /* No serializer or device call. */
    savestate_set_title_blocked(0);
    assert(savestate_request_load_blob_protocol(&blob, 1));
    assert(s_load_blob && s_load_blob_len == 1 && savestate_pending());
    check_pending_status(1);
    snapshot_ready = 0;
    savestate_poll(&cpu, 0x80010000);
    assert(s_load_blob && s_load_blob_len == 1 && savestate_pending());
    snapshot_ready = 1;
    context_safe = 0;
    savestate_poll(&cpu, 0x80010000);
    assert(s_load_blob && s_load_blob_len == 1 && savestate_pending());
    context_safe = 1;
    savestate_set_title_blocked(1);
    assert(!s_load_blob && s_load_blob_len == 0 && !savestate_pending());
    check_pending_status(0);
    assert(savestate_take_load_failed());
    savestate_set_title_blocked(0); /* The next session resets before activation. */
    assert(savestate_request_save_protocol(3));
    assert(savestate_request_load_protocol(3));
    savestate_set_title_blocked(1); /* Clear both staged operations. */
    assert(!savestate_pending());
    check_pending_status(0);
    savestate_set_title_blocked(0);
    assert(psx_mod_register_netplay_profile(&profile));
    assert(savestate_request_save_protocol(1)); /* Registered, inactive: stock. */
    savestate_set_title_blocked(1);
    savestate_set_title_blocked(0);
    psx_mod_netplay_set_active(1);
    assert(!savestate_request_save_protocol(1));
    assert(!savestate_request_load_protocol(1));
    assert(!savestate_request_load_blob_protocol(&blob, 1));
    assert(strstr(refusal_reason, "netplay mode"));
    psx_mod_netplay_set_active(0);
    assert(savestate_request_save_protocol(1));
    savestate_set_title_blocked(1);
    assert(!savestate_pending());
    /* Isolated scopes affect slot sidecars, never the save root. Formatting
     * only: no files or device serializers are touched here. */
    {
        char shared[700], scoped[700], thumb[700], hd[700], tiny[16];
        const char* first = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
        const char* second = "1123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
        savestate_set_title_blocked(0);
        s_entry_pc = 0x80010000u;
        strcpy(s_dir, "saves/openbios");
        strcpy(s_root, "saves");
        assert(savestate_set_content_scope(NULL));
        assert(savestate_slot_path(2, shared, sizeof(shared)));
        assert(!strcmp(shared, "saves/openbios/state_80010000_slot02.pst"));
        assert(savestate_request_load_blob_protocol(&blob, 1));
        assert(savestate_set_content_scope(first));
        assert(!savestate_pending() && !s_load_blob && savestate_take_load_failed());
        assert(savestate_slot_path(2, scoped, sizeof(scoped)));
        assert(strstr(scoped, first) && strcmp(shared, scoped));
        assert(!strcmp(savestate_root_dir(), "saves") && !strcmp(savestate_dir(), "saves/openbios"));
        assert(savestate_thumb_path(2, thumb, sizeof(thumb)) && strstr(thumb, first));
        assert(savestate_hd_path(2, hd, sizeof(hd)) && strstr(hd, first));
        assert(strstr(thumb, ".thumb") && strstr(hd, ".hdres"));
        assert(!savestate_slot_path(2, tiny, sizeof(tiny)) && !tiny[0]);
        savestate_set_disc_scope(2);
        assert(savestate_slot_path(2, scoped, sizeof(scoped)) && strstr(scoped, "_disc2_mods_"));
        savestate_set_disc_scope(0);
        assert(savestate_request_save(2));
        s_save_defer_slot = 3;
        assert(savestate_set_content_scope(second));
        assert(!savestate_pending() && s_save_defer_slot == -1 && savestate_take_save_failed());
        assert(savestate_slot_path(2, scoped, sizeof(scoped)) && strstr(scoped, second));
        assert(!savestate_set_content_scope("../invalid"));
        assert(!savestate_slot_path(2, scoped, sizeof(scoped)) && !scoped[0]);
        assert(!savestate_request_save(2) && !savestate_request_load(2));
        assert(!savestate_request_load_blob_protocol(&blob, 1));
        assert(strstr(refusal_reason, "verified content plan"));
        assert(savestate_set_content_scope(""));
        assert(savestate_slot_path(2, scoped, sizeof(scoped)) && !strcmp(shared, scoped));
    }
    /* Exercise the real poller, not just its save resume-PC helper. Every
     * serializer/device stub asserts if reached while a host scope is live.
     * Check file saves/loads and protocol blobs retain their queued data. */
    for (int guard = 0; guard < 4; ++guard) {
        mod_callback = guard == 0;
        host_depth = guard == 1 ? 2u : 0u;
        override_callback = guard == 2;
        g_psx_guest_time_frozen = guard == 3;
        for (int operation = 0; operation < 4; ++operation) {
            savestate_set_title_blocked(0);
            if (operation == 0 || operation == 3)
                assert(savestate_request_save_protocol(2));
            if (operation == 1 || operation == 3)
                assert(savestate_request_load(2));
            if (operation == 2)
                assert(savestate_request_load_blob_protocol(&blob, 1));
            unsigned generation = s_status_generation;
            uint8_t* queued_blob = s_load_blob;
            savestate_poll(&cpu, 0x80010000u);
            assert((operation == 0 || operation == 3) ? s_save_pending == 2 : s_save_pending < 0);
            assert(operation == 0 ? s_load_pending < 0 : s_load_pending >= 0);
            assert(s_status_generation == generation && savestate_pending());
            assert(s_load_blob == queued_blob);
            assert(!strcmp(s_status_wait, mod_callback ? "mod_callback" : "host_continuation"));
            savestate_set_title_blocked(1); /* Cancel without touching disk. */
        }
    }
    mod_callback = override_callback = g_psx_guest_time_frozen = 0;
    host_depth = 0;
    savestate_set_title_blocked(0);
    /* A checkpoint capture waits for a safe resume PC with no time limit,
     * runs once with that PC, and writes no slot file. */
    assert(savestate_request_checkpoint(checkpoint_probe) && g_psx_savestate_pending && !savestate_pending());
    assert(!savestate_request_checkpoint(checkpoint_probe));
    context_safe = 0;
    for (int i = 0; i < 3; ++i) savestate_poll(&cpu, 0x80010000u);
    assert(checkpoint_calls == 0 && s_checkpoint_fn && g_psx_savestate_pending);
    context_safe = 1;
    savestate_poll(&cpu, 0x80010000u);
    assert(checkpoint_calls == 1 && checkpoint_pc == 0x80010000u && !s_checkpoint_fn && !g_psx_savestate_pending);
    savestate_poll(&cpu, 0x80010000u);
    assert(checkpoint_calls == 1);
    puts("savestate title policy and save/load host-continuation tests passed");
    return 0;
}
