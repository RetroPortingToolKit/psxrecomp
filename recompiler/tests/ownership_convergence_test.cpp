// Function ownership must end in one closed partition for every image (#1130):
// discovery used to give up on some and keep the seeds alone.
#include "function_analysis.h"
#include "ps1_exe_parser.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

constexpr uint32_t kLoad = 0x80010000u;
int failures = 0;

#define CHECK(cond, message) do {                                              \
    if (!(cond)) {                                                             \
        std::fprintf(stderr, "FAIL: %s\n", (message));                        \
        failures++;                                                            \
    }                                                                          \
} while (0)

void put32(std::vector<uint8_t>& data, size_t offset, uint32_t value) {
    data[offset + 0] = static_cast<uint8_t>(value);
    data[offset + 1] = static_cast<uint8_t>(value >> 8);
    data[offset + 2] = static_cast<uint8_t>(value >> 16);
    data[offset + 3] = static_cast<uint8_t>(value >> 24);
}

uint32_t jal(uint32_t target) {
    return 0x0C000000u | ((target >> 2) & 0x03FFFFFFu);
}

std::vector<uint8_t> make_exe_buffer(uint32_t image_size,
                                     uint32_t entry = kLoad) {
    std::vector<uint8_t> data(2048u + image_size, 0);
    std::memcpy(data.data(), "PS-X EXE", 8);
    put32(data, 0x10, entry);
    put32(data, 0x18, kLoad);
    put32(data, 0x1C, image_size);
    return data;
}

PSXRecomp::PS1Executable parse(std::vector<uint8_t> data) {
    std::string error;
    auto exe = PSXRecomp::PS1ExeParser::parse_buffer(data, error);
    CHECK(exe.has_value(), error.c_str());
    return exe.value();
}

std::set<uint32_t> starts(const PSXRecomp::FunctionAnalysisResult& result) {
    std::set<uint32_t> out;
    for (const auto& function : result.functions) out.insert(function.start_addr);
    return out;
}

struct ApeSwitchFixture {
    std::vector<uint8_t> image;
    uint32_t entry = kLoad + 0x500u;
    uint32_t jr_pc = kLoad + 0x528u;
    uint32_t table = kLoad + 0xA00u;
    std::vector<uint32_t> cases = {
        kLoad + 0x540u, kLoad + 0x550u, kLoad + 0x560u};
};

ApeSwitchFixture make_ape_switch() {
    ApeSwitchFixture f;
    f.image = make_exe_buffer(0x1000u, f.entry);
    const size_t text = 2048u;
    put32(f.image, text + 0x500, 0x3C088001u); // lui t0,0x8001
    put32(f.image, text + 0x504, 0x25100A00u); // addiu s0,t0,0x0a00
    put32(f.image, text + 0x508, 0x00000000u);
    put32(f.image, text + 0x50C, 0x2C620003u); // sltiu v0,v1,3
    put32(f.image, text + 0x510, 0x1040001Bu); // beq v0,zero,+0x580
    put32(f.image, text + 0x514, 0x00000000u);
    put32(f.image, text + 0x518, 0x00031080u); // sll v0,v1,2
    put32(f.image, text + 0x51C, 0x00501021u); // addu v0,v0,s0
    put32(f.image, text + 0x520, 0x8C420000u); // lw v0,0(v0)
    put32(f.image, text + 0x524, 0x00000000u);
    put32(f.image, text + 0x528, 0x00400008u); // jr v0
    put32(f.image, text + 0x52C, 0x00000000u);
    for (size_t i = 0; i < f.cases.size(); i++) {
        size_t off = static_cast<size_t>(f.cases[i] - kLoad);
        put32(f.image, text + off, 0x24020001u + static_cast<uint32_t>(i));
        put32(f.image, text + off + 4u, 0x03E00008u);
        put32(f.image, text + off + 8u, 0x00000000u);
        put32(f.image, text + 0xA00u + i * 4u, f.cases[i]);
    }
    put32(f.image, text + 0x580, 0x03E00008u);
    put32(f.image, text + 0x584, 0x00000000u);
    return f;
}

uint32_t jump(uint32_t target) {
    return 0x08000000u | ((target >> 2) & 0x03FFFFFFu);
}

uint32_t beqz(uint32_t pc, uint32_t target) {  // beq a0,zero,target
    return 0x10800000u | (((target - pc - 4u) >> 2) & 0xFFFFu);
}

