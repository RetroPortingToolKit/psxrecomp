/* The in-game menu's look rows as player settings (menu_look_choices.h,
 * psxrecomp#1063): each row offers the launcher's choices in its order, a
 * choice round-trips through the settings.toml value it saves, and the fixed
 * lists of an older provider map onto the same keys. */
#include "menu_look_choices.h"
#include <cstdio>
#include <string>
#include <vector>

static int failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

namespace look = psx_menu_look;

static const int kRows[] = {
    PSX_MENU_SESSION_INTERNAL_RESOLUTION, PSX_MENU_SESSION_PGXP, PSX_MENU_SESSION_CRT_FILTER,
    PSX_MENU_SESSION_ANTIALIASING, PSX_MENU_SESSION_SCANLINES, PSX_MENU_SESSION_SMOOTHING,
    PSX_MENU_SESSION_TEXTURE_FILTERING, PSX_MENU_SESSION_DITHERING,
};

static std::vector<std::string> split(const char* list) {
    std::vector<std::string> out;
    std::string item;
    for (const char* p = list;; ++p) {
        if (*p == ',' || !*p) {
            out.push_back(item);
            item.clear();
            if (!*p) break;
        } else {
            item += *p;
        }
    }
    return out;
}

static const look::Edit* find(const look::Edits& edits, const char* key) {
    for (const auto& e : edits)
        if (e.key == key) return &e;
    return nullptr;
}

static void launcher_choices_match_the_launcher() {
    for (int row : kRows) {
        const auto* spec = look::spec(row);
        CHECK(spec != nullptr);
        if (!spec) continue;
        CHECK(PSXRecompV4::player_setting_id(*spec) == look::setting_id(row));
        if (spec->kind == PSXRecompV4::PlayerSettingKind::Boolean) {
            CHECK(look::choice_count(row) == 0);
            CHECK(look::choice_label(row, 0) == nullptr);
            CHECK(look::choice_values(row) == (std::vector<std::string>{"false", "true"}));
            continue;
        }
        CHECK(spec->kind == PSXRecompV4::PlayerSettingKind::Choice);
        const auto expected = split(spec->choices);
        CHECK(look::choice_values(row) == expected);
        CHECK(look::choice_count(row) == (int)expected.size());
        CHECK(look::choice_label(row, (int)expected.size()) == nullptr);
        CHECK(look::choice_label(row, -1) == nullptr);
        for (size_t i = 0; i < expected.size(); ++i) {
            const char* label = look::choice_label(row, (int)i);
            const char* named = PSXRecompV4::player_setting_choice_label(look::setting_id(row), expected[i]);
            CHECK(label && std::string(label) == (named ? named : expected[i].c_str()));
        }
    }
    /* The rows the issue names, in the launcher's order. */
    CHECK(look::choice_values(PSX_MENU_SESSION_CRT_FILTER) ==
          (std::vector<std::string>{"raw", "crt", "composite", "trinitron"}));
    CHECK(look::choice_values(PSX_MENU_SESSION_TEXTURE_FILTERING) ==
          (std::vector<std::string>{"nearest", "bilinear", "stable", "xbr"}));
    CHECK(look::choice_values(PSX_MENU_SESSION_DITHERING) == (std::vector<std::string>{"off", "on", "fine"}));
    CHECK(look::choice_values(PSX_MENU_SESSION_ANTIALIASING) ==
          (std::vector<std::string>{"off", "fxaa", "fxaa_hq"}));
    const int ires = PSX_MENU_SESSION_INTERNAL_RESOLUTION;
    CHECK(look::choice_index(ires, "default") == 0);
    CHECK(look::choice_index(ires, "1x") == 1);
    CHECK(look::choice_index(ires, "9x") == 9);
    CHECK(look::choice_index(ires, "display") == look::choice_count(ires) - 2);
    CHECK(look::choice_index(ires, "auto") == look::choice_count(ires) - 1);
    CHECK(std::string(look::choice_label(ires, 0)) == "Game default");
    CHECK(std::string(look::choice_label(ires, 1)) == "1x (Native)");
    CHECK(std::string(look::choice_label(ires, look::choice_count(ires) - 2)) == "Match display");
    CHECK(std::string(look::choice_label(ires, look::choice_count(ires) - 1)) == "Auto");
    CHECK(std::string(look::choice_label(PSX_MENU_SESSION_TEXTURE_FILTERING, 2)) == "Stable 3D (OpenGL)");
    CHECK(std::string(look::choice_label(PSX_MENU_SESSION_CRT_FILTER, 2)) == "composite");
}

static void launcher_choices_round_trip() {
    for (int row : kRows) {
        const auto* spec = look::spec(row);
        const int n = (int)look::choice_values(row).size();
        for (int i = 0; i < n; ++i) {
            look::Edits edits;
            CHECK(look::launcher_edits(row, i, edits));
            CHECK(!edits.empty() && edits[0].key == look::setting_id(row) && !edits[0].erase);
            const std::string v = look::value_after(edits);
            CHECK(spec && PSXRecompV4::player_setting_valid(*spec, v));
            CHECK(look::choice_index(row, v) == i);
        }
        look::Edits edits;
        CHECK(!look::launcher_edits(row, -1, edits));
        CHECK(!look::launcher_edits(row, n, edits));
        CHECK(look::choice_index(row, "bogus") == -1);
        CHECK(look::choice_index(row, "") == -1);
    }
    look::Edits edits;
    CHECK(look::launcher_edits(PSX_MENU_SESSION_PGXP, 1, edits));
    const auto* persp = find(edits, "video.perspective_texturing");
    CHECK(persp && persp->value == "true" && !persp->erase);
    CHECK(look::launcher_edits(PSX_MENU_SESSION_INTERNAL_RESOLUTION,
                               look::choice_index(PSX_MENU_SESSION_INTERNAL_RESOLUTION, "auto"), edits));
    CHECK(look::value_after(edits) == "auto");
    const auto* dyn = find(edits, "video.dynamic_resolution");
    CHECK(dyn && dyn->erase);
    CHECK(look::launcher_edits(PSX_MENU_SESSION_CRT_FILTER, 3, edits));
    CHECK(edits.size() == 1 && look::value_after(edits) == "trinitron");
}

