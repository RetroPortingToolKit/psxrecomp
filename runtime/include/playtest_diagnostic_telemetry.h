#pragma once
#include <array>
#include <cstdint>

namespace psx_playtest_diagnostic {
// Host evidence only. No game-specific addresses or classification assumptions.
struct PresentationSettings {
    double panel_hz = 0, pacing_hz = 0;
    int fullscreen_mode = -1, gl_swap_interval = -2;
};
PresentationSettings presentation_settings();
using TelemetryRow = std::array<int64_t,59>;
void sample_timing(TelemetryRow& row);
constexpr const char *TelemetryHeader =
    "sequence,host_elapsed_us,host_interval_us,incident,cd_reading,cd_pending,"
    "cd_lba,cd_data_read,cd_xa,render_passes,render_aborted,render_verify_checks,render_verify_mismatch,"
    "gpu_draw_commands,host_presents,host_present_errors,video_snapshot_valid,video_renderer,"
    "video_resolution_preset,video_aspect_num,video_aspect_den,video_widescreen,"
    "composed_renderer,composed_internal_scale,composed_source_width,composed_source_height,"
    "composed_drawable_width,composed_drawable_height,composed_viewport_width,composed_viewport_height,"
    "render_verify_enabled,render_verify_ever_executed,visual_verify_available,visual_verify_checks,"
    "incident_capture_request,host_present_status_available,"
    "audio_bridge_available,audio_fill_us,audio_target_us,audio_primed,audio_read_frame,"
    "audio_underrun_events,audio_overflow_frames,audio_correction_ppm,boot_turbo,"
    "latency_valid,latency_slot,pad_applied_us,pad_buttons,p1_first_read_us,p1_low_byte,"
    "display_change_us,display_base,spu_key_on_us,spu_voice_mask,swap_begin_us,swap_end_us,"
    "card_publish_count,card_publish_us\n";
}
