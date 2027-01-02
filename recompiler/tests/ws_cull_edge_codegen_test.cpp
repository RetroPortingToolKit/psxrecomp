// [widescreen.cull] bgez_sites and clip_edge_x_load_sites: config parsing,
// overlay-cache identity, emitted native code, main-EXE opcode guards (also
// for bltz_sites and branch_keep_sites), the bltz precedence under
// auto_screen_x, and the shared runtime math (ws_cull_edge.h) the emitted
// helpers call.
#include "code_generator.h"
#include "config_loader.h"
#include "control_flow.h"
#include "../../runtime/include/ws_cull_edge.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <cstdlib>
#include <process.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kBase = 0x80010000u;
int failures = 0;

void check(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

void append_word(std::vector<uint8_t>& bytes, uint32_t word) {
    bytes.push_back(static_cast<uint8_t>(word));
    bytes.push_back(static_cast<uint8_t>(word >> 8));
    bytes.push_back(static_cast<uint8_t>(word >> 16));
    bytes.push_back(static_cast<uint8_t>(word >> 24));
}

fs::path write_temp_config(const char* stem, const std::string& body) {
    const auto nonce = std::chrono::high_resolution_clock::now()
                           .time_since_epoch().count();
    fs::path path = fs::temp_directory_path() /
                    (std::string(stem) + "-" + std::to_string(nonce) + ".toml");
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << body;
    return path;
}

std::string base_config() {
    return R"toml([game]
name = "Cull Edge Test"
id = "TEST-00000"
exe = "TEST.EXE"
load_address = "0x80010000"
entry_pc = "0x80010000"
text_size = "0x1000"
stack_base = "0x801FFFF0"

[recompiler]
seeds = "seeds.txt"
out_dir = "generated"

[widescreen.cull]
guard_pixels = 0
slti_sites = ["0x80010020"]
bltz_sites = ["0x80010018"]
branch_keep_sites = ["0x80010040"]
)toml";
}

PSXRecompV4::GameConfig load(const std::string& body) {
    fs::path path = write_temp_config("ws-cull-edge", body);
    auto config = PSXRecompV4::load_game_config(path);
    fs::remove(path);
    return config;
}

bool load_throws_with(const std::string& body, const char* needle) {
    fs::path path = write_temp_config("ws-cull-edge-bad", body);
    bool matched = false;
    try {
        (void)PSXRecompV4::load_game_config(path);
    } catch (const std::exception& e) {
        matched = std::string(e.what()).find(needle) != std::string::npos;
    }
    fs::remove(path);
    return matched;
}

// A tiny function: <word> ; nop ; addiu v1,zero,1 ; jr ra ; nop. A branch in
// the first slot targets the jr (kBase+12).
PSXRecomp::GeneratedFunction generate_first_instruction(
    uint32_t first_word, const PSXRecomp::CodeGenConfig& config) {
    PSXRecomp::PS1Executable exe{};
    exe.header.load_address = kBase;
    exe.header.initial_pc = kBase;
    exe.header.file_size = 20;
    append_word(exe.code_data, first_word);
    append_word(exe.code_data, 0x00000000u);
    append_word(exe.code_data, 0x24030001u);
    append_word(exe.code_data, 0x03E00008u);
    append_word(exe.code_data, 0x00000000u);

    PSXRecomp::Function function{};
    function.start_addr = kBase;
    function.end_addr = kBase + 20u;
    function.size = 20u;
    function.name = "ws_cull_edge_test";

    PSXRecomp::ControlFlowAnalyzer analyzer(exe);
    const auto cfg = analyzer.analyze_function(function);
    PSXRecomp::CodeGenerator generator(exe, config);
    return generator.generate_function(function, cfg);
}

// Runs `body` in a child and reports whether it exited with a failure status.
// The main-EXE guards call std::exit(1), which a plain call cannot observe.
// Windows has no fork: the Nth call re-runs this binary as `--exit-probe N`,
// which repeats the tests but runs only the Nth body (every other call returns
// false unrun) and exits 0 when that body returns.
const char* g_self = nullptr;
int g_exit_probe = -1;
int g_probe_seq = 0;

template <class F>
bool exits_with_failure(F&& body) {
#if defined(_WIN32)
    const int seq = g_probe_seq++;
    if (g_exit_probe >= 0) {
        if (seq != g_exit_probe) return false;
        body();
        std::fflush(nullptr);
        std::_Exit(0);
    }
    std::fflush(nullptr);
    const std::string quoted = std::string("\"") + g_self + "\"";
    const std::string n = std::to_string(seq);
    const intptr_t rc = _spawnl(_P_WAIT, g_self, quoted.c_str(), "--exit-probe",
                                n.c_str(), nullptr);
    return rc > 0;
#else
    (void)g_probe_seq;
    std::fflush(nullptr);
    const pid_t pid = fork();
    if (pid == 0) {
        if (!std::freopen("/dev/null", "w", stderr)) _exit(3);
        body();
        _exit(0);
    }
    int status = 0;
    if (pid < 0 || waitpid(pid, &status, 0) != pid) return false;
    return WIFEXITED(status) && WEXITSTATUS(status) != 0;
#endif
}

constexpr uint32_t kBgezV0 = 0x04410002u;    // bgez  v0, +2
constexpr uint32_t kBltzV0 = 0x04400002u;    // bltz  v0, +2
constexpr uint32_t kLhV0 = 0x84820070u;      // lh    v0, 0x70(a0)
constexpr uint32_t kLhuV0 = 0x94820070u;     // lhu   v0, 0x70(a0)
constexpr uint32_t kLwV0 = 0x8C820070u;      // lw    v0, 0x70(a0)
constexpr uint32_t kAddiuV0 = 0x24820070u;   // addiu v0, a0, 0x70
constexpr uint32_t kLhZero = 0x84800070u;    // lh    zero, 0x70(a0)
constexpr uint32_t kBltzalV0 = 0x04500002u;  // bltzal v0, +2
constexpr uint32_t kBeqV0 = 0x10400002u;     // beq   v0, zero, +2
constexpr uint32_t kMfc2Sxy0 = 0x48026000u;  // mfc2  v0, SXY0 ($12)
constexpr uint32_t kMfc2Sz1 = 0x48028800u;   // mfc2  v0, SZ1 ($17)
constexpr uint32_t kJumpJr = 0x08004003u;    // j     kBase+12 (the jr)

void loader_parses_new_kinds() {
    auto config = load(base_config() + R"toml(bgez_sites = ["0x80010010", "0x80010014"]
clip_edge_x_load_sites = ["0x80010030"]
clip_edge_width = 368
)toml");
    check(config.ws_cull_bgez_sites ==
              std::vector<uint32_t>({0x80010010u, 0x80010014u}),
          "loader reads bgez_sites");
    check(config.ws_cull_clip_edge_x_load_sites ==
              std::vector<uint32_t>({0x80010030u}),
          "loader reads clip_edge_x_load_sites");
    check(PSXRecompV4::ws_cull_clip_edge_width(config) == 368u,
          "explicit clip_edge_width wins");

    auto defaults = load(base_config());
    check(defaults.ws_cull_bgez_sites.empty() &&
              defaults.ws_cull_clip_edge_x_load_sites.empty(),
          "new kinds default to empty");
    check(PSXRecompV4::ws_cull_clip_edge_width(defaults) == 0x140u,
          "clip_edge_width defaults to screen_w_imms[0]");

    auto ape = load(base_config() + "screen_w_imms = [\"0x181\"]\n");
    check(PSXRecompV4::ws_cull_clip_edge_width(ape) == 0x181u,
          "clip_edge_width follows a per-game screen_w_imms");

    check(load_throws_with(base_config() + "clip_edge_width = 0\n",
                           "clip_edge_width must be 1..1024"),
          "loader rejects a zero clip_edge_width");
}