static void fixed_lists_map_onto_the_same_keys() {
    const int counts[] = {7, 2, 2, 3, 2, 3, 4, 3};
    for (size_t r = 0; r < sizeof kRows / sizeof kRows[0]; ++r) {
        const int row = kRows[r];
        CHECK(look::legacy_count(row) == counts[r]);
        for (int i = 0; i < counts[r]; ++i) {
            look::Edits edits;
            CHECK(look::legacy_edits(row, i, "", edits));
            CHECK(!edits.empty() && edits[0].key == look::setting_id(row));
            const std::string v = look::value_after(edits);
            if (!edits[0].erase) CHECK(PSXRecompV4::player_setting_valid(*look::spec(row), v));
            CHECK(look::legacy_index(row, v, v) == i);
        }
        look::Edits edits;
        CHECK(!look::legacy_edits(row, -1, "", edits));
        CHECK(!look::legacy_edits(row, counts[r], "", edits));
    }
    look::Edits edits;
    /* Game default is the unset key. */
    CHECK(look::legacy_edits(PSX_MENU_SESSION_SMOOTHING, 0, "true", edits) && edits[0].erase);
    CHECK(look::legacy_edits(PSX_MENU_SESSION_TEXTURE_FILTERING, 0, "xbr", edits) && edits[0].erase);
    CHECK(look::legacy_index(PSX_MENU_SESSION_SMOOTHING, "", "true") == 0);
    CHECK(look::legacy_index(PSX_MENU_SESSION_SMOOTHING, "false", "false") == 2);
    /* CRT filter On keeps a model already chosen; else the plain CRT. */
    CHECK(look::legacy_edits(PSX_MENU_SESSION_CRT_FILTER, 1, "trinitron", edits) &&
          look::value_after(edits) == "trinitron");
    CHECK(look::legacy_edits(PSX_MENU_SESSION_CRT_FILTER, 1, "raw", edits) && look::value_after(edits) == "crt");
    CHECK(look::legacy_edits(PSX_MENU_SESSION_CRT_FILTER, 0, "trinitron", edits) && look::value_after(edits) == "raw");
    CHECK(look::legacy_index(PSX_MENU_SESSION_CRT_FILTER, "composite", "composite") == 1);
    /* PGXP switches perspective-correct textures with it. */
    CHECK(look::legacy_edits(PSX_MENU_SESSION_PGXP, 0, "", edits));
    const auto* persp = find(edits, "video.perspective_texturing");
    CHECK(persp && persp->value == "false");
    /* Values the fixed lists have no entry for. */
    const int ires = PSX_MENU_SESSION_INTERNAL_RESOLUTION;
    CHECK(look::legacy_index(ires, "16x", "16x") == 6);  /* 8x */
    CHECK(look::legacy_index(ires, "7x", "7x") == 5);    /* 6x */
    CHECK(look::legacy_index(ires, "auto", "auto") == 0);
    CHECK(look::legacy_index(ires, "", "") == 0);
    CHECK(look::legacy_index(PSX_MENU_SESSION_TEXTURE_FILTERING, "stable", "stable") == 0);
    CHECK(look::legacy_index(PSX_MENU_SESSION_DITHERING, "bogus", "bogus") == 0);
    CHECK(look::legacy_edits(ires, 3, "", edits) && look::value_after(edits) == "4x");
    const auto* dyn = find(edits, "video.dynamic_resolution");
    CHECK(dyn && dyn->erase);
}

static void other_settings_are_not_look_rows() {
    const int others[] = {0, PSX_MENU_SESSION_WINDOW_SCALE, PSX_MENU_SESSION_VOLUME,
                          PSX_MENU_SESSION_RESTART_GAME, 13, PSX_MENU_SESSION_DITHERING + 1,
                          PSX_MENU_SESSION_PGXP | PSX_MENU_SESSION_LAUNCHER_CHOICES};
    for (int s : others) {
        CHECK(!look::is_row(s));
        CHECK(look::setting_id(s) == nullptr);
        CHECK(look::choice_count(s) == 0);
        CHECK(look::choice_label(s, 0) == nullptr);
        CHECK(look::legacy_count(s) == 0);
        look::Edits edits;
        CHECK(!look::launcher_edits(s, 0, edits));
        CHECK(!look::legacy_edits(s, 0, "", edits));
    }
}

int main() {
    launcher_choices_match_the_launcher();
    launcher_choices_round_trip();
    fixed_lists_map_onto_the_same_keys();
    other_settings_are_not_look_rows();
    if (failures) {
        std::fprintf(stderr, "menu_look_choices_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("menu_look_choices_test: PASS\n");
    return 0;
}
