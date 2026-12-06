/* Retired player-side BIOS compiler/module loader compatibility API.
 * BIOS backends are compiled and linked by the developer. The player supplies
 * only matching image data; no local compiler or cached module is used.
 */
#include "psx_bios_module.h"
#include <stdio.h>
#include <string.h>

static const char message[] =
    "This BIOS backend must be included in the compiled application. "
    "Select a BIOS image supported by this build in Settings.";

int psx_bios_module_supported(const char *exe_dir) {
    (void)exe_dir;
    return 0;
}

const char *psx_bios_module_known_id(uint32_t crc32, uint32_t size) {
    (void)crc32; (void)size;
    return NULL;
}

const struct PsxBiosBackend *psx_bios_module_acquire(
    const char *dump_path, const char *exe_dir, int allow_build,
    char *err, size_t cap) {
    (void)dump_path; (void)exe_dir; (void)allow_build;
    if (err && cap) snprintf(err, cap, "%s", message);
    return NULL;
}

int psx_bios_module_is_cached(const char *dump_path, const char *exe_dir) {
    (void)dump_path; (void)exe_dir;
    return 0;
}

int psx_bios_module_cache_path(const char *exe_dir, const char *stem,
    uint32_t crc32, char *out, size_t cap) {
    (void)exe_dir; (void)stem; (void)crc32;
    if (out && cap) out[0] = '\0';
    return 0;
}

const struct PsxBiosBackend *psx_bios_module_load(
    const char *path, char *err, size_t cap) {
    (void)path;
    if (err && cap) snprintf(err, cap, "%s", message);
    return NULL;
}

void psx_bios_module_fill_callbacks(PsxBiosModuleCallbacks *out) {
    if (out) memset(out, 0, sizeof(*out));
}

const char *psx_bios_module_last_message(void) { return message; }

void psx_bios_module_set_progress(PsxBiosModuleProgressFn fn, void *ctx) {
    (void)fn; (void)ctx;
}