void hash_identity_only_changes_when_used() {
    const std::string body = base_config();
    const auto plain = load(body);
    const auto explicit_empty = load(body + R"toml(bgez_sites = []
clip_edge_x_load_sites = []
clip_edge_width = 320
)toml");
    const uint32_t plain_hash = PSXRecompV4::overlay_codegen_config_hash(plain);
    check(plain_hash == PSXRecompV4::overlay_codegen_config_hash(explicit_empty),
          "empty new lists (and an unused width) leave the overlay hash unchanged");

    // Pinned against the hash layout before these kinds existed, computed
    // from this exact config with the previous config_loader.cpp. A change
    // here invalidates every title's overlay cache; do it deliberately.
    check(plain_hash == 0xE3B85230u,
          "hash of a config without the new kinds matches the pre-change layout");

    const auto with_bgez = load(body + "bgez_sites = [\"0x80010010\"]\n");
    check(plain_hash != PSXRecompV4::overlay_codegen_config_hash(with_bgez),
          "bgez_sites enter the overlay hash when non-empty");
    const auto with_clip = load(body + "clip_edge_x_load_sites = [\"0x80010030\"]\n");
    const uint32_t clip_hash = PSXRecompV4::overlay_codegen_config_hash(with_clip);
    check(plain_hash != clip_hash,
          "clip_edge_x_load_sites enter the overlay hash when non-empty");
    const auto with_clip_w = load(body + "clip_edge_x_load_sites = [\"0x80010030\"]\n"
                                         "clip_edge_width = 368\n");
    check(clip_hash != PSXRecompV4::overlay_codegen_config_hash(with_clip_w),
          "clip_edge_width enters the hash with its sites");
}

void codegen_emits_bgez() {
    PSXRecomp::CodeGenConfig config{};
    config.emit_comments = true;
    const auto vanilla = generate_first_instruction(kBgezV0, config).full_code;
    check(vanilla.find("(int32_t)cpu->gpr[2] >= 0") != std::string::npos,
          "unlisted bgez stays vanilla");
    check(vanilla.find("psx_ws_cull_bgez") == std::string::npos,
          "unlisted bgez does not call the helper");

    config.ws_cull_bgez_sites.insert(kBase);
    const auto widened = generate_first_instruction(kBgezV0, config).full_code;
    check(widened.find("psx_ws_cull_bgez(cpu->gpr[2]) /* ws cull (left keep) */") !=
              std::string::npos,
          "listed bgez routes through psx_ws_cull_bgez");
}

void codegen_emits_clip_edge_loads() {
    PSXRecomp::CodeGenConfig config{};
    config.emit_comments = true;
    config.ws_cull_clip_edge_x_load_sites.insert(kBase);

    const auto lh = generate_first_instruction(kLhV0, config).full_code;
    check(lh.find("cpu->gpr[2] = psx_ws_clip_edge_x((uint32_t)(int32_t)(int16_t)"
                  "psx_cyc_load_half(cpu, cpu->gpr[4] + 112, 2, 0x10u), 320u);") !=
              std::string::npos,
          "lh clip bound is sign-extended then widened against 320");

    const auto lhu = generate_first_instruction(kLhuV0, config).full_code;
    check(lhu.find("cpu->gpr[2] = psx_ws_clip_edge_x((uint32_t)"
                   "psx_cyc_load_half(cpu, cpu->gpr[4] + 112, 2, 0x10u), 320u);") !=
              std::string::npos,
          "lhu clip bound is zero-extended then widened");

    config.ws_cull_clip_edge_width = 368;
    const auto lw = generate_first_instruction(kLwV0, config).full_code;
    check(lw.find("cpu->gpr[2] = psx_ws_clip_edge_x("
                  "psx_cyc_load_word(cpu, cpu->gpr[4] + 112, 2, 0x10u), 368u);") !=
              std::string::npos,
          "lw clip bound uses the configured width");

    PSXRecomp::CodeGenConfig plain{};
    const auto vanilla = generate_first_instruction(kLhV0, plain).full_code;
    check(vanilla.find("psx_ws_clip_edge_x") == std::string::npos,
          "unlisted lh stays vanilla");
}

void main_exe_guards_fail_the_build() {
    PSXRecomp::CodeGenConfig bgez{};
    bgez.ws_cull_bgez_sites.insert(kBase);
    check(exits_with_failure([&] { generate_first_instruction(kBltzV0, bgez); }),
          "a bgez site holding bltz fails main-EXE generation");
    check(exits_with_failure([&] { generate_first_instruction(kAddiuV0, bgez); }),
          "a bgez site holding a non-branch fails main-EXE generation");

    PSXRecomp::CodeGenConfig clip{};
    clip.ws_cull_clip_edge_x_load_sites.insert(kBase);
    check(exits_with_failure([&] { generate_first_instruction(kAddiuV0, clip); }),
          "a clip-edge site holding a non-load fails main-EXE generation");
    check(exits_with_failure([&] { generate_first_instruction(kLhZero, clip); }),
          "a clip-edge load into $zero fails main-EXE generation");

    // Captured overlays may hold unrelated code at a listed address: keep it.
    bgez.overlay_mode = true;
    const auto overlay_bltz = generate_first_instruction(kBltzV0, bgez).full_code;
    check(overlay_bltz.find("(int32_t)cpu->gpr[2] < 0") != std::string::npos &&
              overlay_bltz.find("psx_ws_cull_bgez") == std::string::npos,
          "overlay variant at a bgez site stays vanilla");
    clip.overlay_mode = true;
    const auto overlay_addiu = generate_first_instruction(kAddiuV0, clip).full_code;
    check(overlay_addiu.find("psx_ws_clip_edge_x") == std::string::npos,
          "overlay variant at a clip-edge site stays vanilla");
}

// bltz_sites and branch_keep_sites get the same main-EXE guard as bgez_sites
// (docs/WIDESCREEN.md "Explicit screen-X cull sites"); jumps, which never
// reach generate_branch_condition, are checked at the block exit.
void branch_site_guards() {
    PSXRecomp::CodeGenConfig bltz{};
    bltz.ws_cull_bltz_sites.insert(kBase);
    check(generate_first_instruction(kBltzV0, bltz).full_code.find(
              "psx_ws_cull_bltz(cpu->gpr[2])") != std::string::npos,
          "a bltz site on bltz emits the helper");
    check(!exits_with_failure([&] { generate_first_instruction(kBltzV0, bltz); }),
          "a bltz site on bltz generates");
    check(exits_with_failure([&] { generate_first_instruction(kBgezV0, bltz); }),
          "a bltz site holding bgez fails main-EXE generation");
    check(exits_with_failure([&] { generate_first_instruction(kBltzalV0, bltz); }),
          "a bltz site holding bltzal fails main-EXE generation");
    check(exits_with_failure([&] { generate_first_instruction(kAddiuV0, bltz); }),
          "a bltz site holding a non-branch fails main-EXE generation");
    check(exits_with_failure([&] { generate_first_instruction(kJumpJr, bltz); }),
          "a bltz site holding a jump fails main-EXE generation");

    PSXRecomp::CodeGenConfig bgez{};
    bgez.ws_cull_bgez_sites.insert(kBase);
    check(exits_with_failure([&] { generate_first_instruction(kJumpJr, bgez); }),
          "a bgez site holding a jump fails main-EXE generation");

    PSXRecomp::CodeGenConfig keep{};
    keep.ws_cull_branch_keep_sites.insert(kBase);
    check(generate_first_instruction(kBeqV0, keep).full_code.find(
              "ws branch keep") != std::string::npos,
          "a branch-keep site on beq keeps the branch while wide");
    check(!exits_with_failure([&] { generate_first_instruction(kBeqV0, keep); }) &&
              !exits_with_failure([&] { generate_first_instruction(kBgezV0, keep); }) &&
              !exits_with_failure([&] { generate_first_instruction(kBltzalV0, keep); }),
          "a branch-keep site on a conditional branch generates");
    check(exits_with_failure([&] { generate_first_instruction(kAddiuV0, keep); }),
          "a branch-keep site holding a non-branch fails main-EXE generation");
    check(exits_with_failure([&] { generate_first_instruction(kJumpJr, keep); }),
          "a branch-keep site holding a jump fails main-EXE generation");

    // Captured overlays may hold unrelated code at a listed address: keep it.
    bltz.overlay_mode = true;
    keep.overlay_mode = true;
    check(!exits_with_failure([&] { generate_first_instruction(kAddiuV0, bltz); }) &&
              !exits_with_failure([&] { generate_first_instruction(kJumpJr, bltz); }) &&
              !exits_with_failure([&] { generate_first_instruction(kAddiuV0, keep); }),
          "overlay variants at bltz/branch-keep sites generate vanilla code");
    check(generate_first_instruction(kBgezV0, bltz).full_code.find(
              "psx_ws_cull_bltz") == std::string::npos,
          "overlay variant at a bltz site stays vanilla");
}