struct Bodies {
    std::map<uint32_t, uint32_t> range;  // start -> end
    std::map<uint32_t, uint32_t> alias;  // address -> host start
};

Bodies bodies(const PSXRecomp::FunctionAnalysisResult& result) {
    Bodies out;
    for (const auto& f : result.functions) out.range[f.start_addr] = f.end_addr;
    for (const auto& a : result.absorbed_entries) out.alias[a.addr] = a.host_start;
    return out;
}

// Every direct transfer out of a body must name a function or an alias, and
// bodies must not overlap. Reads the image itself, not the analyzer's evidence.
bool partition_is_closed(const PSXRecomp::PS1Executable& exe,
                         const PSXRecomp::FunctionAnalysisResult& result) {
    using PSXRecomp::FunctionAnalyzer;
    const Bodies b = bodies(result);
    uint32_t previous_end = 0;
    for (const auto& [start, end] : b.range) {
        if (start < previous_end) return false;
        previous_end = end;
    }
    auto read = [&](uint32_t pc) {
        auto word = exe.read_word(pc);
        return word.has_value() ? *word : 0u;
    };
    auto after_transfer = [&](uint32_t pc) {
        return pc > kLoad && FunctionAnalyzer::is_branch_or_jump(read(pc - 4u));
    };
    for (uint32_t pc : result.exact_reachable_pcs) {
        if (after_transfer(pc)) continue;  // a delay slot, not a transfer
        const uint32_t word = read(pc), op = word >> 26;
        uint32_t target = 0;
        if (op == 2u || op == 3u)
            target = (pc & 0xF0000000u) | ((word & 0x03FFFFFFu) << 2);
        else if (op == 4u)
            target = pc + 4u + (static_cast<int32_t>(static_cast<int16_t>(word)) << 2);
        else
            continue;
        if (target < kLoad || target >= exe.analysis_end_address() ||
            after_transfer(target)) continue;
        if (b.range.count(target) || b.alias.count(target)) continue;
        auto body = std::prev(b.range.upper_bound(pc));
        if (target < body->first || target >= body->second) return false;
    }
    return true;
}

bool same_partition(const PSXRecomp::FunctionAnalysisResult& a,
                    const PSXRecomp::FunctionAnalysisResult& b) {
    const Bodies x = bodies(a), y = bodies(b);
    return x.range == y.range && x.alias == y.alias &&
           a.exact_reachable_pcs == b.exact_reachable_pcs;
}

