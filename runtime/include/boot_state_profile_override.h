/* Dev-only save-state override: PSX_X_STATE_ALLOW_PROFILE_MISMATCH (OFF by default).
 *
 * A save state's header cookie is the XOR of the enhancement-memory layout, the RAM
 * geometry, the execution-profile cookie (first 32 bits of the build's execution
 * identity, which hashes the text of every contract file) and the host-provider
 * schemas. Editing a contract file (e.g. a title plugin source) changes only the
 * execution cookie, yet every existing state is then rejected.
 *
 * With the override, the loader assumes the current memory layout, RAM geometry and
 * provider set, derives the saved execution cookie from the header, and accepts it:
 *   unset / "" / "0"         OFF (normal strict check)
 *   "1"                      accept any derived saved cookie. NOTE: a layout or
 *                            provider difference cannot be told apart from a profile
 *                            difference in this mode (the header holds one XOR).
 *   "14c3379a,deadbeef"      accept only these saved execution cookies (hex, the first
 *                            8 hex digits of the saving build's identity). Strict: the
 *                            derived cookie equals a listed build's cookie only when
 *                            layout, RAM and providers also match.
 * Every accepted load logs "[state] LOADED WITH PROFILE MISMATCH saved=.. now=..".
 * For agents' test builds only: a state is guest data of another build. */
#ifndef PSX_BOOT_STATE_PROFILE_OVERRIDE_H
#define PSX_BOOT_STATE_PROFILE_OVERRIDE_H

#include <stdint.h>
#include <stddef.h>

#define PSX_STATE_PROFILE_OVERRIDE_ENV "PSX_X_STATE_ALLOW_PROFILE_MISMATCH"

/* 0 = OFF, 1 = any cookie, 2 = cookie list. */
static inline int psx_state_profile_override_mode(const char *env) {
    if (!env || !env[0] || (env[0] == '0' && !env[1])) return 0;
    if (env[0] == '1' && !env[1]) return 1;
    return 2;
}

/* 1 if the override value allows a state saved with execution cookie `saved`. */
static inline int psx_state_profile_override_allows(const char *env, uint32_t saved) {
    const int mode = psx_state_profile_override_mode(env);
    if (mode != 2) return mode;
    const char *p = env;
    while (*p) {
        uint32_t value = 0;
        unsigned digits = 0;
        while (*p == ',' || *p == ' ') ++p;
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
        for (; *p && *p != ',' && *p != ' '; ++p) {
            const char c = *p;
            unsigned d;
            if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
            else { digits = 99; continue; }
            value = (value << 4) | d;
            ++digits;
        }
        if (digits >= 1 && digits <= 8 && value == saved) return 1;
    }
    return 0;
}

#endif