// In overlay code a listed address whose instruction matches is widened like
// the main EXE (the dirty-RAM interpreter does the same), so the shard must
// link both helpers: overlay_dispatch_preamble.c.inc defines them
// (overlay_shim_compile_contract, overlay_widescreen_callbacks).
void overlay_matching_sites_emit_helpers() {
    PSXRecomp::CodeGenConfig bgez{};
    bgez.ws_cull_bgez_sites.insert(kBase);
    bgez.overlay_mode = true;
    check(generate_first_instruction(kBgezV0, bgez).full_code.find(
              "psx_ws_cull_bgez(cpu->gpr[2])") != std::string::npos,
          "overlay bgez at a bgez site emits psx_ws_cull_bgez");
    PSXRecomp::CodeGenConfig clip{};
    clip.ws_cull_clip_edge_x_load_sites.insert(kBase);
    clip.overlay_mode = true;
    check(generate_first_instruction(kLhV0, clip).full_code.find(
              "psx_ws_clip_edge_x(") != std::string::npos,
          "overlay lh at a clip-edge site emits psx_ws_clip_edge_x");
}

void shared_decls_include_new_helpers() {
    PSXRecomp::PS1Executable exe{};
    exe.header.load_address = kBase;
    PSXRecomp::CodeGenerator generator(exe);
    std::vector<PSXRecomp::GeneratedFunction> functions;
    const auto decls = generator.build_shared_decls_header(functions);
    check(decls.find("psx_ws_cull_bgez(uint32_t v)") != std::string::npos,
          "shared declarations include psx_ws_cull_bgez");
    check(decls.find("psx_ws_clip_edge_x(uint32_t v, uint32_t w)") != std::string::npos,
          "shared declarations include psx_ws_clip_edge_x");
    check(decls.find("psx_ws_sxy_read_x(uint32_t sxy, uint32_t w)") != std::string::npos,
          "shared declarations include psx_ws_sxy_read_x");
}

void masked_reject_sites() {
    const std::string plain = base_config();
    const std::string body = plain + R"toml(
[[widescreen.cull.masked_reject]]
address = "0x80010000"
expected = "0x14800002"
reject_mask = "0xFFFF0000"
)toml";
    const auto loaded = load(body);
    check(loaded.ws_cull_masked_reject_sites.size() == 1, "load guarded masked reject");
    check(PSXRecompV4::overlay_codegen_config_hash(load(plain)) !=
          PSXRecompV4::overlay_codegen_config_hash(loaded), "masked reject affects cache identity");
    auto changed = loaded;
    changed.ws_cull_masked_reject_sites[0].reject_mask = 0xFF000000u;
    check(PSXRecompV4::overlay_codegen_config_hash(changed) !=
          PSXRecompV4::overlay_codegen_config_hash(loaded), "reject mask affects cache identity");
    PSXRecomp::CodeGenConfig config{};
    config.ws_cull_masked_reject_sites = loaded.ws_cull_masked_reject_sites;
    const auto code = generate_first_instruction(0x14800002u, config).full_code;
    check(code.find("psx_ws_masked_reject(cpu->gpr[4], 0xFFFF0000u)") != std::string::npos,
          "native branch emits guarded masked predicate");
    config.overlay_mode = true;
    const auto other = generate_first_instruction(0x14800003u, config).full_code;
    check(other.find("psx_ws_masked_reject(") == std::string::npos,
          "overlay with another instruction stays vanilla");

    const std::string flag_body = plain + R"toml(
[[widescreen.cull.masked_reject]]
address = "0x80010000"
expected = "0x04400002"
reject_mask = "0x7F87A000"
)toml";
    const auto flag_config = load(flag_body);
    config.ws_cull_masked_reject_sites = flag_config.ws_cull_masked_reject_sites;
    config.overlay_mode = false;
    const auto flags = generate_first_instruction(kBltzV0, config).full_code;
    check(flags.find("psx_ws_x_margin() > 0 ? psx_ws_masked_reject(cpu->gpr[2], 0x7F87A000u) : ((int32_t)cpu->gpr[2] < 0)") != std::string::npos,
          "GTE summary branch preserves signed predicate at 4:3");
    check(load_throws_with(plain + R"toml(
[[widescreen.cull.masked_reject]]
address = "0x80010000"
expected = "0x04500002"
reject_mask = "0x7F87A000"
)toml", "BLTZ reg"), "masked reject excludes link branch");
    config.overlay_mode = true;
    const auto mismatched_flags = generate_first_instruction(kBgezV0, config).full_code;
    check(mismatched_flags.find("psx_ws_masked_reject(") == std::string::npos,
          "GTE overlay opcode mismatch keeps signed vanilla branch");
}

// ---- [[widescreen.cull.sxy]] ----------------------------------------------
// The Wild 9 (SLUS-00425) shapes, relocated to kBase. Tri: the fold has GTE
// reads and stores between its ANDs and one instruction before the consumer.
//   +00 and at,t0,s1   +04 mfc2 t3,$14   +08 and at,s4,at   +0C sw t0,8(a0)
//   +10 and at,t3,at   +14 sub t0,s0,t0  +18 bne at,zero,+1 ; nop ; jr ra ; nop
// Quad: four contiguous ANDs, then the consumer.
const std::vector<uint32_t> kTriWords = {
    0x01110824u, 0x480B7000u, 0x02810824u, 0xAC880008u, 0x01610824u,
    0x02084022u, 0x14200001u, 0x00000000u, 0x03E00008u, 0x00000000u};
const std::vector<uint32_t> kQuadWords = {
    0x01110824u, 0x02810824u, 0x01610824u, 0x01210824u, 0x14200001u,
    0x00000000u, 0x03E00008u, 0x00000000u};

PSXRecomp::GeneratedFunction generate_words(const std::vector<uint32_t>& words,
                                            const PSXRecomp::CodeGenConfig& config) {
    PSXRecomp::PS1Executable exe{};
    exe.header.load_address = kBase;
    exe.header.initial_pc = kBase;
    exe.header.file_size = (uint32_t)(4 * words.size());
    for (uint32_t w : words) append_word(exe.code_data, w);
    PSXRecomp::Function function{};
    function.start_addr = kBase;
    function.end_addr = kBase + 4u * (uint32_t)words.size();
    function.size = 4u * (uint32_t)words.size();
    function.name = "ws_cull_sxy_test";
    PSXRecomp::ControlFlowAnalyzer analyzer(exe);
    const auto cfg = analyzer.analyze_function(function);
    PSXRecomp::CodeGenerator generator(exe, config);
    return generator.generate_function(function, cfg);
}

struct SxyToml {
    std::string kind = "tri";
    std::string vertex_regs = "[8, 20, 11]";
    std::string fold_addresses = R"(["0x80010000", "0x80010008", "0x80010010"])";
    std::string fold_expected = R"(["0x01110824", "0x02810824", "0x01610824"])";
    std::string consumer_address = "0x80010018";
    std::string consumer_expected = "0x14200001";
    std::string str() const {
        return "\n[[widescreen.cull.sxy]]\nkind = \"" + kind + "\"\n" +
               "vertex_regs = " + vertex_regs + "\n" +
               "fold_addresses = " + fold_addresses + "\n" +
               "fold_expected = " + fold_expected + "\n" +
               "consumer_address = \"" + consumer_address + "\"\n" +
               "consumer_expected = \"" + consumer_expected + "\"\n";
    }
};

SxyToml quad_toml() {
    SxyToml q;
    q.kind = "quad";
    q.vertex_regs = "[8, 20, 11, 9]";
    q.fold_addresses = R"(["0x80010000", "0x80010004", "0x80010008", "0x8001000C"])";
    q.fold_expected = R"(["0x01110824", "0x02810824", "0x01610824", "0x01210824"])";
    q.consumer_address = "0x80010010";
    return q;
}

