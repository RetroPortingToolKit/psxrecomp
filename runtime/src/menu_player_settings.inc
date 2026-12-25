/* PsxMenuHost setting_*: every player setting by its settings.toml name, for
 * an in-game menu in any build. A menu may call from its draw thread: a change
 * is noted here and the main thread applies and saves it (host_pause_service).
 * Part of main.cpp. */
namespace {

/* What only changes this player's own picture and sound stays open online. */
bool menu_setting_local(const std::string& id) {
    return id == "video.fullscreen" || id == "video.vsync" || id == "video.window_width" ||
           id == "audio.volume" || id == "video.antialiasing_mode" || id == "video.dithering" ||
           id == "video.integer_scaling";
}
bool menu_setting_resolution(const std::string& id) {
    return id == "video.internal_resolution" || id == "video.dynamic_resolution" || id == "video.supersample";
}
/* Settings the running game can take now; the rest are read at the next start. */
bool menu_setting_is_live(const std::string& id) {
    if (menu_setting_resolution(id)) return g_video_res_live_capable.load();
    if (id == "video.window_width") return sdl_window && s_window_fullscreen.mode == 0;
    return menu_setting_local(id) || id == "video.low_latency_input" ||
           id == "controller.p1_deadzone" || id == "controller.anti_deadzone" ||
           id == "controller.select_shortcuts" ||
           id == "controller.experimental_jogcon_force_feedback_invert" ||
           id == "controller.mouse_sensitivity" || id == "controller.mouse_capture" ||
           id == "hotkeys.fast_forward_speed" || id == "hotkeys.fast_forward_mode";
}
/* Main thread: value is valid for id, or the title's own. */
void menu_setting_apply(const std::string& id, const std::string& value) {
    const int number = (int)std::strtod(value.c_str(), nullptr);
    const bool on = value == "true";
    if (id == "video.internal_resolution") {
        int ir = PSX_IR_UNSET;
        int dynres = 0;
        if (value == "default") {
            ir = g_title_resolution.internal_resolution;
            dynres = g_title_resolution.dynamic_resolution;
        } else {
            (void)psx_ir_parse(value.c_str(), &ir);
            dynres = psx_ir_is_auto(ir) ? 1 : 0;
        }
        (void)video_resolution_apply_live(ir, dynres, 0);
    } else if (id == "video.dynamic_resolution") {
        (void)video_resolution_apply_live(g_video_internal_res, on, 0);
    } else if (id == "video.supersample") {
        (void)video_resolution_apply_live(g_video_internal_res, g_video_dynres,
                                          (int)(std::strtod(value.c_str(), nullptr) * 1000.0 + 0.5));
    } else if (id == "video.fullscreen") {
        if (psx_window_fullscreen_set(sdl_window, &s_window_fullscreen, number) == 0) {
            g_fullscreen = number;
            apply_present_cadence();
            log_present_cadence();
        }
    } else if (id == "video.vsync") {
        g_video_vsync = value == "immediate" ? 0 : value == "adaptive" ? -1 : value == "vrr" ? 2 : 1;
        g_mod_owned_baseline.values.video_vsync = g_video_vsync;
        apply_present_cadence();
        log_present_cadence();
    } else if (id == "video.window_width") {
        if (number > 0 && sdl_window && s_window_fullscreen.mode == 0) {
            SDL_SetWindowSize(sdl_window, number, number * g_output.den / g_output.num);
            g_video_win_w = number;
        }
    } else if (id == "audio.volume") {
        host_volume_set(number);
    } else if (id == "video.antialiasing_mode") {
        g_video_post_aa = std::max(0, ovl_look_id_index(kOvlAaIds, value));
        (void)gl_renderer_set_post_aa(g_video_post_aa);
    } else if (id == "video.dithering") {
        g_video_dithering = std::max(0, ovl_look_id_index(kOvlDitherIds, value));
        gl_renderer_set_dithering(g_video_dithering);
    } else if (id == "video.integer_scaling") {
        g_video_integer_scaling = on;
        gl_renderer_set_integer_scaling(g_video_integer_scaling);
        vk_renderer_set_integer_scaling(g_video_integer_scaling);
    } else if (id == "video.low_latency_input") {
        g_low_latency_input = on;
    } else if (id == "controller.p1_deadzone") {
        /* Players with player 1's dead zone follow it, as in settings.toml. */
        const int before = g_players[0].deadzone;
        for (PlayerInput& p : g_players) if (p.deadzone == before) p.deadzone = number;
        controller_deadzone = number;
    } else if (id == "controller.anti_deadzone") {
        controller_anti_deadzone = number;
    } else if (id == "controller.select_shortcuts") {
        g_title_select_shortcuts = g_player_title_select_allowed && on;
    } else if (id == "controller.experimental_jogcon_force_feedback_invert") {
        g_jogcon_ffb_invert = on;
    } else if (id == "controller.mouse_sensitivity") {
        g_mouse_sensitivity = std::strtod(value.c_str(), nullptr);
        g_mouse_sensitivity_set = true;
    } else if (id == "controller.mouse_capture") {
        g_mouse_capture_wanted = on;
        g_mouse_capture_set = true;
        mouse_capture_sync();
    } else if (id == "hotkeys.fast_forward_speed") {
        g_fast_forward_preference = psx_fast_forward_preference(std::strtod(value.c_str(), nullptr));
    } else if (id == "hotkeys.fast_forward_mode") {
        const bool toggle = value == "toggle";
        /* The key that locked fast forward no longer unlocks it. */
        if (g_fast_forward_toggle_mode && !toggle) g_manual_turbo_latched = 0;
        g_fast_forward_toggle_mode = toggle;
    }
}
/* Main thread, each frame. A posted value stays in g_menu_live until the
 * snapshot the menu reads has it, so its row does not jump back. */
void menu_settings_service(void) {
    std::map<std::string, std::string> live;
    {
        std::lock_guard<std::mutex> lk(g_look_mu);
        live = g_menu_live;
    }
    if (live.empty()) return;
    for (const auto& [id, value] : live) menu_setting_apply(id, value);
    mh_refresh_snapshot();
    std::lock_guard<std::mutex> lk(g_look_mu);
    for (const auto& [id, value] : live) {
        const auto it = g_menu_live.find(id);
        if (it != g_menu_live.end() && it->second == value) g_menu_live.erase(it);
    }
}

/* The running value of a setting other host controls change too (a hotkey,
 * the volume and window rows); "" for the rest. */
std::string menu_setting_running(const std::string& id) {
    if (id == "video.fullscreen" || id == "video.vsync") {
        PsxHostVideoSettings v{};
        mh_video_get(&v);
        return id == "video.vsync" ? player_vsync_text(v.vsync) : player_setting_text(v.fullscreen);
    }
    if (id == "audio.volume") {
        const int posted = g_ovl_sess_volume.load();
        return player_setting_text(posted >= 0 ? posted : host_volume_get());
    }
    if (id == "video.window_width" && g_video_win_w > 0) return player_setting_text(g_video_win_w);
    return "";
}
std::string menu_setting_title(const std::string& id) {
    const auto it = s_player_setting_titles.find(id);
    return it != s_player_setting_titles.end() ? it->second : std::string();
}
int mh_setting_get(const char* id, char* out, int cap) {
    if (!out || cap <= 0 || !player_menu_setting(id)) return 0;
    std::string value = menu_setting_running(id);
    {
        std::lock_guard<std::mutex> lk(g_look_mu);
        const auto live = g_menu_live.find(id), saved = g_menu_saved.find(id);
        if (live != g_menu_live.end()) value = live->second;
        else if (value.empty()) value = saved != g_menu_saved.end() ? saved->second : menu_setting_title(id);
    }
    if (value.size() >= (size_t)cap) return 0;
    std::memcpy(out, value.c_str(), value.size() + 1);
    return 1;
}
/* value nullptr: back to the title's own. */
int menu_setting_change(const char* id, const char* value) {
    const PlayerSpec* spec = player_menu_setting(id);
    if (!spec || !ovl_look_saves() || (value && !player_menu_setting_accepts(*spec, value)))
        return PSX_MENU_SETTING_REFUSED;
    if (psx_netplay_active() && !menu_setting_local(id)) return PSX_MENU_SETTING_REFUSED;
    psx_menu_look::Edits edits{{id, value ? value : "", value == nullptr}};
    /* One resolution choice, as the look row and the launcher save it. */
    if (!std::strcmp(id, "video.internal_resolution")) edits.push_back({"video.dynamic_resolution", "", true});
    const std::string shown = value ? std::string(value) : menu_setting_title(id);
    const bool live = menu_setting_is_live(id) && !(shown == "0" && !std::strcmp(id, "video.window_width"));
    std::lock_guard<std::mutex> lk(g_look_mu);
    if (live) g_menu_live[id] = shown;
    g_look_pending.insert(g_look_pending.end(), edits.begin(), edits.end());
    menu_setting_note_locked(edits);
    for (int row = 0; row <= PSX_MENU_SESSION_DITHERING; ++row) {
        const char* row_id = psx_menu_look::setting_id(row);
        if (!row_id || std::strcmp(row_id, id)) continue;
        g_look[row].saved = value ? value : "";
        g_look[row].shown = shown;
        g_look[row].legacy_posted = -1;
    }
    return live ? PSX_MENU_SETTING_LIVE : PSX_MENU_SETTING_AT_RESTART;
}
int mh_setting_set(const char* id, const char* value) {
    return value ? menu_setting_change(id, value) : PSX_MENU_SETTING_REFUSED;
}
int mh_setting_reset(const char* id) { return menu_setting_change(id, nullptr); }
}  // namespace

/* Main thread: settings.toml was read or saved. Changes not saved yet stay. */
static void menu_settings_refresh(const PSXRecompV4::UserSettings& saved) {
    std::map<std::string, std::string> values;
    const auto read = [&](const PlayerSpec& spec) {
        const std::string id = PSXRecompV4::player_setting_id(spec);
        std::string value;
        if (player_setting_typed_get(saved, id, value)) values[id] = value;
    };
    for (const auto& spec : kMenuPlayerSettings) read(spec);
    each_player_setting(read);
    std::lock_guard<std::mutex> lk(g_look_mu);
    g_menu_saved.swap(values);
    menu_setting_note_locked(g_look_pending);
}
