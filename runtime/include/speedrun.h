#pragma once
#include <stdint.h>
#include "speedrun_profile.h"

#ifdef __cplusplus
#include <filesystem>
const std::filesystem::path& speedrun_directory();
extern "C" {
#endif

/* A title observes its field state only. The host owns time, input and files. */
typedef struct {
    int title, field;
    uint16_t field_id;
    uint8_t step_id, fraction;
} SpeedrunSample;
/* Optional title-authored lettering, rendered only on the selected menu.
 * ARGB pixels, tightly packed. The title owns its immutable buffer. */
typedef struct { const uint32_t *pixels; int w, h; } SpeedrunBadge;
SpeedrunBadge speedrun_title_badge(void);
int speedrun_badge_image(const uint32_t **pixels, int *w, int *h);
void speedrun_badge_rect(int width, int height, int w, int h, int rect[4]);
int speedrun_badge_visible(void);
void speedrun_sample(SpeedrunSample *out);
int speedrun_interpolate(void);
void speedrun_reset_display(void);
void speedrun_begin(void);
void speedrun_tick(uint32_t sequence, uint16_t buttons);
void speedrun_failure(const char *reason);
extern char speedrun_input_path[4096];
extern int speedrun_playback;
extern int speedrun_show_inputs;
#ifdef __cplusplus
}
#endif