void sxy_loader() {
    const auto tri = load(base_config() + SxyToml{}.str());
    check(tri.ws_cull_sxy_sites.size() == 1, "loader reads a tri sxy site");
    const auto& t = tri.ws_cull_sxy_sites.at(0);
    check(t.vertices == 3 && t.vertex_regs == std::vector<uint32_t>({8, 20, 11}) &&
              t.fold_addresses == std::vector<uint32_t>({0x80010000u, 0x80010008u, 0x80010010u}) &&
              t.fold_expected == std::vector<uint32_t>({0x01110824u, 0x02810824u, 0x01610824u}) &&
              t.consumer_address == 0x80010018u && t.consumer_expected == 0x14200001u,
          "tri sxy site fields");
    const auto quad = load(base_config() + quad_toml().str());
    check(quad.ws_cull_sxy_sites.size() == 1 && quad.ws_cull_sxy_sites[0].vertices == 4,
          "loader reads a quad sxy site");
    check(load(base_config()).ws_cull_sxy_sites.empty(), "sxy defaults to empty");

    // Operands may be written in either order; beq is a consumer as well.
    SxyToml swapped;
    swapped.fold_expected = R"(["0x02280824", "0x00340824", "0x002B0824"])";
    swapped.consumer_expected = "0x10010001";
    check(load(base_config() + swapped.str()).ws_cull_sxy_sites.size() == 1,
          "swapped AND operands and a beq zero,at consumer are accepted");

    auto bad = [&](SxyToml site, const char* needle, const char* what) {
        check(load_throws_with(base_config() + site.str(), needle), what);
    };
    SxyToml s;
    s = {}; s.kind = "pent";
    bad(s, "kind must be", "unknown kind");
    s = {}; s.vertex_regs = "[8, 20]";
    bad(s, "needs exactly 3", "tri with two vertex_regs");
    s = quad_toml(); s.fold_expected = R"(["0x01110824", "0x02810824", "0x01610824"])";
    bad(s, "needs exactly 4", "quad with three AND words");
    s = {}; s.vertex_regs = "[8, 8, 11]";
    bad(s, "must be distinct", "repeated vertex register");
    s = {}; s.vertex_regs = "[8, 20, 0]";
    bad(s, "not a GPR", "$zero vertex register");
    s = {}; s.vertex_regs = "[8, 20, 1]";
    bad(s, "is the fold register", "vertex register equal to the fold register");
    s = {}; s.vertex_regs = "[8, 20, 12]";
    bad(s, "does not read vertex register 12", "AND does not read its vertex");
    s = {}; s.vertex_regs = "[8, 20, 17]";
    s.fold_expected = R"(["0x01140824", "0x02810824", "0x02210824"])";
    bad(s, "separate mask register", "first AND combines two vertices");
    s = {}; s.fold_expected = R"(["0x01110824", "0x02811024", "0x01610824"])";
    bad(s, "same destination", "AND into another register");
    s = {}; s.fold_expected = R"(["0x01110825", "0x02810824", "0x01610824"])";
    bad(s, "must be `and r", "OR in the fold");
    s = {}; s.fold_expected = R"(["0x01110824", "0x02910824", "0x01610824"])";
    bad(s, "with the fold register", "later AND not chained through the fold register");
    s = {}; s.fold_expected = R"(["0x01100024", "0x02800024", "0x01600024"])";
    bad(s, "must not write $zero", "fold into $zero");
    s = {}; s.consumer_expected = "0x14220001";
    bad(s, "beq/bne of the fold register", "consumer compares with another register");
    s = {}; s.consumer_expected = "0x04200001";
    bad(s, "beq/bne of the fold register", "consumer is bltz");
    s = {}; s.consumer_address = "0x8001002C";
    bad(s, "within 4 instructions", "consumer too far from the fold");
    s = {}; s.fold_addresses = R"(["0x80010008", "0x80010000", "0x80010010"])";
    bad(s, "must follow", "fold addresses out of order");
    s = {}; s.consumer_address = "0x80010010";
    bad(s, "must follow", "consumer on the last AND");
    s = {}; s.fold_addresses = R"(["0x80010000", "0xA0010008", "0x80010010"])";
    bad(s, "segment of the first AND", "fold crossing segments");
    s = {}; s.fold_addresses = R"(["0x80010000", "0x8001000A", "0x80010010"])";
    bad(s, "word-aligned", "misaligned AND");
    check(load_throws_with(base_config() + SxyToml{}.str() + quad_toml().str(),
                           "already used by another sxy site"),
          "two sites sharing a physical address");
}

void sxy_hash_identity() {
    const auto plain = load(base_config());
    const auto with = load(base_config() + SxyToml{}.str());
    check(PSXRecompV4::overlay_codegen_config_hash(plain) !=
              PSXRecompV4::overlay_codegen_config_hash(with),
          "an sxy site changes the overlay-cache identity");
    auto changed = with;
    changed.ws_cull_sxy_sites[0].consumer_expected = 0x10200001u;
    check(PSXRecompV4::overlay_codegen_config_hash(changed) !=
              PSXRecompV4::overlay_codegen_config_hash(with),
          "the consumer word is part of the overlay-cache identity");
    changed = with;
    changed.ws_cull_sxy_sites[0].vertex_regs[2] = 12u;
    check(PSXRecompV4::overlay_codegen_config_hash(changed) !=
              PSXRecompV4::overlay_codegen_config_hash(with),
          "the vertex registers are part of the overlay-cache identity");
}

bool has_text(const std::string& code, const char* needle) {
    return code.find(needle) != std::string::npos;
}

void sxy_codegen() {
    PSXRecomp::CodeGenConfig config{};
    const auto vanilla_tri = generate_words(kTriWords, config).full_code;
    check(!has_text(vanilla_tri, "psx_ws_cull_sxy_and"), "no sxy site: vanilla ANDs");

    config.ws_cull_sxy_sites = load(base_config() + SxyToml{}.str()).ws_cull_sxy_sites;
    const auto tri = generate_words(kTriWords, config).full_code;
    check(has_text(tri, "cpu->gpr[1] = psx_ws_cull_sxy_and(cpu->gpr[17], cpu->gpr[8]);"),
          "tri AND 0 seeds from the mask with vertex t0");
    check(has_text(tri, "cpu->gpr[1] = psx_ws_cull_sxy_and(cpu->gpr[1], cpu->gpr[20]);"),
          "tri AND 1 folds vertex s4");
    check(has_text(tri, "cpu->gpr[1] = psx_ws_cull_sxy_and(cpu->gpr[1], cpu->gpr[11]);"),
          "tri AND 2 folds vertex t3");
    check(!has_text(tri, "cpu->gpr[1] = cpu->gpr[8] & cpu->gpr[17];"),
          "tri vanilla AND is replaced");
    check(!exits_with_failure([&] { generate_words(kTriWords, config); }),
          "a matching tri fold generates");

    PSXRecomp::CodeGenConfig qconfig{};
    qconfig.ws_cull_sxy_sites = load(base_config() + quad_toml().str()).ws_cull_sxy_sites;
    const auto quad = generate_words(kQuadWords, qconfig).full_code;
    check(has_text(quad, "cpu->gpr[1] = psx_ws_cull_sxy_and(cpu->gpr[17], cpu->gpr[8]);") &&
              has_text(quad, "cpu->gpr[1] = psx_ws_cull_sxy_and(cpu->gpr[1], cpu->gpr[20]);") &&
              has_text(quad, "cpu->gpr[1] = psx_ws_cull_sxy_and(cpu->gpr[1], cpu->gpr[11]);") &&
              has_text(quad, "cpu->gpr[1] = psx_ws_cull_sxy_and(cpu->gpr[1], cpu->gpr[9]);"),
          "quad folds all four vertices");

    // The guest's own consumer branch is untouched.
    check(has_text(quad, "cpu->gpr[1] != cpu->gpr[0]") || has_text(quad, "cpu->gpr[1] != 0"),
          "the consumer bne is the vanilla branch");

    // Any word of the fold or the consumer that differs: main EXE fails,
    // an overlay variant keeps every AND vanilla.
    for (size_t i : {size_t(1), size_t(2), size_t(6)}) {
        auto words = kTriWords;
        if (i == 1) words[2] = 0x02810825u;  // the second AND is an OR
        if (i == 2) words[4] = 0x01710824u;  // the last AND reads s1
        if (i == 6) words[6] = 0x10200001u;  // beq instead of bne
        check(exits_with_failure([&] { generate_words(words, config); }),
              "a mismatching tri fold fails main-EXE generation");
        auto overlay = config;
        overlay.overlay_mode = true;
        const auto code = generate_words(words, overlay).full_code;
        check(!has_text(code, "psx_ws_cull_sxy_and"),
              "an overlay variant with any mismatching word stays vanilla");
    }
    auto overlay = config;
    overlay.overlay_mode = true;
    check(has_text(generate_words(kTriWords, overlay).full_code,
                   "psx_ws_cull_sxy_and(cpu->gpr[17], cpu->gpr[8])"),
          "an overlay with the exact fold emits the helper");

    // Declared only for a config that lists sxy sites.
    PSXRecomp::PS1Executable exe{};
    exe.header.load_address = kBase;
    std::vector<PSXRecomp::GeneratedFunction> functions;
    check(!has_text(PSXRecomp::CodeGenerator(exe).build_shared_decls_header(functions),
                    "psx_ws_cull_sxy_and"),
          "a config without sxy sites does not declare the helper");
    check(has_text(PSXRecomp::CodeGenerator(exe, config).build_shared_decls_header(functions),
                   "extern uint32_t psx_ws_cull_sxy_and(uint32_t acc, uint32_t sxy);"),
          "a config with sxy sites declares the helper");
}

