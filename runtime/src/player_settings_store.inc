/* The player settings of settings.toml over the title's own values, for every
 * build: the launcher's Settings pages and the in-game menu both show them. */
#ifndef PSX_PLAYER_SETTINGS_STORE_INC
#define PSX_PLAYER_SETTINGS_STORE_INC
#include <cstdio>
#include "fast_forward.h"
namespace {
using PlayerPreferences = PSXRecompV4::UserSettings;
using PlayerSpec = PSXRecompV4::PlayerSettingSpec;
using PlayerKind = PSXRecompV4::PlayerSettingKind;
const PlayerSpec kExistingPlayerSettings[] = {
    {"video","fov_scale","Projection scale (0-8)","Display",PlayerKind::Number,0.000001,8,""},
    {"video","fast_boot","Skip BIOS boot animation","General",PlayerKind::Boolean,0,1,""},
    {"video","bios_hle","Use BIOS kernel HLE","General",PlayerKind::Boolean,0,1,""},
    {"video","low_latency_input","Resample input before present","General",PlayerKind::Boolean,0,1,""},
    {"memcard","dir","Default memory-card folder","General",PlayerKind::Text,0,0,""},
    {"controller","mouse_sensitivity","PS1 Mouse sensitivity (0.05-10)","General",PlayerKind::Number,0.05,10,"",PSXRecompV4::kPs1Mouse,PSXRecompV4::SPECIAL_DEVICE_MOUSE},
    {"controller","mouse_capture","Capture PS1 Mouse pointer","General",PlayerKind::Boolean,0,1,"",PSXRecompV4::kPs1Mouse,PSXRecompV4::SPECIAL_DEVICE_MOUSE},
};
/* Player choices the in-game menu offers beside the settings above; the
 * launcher has its own controls for them. Values as settings.toml has them. */
const PlayerSpec kMenuPlayerSettings[] = {
    {"video","renderer","Renderer","Display",PlayerKind::Choice,0,0,"software,opengl,vulkan"},
    {"video","vsync","VSync","Display",PlayerKind::Choice,0,0,"on,immediate,adaptive,vrr"},
    {"video","fullscreen","Fullscreen (0 window, 1 borderless, 2 exclusive)","Display",PlayerKind::Integer,0,2,""},
    {"video","window_width","Window width","Display",PlayerKind::Integer,320,7680,""},
    {"audio","volume","Volume (0-100)","General",PlayerKind::Integer,0,100,""},
    {"hotkeys","fast_forward_speed","Fast-forward speed (1-5)","General",PlayerKind::Number,1,5,""},
    {"hotkeys","fast_forward_mode","Fast-forward key","General",PlayerKind::Choice,0,0,"hold,toggle"},
    {"controller","p1_deadzone","Stick dead zone (0-32767)","General",PlayerKind::Integer,0,32767,""},
};
std::filesystem::path s_player_settings_path;
std::map<std::string,std::string> s_player_setting_values;
/* The title's own values, taken before settings.toml is applied. */
std::map<std::string,std::string> s_player_setting_titles;
bool s_player_settings_vulkan=false;   /* the title offers the Vulkan renderer */
std::string s_player_settings_error;
/* The special controller devices this title offers (game.toml [controller]
 * special_devices; psx_special_devices.h). A device's settings are listed only
 * for a title that offers it; values already saved stay in settings.toml. */
unsigned s_player_settings_devices=PSXRecompV4::kSpecialDevicesNone;

template<class T> std::string player_setting_text(T value) {
    std::ostringstream text;
    text << std::setprecision(17) << value;
    return text.str();
}
std::string player_setting_flag(bool value) { return value?"true":"false"; }

template<class F> void each_player_setting(F callback) {
    for (const auto& spec:kExistingPlayerSettings) callback(spec);
    for (const auto& spec:PSXRecompV4::kExtraPlayerSettings) callback(spec);
}
void player_settings_offer_devices(unsigned devices) { s_player_settings_devices=devices; }

/* Every setting but a special device's, and that one only for a title that
 * offers the device. Saving and merging still walk every setting, so a
 * hidden device setting keeps its saved value. */
bool player_setting_listed(const PlayerSpec& spec) {
    return !spec.device || PSXRecompV4::special_device_offered(s_player_settings_devices,spec.device);
}
const PlayerSpec* player_setting_named(const char* id) {
    const PlayerSpec* result=nullptr;
    each_player_setting([&](const PlayerSpec& spec) {
        if (PSXRecompV4::player_setting_id(spec)==id) result=&spec;
    });
    return result;
}
/* The setting an in-game menu may show and change; nullptr for any other id. */
const PlayerSpec* player_menu_setting(const char* id) {
    if (!id) return nullptr;
    for (const auto& spec:kMenuPlayerSettings) if (PSXRecompV4::player_setting_id(spec)==id) return &spec;
    const PlayerSpec* spec=player_setting_named(id);
    return spec && player_setting_listed(*spec)?spec:nullptr;
}
bool player_menu_setting_accepts(const PlayerSpec& spec,const std::string& value) {
    if (!PSXRecompV4::player_setting_valid(spec,value)) return false;
    return value!="vulkan" || s_player_settings_vulkan;
}
/* Tenths, as text without binary rounding (1.1, not 1.1000000000000001). */
std::string player_fast_forward_text(double speed) {
    char text[32];
    std::snprintf(text,sizeof text,"%.10g",psx_fast_forward_preference(speed));
    return text;
}
const char* player_fast_forward_mode_text(bool toggle) { return toggle?"toggle":"hold"; }
const char* player_vsync_text(int vsync) {
    return vsync==0?"immediate":vsync<0?"adaptive":vsync==2?"vrr":"on";
}
const char* player_renderer_text(int renderer) {
    return renderer==2?"vulkan":renderer==1?"opengl":"software";
}

/* settings.toml gives a player without a dead zone of their own player 1's
 * (deadzone=), and loading fills those players in. Take them out again before
 * player 1's changes, or saving would pin each one to the old value. */
void player_deadzone_unshare(PlayerPreferences& prefs) {
    if (!prefs.has_p_deadzone[0]) return;
    for (int i=1; i<PlayerPreferences::kMaxControllerPlayers; ++i)
        if (prefs.p_deadzone[i]==prefs.p_deadzone[0]) prefs.has_p_deadzone[i]=false;
}

bool player_setting_typed_get(const PlayerPreferences& prefs,const std::string& id,std::string& value) {
#define PLAYER_BOOL(key,field) if (id==key && prefs.has_##field) { value=player_setting_flag(prefs.field); return true; }
#define PLAYER_NUMBER(key,field) if (id==key && prefs.has_##field) { value=player_setting_text(prefs.field); return true; }
    PLAYER_BOOL("video.fast_boot",fast_boot)
    PLAYER_BOOL("video.bios_hle",bios_hle)
    PLAYER_BOOL("video.low_latency_input",low_latency_input)
    PLAYER_BOOL("controller.mouse_capture",mouse_capture)
    PLAYER_NUMBER("video.fov_scale",fov_scale)
    PLAYER_NUMBER("controller.mouse_sensitivity",mouse_sensitivity)
#undef PLAYER_BOOL
#undef PLAYER_NUMBER
    if (id=="video.renderer" && prefs.has_renderer) { value=player_renderer_text(prefs.renderer); return true; }
    if (id=="video.vsync" && prefs.has_vsync) { value=player_vsync_text(prefs.vsync); return true; }
    if (id=="video.fullscreen" && prefs.has_fullscreen) { value=player_setting_text(prefs.fullscreen); return true; }
    if (id=="video.window_width" && prefs.has_window_width) { value=player_setting_text(prefs.window_width); return true; }
    if (id=="audio.volume" && prefs.has_volume) { value=player_setting_text(prefs.volume); return true; }
    if (id=="hotkeys.fast_forward_speed" && prefs.has_fast_forward_speed) { value=player_fast_forward_text(prefs.fast_forward_speed); return true; }
    if (id=="hotkeys.fast_forward_mode" && prefs.has_fast_forward_mode) { value=player_fast_forward_mode_text(prefs.fast_forward_toggle_mode); return true; }
    if (id=="controller.p1_deadzone" && prefs.has_p_deadzone[0]) { value=player_setting_text(prefs.p_deadzone[0]); return true; }
    if (id=="memcard.dir" && prefs.has_memcard_dir) { value=psx_path::utf8(prefs.memcard_dir); return true; }
    auto found=prefs.extra_player_settings.find(id);
    if (found==prefs.extra_player_settings.end()) return false;
    value=found->second;
    return true;
}
void player_setting_typed_set(PlayerPreferences& prefs,const std::string& id,const std::string& value) {
#define PLAYER_BOOL(key,field) if (id==key) { prefs.field=value=="true"; prefs.has_##field=true; return; }
#define PLAYER_NUMBER(key,field) if (id==key) { prefs.field=std::strtod(value.c_str(),nullptr); prefs.has_##field=true; return; }
    PLAYER_BOOL("video.fast_boot",fast_boot)
    PLAYER_BOOL("video.bios_hle",bios_hle)
    PLAYER_BOOL("video.low_latency_input",low_latency_input)
    PLAYER_BOOL("controller.mouse_capture",mouse_capture)
    PLAYER_NUMBER("video.fov_scale",fov_scale)
    PLAYER_NUMBER("controller.mouse_sensitivity",mouse_sensitivity)
#undef PLAYER_BOOL
#undef PLAYER_NUMBER
    const int number=(int)std::strtod(value.c_str(),nullptr);
    if (id=="video.renderer") { prefs.renderer=value=="vulkan"?2:value=="opengl"?1:0; prefs.has_renderer=true; return; }
    if (id=="video.vsync") { prefs.vsync=value=="immediate"?0:value=="adaptive"?-1:value=="vrr"?2:1; prefs.has_vsync=true; return; }
    if (id=="video.fullscreen") { prefs.fullscreen=number; prefs.has_fullscreen=true; return; }
    if (id=="video.window_width") { prefs.window_width=number; prefs.has_window_width=true; return; }
    if (id=="audio.volume") { prefs.volume=number; prefs.has_volume=true; return; }
    if (id=="hotkeys.fast_forward_speed") { prefs.fast_forward_speed=psx_fast_forward_preference(std::strtod(value.c_str(),nullptr)); prefs.has_fast_forward_speed=true; return; }
    if (id=="hotkeys.fast_forward_mode") { prefs.fast_forward_toggle_mode=value=="toggle"; prefs.has_fast_forward_mode=true; return; }
    if (id=="controller.p1_deadzone") { player_deadzone_unshare(prefs); prefs.p_deadzone[0]=number; prefs.has_p_deadzone[0]=true; return; }
    if (id=="memcard.dir") { prefs.memcard_dir=std::filesystem::u8path(value); prefs.has_memcard_dir=true; return; }
    prefs.extra_player_settings[id]=value;
}
/* Back to the title's own value: the key leaves settings.toml. */
void player_setting_typed_erase(PlayerPreferences& prefs,const std::string& id) {
#define PLAYER_FIELD(key,field) if (id==key) { prefs.has_##field=false; return; }
    PLAYER_FIELD("video.fast_boot",fast_boot)
    PLAYER_FIELD("video.bios_hle",bios_hle)
    PLAYER_FIELD("video.low_latency_input",low_latency_input)
    PLAYER_FIELD("controller.mouse_capture",mouse_capture)
    PLAYER_FIELD("video.fov_scale",fov_scale)
    PLAYER_FIELD("controller.mouse_sensitivity",mouse_sensitivity)
    PLAYER_FIELD("video.renderer",renderer)
    PLAYER_FIELD("video.vsync",vsync)
    PLAYER_FIELD("video.fullscreen",fullscreen)
    PLAYER_FIELD("video.window_width",window_width)
    PLAYER_FIELD("audio.volume",volume)
    PLAYER_FIELD("hotkeys.fast_forward_speed",fast_forward_speed)
    PLAYER_FIELD("hotkeys.fast_forward_mode",fast_forward_mode)
    PLAYER_FIELD("memcard.dir",memcard_dir)
#undef PLAYER_FIELD
    if (id=="controller.p1_deadzone") { player_deadzone_unshare(prefs); prefs.has_p_deadzone[0]=prefs.has_deadzone=false; return; }
    prefs.extra_player_settings.erase(id);
}
void player_settings_configure(const std::filesystem::path& path,
                                std::map<std::string,std::string> baseline) {
    s_player_settings_path=path;
    s_player_setting_values=std::move(baseline);
    const auto prefs=PSXRecompV4::load_user_settings(path);
    each_player_setting([&](const PlayerSpec& spec) {
        const std::string id=PSXRecompV4::player_setting_id(spec);
        std::string value;
        if (player_setting_typed_get(prefs,id,value)) s_player_setting_values[id]=value;
    });
    s_player_settings_error.clear();
}
}
#endif