// Ownership refinement that repeats instead of settling (#1130). Each image
// here made the analyzer drop everything it had discovered.
void check_unsettled_ownership() {
    const size_t text = 2048u;
    const uint32_t jr_ra = 0x03E00008u, addiu = 0x24420001u;

    // The out-of-line block of A lies behind T, the function it calls:
    //   A: beq a0,zero,FAR / jr ra      BACK: jal T / jr ra
    //   T: jr ra                        FAR:  j BACK
    // With A whole, BACK is reached and T is found. T then caps A, FAR and
    // BACK are cut off, and with BACK the only evidence for T disappears.
    // S is a second function, HOLE a block S passes over without reaching it;
    // only FAR's neighbour in A2 branches there.
    const uint32_t a = kLoad + 0x100u, back = kLoad + 0x110u, t = kLoad + 0x120u,
                   far = kLoad + 0x128u, a2 = kLoad + 0x200u, s = kLoad + 0x300u,
                   hole = kLoad + 0x310u, tail = kLoad + 0x31Cu;
    auto image = make_exe_buffer(0x1000);
    auto put = [&](uint32_t pc, uint32_t word) { put32(image, text + pc - kLoad, word); };
    put(a, beqz(a, far));
    put(a + 0x8u, jr_ra);
    put(back, jal(t));
    put(back + 0x8u, jr_ra);
    put(t, jr_ra);
    put(far, jump(back));
    put(a2, beqz(a2, hole));
    put(a2 + 0x8u, jr_ra);
    put(s, beqz(s, tail));
    put(s + 0x8u, jr_ra);
    put(hole, addiu);
    put(hole + 0x4u, jr_ra);
    put(tail, addiu);
    put(tail + 0x4u, jr_ra);
    const auto exe = parse(image);
    for (bool guard : {false, true}) {
        PSXRecomp::FunctionAnalyzer analyzer(exe);
        const auto result = analyzer.analyze_exact_entries({a, a2, s}, {}, {}, guard);
        const Bodies b = bodies(result);
        CHECK(starts(result) == std::set<uint32_t>({a, back, t, far, a2, s}),
              "a called function inside its caller's span keeps every piece owned");
        CHECK(b.alias == (std::map<uint32_t, uint32_t>{{hole, s}}),
              "a branch destination another function passes over is its alias");
        CHECK(b.range.count(s) && b.range.at(s) == tail + 0xCu,
              "a hosted branch destination does not cap its host");
        CHECK(partition_is_closed(exe, result),
              "unsettled ownership still ends in a closed partition");
        CHECK(same_partition(result, analyzer.analyze_exact_entries(
                                         {s, a2, a, s}, {}, {}, guard)),
              "unsettled ownership does not depend on seed order");
    }

    // A switch whose case calls a function lying among the cases: the switch
    // table only resolves while the callee does not cap the switch.
    {
        auto sw = make_ape_switch();
        const uint32_t callee = kLoad + 0x558u;
        put32(sw.image, text + 0x540, jal(callee));
        put32(sw.image, text + 0x544, 0u);
        put32(sw.image, text + 0x548, jr_ra);
        put32(sw.image, text + 0x54C, 0u);
        put32(sw.image, text + 0x550, jr_ra);
        put32(sw.image, text + 0x554, 0u);
        put32(sw.image, text + 0x558, jr_ra);
        put32(sw.image, text + 0x55C, 0u);
        const auto sw_exe = parse(sw.image);
        for (bool guard : {false, true}) {
            PSXRecomp::FunctionAnalyzer analyzer(sw_exe);
            const auto result =
                analyzer.analyze_exact_entries({sw.entry}, {}, {}, guard);
            const Bodies b = bodies(result);
            CHECK(b.range.count(callee), "a callee among switch cases is a function");
            for (uint32_t target : sw.cases)
                CHECK(b.range.count(target) || b.alias.count(target),
                      "switch cases stay enterable when a callee splits the switch");
            CHECK(partition_is_closed(sw_exe, result), "split switch is closed");
        }
    }

    // Generated programs: functions with branches, loops and calls into the
    // middle of their neighbours. Most of them never settle.
    uint32_t state = 1130u;
    auto random = [&](uint32_t bound) {
        state = state * 1664525u + 1013904223u;
        return (state >> 8) % bound;
    };
    int open = 0, order = 0;
    for (int program = 0; program < 400; program++) {
        const uint32_t words = 512u;
        auto code = make_exe_buffer(words * 4u);
        std::vector<uint32_t> seeds = {kLoad};
        for (uint32_t start = 0; start < words;) {
            const uint32_t end = std::min(words, start + 8u + random(56u));
            for (uint32_t i = start; i < end; i++) {
                const uint32_t pc = kLoad + i * 4u, kind = random(100u);
                uint32_t word = addiu;
                if (i + 2u >= end) word = i + 2u == end ? jr_ra : 0u;
                else if (kind < 18u) word = beqz(pc, kLoad + (start + random(end - start)) * 4u);
                else if (kind < 22u) word = jump(kLoad + (start + random(end - start)) * 4u);
                else if (kind < 26u) word = beqz(pc, kLoad + random(words) * 4u);
                else if (kind < 32u) word = jal(kLoad + random(words) * 4u);
                else if (kind < 36u) word = jr_ra;
                put32(code, text + i * 4u, word);
                if (word != addiu && i + 2u < end) i++;  // empty delay slot
            }
            if (random(4u) == 0u) seeds.push_back(kLoad + start * 4u);
            if (random(6u) == 0u) seeds.push_back(kLoad + (start + random(end - start)) * 4u);
            start = end;
        }
        const auto code_exe = parse(code);
        PSXRecomp::FunctionAnalyzer analyzer(code_exe);
        const bool guard = program % 2 != 0;
        const auto result = analyzer.analyze_exact_entries(seeds, {}, {}, guard);
        std::reverse(seeds.begin(), seeds.end());
        open += !partition_is_closed(code_exe, result);
        order += !same_partition(
            result, analyzer.analyze_exact_entries(seeds, {}, {}, guard));
    }
    CHECK(open == 0, "generated programs end in a closed partition");
    CHECK(order == 0, "generated programs do not depend on seed order");
    if (open) std::fprintf(stderr, "  %d of 400 generated programs left open\n", open);
}

}  // namespace

int main() {
    check_unsettled_ownership();
    if (failures) {
        std::fprintf(stderr, "ownership_convergence_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("ownership_convergence_test: all passed\n");
    return 0;
}