uint32_t pack_sxy(int x, int y) {
    return ((uint32_t)(uint16_t)(int16_t)y << 16) | (uint16_t)(int16_t)x;
}

uint32_t sxy_fold(const uint32_t* v, int n, uint32_t mask, int32_t m) {
    uint32_t r = psx_ws_sxy_and_value(mask, v[0], m);
    for (int k = 1; k < n; k++) r = psx_ws_sxy_and_value(r, v[k], m);
    return r;
}

// Every tri (and a quad sweep) over the edge values: at margin 0 the fold is
// the vanilla AND word for any mask; widened, it differs from vanilla only in
// bit 15, which then means "every X < -m". Bit 31 (all Y above the screen)
// and the right/bottom side (a separate chain in the guest) are unchanged.
void sxy_runtime_math() {
    const int xs[] = {-1024, -200, -54, -53, -52, -1, 0, 1, 160, 319, 320, 1023};
    const int ys[] = {-1024, -1, 0, 1, 239, 240};
    std::vector<uint32_t> pts;
    for (int x : xs) for (int y : ys) pts.push_back(pack_sxy(x, y));
    const uint32_t masks[] = {0x80008000u, 0xFFFFFFFFu, 0x00008000u, 0x80000000u};
    int bad0 = 0, badm = 0;
    for (uint32_t mask : masks)
        for (uint32_t a : pts) for (uint32_t b : pts) for (uint32_t c : pts) {
            const uint32_t v[3] = {a, b, c};
            const uint32_t vanilla = mask & a & b & c;
            if (sxy_fold(v, 3, mask, 0) != vanilla) bad0++;
            for (int32_t m : {53, 192}) {
                bool all_left = true;
                for (uint32_t p : v) all_left &= (int16_t)(p & 0xFFFFu) < -m;
                const uint32_t want = (vanilla & ~0x8000u) |
                                      (all_left ? (vanilla & 0x8000u) : 0u);
                if (sxy_fold(v, 3, mask, m) != want) badm++;
            }
        }
    for (uint32_t a : pts) for (uint32_t d : pts) {
        const uint32_t v[4] = {a, pack_sxy(-300, 10), pack_sxy(-60, -5), d};
        const uint32_t vanilla = 0x80008000u & v[0] & v[1] & v[2] & v[3];
        if (sxy_fold(v, 4, 0x80008000u, 0) != vanilla) bad0++;
        bool all_left = true;
        for (uint32_t p : v) all_left &= (int16_t)(p & 0xFFFFu) < -53;
        const uint32_t want = (vanilla & ~0x8000u) | (all_left ? (vanilla & 0x8000u) : 0u);
        if (sxy_fold(v, 4, 0x80008000u, 53) != want) badm++;
    }
    check(bad0 == 0, "the sxy fold is the vanilla AND at margin 0");
    check(badm == 0, "widened, the sxy fold differs only in bit 15 = every X < -m");

    // Spot checks at 16:9 on 320 wide (margin 53), mask 0x80008000.
    const uint32_t mask = 0x80008000u;
    uint32_t v[3] = {pack_sxy(-60, 10), pack_sxy(-54, 20), pack_sxy(-100, 30)};
    check(sxy_fold(v, 3, mask, 53) == 0x8000u, "all vertices left of -m: rejected");
    v[1] = pack_sxy(-53, 20);
    check(sxy_fold(v, 3, mask, 53) == 0u, "one vertex in the revealed band: kept");
    check(sxy_fold(v, 3, mask, 0) == 0x8000u, "the same triangle is rejected at 4:3");
    uint32_t up[3] = {pack_sxy(-10, -1), pack_sxy(100, -5), pack_sxy(5, -9)};
    check(sxy_fold(up, 3, mask, 53) == 0x80000000u, "all above the screen: still rejected");
    check(psx_ws_sxy_and_value(0x8000u, pack_sxy(-5, 0), -7) == 0x8000u,
          "a negative margin is treated as 0");
}

// A listed bltz follows the precedence bltz_sites, then screen_x_sites, then
// the auto_screen_x classifier, the order the dirty-RAM interpreter applies
// (docs/WIDESCREEN.md). The function qualifies for auto_screen_x (a width and
// a height compare) and its bltz is a classified left-edge reject (the width
// compare in its delay slot):
//   +00 bltz t0,+2   +04 slti v0,a0,0x140   +08 slti v1,a1,0xE0 ; jr ra ; nop
void bltz_precedence_with_auto_screen_x(bool overlay_mode) {
    const std::vector<uint32_t> words = {
        0x05000002u, 0x28820140u, 0x28A300E0u, 0x03E00008u, 0x00000000u};
    const char* const low = "psx_ws_cull_bltz(cpu->gpr[8])";
    const char* const high = "psx_ws_cull_bltz_hi(cpu->gpr[8])";
    PSXRecomp::CodeGenConfig config{};
    config.overlay_mode = overlay_mode;
    config.ws_auto_screen_x_cull = true;

    const auto classified = generate_words(words, config).full_code;
    check(has_text(classified, low) && !has_text(classified, high),
          "auto_screen_x classifies the bltz as a left-edge reject");

    config.ws_cull_screen_x_sites.insert(kBase);
    const auto screen_x = generate_words(words, config).full_code;
    check(has_text(screen_x, high) && !has_text(screen_x, low),
          "screen_x_sites wins over the auto_screen_x classifier");

    config.ws_cull_bltz_sites.insert(kBase);
    const auto both = generate_words(words, config).full_code;
    check(has_text(both, low) && !has_text(both, high),
          "bltz_sites wins over screen_x_sites under auto_screen_x");
}

// The bound of a counted loop has the shape of a right-edge reject. Widening it
// runs extra passes that write past what the loop fills (Vigilante 8's screen
// fade builds 2 * 20 * 15 tiles in a buffer of exactly that size).
void loop_bounds_stay_vanilla(bool overlay_mode) {
    constexpr uint32_t kHeight = 0x288200F0u;      // slti v0,a0,0xF0 (the signature)
    constexpr uint32_t kBnezTop = 0x14400000u;     // bnez v0,...
    const auto widened = [&](const std::vector<uint32_t>& words) {
        PSXRecomp::CodeGenConfig config{};
        config.overlay_mode = overlay_mode;
        config.ws_auto_screen_x_cull = true;
        config.ws_cull_w_imms = {0x140u};
        config.ws_cull_h_imms = {0xF0u};
        return has_text(generate_words(words, config).full_code, "psx_ws_cull_slti");
    };
    const auto back = [](uint32_t branch, int words) {
        return branch | static_cast<uint16_t>(-words);
    };
    // x + 16 through another register, as in the fade's tile loop.
    check(!widened({0x00009021u,                   // move  s2,zero
                    0x26420010u,                   // top: addiu v0,s2,16
                    0xA4720000u,                   // sh    s2,0(v1)
                    0x00409021u,                   // move  s2,v0
                    0x2A420140u,                   // slti  v0,s2,0x140
                    back(kBnezTop, 5), 0x24630028u,
                    kHeight, 0x03E00008u, 0u}),
          "a loop over x with a fixed step keeps its bound");
    // A 16-bit counter, moved on in the delay slot.
    check(!widened({0x00102400u,                   // top: sll  a0,s0,16
                    0x00042403u,                   // sra   a0,a0,16
                    0x28820140u,                   // slti  v0,a0,0x140
                    back(kBnezTop, 4), 0x26100001u,
                    kHeight, 0x03E00008u, 0u}),
          "a 16-bit loop counter keeps its bound");
    // Tested at the top, closed by `j`.
    check(!widened({0x2A020140u,                   // top: slti v0,s0,0x140
                    0x10400004u, 0u,               // beqz  v0,out
                    0xA4700000u,                   // sh    s0,0(v1)
                    0x08004000u, 0x26100010u,      // j top; addiu s0,s0,16
                    kHeight, 0x03E00008u, 0u}),
          "a loop that is tested at its top keeps its bound");
    // Real rejects: a loaded X in a loop over vertices, and one outside a loop.
    check(widened({0x84900000u,                    // top: lh s0,0(a0)
                   0x2A020140u,                    // slti  v0,s0,0x140
                   back(kBnezTop, 3), 0x24840004u,
                   kHeight, 0x03E00008u, 0u}),
          "a loaded X is still a reject inside a loop");
    check(widened({0x26100010u,                    // addiu s0,s0,16
                   0x2A020140u,                    // slti  v0,s0,0x140
                   0x10400002u, 0u, 0u,            // beqz  v0,out
                   kHeight, 0x03E00008u, 0u}),
          "a compare outside a loop is still a reject");
}

