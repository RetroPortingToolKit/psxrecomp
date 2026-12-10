/* Unit test: PSX_X_STATE_ALLOW_PROFILE_MISMATCH value parsing (boot_state_profile_override.h). */
#include "boot_state_profile_override.h"
#include <stdio.h>

static int failures;
#define CHECK(expr) do { if (!(expr)) { ++failures; fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #expr); } } while (0)

int main(void) {
    CHECK(psx_state_profile_override_mode(NULL) == 0);
    CHECK(psx_state_profile_override_mode("") == 0);
    CHECK(psx_state_profile_override_mode("0") == 0);
    CHECK(psx_state_profile_override_mode("1") == 1);
    CHECK(psx_state_profile_override_mode("14c3379a") == 2);
    CHECK(psx_state_profile_override_allows(NULL, 0x14c3379au) == 0);
    CHECK(psx_state_profile_override_allows("0", 0x14c3379au) == 0);
    CHECK(psx_state_profile_override_allows("1", 0x12345678u) == 1);
    CHECK(psx_state_profile_override_allows("14c3379a", 0x14c3379au) == 1);
    CHECK(psx_state_profile_override_allows("14C3379A", 0x14c3379au) == 1);
    CHECK(psx_state_profile_override_allows("0x14c3379a", 0x14c3379au) == 1);
    CHECK(psx_state_profile_override_allows("deadbeef,14c3379a", 0x14c3379au) == 1);
    CHECK(psx_state_profile_override_allows("deadbeef, 14c3379a", 0x14c3379au) == 1);
    CHECK(psx_state_profile_override_allows("deadbeef", 0x14c3379au) == 0);
    CHECK(psx_state_profile_override_allows("14c3379a0", 0x4c3379a0u) == 0);  /* > 8 digits */
    CHECK(psx_state_profile_override_allows("14c3379z", 0x14c3379u) == 0);    /* bad digit */
    CHECK(psx_state_profile_override_allows("yes", 0x0u) == 0);
    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    printf("state_profile_override_test: all passed\n");
    return 0;
}
