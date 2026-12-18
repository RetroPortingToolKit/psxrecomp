#pragma once
#if defined(RECOMP_LAUNCHER)
#include "recomp_launcher.h"
#if defined(RECOMP_LAUNCHER_HAS_MOD_ACCOUNTS)
int psx_ra_account_status(const char* path, int enabled, RecompLauncherCModAccountState* out);
void psx_ra_login(const char* username, const char* password);
void psx_ra_logout();
#endif
#endif

/* Host action: 0 toggle, -1 previous, +1 next. Returns consumed. */
#ifdef __cplusplus
extern "C" {
#endif
int psx_ra_overview_key(int action);
#ifdef __cplusplus
}
#endif