void guarded_nclip_branches() {
    PSXRecomp::CodeGenConfig config{};
    config.ws_cull_nclip_exact_sites.insert(kBase);
    const auto left = generate_first_instruction(kBltzV0, config).full_code;
    const auto right = generate_first_instruction(kBgezV0, config).full_code;
    check(left.find("psx_ws_nclip_branch(") != std::string::npos &&
              left.find("gte_nclip_exact_sign(") == std::string::npos &&
              left.find("cpu->gpr[2] < 0") != std::string::npos,
          "BLTZ uses the word-guarded handedness consumer and vanilla fallback");
    check(right.find("psx_ws_nclip_branch(") != std::string::npos &&
              right.find("cpu->gpr[2] >= 0") != std::string::npos,
          "BGEZ uses the same word-guarded handedness consumer");
}

void runtime_math() {
    // Identity at 4:3 (margin 0) for every input.
    for (int32_t v : {-1000, -54, -53, -1, 0, 1, 98, 222, 319, 320, 321, 1000}) {
        check(psx_ws_cull_bgez_value(v, 0) == (v >= 0 ? 1 : 0),
              "bgez is vanilla at margin 0");
        check(psx_ws_clip_edge_x_value((uint32_t)v, 320u, 0) == (uint32_t)v,
              "clip edge is the identity at margin 0");
    }
    // 16:9 on a 320-wide display: margin 53.
    check(psx_ws_cull_bgez_value(-53, 53) == 1, "bgez keeps x = -m");
    check(psx_ws_cull_bgez_value(-54, 53) == 0, "bgez rejects x < -m");
    check(psx_ws_cull_bgez_value(-5, 53) == 1, "bgez keeps the revealed band");
    check(psx_ws_clip_edge_x_value(0u, 320u, 53) == (uint32_t)-53,
          "left screen edge moves to -m");
    check(psx_ws_clip_edge_x_value(320u, 320u, 53) == 373u,
          "right screen edge moves to W+m");
    check(psx_ws_clip_edge_x_value(98u, 320u, 53) == 98u &&
              psx_ws_clip_edge_x_value(222u, 320u, 53) == 222u,
          "interior viewport edges (mirror) are unchanged");
    check(psx_ws_clip_edge_x_value(160u, 320u, 53) == 160u,
          "split-screen centre edge is unchanged");
    check(psx_ws_clip_edge_x_value(0xFFFFFFFFu, 320u, 53) == 0xFFFFFFFFu,
          "a negative bound other than 0 is unchanged");
    check(psx_ws_cull_bgez_value(-1, -7) == 0,
          "a negative margin is treated as 0");
}

}  // namespace

// [widescreen.cull] sxy_read_sites: loader, hash identity, codegen, guards,
// and the band-to-edge math.
void sxy_read_sites() {
    const std::string plain = base_config();
    const auto config = load(plain + "sxy_read_sites = [\"0x80010000\"]\nclip_edge_width = 512\n");
    check(config.ws_cull_sxy_read_sites == std::vector<uint32_t>{kBase},
          "loader reads sxy_read_sites");
    check(PSXRecompV4::overlay_codegen_config_hash(load(plain)) !=
              PSXRecompV4::overlay_codegen_config_hash(config),
          "sxy_read_sites enter the overlay hash when non-empty");

    PSXRecomp::CodeGenConfig cg{};
    cg.ws_cull_sxy_read_sites.insert(kBase);
    cg.ws_cull_clip_edge_width = 512;
    const auto wide = generate_first_instruction(kMfc2Sxy0, cg).full_code;
    check(wide.find("cpu->gpr[2] = psx_ws_sxy_read_x(") != std::string::npos &&
              wide.find(", 512u);  /* mfc2, ws cull sxy read */") != std::string::npos,
          "listed mfc2 SXY0 is widened against the configured width");
    PSXRecomp::CodeGenConfig plain_cg{};
    check(generate_first_instruction(kMfc2Sxy0, plain_cg).full_code.find("psx_ws_sxy_read_x") ==
              std::string::npos,
          "unlisted mfc2 stays vanilla");
    check(exits_with_failure([&] { generate_first_instruction(kMfc2Sz1, cg); }),
          "an sxy_read site reading a non-SXY register fails main-EXE generation");
    check(exits_with_failure([&] { generate_first_instruction(kAddiuV0, cg); }),
          "an sxy_read site holding a non-mfc2 fails main-EXE generation");
    cg.overlay_mode = true;
    check(generate_first_instruction(kAddiuV0, cg).full_code.find("psx_ws_sxy_read_x") ==
              std::string::npos,
          "overlay variant at an sxy_read site stays vanilla");

    auto sxy = [](int x, int y) { return ((uint32_t)(uint16_t)y << 16) | (uint16_t)x; };
    for (int x : {-1000, -86, -85, -1, 0, 1, 511, 512, 596, 597, 1000})
        check(psx_ws_sxy_read_x_value(sxy(x, -7), 512u, 0) == sxy(x, -7),
              "sxy read is the identity at margin 0");
    check(psx_ws_sxy_read_x_value(sxy(-85, -7), 512u, 85) == sxy(0, -7),
          "left band x = -m reads as 0, Y kept");
    check(psx_ws_sxy_read_x_value(sxy(-1, 40), 512u, 85) == sxy(0, 40),
          "left band x = -1 reads as 0");
    check(psx_ws_sxy_read_x_value(sxy(-86, 40), 512u, 85) == sxy(-86, 40),
          "x left of the band is unchanged");
    check(psx_ws_sxy_read_x_value(sxy(512, 40), 512u, 85) == sxy(511, 40),
          "right band x = w reads as w - 1");
    check(psx_ws_sxy_read_x_value(sxy(596, 40), 512u, 85) == sxy(511, 40),
          "right band x = w + m - 1 reads as w - 1");
    check(psx_ws_sxy_read_x_value(sxy(597, 40), 512u, 85) == sxy(597, 40),
          "x right of the band is unchanged");
    check(psx_ws_sxy_read_x_value(sxy(200, -300), 512u, 85) == sxy(200, -300),
          "on-screen x and any y are unchanged");
}

// ---- [[widescreen.cull.window]] -------------------------------------------
// Final Fantasy VII FIELD.BIN, at its load addresses. Layer 1 has an unguarded
// delay slot (a nop here) between the lower branch and the upper test; in
// layer 2 the upper test is the lower branch's delay slot. Both branches of
// each layer land on the `jr ra` placed at their real target.
//   addiu v0,a0,-0x150 ; slt v0,v0,v1 ; beq v0,zero ; [ds] ; slt v0,v1,a0 ; beq v0,zero
constexpr uint32_t kWinL1 = 0x800A3764u;
constexpr uint32_t kWinL2 = 0x800A3858u;
const std::vector<uint32_t> kWinL1Words = {0x2482FEB0u, 0x0043102Au, 0x10400011u,
                                           0x0064102Au, 0x1040000Fu};
const std::vector<uint32_t> kWinL1Addrs = {0x800A3764u, 0x800A3768u, 0x800A376Cu,
                                           0x800A3774u, 0x800A3778u};
const std::vector<uint32_t> kWinL2Words = {0x2482FEB0u, 0x0043102Au, 0x1040003Bu,
                                           0x0064102Au, 0x10400039u};
const std::vector<uint32_t> kWinL2Addrs = {0x800A3858u, 0x800A385Cu, 0x800A3860u,
                                           0x800A3864u, 0x800A3868u};

// A function at `base` holding the five window words at `addrs`, nops
// elsewhere, `jr ra ; nop` at `target` (the branches' target).
std::vector<uint32_t> window_image(uint32_t base, const std::vector<uint32_t>& addrs,
                                   const std::vector<uint32_t>& words, uint32_t target) {
    std::vector<uint32_t> image((target + 8u - base) / 4u, 0u);
    for (size_t i = 0; i < addrs.size(); i++) image[(addrs[i] - base) / 4u] = words[i];
    image[(target - base) / 4u] = 0x03E00008u;
    return image;
}
std::vector<uint32_t> window_l1_image(const std::vector<uint32_t>& words = kWinL1Words) {
    return window_image(kWinL1, kWinL1Addrs, words, 0x800A37B8u);
}
std::vector<uint32_t> window_l2_image(const std::vector<uint32_t>& words = kWinL2Words) {
    return window_image(kWinL2, kWinL2Addrs, words, 0x800A3950u);
}

