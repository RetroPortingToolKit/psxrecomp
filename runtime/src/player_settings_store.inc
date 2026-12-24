/* The player settings of settings.toml over the title's own values, for every
 * build: the launcher's Settings pages and the in-game menu both show them. */
#ifndef PSX_PLAYER_SETTINGS_STORE_INC
#define PSX_PLAYER_SETTINGS_STORE_INC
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
std::filesystem::path s_player_settings_path;
std::map<std::string,std::string> s_player_setting_values;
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
    if (id=="memcard.dir" && prefs.has_memcard_dir) { value=psx_path::utf8(prefs.memcard_dir); return true; }
    auto found=prefs.extra_player_settings.find(id);
    if (found==prefs.extra_player_settings.end()) return false;
    value=found->second;
    return true;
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