PSXRecomp::GeneratedFunction generate_words_at(uint32_t base,
                                               const std::vector<uint32_t>& words,
                                               const PSXRecomp::CodeGenConfig& config) {
    PSXRecomp::PS1Executable exe{};
    exe.header.load_address = base;
    exe.header.initial_pc = base;
    exe.header.file_size = (uint32_t)(4 * words.size());
    for (uint32_t w : words) append_word(exe.code_data, w);
    PSXRecomp::Function function{};
    function.start_addr = base;
    function.end_addr = base + 4u * (uint32_t)words.size();
    function.size = 4u * (uint32_t)words.size();
    function.name = "ws_cull_window_test";
    PSXRecomp::ControlFlowAnalyzer analyzer(exe);
    const auto cfg = analyzer.analyze_function(function);
    PSXRecomp::CodeGenerator generator(exe, config);
    return generator.generate_function(function, cfg);
}

std::string hex_list(const std::vector<uint32_t>& values) {
    std::string out = "[";
    for (size_t i = 0; i < values.size(); i++) {
        char buf[16];
        std::snprintf(buf, sizeof buf, "\"0x%08X\"", values[i]);
        out += (i ? ", " : "") + std::string(buf);
    }
    return out + "]";
}
std::string window_toml(const std::vector<uint32_t>& addrs, const std::vector<uint32_t>& words) {
    return "\n[[widescreen.cull.window]]\naddresses = " + hex_list(addrs) +
           "\nexpected = " + hex_list(words) + "\n";
}

size_t count_text(const std::string& code, const char* needle) {
    size_t n = 0;
    for (size_t at = code.find(needle); at != std::string::npos;
         at = code.find(needle, at + 1))
        ++n;
    return n;
}

void window_loader() {
    const auto both = load(base_config() + window_toml(kWinL1Addrs, kWinL1Words) +
                           window_toml(kWinL2Addrs, kWinL2Words));
    check(both.ws_cull_window_sites.size() == 2, "loader reads both FF7 window layers");
    if (both.ws_cull_window_sites.size() == 2) {
        const auto& l2 = both.ws_cull_window_sites[1];
        bool same = true;
        for (size_t i = 0; i < 5; i++)
            same = same && l2.addresses[i] == kWinL2Addrs[i] && l2.expected[i] == kWinL2Words[i];
        check(same, "window site fields");
    }
    check(load(base_config()).ws_cull_window_sites.empty(), "window defaults to empty");
    check(load(base_config() + "window = []\n").ws_cull_window_sites.empty(),
          "an explicit empty window list loads empty");
    // beq zero, T (operands swapped) is the same branch.
    auto swapped = kWinL1Words;
    swapped[2] = 0x10020011u;
    check(load(base_config() + window_toml(kWinL1Addrs, swapped)).ws_cull_window_sites.size() == 1,
          "a beq zero,T branch is accepted");

    auto bad_words = [&](size_t slot, uint32_t word, const char* needle, const char* what) {
        auto words = kWinL1Words;
        words[slot] = word;
        check(load_throws_with(base_config() + window_toml(kWinL1Addrs, words), needle), what);
    };
    // Registers that do not chain.
    bad_words(1, 0x0083102Au, "lower test", "lower test does not read LO (slt v0,a0,v1)");
    bad_words(3, 0x0065102Au, "upper test", "upper test bound is not CAM (slt v0,v1,a1)");
    bad_words(3, 0x00A4102Au, "upper test", "upper test reads another X (slt v0,a1,a0)");
    bad_words(3, 0x0083102Au, "upper test", "upper test operands swapped (slt v0,a0,v1)");
    bad_words(2, 0x10600011u, "lower branch", "lower branch tests another register");
    bad_words(4, 0x1060000Fu, "upper branch", "upper branch tests another register");
    bad_words(2, 0x14400011u, "lower branch", "bne instead of beq");
    bad_words(2, 0x10430011u, "lower branch", "beq against a register, not zero");
    bad_words(0, 0x2484FEB0u, "separate nonzero bound", "addiu a0,a0,-W (LO == CAM)");
    bad_words(0, 0x2402FEB0u, "separate nonzero bound", "addiu v0,zero,-W (CAM is zero)");
    bad_words(0, 0x24820150u, "negative immediate", "positive addiu immediate");
    bad_words(0, 0x2082FEB0u, "must be `addiu", "addi instead of addiu");
    bad_words(1, 0x0043102Bu, "lower test", "sltu instead of slt");
    bad_words(1, 0x0043106Au, "lower test", "slt with a nonzero shamt");
    bad_words(1, 0x0043202Au, "must not write", "lower test writes CAM");
    bad_words(1, 0x0043182Au, "must not write", "lower test writes X");
    bad_words(1, 0x0044102Au, "X must be", "lower test X is CAM");
    bad_words(3, 0x0064002Au, "upper test", "upper test writes $zero");
    {
        auto words = kWinL1Words;
        words.pop_back();
        auto addrs = kWinL1Addrs;
        addrs.pop_back();
        check(load_throws_with(base_config() + window_toml(addrs, words), "exactly 5"),
              "four slots are rejected");
    }
    auto bad_addrs = [&](size_t slot, uint32_t addr, const char* needle, const char* what) {
        auto addrs = kWinL1Addrs;
        addrs[slot] = addr;
        check(load_throws_with(base_config() + window_toml(addrs, kWinL1Words), needle), what);
    };
    bad_addrs(3, 0x800A37A0u, "delay slot", "upper test far after the lower branch");
    bad_addrs(1, 0x800A3760u, "directly follow", "lower test not right after the lower site");
    bad_addrs(4, 0x800A377Cu, "directly follow", "upper branch not right after the upper test");
    bad_addrs(2, 0x800A376Au, "word-aligned", "misaligned slot");
    bad_addrs(2, 0xA00A376Cu, "segment of the lower site", "slot in another segment");
    check(load_throws_with(base_config() + window_toml(kWinL1Addrs, kWinL1Words) +
                               window_toml(kWinL1Addrs, kWinL1Words),
                           "already used by another window site"),
          "two windows sharing an address");
}

void window_hash_identity() {
    const auto plain = load(base_config());
    const uint32_t plain_hash = PSXRecompV4::overlay_codegen_config_hash(plain);
    check(plain_hash == PSXRecompV4::overlay_codegen_config_hash(load(base_config() + "window = []\n")),
          "an empty window list leaves the overlay-cache identity unchanged");
    check(plain_hash == 0xE3B85230u,
          "a config without windows keeps the pinned pre-change hash");
    const auto with = load(base_config() + window_toml(kWinL1Addrs, kWinL1Words));
    const uint32_t with_hash = PSXRecompV4::overlay_codegen_config_hash(with);
    check(plain_hash != with_hash, "a window site changes the overlay-cache identity");
    for (size_t i = 0; i < 5; i++) {
        auto changed = with;
        changed.ws_cull_window_sites[0].expected[i] ^= 0x1u;
        check(PSXRecompV4::overlay_codegen_config_hash(changed) != with_hash,
              "every window word is part of the overlay-cache identity");
    }
    check(with_hash != PSXRecompV4::overlay_codegen_config_hash(
                           load(base_config() + window_toml(kWinL2Addrs, kWinL2Words))),
          "the window addresses are part of the overlay-cache identity");
}

void window_codegen() {
    PSXRecomp::CodeGenConfig config{};
    const auto vanilla = generate_words_at(kWinL1, window_l1_image(), config).full_code;
    check(!has_text(vanilla, "psx_ws_cull_window"), "no window site: vanilla code");

    config.ws_cull_window_sites =
        load(base_config() + window_toml(kWinL1Addrs, kWinL1Words) +
             window_toml(kWinL2Addrs, kWinL2Words)).ws_cull_window_sites;
    for (int layer = 1; layer <= 2; layer++) {
        const uint32_t base = layer == 1 ? kWinL1 : kWinL2;
        const auto image = layer == 1 ? window_l1_image() : window_l2_image();
        const auto code = generate_words_at(base, image, config).full_code;
        check(has_text(code, "cpu->gpr[2] = psx_ws_cull_window_lower(cpu->gpr[4], -336);"),
              "lower site: v0 = window_lower(a0, -0x150)");
        check(has_text(code, "cpu->gpr[2] = psx_ws_cull_window_upper(cpu->gpr[3], cpu->gpr[4]);"),
              "upper test: v0 = window_upper(v1, a0)");
        // The main-EXE body can be emitted more than once (path variants);
        // every copy widens the lower site and upper test and nothing else.
        const size_t nl = count_text(code, "psx_ws_cull_window_lower(");
        const size_t nu = count_text(code, "psx_ws_cull_window_upper(");
        const size_t nv = count_text(code, "= ((int32_t)cpu->gpr[2] < (int32_t)cpu->gpr[3]) ? 1 : 0;");
        const size_t nvu = count_text(code, "= ((int32_t)cpu->gpr[3] < (int32_t)cpu->gpr[4]) ? 1 : 0;");
        const size_t naddiu = count_text(code, "cpu->gpr[2] = cpu->gpr[4] + -336;");
        if (nl == 0 || nl != nu || nv != nl || nvu != 0 || naddiu != 0)
            std::fprintf(stderr, "layer %d: %zu lower, %zu upper, %zu vanilla lower tests, "
                         "%zu vanilla upper tests, %zu vanilla addiu\n",
                         layer, nl, nu, nv, nvu, naddiu);
        check(nl >= 1 && nl == nu, "each emitted copy widens the lower site and the upper test");
        check(nv == nl, "the lower test stays the vanilla slt in every copy");
        check(nvu == 0 && naddiu == 0, "no copy keeps a vanilla lower site or upper test");
        check(!exits_with_failure([&] { generate_words_at(base, image, config); }),
              "a matching window generates in the main EXE");
        auto overlay = config;
        overlay.overlay_mode = true;
        const auto ocode = generate_words_at(base, image, overlay).full_code;
        check(count_text(ocode, "psx_ws_cull_window_lower(") == 1 &&
                  count_text(ocode, "psx_ws_cull_window_upper(") == 1,
              "an overlay with the exact window emits both helpers");
    }

    // A different word in any one slot (another overlay's code at the same
    // address): the main EXE fails, an overlay variant keeps every
    // instruction vanilla. Branch slots become `bne` with the same offset.
    for (int layer = 1; layer <= 2; layer++) {
        const uint32_t base = layer == 1 ? kWinL1 : kWinL2;
        for (size_t slot = 0; slot < 5; slot++) {
            auto words = layer == 1 ? kWinL1Words : kWinL2Words;
            switch (slot) {
            case 0: words[0] = 0x2482FEB1u; break;            // addiu v0,a0,-0x14F
            case 1: words[1] = 0x0043182Au; break;            // slt v1,v0,v1
            case 3: words[3] = 0x0065102Au; break;            // slt v0,v1,a1
            default: words[slot] |= 0x04000000u; break;       // beq -> bne
            }
            const auto image = layer == 1 ? window_l1_image(words) : window_l2_image(words);
            check(exits_with_failure([&] { generate_words_at(base, image, config); }),
                  "a window with one mismatching word fails main-EXE generation");
            auto overlay = config;
            overlay.overlay_mode = true;
            const auto code = generate_words_at(base, image, overlay).full_code;
            if (has_text(code, "psx_ws_cull_window"))
                std::fprintf(stderr, "FAIL detail: layer %d slot %zu\n", layer, slot);
            check(!has_text(code, "psx_ws_cull_window"),
                  "an overlay variant with any mismatching word stays vanilla");
        }
    }
    // Slot 0 holding a different instruction entirely: the upper test still
    // sees the mismatch.
    {
        auto words = kWinL1Words;
        words[0] = 0x8C820070u;   // lw v0,0x70(a0)
        auto overlay = config;
        overlay.overlay_mode = true;
        check(!has_text(generate_words_at(kWinL1, window_l1_image(words), overlay).full_code,
                        "psx_ws_cull_window"),
              "a load at the lower site leaves the upper test vanilla");
        check(exits_with_failure([&] { generate_words_at(kWinL1, window_l1_image(words), config); }),
              "a load at the lower site fails main-EXE generation");
    }

    // Declared only for a config that lists window sites.
    PSXRecomp::PS1Executable exe{};
    exe.header.load_address = kBase;
    std::vector<PSXRecomp::GeneratedFunction> functions;
    check(!has_text(PSXRecomp::CodeGenerator(exe).build_shared_decls_header(functions),
                    "psx_ws_cull_window"),
          "a config without window sites does not declare the helpers");
    const auto decls = PSXRecomp::CodeGenerator(exe, config).build_shared_decls_header(functions);
    check(has_text(decls, "extern uint32_t psx_ws_cull_window_lower(uint32_t cam, int32_t imm);") &&
              has_text(decls, "extern uint32_t psx_ws_cull_window_upper(uint32_t x, uint32_t cam);"),
          "a config with window sites declares both helpers");
}

void window_runtime_math() {
    const int32_t cams[] = {INT32_MIN, -1000, -1, 0, 1, 160, 400, 1000, INT32_MAX};
    const int32_t imms[] = {-0x150, -1, -32768};
    int bad0 = 0;
    for (int32_t cam : cams)
        for (int32_t imm : imms) {
            if (psx_ws_window_lower_value((uint32_t)cam, imm, 0) != (uint32_t)cam + (uint32_t)imm)
                bad0++;
            if (psx_ws_window_lower_value((uint32_t)cam, imm, -5) != (uint32_t)cam + (uint32_t)imm)
                bad0++;
        }
    for (int32_t cam : cams)
        for (int32_t x : cams) {
            const uint32_t vanilla = x < cam ? 1u : 0u;
            if (psx_ws_window_upper_value((uint32_t)x, (uint32_t)cam, 0) != vanilla) bad0++;
            if (psx_ws_window_upper_value((uint32_t)x, (uint32_t)cam, -5) != vanilla) bad0++;
        }
    check(bad0 == 0, "window helpers are the vanilla addiu and slt at margin <= 0");

    const uint32_t cam = 400;
    const int32_t m = 53;
    const uint32_t lo = psx_ws_window_lower_value(cam, -0x150, m);
    check(lo == 400u - 0x150u - 53u, "widened lower bound = CAM - W - m");
    // keep iff lo < x: boundary on both sides of the widened lower edge.
    check(!((int32_t)lo < (int32_t)(cam - 0x150u - 53u)), "x = CAM - W - m: still rejected");
    check((int32_t)lo < (int32_t)(cam - 0x150u - 52u), "x = CAM - W - m + 1: kept");
    check(psx_ws_window_upper_value(cam + 52u, cam, m) == 1u, "x = CAM + m - 1: kept");
    check(psx_ws_window_upper_value(cam + 53u, cam, m) == 0u, "x = CAM + m: rejected");
    check(psx_ws_window_upper_value(cam - 1u, cam, 0) == 1u &&
              psx_ws_window_upper_value(cam, cam, 0) == 0u,
          "vanilla upper edge at margin 0");
    check(psx_ws_window_upper_value((uint32_t)INT32_MAX, (uint32_t)(INT32_MAX - 10), 53) == 1u,
          "the widened upper bound does not wrap");
}

int main(int argc, char** argv) {
    g_self = argv[0];
    if (argc == 3 && std::string(argv[1]) == "--exit-probe") {
        g_exit_probe = std::atoi(argv[2]);
        if (!std::freopen("NUL", "w", stderr)) return 3;
    }
    loader_parses_new_kinds();
    hash_identity_only_changes_when_used();
    codegen_emits_bgez();
    codegen_emits_clip_edge_loads();
    main_exe_guards_fail_the_build();
    branch_site_guards();
    overlay_matching_sites_emit_helpers();
    shared_decls_include_new_helpers();
    runtime_math();
    masked_reject_sites();
    sxy_loader();
    sxy_hash_identity();
    sxy_codegen();
    sxy_runtime_math();
    bltz_precedence_with_auto_screen_x(false);
    bltz_precedence_with_auto_screen_x(true);
    loop_bounds_stay_vanilla(false);
    loop_bounds_stay_vanilla(true);
    guarded_nclip_branches();

    sxy_read_sites();

    window_loader();
    window_hash_identity();
    window_codegen();
    window_runtime_math();

    if (g_exit_probe >= 0) return 3;  // no call had that probe index
    if (failures != 0) {
        std::fprintf(stderr, "ws_cull_edge_codegen_test: %d failure(s)\n",
                     failures);
        return 1;
    }
    std::puts("PASS: ws cull edge kinds");
    return 0;
}
