#include "code_generator.h"
#include "pgxp_hook_emitter.h"
#include "pgxp_dataflow.h"
#include "control_flow.h"
#include "gte_register_classification.h"
#include "../src/bios_address_model.h"
// Shared widescreen backdrop-window detector (single source of truth across the
// recompiler and the interpreter). Self-contained C header;
// included via relative path to avoid an include-dir collision (recompiler and
// runtime both ship a gte.h).
#include "../../runtime/include/ws_backdrop_detect.h"
#include "../../runtime/include/ws_cull_detect.h"
#include "../../runtime/include/psx_instr_cost.h"  /* single-source CPU cycle cost (shared with interp) */
#include <fmt/format.h>
#include <algorithm>
#include <cstdlib>
#include <set>
#include <stdexcept>
#include <unordered_set>
#include <vector>

namespace PSXRecomp {

// Match translate_basic_block's outgoing C paths. A conditional branch emits
// both outcomes explicitly (goto or terminating transfer), even when neither
// target belongs to this CFG. A direct jump likewise terminates unless its
// target is unavailable. Empty in-function successor metadata alone does not
// mean that execution can fall out of the emitted block.
static bool block_needs_fallthrough(const BasicBlock& block) {
    return block.exit_instr.type == ControlFlowType::None ||
           (block.exit_instr.type == ControlFlowType::Jump &&
            block.successors.empty() && block.exit_instr.target == 0);
}

/* GPR written one instruction late on the R3000A (MIPS-I load delay): the
 * simple loads LB/LH/LW/LBU/LHU (PSX-SPX cpuspecifications, "Caution - Load
 * Delay") and the COP2 moves MFC2/CFC2 (PSX-SPX geometrytransformationenginegte,
 * "GTE Load Delay Slots": one instruction until the GPR is loaded). LWL/LWR
 * are excluded: they forward into a following LWL/LWR and are handled by the
 * LWL/LWR forwarding path. Returns the destination GPR, or -1. */
static int delayed_gpr_dest(uint32_t w) {
    const uint32_t op = w >> 26, rt = (w >> 16) & 31u;
    if (op == 0x20u || op == 0x21u || op == 0x23u || op == 0x24u || op == 0x25u)
        return rt ? static_cast<int>(rt) : -1;
    if (op == 0x12u) {
        const uint32_t f = (w >> 21) & 31u;
        if (f == 0x00u || f == 0x02u) return rt ? static_cast<int>(rt) : -1;
    }
    return -1;
}

/* Does instruction w read GPR r? (Same decode as translate_basic_block's
 * in-block pair test.) */
static bool insn_reads_gpr_cg(uint32_t w, uint32_t r) {
    if (r == 0u || w == 0u) return false;
    uint32_t op = w >> 26, rs = (w >> 21) & 31u;
    uint32_t rt = (w >> 16) & 31u, fn = w & 63u;
    if (op == 0u) {
        if (fn == 0x08u || fn == 0x09u) return rs == r;
        if (fn == 0x0Cu || fn == 0x0Du || fn == 0x10u || fn == 0x12u)
            return false;
        if (fn == 0x00u || fn == 0x02u || fn == 0x03u) return rt == r;
        return rs == r || rt == r;
    }
    if (op == 0x02u || op == 0x03u || op == 0x0Fu) return false;
    if (op == 0x01u || op == 0x06u || op == 0x07u) return rs == r;
    if (op == 0x04u || op == 0x05u) return rs == r || rt == r;
    if (op >= 0x08u && op <= 0x0Eu) return rs == r;
    if (op == 0x10u) return ((w >> 21) & 31u) == 0x04u && rt == r;
    if (op == 0x12u) {
        uint32_t f = (w >> 21) & 31u;
        return (f == 0x04u || f == 0x06u) && rt == r;
    }
    if (op == 0x22u || op == 0x26u || (op >= 0x28u && op <= 0x2Eu))
        return rs == r || rt == r;
    return rs == r;
}
/* LWL or LWR that completes the register just loaded: the console gives it the new value. */
static bool forwards_load(uint32_t w, uint32_t r) { const uint32_t op = w >> 26; return (op == 0x22u || op == 0x26u) && ((w >> 16) & 31u) == r && ((w >> 21) & 31u) != r; }
/* The register a load writes, LWL and LWR too; -1: no load. */
static int loaded_gpr(uint32_t w) { const uint32_t op = w >> 26, rt = (w >> 16) & 31u; return op == 0x22u || op == 0x26u ? (rt ? static_cast<int>(rt) : -1) : delayed_gpr_dest(w); }
/* Whether the instruction after a load of r would see, or hand on, the difference. */
static bool sees_load_delay(uint32_t w, uint32_t r) { return !forwards_load(w, r) && (insn_reads_gpr_cg(w, r) || loaded_gpr(w) == static_cast<int>(r)); }

/* Point a translated delayed write at `temp` instead of cpu->gpr[rt]: the
 * assignment itself and the PGXP hook that reports the written value. */
static bool redirect_delayed_write(std::string& emitted, uint32_t rt,
                                   const std::string& temp) {
    const std::string lhs = fmt::format("cpu->gpr[{}] =", rt);
    bool hit = false;
    for (size_t at = emitted.find(lhs); at != std::string::npos;
         at = emitted.find(lhs, at + temp.size())) {
        emitted.replace(at, lhs.size(), temp + " =");
        hit = true;
    }
    const std::string load_tail = fmt::format(", _pgxa, cpu->gpr[{}]);", rt);
    for (size_t at = emitted.find(load_tail); at != std::string::npos;
         at = emitted.find(load_tail, at + 1))
        emitted.replace(at, load_tail.size(), fmt::format(", _pgxa, {});", temp));
    const std::string cop2_mid = fmt::format("u, cpu->gpr[{}], 0u);", rt);
    for (size_t at = emitted.find(cop2_mid); at != std::string::npos;
         at = emitted.find(cop2_mid, at + 1))
        emitted.replace(at, cop2_mid.size(), fmt::format("u, {}, 0u);", temp));
    return hit;
}

static std::string delayed_precision_decls(const std::string& temp) {
    return "#if defined(PSX_PGXP) && PSX_PGXP\n" +
        fmt::format("    uint32_t {0}_meta_kind=0, {0}_meta_instr=0, {0}_meta_addr=0;\n",temp) +
        "#endif\n";
}
static std::string delayed_precision_publish(const std::string& temp) {
    return "#if defined(PSX_PGXP) && PSX_PGXP\n" + fmt::format(
        "    if ({0}_meta_kind==1u) PGXP_LOAD({0}_meta_instr,{0}_meta_addr,{0});\n"
        "    else if ({0}_meta_kind==2u) PGXP_COP2({0}_meta_instr,{0},{0}_meta_addr);\n",temp) +
        "#endif\n";
}
/* Capture the actual selected hook arguments, including mod selectors and
 * their effective address. Publish only after the architectural write owner
 * has captured the old register shadow; never replay all selector branches. */
static void defer_delayed_precision(std::string& emitted,const std::string& temp) {
    for(const auto& [name,kind]:std::vector<std::pair<std::string,unsigned>>{
            {"PGXP_LOAD(",1u},{"PGXP_COP2(",2u}}) {
        size_t at=0;
        while((at=emitted.find(name,at))!=std::string::npos) {
            size_t end=at+name.size(),part=end;unsigned depth=0;
            std::vector<std::string> args;
            for(;end<emitted.size();++end) {
                const char c=emitted[end];
                if(c=='(')++depth;
                else if(c==')') {
                    if(!depth){args.push_back(emitted.substr(part,end-part));break;}
                    --depth;
                } else if(c==','&&!depth){args.push_back(emitted.substr(part,end-part));part=end+1;}
            }
            if(args.size()!=3u || end+1>=emitted.size() || emitted[end+1]!=';')
                throw std::runtime_error("unrecognized delayed precision hook");
            const std::string captured="\n#if defined(PSX_PGXP) && PSX_PGXP\n"+
                fmt::format("    {0}_meta_kind={1}u; {0}_meta_instr={2}; {0}_meta_addr={3};\n",
                    temp,kind,args[0],args[kind==1u?1u:2u])+"#endif\n";
            emitted.replace(at,end+2-at,captured);at+=captured.size();
        }
    }
}

/* Reserved MIPS-II branch-likely words often appear when discovery sweeps
 * ASCII/data as code. Emit the RI raise every time (faithfulness), but do not
 * spam one WARNING per revisit of the same PC — product Generate was flooding
 * the setup wizard with hundreds of identical lines. Set
 * PSXRECOMP_VERBOSE_RI_WARNINGS=1 to print every hit (dev / tests). */
static bool should_print_reserved_opcode_warning(uint32_t addr) {
    const char* e = std::getenv("PSXRECOMP_VERBOSE_RI_WARNINGS");
    if (e != nullptr && e[0] != '\0' && e[0] != '0')
        return true;
    static std::unordered_set<uint32_t> seen;
    return seen.insert(addr).second;
}

static bool codegen_cycle_per_insn() {
    // DEFAULT ON for the faithful-timing (cycle-audit) branch: each instruction
    // charges its cost at its own site, so the running cycle count is correct
    // mid-block. This is REQUIRED for stateful timing — mult/div completion-stall
    // (mflo/mfhi wait for muldiv_ts_done) and later GTE stalls — to absorb
    // correctly, exactly like Beetle's per-instruction timestamp. Block-up-front
    // charging loses the in-between timing and can only charge full latency.
    // Set PSX_CODEGEN_CYCLE_PER_INSN=0 to force the old block-up-front mode.
    const char* e = std::getenv("PSX_CODEGEN_CYCLE_PER_INSN");
    if (e != nullptr && e[0] != '\0') return e[0] != '0';
    return true;
}

/* The BIOS address model of the profile this game is built against
 * (main_psx.cpp resolves [recompiler] bios_config, default the SCPH1001
 * profile, and sets it before generation). A game artifact depends on a
 * BIOS property here — jump tables inside relocated BIOS code windows —
 * so the window comes from the profile, never from a constant. */
static const ::PSXRecompV4::BiosAddressModel* g_game_bios_model = nullptr;

void CodeGenerator::set_bios_address_model(const PSXRecompV4::BiosAddressModel* m) {
    g_game_bios_model = m;
}

/*
 * Translate a runtime RAM address to an address that exe_.read_word() can
 * resolve.
 *
 * Game EXEs are read directly at their load address.  The BIOS copies code
 * into RAM at boot (SCPH1001: the shell to 0x80030000); jump tables within
 * such code store RAM-space target addresses, but at recompile time we can
 * only read the ROM.  This helper maps:
 *
 *   active EXE load range   ->  active EXE load range
 *   BIOS-copy RAM windows   ->  ROM kseg1 (per the BIOS profile's model)
 *
 * Other addresses pass through unchanged.
 */
static uint32_t ram_to_rom(uint32_t addr, const PS1Executable& exe) {
    uint32_t phys = addr & 0x1FFFFFFFu;

    /*
     * Game EXEs can legitimately occupy the BIOS-copy RAM windows (the
     * shell window especially), so prefer the active EXE's load range
     * before applying any BIOS remap.
     */
    uint32_t exe_phys = exe.load_address() & 0x1FFFFFFFu;
    uint32_t exe_size = exe.code_size();
    if (exe_size != 0 && phys >= exe_phys && phys < exe_phys + exe_size) {
        return exe.load_address() + (phys - exe_phys);
    }

    if (!g_game_bios_model) {
        throw std::runtime_error(
            "CodeGenerator: no BIOS address model set "
            "(CodeGenerator::set_bios_address_model must run before generation)");
    }
    return g_game_bios_model->ram_alias_to_rom(addr);
}

CodeGenerator::CodeGenerator(const PS1Executable& exe, const CodeGenConfig& config)
    : exe_(exe), config_(config), code_seg_(exe.load_address() & kSegmentMask) {
    // RECURSION_BUG.md §25 — continuation-passing call/return. Gen-time opt-in
    // via PSX_CPS so legacy codegen stays byte-identical when unset.
    // CPS is the DEFAULT (RECURSION_BUG.md §25). Opt out (legacy) with PSX_CPS=0.
    { const char* e = std::getenv("PSX_CPS"); cps_enabled_ = (e == nullptr || e[0] != '0'); }
}

/* Inter-piece host transfers (fallthrough into a split piece / the next
 * function, and the legacy non-CPS split-target transfers) hand execution to
 * another compiled dispatch entry WITHOUT passing the dispatcher's
 * stale-static validation. A game that overlays its own text at runtime
 * (CMR2 streams transform-loop variants over its boot EXE) keeps executing
 * the stale static translation of the target piece through such an edge.
 * The guard revalidates the target entry's emitted ranges; on mismatch it
 * publishes the PC and unwinds to the trampoline, whose dispatch takes the
 * sanctioned dirty-RAM-interpreter fallback over the live bytes. */
static std::string emit_stale_static_guard(uint32_t runtime_target, const std::string& indent) {
    return fmt::format(
        "{0}if (!psx_game_text_native_ok(0x{1:08X}u)) {{ cpu->pc = 0x{1:08X}u; return; }}  /* stale-static guard */\n",
        indent, runtime_target);
}

/* Same guard when only the emitted function NAME is at hand (the
 * fallthrough-to-next-function edges). Game functions are named func_%08X;
 * anything else gets no guard (identical to the pre-guard emission). */
static std::string emit_stale_static_guard_named(const std::string& name,
                                                 uint32_t code_seg,
                                                 const std::string& indent) {
    if (name.rfind("func_", 0) != 0) return "";
    char* end = nullptr;
    unsigned long v = strtoul(name.c_str() + 5, &end, 16);
    if (!end || *end != '\0' || v == 0) return "";
    /* The name is the compile identity; the guard checks and publishes the
     * PC the guest would dispatch, in this compile's segment (§5.2). */
    return emit_stale_static_guard(code_seg | ((uint32_t)v & 0x1FFFFFFFu), indent);
}

uint32_t CodeGenerator::partial_block_cycle_count(uint32_t addr,
                                                  const ControlFlowGraph& cfg) const {
    if (cfg.blocks.count(addr)) {
        return 0;
    }

    for (const auto& [block_addr, block] : cfg.blocks) {
        (void)block_addr;
        if (addr <= block.start_addr || addr > block.end_addr) {
            continue;
        }
        if (((addr - block.start_addr) & 3u) != 0) {
            continue;
        }
        return ((block.end_addr - addr) / 4u) + 1u;
    }

    return 0;
}

std::string CodeGenerator::emit_mid_block_cycle_charge(uint32_t addr,
                                                       const ControlFlowGraph& cfg,
                                                       const std::string& indent) const {
    uint32_t cycles = partial_block_cycle_count(addr, cfg);
    if (cycles == 0) {
        return "";
    }

    std::stringstream ss;
    uint32_t native_cycles = 0;
    for (uint32_t a = addr, n = 0; n < cycles; ++n, a += 4u) {
        auto word = exe_.read_word(a);
        if (word) native_cycles += psx_native_instr_cycles(*word, runtime_pc(a));
    }
    ss << "#ifdef PSX_EXECUTION_COUNTS\n";
    ss << indent << fmt::format("psx_native_instruction_count_add({}u);\n", cycles);
    ss << "#endif\n";
    ss << "#if defined(PSX_ENABLE_BLOCK_CYCLES) && defined(PSX_NATIVE_CPU_SPANS)\n";
    ss << indent << fmt::format("psx_native_span_charge({}u);\n", native_cycles);
    ss << "#endif\n";
    if (codegen_cycle_per_insn()) return ss.str();
    ss << "#if defined(PSX_ENABLE_BLOCK_CYCLES) && !defined(PSX_NATIVE_CPU_SPANS)\n";
    // The CPU charge (psx_cycles.h): the same call in native and overlay
    // DLL code; [timing] guest_cycle_scale is applied inside it.
    ss << indent << fmt::format("psx_cpu_charge({}u);\n", cycles);
    ss << "#endif\n";
    return ss.str();
}

std::string CodeGenerator::region_materializer(const PgxpRegionState& state) const {
    uint32_t mask=0,x[2]={},y[2]={};
    std::string adds,add_key;unsigned count=0;
    for(unsigned r=1;r<32;++r)if(state[r].known) {
        if(state[r].incoming_add) {
            adds+=fmt::format("{{{}u,{}u,{}}},",r,state[r].source,state[r].addend);
            add_key+=fmt::format("_a{}_{}_{}{}",r,state[r].source,
                state[r].addend<0?'n':'p',state[r].addend<0?-int(state[r].addend):int(state[r].addend));
            ++count;continue;
        }
        const uint32_t bit=uint32_t(1)<<r;mask|=bit;
        for(unsigned m=0;m<2;++m) { if(state[r].flags[m]&1)x[m]|=bit;if(state[r].flags[m]&2)y[m]|=bit; }
    }
    const auto key=fmt::format("{}_{}_{}_{}_{}",mask,x[0],y[0],x[1],y[1])+add_key;
    const auto name=precision_region_owner_+"_receipt_"+key;
    std::string body;
    if(count)body=fmt::format("static const PSXPGXPRegionAdd adds[] = {{{}}}; psx_pgxp_region_add_immediates(cpu,adds,{}u); ",adds,count);
    // Affine sources must be consumed before a plain/constant receipt can
    // overwrite one of them. The affine batch snapshots its own aliases first.
    if(mask || !count)body+=fmt::format("psx_pgxp_region_materialize(cpu,0x{:08X}u,0x{:08X}u,0x{:08X}u,0x{:08X}u,0x{:08X}u);",mask,x[0],y[0],x[1],y[1]);
    precision_region_materializers_[name]=fmt::format("static void {}(CPUState *cpu) {{ {} }}\n",name,body);
    return name;
}

std::string CodeGenerator::region_flush(bool preserve_integer_facts) {
    bool any=false;for(unsigned r=1;r<32;++r)any|=precision_region_state_[r].known;
    const auto out=any ? config_.indent+region_materializer(precision_region_state_)+"(cpu);\n" : "";
    if(preserve_integer_facts)pgxp_region_publish_facts(precision_region_state_);
    else precision_region_state_={};
    return out;
}
void CodeGenerator::prepare_precision_regions(const ControlFlowGraph& cfg) {
    std::vector<PgxpFlowBlock> blocks,geometry_blocks;
    std::set<uint32_t> roots{cfg.function_start};
    precision_geometry_dead_.clear();precision_geometry_control_=false;precision_geometry_scratch_=false;
    std::set<uint32_t> load_delay_opaque;
    precision_geometry_guard_.clear();
    const auto contract=config_.geometry_control_frames.find(cfg.function_start);
    precision_region_opaque_.clear();
    for(const auto& [pc,b]:cfg.blocks) {
        PgxpFlowBlock f{pc,{},b.successors};
        const auto type=b.exit_instr.type;
        f.boundary=type!=ControlFlowType::None && type!=ControlFlowType::Branch && type!=ControlFlowType::Jump;
        if(type==ControlFlowType::JumpLink||type==ControlFlowType::JumpLinkReg) {
            roots.insert(b.exit_instr.address+8u);f.successors={b.exit_instr.address+8u};
        }
        if(type==ControlFlowType::None)f.successors={b.end_addr+4u};
        uint32_t end=b.end_addr;
        if(b.exit_instr.has_delay_slot)end=std::max(end,b.exit_instr.address+4u);
        for(uint32_t a=pc;a<=end;a+=4u) {
            const auto w=exe_.read_word(a);if(!w){precision_region_plan_={};return;}
            auto text=translate_instruction_core(a,*w);
            const bool control=ControlFlowAnalyzer::is_control_flow(*w);
            bool opaque=extra_labels_.count(a)||dsl_sites_.count(a)||dsl_flush_at_.count(a)||!mod_instruction_call(a,*w).empty()||
                find_mod_immediate_site(a,*w)||!draw_distance_clamp_prefix(a,*w).empty()||
                text.find("psx_")!=std::string::npos||text.find("gte_")!=std::string::npos;
            if(control && (f.boundary || pgxp_flow_effect(*w).barrier || !mod_instruction_call(a,*w).empty()))opaque=true;
            if(type==ControlFlowType::Branch && a==b.exit_instr.address) {
                const auto condition=generate_branch_condition(*w,a);
                if(condition.find("psx_")!=std::string::npos||condition.find("gte_")!=std::string::npos)opaque=true;
            }
            const unsigned op=*w>>26,rt=(*w>>16)&31u;
            if(op>=0x20&&op<=0x26&&rt)if(auto next=exe_.read_word(a+4u)) {
                if(pgxp_flow_effect(*next).uses&(UINT64_C(1)<<rt)) {
                    opaque=true;precision_region_opaque_.insert(a+4u);
                    load_delay_opaque.insert(a);load_delay_opaque.insert(a+4u);
                }
            }
            if(opaque)precision_region_opaque_.insert(a);
            f.instructions.push_back({a,*w,opaque});
        }
        auto geometry=f;
        for(auto& i:geometry.instructions) {
            // Timing/GTE helpers are not arbitrary metadata consumers. Exact
            // selectors remain opaque. A scratch-frame declaration certifies
            // the exact handled adapters' SP/RA roles; emission still publishes
            // every pending geometry receipt before invoking those adapters.
            i.opaque=extra_labels_.count(i.address)||dsl_sites_.count(i.address)||dsl_flush_at_.count(i.address)||
                (!config_.geometry_scratch_frames.count(cfg.function_start) &&
                 !mod_instruction_call(i.address,i.word).empty())||
                find_mod_immediate_site(i.address,i.word)||
                !draw_distance_clamp_prefix(i.address,i.word).empty();
        }
        geometry_blocks.push_back(std::move(geometry));
        blocks.push_back(std::move(f));
    }
    if(contract!=config_.geometry_control_frames.end()) {
        // Operand publication is independent of optional dead-frame elision.
        // A genuine opaque exception path can require the full SP/RA receipts
        // while the same guarded closure still owns canonical scratch EAs.
        precision_geometry_scratch_=config_.geometry_scratch_frames.count(cfg.function_start)!=0;
        if(precision_geometry_scratch_)precision_geometry_guard_=contract->second;
        constexpr uint64_t control=(UINT64_C(1)<<29)|(UINT64_C(1)<<31);
        constexpr uint64_t all=((UINT64_C(1)<<34)-1u)&~UINT64_C(1);
        // The title declaration certifies this exact caller/callback closure's
        // control-register roles. It does not declare any other register dead.
        std::map<uint32_t,uint64_t> callees;
        for(const auto& b:geometry_blocks)for(const auto& i:b.instructions)
            if(i.word>>26==3u)callees[((i.address+4u)&0xf0000000u)|((i.word&0x3ffffffu)<<2)]=all&~control;
        const auto frame=pgxp_control_frame(geometry_blocks,cfg.function_start);
        const auto demand=pgxp_geometry_demand(geometry_blocks,cfg.function_start,all&~control,callees);
        if(frame.valid) {
            const auto sites=frame.sites();
            bool complete=true;for(auto pc:sites)complete&=demand.dead.count(pc)!=0;
            if(complete) {
                precision_geometry_dead_=sites;precision_geometry_control_=true;
                precision_geometry_guard_=contract->second;
            }
        }
    }
    if(precision_geometry_scratch_) {
        // Runtime guard certifies this exact canonical-bus/handled-adapter
        // closure. Helpers are classified by real operands below, not by the
        // presence of a psx_/gte_ name. Load-delay and explicit hooks stay full.
        blocks=geometry_blocks;precision_region_opaque_=load_delay_opaque;
        for(auto& b:blocks)for(auto& i:b.instructions) {
            // The certified adapter may consume geometry metadata: publish
            // before it even though its declared CPU-register effects are zero.
            i.opaque=i.opaque||load_delay_opaque.count(i.address)||
                !mod_instruction_call(i.address,i.word).empty();
            if(i.opaque)precision_region_opaque_.insert(i.address);
        }
    }
    for(auto& b:blocks)for(auto& i:b.instructions)if(precision_region_opaque_.count(i.address))i.opaque=true;
    precision_region_plan_=pgxp_region_plan(blocks,roots,precision_geometry_dead_,precision_geometry_scratch_);
}

std::string CodeGenerator::emit_interrupt_check(uint32_t resume_pc,
                                                const std::string& indent) const {
    if(precision_region_body_) {
        auto found=precision_region_plan_.entry.find(resume_pc);
        if(found==precision_region_plan_.entry.end())
            return indent+region_materializer(precision_region_state_)+"(cpu);\n"+
                indent+fmt::format("PSX_BLOCK_EDGE(cpu,0x{:08X}u);\n",runtime_pc(resume_pc));
        auto normalize=precision_region_state_;
        for(unsigned r=1;r<32;++r)if(found->second[r]==normalize[r])normalize[r]={};
        bool any=false;for(unsigned r=1;r<32;++r)any|=normalize[r].known;
        std::string out=indent+"{ const uint32_t _region_pc=cpu->pc;\n";
        out+=indent+fmt::format("if(psx_block_edge_materialize(cpu,0x{:08X}u,{})) {{\n",runtime_pc(resume_pc),region_materializer(precision_region_state_));
        out+=indent+"    if(g_psx_call_bail || cpu->pc!=_region_pc) return;\n";
        out+=indent+fmt::format("    {}_canonical(cpu,0x{:08X}u); return;\n",precision_region_owner_,runtime_pc(resume_pc));
        out+=indent+"} }\n";
        if(any)out+=indent+region_materializer(normalize)+"(cpu); /* incompatible precision join */\n";
        return out;
    }
    return indent + precision_operation_receipt_ + fmt::format("PSX_BLOCK_EDGE(cpu, 0x{:08X}u);\n", runtime_pc(resume_pc));
}

// call_hist (debug_server.c) counts executed call instructions by target.
// Only the emitter knows a CPS transfer is a call: at the trampoline a jal,
// a return and a jump all look like "cpu->pc = X; return". The macro is
// ((void)0) in release builds (cpu_state.h).
std::string CodeGenerator::emit_call_observe(const std::string& target_expr,
                                             uint32_t site) const {
    return config_.indent + fmt::format("PSX_DEBUG_CALL_OBSERVE({}, 0x{:08X}u);\n",
                                        target_expr, runtime_pc(site));
}

std::string CodeGenerator::emit_interrupt_check_expr(const std::string& resume_pc_expr,
                                                     const std::string& indent) const {
    if(precision_region_body_) return
        (precision_geometry_control_ ? indent+"pgxp_native_clobber(cpu,0xA0000000u,0u); /* dead control outputs */\n" : "")+
        indent+region_materializer(precision_region_state_)+"(cpu);\n"+
        indent+fmt::format("PSX_BLOCK_EDGE(cpu, {});\n", resume_pc_expr);
    return indent + precision_operation_receipt_ + fmt::format("PSX_BLOCK_EDGE(cpu, {});\n", resume_pc_expr);
}

std::string CodeGenerator::reg_name(int reg_num) {
    if (reg_num >= 0 && reg_num < 32) {
        return fmt::format("cpu->gpr[{}]", reg_num);
    }
    return fmt::format("cpu->gpr[{}]", reg_num);
}

std::string CodeGenerator::translate_addiu(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    int16_t imm = get_imm16(instr);

    if (rt == 0) {
        return "/* nop: write to $zero */";
    }

    // Optimize: loading immediate into register (from $zero)
    if (rs == 0) {
        return fmt::format("{} = {};", reg_name(rt), imm);
    }

    return fmt::format("{} = {} + {};", reg_name(rt), reg_name(rs), imm);
}

std::string CodeGenerator::translate_lui(uint32_t instr) {
    uint32_t rt = get_rt(instr);
    uint16_t imm = get_imm16_u(instr);

    if (config_.optimize_zero_reg && rt == 0) {
        return "/* nop: write to $zero */";
    }

    return fmt::format("{} = 0x{:04X}u << 16;  /* 0x{:08X} */",
                       reg_name(rt), imm, ((uint32_t)imm) << 16);
}

std::string CodeGenerator::translate_lw(uint32_t instr, const std::string& memory_addr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    int16_t offset = get_imm16(instr);
    std::string addr = !memory_addr.empty() ? memory_addr : (offset == 0) ? reg_name(rs)
                                     : fmt::format("{} + {}", reg_name(rs), offset);
    uint32_t mask = 1u << rs;   /* GPR_DEP rs (load: dest rt armed via LDWhich) */

    if (config_.optimize_zero_reg && rt == 0) {
        /* load to $zero: no GPR write, but the data access + R3000A interlock still run */
        return fmt::format("(void)psx_cyc_load_word(cpu, {}, 0, 0x{:X}u);", addr, mask);
    }
    return fmt::format("{} = psx_cyc_load_word(cpu, {}, {}, 0x{:X}u);",
                       reg_name(rt), addr, rt, mask);
}

std::string CodeGenerator::translate_sw(uint32_t instr, const std::string& memory_addr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    int16_t offset = get_imm16(instr);

    if (!memory_addr.empty()) return fmt::format("psx_store_cycle_barrier(); PSX_STORE_WORD(cpu, {}, {});", memory_addr, reg_name(rt));
    if (offset == 0) {
        return fmt::format("psx_store_cycle_barrier(); PSX_STORE_WORD(cpu, {}, {});", reg_name(rs), reg_name(rt));
    } else {
        return fmt::format("psx_store_cycle_barrier(); PSX_STORE_WORD(cpu, {} + {}, {});",
                          reg_name(rs), offset, reg_name(rt));
    }
}

std::string CodeGenerator::translate_or(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    uint32_t rd = get_rd(instr);

    if (config_.optimize_zero_reg && rd == 0) {
        return "/* nop: write to $zero */";
    }

    // Optimize: move instruction (or $rd, $rs, $zero)
    if (rt == 0) {
        return fmt::format("{} = {};  /* move */", reg_name(rd), reg_name(rs));
    }
    if (rs == 0) {
        return fmt::format("{} = {};  /* move */", reg_name(rd), reg_name(rt));
    }

    return fmt::format("{} = {} | {};", reg_name(rd), reg_name(rs), reg_name(rt));
}

std::string CodeGenerator::translate_and(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    uint32_t rd = get_rd(instr);

    if (config_.optimize_zero_reg && rd == 0) {
        return "/* nop: write to $zero */";
    }

    return fmt::format("{} = {} & {};", reg_name(rd), reg_name(rs), reg_name(rt));
}

std::string CodeGenerator::translate_sll(uint32_t instr) {
    uint32_t rt = get_rt(instr);
    uint32_t rd = get_rd(instr);
    uint32_t shamt = get_shamt(instr);

    // nop instruction (sll $zero, $zero, 0)
    if (rd == 0 && rt == 0 && shamt == 0) {
        return "/* nop */";
    }

    if (config_.optimize_zero_reg && rd == 0) {
        return "/* nop: write to $zero */";
    }

    if (shamt == 0) {
        return fmt::format("{} = {};  /* no shift */", reg_name(rd), reg_name(rt));
    }

    return fmt::format("{} = {} << {};", reg_name(rd), reg_name(rt), shamt);
}

std::string CodeGenerator::translate_srl(uint32_t instr) {
    uint32_t rt = get_rt(instr);
    uint32_t rd = get_rd(instr);
    uint32_t shamt = get_shamt(instr);

    if (config_.optimize_zero_reg && rd == 0) {
        return "/* nop: write to $zero */";
    }

    return fmt::format("{} = (uint32_t){} >> {};", reg_name(rd), reg_name(rt), shamt);
}

std::string CodeGenerator::translate_slt(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    uint32_t rd = get_rd(instr);

    if (config_.optimize_zero_reg && rd == 0) {
        return "/* nop: write to $zero */";
    }

    return fmt::format("{} = ((int32_t){} < (int32_t){}) ? 1 : 0;",
                      reg_name(rd), reg_name(rs), reg_name(rt));
}

std::string CodeGenerator::translate_sltu(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    uint32_t rd = get_rd(instr);

    if (config_.optimize_zero_reg && rd == 0) {
        return "/* nop: write to $zero */";
    }

    return fmt::format("{} = ({} < {}) ? 1 : 0;",
                      reg_name(rd), reg_name(rs), reg_name(rt));
}

std::string CodeGenerator::translate_addu(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    uint32_t rd = get_rd(instr);

    if (config_.optimize_zero_reg && rd == 0) {
        return "/* nop: write to $zero */";
    }

    // Optimize: move instruction (addu $rd, $rs, $zero or addu $rd, $zero, $rt)
    if (rt == 0) {
        return fmt::format("{} = {};  /* move */", reg_name(rd), reg_name(rs));
    }
    if (rs == 0) {
        return fmt::format("{} = {};  /* move */", reg_name(rd), reg_name(rt));
    }

    return fmt::format("{} = {} + {};", reg_name(rd), reg_name(rs), reg_name(rt));
}

std::string CodeGenerator::translate_add(uint32_t instr) {
    // add and addu are functionally identical in practice (trap on overflow not used)
    return translate_addu(instr);
}

std::string CodeGenerator::translate_subu(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    uint32_t rd = get_rd(instr);

    if (config_.optimize_zero_reg && rd == 0) {
        return "/* nop: write to $zero */";
    }

    return fmt::format("{} = {} - {};", reg_name(rd), reg_name(rs), reg_name(rt));
}

std::string CodeGenerator::translate_sub(uint32_t instr) {
    // sub and subu are functionally identical in practice (trap on overflow not used)
    return translate_subu(instr);
}

std::string CodeGenerator::translate_lb(uint32_t instr, const std::string& memory_addr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    int16_t offset = get_imm16(instr);
    std::string addr = !memory_addr.empty() ? memory_addr : (offset == 0) ? reg_name(rs)
                                     : fmt::format("{} + {}", reg_name(rs), offset);
    uint32_t mask = 1u << rs;

    if (config_.optimize_zero_reg && rt == 0) {
        return fmt::format("(void)psx_cyc_load_byte(cpu, {}, 0, 0x{:X}u);", addr, mask);
    }
    return fmt::format("{} = (int32_t)(int8_t)psx_cyc_load_byte(cpu, {}, {}, 0x{:X}u);",
                       reg_name(rt), addr, rt, mask);
}

std::string CodeGenerator::translate_lbu(uint32_t instr, const std::string& memory_addr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    int16_t offset = get_imm16(instr);
    std::string addr = !memory_addr.empty() ? memory_addr : (offset == 0) ? reg_name(rs)
                                     : fmt::format("{} + {}", reg_name(rs), offset);
    uint32_t mask = 1u << rs;

    if (config_.optimize_zero_reg && rt == 0) {
        return fmt::format("(void)psx_cyc_load_byte(cpu, {}, 0, 0x{:X}u);", addr, mask);
    }
    return fmt::format("{} = psx_cyc_load_byte(cpu, {}, {}, 0x{:X}u);",
                       reg_name(rt), addr, rt, mask);
}

std::string CodeGenerator::translate_lh(uint32_t instr, const std::string& memory_addr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    int16_t offset = get_imm16(instr);
    std::string addr = !memory_addr.empty() ? memory_addr : (offset == 0) ? reg_name(rs)
                                     : fmt::format("{} + {}", reg_name(rs), offset);
    uint32_t mask = 1u << rs;

    if (config_.optimize_zero_reg && rt == 0) {
        return fmt::format("(void)psx_cyc_load_half(cpu, {}, 0, 0x{:X}u);", addr, mask);
    }
    return fmt::format("{} = (int32_t)(int16_t)psx_cyc_load_half(cpu, {}, {}, 0x{:X}u);",
                       reg_name(rt), addr, rt, mask);
}

std::string CodeGenerator::translate_lhu(uint32_t instr, const std::string& memory_addr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    int16_t offset = get_imm16(instr);
    std::string addr = !memory_addr.empty() ? memory_addr : (offset == 0) ? reg_name(rs)
                                     : fmt::format("{} + {}", reg_name(rs), offset);
    uint32_t mask = 1u << rs;

    if (config_.optimize_zero_reg && rt == 0) {
        return fmt::format("(void)psx_cyc_load_half(cpu, {}, 0, 0x{:X}u);", addr, mask);
    }
    return fmt::format("{} = psx_cyc_load_half(cpu, {}, {}, 0x{:X}u);",
                       reg_name(rt), addr, rt, mask);
}

std::string CodeGenerator::translate_lwl(uint32_t instr, const std::string& memory_addr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    int16_t offset = get_imm16(instr);

    // LWL: Load Word Left - merges high bytes from the aligned word into rt.
    // psx_lwl runs the full R3000A load interlock on the aligned address (GPR_DEP rs,
    // arm LDWhich=rt) and returns the merged value.
    std::string addr = !memory_addr.empty() ? memory_addr : (offset == 0) ? reg_name(rs)
                                     : fmt::format("{} + {}", reg_name(rs), (int32_t)offset);
    uint32_t mask = 1u << rs;
    if (config_.optimize_zero_reg && rt == 0) {
        return fmt::format("(void)psx_lwl(cpu, {}, {}, 0, 0x{:X}u);", addr, reg_name(rt), mask);
    }
    return fmt::format("{} = psx_lwl(cpu, {}, {}, {}, 0x{:X}u);",
                       reg_name(rt), addr, lwlr_merge_operand(rt), rt, mask);
}

std::string CodeGenerator::translate_lwr(uint32_t instr, const std::string& memory_addr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    int16_t offset = get_imm16(instr);

    // LWR: Load Word Right - merges low bytes from the aligned word into rt.
    std::string addr = !memory_addr.empty() ? memory_addr : (offset == 0) ? reg_name(rs)
                                     : fmt::format("{} + {}", reg_name(rs), (int32_t)offset);
    uint32_t mask = 1u << rs;
    if (config_.optimize_zero_reg && rt == 0) {
        return fmt::format("(void)psx_lwr(cpu, {}, {}, 0, 0x{:X}u);", addr, reg_name(rt), mask);
    }
    return fmt::format("{} = psx_lwr(cpu, {}, {}, {}, 0x{:X}u);",
                       reg_name(rt), addr, lwlr_merge_operand(rt), rt, mask);
}

std::string CodeGenerator::translate_swl(uint32_t instr, const std::string& memory_addr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    int16_t offset = get_imm16(instr);

    // SWL: Store Word Left - stores rt into memory using addr, MSB side
    // Generate a helper call: psx_swl(cpu, addr, cpu->rt)
    if (!memory_addr.empty()) return fmt::format("psx_swl(cpu, {}, {});", memory_addr, reg_name(rt));
    if (offset == 0) {
        return fmt::format("psx_swl(cpu, {}, {});", reg_name(rs), reg_name(rt));
    } else {
        return fmt::format("psx_swl(cpu, {} + {}, {});",
                          reg_name(rs), (int32_t)offset, reg_name(rt));
    }
}

std::string CodeGenerator::translate_swr(uint32_t instr, const std::string& memory_addr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    int16_t offset = get_imm16(instr);

    // SWR: Store Word Right - stores rt into memory using addr, LSB side
    // Generate a helper call: psx_swr(cpu, addr, cpu->rt)
    if (!memory_addr.empty()) return fmt::format("psx_swr(cpu, {}, {});", memory_addr, reg_name(rt));
    if (offset == 0) {
        return fmt::format("psx_swr(cpu, {}, {});", reg_name(rs), reg_name(rt));
    } else {
        return fmt::format("psx_swr(cpu, {} + {}, {});",
                          reg_name(rs), (int32_t)offset, reg_name(rt));
    }
}

std::string CodeGenerator::translate_sb(uint32_t instr, const std::string& memory_addr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    int16_t offset = get_imm16(instr);

    if (!memory_addr.empty()) return fmt::format("psx_store_cycle_barrier(); PSX_STORE_BYTE(cpu, {}, (uint8_t){});", memory_addr, reg_name(rt));
    if (offset == 0) {
        return fmt::format("psx_store_cycle_barrier(); PSX_STORE_BYTE(cpu, {}, (uint8_t){});", reg_name(rs), reg_name(rt));
    } else {
        return fmt::format("psx_store_cycle_barrier(); PSX_STORE_BYTE(cpu, {} + {}, (uint8_t){});",
                          reg_name(rs), offset, reg_name(rt));
    }
}

std::string CodeGenerator::translate_sh(uint32_t instr, const std::string& memory_addr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    int16_t offset = get_imm16(instr);

    if (!memory_addr.empty()) return fmt::format("psx_store_cycle_barrier(); PSX_STORE_HALF(cpu, {}, (uint16_t){});", memory_addr, reg_name(rt));
    if (offset == 0) {
        return fmt::format("psx_store_cycle_barrier(); PSX_STORE_HALF(cpu, {}, (uint16_t){});", reg_name(rs), reg_name(rt));
    } else {
        return fmt::format("psx_store_cycle_barrier(); PSX_STORE_HALF(cpu, {} + {}, (uint16_t){});",
                          reg_name(rs), offset, reg_name(rt));
    }
}

std::string CodeGenerator::translate_sra(uint32_t instr) {
    uint32_t rt = get_rt(instr);
    uint32_t rd = get_rd(instr);
    uint32_t shamt = get_shamt(instr);

    if (config_.optimize_zero_reg && rd == 0) {
        return "/* nop: write to $zero */";
    }

    return fmt::format("{} = (int32_t){} >> {};", reg_name(rd), reg_name(rt), shamt);
}

std::string CodeGenerator::translate_andi(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    uint16_t imm = get_imm16_u(instr);

    if (config_.optimize_zero_reg && rt == 0) {
        return "/* nop: write to $zero */";
    }

    return fmt::format("{} = {} & 0x{:04X};", reg_name(rt), reg_name(rs), imm);
}

std::string CodeGenerator::translate_ori(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    uint16_t imm = get_imm16_u(instr);

    if (config_.optimize_zero_reg && rt == 0) {
        return "/* nop: write to $zero */";
    }

    // Optimize: loading immediate into register (from $zero)
    if (rs == 0) {
        return fmt::format("{} = 0x{:04X};", reg_name(rt), imm);
    }

    return fmt::format("{} = {} | 0x{:04X};", reg_name(rt), reg_name(rs), imm);
}

std::string CodeGenerator::translate_xori(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    uint16_t imm = get_imm16_u(instr);

    if (config_.optimize_zero_reg && rt == 0) {
        return "/* nop: write to $zero */";
    }

    return fmt::format("{} = {} ^ 0x{:04X};", reg_name(rt), reg_name(rs), imm);
}

std::string CodeGenerator::translate_xor(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    uint32_t rd = get_rd(instr);

    if (config_.optimize_zero_reg && rd == 0) {
        return "/* nop: write to $zero */";
    }

    return fmt::format("{} = {} ^ {};", reg_name(rd), reg_name(rs), reg_name(rt));
}

std::string CodeGenerator::translate_nor(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    uint32_t rd = get_rd(instr);

    if (config_.optimize_zero_reg && rd == 0) {
        return "/* nop: write to $zero */";
    }

    // Optimize: not instruction (nor $rd, $rs, $zero)
    if (rt == 0) {
        return fmt::format("{} = ~{};  /* not */", reg_name(rd), reg_name(rs));
    }
    if (rs == 0) {
        return fmt::format("{} = ~{};  /* not */", reg_name(rd), reg_name(rt));
    }

    return fmt::format("{} = ~({} | {});", reg_name(rd), reg_name(rs), reg_name(rt));
}

std::string CodeGenerator::translate_sllv(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    uint32_t rd = get_rd(instr);

    if (config_.optimize_zero_reg && rd == 0) {
        return "/* nop: write to $zero */";
    }

    return fmt::format("{} = {} << ({} & 0x1F);", reg_name(rd), reg_name(rt), reg_name(rs));
}

std::string CodeGenerator::translate_srlv(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    uint32_t rd = get_rd(instr);

    if (config_.optimize_zero_reg && rd == 0) {
        return "/* nop: write to $zero */";
    }

    return fmt::format("{} = (uint32_t){} >> ({} & 0x1F);", reg_name(rd), reg_name(rt), reg_name(rs));
}

std::string CodeGenerator::translate_srav(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    uint32_t rd = get_rd(instr);

    if (config_.optimize_zero_reg && rd == 0) {
        return "/* nop: write to $zero */";
    }

    return fmt::format("{} = (int32_t){} >> ({} & 0x1F);", reg_name(rd), reg_name(rt), reg_name(rs));
}

std::string CodeGenerator::translate_slti(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    int16_t imm = get_imm16(instr);

    if (config_.optimize_zero_reg && rt == 0) {
        return "/* nop: write to $zero */";
    }

    return fmt::format("{} = ((int32_t){} < {}) ? 1 : 0;",
                      reg_name(rt), reg_name(rs), imm);
}

std::string CodeGenerator::translate_sltiu(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    int16_t imm = get_imm16(instr);  // Sign-extended for comparison

    if (config_.optimize_zero_reg && rt == 0) {
        return "/* nop: write to $zero */";
    }

    return fmt::format("{} = ({} < (uint32_t){}) ? 1 : 0;",
                      reg_name(rt), reg_name(rs), imm);
}

std::string CodeGenerator::translate_mult(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);

    return fmt::format("{{ int64_t result = (int64_t)(int32_t){} * (int64_t)(int32_t){}; cpu->lo = (uint32_t)result; cpu->hi = (uint32_t)(result >> 32); }}"
                      "\n#ifdef PSX_ENABLE_BLOCK_CYCLES\n    psx_muldiv_set(cpu, psx_mult_latency_s({}));\n#endif",
                      reg_name(rs), reg_name(rt), reg_name(rs));
}

std::string CodeGenerator::translate_multu(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);

    return fmt::format("{{ uint64_t result = (uint64_t){} * (uint64_t){}; cpu->lo = (uint32_t)result; cpu->hi = (uint32_t)(result >> 32); }}"
                      "\n#ifdef PSX_ENABLE_BLOCK_CYCLES\n    psx_muldiv_set(cpu, psx_mult_latency_u({}));\n#endif",
                      reg_name(rs), reg_name(rt), reg_name(rs));
}

std::string CodeGenerator::translate_div(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);

    // MIPS division: quotient in LO, remainder in HI. DIV never traps
    // (PSX-SPX "CPU Specifications", Multiply/divide): x/0 gives HI=x and
    // LO=-1 (x>=0) or +1 (x<0); -80000000h/-1 gives HI=0, LO=-80000000h.
    // The second case is undefined in C and faults on x86 hosts.
    return fmt::format("if ({1} == 0) {{ cpu->lo = ((int32_t){0} >= 0) ? 0xFFFFFFFF : 1; cpu->hi = (uint32_t){0}; }} else if ({0} == 0x80000000u && {1} == 0xFFFFFFFFu) {{ cpu->lo = 0x80000000u; cpu->hi = 0u; }} else {{ cpu->lo = (uint32_t)((int32_t){0} / (int32_t){1}); cpu->hi = (uint32_t)((int32_t){0} % (int32_t){1}); }}"
                      "\n#ifdef PSX_ENABLE_BLOCK_CYCLES\n    psx_muldiv_set(cpu, 37u);\n#endif",
                      reg_name(rs), reg_name(rt));
}

std::string CodeGenerator::translate_divu(uint32_t instr) {
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);

    // MIPS division: quotient in LO, remainder in HI
    // Handle division by zero (MIPS behavior: result is unpredictable but doesn't trap)
    return fmt::format("if ({} != 0) {{ cpu->lo = {} / {}; cpu->hi = {} % {}; }} else {{ cpu->lo = 0xFFFFFFFF; cpu->hi = {}; }}"
                      "\n#ifdef PSX_ENABLE_BLOCK_CYCLES\n    psx_muldiv_set(cpu, 37u);\n#endif",
                      reg_name(rt), reg_name(rs), reg_name(rt), reg_name(rs), reg_name(rt), reg_name(rs));
}

std::string CodeGenerator::translate_mfhi(uint32_t instr) {
    uint32_t rd = get_rd(instr);

    // Stall until the mult/div completion deadline (faithful R3000A) — happens
    // even when rd==$zero (the read still stalls on HW).
    const char* stall = "\n#ifdef PSX_ENABLE_BLOCK_CYCLES\n    psx_muldiv_stall(cpu);\n#endif";
    if (config_.optimize_zero_reg && rd == 0) {
        return fmt::format("/* nop: write to $zero */{}", stall);
    }

    return fmt::format("{} = cpu->hi;{}", reg_name(rd), stall);
}

std::string CodeGenerator::translate_mflo(uint32_t instr) {
    uint32_t rd = get_rd(instr);

    const char* stall = "\n#ifdef PSX_ENABLE_BLOCK_CYCLES\n    psx_muldiv_stall(cpu);\n#endif";
    if (config_.optimize_zero_reg && rd == 0) {
        return fmt::format("/* nop: write to $zero */{}", stall);
    }

    return fmt::format("{} = cpu->lo;{}", reg_name(rd), stall);
}

std::string CodeGenerator::translate_mthi(uint32_t instr) {
    uint32_t rs = get_rs(instr);

    return fmt::format("cpu->hi = {};", reg_name(rs));
}

std::string CodeGenerator::translate_mtlo(uint32_t instr) {
    uint32_t rs = get_rs(instr);

    return fmt::format("cpu->lo = {};", reg_name(rs));
}

// Explicit branch-site kinds ([widescreen.cull] bltz_sites, bgez_sites,
// branch_keep_sites) name one conditional branch each. In the main EXE a
// listed address holding anything else is a hard error, as for the other
// explicit kinds: bltz_sites needs `bltz` (REGIMM rt=0), bgez_sites `bgez`
// (REGIMM rt=1), branch_keep_sites a conditional branch the emitter can keep
// (REGIMM, beq, bne, blez, bgtz). Overlay variants at the same address keep
// their vanilla code.
void CodeGenerator::check_explicit_branch_site(uint32_t addr, uint32_t instr) const {
    if (config_.overlay_mode) return;
    const uint32_t op = (instr >> 26) & 0x3Fu;
    const uint32_t rt = (instr >> 16) & 0x1Fu;
    const char* kind = nullptr;
    const char* want = nullptr;
    if (config_.ws_cull_bltz_sites.count(addr) && !(op == 0x01u && rt == 0x00u)) {
        kind = "bltz"; want = "bltz";
    } else if (config_.ws_cull_bgez_sites.count(addr) &&
               !(op == 0x01u && rt == 0x01u)) {
        kind = "bgez"; want = "bgez";
    } else if (config_.ws_cull_branch_keep_sites.count(addr) &&
               !(op == 0x01u || (op >= 0x04u && op <= 0x07u))) {
        kind = "branch_keep"; want = "a conditional branch";
    }
    if (!kind) return;
    fmt::print(stderr, "ERROR: [widescreen.cull] {} site 0x{:08X} is not {} "
               "(0x{:08X})\n", kind, addr, want, instr);
    std::exit(1);
}

std::string CodeGenerator::generate_branch_condition(uint32_t instr, uint32_t addr) {
    uint32_t opcode = (instr >> 26) & 0x3F;
    uint32_t rs = get_rs(instr);
    uint32_t rt = get_rt(instr);
    for (const auto& site : config_.ws_cull_masked_reject_sites) {
        if ((site.address & 0x1FFFFFFFu) != (addr & 0x1FFFFFFFu)) continue;
        if (site.expected != instr) {
            if (config_.overlay_mode) continue;
            fmt::print(stderr, "ERROR: masked_reject instruction mismatch at 0x{:08X}\n", addr);
            std::exit(1);
        }
        // BLTZ GTE error-summary consumers retain the signed original
        // predicate at 4:3. Non-summary positive flags are not a reject.
        if (opcode == 1u)
            return fmt::format("psx_ws_x_margin() > 0 ? psx_ws_masked_reject({}, 0x{:08X}u) : ((int32_t){} < 0)",
                               reg_name(rs), site.reject_mask, reg_name(rs));
        return fmt::format("psx_ws_masked_reject({}, 0x{:08X}u)",
                           reg_name(rs), site.reject_mask);
    }
    auto keep_branch_if_wide = [&](std::string cond) {
        if (!config_.ws_cull_branch_keep_sites.count(addr))
            return cond;
        return fmt::format("psx_ws_x_margin() > 0 ? 0 : ({}) /* ws branch keep */",
                           cond);
    };
    // NCLIP/backface sign branches (bltz/bgez/blez/bgtz on a MAC0 copy).
    // nclip_keep: reject forced not-taken while wide. nclip_exact: test the
    // exact tracked sign while wide. Every sign-test shape is supported: the
    // title's emitter decides which one its backface reject uses. Returns ""
    // when addr is not a configured NCLIP site.
    auto nclip_sign_branch = [&](const char *cmp) -> std::string {
        if (config_.ws_cull_nclip_keep_sites.count(addr))
            return fmt::format("psx_ws_x_margin() > 0 ? 0 : ((int32_t){} {} 0) /* ws nclip keep */",
                               reg_name(rs), cmp);
        if (config_.ws_cull_nclip_exact_sites.count(addr))
            return fmt::format("psx_ws_x_margin() > 0 ? (gte_nclip_exact_sign((int32_t){}, 0x{:08X}u) {} 0) : ((int32_t){} {} 0) /* ws exact nclip */",
                               reg_name(rs), addr, cmp, reg_name(rs), cmp);
        return "";
    };

    // REGIMM branches. R3000A hardware decodes EVERY rt value here, not just
    // the four assembler mnemonics: the branch sense is rt bit 0 (0 = bltz,
    // 1 = bgez) and the link register is written iff (rt & 0x1E) == 0x10 —
    // Beetle cpu.cpp op_BCOND: result = (int32)(rs ^ (rt<<31)) < 0,
    // link = ((rt & 0x1E) == 0x10). Undefined rt values appear when discovery
    // sweeps data-as-code into a function; emitting the hardware decode keeps
    // the regen alive AND matches the oracle if the word is ever executed.
    check_explicit_branch_site(addr, instr);
    if (config_.ws_cull_nclip_exact_sites.count(addr) &&
        (opcode == 0x06 || opcode == 0x07 ||
         (opcode == 0x01 && ((instr >> 16) & 31) <= 1))) {
        const char* compare = opcode == 0x06 ? "<= 0" : opcode == 0x07 ? "> 0" :
            ((instr >> 16) & 1) ? ">= 0" : "< 0";
        return fmt::format("psx_ws_nclip_branch(0x{:08X}u, 0x{:08X}u, (int32_t){}, ((int32_t){} {})) /* guarded wide nclip */",
                           addr, instr, reg_name(rs), reg_name(rs), compare);
    }
    if (opcode == 0x01) {
        uint32_t regimm_op = (instr >> 16) & 0x1F;
        if ((regimm_op & 0x01u) == 0x00u) { // bltz family (incl. bltzal + undefined mirrors)
            // LEFT-edge funnel bltz: reject only past the revealed margin.
            // Identity at 4:3 (margin 0). Three sources, in the precedence the
            // dirty-RAM interpreter applies (docs/WIDESCREEN.md): (a) explicit
            // [widescreen.cull] bltz_sites, the left-edge counterpart to
            // slti_sites, for X-only funnels auto_screen_x can't qualify (whose
            // bltz would otherwise never be widened); (b) screen_x_sites; (c)
            // auto_screen_x's detect_cull_bltz_sites classification
            // (ws_cull_bltz_pcs_).
            if (regimm_op == 0x00 && config_.ws_cull_bltz_sites.count(addr))
                return fmt::format("psx_ws_cull_bltz({}) /* ws cull (left edge) */",
                                   reg_name(rs));
            // [widescreen.cull] screen_x_sites on a bltz: the tested register
            // holds a screen X in its high half (`SX << 16`). bltz_sites
            // compares the whole register with -margin and so never widens
            // this form; take the branch only while SX < -margin. Identity at
            // 4:3. An explicit listing outranks the classifier.
            if (regimm_op == 0x00 && config_.ws_cull_screen_x_sites.count(addr))
                return fmt::format("psx_ws_cull_bltz_hi({}) /* ws cull (left edge, X in the high half) */",
                                   reg_name(rs));
            if (regimm_op == 0x00 && ws_cull_bltz_pcs_.count(addr))
                return fmt::format("psx_ws_cull_bltz({}) /* ws cull (left edge) */",
                                   reg_name(rs));
            if (regimm_op == 0x00) {
                const std::string n = nclip_sign_branch("<");
                if (!n.empty()) return n;
            }
            return keep_branch_if_wide(
                fmt::format("(int32_t){} < 0", reg_name(rs)));
        } else {                            // bgez family (incl. bgezal + undefined mirrors)
            // Explicit [widescreen.cull] bgez_sites: the LEFT-edge keep of a
            // signed per-vertex chain (`bgez x0,keep; ...; bltz xN,reject`).
            // Keep while x >= -margin so the chain rejects only when every
            // vertex is left of the revealed edge. Identity at 4:3.
            if (regimm_op == 0x01 && config_.ws_cull_bgez_sites.count(addr))
                return fmt::format("psx_ws_cull_bgez({}) /* ws cull (left keep) */",
                                   reg_name(rs));
            // [widescreen.cull] screen_x_sites on a bgez: the left-edge keep
            // of a chain whose register holds `SX << 16`, paired with the
            // high-half bltz above. Keep while SX >= -margin. Identity at 4:3.
            if (regimm_op == 0x01 && config_.ws_cull_screen_x_sites.count(addr))
                return fmt::format("psx_ws_cull_bgez_hi({}) /* ws cull (left keep, X in the high half) */",
                                   reg_name(rs));
            if (regimm_op == 0x01) {
                const std::string n = nclip_sign_branch(">=");
                if (!n.empty()) return n;
            }
            return keep_branch_if_wide(
                fmt::format("(int32_t){} >= 0", reg_name(rs)));
        }
    }
    // Standard branches
    switch (opcode) {
        case 0x04: // beq
        case 0x14: // beql
            return keep_branch_if_wide(
                fmt::format("{} == {}", reg_name(rs), reg_name(rt)));

        case 0x05: // bne
        case 0x15: // bnel
            return keep_branch_if_wide(
                fmt::format("{} != {}", reg_name(rs), reg_name(rt)));

        case 0x06: // blez
        case 0x16: // blezl
            if (const std::string n = nclip_sign_branch("<="); !n.empty())
                return n;
            return keep_branch_if_wide(
                fmt::format("(int32_t){} <= 0", reg_name(rs)));

        case 0x07: // bgtz
        case 0x17: // bgtzl
            if (const std::string n = nclip_sign_branch(">"); !n.empty())
                return n;
            return keep_branch_if_wide(
                fmt::format("(int32_t){} > 0", reg_name(rs)));
    }

    return keep_branch_if_wide("0 /* unknown branch condition: defaults to not-taken */");
}

std::string CodeGenerator::mod_instruction_call(uint32_t addr, uint32_t instr) const {
    const bool selected = std::any_of(config_.mod_instruction_sites.begin(),
        config_.mod_instruction_sites.end(), [=](uint32_t site) {
            return (site & 0x1FFFFFFFu) == (addr & 0x1FFFFFFFu);
        });
    return selected ? fmt::format("psx_mod_instruction(cpu, 0x{:08X}u, 0x{:08X}u);\n", addr, instr) : "";
}
const PSXRecompV4::ModImmediateSite* CodeGenerator::find_mod_immediate_site(
        uint32_t addr, uint32_t instr) const {
    const uint32_t phys = addr & 0x1FFFFFFFu;
    bool address_listed = false;
    for (const auto& site : config_.mod_immediate_sites) {
        if ((site.address & 0x1FFFFFFFu) != phys) continue;
        address_listed = true;
        if (site.expected == instr) return &site;
    }
    if (address_listed && !config_.overlay_mode) {
        fmt::print(stderr,
                   "ERROR: [[mod_immediate.sites]] expected word does not match "
                   "0x{:08X} at 0x{:08X}\n", instr, addr);
        std::exit(1);
    }
    return nullptr;
}

std::string CodeGenerator::mod_immediate_translation(
        uint32_t addr, uint32_t instr, const PSXRecompV4::ModImmediateSite& site) {
    const std::string& ind = config_.indent;
    std::string out = ind + fmt::format(
        "switch (psx_mod_immediate_select({}u)) {{  /* mod immediate 0x{:08X} */\n",
        site.group, addr);
    for (size_t i = 0; i < site.values.size(); ++i) {
        const uint32_t word = (instr & 0xFFFF0000u) | site.values[i];
        out += ind + fmt::format("case {}u: {{ /* 0x{:08X} */\n", i + 1u, word);
        out += translate_instruction_core(addr, word, "", instr) + "\n";
        out += ind + "    break;\n" + ind + "}\n";
    }
    out += ind + "default: {\n";
    out += translate_instruction_core(addr, instr) + "\n";
    out += ind + "    break;\n" + ind + "}\n" + ind + "}";
    return out;
}

// [[draw_distance.clamp]]: a main-EXE ordering-table range guard. While a
// mod has the clamps on, the site's register is clamped to `max` before the
// instruction runs, so the guard keeps a far primitive in the last OT slot
// instead of dropping it. Identity while off. Captured overlays may hold
// unrelated code at a listed address and keep their own code.
std::string CodeGenerator::draw_distance_clamp_prefix(uint32_t addr,
                                                      uint32_t instr) const {
    if (config_.overlay_mode || config_.draw_distance_clamp_sites.empty())
        return {};
    for (const auto& site : config_.draw_distance_clamp_sites) {
        if ((site.address & 0x1FFFFFFFu) != (addr & 0x1FFFFFFFu)) continue;
        if (instr != site.expected) {
            fmt::print(stderr,
                       "ERROR: [[draw_distance.clamp]] expected 0x{:08X} at "
                       "0x{:08X}, found 0x{:08X}\n",
                       site.expected, addr, instr);
            std::exit(1);
        }
        // A load into the register in the previous slot is still in flight
        // (MIPS-I load delay): the clamp would act on the stale value.
        if (const auto prev = exe_.read_word(addr - 4u)) {
            const uint32_t pop = *prev >> 26;
            if (pop >= 0x20u && pop <= 0x26u && get_rt(*prev) == site.reg) {
                fmt::print(stderr,
                           "ERROR: [[draw_distance.clamp]] site 0x{:08X} is "
                           "the load-delay slot of a load into reg {}\n",
                           addr, site.reg);
                std::exit(1);
            }
        }
        return fmt::format(
            "if (g_psx_draw_distance_clamp && (int32_t){0} > {1}) {0} = "
            "(uint32_t)({1});  /* draw-distance clamp: keep far geometry */",
            reg_name((int)site.reg), site.max);
    }
    return {};
}

std::string CodeGenerator::translate_instruction(uint32_t addr, uint32_t instr,
                                                PgxpPlainSpan* precision_span) {
    PgxpPlainSpan precision_input;
    if (precision_span) {
        precision_input = *precision_span;
        if (config_.mod_instruction_sites.count(addr) ||
            config_.mod_instruction_sites.count(runtime_pc(addr)))
            precision_input.barrier();
        /* Every early/special emission stays conservative. Only the ordinary
         * single-hook ALU path below can publish a proven-plain result. */
        precision_span->barrier();
    }
    std::string clamp = draw_distance_clamp_prefix(addr, instr);
    const std::string hook = mod_instruction_call(addr, instr);
    const PSXRecompV4::ModImmediateSite* imm_site = find_mod_immediate_site(addr, instr);
    std::string body = imm_site ? mod_immediate_translation(addr, instr, *imm_site)
                                      : translate_instruction_core(addr, instr);
    const bool ordinary = !imm_site && hook.empty() && clamp.empty() &&
        body.find("psx_") == std::string::npos && body.find("gte_") == std::string::npos;
    if(precision_region_body_) {
        if(precision_geometry_dead_.count(addr)) {
            const auto effect=pgxp_flow_effect(instr);
            std::string prefix;
            if(effect.pure_alu)precision_region_state_[effect.destination]={};
            else prefix=region_flush(precision_geometry_scratch_);
            const bool saved=precision_operation_body_;precision_operation_body_=true;
            const auto integer=translate_instruction_core(addr,instr);
            precision_operation_body_=saved;
            return prefix+integer+" /* precision-demand: geometry-dead control frame */";
        }
        const auto before=precision_region_state_;
        const auto hook_at=body.find("PGXP_ALU(");
        const bool candidate=!precision_region_opaque_.count(addr) &&
            ((ordinary && hook_at!=std::string::npos && body.find("PGXP_ALU(",hook_at+1u)==std::string::npos) ||
             (precision_geometry_scratch_ && (instr>>26)==0x24u && pgxp_region_scratch_memory(instr,before)));
        unsigned destination=0;PgxpRegionValue value;
        if(candidate && pgxp_region_definition(instr,before,destination,value,precision_geometry_scratch_)) {
            const bool saved=precision_operation_body_;precision_operation_body_=true;
            const auto integer=translate_instruction_core(addr,instr);
            precision_operation_body_=saved;
            precision_region_state_[destination]=value;
            return integer+" /* precision-demand: native integer definition */";
        }
        const auto effect=pgxp_flow_effect(instr);
        if(precision_geometry_scratch_ && !precision_region_opaque_.count(addr)) {
            auto next=before;uint32_t publish=0;
            if(pgxp_region_operand_boundary(instr,next,&publish)) {
                auto consumed=before;bool any=false;
                for(unsigned r=1;r<32;++r) {
                    if(!(publish&(1u<<r)))consumed[r]={};
                    any|=consumed[r].known;
                }
                precision_region_state_=next;
                return (any?config_.indent+region_materializer(consumed)+"(cpu);\n":"")+
                    hook+body+" /* precision-demand: operand-only scratch/GTE boundary */";
            }
        }
        if(!ordinary || effect.defines || effect.uses || effect.barrier || (instr>>26)>=0x10u) {
            const bool explicit_cpu=precision_geometry_scratch_ && pgxp_region_explicit_cpu_effect(instr);
            const auto out=region_flush(explicit_cpu);
            if(explicit_cpu)pgxp_region_canonical_effect(instr,precision_region_state_);
            return out+hook+body;
        }
        return hook+body;
    }
    bool dead_shadow = false;
    if (ordinary && precision_dead_alu_.count(addr)) {
        const auto at = body.find("PGXP_ALU(");
        if (at != std::string::npos && body.find("PGXP_ALU(", at + 1u) == std::string::npos) {
            const auto effect = pgxp_flow_effect(instr);
            const char* selected = precision_elided_alu_.count(addr)
                ? "PGXP_FLOW_ELIDED_ALU" : "PGXP_FLOW_DEAD_ALU";
            body.replace(at, 9u, fmt::format("{}({}u, ", selected, effect.destination));
            dead_shadow = true;
        }
    }
    if (!dead_shadow && precision_span && ordinary && body.find("psx_") == std::string::npos &&
        body.find("gte_") == std::string::npos) {
        const auto hook = body.find("PGXP_ALU(");
        if (hook != std::string::npos && body.find("PGXP_ALU(", hook + 1u) == std::string::npos) {
            *precision_span = precision_input;
            uint32_t destination;
            if (precision_span->consume_alu(instr, destination))
                body.replace(hook, 9u, fmt::format("PGXP_PLAIN_ALU({}u, ", destination));
        }
    }
    if (clamp.empty()) return hook + body;
    // The core translation carries its own indent; give the clamp the same.
    return hook + config_.indent + clamp + "\n" + body;
}

// ramread (debug_server.c) names the instruction behind a main-RAM read: every
// guest load (LB/LH/LWL/LW/LBU/LHU/LWR/LWC2) publishes its PC first. The macro
// is ((void)0) in release executables and one flag test otherwise (cpu_state.h).
// The mark is the last statement before the load's read helper: no cycle
// charge may sit between them, since a charge can run device events that read
// RAM. LWC2 therefore marks after its GTE stall (psx_gte_stall advances the
// clock); the helpers' own load timing parks the PC (memory.c, and
// psx_direct_memory.h in overlay DLLs).
// A [[mod_instruction]] memory site recurses with its rewritten address: the
// inner call publishes, after psx_mod_memory_address has run, so nothing the
// mod reads can take the PC.
std::string CodeGenerator::translate_instruction_core(uint32_t addr, uint32_t instr,
    const std::string& memory_addr, uint32_t original_instruction) {
    const uint32_t opcode = (instr >> 26) & 0x3Fu;
    const bool load = (opcode >= 0x20u && opcode <= 0x26u) || opcode == 0x32u;
    const bool mark = load &&
        !(memory_addr.empty() && !mod_instruction_call(addr, instr).empty());
    const std::string load_pc_mark = mark
        ? fmt::format("PSX_DEBUG_LOAD_PC(0x{:08X}u); ", runtime_pc(addr)) : std::string();
    std::string body = translate_instruction_core_body(addr, instr, memory_addr,
        original_instruction, opcode == 0x32u ? load_pc_mark : std::string());
    if (!mark || opcode == 0x32u) return body;
    const size_t at = body.compare(0, config_.indent.size(), config_.indent) == 0
        ? config_.indent.size() : 0u;
    body.insert(at, load_pc_mark);
    return body;
}

std::string CodeGenerator::translate_instruction_core_body(uint32_t addr, uint32_t instr,
    const std::string& memory_addr, uint32_t original_instruction,
    const std::string& lwc2_load_pc_mark) {
    uint32_t opcode = (instr >> 26) & 0x3F;
    uint32_t funct = instr & 0x3F;
    const bool memory = (opcode >= 0x20 && opcode <= 0x26) || opcode == 0x28 || opcode == 0x29 ||
        opcode == 0x2a || opcode == 0x2b || opcode == 0x2e || opcode == 0x32 || opcode == 0x3a;
    if (memory && memory_addr.empty() && !mod_instruction_call(addr, instr).empty()) {
        const uint32_t guard = original_instruction ? original_instruction : instr;
        const std::string raw = fmt::format("(uint32_t)({} + {})", reg_name(get_rs(instr)), (int)get_imm16(instr));
        return config_.indent + fmt::format(
            "{{ uint32_t _mod_ea = psx_mod_memory_address(cpu, 0x{:08X}u, 0x{:08X}u, {});\n",
            runtime_pc(addr), guard, raw) +
            translate_instruction_core(addr, instr, "_mod_ea", guard) + "\n" + config_.indent + "}";
    }

    // Instruction comment (if enabled)
    std::string comment;
    if (config_.emit_comments) {
        comment = fmt::format("  /* 0x{:08X}: 0x{:08X} */", addr, instr);
    }

    std::string code;

    // [[widescreen.cull.window]]: a camera-relative screen-X window. The
    // lower site (addiu LO, CAM, -W) becomes CAM - W - m and the upper test
    // (slt T, X, CAM) becomes X < CAM + m; the lower test and both branches
    // stay vanilla. Emitted only when all five words read back exactly from
    // this image (in this instruction's segment): the main EXE fails on any
    // mismatch, an overlay variant with another word in any slot is vanilla.
    // Checked first so no single-instruction kind at the same address wins.
    if (!config_.ws_cull_window_sites.empty() &&
        (opcode == 0x09u || (opcode == 0x00u && funct == 0x2Au))) {
        for (const auto& site : config_.ws_cull_window_sites) {
            const uint32_t phys = addr & 0x1FFFFFFFu;
            const bool lower = (site.addresses[0] & 0x1FFFFFFFu) == phys;
            const bool upper = (site.addresses[3] & 0x1FFFFFFFu) == phys;
            if (!lower && !upper) continue;
            const uint32_t segment = addr & ~0x1FFFFFFFu;
            uint32_t bad_addr = 0, bad_want = 0, bad_got = 0;
            bool ok = true;
            for (size_t i = 0; ok && i < site.addresses.size(); i++) {
                const uint32_t a = segment | (site.addresses[i] & 0x1FFFFFFFu);
                const uint32_t want = site.expected[i];
                uint32_t got = ~want;
                if (a == addr) got = instr;
                else if (const auto w = exe_.read_word(a)) got = *w;
                if (got != want) {
                    ok = false;
                    bad_addr = a; bad_want = want; bad_got = got;
                }
            }
            if (!ok) {
                if (config_.overlay_mode) continue;
                fmt::print(stderr,
                           "ERROR: [[widescreen.cull.window]] expected 0x{:08X} at "
                           "0x{:08X}, found 0x{:08X}\n",
                           bad_want, bad_addr, bad_got);
                std::exit(1);
            }
            std::string window;
            if (lower) {
                window = fmt::format(
                    "{} = psx_ws_cull_window_lower({}, {});",
                    reg_name(get_rt(instr)), reg_name(get_rs(instr)),
                    (int)get_imm16(instr));
            } else {
                window = fmt::format(
                    "{} = psx_ws_cull_window_upper({}, {});",
                    reg_name(get_rd(instr)), reg_name(get_rs(instr)),
                    reg_name(get_rt(instr)));
            }
            // The ordinary ALU shadow update, as for the vanilla instruction.
            if (!precision_operation_body_)
                PSXRecomp::append_pgxp_hooks(instr, window, memory_addr);
            return config_.indent + window +
                   (lower ? "  /* ws window lower bound */" : "  /* ws window upper test */") +
                   comment;
        }
    }

    // Full-word-guarded terrain-frustum half-angle constants. Scaling the
    // tangent is the geometric counterpart of widening the horizontal
    // projection; adding screen pixels directly to 12-bit angle units is not.
    for (const auto& site : config_.ws_cull_angle_sites) {
        if ((site.address & 0x1FFFFFFFu) !=
            (addr & 0x1FFFFFFFu)) continue;
        if (instr != site.expected) {
            if (config_.overlay_mode) continue;
            fmt::print(stderr,
                       "ERROR: cull angle expected 0x{:08X} at 0x{:08X}, "
                       "found 0x{:08X}\n",
                       site.expected, addr, instr);
            std::exit(1);
        }
        if ((opcode != 0x08u && opcode != 0x09u) ||
            get_rs(instr) != 0u) {
            fmt::print(stderr,
                       "ERROR: cull angle site 0x{:08X} is not "
                       "ADDI/ADDIU rt,zero,imm (0x{:08X})\n",
                       addr, instr);
            std::exit(1);
        }
        const uint32_t dst = get_rt(instr);
        const int32_t vanilla = (int16_t)(instr & 0xFFFFu);
        return fmt::format(
            "{} = psx_ws_angle_widen({}u);"
            "  /* aspect-scaled terrain frustum half-angle */{}",
            reg_name(dst), (uint32_t)vanilla, comment);
    }

    for (const auto& site : config_.ws_signed_x_bound_sites) {
        if ((site.address & 0x1FFFFFFFu) != (addr & 0x1FFFFFFFu)) continue;
        if (instr != site.expected) {
            if (config_.overlay_mode) continue;
            fmt::print(stderr,
                       "ERROR: signed_x_bound expected 0x{:08X} at 0x{:08X}, found 0x{:08X}\n",
                       site.expected, addr, instr);
            std::exit(1);
        }
        const uint32_t bound_opcode = instr >> 26;
        if (bound_opcode == 0x0Fu) { // LUI rt,imm: signed Q16 gameplay bound
            const int32_t vanilla = (int32_t)((instr & 0xFFFFu) << 16);
            return fmt::format("{} = (uint32_t)psx_ws_player_x_bound((int32_t)0x{:08X});"
                               "  /* typed native-wide signed X bound */{}",
                               reg_name(get_rt(instr)), (uint32_t)vanilla, comment);
        }
        if ((bound_opcode == 0x09u || bound_opcode == 0x0Du) &&
            get_rs(instr) == 0u && get_rt(instr) != 0u) {
            // ADDIU sign-extends, ORI zero-extends its screen-pixel constant.
            const int32_t vanilla = bound_opcode == 0x09u
                ? (int16_t)(instr & 0xFFFFu) : (int32_t)(instr & 0xFFFFu);
            return fmt::format("{} = (uint32_t)psx_ws_screen_x_bound({});"
                               "  /* typed native-wide signed screen-X bound */{}",
                               reg_name(get_rt(instr)), vanilla, comment);
        }
        if (!config_.overlay_mode) {
            fmt::print(stderr,
                       "ERROR: signed_x_bound site 0x{:08X} is not LUI or ADDIU/ORI rt,zero,nonzero-imm (0x{:08X})\n",
                       addr, instr);
            std::exit(1);
        }
    }

    // Full-word-guarded, camera-horizontal model-participation cones. The
    // runtime helper preserves the original compare at 4:3 and every vanilla
    // keep verdict, adding only the aspect-derived horizontal fringe.
    for (const auto& site : config_.ws_aspect_cone.sites) {
        if ((site.address & 0x1FFFFFFFu) != (addr & 0x1FFFFFFFu)) continue;
        if (instr != site.expected) {
            if (config_.overlay_mode) continue;
            fmt::print(stderr,
                       "ERROR: aspect cone expected 0x{:08X} at 0x{:08X}, "
                       "found 0x{:08X}\n",
                       site.expected, addr, instr);
            std::exit(1);
        }
        const bool is_slti = opcode == 0x0A;
        const bool is_slt =
            opcode == 0x00 && (instr & 0x3Fu) == 0x2Au &&
            ((instr >> 6) & 0x1Fu) == 0u;
        if (!is_slti && !is_slt) {
            fmt::print(stderr,
                       "ERROR: aspect cone site 0x{:08X} is not signed "
                       "SLTI/SLT "
                       "(0x{:08X})\n", addr, instr);
            std::exit(1);
        }
        const uint32_t dst = is_slti ? get_rt(instr) : get_rd(instr);
        const std::string vanilla = is_slti
            ? fmt::format("((int32_t){} < (int32_t){}) ? 1u : 0u",
                          reg_name(get_rs(instr)),
                          (int32_t)(int16_t)(instr & 0xFFFFu))
            : fmt::format("((int32_t){} < (int32_t){}) ? 1u : 0u",
                          reg_name(get_rs(instr)), reg_name(get_rt(instr)));
        const auto effective_reg = [](uint32_t site_reg,
                                      uint32_t default_reg) {
            return site_reg == 0xFFFFFFFFu ? default_reg : site_reg;
        };
        return fmt::format(
            "{} = psx_ws_aspect_cone_result(0x{:08X}u, ({}), {}, "
            "(int32_t)(int16_t){}, (int32_t)(int16_t){}, "
            "(int32_t)(int16_t){});"
            "  /* aspect-aware horizontal model participation */{}",
            reg_name(dst), addr, vanilla,
            reg_name(effective_reg(
                site.object_reg, config_.ws_aspect_cone.object_reg)),
            reg_name(effective_reg(
                site.x_reg, config_.ws_aspect_cone.x_reg)),
            reg_name(effective_reg(
                site.z_reg, config_.ws_aspect_cone.z_reg)),
            reg_name(effective_reg(
                site.y_reg, config_.ws_aspect_cone.y_reg)), comment);
    }

    // [[widescreen.cull.sxy]]: one AND of a packed-SXY all-vertices reject
    // fold. Emitted only when every AND word of the fold and the consumer
    // branch word read back exactly from this image (in this instruction's
    // segment); the AND keeps its vanilla value except that the X-sign bit
    // also needs this vertex left of the revealed edge (identity at 4:3).
    // An overlay variant with other words anywhere in the fold is untouched.
    if (opcode == 0x00 && funct == 0x24 && !config_.ws_cull_sxy_sites.empty()) {
        for (const auto& site : config_.ws_cull_sxy_sites) {
            size_t step = site.vertices;
            for (size_t i = 0; i < site.vertices; i++)
                if ((site.fold_addresses[i] & 0x1FFFFFFFu) == (addr & 0x1FFFFFFFu))
                    step = i;
            if (step == site.vertices) continue;
            const uint32_t segment = addr & ~0x1FFFFFFFu;
            uint32_t bad_addr = 0, bad_want = 0, bad_got = 0;
            bool ok = true;
            auto verify = [&](uint32_t site_addr, uint32_t want) {
                if (!ok) return;
                const uint32_t a = segment | (site_addr & 0x1FFFFFFFu);
                uint32_t got = ~want;
                if (a == addr) got = instr;
                else if (const auto w = exe_.read_word(a)) got = *w;
                if (got != want) {
                    ok = false;
                    bad_addr = a; bad_want = want; bad_got = got;
                }
            };
            for (size_t i = 0; i < site.vertices; i++)
                verify(site.fold_addresses[i], site.fold_expected[i]);
            verify(site.consumer_address, site.consumer_expected);
            if (!ok) {
                if (config_.overlay_mode) continue;
                fmt::print(stderr,
                           "ERROR: [[widescreen.cull.sxy]] expected 0x{:08X} at "
                           "0x{:08X}, found 0x{:08X}\n",
                           bad_want, bad_addr, bad_got);
                std::exit(1);
            }
            const uint32_t vertex = site.vertex_regs[step];
            const uint32_t other =
                get_rs(instr) == vertex ? get_rt(instr) : get_rs(instr);
            return fmt::format(
                "{} = psx_ws_cull_sxy_and({}, {});"
                "  /* ws SXY fold (left edge widened) */{}",
                reg_name(get_rd(instr)), reg_name(other), reg_name(vertex),
                comment);
        }
    }

    // Full-word-guarded object/model participation compares. At 4:3 the
    // helper returns the comparison's vanilla value; when widescreen reveals
    // extra world it returns the configured keep verdict. Overlay variants
    // with another instruction at the same VA are deliberately untouched.
    for (const auto& site : config_.ws_cull_keep_sites) {
        if ((site.address & 0x1FFFFFFFu) != (addr & 0x1FFFFFFFu)) continue;
        if (instr != site.expected) {
            if (config_.overlay_mode) continue;
            fmt::print(stderr,
                       "ERROR: cull keep expected 0x{:08X} at 0x{:08X}, found 0x{:08X}\n",
                       site.expected, addr, instr);
            std::exit(1);
        }
        uint32_t dst = 0;
        std::string vanilla;
        if (opcode == 0x0A) { // SLTI
            dst = get_rt(instr);
            vanilla = fmt::format("((int32_t){} < {}) ? 1u : 0u",
                                  reg_name(get_rs(instr)), (int)get_imm16(instr));
        } else if (opcode == 0x0B) { // SLTIU (sign-extended immediate)
            dst = get_rt(instr);
            vanilla = fmt::format("({} < (uint32_t){}) ? 1u : 0u",
                                  reg_name(get_rs(instr)), (int)get_imm16(instr));
        } else if (opcode == 0x00 && funct == 0x2A) { // SLT
            dst = get_rd(instr);
            vanilla = fmt::format("((int32_t){} < (int32_t){}) ? 1u : 0u",
                                  reg_name(get_rs(instr)), reg_name(get_rt(instr)));
        } else if (opcode == 0x00 && funct == 0x2B) { // SLTU
            dst = get_rd(instr);
            vanilla = fmt::format("({} < {}) ? 1u : 0u",
                                  reg_name(get_rs(instr)), reg_name(get_rt(instr)));
        } else {
            fmt::print(stderr,
                       "ERROR: cull keep site 0x{:08X} is not a compare (0x{:08X})\n",
                       addr, instr);
            std::exit(1);
        }
        return fmt::format(
            "{} = psx_ws_cull_keep_result(({}), {}u);"
            "  /* ws maximal object/model participation */{}",
            reg_name(dst), vanilla, site.result, comment);
    }

    for (const auto& site : config_.ws_cull_packed_x_sites) {
        if ((site.address & 0x1FFFFFFFu) != (addr & 0x1FFFFFFFu)) continue;
        if (instr != site.expected) {
            if (config_.overlay_mode) continue;
            fmt::print(stderr, "ERROR: packed_x expected 0x{:08X} at 0x{:08X}, found 0x{:08X}\n",
                       site.expected, addr, instr);
            std::exit(1);
        }
        if (opcode != 0u || funct != 0x2Bu) {
            fmt::print(stderr, "ERROR: packed_x site 0x{:08X} must be SLTU\n", addr);
            std::exit(1);
        }
        return fmt::format(
            "{} = psx_ws_cull_packed_x_value({}, {}, psx_ws_x_margin());"
            "  /* guarded packed screen-X range */{}",
            reg_name(get_rd(instr)), reg_name(get_rs(instr)),
            reg_name(get_rt(instr)), comment);
    }

    // Register-register frustum-edge compares ([[widescreen.cull.scale]]):
    // the configured operand is a +/-half_extent*z bound computed at runtime,
    // so it is scaled by the live reveal instead of rewriting an immediate.
    // psx_ws_cull_scale is identity at 4:3. Overlay variants with another
    // instruction at the same VA are left untouched.
    for (const auto& site : config_.ws_cull_scale_sites) {
        if ((site.address & 0x1FFFFFFFu) != (addr & 0x1FFFFFFFu)) continue;
        if (instr != site.expected) {
            if (config_.overlay_mode) continue;
            fmt::print(stderr,
                       "ERROR: cull scale expected 0x{:08X} at 0x{:08X}, found 0x{:08X}\n",
                       site.expected, addr, instr);
            std::exit(1);
        }
        const uint32_t rs = get_rs(instr), rt = get_rt(instr), rd = get_rd(instr);
        const std::string a = site.operand == 0
            ? fmt::format("(uint32_t)psx_ws_cull_scale((int32_t){}, {})",
                          reg_name(rs), site.half_extent)
            : std::string(reg_name(rs));
        const std::string b = site.operand == 1
            ? fmt::format("(uint32_t)psx_ws_cull_scale((int32_t){}, {})",
                          reg_name(rt), site.half_extent)
            : std::string(reg_name(rt));
        if (funct == 0x2A)
            return fmt::format("{} = ((int32_t){} < (int32_t){}) ? 1u : 0u;"
                               "  /* ws cull scale (bound x (half+margin)/half) */{}",
                               reg_name(rd), a, b, comment);
        return fmt::format("{} = ({} < {}) ? 1u : 0u;"
                           "  /* ws cull scale (bound x (half+margin)/half) */{}",
                           reg_name(rd), a, b, comment);
    }

    // Widescreen automatic far-backdrop column PRELOAD ([widescreen.cull]
    // auto_backdrop). At a detected window's START/END finalize, route the value
    // through psx_ws_backdrop_value(orig, is_end): identity at 4:3, but in
    // native-wide it forces START->0 / END->0x100, so the generator's own low/
    // high clamps preload the whole finite tile row (filling the revealed 16:9
    // margin). ws_backdrop_sites_ is populated per function by
    // detect_backdrop_windows() only when config_.ws_auto_backdrop_preload is
    // set — inert and byte-identical when the feature is off. The instruction
    // shape is verified; a mismatch is a loud build error (detector/codegen drift).
    if (!ws_backdrop_sites_.empty()) {
        auto bd = ws_backdrop_sites_.find(addr);
        if (bd != ws_backdrop_sites_.end()) {
            int is_end = (bd->second.first == WS_BD_END) ? 1 : 0;
            int wcols  = bd->second.second;
            const char* tag = is_end ? "END" : "START";
            if (opcode == 0x00 && (funct == 0x21 || funct == 0x25)) {  // addu/or (move)
                uint32_t rd = get_rd(instr), rs = get_rs(instr), rt = get_rt(instr);
                uint32_t src = (rt == 0) ? rs : rt;
                return fmt::format("{} = psx_ws_backdrop_value({}, {}, {});"
                                   "  /* ws backdrop preload {} */{}",
                                   reg_name(rd), reg_name(src), is_end, wcols, tag, comment);
            }
            if (opcode == 0x09 || opcode == 0x08) {  // addiu / addi
                uint32_t rs = get_rs(instr), rt = get_rt(instr);
                int16_t imm = get_imm16(instr);
                std::string orig = (rs == 0)
                    ? fmt::format("(uint32_t){}", (int)imm)
                    : fmt::format("(uint32_t)({} + {})", reg_name(rs), (int)imm);
                return fmt::format("{} = psx_ws_backdrop_value({}, {}, {});"
                                   "  /* ws backdrop preload {} */{}",
                                   reg_name(rt), orig, is_end, wcols, tag, comment);
            }
            fmt::print(stderr, "ERROR: [widescreen.cull] auto_backdrop site 0x{:08X} "
                       "is not addu/or/addiu (opcode 0x{:02X} funct 0x{:02X})\n",
                       addr, opcode, funct);
            std::exit(1);
        }
    }

    // Widescreen cull-margin widening ([widescreen.cull] sites). Emit the
    // window immediate with a runtime margin term psx_ws_x_margin() — 0 at
    // 4:3/boot/menu/FMV, ~half-the-extra-width when stretching — so the world-
    // space draw cull tracks the aspect and one build serves both. Each site's
    // instruction type is verified; a mismatch is a loud build error in main-EXE
    // mode (a bad address would silently mis-emit otherwise). In OVERLAY mode the
    // same address holds different code across scene variants, so a mismatch is
    // expected — apply the transform only where the bytes match, else fall
    // through to the vanilla translation (see CodeGenConfig::overlay_mode).
    if (config_.ws_cull_bias_sites.count(addr) ||
        config_.ws_cull_bias_lower_sites.count(addr)) {
        if (opcode == 0x08 || opcode == 0x09) {  // addi / addiu
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            int16_t imm = get_imm16(instr);
            const std::string margin =
                config_.ws_cull_activation_guard_pixels > 0
                    ? fmt::format(
                          "(psx_ws_x_margin() > 0 ? psx_ws_x_margin() + {} : 0)",
                          config_.ws_cull_activation_guard_pixels)
                    : "psx_ws_x_margin()";
            std::string code = fmt::format("{} = {} + ((int32_t){} {} {});",
                               reg_name(rt), reg_name(rs), imm,
                               config_.ws_cull_bias_lower_sites.count(addr) ? "-" : "+", margin);
            // Preserve the ordinary ALU shadow update, including source capture
            // before an in-place add. Margin zero must also be a PGXP identity.
            if (!precision_operation_body_) PSXRecomp::append_pgxp_hooks(instr, code, memory_addr);
            return config_.indent + code + comment;
        } else if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.cull] bias site 0x{:08X} is not "
                       "addi/addiu (opcode 0x{:02X})\n", addr, opcode);
            std::exit(1);
        }
        // overlay variant: addr is different code here — fall through to vanilla.
    }
    if (config_.ws_cull_vxrange_sites.count(addr)) {
        if (opcode == 0x0B) {  // sltiu
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            uint16_t imm = get_imm16_u(instr);
            return fmt::format("{} = psx_ws_cull_vxrange({}, {});"
                               "  /* ws cull masked-u16 X window */{}",
                               reg_name(rt), reg_name(rs), (unsigned)imm, comment);
        } else if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.cull] vxrange site 0x{:08X} is not "
                       "sltiu (opcode 0x{:02X})\n", addr, opcode);
            std::exit(1);
        }
        // Overlay variant at the same address: leave nonmatching code unchanged.
    }
    if (config_.ws_cull_depth_sites.count(addr)) {
        if (opcode == 0x0A) {  // slti
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            int16_t imm = get_imm16(instr);
            return fmt::format("{} = ((int32_t){} < psx_ws_depth_bound({})) ? 1 : 0;"
                               "  /* ws cull depth */{}",
                               reg_name(rt), reg_name(rs), (int)imm, comment);
        }
        if (opcode == 0x0B) {  // sltiu: MIPS sign-extends its immediate
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            int16_t imm = get_imm16(instr);
            return fmt::format("{} = ((uint32_t){} < (uint32_t)psx_ws_depth_bound({})) ? 1 : 0;"
                               "  /* ws cull depth unsigned */{}",
                               reg_name(rt), reg_name(rs), (int)imm, comment);
        }
        if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.cull] depth site 0x{:08X} is not "
                       "slti/sltiu (opcode 0x{:02X})\n", addr, opcode);
            std::exit(1);
        }
        // Overlay variant at the same address: leave nonmatching code unchanged.
    }
    // Exact LW sites that build each unsplit camera's horizontal frustum.
    if (config_.netplay_local_viewport_width_sites.count(addr)) {
        if (opcode == 0x23) {  // lw
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            int16_t offset = get_imm16(instr);
            std::string laddr = !memory_addr.empty() ? memory_addr : (offset == 0)
                ? reg_name(rs)
                : fmt::format("{} + {}", reg_name(rs), (int)offset);
            uint32_t mask = 1u << rs;
            return fmt::format("{} = (uint32_t)psx_ws_local_viewport_width((int32_t)psx_cyc_load_word(cpu, {}, {}, 0x{:X}u));"
                               "  /* unsplit camera frustum width */{}",
                               reg_name(rt), laddr, rt, mask, comment);
        }
        if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [netplay] local_viewport_width site 0x{:08X} is not "
                       "lw (opcode 0x{:02X})\n", addr, opcode);
            std::exit(1);
        }
        // Overlay variant at the same address: leave nonmatching code unchanged.
    }

    // Side frustum-plane normal-X load: `lw rt,off(rs)` reads the nx of a
    // plane sign-tested per corner (dot = nx*px + nz*pz). The helper scales
    // nx by the inverse aspect factor (4*den)/(3*num) while revealed, which
    // widens the cone by exactly atan((3*num)/(4*den)*tan(theta)); identity
    // at 4:3.
    if (config_.ws_cull_plane_nx_sites.count(addr)) {
        if (opcode == 0x23) {  // lw
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            int16_t offset = get_imm16(instr);
            std::string laddr = !memory_addr.empty() ? memory_addr : (offset == 0)
                ? reg_name(rs)
                : fmt::format("{} + {}", reg_name(rs), (int)offset);
            uint32_t mask = 1u << rs;
            return fmt::format("{} = (uint32_t)psx_ws_plane_nx((int32_t)psx_cyc_load_word(cpu, {}, {}, 0x{:X}u));"
                               "  /* ws cull plane nx load */{}",
                               reg_name(rt), laddr, rt, mask, comment);
        }
        if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.cull] plane_nx site 0x{:08X} is not "
                       "lw (opcode 0x{:02X})\n", addr, opcode);
            std::exit(1);
        }
        // Overlay variant at the same address: leave nonmatching code unchanged.
    }

    // A listed bltz/bgez/branch-keep site that reaches the straight-line
    // translator is not a block-ending branch (those go through
    // generate_branch_condition).
    check_explicit_branch_site(addr, instr);
    // [widescreen.cull] sxy_read_sites must hold `mfc2` (the COP2 emitter
    // widens it and checks rd/rt). Overlays may hold other code there.
    if (config_.ws_cull_sxy_read_sites.count(addr) && !config_.overlay_mode &&
        !((instr >> 26) == 0x12u && ((instr >> 21) & 31u) == 0u)) {
        fmt::print(stderr, "ERROR: [widescreen.cull] sxy_read site 0x{:08X} "
                   "is not mfc2 (0x{:08X})\n", addr, instr);
        std::exit(1);
    }
    // Screen-X clip-bound load ([widescreen.cull] clip_edge_x_load_sites):
    // lh/lhu/lw of a clip rectangle edge the renderer compares vertices
    // against. The loaded value (extended as the opcode does) goes through
    // psx_ws_clip_edge_x: 0 -> -margin, W -> W+margin while revealed, any
    // other bound unchanged. Identity at 4:3.
    if (config_.ws_cull_clip_edge_x_load_sites.count(addr)) {
        if ((opcode == 0x21 || opcode == 0x25 || opcode == 0x23) &&
            get_rt(instr) != 0) {
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            int16_t offset = get_imm16(instr);
            std::string laddr = !memory_addr.empty() ? memory_addr : (offset == 0)
                ? reg_name(rs)
                : fmt::format("{} + {}", reg_name(rs), (int)offset);
            uint32_t mask = 1u << rs;
            std::string load;
            if (opcode == 0x21)
                load = fmt::format("(uint32_t)(int32_t)(int16_t)psx_cyc_load_half(cpu, {}, {}, 0x{:X}u)",
                                   laddr, rt, mask);
            else if (opcode == 0x25)
                load = fmt::format("(uint32_t)psx_cyc_load_half(cpu, {}, {}, 0x{:X}u)",
                                   laddr, rt, mask);
            else
                load = fmt::format("psx_cyc_load_word(cpu, {}, {}, 0x{:X}u)",
                                   laddr, rt, mask);
            return fmt::format("{} = psx_ws_clip_edge_x({}, {}u);"
                               "  /* ws cull clip edge x load */{}",
                               reg_name(rt), load,
                               config_.ws_cull_clip_edge_width, comment);
        }
        if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.cull] clip_edge_x_load site 0x{:08X} "
                       "is not lh/lhu/lw to a nonzero register (0x{:08X})\n",
                       addr, instr);
            std::exit(1);
        }
        // Overlay variant at the same address: leave nonmatching code unchanged.
    }

    // Per-primitive X-reject bound load: `lw rt,off(rs)` reads the bound a
    // masked-u16 screen X is sltu-compared against. While the margins are
    // revealed the helper yields INT32_MAX (reject disabled; the wide-surface
    // scissor clips the overflow); identity at 4:3.
    if (config_.ws_cull_xclip_load_sites.count(addr)) {
        if (opcode == 0x23) {  // lw
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            int16_t offset = get_imm16(instr);
            std::string laddr = !memory_addr.empty() ? memory_addr : (offset == 0)
                ? reg_name(rs)
                : fmt::format("{} + {}", reg_name(rs), (int)offset);
            uint32_t mask = 1u << rs;
            return fmt::format("{} = psx_ws_xclip_bound(psx_cyc_load_word(cpu, {}, {}, 0x{:X}u));"
                               "  /* ws cull xclip bound load */{}",
                               reg_name(rt), laddr, rt, mask, comment);
        }
        if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.cull] xclip_load site 0x{:08X} is not "
                       "lw (opcode 0x{:02X})\n", addr, opcode);
            std::exit(1);
        }
        // Overlay variant at the same address: leave nonmatching code unchanged.
    }
    if (config_.ws_cull_range_sites.count(addr)) {
        if (opcode == 0x0B) {  // sltiu
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            int16_t imm = get_imm16(instr);
            const std::string margin =
                config_.ws_cull_activation_guard_pixels > 0
                    ? fmt::format(
                          "(psx_ws_x_margin() > 0 ? psx_ws_x_margin() + {} : 0)",
                          config_.ws_cull_activation_guard_pixels)
                    : "psx_ws_x_margin()";
            return fmt::format(
                "{} = ({} < (uint32_t)((int32_t){} + 2*{})) ? 1 : 0;{}",
                reg_name(rt), reg_name(rs), imm, margin, comment);
        } else if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.cull] range site 0x{:08X} is not "
                       "sltiu (opcode 0x{:02X})\n", addr, opcode);
            std::exit(1);
        }
        // overlay variant: addr is different code here — fall through to vanilla.
    }
    if (config_.ws_cull_a1_sites.count(addr)) {
        if (instr == 0x00000000u) {  // must be a nop we can safely repurpose
            // a1 = $5: widen the caller-supplied margin (param-margin classifiers).
            return fmt::format("cpu->gpr[5] = cpu->gpr[5] + psx_ws_x_margin();"
                               "  /* ws cull a1 bias */{}", comment);
        } else if (opcode == 0x00 && get_funct(instr) == 0x21) {
            // move rD,a1 (addu rD,a1,zero or addu rD,zero,a1): some Capcom
            // classifiers copy the caller-supplied horizontal margin
            // immediately, leaving no delay-slot nop to repurpose. Widen the
            // copied value; a1 itself and the vertical margin stay unchanged.
            uint32_t rs = get_rs(instr), rt = get_rt(instr), rd = get_rd(instr);
            if ((rs == 5 && rt == 0) || (rs == 0 && rt == 5))
                return fmt::format("{} = cpu->gpr[5] + psx_ws_x_margin();"
                                   "  /* ws cull copied a1 bias */{}",
                                   reg_name(rd), comment);
            if (!config_.overlay_mode) {
                fmt::print(stderr, "ERROR: [widescreen.cull] a1 site 0x{:08X} "
                           "is addu but not move rD,a1 (0x{:08X})\n", addr, instr);
                std::exit(1);
            }
        } else if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.cull] a1 site 0x{:08X} is not a "
                       "nop or move rD,a1 (0x{:08X})\n", addr, instr);
            std::exit(1);
        }
        // overlay variant: addr is different code here — fall through to vanilla.
    }
    if (config_.ws_cull_screen_x_sites.count(addr)) {
        if (opcode == 0x0B) {  // sltiu rt,rs,imm
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            uint16_t imm = get_imm16_u(instr);
            return fmt::format("{} = psx_ws_cull_sltiu({}, {});"
                               " /* ws explicit screen-x cull */{}",
                               reg_name(rt), reg_name(rs), imm, comment);
        } else if (opcode == 0x00 && (instr & 0x3Fu) == 0x2Bu && get_rd(instr) != 0) {
            // sltu rd,SX,W: the width held in a register (often a loaded
            // clip bound); SX is a 16-bit screen X. Accept the left band too.
            return fmt::format("{} = psx_ws_cull_sltu_band({}, {});"
                               " /* ws explicit screen-x band */{}",
                               reg_name(get_rd(instr)), reg_name(get_rs(instr)),
                               reg_name(get_rt(instr)), comment);
        } else if (opcode == 0x0F && get_rt(instr) != 0) {
            // lui rt,W: a screen edge kept in the high half of a register
            // (compared with `SX << 16`). Move it out by the live margin.
            uint32_t rt = get_rt(instr);
            uint16_t imm = get_imm16_u(instr);
            return fmt::format("{} = psx_ws_cull_lui_hi(0x{:04X}u);"
                               " /* ws explicit screen-x edge (high half) */{}",
                               reg_name(rt), imm, comment);
        } else if (opcode == 0x0A && get_imm16_u(instr) == 0 && get_rt(instr) != 0) {
            // slti rt,x,0 on `SX << 16`: the bltz sign test as a flag. Set
            // only while SX < -margin, exactly like the bltz form.
            return fmt::format("{} = (uint32_t)psx_ws_cull_bltz_hi({});"
                               " /* ws explicit screen-x left edge (high half) */{}",
                               reg_name(get_rt(instr)), reg_name(get_rs(instr)),
                               comment);
        } else if (!config_.overlay_mode &&
                   !FunctionAnalyzer::is_branch_or_jump(instr)) {
            fmt::print(stderr, "ERROR: [widescreen.cull] screen_x site 0x{:08X} "
                       "is not sltiu, sltu, lui, slti rt,rs,0, bltz or bgez (0x{:08X})\n",
                       addr, instr);
            std::exit(1);
        }
        // A branch at a listed address is decided in generate_branch_condition:
        // `bltz` and `bgez` are widened there and any other branch stays
        // vanilla. Otherwise this is an overlay variant: the configured PC
        // holds different code, which stays vanilla.
    }
    // Widescreen automatic horizontal-FOV cull widening ([widescreen.cull]
    // auto_screen_x). ws_auto_cull_func_ is set when this function carries the
    // GTE screen-extent reject signature, so a per-vertex width compare here is
    // `sltiu rt, SX, 0x140` (or inclusive 0x141). Emit it widened by
    // +2*psx_ws_x_margin() (0 at 4:3 ⇒ byte-identical; = the wide-surface extra
    // when 16:9), so geometry out to the wide frame edge is submitted rather
    // than culled at the 320 boundary. Same shape as an explicit range_site but
    // applied by signature — no per-address list. (Reached only when the addr is
    // not already an explicit cull site, which returns above.)
    if (ws_auto_cull_func_ && (opcode == 0x0B || opcode == 0x0A)) {  // sltiu / slti
        uint16_t uimm = get_imm16_u(instr);
        if (psx_ws_cull_imm_in(uimm, config_.ws_cull_w_imms.data(),
                               (int)config_.ws_cull_w_imms.size())) {
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            if (opcode == 0x0B) {
                // Route through the shared runtime helper psx_ws_cull_sltiu so the
                // gcc emit and the interpreter both widen identically.
                // It sign-extends SX and shifts by +margin (wide window
                // -margin <= SX < imm+margin, both edges); at margin=0 it reduces
                // bit-for-bit to the vanilla `SX <u imm` verdict (4:3 byte-identical).
                return fmt::format("{} = psx_ws_cull_sltiu({}, {});"
                                   "  /* ws auto screen-x cull (both edges) */{}",
                                   reg_name(rt), reg_name(rs), (int)uimm, comment);
            }
            // Signed min/max funnel: `slti v, minSX, W` is the RIGHT edge only
            // (the paired left edge is the classified bltz — see
            // generate_branch_condition); widen by +margin.
            return fmt::format("{} = psx_ws_cull_slti({}, {});"
                               "  /* ws auto screen-x cull (right edge) */{}",
                               reg_name(rt), reg_name(rs), (int)uimm, comment);
        }
    }
    // Explicit signed lower-bound widen (`slti rt, sx, -W`). Unlike the
    // min/max right-edge helper below, this moves the immediate left by one
    // live reveal margin. The helper sign-extends the 16-bit immediate.
    if (config_.ws_cull_slti_lower_sites.count(addr)) {
        if (opcode == 0x0A) {  // slti
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            uint16_t uimm = get_imm16_u(instr);
            return fmt::format("{} = psx_ws_cull_slti_lower({}, {});"
                               "  /* ws cull slti lower site */{}",
                               reg_name(rt), reg_name(rs), (int)uimm, comment);
        } else if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.cull] slti_lower site "
                       "0x{:08X} is not slti (opcode 0x{:02X})\n",
                       addr, opcode);
            std::exit(1);
        }
    }
    // Explicit signed right-edge widen site ([widescreen.cull] slti_sites) for
    // funnel functions the auto-detector cannot qualify (X-only, no H compare).
    if (config_.ws_cull_slti_sites.count(addr)) {
        if (opcode == 0x0A) {  // slti
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            uint16_t uimm = get_imm16_u(instr);
            return fmt::format("{} = psx_ws_cull_slti({}, {});"
                               "  /* ws cull slti site (right edge) */{}",
                               reg_name(rt), reg_name(rs), (int)uimm, comment);
        } else if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.cull] slti site 0x{:08X} is not "
                       "slti (opcode 0x{:02X})\n", addr, opcode);
            std::exit(1);
        }
        // overlay variant: addr is different code here — fall through to vanilla.
    }
    // Explicit horizontal low-edge widen for negate-form classifiers:
    // `subu rd, zero, rt` computes -bound; subtracting the horizontal margin
    // moves that bound left. Identity at 4:3.
    if (config_.ws_cull_negsub_sites.count(addr)) {
        if (opcode == 0x00 && funct == 0x23 && get_rs(instr) == 0) {
            uint32_t rt = get_rt(instr), rd = get_rd(instr);
            return fmt::format("{} = 0u - {} - (uint32_t)psx_ws_x_margin();"
                               "  /* ws cull negsub */{}",
                               reg_name(rd), reg_name(rt), comment);
        } else if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.cull] negsub site 0x{:08X} is not "
                       "subu rD,zero,rT (0x{:08X})\n", addr, instr);
            std::exit(1);
        }
        // Overlay variant at the same address: leave nonmatching code unchanged.
    }
    // Widescreen backdrop screenX squash ([widescreen.backdrop] x_sites). The
    // site is the `sh rt,off(base)` storing a parallax 2D backdrop layer's
    // final screen-X; squash the stored value around the screen centre so the
    // un-GTE'd backdrop tracks the 16:9 FOV (psx_ws_backdrop_x is identity at
    // 4:3). Instruction type is verified; a mismatch is a loud build error.
    if (config_.ws_backdrop_x_sites.count(addr)) {
        if (opcode == 0x29) {  // sh
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            int16_t offset = get_imm16(instr);
            std::string store_pc = fmt::format("g_debug_last_store_pc = 0x{:08X}u; ", runtime_pc(addr));
            if (!memory_addr.empty())
                return store_pc + fmt::format("psx_store_cycle_barrier(); PSX_STORE_HALF(cpu, {}, (uint16_t)psx_ws_backdrop_x((int16_t){}));{}",
                                   memory_addr, reg_name(rt), comment);
            if (offset == 0)
                return store_pc + fmt::format("psx_store_cycle_barrier(); PSX_STORE_HALF(cpu, {}, (uint16_t)psx_ws_backdrop_x((int16_t){}));{}",
                                   reg_name(rs), reg_name(rt), comment);
            return store_pc + fmt::format("psx_store_cycle_barrier(); PSX_STORE_HALF(cpu, {} + {}, (uint16_t)psx_ws_backdrop_x((int16_t){}));{}",
                               reg_name(rs), offset, reg_name(rt), comment);
        } else if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.backdrop] x site 0x{:08X} is not "
                       "sh (opcode 0x{:02X})\n", addr, opcode);
            std::exit(1);
        }
        // overlay variant: addr is different code here — fall through to vanilla.
    }

    // Widescreen pure-2D background tile-loop widen ([widescreen.bg2d]). The
    // per-layer BG renderer draws `count` 16px tile columns from a start column /
    // start screen-x derived from the camera scroll. Rewrite those three values
    // (via the gpu.c psx_ws_bg2d_* helpers — identity at 4:3 / 512 hi-res) so
    // the loop draws the 16:9 reveal columns on both sides. Each site's opcode is
    // verified; a mismatch is a loud build error (main-EXE addresses).
    if (config_.ws_bg2d_count_site && addr == config_.ws_bg2d_count_site) {
        if (opcode == 0x09 || opcode == 0x0D) {  // addiu / ori  (li rt,imm)
            uint32_t rt = get_rt(instr);
            uint16_t imm = get_imm16_u(instr);
            return fmt::format("{} = (uint32_t)psx_ws_bg2d_cols({});{}",
                               reg_name(rt), (int)imm, comment);
        } else if (opcode == 0x0A || opcode == 0x0B) {  // slti/sltiu rt,rs,imm (loop bound compare)
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            uint16_t imm = get_imm16_u(instr);
            if (opcode == 0x0A)  // signed variant
                return fmt::format("{} = ((int32_t){} < psx_ws_bg2d_cols({})) ? 1u : 0u;{}",
                                   reg_name(rt), reg_name(rs), (int)imm, comment);
            return fmt::format("{} = ({} < (uint32_t)psx_ws_bg2d_cols({})) ? 1u : 0u;{}",
                               reg_name(rt), reg_name(rs), (int)imm, comment);
        } else if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.bg2d] count_site 0x{:08X} is not "
                       "addiu/ori/slti/sltiu (opcode 0x{:02X})\n", addr, opcode);
            std::exit(1);
        }
    }
    if (config_.ws_bg2d_startcol_site && addr == config_.ws_bg2d_startcol_site) {
        if (opcode == 0x0C) {  // andi rt,rs,imm  (start tile-column mask)
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            uint16_t imm = get_imm16_u(instr);
            return fmt::format("{} = (uint32_t)psx_ws_bg2d_startcol((int)({} & 0x{:X}u), 0x{:X}u);{}",
                               reg_name(rt), reg_name(rs), imm, imm, comment);
        } else if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.bg2d] startcol_site 0x{:08X} is not "
                       "andi (opcode 0x{:02X})\n", addr, opcode);
            std::exit(1);
        }
    }
    if (config_.ws_bg2d_startx_site && addr == config_.ws_bg2d_startx_site) {
        if (opcode == 0x00 && (instr & 0x3F) == 0x03) {  // sra rd,rt,sa  (start screen-x)
            uint32_t rt = get_rt(instr), rd = get_rd(instr), sh = get_shamt(instr);
            return fmt::format("{} = (uint32_t)psx_ws_bg2d_startx((int32_t){} >> {});{}",
                               reg_name(rd), reg_name(rt), sh, comment);
        } else if (opcode == 0x00 &&
                   (instr & 0x3F) == 0x23 && get_rs(instr) == 0) {
            // subu rd,zero,rt (MMX4's start screen-x = -(scrollX & 15))
            uint32_t rt = get_rt(instr), rd = get_rd(instr);
            return fmt::format("{} = (uint32_t)psx_ws_bg2d_startx(-(int32_t){});{}",
                               reg_name(rd), reg_name(rt), comment);
        } else if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.bg2d] startx_site 0x{:08X} is not "
                       "sra or subu-zero (instr 0x{:08X})\n", addr, instr);
            std::exit(1);
        }
    }
    // Tile-ring streamer leading-edge widen: two addiu computing the left
    // (scrollX-16) and right (scrollX+16) stream world-X; push them out by
    // LEFT*16 so the ring is populated across the widened column window.
    if (config_.ws_bg2d_stream_left_site && addr == config_.ws_bg2d_stream_left_site) {
        if (opcode == 0x08 || opcode == 0x09) {  // addi / addiu
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            int16_t imm = get_imm16(instr);
            return fmt::format("{} = (uint32_t)psx_ws_bg2d_stream_left((int32_t){} + ({}));{}",
                               reg_name(rt), reg_name(rs), imm, comment);
        } else if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.bg2d] stream_left_site 0x{:08X} is not "
                       "addi/addiu (opcode 0x{:02X})\n", addr, opcode);
            std::exit(1);
        }
    }
    if (config_.ws_bg2d_stream_right_site && addr == config_.ws_bg2d_stream_right_site) {
        if (opcode == 0x08 || opcode == 0x09) {  // addi / addiu
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            int16_t imm = get_imm16(instr);
            return fmt::format("{} = (uint32_t)psx_ws_bg2d_stream_right((int32_t){} + ({}));{}",
                               reg_name(rt), reg_name(rs), imm, comment);
        } else if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.bg2d] stream_right_site 0x{:08X} is not "
                       "addi/addiu (opcode 0x{:02X})\n", addr, opcode);
            std::exit(1);
        }
    }
    // BG packet-buffer RELOCATION (cure for the 1024-slot/1000-cap overflow that the
    // widen causes in dense stages). bufbase_site = the driver addu computing the buffer
    // address (base + bufidx*0x4000); cap_site = the renderer's per-frame tile-cap slti.
    // Helpers relocate to a larger free buffer + raise the cap when the widen is active,
    // identity otherwise (4:3 / other games byte-identical).
    if (config_.ws_bg2d_bufbase_site && addr == config_.ws_bg2d_bufbase_site) {
        if (opcode == 0x00 && (instr & 0x3F) == 0x21) {  // addu rd,rs,rt  (BG buffer address)
            uint32_t rs = get_rs(instr), rt = get_rt(instr), rd = get_rd(instr);
            return fmt::format("{} = (uint32_t)psx_ws_mmx6_bg_bufbase((int)({} + {}));{}",
                               reg_name(rd), reg_name(rs), reg_name(rt), comment);
        } else if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.bg2d] bufbase_site 0x{:08X} is not "
                       "addu (instr 0x{:08X})\n", addr, instr);
            std::exit(1);
        }
    }
    if (config_.ws_bg2d_cap_site && addr == config_.ws_bg2d_cap_site) {
        if (opcode == 0x0A) {  // slti rt,rs,imm  (BG per-frame tile cap compare)
            uint32_t rs = get_rs(instr), rt = get_rt(instr);
            return fmt::format("{} = (uint32_t)psx_ws_bg2d_undercap((int32_t){}, {});{}",
                               reg_name(rt), reg_name(rs), (int16_t)(instr & 0xFFFFu), comment);
        } else if (!config_.overlay_mode) {
            fmt::print(stderr, "ERROR: [widescreen.bg2d] cap_site 0x{:08X} is not "
                       "slti (opcode 0x{:02X})\n", addr, opcode);
            std::exit(1);
        }
    }

    // Persistent game-option init store ([persist_options] in game_options.toml).
    // The site is the boot-init sb/sh that writes a config global's DEFAULT value
    // (Tomba MESSAGE / SOUND / VIBRATION / ADJUST SCREEN). Route the stored value
    // through psx_game_option_store(addr, val): it returns a value persisted from a
    // prior session for that address, else `val` unchanged — so the saved setting
    // overrides the default exactly once, at initialization, and a fresh install
    // (no saved file) is byte-identical. The in-OPTION write is a different
    // instruction (option overlay), untouched, so the player can still change it.
    // Verified sb/sh; a mismatch is a loud build error.
    if (config_.persist_init_store_sites.count(addr)) {
        uint32_t rs = get_rs(instr), rt = get_rt(instr);
        int16_t offset = get_imm16(instr);
        std::string aexpr = !memory_addr.empty() ? memory_addr : (offset != 0)
            ? fmt::format("({} + {})", reg_name(rs), offset)
            : std::string(reg_name(rs));
        std::string store_pc = fmt::format("g_debug_last_store_pc = 0x{:08X}u; ", runtime_pc(addr));
        if (opcode == 0x28)  // sb
            return store_pc + fmt::format("psx_store_cycle_barrier(); PSX_STORE_BYTE(cpu, {0}, (uint8_t)psx_game_option_store({0}, (int){1}));{2}",
                               aexpr, reg_name(rt), comment);
        if (opcode == 0x29)  // sh
            return store_pc + fmt::format("psx_store_cycle_barrier(); PSX_STORE_HALF(cpu, {0}, (uint16_t)psx_game_option_store({0}, (int){1}));{2}",
                               aexpr, reg_name(rt), comment);
        fmt::print(stderr, "ERROR: [persist_options] init site 0x{:08X} is not sb/sh "
                   "(opcode 0x{:02X})\n", addr, opcode);
        std::exit(1);
    }

    // SPECIAL opcode (0x00)
    if (opcode == 0x00) {
        switch (funct) {
            case 0x00: code = translate_sll(instr); break;     // sll
            case 0x02: code = translate_srl(instr); break;     // srl
            case 0x03: code = translate_sra(instr); break;     // sra
            case 0x04: code = translate_sllv(instr); break;    // sllv
            case 0x06: code = translate_srlv(instr); break;    // srlv
            case 0x07: code = translate_srav(instr); break;    // srav
            case 0x08: code = "return;  /* jr $ra */"; break;  // jr (assume return)
            case 0x09:                                          // jalr
                {
                    uint32_t rs = get_rs(instr);
                    uint32_t rd = get_rd(instr);
                    // Reached for a jalr in a branch delay slot. The link is
                    // a guest PC (§5.2); the _jt_ temporary is named by the
                    // compile address.
                    code = fmt::format("{{ uint32_t _jt_{0:08X} = {1};  {2} = 0x{3:08X};  "
                                       "cpu->pc = _jt_{0:08X}; }}  /* jalr */",
                                       addr, reg_name(rs), reg_name(rd), runtime_pc(addr + 8));
                }
                break;
            case 0x0C:                                          // syscall
                {
                    uint32_t syscall_code = (instr >> 6) & 0xFFFFF;
                    code = fmt::format("psx_syscall(cpu, {});  /* syscall {} */", syscall_code, syscall_code);
                }
                break;
            case 0x0D:                                          // break
                {
                    uint32_t break_code = (instr >> 6) & 0xFFFFF;
                    // Counted and logged. A program that installed its own
                    // exception vector gets the exception: this body leaves
                    // for the vector and is entered again at EPC+4, a block
                    // leader (control_flow.cpp). Without one, and in a delay
                    // slot, execution goes on (traps.c).
                    const bool resumable =
                        cps_enabled_ && ControlFlowAnalyzer::is_resumable_break(exe_, addr, instr);
                    const std::string args = fmt::format("(cpu, 0x{:05X}u, 0x{:08X}u)",
                                                         break_code, runtime_pc(addr));
                    code = (resumable ? "if (psx_break_compiled" + args + ") return;"
                                      : "psx_break_static" + args + ";") +
                           fmt::format("  /* break {} */", break_code);
                }
                break;
            case 0x10: code = translate_mfhi(instr); break;    // mfhi
            case 0x11: code = translate_mthi(instr); break;    // mthi
            case 0x12: code = translate_mflo(instr); break;    // mflo
            case 0x13: code = translate_mtlo(instr); break;    // mtlo
            case 0x18: code = translate_mult(instr); break;    // mult
            case 0x19: code = translate_multu(instr); break;   // multu
            case 0x1A: code = translate_div(instr); break;     // div
            case 0x1B: code = translate_divu(instr); break;    // divu
            case 0x20: code = translate_add(instr); break;     // add
            case 0x21: code = translate_addu(instr); break;    // addu
            case 0x22: code = translate_sub(instr); break;     // sub
            case 0x23: code = translate_subu(instr); break;    // subu
            case 0x24: code = translate_and(instr); break;     // and
            case 0x25: code = translate_or(instr); break;      // or
            case 0x26: code = translate_xor(instr); break;     // xor
            case 0x27: code = translate_nor(instr); break;     // nor
            case 0x2A: code = translate_slt(instr); break;     // slt
            case 0x2B: code = translate_sltu(instr); break;    // sltu
            default:
                code = fmt::format("/* undefined SPECIAL funct=0x{:02X}: R3000A-compatible no-op */", funct);
        }
    }
    // Immediate and load/store instructions
    else {
        switch (opcode) {
            case 0x08: code = translate_addiu(instr); break;  // addi (same as addiu)
            case 0x09: code = translate_addiu(instr); break;  // addiu
            case 0x0A: code = translate_slti(instr); break;   // slti
            case 0x0B: code = translate_sltiu(instr); break;  // sltiu
            case 0x0C: code = translate_andi(instr); break;   // andi
            case 0x0D: code = translate_ori(instr); break;    // ori
            case 0x0E: code = translate_xori(instr); break;   // xori
            case 0x0F: code = translate_lui(instr); break;    // lui
            case 0x10:                                         // COP0
                {
                    uint32_t cop_op = (instr >> 21) & 0x1F;
                    uint32_t rt = get_rt(instr);
                    uint32_t rd = get_rd(instr);
                    if (cop_op == 0x00) { // MFC0 - move from COP0
                        // MFC0 is a delayed load (Beetle: LDAbsorb=0, LDWhich=rt) — no
                        // give-back cycles, but it sets ReadFudge=rt so a load in the next
                        // slot gets no fudge. §1+DO_LDS ran in the block's psx_cyc_step.
                        code = rt == 0 ? fmt::format("(void)cpu->cop0[{}];", rd)
                                       : fmt::format("{} = cpu->cop0[{}];", reg_name(rt), rd);
                        code += fmt::format(
                            "\n#ifdef PSX_ENABLE_BLOCK_CYCLES\n    cpu->ld_absorb = 0u; cpu->ld_which_t = {}u;\n#endif"
                            "  /* mfc0 (delayed load) */",
                            rt);
                    } else if (cop_op == 0x04) { // MTC0 - move to COP0
                        code = fmt::format("cpu->cop0[{}] = {};  /* mtc0 */", rd, reg_name(rt));
                    } else if (cop_op == 0x10 && (instr & 0x3F) == 0x10) { // RFE
                        // Restore interrupt enable bits: shift bits 5:2 → 3:0.
                        // Fix B: arm the host exception-return escape if this RFE runs
                        // inside the synchronous exception handler (see psx_runtime.h).
                        code = "{ uint32_t sr = cpu->cop0[12]; "
                               "cpu->cop0[12] = (sr & 0xFFFFFFF0u) | ((sr >> 2) & 0x0Fu); } "
                               "psx_rfe_mark_escape();  /* rfe */";
                    } else {
                        code = fmt::format("/* cop0: 0x{:08X} */", instr);
                    }
                }
                break;
            case 0x12:                                         // COP2 (GTE)
                {
                    uint32_t cop_op = (instr >> 21) & 0x1F;
                    uint32_t rt = get_rt(instr);
                    uint32_t rd = get_rd(instr);
                    // Faithful GTE: any COP2 register access stalls to the pending
                    // command completion deadline (gte_execute arms it). Emitted
                    // before the access; cost-free unless an op is still in flight.
                    const char* gte_stall =
                        "\n#ifdef PSX_ENABLE_BLOCK_CYCLES\n    psx_gte_stall(cpu);\n#endif\n    ";
                    // MFC2/CFC2 (GPR-dest reads): stall to the GTE deadline AND hand the
                    // stall amount to the next instruction(s) as a load-delay give-back
                    // (Beetle MFC2/CFC2: LDAbsorb=gte_ts_done-ts, LDWhich=rt). §1+DO_LDS
                    // ran in the block's psx_cyc_step (COP2 is non-load).
                    const std::string gte_read = fmt::format(
                        "\n#ifdef PSX_ENABLE_BLOCK_CYCLES\n    psx_gte_read(cpu, {});\n#endif\n    ", rt);
                    if (cop_op == 0x00) { // MFC2 - move from COP2 data
                        const std::string value =
                            PSXRecompGTERegisters::data_read_needs_helper(static_cast<uint8_t>(rd))
                                ? fmt::format("gte_read_data(cpu, {})", rd)
                                : fmt::format("cpu->gte_data[{}]", rd);
                        const bool sxy_read = config_.ws_cull_sxy_read_sites.count(addr) &&
                                              rd >= 12 && rd <= 15 && rt != 0;
                        if (config_.ws_cull_sxy_read_sites.count(addr) && !sxy_read &&
                            !config_.overlay_mode) {
                            fmt::print(stderr, "ERROR: [widescreen.cull] sxy_read site 0x{:08X} "
                                       "is not mfc2 of SXY0..SXYP to a nonzero register\n", addr);
                            std::exit(1);
                        }
                        code = gte_read + (rt == 0
                            ? fmt::format("(void){};  /* mfc2 to $zero: read preserved, write discarded */", value)
                            : sxy_read
                            ? fmt::format("{} = psx_ws_sxy_read_x({}, {}u);  /* mfc2, ws cull sxy read */",
                                          reg_name(rt), value, config_.ws_cull_clip_edge_width)
                            : fmt::format("{} = {};  /* mfc2 */", reg_name(rt), value));
                    } else if (cop_op == 0x02) { // CFC2 - move from COP2 control
                        const std::string value =
                            PSXRecompGTERegisters::ctrl_read_needs_helper(static_cast<uint8_t>(rd))
                                ? fmt::format("gte_read_ctrl(cpu, {})", rd)
                                : fmt::format("cpu->gte_ctrl[{}]", rd);
                        code = gte_read + (rt == 0
                            ? fmt::format("(void){};  /* cfc2 to $zero: read preserved, write discarded */", value)
                            : fmt::format("{} = {};  /* cfc2 */", reg_name(rt), value));
                    } else if (cop_op == 0x04) { // MTC2 - move to COP2 data
                        if (PSXRecompGTERegisters::data_write_needs_helper(static_cast<uint8_t>(rd))) {
                            code = gte_stall + fmt::format("gte_write_data(cpu, {}, {});  /* mtc2 */", rd, reg_name(rt));
                        } else {
                            code = gte_stall + fmt::format("cpu->gte_data[{}] = {};  /* mtc2 */", rd, reg_name(rt));
                        }
                    } else if (cop_op == 0x06) { // CTC2 - move to COP2 control
                        if (PSXRecompGTERegisters::ctrl_write_needs_helper(static_cast<uint8_t>(rd))) {
                            code = gte_stall + fmt::format("gte_write_ctrl(cpu, {}, {});  /* ctc2 */", rd, reg_name(rt));
                        } else {
                            code = gte_stall + fmt::format("cpu->gte_ctrl[{}] = {};  /* ctc2 */", rd, reg_name(rt));
                        }
                    } else if ((cop_op & 0x10) != 0) { // GTE command (bit 25 set)
                        uint32_t gte_cmd = instr & 0x1FFFFFF;
                        // Route ALL GTE commands through gte_execute() for correct behavior
                        code = fmt::format("gte_execute(cpu, 0x{:07X});  /* gte cmd 0x{:02X} */", gte_cmd, gte_cmd & 0x3F);
                    } else {
                        code = fmt::format("/* cop2: 0x{:08X} */", instr);
                    }
                }
                break;
            case 0x20: code = translate_lb(instr, memory_addr); break;     // lb
            case 0x21: code = translate_lh(instr, memory_addr); break;     // lh
            case 0x22: code = translate_lwl(instr, memory_addr); break;    // lwl
            case 0x23: code = translate_lw(instr, memory_addr); break;     // lw
            case 0x24: code = translate_lbu(instr, memory_addr); break;    // lbu
            case 0x25: code = translate_lhu(instr, memory_addr); break;    // lhu
            case 0x26: code = translate_lwr(instr, memory_addr); break;    // lwr
            // Stores: stamp the EXACT executing store PC before the write so
            // wtrace/readtrace producer attribution is correct for game code.
            // (The BIOS emitter does the same in strict_translator.cpp; the game
            // emitter previously left g_debug_last_store_pc holding a STALE pc —
            // the last BIOS store — which mis-attributed game writes to BIOS.)
            case 0x28: code = fmt::format("g_debug_last_store_pc = 0x{:08X}u; ", runtime_pc(addr)) + translate_sb(instr, memory_addr); break;     // sb
            case 0x29: code = fmt::format("g_debug_last_store_pc = 0x{:08X}u; ", runtime_pc(addr)) + translate_sh(instr, memory_addr); break;     // sh
            case 0x2A: code = fmt::format("g_debug_last_store_pc = 0x{:08X}u; ", runtime_pc(addr)) + translate_swl(instr, memory_addr); break;    // swl
            case 0x2B: code = fmt::format("g_debug_last_store_pc = 0x{:08X}u; ", runtime_pc(addr)) + translate_sw(instr, memory_addr); break;     // sw
            case 0x2E: code = fmt::format("g_debug_last_store_pc = 0x{:08X}u; ", runtime_pc(addr)) + translate_swr(instr, memory_addr); break;    // swr
            case 0x2F:                                         // CACHE - cache op (no-op for static recomp)
                code = "/* cache (no-op: static recompilation has no I/D cache) */";
                break;
            case 0x32:                                         // LWC2 - load word to COP2
                {
                    uint32_t rs = get_rs(instr);
                    uint32_t rt = get_rt(instr);
                    int16_t offset = get_imm16(instr);
                    // Faithful GTE: COP2 reg write stalls to the command deadline.
                    const char* gte_stall =
                        "\n#ifdef PSX_ENABLE_BLOCK_CYCLES\n    psx_gte_stall(cpu);\n#endif\n    ";
                    // LWC2 load timing: §1+DO_LDS via the block's psx_cyc_step(cpu,0)
                    // (op 0x32 is non-load), the GTE deadline stall via psx_gte_stall,
                    // then psx_cyc_lwc2_read does the ReadMemory timing (completion +1,
                    // no LDWhich arm — the dest is a GTE register).
                    std::string addr = !memory_addr.empty() ? memory_addr : (offset == 0)
                        ? reg_name(rs)
                        : fmt::format("{} + {}", reg_name(rs), offset);
                    bool special = PSXRecompGTERegisters::data_write_needs_helper(static_cast<uint8_t>(rt));
                    /* The raw loaded word is captured for the PGXP hook: the
                     * register may hold a MASKED value (write helper), and
                     * the shadow must validate against the word as loaded. */
                    if (special) {
                        code = gte_stall + lwc2_load_pc_mark + fmt::format(
                            "{{ uint32_t _pgxa = {}; uint32_t _pgxv = psx_cyc_lwc2_read(cpu, _pgxa); "
                            "gte_write_data(cpu, {}, _pgxv); PGXP_COP2(0x{:08X}u, _pgxv, _pgxa); }}  /* lwc2 gte[{}] */",
                            addr, rt, instr, rt);
                    } else {
                        code = gte_stall + lwc2_load_pc_mark + fmt::format(
                            "{{ uint32_t _pgxa = {}; uint32_t _pgxv = psx_cyc_lwc2_read(cpu, _pgxa); "
                            "cpu->gte_data[{}] = _pgxv; PGXP_COP2(0x{:08X}u, _pgxv, _pgxa); }}  /* lwc2 gte[{}], ({}) */",
                            addr, rt, instr, rt, addr);
                    }
                }
                break;
            case 0x3A:                                         // SWC2 - store word from COP2
                {
                    uint32_t rs = get_rs(instr);
                    uint32_t rt = get_rt(instr);
                    int16_t offset = get_imm16(instr);
                    // Faithful GTE: COP2 reg read stalls to the command deadline.
                    const char* gte_stall =
                        "\n#ifdef PSX_ENABLE_BLOCK_CYCLES\n    psx_gte_stall(cpu);\n#endif\n    ";
                    std::string value = PSXRecompGTERegisters::data_read_needs_helper(static_cast<uint8_t>(rt))
                        ? fmt::format("gte_read_data(cpu, {})", rt)
                        : fmt::format("cpu->gte_data[{}]", rt);
                    std::string swc2_store_pc = fmt::format("g_debug_last_store_pc = 0x{:08X}u; ", runtime_pc(addr));
                    std::string swc2_addr = !memory_addr.empty() ? memory_addr : (offset == 0)
                        ? reg_name(rs)
                        : fmt::format("{} + {}", reg_name(rs), offset);
                    code = gte_stall + swc2_store_pc + fmt::format(
                        "{{ uint32_t _pgxa = {}; uint32_t _pgxv = {}; "
                        "psx_store_cycle_barrier(); PSX_STORE_WORD(cpu, _pgxa, _pgxv); "
                        "gte_precision_store_word(_pgxa, {}); "
                        "PGXP_COP2(0x{:08X}u, _pgxv, _pgxa); }}  /* swc2 gte[{}], {}({}) */",
                        swc2_addr, value, rt, instr, rt, offset, reg_name(rs));
                }
                break;
            default:
                code = fmt::format("/* TODO: opcode=0x{:02X} */", opcode);
        }
    }

    if (!precision_operation_body_) PSXRecomp::append_pgxp_hooks(instr, code, memory_addr);
    /* The trailing disassembly comment must not land ON a preprocessor
     * directive line -- it would be swallowed as extra tokens and dropped,
     * costing the annotation and emitting -Wendif-labels noise. Reachable
     * whenever the PGXP hook did NOT get appended after a block-cycles stall
     * block, e.g. `mfhi $zero` / `mflo $zero` (append_pgxp_hooks returns early
     * for rd==0, leaving the emission ending on a bare #endif). Same hazard
     * class as PR #171. */
    if (!comment.empty() &&
        PSXRecomp::emission_ends_on_preprocessor_directive(code))
        return config_.indent + code + "\n" + config_.indent + comment;
    return config_.indent + code + comment;
}

std::string CodeGenerator::translate_basic_block(
    const BasicBlock& block,
    const ControlFlowGraph& cfg) {

    if (!precision_region_body_ && !precision_operation_reentry_) {
        std::vector<PgxpFlowInstruction> words;
        uint32_t end=block.end_addr;
        if(block.exit_instr.has_delay_slot)end=std::max(end,block.exit_instr.address+4u);
        bool safe=end>=block.start_addr && end-block.start_addr<=1024u;
        for(uint32_t pc=block.start_addr;safe&&pc<=end;pc+=4u) {
            const auto w=exe_.read_word(pc);if(!w){safe=false;break;}
            const std::string text=translate_instruction_core(pc,*w);
            const uint32_t op=*w>>26;
            const bool protected_store=(op==0x28u||op==0x29u||op==0x2bu) && runtime_pc(pc)==0x00001ce4u;
            bool opaque=protected_store||extra_labels_.count(pc)||dsl_sites_.count(pc)||dsl_flush_at_.count(pc)||!mod_instruction_call(pc,*w).empty()||
                find_mod_immediate_site(pc,*w)||!draw_distance_clamp_prefix(pc,*w).empty()||
                text.find("psx_ws_")!=std::string::npos||text.find("psx_mod_")!=std::string::npos||text.find("gte_")!=std::string::npos;
            words.push_back({pc,*w,opaque});
        }
        if(block.exit_instr.type==ControlFlowType::JumpLink) {
            // JAL sets the live integer RA before its slot, but intentionally
            // does not publish a new RA shadow. Do not prove the slot from the
            // old entry value when it reads/writes that link register.
            if(words.size()>=2) {
                const uint32_t slot=words.back().word;
                if(((slot>>21)&31u)==31u || ((slot>>16)&31u)==31u ||
                    ((slot>>26)==0 && ((slot>>11)&31u)==31u))safe=false;
            }
            const auto callee=precision_operation_summaries_.find(block.exit_instr.target);
            // A direct call is an observation boundary, never an excuse to
            // classify an unknown/GTE/metadata-transport callee as plain.
            if(callee==precision_operation_summaries_.end()||callee->second.opaque||callee->second.gte||
                callee->second.geometry_inputs||callee->second.stored)safe=false;
        }
        if(block.exit_instr.type==ControlFlowType::Branch) {
            const auto condition=generate_branch_condition(block.exit_instr.instruction,block.exit_instr.address);
            if(condition.find("psx_")!=std::string::npos||condition.find("gte_")!=std::string::npos)safe=false;
        }
        const auto plan=safe?pgxp_integer_operation(words):PgxpOperationPlan{};
        if(plan.valid) {
            precision_operation_reentry_=true;
            const auto continuations_before=cps_cur_continuations_;
            const std::string canonical=translate_basic_block(block,cfg);
            const auto continuations_after=cps_cur_continuations_;
            cps_cur_continuations_=continuations_before;
            precision_operation_body_=true;
            precision_operation_receipt_=fmt::format("psx_pgxp_operation_end(cpu,0x{:08X}u,0x{:08X}u,0x{:08X}u,0x{:08X}u,0x{:08X}u);\n",plan.plain,plan.exact,plan.high,plan.low,plan.zero);
            const std::string native=translate_basic_block(block,cfg);
            cps_cur_continuations_=continuations_after;
            precision_operation_receipt_.clear();precision_operation_body_=false;precision_operation_reentry_=false;
            // Keep guaranteed-tail cleanup and borrowed stack lifetimes disjoint.
            if(native.find("PSX_TRY_NATIVE_TAIL")==std::string::npos && native.find("PGXP_")==std::string::npos && native.find("gte_")==std::string::npos &&
                native.find("psx_datashard_")==std::string::npos && native.find("psx_mod_")==std::string::npos) {
                const auto charge=canonical.find("psx_native_span_charge(");
                const auto prefix_end=canonical.find("#endif\n",charge)+7u;
                if(charge==std::string::npos || prefix_end<7u || canonical.substr(0,prefix_end)!=native.substr(0,prefix_end))
                    return canonical;
                // Admission follows the original leader observer/slicing/charge,
                // whose callbacks may otherwise invalidate a borrowed context.
                const auto plain=native.substr(prefix_end),fallback=canonical.substr(prefix_end);
                std::string out=canonical.substr(0,prefix_end)+"#if defined(PSX_PGXP) && PSX_PGXP && defined(PSX_PGXP_OPERATIONS) && PSX_PGXP_OPERATIONS && defined(PSX_NATIVE_CPU_SPANS) && PSX_NATIVE_CPU_SPANS && !defined(PSX_OVERLAY_DLL_BUILD) && !defined(PSX_COSIM)\n";
                out+="    { /* psx-pgxp-integer-operation-v2: one admission/receipt; zero instruction hooks */\n";
                if(!plan.memory.empty()) {
                    out+="    const PSXPGXPOperationAccess _pgxp_op_memory[]={\n";
                    for(const auto& a:plan.memory)out+=fmt::format("        {{{},{}u,psx_pgxp_operation_memory(cpu,{},{}u),0x{:08X}u}},\n",a.address,a.kind,a.address,a.kind,a.instruction);
                    out+="    };\n";
                }
                out+=fmt::format("    if(psx_pgxp_operation_allowed(cpu) && psx_pgxp_operation_begin(cpu,0x{:08X}u,0x{:08X}u,{},{}u,{}u,{}u,{}u)) {{\n",plan.reads,plan.plain|plan.exact|plan.high|plan.low|plan.zero,plan.memory.empty()?"NULL":"_pgxp_op_memory",plan.memory.size(),plan.alu,plan.loads,plan.stores);
                out+=plain+"    } else\n#endif\n    {\n"+fallback+"    }\n#if defined(PSX_PGXP) && PSX_PGXP && defined(PSX_PGXP_OPERATIONS) && PSX_PGXP_OPERATIONS && defined(PSX_NATIVE_CPU_SPANS) && PSX_NATIVE_CPU_SPANS && !defined(PSX_OVERLAY_DLL_BUILD) && !defined(PSX_COSIM)\n    }\n#endif\n";
                return out;
            }
        }
    }
    std::stringstream ss;
    PgxpPlainSpan precision_span;
    if(precision_region_body_)precision_region_state_=precision_region_plan_.entry.at(block.start_addr);

    // Block label
    ss << fmt::format("block_{:08X}:\n", block.start_addr);

    // Per-block-leader cycle observe (cyc_watch ruler — universal with the BIOS
    // emitter). Sampled at the block leader BEFORE any cycle is charged, matching
    // Beetle's before-instruction sample and the cycle_compare.py anchor
    // semantics, so ANY block-leader PC is anchorable on both backends (not just
    // function entries). Debug-only: prod (PSX_NO_DEBUG_TOOLS) emits nothing.
    bool region_pending=false;
    if(precision_region_body_)for(unsigned r=1;r<32;++r)region_pending|=precision_region_state_[r].known;
    if(region_pending) {
        uint32_t charge=0;
        uint32_t end=block.end_addr;
        if(block.exit_instr.has_delay_slot)end=std::max(end,block.exit_instr.address+4u);
        for(uint32_t a=block.start_addr;a<=end;a+=4u)if(auto w=exe_.read_word(a))charge+=psx_native_instr_cycles(*w,runtime_pc(a));
        ss<<config_.indent<<fmt::format("if(PSX_DEBUG_BLOCK_INTEREST(0x{:08X}u) || g_psx_precise_slice || psx_native_span_charge_observable({}u)) {{\n",runtime_pc(block.start_addr),charge);
        ss<<config_.indent<<"    "<<region_materializer(precision_region_state_)<<"(cpu);\n";
        ss<<config_.indent<<fmt::format("    {}_canonical(cpu,0x{:08X}u); return;\n",precision_region_owner_,runtime_pc(block.start_addr))<<config_.indent<<"}\n";
    }
    ss << "#ifndef PSX_NO_DEBUG_TOOLS\n";
    ss << config_.indent
       << fmt::format("PSX_DEBUG_BLOCK_OBSERVE(0x{:08X}u);\n", block.start_addr);
    ss << "#endif\n";
    // First-divergence co-sim oracle (COSIM_ORACLE.md): lean per-block-leader hook,
    // present only in the clean PSX_COSIM build (independent of the debug tools).
    ss << "#ifdef PSX_COSIM\n";
    ss << config_.indent
       << fmt::format("cosim_block(0x{:08X}u);\n", runtime_pc(block.start_addr));
    ss << "#endif\n";

    // Cycle-budgeted precise event slicing (PRECISE_IRQ_SLICE.md). At the block
    // leader — before any cycle is charged or the body runs — divert to the
    // per-instruction interpreter when an interrupt could be taken inside this
    // block, so the IRQ lands at its exact architectural instruction instead of
    // the coarse block edge. psx_slice_block returns nonzero iff it sliced (it
    // interpreted the block — and possibly more — and left cpu->pc at a
    // dispatchable resume point), in which case this function returns so its
    // compiled body does not re-execute the same instructions.
    // side_effects=1 marks blocks that change interrupt visibility on the CPU
    // (mtc0 Status/Cause, rfe), which can make a pending+masked IRQ deliverable
    // mid-block with no external event deadline.
    // Faithful cycle accounting (FAITHFUL_TIMING_PLAN.md P2): the exit branch/jump
    // ALWAYS executes its delay-slot instruction (emitted as a clone before the
    // transfer, below). When the delay slot lives INSIDE this block
    // (block.exit_instr.address < end_addr) it is already part of
    // instruction_count. But when the delay slot is a SEPARATE block leader (a
    // branch target, or a split-function edge) the branch sits AT end_addr and the
    // delay slot at end_addr+4 is outside [start,end]; instruction_count then
    // EXCLUDES it, yet the clone still executes — so the block undercharges by one
    // cycle vs the per-instruction interpreter on BOTH paths. (This is the measured
    // -8 drift in the Tomba 2 logo init subtree: ~8 such sites on the boot path,
    // native runs behind interp, the elapsed-Timer1 logo-delay loop exits early.)
    // Charge the always-executed clone here so every dynamically executed
    // instruction is charged exactly once. (R3000 is MIPS-I: no branch-likely, so
    // the delay slot is unconditional.) cycle_per_insn mode already charges the
    // clone per-instruction at its emit site, so this adjustment is block-mode only.
    const bool exit_delay_slot_outside =
        block.exit_instr.has_delay_slot &&
        block.exit_instr.type != ControlFlowType::None &&
        block.exit_instr.address == block.end_addr;
    // Block cycle charge = sum of the single-source per-instruction cost
    // (psx_instr_cost.h) over every instruction the block executes, INCLUDING
    // the always-executed delay-slot clone when the exit branch sits at end_addr
    // (delay slot outside [start,end]). The interpreter charges the same cost
    // per instruction through the same function, so the two backends cannot
    // disagree. Stage 1 cost is identity (1/insn) => this equals
    // instruction_count(+1 outside delay) exactly => byte-identical regen; Stage 2
    // edits ONLY psx_instr_base_cycles and both backends update together.
    uint32_t block_exec_cycles = 0;
    uint32_t native_span_cycles = 0;
    for (uint32_t a = block.start_addr; a <= block.end_addr; a += 4) {
        auto w = exe_.read_word(a);
        if (!w.has_value()) break;
        block_exec_cycles += psx_instr_base_cycles(*w);
        native_span_cycles += psx_native_instr_cycles(*w, runtime_pc(a));
    }
    if (exit_delay_slot_outside) {
        auto dw = exe_.read_word(block.end_addr + 4u);  // the delay-slot clone
        if (dw.has_value()) block_exec_cycles += psx_instr_base_cycles(*dw);
        if (dw.has_value()) native_span_cycles += psx_native_instr_cycles(*dw, runtime_pc(block.end_addr + 4u));
    }

    {
        uint32_t slice_bcyc = block_exec_cycles;
        if (slice_bcyc == 0) slice_bcyc = 1;
        int slice_side_effects = 0;
        for (uint32_t a = block.start_addr; a <= block.end_addr; a += 4) {
            auto w = exe_.read_word(a);
            if (!w.has_value()) break;
            uint32_t insn = *w;
            if ((insn >> 26) == 0x10u) {                 // COP0
                uint32_t rs = (insn >> 21) & 0x1Fu;
                uint32_t co = (insn >> 25) & 0x1u;
                uint32_t funct = insn & 0x3Fu;
                if (rs == 0x04u) slice_side_effects = 1;            // MTC0 (writes Status/Cause)
                if (co && funct == 0x10u) slice_side_effects = 1;   // RFE
            }
        }
        ss << "#ifdef PSX_ENABLE_BLOCK_CYCLES\n";
        ss << config_.indent
           << fmt::format("if (psx_slice_block(cpu, 0x{:08X}u, {}u, {})) return;\n",
                          runtime_pc(block.start_addr), slice_bcyc,
                          slice_side_effects);
        ss << "#endif\n";
    }

    const bool cycle_per_insn = codegen_cycle_per_insn();
    ss << "#ifdef PSX_EXECUTION_COUNTS\n";
    ss << config_.indent << fmt::format("psx_native_instruction_count_add({}u);\n",
        ((block.end_addr - block.start_addr) / 4u) + 1u + (exit_delay_slot_outside ? 1u : 0u));
    ss << "#endif\n";
    ss << "#if defined(PSX_ENABLE_BLOCK_CYCLES) && defined(PSX_NATIVE_CPU_SPANS)\n";
    ss << config_.indent << fmt::format("psx_native_span_charge({}u);\n", native_span_cycles);
    ss << "#endif\n";
    // Per-instruction R3000A load-delay interlock (cycle_per_insn mode): §1 base +
    // GPR_DEPRES + DO_LDS, emitted BEFORE the instruction body so §1 precedes any
    // muldiv/GTE deadline stall the body applies (Beetle order). CPU loads (op
    // 0x20-0x26) are SKIPPED here — psx_cyc_load_* runs their full interlock inside
    // the body (and arms LDWhich=rt). The dep/res mask is a gen-time literal. This
    // replaces the old flat per-instruction psx_advance_cycles(1u).
    auto emit_pre_timing = [&](uint32_t in, const std::string& indent) {
        uint32_t op = in >> 26;
        if (op >= 0x20u && op <= 0x26u) return;   // CPU load: interlock inside psx_cyc_load_*
        ss << "#ifdef PSX_ENABLE_BLOCK_CYCLES\n";
        ss << indent << fmt::format("psx_cyc_step(cpu, 0x{:X}u);\n",
                                    psx_cyc_dep_res_mask(in));
        ss << "#endif\n";
    };
    // I-cache FETCH cost (faithful R3000A), emitted BEFORE the per-instruction
    // interlock/load — exactly like Beetle ReadInstruction precedes the base, and so a
    // fetch MISS clears any pending load give-back before the next load arms one. The
    // game runs at its load address, so `insn_addr` is already the runtime guest PC
    // (matching the dirty-RAM interp's cpu->pc and Beetle).
    //  - CACHED PC: only emitted at cache-line LEADERS: a block leader / mid-block
    //    jump-table target (any address reachable other than by fall-through, i.e. a
    //    possibly-cold cache entry) OR a 16-byte-line start (addr&0xC==0, a sequential
    //    line crossing). Intra-line followers reached by fall-through are guaranteed
    //    hits — the leader's fetch refilled the line to its end — so they need no call
    //    (+0). Extra fetch points are harmless (a hit is +0); only UNDER-counting a cold
    //    entry would diverge, which the leader set prevents.
    //  - UNCACHED PC (psx_fetch_uncached, KSEG1): no fetch fills a line, so every
    //    instruction pays +4 and clears the load give-back — a fetch before EVERY
    //    instruction, exactly as the interpreter and Beetle charge it. KSEG0 code never
    //    takes this branch, so its output is unchanged.
    auto emit_pre_icache = [&](uint32_t insn_addr, const std::string& indent) {
        const uint32_t pc = runtime_pc(insn_addr);
        if (!psx_fetch_uncached(pc) &&
            !(insn_addr == block.start_addr || (insn_addr & 0xCu) == 0 ||
              extra_labels_.count(insn_addr))) return;
        ss << "#ifdef PSX_ENABLE_BLOCK_CYCLES\n";
        ss << indent << fmt::format("psx_icache_fetch(cpu, 0x{:08X}u);\n", pc);
        ss << "#endif\n";
    };
    auto emit_cosim_instr = [&](uint32_t insn_addr, const std::string& indent) {
        ss << "#ifdef PSX_COSIM\n";
        ss << indent << fmt::format("cosim_instr(0x{:08X}u);\n", runtime_pc(insn_addr));
        ss << "#endif\n";
    };
    if (!cycle_per_insn && block_exec_cycles > 0) {
        ss << "#if defined(PSX_ENABLE_BLOCK_CYCLES) && !defined(PSX_NATIVE_CPU_SPANS)\n";
        ss << config_.indent << fmt::format("psx_cpu_charge({}u);\n",
                                            block_exec_cycles);
        ss << "#endif\n";
    }

    // Translate each instruction in the block
    uint32_t addr = block.start_addr;

    // Determine if the exit instruction uses a delay slot pattern.
    // Normal case: branch at end_addr-4, delay slot at end_addr.
    // Split-function edge case: exit instruction IS at end_addr (delay slot
    // is outside the function), so exit_branch_addr = end_addr not end_addr-4.
    bool exit_has_delay = (block.exit_instr.has_delay_slot &&
                           block.exit_instr.type != ControlFlowType::None);
    bool delay_slot_in_block = (exit_has_delay &&
                                block.exit_instr.address < block.end_addr);
    bool exit_uses_delay_slot = delay_slot_in_block;
    uint32_t exit_branch_addr;
    if (delay_slot_in_block) {
        exit_branch_addr = block.end_addr - 4;  // branch at end-4, delay slot at end
    } else if (exit_has_delay) {
        exit_branch_addr = block.end_addr;       // branch at end, delay slot outside
    } else {
        exit_branch_addr = block.end_addr;
    }

    /* MIPS-I load-delay value semantics for ordinary in-block pairs.  The
     * resident/full-function emitter already models these; overlay/game CFG
     * emission must do the same.  OpenBIOS's CD/card fasttrack deliberately
     * uses `lw k0,...; move at,k0`, where the move must observe OLD k0. */
    /* MFC2/CFC2 have the same one-instruction delay as LW (delayed_gpr_dest). */
    auto simple_load_dest = [](uint32_t w) -> int { return delayed_gpr_dest(w); };
    auto reads_gpr = [](uint32_t w, uint32_t r) -> bool {
        if (r == 0u || w == 0u) return false;
        uint32_t op = w >> 26, rs = (w >> 21) & 31u;
        uint32_t rt = (w >> 16) & 31u, fn = w & 63u;
        if (op == 0u) {
            if (fn == 0x08u || fn == 0x09u) return rs == r;
            if (fn == 0x0Cu || fn == 0x0Du || fn == 0x10u || fn == 0x12u)
                return false;
            return rs == r || rt == r;
        }
        if (op == 0x02u || op == 0x03u || op == 0x0Fu) return false;
        if (op == 0x01u || op == 0x06u || op == 0x07u) return rs == r;
        if (op == 0x04u || op == 0x05u) return rs == r || rt == r;
        if (op >= 0x08u && op <= 0x0Eu) return rs == r;
        if (op == 0x10u) return ((w >> 21) & 31u) == 0x04u && rt == r;
        if (op == 0x12u) {
            uint32_t f = (w >> 21) & 31u;
            return (f == 0x04u || f == 0x06u) && rt == r;
        }
        if (op == 0x22u || op == 0x26u ||
            (op >= 0x28u && op <= 0x2Eu))
            return rs == r || rt == r;
        return rs == r;
    };
    auto writes_gpr = [](uint32_t w, uint32_t r) -> bool {
        if (r == 0u || w == 0u) return false;
        uint32_t op = w >> 26, rt = (w >> 16) & 31u;
        uint32_t rd = (w >> 11) & 31u, fn = w & 63u;
        if (op == 0u) {
            if (fn == 0x08u || fn == 0x0Cu || fn == 0x0Du || fn == 0x0Fu ||
                fn == 0x11u || fn == 0x13u ||
                (fn >= 0x18u && fn <= 0x1Bu)) return false;
            return rd == r;
        }
        if (op == 0x03u) return r == 31u;
        if (op == 0x01u) return (rt == 0x10u || rt == 0x11u) && r == 31u;
        if (op == 0x02u || (op >= 0x04u && op <= 0x07u) ||
            (op >= 0x28u && op <= 0x2Eu) || op == 0x32u || op == 0x3Au)
            return false;
        if (op == 0x10u) return ((w >> 21) & 31u) == 0u && rt == r;
        if (op == 0x12u) {
            uint32_t f = (w >> 21) & 31u;
            return (f == 0u || f == 2u) && rt == r;
        }
        return rt == r;
    };
    uint32_t delayed_load_addr = 0u;
    uint32_t delayed_load_dest = 0u;
    bool delayed_load_active = false;
    uint32_t held_load_addr = 0u, held_load_dest = 0u;       /* the load just before, whose value waits */
    uint32_t first_half_addr = 0u;                          /* the first of LWL and LWR, just before: the register as it was is kept */

    /* Zero-word runs. Discovery reaches the zero-filled BSS and overlay load
     * areas of an EXE image through JAL targets, and each zero word (sll
     * $0,$0,0) expands to about ten lines, so one run can make a function of a
     * million lines (one large title has a 110,381-word run). A run of zero
     * words with no label, annotation or delay slot among its followers is
     * emitted as its leader (normal path) plus one loop that makes, per
     * follower, exactly the calls the expanded form makes: emit_pre_icache's
     * fetch (every word when uncached, else only at a line start, since a
     * follower is never a block leader or label), the zero word's psx_cyc_step
     * mask, and cosim_instr. The loop variable is the runtime PC; a run never
     * crosses a segment, so the runtime PCs of its words are contiguous. Short
     * runs stay expanded, so ordinary code is emitted byte-identically. */
    static constexpr uint32_t kZeroRunMinFollowers = 64u;
    const uint32_t zero_nop_mask = psx_cyc_dep_res_mask(0u);
    auto canon_zero_word = [&](uint32_t a) {
        std::string t = translate_instruction(a, 0u);
        for (const std::string& hex : {fmt::format("0x{:08X}", runtime_pc(a)),
                                       fmt::format("0x{:08X}", a)}) {
            for (size_t p = t.find(hex); p != std::string::npos; p = t.find(hex, p))
                t.replace(p, hex.size(), "0x@");
        }
        return t;
    };
    // Exclusive end of the zero-word run led by `lead`.
    auto scan_zero_run = [&](uint32_t lead) -> uint32_t {
        const uint64_t limit = exit_uses_delay_slot
            ? static_cast<uint64_t>(block.end_addr)
            : static_cast<uint64_t>(block.end_addr) + 4u;
        const uint32_t lead_seg = lead & kSegmentMask;
        const std::string lead_text = canon_zero_word(lead);
        uint64_t a = static_cast<uint64_t>(lead) + 4u;
        for (; a < limit && a <= 0xFFFFFFF8u; a += 4u) {
            const uint32_t a32 = static_cast<uint32_t>(a);
            auto w = exe_.read_word(a32);
            if (!w.has_value() || *w != 0u) break;
            if (extra_labels_.count(a32)) break;
            if ((a32 & kSegmentMask) != lead_seg) break;
            if (annotations_ && a32 != cfg.function_start &&
                !annotations_->lookup(a32).empty()) break;
            if (canon_zero_word(a32) != lead_text) break;
        }
        return static_cast<uint32_t>(a);
    };
    auto emit_zero_run_followers = [&](uint32_t first, uint32_t end) {
        const std::string& in = config_.indent;
        const uint32_t pc_first = runtime_pc(first);
        const uint32_t pc_end = pc_first + (end - first);
        const std::string var = fmt::format("_zr_{:08X}", first);
        ss << in << fmt::format(
            "{{ /* zero-word run 0x{:08X}..0x{:08X}: {} words, per-word calls as expanded */\n",
            first, end - 4u, (end - first) / 4u);
        ss << in << in << fmt::format("uint32_t {};\n", var);
        ss << in << in << fmt::format(
            "for ({0} = 0x{1:08X}u; {0} != 0x{2:08X}u; {0} += 4u) {{\n", var, pc_first, pc_end);
        if (cycle_per_insn) {
            ss << "#ifdef PSX_ENABLE_BLOCK_CYCLES\n";
            if (psx_fetch_uncached(pc_first)) {
                ss << in << in << in << fmt::format("psx_icache_fetch(cpu, {});\n", var);
            } else {
                ss << in << in << in << fmt::format(
                    "if (({0} & 0xCu) == 0u) psx_icache_fetch(cpu, {0});\n", var);
            }
            ss << in << in << in << fmt::format("psx_cyc_step(cpu, 0x{:X}u);\n", zero_nop_mask);
            ss << "#endif\n";
        }
        ss << "#ifdef PSX_COSIM\n";
        ss << in << in << in << fmt::format("cosim_instr({});\n", var);
        ss << "#endif\n";
        ss << in << in << "}\n";
        ss << in << "}\n";
    };
    uint32_t zero_run_end = 0u;
    uint32_t zero_run_scanned_end = 0u;

    while (addr <= block.end_addr) {
        auto instr_opt = exe_.read_word(addr);
        if (!instr_opt.has_value()) {
            break;
        }

        uint32_t instr = *instr_opt;

        // Skip the delay slot at end_addr - it's emitted as part of the branch handling below
        if (exit_uses_delay_slot && addr == block.end_addr) {
            addr += 4;
            break;
        }

        // Don't emit control flow instructions here (handled separately)
        bool is_cf = ControlFlowAnalyzer::is_control_flow(instr);

        // Emit inline label for mid-block jump table targets
        if (addr != block.start_addr && extra_labels_.count(addr)) {
            ss << fmt::format("block_{:08X}:;\n", addr);
        }

        // Instruction-level annotation (skipped at function start — already shown above signature)
        if (annotations_ && addr != cfg.function_start) {
            const std::string& inote = annotations_->lookup(addr);
            if (!inote.empty())
                ss << config_.indent << fmt::format("/* [NOTE] {} */\n", inote);
        }

        if (instr == 0u && !is_cf && !delayed_load_active && addr >= zero_run_scanned_end) {
            zero_run_end = scan_zero_run(addr);
            zero_run_scanned_end = zero_run_end;
            if ((zero_run_end - addr) / 4u - 1u < kZeroRunMinFollowers) zero_run_end = 0u;
        }

        if (!is_cf) {
            if (cycle_per_insn) emit_pre_icache(addr, config_.indent);
            if (cycle_per_insn) emit_pre_timing(instr, config_.indent);
            const bool dsl_successor = addr == block.start_addr &&
                                       dsl_flush_at_.count(addr) != 0;
            if (dsl_successor) {
                /* Materialize any native precision receipt before the shared
                 * provider exposes the old operand for this instruction. */
                if (precision_region_body_) ss << region_flush();
                precision_span.barrier();
            }
            // If this is the successor half of a deferred load pair AND it is an
            // LWL/LWR merging into that same register, hardware forwards the
            // pending load into the merge (see set_lwlr_merge_forward). Point
            // the merge operand at the deferred temporary before translating.
            const uint32_t succ_op = instr >> 26;
            const bool succ_is_lwlr = (succ_op == 0x22u || succ_op == 0x26u);
            const bool forward_to_lwlr =
                delayed_load_active && addr == delayed_load_addr + 4u &&
                succ_is_lwlr && get_rt(instr) == delayed_load_dest;
            if (forward_to_lwlr) {
                ss << delayed_precision_publish(fmt::format("psx_ldd_{:08X}",delayed_load_addr));
                set_lwlr_merge_forward(
                    delayed_load_dest,
                    fmt::format("psx_ldd_{:08X}", delayed_load_addr));
            }
            if (extra_labels_.count(addr)) precision_span.barrier();
            std::string emitted = translate_instruction(addr, instr, &precision_span);
            if (forward_to_lwlr) clear_lwlr_merge_forward();
            int load_dest = simple_load_dest(instr);
            bool defer_load = false;
            if (!delayed_load_active && load_dest > 0 && addr + 4u <= block.end_addr &&
                !extra_labels_.count(addr + 4u)) {
                auto next = exe_.read_word(addr + 4u);
                defer_load = next.has_value() &&
                    !ControlFlowAnalyzer::is_control_flow(*next) &&
                    reads_gpr(*next, static_cast<uint32_t>(load_dest));
            }
            if (defer_load) {
                const std::string lhs = fmt::format("cpu->gpr[{}] =", load_dest);
                const size_t pos = emitted.find(lhs);
                // A [[mod_immediate.sites]] load carries one translation per
                // selector; every copy must write the deferred temporary.
                const bool per_selector =
                    emitted.find("psx_mod_immediate_select(") != std::string::npos;
                if (pos != std::string::npos) {
                    const std::string temp = fmt::format("psx_ldd_{:08X}", addr);
                    // Declare the temp in the pair block, not inline at the
                    // load: with PGXP the load already sits in its own
                    // `{ uint32_t _pgxa = ...; <load> PGXP_LOAD(...); }`
                    // wrapper, so an inline declaration would go out of
                    // scope before the writeback below.
                    emitted.replace(pos, lhs.size(), temp + " =");
                    // Point the PGXP hook at the temp: the writeback is
                    // deferred, so the GPR still holds the pre-load value.
                    const std::string pgxp_tail =
                        fmt::format(", _pgxa, cpu->gpr[{}]);", load_dest);
                    const size_t hook = emitted.rfind(pgxp_tail);
                    if (hook != std::string::npos)
                        emitted.replace(hook, pgxp_tail.size(),
                                        fmt::format(", _pgxa, {});", temp));
                    // MFC2/CFC2: PGXP_COP2(insn, value, 0u) reports the value.
                    const std::string cop2_mid =
                        fmt::format("u, cpu->gpr[{}], 0u);", load_dest);
                    const size_t cop2_hook = emitted.rfind(cop2_mid);
                    if (cop2_hook != std::string::npos)
                        emitted.replace(cop2_hook, cop2_mid.size(),
                                        fmt::format("u, {}, 0u);", temp));
                    if (per_selector) {
                        // The remaining selector copies, same two rewrites.
                        for (size_t at = emitted.find(lhs); at != std::string::npos;
                             at = emitted.find(lhs, at + temp.size()))
                            emitted.replace(at, lhs.size(), temp + " =");
                        for (size_t at = emitted.find(pgxp_tail); at != std::string::npos;
                             at = emitted.find(pgxp_tail, at + 1))
                            emitted.replace(at, pgxp_tail.size(),
                                            fmt::format(", _pgxa, {});", temp));
                    }
                    ss << config_.indent << "{ /* MIPS-I load-delay pair */\n";
                    ss << config_.indent
                       << fmt::format("    uint32_t {} = 0;\n", temp);
                    ss << delayed_precision_decls(temp);
                    defer_delayed_precision(emitted,temp);
                    delayed_load_addr = addr;
                    delayed_load_dest = static_cast<uint32_t>(load_dest);
                    delayed_load_active = true;
                }
            }
            if (dsl_successor)
                ss << config_.indent << fmt::format(
                    "psx_dsl_cookie = dirty_ram_ld_delay_begin(cpu, 0x{:08X}u, 0x{:08X}u);\n",
                    runtime_pc(addr), instr);
            const uint32_t prev_load_addr = held_load_addr, prev_load_dest = held_load_dest;
            const bool second_half = first_half_addr != 0u && first_half_addr + 4u == addr;
            held_load_addr = 0u; first_half_addr = 0u;
            {
                const int dest = loaded_gpr(instr);
                const auto next = exe_.read_word(addr + 4u);
                if (dest > 0 && next.has_value() && !(delayed_load_active && delayed_load_addr == addr) && sees_load_delay(*next, static_cast<uint32_t>(dest))) {
                    if ((addr + 4u == exit_branch_addr || addr + 4u <= block.end_addr) && !extra_labels_.count(addr + 4u)) {
                        held_load_addr = addr; held_load_dest = static_cast<uint32_t>(dest);
                        if (precision_region_body_) ss << region_flush();
                        precision_span.barrier();
                        emitted = fmt::format("    {{ const uint32_t psx_old = cpu->gpr[{}];     /* a load the next instruction does not see yet */\n", dest) + emitted +
                            fmt::format("\n    psx_new_{} = cpu->gpr[{}]; cpu->gpr[{}] = {}; }}", (addr >> 2) & 1u, dest, dest,
                                second_half ? fmt::format("psx_new_{}", ((addr >> 2) & 1u) ^ 1u) : std::string("psx_old"));
                    }
                } else if (dest > 0 && next.has_value() && !(delayed_load_active && delayed_load_addr == addr) && forwards_load(*next, static_cast<uint32_t>(dest)) &&
                           addr + 4u <= block.end_addr && !extra_labels_.count(addr + 4u)) {
                    first_half_addr = addr;
                    emitted = fmt::format("    psx_new_{} = {};     /* the register before the first half of an unaligned load */\n", (addr >> 2) & 1u,
                        second_half ? fmt::format("psx_new_{}", ((addr >> 2) & 1u) ^ 1u) : fmt::format("cpu->gpr[{}]", dest)) + emitted;
                }
            }
            ss << emitted << "\n";
            if (prev_load_addr != 0u && prev_load_addr + 4u == addr && !writes_gpr(instr, prev_load_dest))
                ss << config_.indent << fmt::format("cpu->gpr[{}] = psx_new_{};  /* load-delay writeback */\n", prev_load_dest, (prev_load_addr >> 2) & 1u);
            if (dsl_successor) {
                ss << config_.indent << fmt::format(
                    "dirty_ram_ld_delay_end(cpu, psx_dsl_cookie, 0x{:08X}u);\n", instr);
            }
            if (delayed_load_active && addr == delayed_load_addr + 4u) {
                if (forward_to_lwlr) {
                    ss << config_.indent << fmt::format(
                        "/* psx_ldd_{:08X} forwarded into the LWL/LWR merge above */\n",
                        delayed_load_addr);
                } else if (writes_gpr(instr, delayed_load_dest)) {
                    ss << config_.indent << fmt::format(
                        "(void)psx_ldd_{:08X};  /* successor write wins */\n",
                        delayed_load_addr);
                } else {
                    ss << config_.indent << fmt::format(
                        "cpu->gpr[{}] = psx_ldd_{:08X};  /* load-delay writeback */\n",
                        delayed_load_dest, delayed_load_addr);
                    ss << delayed_precision_publish(fmt::format("psx_ldd_{:08X}",delayed_load_addr));
                }
                ss << config_.indent << "}\n";
                delayed_load_active = false;
            }
            emit_cosim_instr(addr, config_.indent);
        } else {
            // Control flow is handled at block exit
            if (addr == exit_branch_addr) {
                if(precision_region_body_ && (precision_region_opaque_.count(addr) ||
                    (block.exit_instr.type!=ControlFlowType::Branch && block.exit_instr.type!=ControlFlowType::Jump)))ss<<region_flush();
                // Jumps (j/jal/jr/jalr) and reserved words never reach
                // generate_branch_condition; check them here.
                check_explicit_branch_site(addr, block.exit_instr.instruction);
                ss << config_.indent << mod_instruction_call(addr, instr);
                uint32_t dsl_slot = 0;            // delay slot holding a deferred load
                // Before an arm's transfer: hand a deferred delay-slot load to a
                // successor that reads it first, else write it back now.
                auto dsl_arm = [&](uint32_t succ, bool in_function) -> std::string {
                    if (!dsl_slot) return "";
                    const auto& site = dsl_sites_.at(dsl_slot);
                    if (in_function && site.dependent.count(succ))
                        return config_.indent + config_.indent +
                               fmt::format("dirty_ram_ld_delay_stage(cpu, {}u, psx_dsl_{:08X}, 0x{:08X}u);\n",
                                           site.rt, dsl_slot, runtime_pc(succ))+
                               delayed_precision_publish(fmt::format("psx_dsl_{:08X}",dsl_slot));
                    return config_.indent + config_.indent +
                           fmt::format("cpu->gpr[{}] = psx_dsl_{:08X};  /* load-delay writeback */\n",
                                       site.rt, dsl_slot)+
                           delayed_precision_publish(fmt::format("psx_dsl_{:08X}",dsl_slot));
                };
                std::string delay_saved_cond;    // branch condition captured before delay
                std::string delay_saved_target;  // JR/JALR target captured before delay

                const uint32_t branch_opcode =
                    (block.exit_instr.instruction >> 26) & 0x3Fu;
                if (branch_opcode >= 0x14u && branch_opcode <= 0x17u) {
                    /* Opcodes 0x14-0x17 (the MIPS-II branch-likely family) are
                     * RESERVED on the R3000A: real hardware raises the Reserved
                     * Instruction exception at this PC (Beetle cpu.cpp opcode
                     * table row 0x10: op_ILL). Discovery can sweep data-as-code
                     * into a function body; aborting the WHOLE regen here (the
                     * old throw) broke "every title regenerates at tip" over one
                     * bogus word, and emitting the word as a real branch would
                     * be unfaithful. Emit the architectural RI raise inline —
                     * ABI-neutral: the dispatch trampoline (and the CPS exit
                     * contract in overlay mode) re-dispatches cpu->pc after the
                     * return, exactly like any other guest control transfer. If
                     * the word is data (never executed) nothing happens; if the
                     * guest really reaches it, the kernel handler sees the same
                     * exception hardware would deliver. */
                    if (should_print_reserved_opcode_warning(addr)) {
                        fmt::print("  WARNING: reserved opcode 0x{:08X} at 0x{:08X} "
                                   "— emitting guest RI exception raise\n",
                                   block.exit_instr.instruction, addr);
                    }
                    ss << config_.indent
                       << fmt::format("{{ /* reserved opcode 0x{:08X}: architectural RI exception */\n",
                                      block.exit_instr.instruction);
                    ss << config_.indent << "  uint32_t psx_ri_sr = cpu->cop0[12];\n";
                    ss << config_.indent
                       << fmt::format("  cpu->cop0[14] = 0x{:08X}u;  /* EPC = faulting PC, BD=0 */\n", runtime_pc(addr));
                    ss << config_.indent
                       << "  cpu->cop0[13] = (cpu->cop0[13] & ~0x8000007Cu) | (10u << 2);  /* Cause: RI */\n";
                    ss << config_.indent
                       << "  cpu->cop0[12] = (psx_ri_sr & ~0x3Fu) | ((psx_ri_sr & 0x0Fu) << 2);  /* SR push */\n";
                    ss << config_.indent
                       << "  cpu->pc = (psx_ri_sr & 0x00400000u) ? 0xBFC00180u : 0x80000080u;\n";
                    ss << config_.indent << "  return; }\n";
                    break;  /* block ends at the raise; nothing after is reachable */
                }

                // Per-instruction interlock ORDER (Beetle): the branch's §1+deps+DO_LDS
                // runs at the branch PC, THEN the delay slot's at PC+4. Emit the branch
                // step FIRST (it is pure timing — does not touch GPR values, so it is
                // safe before the branch-condition capture below).
                if (cycle_per_insn)
                    emit_pre_icache(exit_branch_addr, config_.indent);
                if (cycle_per_insn)
                    emit_pre_timing(block.exit_instr.instruction, config_.indent);

                const bool slot_load = addr == block.start_addr && dsl_flush_at_.count(addr) != 0;      /* a load in the slot of the branch before */
                if (slot_load) {
                    if (precision_region_body_) ss << region_flush();
                    ss << config_.indent << fmt::format("psx_dsl_cookie = dirty_ram_ld_delay_begin(cpu, 0x{:08X}u, 0x{:08X}u);\n", runtime_pc(addr), instr);
                }
                // Register-indirect targets are resolved at the jump instruction.
                // The delay slot may overwrite the source register, so all JR/JALR
                // paths below consume this pre-delay snapshot.
                if (block.exit_instr.type == ControlFlowType::Return ||
                    block.exit_instr.type == ControlFlowType::JumpRegister ||
                    block.exit_instr.type == ControlFlowType::JumpLinkReg) {
                    const uint32_t target_rs = get_rs(block.exit_instr.instruction);
                    delay_saved_target = fmt::format("_jt_{:08X}", addr);
                    ss << config_.indent
                       << fmt::format("uint32_t {} = {};  /* latch indirect target before delay slot */\n",
                                      delay_saved_target, reg_name(target_rs));
                }

                // BLTZAL/BGEZAL test rs before writing $ra, so a branch on $ra
                // itself must see the old value. Latch the condition before the
                // link write as well as before the delay slot.
                if (block.exit_instr.type == ControlFlowType::Branch) {
                    delay_saved_cond = fmt::format("_bc_{:08X}", addr);
                    ss << config_.indent
                       << fmt::format("int {} = ({});  /* branch cond before link and delay slot */\n",
                                      delay_saved_cond,
                                      generate_branch_condition(block.exit_instr.instruction, block.exit_instr.address));
                }

                if (block.exit_instr.type == ControlFlowType::JumpLink) {
                    ss << config_.indent
                       << fmt::format("cpu->gpr[31] = 0x{:08X}u;  /* jal link before delay slot */\n",
                                      runtime_pc(addr + 8));
                } else if (block.exit_instr.type == ControlFlowType::JumpLinkReg) {
                    uint32_t rd = get_rd(block.exit_instr.instruction);
                    if (rd != 0) {
                        ss << config_.indent
                           << fmt::format("{} = 0x{:08X}u;  /* jalr link before delay slot */\n",
                                          reg_name(rd), runtime_pc(addr + 8));
                    }
                } else if (block.exit_instr.type == ControlFlowType::Branch) {
                    uint32_t branch_instr = block.exit_instr.instruction;
                    uint32_t b_opcode = (branch_instr >> 26) & 0x3F;
                    uint32_t regimm_op = (branch_instr >> 16) & 0x1F;
                    if (b_opcode == 0x01 && (regimm_op == 0x10 || regimm_op == 0x11)) {
                        ss << config_.indent
                           << fmt::format("cpu->gpr[31] = 0x{:08X}u;  /* branch-and-link before delay slot */\n",
                                          runtime_pc(addr + 8));
                    }
                }

                if (slot_load)
                    ss << config_.indent << fmt::format("dirty_ram_ld_delay_end(cpu, psx_dsl_cookie, 0x{:08X}u);\n", instr);
                if (held_load_addr != 0u && held_load_addr + 4u == addr && !writes_gpr(instr, held_load_dest))      /* the link of a call wins */
                    ss << config_.indent << fmt::format("cpu->gpr[{}] = psx_new_{};  /* load-delay writeback */\n", held_load_dest, (held_load_addr >> 2) & 1u);
                held_load_addr = 0u;
                // MIPS delay slot handling: emit delay slot instruction BEFORE branch/jump
                if (block.exit_instr.has_delay_slot) {
                    uint32_t delay_slot_addr = addr + 4;
                    auto delay_instr_opt = exe_.read_word(delay_slot_addr);

                    /* A native control transfer without its architectural delay
                     * slot is never a legal partial shard.  In particular, a
                     * page-scoped overlay capture can end with the branch at
                     * ...FFC while the slot lives at ...000 in the next page.
                     * The old code silently skipped the unavailable word and
                     * still emitted the transfer, corrupting guest state while
                     * looking like a successful native call.  Fail generation
                     * closed; the runtime interpreter remains authoritative
                     * until a capture containing the guard word is available. */
                    if (!delay_instr_opt.has_value()) {
                        throw std::runtime_error(fmt::format(
                            "cannot emit control flow at 0x{:08X}: mandatory "
                            "delay slot 0x{:08X} is outside the input image",
                            addr, delay_slot_addr));
                    }
                    {
                        uint32_t delay_instr = *delay_instr_opt;

                        // For branch-likely variants, delay slot is conditional
                        if (block.exit_instr.is_likely) {
                            ss << config_.indent << "/* delay slot (likely) - conditional execution */\n";
                            ss << config_.indent << "if (" << generate_branch_condition(block.exit_instr.instruction, block.exit_instr.address) << ") {\n";
                            ss << config_.indent << translate_instruction(delay_slot_addr, delay_instr) << "\n";
                            emit_cosim_instr(delay_slot_addr, config_.indent + config_.indent);
                            ss << config_.indent << "}\n";
                        } else {
                            // Normal delay slot - always executes.
                            // In MIPS, the branch condition is evaluated at the branch
                            // instruction (before the delay slot). If the delay slot
                            // modifies a condition register, the latch above holds the result.
                            ss << config_.indent << "/* delay slot (always executes) */\n";
                            // Delay slot's own fetch + §1+deps+DO_LDS, before its body (skipped if a load).
                            if (cycle_per_insn) emit_pre_icache(delay_slot_addr, config_.indent);
                            if (cycle_per_insn) emit_pre_timing(delay_instr, config_.indent);
                            std::string ds_emit = translate_instruction(delay_slot_addr, delay_instr);
                            auto dsl = dsl_sites_.find(delay_slot_addr);
                            if (dsl != dsl_sites_.end() &&
                                (block.exit_instr.type == ControlFlowType::Branch ||
                                 block.exit_instr.type == ControlFlowType::Jump) &&
                                redirect_delayed_write(ds_emit, dsl->second.rt,
                                                       fmt::format("psx_dsl_{:08X}", delay_slot_addr))) {
                                dsl_slot = delay_slot_addr;
                                defer_delayed_precision(ds_emit,fmt::format("psx_dsl_{:08X}",dsl_slot));
                                ss << config_.indent << fmt::format(
                                    "/* MIPS-I load delay: r{} lands after the successor's first instruction */\n",
                                    dsl->second.rt);
                            }
                            ss << ds_emit << "\n";
                            emit_cosim_instr(delay_slot_addr, config_.indent);
                        }
                    }
                }

                // Now emit the branch/jump
                if (block.exit_instr.type == ControlFlowType::Branch) {
                    // Conditional branch - use pre-captured condition if available
                    std::string condition = delay_saved_cond.empty()
                        ? generate_branch_condition(block.exit_instr.instruction, block.exit_instr.address)
                        : delay_saved_cond;
                    if (block.successors.size() == 2) {
                        ss << config_.indent << "if (" << condition << ") {\n";
                        ss << dsl_arm(block.successors[0], true);
                        ss << emit_interrupt_check(block.successors[0], config_.indent + config_.indent);
                        ss << config_.indent << config_.indent
                           << fmt::format("goto block_{:08X};  /* taken */\n", block.successors[0]);
                        ss << config_.indent << "} else {\n";
                        ss << dsl_arm(block.successors[1], true);
                        ss << emit_interrupt_check(block.successors[1], config_.indent + config_.indent);
                        ss << config_.indent << config_.indent
                           << fmt::format("goto block_{:08X};  /* not taken */\n", block.successors[1]);
                        ss << config_.indent << "}\n";
                    } else {
                        // Split-function: one or both branch targets are outside
                        // this function piece. Emit function calls for out-of-function
                        // targets to reconnect the split pieces.
                        uint32_t branch_target = block.exit_instr.target;
                        uint32_t fall_through_addr = block.exit_instr.address + 8;
                        bool target_in = cfg.blocks.count(branch_target) > 0;
                        bool fallthru_in = cfg.blocks.count(fall_through_addr) > 0;

                        ss << config_.indent << "if (" << condition << ") {\n";
                        ss << dsl_arm(branch_target, target_in);
                        if (target_in) {
                            ss << emit_interrupt_check(branch_target, config_.indent + config_.indent);
                            ss << config_.indent << config_.indent
                               << fmt::format("goto block_{:08X};  /* taken */\n", branch_target);
                        } else if (cps_enabled_) {
                            ss << emit_interrupt_check(branch_target, config_.indent + config_.indent);
                            ss << config_.indent << config_.indent
                               << fmt::format("cpu->pc = 0x{:08X}u; return;  /* CPS taken: split */\n", runtime_pc(branch_target));
                        } else if (known_functions_.count(branch_target)) {
                            ss << emit_interrupt_check(branch_target, config_.indent + config_.indent);
                            ss << emit_stale_static_guard(runtime_pc(branch_target), config_.indent + config_.indent);
                            ss << config_.indent << config_.indent
                               << fmt::format("func_{:08X}(cpu); return;  /* taken: split piece */\n", branch_target);
                        } else {
                            ss << emit_interrupt_check(branch_target, config_.indent + config_.indent);
                            ss << config_.indent << config_.indent
                               << fmt::format("call_by_address(cpu, 0x{:08X}u); return;  /* taken: split (mid-func) */\n", runtime_pc(branch_target));
                        }
                        ss << config_.indent << "} else {\n";
                        ss << dsl_arm(fall_through_addr, fallthru_in);
                        if (fallthru_in) {
                            ss << emit_interrupt_check(fall_through_addr, config_.indent + config_.indent);
                            ss << config_.indent << config_.indent
                               << fmt::format("goto block_{:08X};  /* not taken */\n", fall_through_addr);
                        } else if (cps_enabled_) {
                            ss << emit_interrupt_check(fall_through_addr, config_.indent + config_.indent);
                            ss << config_.indent << config_.indent
                               << fmt::format("cpu->pc = 0x{:08X}u; return;  /* CPS not taken: split */\n", runtime_pc(fall_through_addr));
                        } else if (known_functions_.count(fall_through_addr)) {
                            ss << emit_interrupt_check(fall_through_addr, config_.indent + config_.indent);
                            ss << emit_stale_static_guard(runtime_pc(fall_through_addr), config_.indent + config_.indent);
                            ss << config_.indent << config_.indent
                               << fmt::format("func_{:08X}(cpu); return;  /* not taken: split piece */\n", fall_through_addr);
                        } else {
                            ss << emit_interrupt_check(fall_through_addr, config_.indent + config_.indent);
                            ss << config_.indent << config_.indent
                               << fmt::format("call_by_address(cpu, 0x{:08X}u); return;  /* not taken: split (mid-func) */\n", runtime_pc(fall_through_addr));
                        }
                        ss << config_.indent << "}\n";
                    }
                } else if (block.exit_instr.type == ControlFlowType::Jump) {
                    // Unconditional jump
                    {
                        const uint32_t succ = block.successors.empty()
                            ? block.exit_instr.target : block.successors[0];
                        const std::string arm = dsl_arm(succ, !block.successors.empty());
                        if (!arm.empty()) ss << arm.substr(config_.indent.size());
                    }
                    if (!block.successors.empty()) {
                        ss << emit_interrupt_check(block.successors[0], config_.indent);
                        ss << config_.indent
                           << fmt::format("goto block_{:08X};  /* j */\n", block.successors[0]);
                    } else if (cps_enabled_ && block.exit_instr.target != 0) {
                        // CPS: out-of-function jump target — tail-transfer (the
                        // flat trampoline dispatches the split piece / mid-func).
                        ss << emit_interrupt_check(block.exit_instr.target, config_.indent);
                        ss << config_.indent
                           << fmt::format("cpu->pc = 0x{:08X}u; return;  /* CPS j: split */\n",
                                          runtime_pc(block.exit_instr.target));
                    } else if (block.exit_instr.target != 0 && known_functions_.count(block.exit_instr.target)) {
                        // Jump target is out-of-function and is a known function start
                        ss << emit_interrupt_check(block.exit_instr.target, config_.indent);
                        ss << emit_stale_static_guard(runtime_pc(block.exit_instr.target), config_.indent);
                        ss << config_.indent
                           << fmt::format("func_{:08X}(cpu); return;  /* j to split piece */\n",
                                          block.exit_instr.target);
                    } else if (block.exit_instr.target != 0) {
                        // Jump target is a mid-function address — dispatch dynamically
                        ss << emit_interrupt_check(block.exit_instr.target, config_.indent);
                        ss << config_.indent
                           << fmt::format("call_by_address(cpu, 0x{:08X}u); return;  /* j to split (mid-func) */\n",
                                          runtime_pc(block.exit_instr.target));
                    }
                } else if (block.exit_instr.type == ControlFlowType::Return) {
                    /* Return instruction.
                     *
                     * Detect "longjmp-return" pattern: if $ra was loaded from a
                     * non-$sp source anywhere in this function (e.g. RestoreState
                     * loads $ra from a save buffer via $a0), the jr $ra must set
                     * cpu->pc so the dispatch loop tail-calls to the restored
                     * address — the C `return` alone would go back to the wrong
                     * caller.  Normal functions that save/restore $ra on the $sp
                     * stack get the plain `return;`. */
                    bool ra_loaded_from_non_sp = false;
                    for (const auto& [baddr, blk] : cfg.blocks) {
                        for (uint32_t ia = blk.start_addr; ia < blk.end_addr; ia += 4) {
                            auto wopt = exe_.read_word(ia);
                            if (!wopt) continue;
                            uint32_t w = *wopt;
                            uint32_t i_op = (w >> 26) & 0x3F;
                            uint32_t i_rt = (w >> 16) & 0x1F;
                            uint32_t i_rs = (w >> 21) & 0x1F;
                            if (i_op == 0x23 && i_rt == 31 && i_rs == 4) {
                                /* lw $ra, offset($a0) — RestoreState/longjmp pattern */
                                ra_loaded_from_non_sp = true;
                                break;
                            }
                        }
                        if (ra_loaded_from_non_sp) break;
                    }
                    if(precision_region_body_)ss<<region_flush();
                    if (config_.ws_backdrop_unsquash_funcs.count(cfg.function_start)) {
                        ss << config_.indent
                           << "gte_ws_set_suppress(0);  /* widescreen: end far-backdrop un-squash (8C) */\n";
                    }
                    if (config_.data_shard_funcs.count(cfg.function_start)) {
                        // Capture finalize: fires only when this is the armed
                        // function's own return (sp/ra checked runtime-side).
                        ss << config_.indent
                           << "psx_datashard_ret(cpu);  /* data-shard: finalize capture */\n";
                    }
                    if (ra_loaded_from_non_sp) {
                        ss << emit_interrupt_check_expr(delay_saved_target, config_.indent);
                        ss << config_.indent
                           << "cpu->pc = " << delay_saved_target << "; psx_restore_state_escape(); return;"
                           << "  /* jr $ra — longjmp-return (ra loaded from non-sp) */\n";
                    } else if (cps_enabled_) {
                        // CPS: publish $ra so the flat trampoline dispatches the
                        // caller's continuation (no host C-return to nest).
                        ss << emit_interrupt_check_expr(delay_saved_target, config_.indent);
                        ss << config_.indent
                           << "cpu->pc = " << delay_saved_target << "; return;  /* CPS: jr $ra */\n";
                    } else {
                        ss << emit_interrupt_check_expr(delay_saved_target, config_.indent);
                        ss << config_.indent << "return;  /* jr $ra */\n";
                    }
                } else if (block.exit_instr.type == ControlFlowType::JumpRegister) {
                    // jr $rs — may be: BIOS call (jr $t2, t2=0xA0/0xB0/0xC0)
                    //                  or: jump table (jr $v0, v0 loaded from LW+ADDU+LUI)
                    uint32_t jr_rs = get_rs(block.exit_instr.instruction);

                    // Detect MIPS jump-table pattern by scanning backwards from jr.
                    // Handles two common patterns:
                    //   P1: lui $R,hi; addiu $R,$R,lo; addu $D,$idx,$R; lw $D,0($D)
                    //   P2: lui $R,hi;                 addu $D,$R,$idx; lw $D,off($D)
                    // table_base = lui_val + addiu_val + lw_offset
                    ExactJumpTable exact_table;
                    bool have_exact_table = resolve_exact_bounded_jump_table(
                        exe_, cfg.function_start, cfg.function_end,
                        block.exit_instr.address, jr_rs, exact_table,
                        ram_to_rom, cfg.producer_lo, cfg.producer_hi);
                    // Not a table: a computed-stride entry into an unrolled
                    // run (Duff's device — the decompressor copy loops). Same
                    // switch shape; the CPS default keeps every other target.
                    if (!have_exact_table) {
                        have_exact_table = resolve_computed_stride_jump(
                            exe_, cfg.function_start, cfg.function_end,
                            block.exit_instr.address, jr_rs, exact_table,
                            ram_to_rom);
                    }
                    // Nor a bounded table: an in-function pointer table
                    // indexed by a stored, unchecked offset (a decoder's
                    // state dispatch). Extent from the table's own layout.
                    if (!have_exact_table) {
                        have_exact_table = resolve_self_limited_jump_table(
                            exe_, cfg.function_start, cfg.function_end,
                            block.exit_instr.address, jr_rs, exact_table,
                            ram_to_rom);
                    }
                    uint32_t table_base = have_exact_table
                        ? exact_table.table_base : 0u;
                    uint32_t table_count = have_exact_table
                        ? exact_table.table_count : 0u;
                    // If we found a valid table, read entries and emit switch.
                    // table_base may be a RAM address (BIOS shell code copies
                    // ROM 0xBFC18000+ to RAM 0x80030000+).  Translate to ROM
                    // so exe_.read_word() can read the data, and translate each
                    // entry so it matches cfg.blocks / extra_labels_ (ROM space).
                    bool emitted_switch = false;
                    if (table_base != 0 && table_count > 0) {
                        uint32_t rom_table_base = ram_to_rom(table_base, exe_);
                        std::set<uint32_t>    seen;
                        std::vector<std::pair<uint32_t,uint32_t>> targets; // {runtime_addr, rom_addr}
                        for (const auto& [runtime_addr, rom_addr] :
                             exact_table.targets) {
                            // A case value is the PC the jr reaches. A value
                            // in another segment than this body's reaches the
                            // same bytes as another code identity (§5.4): it
                            // is left to the default tail-transfer, which
                            // dispatches it with its full PC, instead of
                            // continuing here with this segment's PCs.
                            if (foreign_segment_case(runtime_addr, rom_addr)) continue;
                            if (seen.insert(rom_addr).second &&
                                (cfg.blocks.count(rom_addr) || extra_labels_.count(rom_addr))) {
                                targets.push_back({runtime_addr, rom_addr});
                            }
                        }
                        if (!targets.empty()) {
                            if (exact_table.stride != 0u) {
                                ss << config_.indent << fmt::format(
                                    "/* computed-stride jump into unrolled run 0x{:08X} (rom 0x{:08X}), stride {}, {} entries */\n",
                                    table_base, rom_table_base, exact_table.stride, table_count);
                            } else if (exact_table.self_limited) {
                                ss << config_.indent << fmt::format(
                                    "/* self-limited jump table 0x{:08X} (rom 0x{:08X}), {} entries, unchecked index */\n",
                                    table_base, rom_table_base, table_count);
                            } else {
                                ss << config_.indent << fmt::format("/* jump table 0x{:08X} (rom 0x{:08X}), {} entries */\n",
                                                                    table_base, rom_table_base, table_count);
                            }
                            ss << config_.indent << fmt::format("switch ({}) {{\n", delay_saved_target);
                            for (auto& [rt, rom] : targets) {
                                if (partial_block_cycle_count(rom, cfg) != 0) {
                                    ss << config_.indent << fmt::format("    case 0x{:08X}u:\n", rt);
                                    ss << emit_interrupt_check(rom, config_.indent + "        ");
                                    ss << emit_mid_block_cycle_charge(rom, cfg, config_.indent + "        ");
                                    ss << config_.indent << fmt::format("        goto block_{:08X};\n", rom);
                                } else {
                                    ss << config_.indent << fmt::format("    case 0x{:08X}u:\n", rt);
                                    ss << emit_interrupt_check(rom, config_.indent + "        ");
                                    ss << config_.indent << fmt::format("        goto block_{:08X};\n", rom);
                                }
                            }
                            if (cps_enabled_) {
                                ss << config_.indent << "    default:\n";
                                ss << emit_interrupt_check_expr(delay_saved_target, config_.indent + "        ");
                                ss << config_.indent << "        cpu->pc = " << delay_saved_target
                                   << "; return;  /* CPS: jr table miss — tail-transfer */\n";
                            } else {
                                ss << config_.indent << "    default:\n";
                                ss << emit_interrupt_check_expr(delay_saved_target, config_.indent + "        ");
                                ss << config_.indent << "        call_by_address(cpu, " << delay_saved_target << "); return;\n";
                            }
                            ss << config_.indent << "}\n";
                            emitted_switch = true;
                        }
                    }
                    if (!emitted_switch) {
                        if (cps_enabled_) {
                            // CPS: indirect jump / BIOS-call gate — tail-transfer
                            // to the target (the flat trampoline dispatches it).
                            ss << emit_interrupt_check_expr(delay_saved_target, config_.indent);
                            ss << config_.indent << fmt::format("cpu->pc = {}; return;  /* CPS: jr {} */\n",
                                                                delay_saved_target, reg_name(jr_rs));
                        } else {
                            // BIOS call or unrecognised indirect jump
                            ss << emit_interrupt_check_expr(delay_saved_target, config_.indent);
                            ss << config_.indent << fmt::format("call_by_address(cpu, {});  /* jr {} */\n",
                                                                delay_saved_target, reg_name(jr_rs));
                            ss << config_.indent << "return;\n";
                        }
                    }
                } else if (block.exit_instr.type == ControlFlowType::JumpLink) {
                    uint32_t target   = block.exit_instr.target;
                    uint32_t cont_addr = block.exit_instr.address + 8;
                    if (cps_enabled_) {
                        // CPS: tail-transfer to the callee. Set $ra to the
                        // return point and register it as a dispatchable
                        // continuation; the callee's jr $ra publishes cpu->pc =
                        // $ra and the flat trampoline dispatches back into this
                        // function's entry-switch. No host nesting.
                        // Only register a LOCAL switch case when the return PC
                        // lives in this piece (has a block label). When the
                        // delay/return was split out, successors is empty — the
                        // mid-function pre-pass promotes addr+8 to its own
                        // dispatch entry (do not emit goto block_<foreign>).
                        if (!block.successors.empty()) {
                            cps_cur_continuations_.push_back(cont_addr);
                        }
                        ss << emit_call_observe(fmt::format("0x{:08X}u", runtime_pc(target)),
                                                block.exit_instr.address);
                        ss << emit_interrupt_check(target, config_.indent);
                        ss << config_.indent << fmt::format("cpu->pc = 0x{:08X}u;\n", runtime_pc(target));
                        if (native_tail_signature_ && !native_tail_caller_.empty() && !config_.overlay_mode && known_functions_.count(target)) {
                            // The old body boundary ends its automatic cycle
                            // guards before the owner may admit another body.
                            // A guaranteed tail return cannot leave those
                            // cleanup lifetimes active, even after a manual flush.
                            ss << "#if defined(PSX_NATIVE_TAIL_CHAINS) && PSX_NATIVE_TAIL_CHAINS && !defined(PSX_OVERLAY_DLL_BUILD)\n";
                            ss << config_.indent << fmt::format(
                                "_psx_native_tail_pc = 0x{:08X}u;\n", runtime_pc(target));
                            ss << config_.indent << fmt::format(
                                "_psx_native_tail_body = func_{:08X};\n", target);
                            ss << config_.indent << "goto psx_native_tail_transfer;\n#endif\n";
                        }
                        ss << config_.indent << fmt::format("return;  /* CPS jal -> 0x{:08X} */\n", runtime_pc(target));
                    } else {
                    // Function call (jal).  The call contract (Bug D family)
                    // guards the continuation: it may only run if the guest
                    // actually returned here with the caller's $sp.
                    ss << emit_call_observe(fmt::format("0x{:08X}u", runtime_pc(target)),
                                            block.exit_instr.address);
                    ss << config_.indent << "{ uint32_t _csp = cpu->gpr[29];\n";
                    ss << emit_interrupt_check(target, config_.indent);
                    if (known_functions_.count(target) > 0) {
                        ss << config_.indent << fmt::format(
                            "if (psx_game_text_native_ok(0x{:08X}u)) {{ func_{:08X}(cpu);  /* jal */\n",
                            runtime_pc(target), target);
                        ss << config_.indent << fmt::format(
                            "if (psx_call_contract(cpu, 0x{:08X}u, _csp)) return;\n", runtime_pc(addr + 8));
                        ss << config_.indent << fmt::format(
                            "}} else {{ call_by_address(cpu, 0x{:08X}u);  /* jal: stale-static guard */\n", runtime_pc(target));
                        ss << config_.indent << "if (g_psx_call_bail) return; (void)_csp; } }\n";
                    } else {
                        ss << config_.indent << fmt::format("call_by_address(cpu, 0x{:08X}u);  /* external jal */\n", runtime_pc(target));
                        /* psx_dispatch_call validated the (ra, sp) contract;
                         * only propagate an active bail unwind here. */
                        ss << config_.indent << "if (g_psx_call_bail) return; (void)_csp; }\n";
                    }
                    if (!block.successors.empty()) {
                        ss << config_.indent
                           << fmt::format("goto block_{:08X};  /* continue after call */\n", block.successors[0]);
                    } else {
                        // Split-function: JAL continuation is outside this function piece.
                        // Tail-call to the continuation piece (at exit_addr + 8, past delay slot).
                        if (known_functions_.count(cont_addr)) {
                            ss << emit_stale_static_guard(runtime_pc(cont_addr), config_.indent);
                            ss << config_.indent
                               << fmt::format("func_{:08X}(cpu); return;  /* jal cont: split piece */\n", cont_addr);
                        } else {
                            ss << config_.indent
                               << fmt::format("call_by_address(cpu, 0x{:08X}u); return;  /* jal cont: split */\n", runtime_pc(cont_addr));
                        }
                    }
                    }
                } else if (block.exit_instr.type == ControlFlowType::JumpLinkReg) {
                    // Register indirect call (jalr $rs, $rd) — call function at rs, return to rd
                    uint32_t rs = get_rs(block.exit_instr.instruction);
                    uint32_t cont_addr = block.exit_instr.address + 8;

                    if (cps_enabled_) {
                        // The target and link were committed before the delay
                        // slot above. Register a local continuation only when
                        // the return PC is in this piece (see jal).
                        if (!block.successors.empty()) {
                            cps_cur_continuations_.push_back(cont_addr);
                        }
                        if (get_rd(block.exit_instr.instruction) == 31u)
                            ss << emit_call_observe(delay_saved_target, block.exit_instr.address);
                        ss << emit_interrupt_check_expr(delay_saved_target, config_.indent);
                        ss << config_.indent << "cpu->pc = " << delay_saved_target
                           << "; return;  /* CPS jalr */\n";
                    } else {
                    // Dispatch the pre-delay latched indirect target.
                    // Dispatch indirect call — target is a runtime register value
                    if (get_rd(block.exit_instr.instruction) == 31u)
                        ss << emit_call_observe(delay_saved_target, block.exit_instr.address);
                    ss << emit_interrupt_check_expr(delay_saved_target, config_.indent);
                    ss << config_.indent << fmt::format("call_by_address(cpu, {});  /* jalr {} */\n",
                                                        delay_saved_target, reg_name(rs));
                    /* psx_dispatch_call validated the (ra, sp) contract;
                     * only propagate an active bail unwind here. */
                    ss << config_.indent << "if (g_psx_call_bail) return;\n";

                    // Continue to successor block (instruction at return address)
                    if (!block.successors.empty()) {
                        ss << config_.indent
                           << fmt::format("goto block_{:08X};  /* continue after jalr */\n",
                                          block.successors[0]);
                    } else {
                        // Split-function: JALR continuation is outside this function piece.
                        if (known_functions_.count(cont_addr)) {
                            ss << emit_stale_static_guard(runtime_pc(cont_addr), config_.indent);
                            ss << config_.indent
                               << fmt::format("func_{:08X}(cpu); return;  /* jalr cont: split piece */\n", cont_addr);
                        } else {
                            ss << config_.indent
                               << fmt::format("call_by_address(cpu, 0x{:08X}u); return;  /* jalr cont: split */\n", runtime_pc(cont_addr));
                        }
                    }
                    }
                }
            }
        }

        if (zero_run_end != 0u) {
            // The run leader above went through the normal path; its followers
            // are emitted as one loop making the same per-word calls.
            emit_zero_run_followers(addr + 4u, zero_run_end);
            addr = zero_run_end;
            zero_run_end = 0u;
            continue;
        }

        addr += 4;
    }

    // If no explicit control flow, fall through to the next block. When a
    // CFG split or mid-function seed split placed the next instruction behind
    // a C label/function boundary, preserve the physical fall-through without
    // consuming an interrupt/cooldown check at the artificial boundary.
    if (block.exit_instr.type == ControlFlowType::None && !block.successors.empty()) {
        if(precision_region_body_) {
            auto state=precision_region_state_;
            const auto at=precision_region_plan_.entry.find(block.successors[0]);
            for(unsigned r=1;r<32;++r)if(at!=precision_region_plan_.entry.end() && at->second[r]==state[r])state[r]={};
            bool any=false;for(unsigned r=1;r<32;++r)any|=state[r].known;
            if(any)ss<<config_.indent<<region_materializer(state)<<"(cpu);\n";
        }
        ss << config_.indent << precision_operation_receipt_;
        ss << config_.indent << fmt::format("/* fall through to block_{:08X} */\n",
                                           block.successors[0]);
    } else if (block.exit_instr.type == ControlFlowType::None) {
        uint32_t next_addr = block.end_addr + 4;
        if (known_functions_.count(next_addr) > 0) {
            if(precision_region_body_)ss<<region_flush();
            ss << config_.indent << precision_operation_receipt_;
            ss << emit_stale_static_guard(runtime_pc(next_addr), config_.indent);
            ss << config_.indent
               << fmt::format("func_{:08X}(cpu); return;  /* fallthrough to split piece */\n",
                              next_addr);
        } else if (cps_enabled_) {
            // Unit-edge fall-through with no known successor function (e.g. a
            // partial overlay capture). Falling off the body would leave
            // cpu->pc == 0 (the continuation-entry prologue cleared it), which
            // the trampoline reads as a normal guest exit — a silent shutdown.
            // Publish the PC so dispatch can route it instead.
            ss << emit_interrupt_check(next_addr, config_.indent);
            ss << config_.indent
               << fmt::format("cpu->pc = 0x{:08X}u; return;  /* CPS fallthrough past unit edge */\n",
                              runtime_pc(next_addr));
        } else {
            ss << emit_interrupt_check(next_addr, config_.indent);
        }
    }

    return ss.str();
}

void CodeGenerator::prepare_precision_dataflow(const ControlFlowGraph& cfg) {
    precision_dead_alu_.clear();
    precision_elided_alu_.clear();
    std::set<uint32_t> delay_slots;
    for (const auto& [_, b] : cfg.blocks)
        if (b.exit_instr.has_delay_slot) delay_slots.insert(b.exit_instr.address + 4u);
    std::vector<PgxpFlowBlock> flow;
    for (const auto& [address, b] : cfg.blocks) {
        PgxpFlowBlock f{address, {}, b.successors};
        const auto kind = b.exit_instr.type;
        f.boundary = b.is_exit || kind == ControlFlowType::JumpLink ||
            kind == ControlFlowType::JumpLinkReg || kind == ControlFlowType::JumpRegister ||
            kind == ControlFlowType::Return || kind == ControlFlowType::Exception;
        // The discovery graph stores only in-function edges. An omitted tail
        // target is still an observable caller boundary on that branch arm.
        if (kind == ControlFlowType::Branch)
            f.successors = {b.exit_instr.target, b.exit_instr.address + 8u};
        else if (kind == ControlFlowType::Jump)
            f.successors = {b.exit_instr.target};
        else if (kind == ControlFlowType::None)
            f.successors = {b.end_addr + 4u};
        uint32_t end = b.end_addr;
        if (b.exit_instr.has_delay_slot) end = std::max(end, b.exit_instr.address + 4u);
        if (end < address || end - address > 0x40000u) return;
        for (uint32_t pc = address; pc <= end; pc += 4u) {
            const auto word = exe_.read_word(pc);
            if (!word) return;
            PgxpFlowInstruction i{pc, *word};
            i.removable = !delay_slots.count(pc);
            i.opaque = extra_labels_.count(pc) || dsl_sites_.count(pc) || dsl_flush_at_.count(pc) || !mod_instruction_call(pc, *word).empty() ||
                find_mod_immediate_site(pc, *word) || !draw_distance_clamp_prefix(pc, *word).empty();
            const auto effect = pgxp_flow_effect(*word);
            if (effect.pure_alu && !i.opaque) {
                const auto text = translate_instruction_core(pc, *word);
                // Special widescreen/mod emissions are not the decoded ALU.
                i.opaque = text.find("psx_") != std::string::npos || text.find("gte_") != std::string::npos;
            }
            // Keep both sides of a load-delay pair opaque. Its register value
            // writeback is deliberately reordered by the maintained emitter.
            const uint32_t op = *word >> 26, rt = (*word >> 16) & 31u;
            if (rt && op >= 0x20 && op <= 0x26) {
                if (const auto next = exe_.read_word(pc + 4u)) {
                    if (pgxp_flow_effect(*next).uses & (UINT64_C(1) << rt)) {
                        i.opaque = true;
                        f.instructions.push_back(i);
                        if (pc + 4u <= end) {
                            f.instructions.push_back({pc + 4u, *next, true, false});
                            pc += 4u;
                        }
                        continue;
                    }
                }
            }
            f.instructions.push_back(i);
        }
        flow.push_back(std::move(f));
    }
    precision_dead_alu_ = pgxp_dead_alu_flow(flow);
    std::map<uint32_t, unsigned> occurrences;
    for (const auto& block : flow)
        for (const auto& instruction : block.instructions) ++occurrences[instruction.address];
    for (const auto& [pc, count] : occurrences)
        if (count != 1u) precision_dead_alu_.erase(pc);
    precision_elided_alu_ = pgxp_elided_alu_flow(flow, precision_dead_alu_);
}

bool CodeGenerator::func_has_screen_extent_cull(const ControlFlowGraph& cfg) const {
    // The GTE trivial-reject pairs a width compare (slti/sltiu, immediate from
    // the per-game W set) with a height compare (immediate from the H set) in
    // the same function. Presence of both is the signature of a screen-extent
    // render funnel; a lone width compare elsewhere (rare) is left alone.
    // Shared scan (ws_cull_detect.h) so every backend derives one verdict.
    bool has_x = false, has_y = false;
    for (uint32_t block_addr : cfg.block_order) {
        const BasicBlock& block = cfg.blocks.at(block_addr);
        for (uint32_t a = block.start_addr; a <= block.end_addr; a += 4) {
            auto io = exe_.read_word(a);
            if (!io.has_value()) continue;
            uint32_t in = *io;
            uint32_t op = in >> 26;
            if (op != 0x0Au && op != 0x0Bu) continue;  // not slti/sltiu
            uint32_t im = in & 0xFFFFu;
            if (psx_ws_cull_imm_in(im, config_.ws_cull_w_imms.data(),
                                   (int)config_.ws_cull_w_imms.size())) has_x = true;
            else if (psx_ws_cull_imm_in(im, config_.ws_cull_h_imms.data(),
                                        (int)config_.ws_cull_h_imms.size())) has_y = true;
            if (has_x && has_y) return true;
        }
    }
    return false;
}

int CodeGenerator::detect_cull_bltz_sites(const ControlFlowGraph& cfg) {
    // Populate ws_cull_bltz_pcs_ with the function's LEFT-edge funnel bltz
    // addresses (ws_cull_detect.h idioms 2/3). Only meaningful when the
    // function already qualified (ws_auto_cull_func_). Build a contiguous word
    // image over the function range (same approach as detect_backdrop_windows)
    // so the structural classifier sees cross-block context.
    ws_cull_bltz_pcs_.clear();
    if (!ws_auto_cull_func_) return 0;
    uint32_t lo = cfg.function_start, hi = cfg.function_end;
    if (hi <= lo || (hi - lo) > 0x40000u) return 0;   // sanity bound
    std::vector<uint32_t> words;
    words.reserve((hi - lo) / 4u);
    for (uint32_t a = lo; a < hi; a += 4) {
        auto io = exe_.read_word(a);
        words.push_back(io.has_value() ? *io : 0u);
    }
    int n = (int)words.size();
    for (int i = 0; i < n; i++)
        if (psx_ws_cull_bltz_here(words.data(), n, i,
                                  config_.ws_cull_w_imms.data(),
                                  (int)config_.ws_cull_w_imms.size()))
            ws_cull_bltz_pcs_.insert(lo + (uint32_t)i * 4u);
    return (int)ws_cull_bltz_pcs_.size();
}

int CodeGenerator::detect_backdrop_windows(const ControlFlowGraph& cfg) {
    // Always clear so a stale map from the previous function can never leak.
    ws_backdrop_sites_.clear();
    if (!config_.ws_auto_backdrop_preload) return 0;

    // Build a contiguous word image of the whole function range so the shared
    // detector's absolute-PC math (base_pc + i*4) lands on real addresses; any
    // non-code gap (jump table / constant pool) simply never matches the
    // invariant and is harmless. base_pc = function_start.
    uint32_t lo = cfg.function_start, hi = cfg.function_end;
    if (hi <= lo || (hi - lo) > 0x40000u) return 0;   // sanity bound
    std::vector<uint32_t> words;
    words.reserve((hi - lo) / 4u);
    for (uint32_t a = lo; a < hi; a += 4) {
        auto io = exe_.read_word(a);
        words.push_back(io.has_value() ? *io : 0u);
    }

    WsBackdropSite sites[64];
    int ns = psx_ws_find_backdrop_windows(words.data(), (int)words.size(), lo,
                                          sites, 64);
    for (int i = 0; i < ns; i++)
        ws_backdrop_sites_[sites[i].pc] = { sites[i].kind, sites[i].window_cols };
    return ns;
}

GeneratedFunction CodeGenerator::generate_function(
    const Function& func,
    const ControlFlowGraph& cfg,
    const std::string& fallthrough_name) {

    GeneratedFunction result;
    result.function_name = func.name;
    native_tail_caller_ = func.name;
    native_tail_signature_ = true;
    {
        std::string sig;
        if (config_.hot_funcs.count(func.start_addr)) {
            sig += "#if defined(__GNUC__) || defined(__clang__)\n"
                   "__attribute__((hot))\n"
                   "#endif\n";
        }
        sig += fmt::format("void {}(CPUState* cpu)", func.name);
        result.signature = std::move(sig);
    }

    // Widescreen auto cull (gated): detect the screen-extent reject signature so
    // translate_instruction widens this function's width compares. Cleared for
    // every function so it never leaks across functions. The LEFT-edge funnel
    // bltz sites (signed idioms) are classified alongside.
    ws_auto_cull_func_ = config_.ws_auto_screen_x_cull &&
                         func_has_screen_extent_cull(cfg);
    detect_cull_bltz_sites(cfg);

    // Widescreen backdrop preload (gated): detect each scrolling-backdrop column
    // window so translate_instruction rewrites its START/END finalize. Cleared +
    // repopulated per function so sites never leak across functions.
    {
        int bd_windows = detect_backdrop_windows(cfg);
        if (bd_windows > 0)
            fmt::print("  [ws backdrop] {} site(s) in {} (0x{:08X})\n",
                       bd_windows, func.name, func.start_addr);
    }

    // Pre-scan: find jump table targets that land mid-block (not a block boundary).
    // These need inline labels so goto statements in the switch can reach them.
    // Must run BEFORE translating blocks (translate_basic_block reads extra_labels_).
    extra_labels_.clear();
    std::map<uint32_t, std::vector<uint32_t>> jr_table_edges;
    scan_jr_tables(cfg, jr_table_edges);
    scan_delay_slot_loads(cfg);
    prepare_precision_dataflow(cfg);

    // CPS (§25): collect this function's continuations (call return points) as
    // blocks are translated, so the entry-switch below can route a dispatched
    // continuation address into the right block.
    cps_cur_continuations_.clear();

    // Translate blocks into a temp buffer first: the CPS entry-switch is emitted
    // at the top (before the entry hooks) and must know every continuation.
    std::stringstream blocks_ss;
    for (uint32_t block_addr : cfg.block_order) {
        const BasicBlock& block = cfg.blocks.at(block_addr);
        blocks_ss << "\n" << translate_basic_block(block, cfg);
    }

    std::string private_blocks, private_fallthrough_receipt;
    precision_region_owner_=func.name+"_precision";
    precision_region_materializers_.clear();
    prepare_precision_regions(cfg);
    // Inline mid-block jump-table entries and local cycle accumulators need a
    // separate receipt for every entrance; retain the full canonical function.
    const bool regions=cps_enabled_ && !config_.overlay_mode && extra_labels_.empty() &&
        !config_.load_charge_batch_funcs.count(func.start_addr) && precision_region_plan_.definitions;
    if(regions) {
        precision_region_body_=true;
        for(uint32_t pc:cfg.block_order)private_blocks+="\n"+translate_basic_block(cfg.blocks.at(pc),cfg);
        private_fallthrough_receipt=region_flush();
        precision_region_body_=false;
        // Private labels remain under this exact native owner. Cold helper
        // entries skip consumed function hooks AND the already-serviced edge.
        for(size_t at=0;(at=private_blocks.find("block_",at))!=std::string::npos;) {
            const bool label=at+14u<=private_blocks.size() &&
                private_blocks.substr(at+6u,8u).find_first_not_of("0123456789ABCDEF")==std::string::npos;
            if(!label){at+=6;continue;} // Never rename psx_block_edge_materialize.
            if(at>=10 && private_blocks.substr(at-10,10)=="canonical_") {
                private_blocks.erase(at-10,10);at+=14;
            } else {private_blocks.insert(at,"precision_");at+=24;}
        }
    }

    std::string canonical_blocks;
    if(regions) {
        // The cold owner has an explicit block entry argument, just like an
        // alias body. Reuse that maintained CPS policy: publish a JAL target
        // back to the flat owner instead of promising an incompatible musttail.
        const bool saved_tail_signature=native_tail_signature_;
        native_tail_signature_=false;
        for(uint32_t pc:cfg.block_order)canonical_blocks+="\n"+translate_basic_block(cfg.blocks.at(pc),cfg);
        native_tail_signature_=saved_tail_signature;
    }
    const std::string region_condition="defined(PSX_PGXP) && PSX_PGXP && defined(PSX_ENABLE_BLOCK_CYCLES) && defined(PSX_PGXP_DEMAND_REGIONS) && PSX_PGXP_DEMAND_REGIONS && defined(PSX_NATIVE_CPU_SPANS) && PSX_NATIVE_CPU_SPANS && defined(PSX_OBSERVATION_TIME) && PSX_OBSERVATION_TIME && !defined(PSX_COSIM) && !defined(PSX_OVERLAY_DLL_BUILD)";

    // FAITHFUL RE-ENTRY — every basic-block leader is a dispatchable continuation
    // (MMX6 boot-wedge class B, resume PC 0x8005B07C). psx_check_interrupts_at is
    // emitted at EVERY block leader, so ANY leader can be published as an async-RFE
    // / interp-handoff interrupt-resume PC. The compiled top-level trampoline can
    // only re-enter a function at a registered continuation; a leader that is only
    // an interrupt-resume point (not a CPS jal-return) was NOT registered, so a
    // mid-function resume PC missed dispatch and the top loop read pc=0 =
    // "execution completed" abnormal exit. Game functions keep ALL guest state
    // canonical in cpu->gpr[]/RAM (no cross-block C-locals), so entering at
    // block_LEADER from a fresh call reconstructs identical state to normal flow.
    // Register every leader (the jal/jalr call-returns pushed during translation
    // above are a subset, deduped by `seen`/the owner map). Entry block runs from
    // the top (cpu->pc==0) and is dispatched as a function entry, so skip it.
    if (cps_enabled_) {
        for (uint32_t block_addr : cfg.block_order) {
            if (block_addr == func.start_addr) continue;
            cps_cur_continuations_.push_back(block_addr);
        }
    }

    std::stringstream body_ss;
    const bool native_tail_scope = blocks_ss.str().find("goto psx_native_tail_transfer;") != std::string::npos ||
        private_blocks.find("goto psx_native_tail_transfer;") != std::string::npos;
    body_ss << "{\n";
    if (native_tail_scope) {
        body_ss << "#if defined(PSX_NATIVE_TAIL_CHAINS) && PSX_NATIVE_TAIL_CHAINS && !defined(PSX_OVERLAY_DLL_BUILD)\n"
                << config_.indent << "uint32_t _psx_native_tail_pc = 0;\n"
                << config_.indent << "PsxNativeTailBody _psx_native_tail_body = 0;\n"
                << config_.indent << "{  /* execution scope: automatic cycle cleanup ends before transfer */\n"
                << "#endif\n";
    }
    body_ss << "#if defined(PSX_ENABLE_BLOCK_CYCLES) && "
               "(defined(__GNUC__) || defined(__clang__))\n"
            << config_.indent
            << "__attribute__((cleanup(psx_cyc_bb_defer_cleanup))) "
               "int _psx_cyc_bb_guard = 1;\n"
            << config_.indent << "psx_cyc_bb_defer_begin();\n";
    // Declare local-acc AFTER bb_guard so cleanup runs local_end first
    // (publish), then bb_defer_end (flush). Gated VLC leaves only.
    if (config_.load_charge_batch_funcs.count(func.start_addr)) {
        body_ss << config_.indent << "uint32_t _psx_lc_acc = 0;\n"
                << config_.indent
                << "__attribute__((cleanup(psx_cyc_local_cleanup))) "
                   "uint32_t *_psx_lc_guard = &_psx_lc_acc;\n"
                << config_.indent << "psx_cyc_local_begin(&_psx_lc_acc);\n";
    }
    body_ss << "#endif\n";
    body_ss << dsl_decls();

    // CPS entry-switch: when the unified flat trampoline dispatches a
    // continuation address (a callee published cpu->pc = $ra back to us), route
    // into the owning block. Emitted BEFORE the entry hooks so a continuation
    // re-entry bypasses debug_server_log_call_entry / widescreen entry hooks
    // (those must run only on a true function entry, cpu->pc == 0).
    // Overlay mode must emit the cpu->pc guard even when the continuation set
    // is EMPTY: a range re-entry can still request an interior PC of a
    // single-block function, and without the guard the body runs from its top
    // regardless of the requested PC — the same corrupting-fall-through this
    // switch's fail-closed default exists to prevent.
    if (cps_enabled_ && (!cps_cur_continuations_.empty() || config_.overlay_mode)) {
        std::set<uint32_t> seen;
        body_ss << config_.indent << "if (cpu->pc != 0u) {\n";
        body_ss << config_.indent << "    uint32_t _cont = cpu->pc; cpu->pc = 0;\n";
        body_ss << config_.indent << "    switch (_cont) {\n";
        for (uint32_t c : cps_cur_continuations_) {
            if (!seen.insert(c).second) continue;
            // The key is the PC the trampoline hands back (cpu->pc), so it
            // is a runtime PC; the label is the compile identity (§5.2).
            if(regions) {
                body_ss<<"#if "<<region_condition<<"\n";
                if(precision_region_plan_.roots.count(c) && cfg.blocks.count(c)) {
                    body_ss<<config_.indent<<fmt::format("        case 0x{:08X}u: ",runtime_pc(c));
                    if(precision_geometry_control_||precision_geometry_scratch_)body_ss<<fmt::format(
                        "if(!{}(cpu,0x{:08X}u)) {{ {}_canonical(cpu,_cont); return; }} ",
                        precision_geometry_guard_,runtime_pc(c),precision_region_owner_);
                    if(precision_geometry_control_)body_ss<<"pgxp_native_clobber(cpu,0xA0000000u,0u); ";
                    body_ss<<fmt::format("goto precision_block_{:08X};\n",c);
                }
                else
                    body_ss<<config_.indent<<fmt::format("        case 0x{:08X}u: {}_canonical(cpu,_cont); return;\n",runtime_pc(c),precision_region_owner_);
                body_ss<<"#else\n";
            }
            if (partial_block_cycle_count(c, cfg) != 0) {
                body_ss << config_.indent << fmt::format("        case 0x{:08X}u:\n", runtime_pc(c));
                body_ss << emit_mid_block_cycle_charge(c, cfg, config_.indent + "            ");
                body_ss << config_.indent << fmt::format("            goto block_{:08X};\n", c);
            } else {
                body_ss << config_.indent
                        << fmt::format("        case 0x{:08X}u: goto block_{:08X};\n", runtime_pc(c), c);
            }
            if(regions)body_ss<<"#endif\n";
            cps_continuation_owner_[c] = func.start_addr;
        }
        if (config_.overlay_mode) {
            // Overlay functions: FAIL CLOSED on a foreign interior entry (the
            // Tomba/Tomba2 native-overlay "blue screen" wedge). Entry at the true
            // prologue (cpu->pc == start_addr) runs from the top. Any OTHER non-zero
            // _cont is a foreign interior entry (a range-ownership mismatch routed a
            // PC this function does not own into it). The old `default: break` ran
            // the function FROM ITS TOP -- corrupting shared CPU/RAM state and
            // wedging. Instead restore the requested PC and signal the overlay
            // dispatch to route it to the sanctioned dirty-RAM interpreter
            // (psx_native_bad_entry). NEVER run from the top.
            if (seen.insert(func.start_addr).second) {
                body_ss << config_.indent
                        << fmt::format("        case 0x{:08X}u: break;  /* entry at prologue */\n",
                                       runtime_pc(func.start_addr));
            }
            body_ss << config_.indent
                    << fmt::format("        default: cpu->pc = _cont; "
                                   "psx_native_bad_entry(cpu, 0x{:08X}u, _cont); return;\n",
                                   func.start_addr);
        } else {
            // Static (BIOS/boot-EXE) functions keep the legacy fall-through: the
            // generated static trampoline does not consume the bad-entry signal,
            // and static ranges are discovered once with no overlay multi-variant
            // ownership ambiguity. (The fail-closed default is overlay-scoped.)
            body_ss << config_.indent << "        default: break;\n";
        }
        body_ss << config_.indent << "    }\n";
        body_ss << config_.indent << "}\n";
    }

    body_ss << config_.indent
            << fmt::format("debug_server_log_call_entry(0x{:08X}u);\n",
                          func.start_addr);
    {
        // The hook's first argument is the PC its hand-timed body is based
        // at: load_accel.c derives fetch tags, store-PC stamps and interrupt
        // resume PCs from it, so it is a runtime PC (§5.2). That body charges
        // cached line-leader fetches only, so an uncached code segment runs
        // the compiled instructions instead (each charged per §5.6).
        const auto vq = config_.vsync_query_hle_funcs.find(func.start_addr);
        const uint32_t vq_pc = runtime_pc(func.start_addr);
        if (vq != config_.vsync_query_hle_funcs.end() && !psx_fetch_uncached(vq_pc)) {
            body_ss << config_.indent
                    << fmt::format(
                        "if (psx_vsync_query_hle_enter(cpu, 0x{:08X}u, 0x{:08X}u, "
                        "0x{:08X}u, 0x{:08X}u, 0x{:08X}u)) return;"
                        "  /* load accel: cycle-faithful VSync(-1) query */\n",
                        vq_pc, vq->second[0], vq->second[1],
                        vq->second[2], vq->second[3]);
        }
    }
    if (config_.data_shard_funcs.count(func.start_addr)) {
        // Data-shard hook (docs/DATA_SHARDS.md): on a verified shard hit the
        // runtime applies the recorded effect, credits the recorded cycles,
        // publishes pc=$ra and we return without executing the body. Otherwise
        // it arms the capture recorder and the body runs natively.
        body_ss << config_.indent
                << fmt::format("if (psx_datashard_enter(cpu, 0x{:08X}u)) return;"
                               "  /* data-shard: replay or arm capture */\n",
                               func.start_addr);
    }
    if (config_.mod_function_entry_funcs.count(func.start_addr)) {
        body_ss << config_.indent
                << fmt::format(
                       "if (psx_mod_function_entry(cpu, 0x{:08X}u)) return;"
                       "  /* trusted opt-in game-mod hook */\n"
                       "    if (psx_mod_try_function_replacement(cpu, 0x{:08X}u)) return;\n",
                       func.start_addr, func.start_addr);
    }
    if (config_.ws_sprite_tag_funcs.count(func.start_addr)) {
        body_ss << config_.indent
                << "psx_ws_sprite_tag(cpu);  /* widescreen: record prim ($a0) + anchor */\n";
    }
    if (config_.ws_bg2d_init_func == func.start_addr) {
        body_ss << config_.indent
                << "psx_ws_mmx6_bg_stage_init();  /* widescreen: invalidate stale reveal at stage BG init */\n";
    }
    if (config_.ws_backdrop_unsquash_funcs.count(func.start_addr)) {
        body_ss << config_.indent
                << "gte_ws_set_suppress(1);  /* widescreen: un-squash far backdrop (8C) */\n";
    }

    // Add function comment
    if (config_.emit_comments) {
        body_ss << config_.indent
                << fmt::format("/* Address: 0x{:08X}, Size: {} bytes, Blocks: {} */\n",
                              func.start_addr, func.size, cfg.blocks.size());
    }

    if(regions) {
        body_ss<<"#if "<<region_condition<<"\n";
        if(precision_geometry_control_||precision_geometry_scratch_)body_ss<<config_.indent<<fmt::format(
            "if(!{}(cpu,0x{:08X}u)) {{ {}_canonical(cpu,0x{:08X}u); return; }}\n",
            precision_geometry_guard_,runtime_pc(func.start_addr),precision_region_owner_,runtime_pc(func.start_addr));
        if(precision_geometry_control_)body_ss<<config_.indent<<
            "pgxp_native_clobber(cpu,0xA0000000u,0u); /* geometry-dead SP/RA, not affine receipts */\n";
        body_ss<<config_.indent<<fmt::format("goto precision_block_{:08X};\n",func.start_addr)<<"#else\n";
    }
    body_ss << blocks_ss.str();
    const size_t canonical_suffix_at=body_ss.str().size();

    // Only a reachable, unterminated final C block needs a safety-net transfer.
    if (!fallthrough_name.empty() && !cfg.block_order.empty()) {
        const BasicBlock& last_block = cfg.blocks.at(cfg.block_order.back());
        if (block_needs_fallthrough(last_block)) {
            // Incoming edges alone do not prove reachability: unreachable
            // padding/loops can have predecessors too. This final safety net
            // uses declared-entry reachability; block-level CPS/indirect entry
            // handling above remains independent of this static metadata.
            const BasicBlock& last = cfg.blocks.at(cfg.block_order.back());
            bool is_reachable = last.is_entry || last.is_reachable;
            if (is_reachable) {
                if (last_block.exit_instr.type == ControlFlowType::Jump) {
                    fmt::print("  WARNING: func_{:08X} has an unresolved jump at block_{:08X}, "
                               "emitting fallthrough to {}\n",
                               func.start_addr, last_block.start_addr, fallthrough_name);
                }
                body_ss << emit_stale_static_guard_named(fallthrough_name, code_seg_, "    ");
                body_ss << fmt::format("    {}(cpu);  /* fallthrough to next function */\n",
                                       fallthrough_name);
            }
        }
    } else if (!cfg.block_order.empty()) {
        // No in-image fallthrough function exists (region/image boundary): a
        // reachable final block that runs off the end must publish its
        // continuation PC. Falling off the C body would return with the
        // entry-switch's consumed cpu->pc == 0, which the top-level trampoline
        // reads as "program ended".
        const BasicBlock& last_block = cfg.blocks.at(cfg.block_order.back());
        bool runs_off_end = block_needs_fallthrough(last_block);
        bool is_reachable = last_block.is_entry || last_block.is_reachable;
        if (runs_off_end && is_reachable) {
            body_ss << fmt::format(
                "    cpu->pc = 0x{:08X}u; return;  /* image-edge fallthrough: tail-transfer */\n",
                runtime_pc(last_block.end_addr + 4u));
        }
    }
    body_ss << "    ;  /* label compatibility: C requires a statement after the last label */\n";
    const std::string canonical_suffix=body_ss.str().substr(canonical_suffix_at);
    if(regions) {
        body_ss<<"    return;\n#endif\n#if "<<region_condition<<"\n";
        body_ss<<"    /* precision-demand-regions: "<<precision_region_plan_.definitions<<" integer definitions; canonical opaque entries retained */\n    {\n"<<private_blocks<<private_fallthrough_receipt<<canonical_suffix<<"    }\n#endif\n";
    }
    if (native_tail_scope) {
        body_ss << "#if defined(PSX_NATIVE_TAIL_CHAINS) && PSX_NATIVE_TAIL_CHAINS && !defined(PSX_OVERLAY_DLL_BUILD)\n"
                << config_.indent << "}  /* publish charges and end execution-local lifetimes */\n"
                << config_.indent << "return;\n"
                << "psx_native_tail_transfer:\n"
                << config_.indent << fmt::format(
                       "PSX_TRY_NATIVE_TAIL(cpu, _psx_native_tail_pc, {}, _psx_native_tail_body);\n", func.name)
                << config_.indent << "return;  /* refused/handled transfer returns to its original flat owner */\n"
                << "#endif\n";
    }
    body_ss << "}\n";

    result.body = body_ss.str();

    // Prepend annotation comment if one exists for this function's address
    std::string annotation_prefix;
    if (annotations_) {
        const std::string& note = annotations_->lookup(func.start_addr);
        if (!note.empty())
            annotation_prefix = fmt::format("/* [NOTE] {} */\n", note);
    }

    if(regions) {
        annotation_prefix+="#if "+region_condition+"\n";
        if(precision_geometry_control_||precision_geometry_scratch_)annotation_prefix+=fmt::format("extern int {}(CPUState*,uint32_t);\n",precision_geometry_guard_);
        for(const auto& [name,text]:precision_region_materializers_)annotation_prefix+=text;
        // Keep the full-precision CFG out of the hot native host owner. The
        // public function retains its one cleanup scope and all entry hooks;
        // this helper may only be called after those hooks/edges were consumed.
        annotation_prefix+="#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 9\n__attribute__((noipa,cold))\n#elif defined(__GNUC__) || defined(__clang__)\n__attribute__((noinline,cold))\n#elif defined(_MSC_VER)\n__declspec(noinline)\n#endif\n";
        annotation_prefix+=fmt::format("static void {}_canonical(CPUState *cpu,uint32_t entry) {{\n",precision_region_owner_);
        annotation_prefix+=dsl_decls();
        annotation_prefix+="    switch(entry) {\n";
        std::set<uint32_t> entries(cps_cur_continuations_.begin(),cps_cur_continuations_.end());
        entries.insert(func.start_addr);
        for(uint32_t pc:entries) {
            annotation_prefix+=fmt::format("    case 0x{:08X}u:\n",runtime_pc(pc));
            if(partial_block_cycle_count(pc,cfg)!=0)
                annotation_prefix+=emit_mid_block_cycle_charge(pc,cfg,"        ");
            annotation_prefix+=fmt::format("        goto block_{:08X};\n",pc);
        }
        annotation_prefix+="    default: cpu->pc=entry; return; /* retain an unsupported nonlocal PC */\n    }\n";
        annotation_prefix+=canonical_blocks+canonical_suffix+"}\n#endif\n";
    }
    result.full_code = annotation_prefix + result.signature + "\n" + result.body;
    result.line_count = std::count(result.full_code.begin(), result.full_code.end(), '\n');

    return result;
}

void CodeGenerator::scan_delay_slot_loads(const ControlFlowGraph& cfg) {
    dsl_sites_.clear();
    dsl_flush_at_.clear();
    for (const auto& [baddr, block] : cfg.blocks) {
        const auto& ex = block.exit_instr;
        if (!ex.has_delay_slot || ex.is_likely) continue;
        if (ex.type != ControlFlowType::Branch && ex.type != ControlFlowType::Jump) continue;
        const uint32_t ds = ex.address + 4u;
        auto dw = exe_.read_word(ds);
        if (!dw.has_value()) continue;
        const int rt = loaded_gpr(*dw);
        if (rt <= 0) continue;
        std::vector<uint32_t> succs{ex.target};
        if (ex.type == ControlFlowType::Branch) succs.push_back(ex.address + 8u);
        DelaySlotLoad site;
        site.rt = static_cast<uint32_t>(rt);
        for (uint32_t succ : succs) {
            if (succ == 0u || succ == ds) continue;
            auto sw = exe_.read_word(succ);
            if (!sw.has_value() || !sees_load_delay(*sw, site.rt)) continue;
            const uint32_t sop = *sw >> 26;
            const bool modelable = cfg.blocks.count(succ) &&
                !(sop >= 0x14u && sop <= 0x17u) &&       /* a branch too: see slot_load */
                !((sop == 0x22u || sop == 0x26u) && ((*sw >> 16) & 31u) == site.rt);
            if (!modelable) {
                fmt::print(stderr,
                    "  [load-delay] UNMODELED: delay-slot load 0x{:08X} r{} read first at "
                    "0x{:08X} (outside this function, a branch, or a load of r{}); "
                    "written back before the transfer\n", ds, rt, succ, rt);
                continue;
            }
            site.dependent.insert(succ);
        }
        if (site.dependent.empty()) continue;
        for (uint32_t succ : site.dependent) {
            dsl_flush_at_[succ].push_back(ds);
            fmt::print(stderr,
                "  [load-delay] delay-slot load 0x{:08X} r{} retires after 0x{:08X}\n",
                ds, rt, succ);
        }
        dsl_sites_[ds] = site;
    }
}

std::string CodeGenerator::dsl_decls() const {
    std::string out;
    out += "    uint32_t psx_new_0 = 0, psx_new_1 = 0; (void)psx_new_0; (void)psx_new_1;\n";
    if (!dsl_sites_.empty())
        out += config_.indent + "uint64_t psx_dsl_cookie = 0; (void)psx_dsl_cookie;\n";
    for (const auto& [ds, site] : dsl_sites_) {
        out += config_.indent + fmt::format(
            "uint32_t psx_dsl_{0:08X} = 0;  /* delay-slot load r{1}, staged before the edge */\n",
            ds, site.rt);
        out += config_.indent + fmt::format(
            "(void)psx_dsl_{:08X};\n", ds);
        out += delayed_precision_decls(fmt::format("psx_dsl_{:08X}",ds));
    }
    return out;
}

void CodeGenerator::scan_jr_tables(
    const ControlFlowGraph& cfg,
    std::map<uint32_t, std::vector<uint32_t>>& out_edges) {

    for (const auto& [baddr, blk] : cfg.blocks) {
        if (blk.exit_instr.type != ControlFlowType::JumpRegister) continue;
        uint32_t jr_r = get_rs(blk.exit_instr.instruction);
        ExactJumpTable exact_table;
        if (!resolve_exact_bounded_jump_table(
                exe_, cfg.function_start, cfg.function_end,
                blk.exit_instr.address, jr_r, exact_table, ram_to_rom,
                cfg.producer_lo, cfg.producer_hi) &&
            !resolve_computed_stride_jump(
                exe_, cfg.function_start, cfg.function_end,
                blk.exit_instr.address, jr_r, exact_table, ram_to_rom) &&
            !resolve_self_limited_jump_table(
                exe_, cfg.function_start, cfg.function_end,
                blk.exit_instr.address, jr_r, exact_table, ram_to_rom)) {
            continue;
        }
        uint32_t tb = exact_table.table_base;
        uint32_t tc = exact_table.table_count;
        if (tb==0 || tc==0) continue;
        for (const auto& target_pair : exact_table.targets) {
            uint32_t t = target_pair.second;
            // Not a local edge: dispatched with its own segment (see the
            // switch emission in translate_basic_block).
            if (foreign_segment_case(target_pair.first, t)) continue;
            if (t >= cfg.function_start && t < cfg.function_end) {
                out_edges[baddr].push_back(t);
                if (!cfg.blocks.count(t))
                    extra_labels_.insert(t);
            }
        }
    }
}

std::vector<GeneratedFunction> CodeGenerator::generate_alias_group(
    const std::vector<const Function*>& aliases,
    const ControlFlowGraph& cfg,
    const std::string& fallthrough_name) {

    std::vector<GeneratedFunction> results;
    if (aliases.empty()) return results;
    uint32_t host = aliases[0]->alias_walk_lo;

    // Widescreen auto cull (gated): set per-group so a stale value from the last
    // generate_function() call can't leak into this body. (See generate_function.)
    ws_auto_cull_func_ = config_.ws_auto_screen_x_cull &&
                         func_has_screen_extent_cull(cfg);
    detect_cull_bltz_sites(cfg);

    // Backdrop preload sites for this alias group's shared CFG (see
    // generate_function). Set per-group so a stale map can't leak in.
    {
        int bd_windows = detect_backdrop_windows(cfg);
        if (bd_windows > 0)
            fmt::print("  [ws backdrop] {} site(s) in alias host 0x{:08X}\n",
                       bd_windows, host);
    }

    // Jump-table edges + mid-block labels for this host's CFG.
    extra_labels_.clear();
    std::map<uint32_t, std::vector<uint32_t>> jr_table_edges;
    scan_jr_tables(cfg, jr_table_edges);
    scan_delay_slot_loads(cfg);
    prepare_precision_dataflow(cfg);

    // CPS (§25): collect this alias group's continuations during block
    // translation (also prevents a stale list from leaking into the next
    // generate_function call).
    cps_cur_continuations_.clear();

    // Union of blocks reachable from any alias entry. Edges are
    // BasicBlock::successors plus jump-table targets (mapped to their
    // containing block — table targets may be mid-block labels).
    auto containing_block = [&](uint32_t a) -> uint32_t {
        auto it = cfg.blocks.upper_bound(a);
        if (it == cfg.blocks.begin()) return 0;
        --it;
        return (a >= it->second.start_addr && a <= it->second.end_addr)
            ? it->first : 0;
    };
    std::set<uint32_t> live_blocks;
    std::vector<uint32_t> work;
    for (const Function* a : aliases) {
        uint32_t eb = containing_block(a->start_addr);
        if (eb != 0) work.push_back(eb);
    }
    while (!work.empty()) {
        uint32_t b = work.back();
        work.pop_back();
        if (!live_blocks.insert(b).second) continue;
        const BasicBlock& blk = cfg.blocks.at(b);
        for (uint32_t s : blk.successors) {
            if (cfg.blocks.count(s)) work.push_back(s);
        }
        auto je = jr_table_edges.find(b);
        if (je != jr_table_edges.end()) {
            for (uint32_t t : je->second) {
                uint32_t cb = containing_block(t);
                if (cb != 0) work.push_back(cb);
            }
        }
    }

    // Translate live blocks first (populates cps_cur_continuations_ for the CPS
    // continuation switch below).
    const bool saved_tail_signature = native_tail_signature_;
    native_tail_signature_ = false;
    std::stringstream blocks_buf;
    for (uint32_t block_addr : cfg.block_order) {
        if (!live_blocks.count(block_addr)) continue;
        const BasicBlock& block = cfg.blocks.at(block_addr);
        blocks_buf << "\n" << translate_basic_block(block, cfg);
    }

    native_tail_signature_ = saved_tail_signature;

    // FAITHFUL RE-ENTRY — every live block leader is a dispatchable continuation
    // (see generate_function for the full rationale: psx_check_interrupts_at is at
    // every leader, so any leader can be an async-RFE/interp-handoff resume PC and
    // must be re-enterable, not just CPS jal-returns). Alias-set blocks live behind
    // an entry switch; the leaders re-enter via the continuation switch below.
    // Owner = aliases[0]->start_addr (same as the call-return continuations). Skip
    // the alias entry PCs (they are dispatched as function entries with cpu->pc==0).
    if (cps_enabled_) {
        std::set<uint32_t> alias_entries;
        for (const Function* a : aliases) alias_entries.insert(a->start_addr);
        for (uint32_t block_addr : cfg.block_order) {
            if (!live_blocks.count(block_addr)) continue;
            if (alias_entries.count(block_addr)) continue;
            cps_cur_continuations_.push_back(block_addr);
        }
    }

    // Shared body: host-range blocks (live subset) behind an entry switch.
    std::stringstream body;
    body << fmt::format("/* Overlapping-alias body for host func_{:08X}: {} entries */\n",
                        host, aliases.size());
    body << fmt::format("void psx_alias_body_{:08X}(CPUState* cpu, uint32_t entry)\n{{\n",
                        host);
    alias_body_decls_.push_back(fmt::format("void psx_alias_body_{:08X}(CPUState* cpu, uint32_t entry)", host));
    body << dsl_decls();
    // CPS (§25): a dispatched continuation (callee published cpu->pc = $ra) is
    // routed into its block here, BEFORE the entry switch — cpu->pc overrides
    // the `entry` arg. The dispatch routes a continuation by calling the first
    // alias wrapper with cpu->pc set (entry is then ignored). Owner =
    // aliases[0]->start_addr.
    if (cps_enabled_ && (!cps_cur_continuations_.empty() || config_.overlay_mode)) {
        std::set<uint32_t> seen;
        body << config_.indent << "if (cpu->pc != 0u) {\n";
        body << config_.indent << "    uint32_t _cont = cpu->pc; cpu->pc = 0;\n";
        body << config_.indent << "    switch (_cont) {\n";
        for (uint32_t c : cps_cur_continuations_) {
            if (!seen.insert(c).second) continue;
            body << config_.indent
                 << fmt::format("        case 0x{:08X}u: goto block_{:08X};\n", runtime_pc(c), c);
            cps_continuation_owner_[c] = aliases[0]->start_addr;
        }
        if (config_.overlay_mode) {
            // Alias entry PCs are excluded from cps_cur_continuations_ (they
            // dispatch as function entries with cpu->pc == 0), but a RANGE
            // re-entry can still request one with cpu->pc set — route it to
            // its block, exactly as the entry switch below would.
            for (const Function* a : aliases) {
                if (!seen.insert(a->start_addr).second) continue;
                body << config_.indent
                     << fmt::format("        case 0x{:08X}u: goto block_{:08X};\n",
                                    runtime_pc(a->start_addr), a->start_addr);
            }
            // FAIL CLOSED on any other interior PC (same contract as
            // generate_function's overlay entry switch, PR #46). The old
            // `default: break` fell through to `switch (entry)` and ran the
            // ALIAS'S OWN block for a PC it does not own — the Tomba 2
            // splash→title reload death: dispatch(0x80089788) resolved to the
            // alias func_80089770, which re-ran the crt0 shim tail (reload
            // $ra, call main-init) in an infinite loop, leaking 0x40 of guest
            // stack per iteration until the frames overwrote the freshly
            // loaded module code itself. Restore the requested PC and signal
            // the overlay dispatch to route it to the dirty-RAM interpreter.
            body << config_.indent
                 << fmt::format("        default: cpu->pc = _cont; "
                                "psx_native_bad_entry(cpu, 0x{:08X}u, _cont); return;\n",
                                aliases[0]->start_addr);
        } else {
            body << config_.indent << "        default: break;\n";
        }
        body << config_.indent << "    }\n";
        body << config_.indent << "}\n";
    }
    // `entry` is the runtime PC the wrapper passes (the overlay default
    // publishes it as cpu->pc), so it is keyed like the continuations.
    body << config_.indent << "switch (entry) {\n";
    for (const Function* a : aliases) {
        body << config_.indent
             << fmt::format("    case 0x{:08X}u: goto block_{:08X};\n",
                            runtime_pc(a->start_addr), a->start_addr);
    }
    if (config_.overlay_mode) {
        // A dispatched entry outside the alias set must not silently no-op:
        // the loader would count it as executed. Fail closed to the interp.
        body << config_.indent
             << fmt::format("    default: cpu->pc = entry; "
                            "psx_native_bad_entry(cpu, 0x{:08X}u, entry); return;\n",
                            aliases[0]->start_addr);
    } else {
        body << config_.indent << "    default: return;\n";
    }
    body << config_.indent << "}\n";

    body << blocks_buf.str();

    // Host-end fallthrough (mirrors generate_function): only relevant when the
    // host's final block is live and ends without explicit control flow.
    if (!fallthrough_name.empty() && !cfg.block_order.empty() &&
        live_blocks.count(cfg.block_order.back())) {
        const BasicBlock& last_block = cfg.blocks.at(cfg.block_order.back());
        bool needs_fallthrough = block_needs_fallthrough(last_block);
        if (needs_fallthrough) {
            body << emit_stale_static_guard_named(fallthrough_name, code_seg_, "    ");
            body << fmt::format("    {}(cpu);  /* fallthrough to next function */\n",
                                fallthrough_name);
        }
    } else if (!cfg.block_order.empty() &&
               live_blocks.count(cfg.block_order.back())) {
        // Image-edge fallthrough (mirrors generate_function): no in-image next
        // function exists, so a live final block that runs off the end must
        // tail-transfer to its continuation PC instead of falling off the C
        // body with cpu->pc still consumed to 0.
        const BasicBlock& last_block = cfg.blocks.at(cfg.block_order.back());
        bool runs_off_end = block_needs_fallthrough(last_block);
        if (runs_off_end) {
            body << fmt::format(
                "    cpu->pc = 0x{:08X}u; return;  /* image-edge fallthrough: tail-transfer */\n",
                runtime_pc(last_block.end_addr + 4u));
        }
    }
    body << "    ;  /* label compatibility */\n";
    body << "}\n";

    // One dispatchable wrapper per alias entry; the first carries the body.
    for (size_t i = 0; i < aliases.size(); ++i) {
        const Function* a = aliases[i];
        GeneratedFunction gf;
        gf.function_name = a->name;
        gf.signature = fmt::format("void {}(CPUState* cpu)", a->name);
        gf.body = fmt::format(
            "{{\n"
            "    debug_server_log_call_entry(0x{:08X}u);\n"
            "    psx_alias_body_{:08X}(cpu, 0x{:08X}u);  /* alias entry into host func_{:08X} */\n"
            "}}\n",
            a->start_addr, host, runtime_pc(a->start_addr), host);
        gf.full_code = (i == 0 ? body.str() + "\n" : std::string()) +
                       gf.signature + "\n" + gf.body;
        gf.line_count = std::count(gf.full_code.begin(), gf.full_code.end(), '\n');
        results.push_back(std::move(gf));
    }
    return results;
}

std::vector<GeneratedFunction> CodeGenerator::generate_all_functions(
    const std::vector<Function>& functions,
    const ControlFlowGraphs& cfgs) {

    std::vector<GeneratedFunction> results;
    results.reserve(functions.size());

    // CPS (§25): rebuild the continuation->owner map for this full pass so the
    // game dispatch table (psx_dispatch_game_compiled) reflects exactly the
    // functions emitted here (the final generate_file pass is authoritative).
    cps_continuation_owner_.clear();
    alias_body_decls_.clear();
    std::vector<PgxpOperationFunction> precision_functions;
    // Aliases that share one graph share its instruction list as well.
    std::map<const ControlFlowGraph*, std::shared_ptr<const std::vector<PgxpFlowBlock>>> alias_blocks;
    for(const auto& function:functions) {
        const auto at=cfgs.find(function.start_addr);if(at==cfgs.end())continue;
        PgxpOperationFunction f;f.address=function.start_addr;
        f.opaque=function.is_data_section||function.alias_walk_lo||config_.mod_function_entry_funcs.count(function.start_addr);
        const ControlFlowGraph& graph=at->second;
        if(function.alias_walk_lo) {
            const auto known=alias_blocks.find(&graph);
            if(known!=alias_blocks.end()) {f.shared_blocks=known->second;precision_functions.push_back(std::move(f));continue;}
        }
        for(const auto& [pc,block]:graph.blocks) {
            PgxpFlowBlock b{pc,{},block.successors};
            const auto type=block.exit_instr.type;
            b.boundary=type==ControlFlowType::Return||type==ControlFlowType::Exception;
            if(type==ControlFlowType::JumpLink)b.successors={block.exit_instr.address+8u};
            if(type==ControlFlowType::Return||type==ControlFlowType::Exception)b.successors.clear();
            uint32_t end=block.end_addr;
            if(block.exit_instr.has_delay_slot)end=std::max(end,block.exit_instr.address+4u);
            if(end<pc||end-pc>0x40000u){f.opaque=true;continue;}
            for(uint32_t address=pc;address<=end;address+=4u) {
                const auto w=exe_.read_word(address);if(!w){f.opaque=true;break;}
                bool opaque=!mod_instruction_call(address,*w).empty()||find_mod_immediate_site(address,*w)||!draw_distance_clamp_prefix(address,*w).empty();
                const uint32_t op=*w>>26,rt=(*w>>16)&31u;
                if(rt&&op>=0x20&&op<=0x26)if(const auto next=exe_.read_word(address+4u))
                    if(((*next>>21)&31u)==rt||((*next>>16)&31u)==rt)opaque=true;
                b.instructions.push_back({address,*w,opaque});
            }
            // Actual call order includes its always-executed delay slot first.
            if(type==ControlFlowType::JumpLink&&b.instructions.size()>=2) {
                auto call=std::find_if(b.instructions.begin(),b.instructions.end(),[&](const auto& i){return i.address==block.exit_instr.address;});
                if(call!=b.instructions.end()){const auto value=*call;b.instructions.erase(call);b.instructions.push_back(value);}
            }
            f.blocks.push_back(std::move(b));
        }
        if(function.alias_walk_lo) {
            f.shared_blocks=std::make_shared<const std::vector<PgxpFlowBlock>>(std::move(f.blocks));f.blocks.clear();
            alias_blocks.emplace(&graph,f.shared_blocks);
        }
        precision_functions.push_back(std::move(f));
    }
    precision_operation_summaries_=pgxp_operation_summaries(precision_functions);

    fmt::print("\n=== C Code Generation ===\n\n");
    fmt::print("Generating C code for {} functions...\n", functions.size());

    // Build address -> function name map for fallthrough detection.
    // When a function ends without explicit control flow (ControlFlowType::None)
    // and the very next address is another function's start, it's a MIPS
    // fall-through: the recompiler must emit a tail call to the continuation.
    std::map<uint32_t, std::string> func_name_by_addr;
    for (const Function& f : functions) {
        func_name_by_addr[f.start_addr] = f.name;
    }

    // Group overlapping-alias entries by host: each group is emitted as one
    // shared static body plus per-entry wrappers (see generate_alias_group),
    // not as per-alias duplicates of the host's blocks.
    std::map<uint32_t, std::vector<const Function*>> alias_groups;
    for (const Function& f : functions) {
        if (f.alias_walk_lo != 0) alias_groups[f.alias_walk_lo].push_back(&f);
    }
    std::set<uint32_t> alias_groups_emitted;

    int total_lines = 0;

    for (const Function& func : functions) {
        if (func.alias_walk_lo != 0) {
            if (!alias_groups_emitted.insert(func.alias_walk_lo).second) continue;
            const auto& group = alias_groups.at(func.alias_walk_lo);
            if (cfgs.count(func.start_addr) == 0) continue;
            const ControlFlowGraph& cfg = cfgs.at(func.start_addr);

            // Host-end fallthrough target (all group members share end_addr).
            std::string fallthrough_name;
            auto ft_it = func_name_by_addr.find(func.end_addr);
            if (ft_it != func_name_by_addr.end()) fallthrough_name = ft_it->second;

            auto group_funcs = generate_alias_group(group, cfg, fallthrough_name);
            for (auto& gf : group_funcs) {
                total_lines += gf.line_count;
                results.push_back(std::move(gf));
            }
            continue;
        }
        if (func.is_data_section) {
            GeneratedFunction stub;
            stub.function_name = func.name;
            stub.signature = fmt::format("void {}(CPUState* cpu)", func.name);
            stub.body = fmt::format(
                "{{\n    psx_unknown_dispatch(cpu, 0x{:08X}u, 0x{:08X}u);\n}}\n",
                runtime_pc(func.start_addr), func.start_addr & 0x1FFFFFFFu);
            stub.full_code = stub.signature + "\n" + stub.body;
            stub.line_count = 4;
            stub.dispatchable = false;
            results.push_back(stub);
            continue;
        }

        if (cfgs.count(func.start_addr) == 0) {
            continue; // Skip if no CFG
        }

        const ControlFlowGraph& cfg = cfgs.at(func.start_addr);

        // Detect fallthrough: is there a function immediately after this one?
        std::string fallthrough_name;
        uint32_t next_addr = func.start_addr + func.size;
        auto ft_it = func_name_by_addr.find(next_addr);
        if (ft_it != func_name_by_addr.end()) {
            fallthrough_name = ft_it->second;
        }

        GeneratedFunction gen_func = generate_function(func, cfg, fallthrough_name);

        // PSX_EMIT_PROD (DEFAULT ON): a "function" whose body is overwhelmingly
        // untranslatable (TODO-opcode) words is a data region that discovery's
        // primary-opcode-only validity check let slip through as code (valid
        // primary opcode, garbage sub-field). Re-emit it as the same compact,
        // fail-closed data stub used for is_data_section — if it is ever
        // dispatched (it should not be: real reachable code never hits a TODO)
        // psx_unknown_dispatch fatals LOUDLY rather than silently no-op'ing.
        // This is strictly more faithful than the baseline it replaces (which
        // emitted a SILENT no-op for the same words). Smoke-validated on Tomba,
        // Tomba2, Ape Escape, MMX6. Set PSX_EMIT_PROD=0 to restore the full-scan
        // (oracle) emission. Proper productionization moves this judgment UPSTREAM
        // into discovery's validity check (sub-field aware) in function_analysis.
        static int s_emit_prod = -1;
        if (s_emit_prod < 0) {
            const char* e = std::getenv("PSX_EMIT_PROD");
            s_emit_prod = (e && *e == '0') ? 0 : 1;  // default ON; =0 restores full-scan baseline
        }
        if (s_emit_prod) {
            size_t todo = 0, pos = 0;
            while ((pos = gen_func.body.find("TODO: opcode", pos)) != std::string::npos) { todo++; pos += 12; }
            pos = 0;
            while ((pos = gen_func.body.find("TODO: SPECIAL", pos)) != std::string::npos) { todo++; pos += 13; }
            uint32_t instrs = func.size / 4u;
            if (instrs > 0 && todo * 2u >= instrs) {   // >= 50% untranslatable => data
                GeneratedFunction data_stub;
                data_stub.function_name = func.name;
                data_stub.signature = fmt::format("void {}(CPUState* cpu)", func.name);
                data_stub.body = fmt::format(
                    "{{\n    psx_unknown_dispatch(cpu, 0x{:08X}u, 0x{:08X}u);\n}}\n",
                    runtime_pc(func.start_addr), func.start_addr & 0x1FFFFFFFu);
                data_stub.full_code = data_stub.signature + "\n" + data_stub.body;
                data_stub.line_count = 4;
                data_stub.dispatchable = false;
                total_lines += data_stub.line_count;
                results.push_back(std::move(data_stub));
                continue;
            }
        }

        total_lines += gen_func.line_count;
        results.push_back(gen_func);
    }

    fmt::print("✓ Generated {} functions\n", results.size());
    fmt::print("✓ Total C code: {} lines\n\n", total_lines);

    return results;
}

void CodeGenerator::emit_runtime_externs(std::ostream& ss) const {
    /* Release inlines debug_server_log_call_entry via debug_server.h
     * (included from psx_runtime.h). Debug builds need the extern. */
    ss << "#ifndef PSX_NO_DEBUG_TOOLS\n";
    ss << "extern void debug_server_log_call_entry(uint32_t func_addr);\n";
    ss << "extern void debug_server_cyc_observe(uint32_t block_leader_phys);\n";
    ss << "#endif\n";
    ss << "#ifdef PSX_COSIM\n";
    ss << "extern void cosim_block(uint32_t block_leader_phys);\n";
    ss << "extern void cosim_instr(uint32_t pc);\n";
    ss << "#endif\n";
    ss << "#include \"psx_static_calls.h\"\n/* psx-native-tail-game-v1 */\n";
    ss << "/* psx-pgxp-demand-regions-v2; psx-pgxp-operations-v2 */\n";
    ss << "extern int  psx_game_text_native_ok(uint32_t addr);  /* stale-static guard (dispatch shard) */\n";
    ss << "extern int  psx_datashard_enter(CPUState* cpu, uint32_t key);  /* data-shard replay/capture (data_shards.c) */\n";
    ss << "extern void psx_mod_instruction(CPUState*, uint32_t, uint32_t);\n";
    ss << "extern uint32_t psx_mod_memory_address(const CPUState*, uint32_t, uint32_t, uint32_t);\n";
    if (!config_.mod_immediate_sites.empty())
        ss << "extern uint32_t psx_mod_immediate_select(uint32_t group);  /* [[mod_immediate.sites]] selector (mod_immediate.c) */\n";
    ss << "extern int psx_mod_function_entry(CPUState* cpu, uint32_t address);  /* trusted opt-in game-mod hook */\n";
    ss << "extern int psx_ws_masked_reject(uint32_t flags, uint32_t mask); /* guarded packed-coordinate reject */\n";
    ss << "extern int psx_ws_nclip_branch(uint32_t pc, uint32_t instr, int32_t mac0, int vanilla);\n";
    ss << "extern int psx_mod_try_function_replacement(CPUState* cpu, uint32_t address);\n";
    ss << "extern void psx_datashard_ret(CPUState* cpu);                  /* data-shard capture finalize */\n";
    ss << "extern int  psx_vsync_query_hle_enter(CPUState* cpu, uint32_t func, uint32_t counter_addr, uint32_t gpustat_ptr_addr, uint32_t timer1_ptr_addr, uint32_t timer1_cache_addr);  /* load_accel.c */\n";
    ss << "extern void psx_ws_sprite_tag(CPUState* cpu);  /* widescreen prim tag (gpu.c) */\n";
    ss << "extern void psx_ws_mmx6_bg_stage_init(void);    /* ws 2D stage reveal invalidation (gpu.c) */\n";
    ss << "extern int  psx_ws_x_margin(void);  /* widescreen cull-margin term (gpu.c) */\n";
    ss << "extern int32_t psx_ws_player_x_bound(int32_t vanilla);  /* typed gameplay X bound */\n";
    if (!config_.netplay_local_viewport_width_sites.empty())
        ss << "extern int32_t psx_ws_local_viewport_width(int32_t vanilla);  /* netplay unsplit frustum width */\n";
    ss << "extern int32_t psx_ws_screen_x_bound(int32_t vanilla);  /* typed screen-pixel X bound */\n";
    ss << "extern int  psx_ws_cull_sltiu(uint32_t sx, uint32_t imm);  /* ws auto screen-x cull (gpu.c) */\n";
    ss << "extern int  psx_ws_cull_slti(uint32_t sx, uint32_t imm);   /* ws cull signed right edge (gpu.c) */\n";
    ss << "extern int  psx_ws_cull_slti_lower(uint32_t sx, uint32_t imm); /* ws cull signed lower edge (gpu.c) */\n";
    ss << "extern int  psx_ws_cull_bltz(uint32_t v);                  /* ws cull signed left edge (gpu.c) */\n";
    ss << "extern int  psx_ws_cull_bgez(uint32_t v);                  /* ws cull signed left keep (gpu.c) */\n";
    ss << "extern uint32_t psx_ws_clip_edge_x(uint32_t v, uint32_t w); /* ws cull clip-edge bound load (gpu.c) */\n";
    ss << "extern uint32_t psx_ws_sxy_read_x(uint32_t sxy, uint32_t w); /* ws cull sxy read (gpu.c) */\n";
    // Only for a config that lists screen_x_sites, so the declarations of
    // every other title stay byte-identical.
    if (!config_.ws_cull_screen_x_sites.empty()) {
        ss << "extern uint32_t psx_ws_cull_lui_hi(uint32_t imm);          /* ws screen-x edge in the high half (gpu.c) */\n";
        ss << "extern int  psx_ws_cull_bltz_hi(uint32_t v);               /* ws cull left edge, X in the high half (gpu.c) */\n";
        ss << "extern int  psx_ws_cull_bgez_hi(uint32_t v);               /* ws cull left keep, X in the high half (gpu.c) */\n";
        ss << "extern int  psx_ws_cull_sltu_band(uint32_t sx, uint32_t bound); /* ws screen-x band, W in a register (gpu.c) */\n";
    }
    // Only for a config that lists [[widescreen.cull.sxy]] sites.
    if (!config_.ws_cull_sxy_sites.empty())
        ss << "extern uint32_t psx_ws_cull_sxy_and(uint32_t acc, uint32_t sxy); /* ws SXY reject fold, left edge (gpu.c) */\n";
    // Only for a config that lists [[widescreen.cull.window]] sites.
    if (!config_.ws_cull_window_sites.empty()) {
        ss << "extern uint32_t psx_ws_cull_window_lower(uint32_t cam, int32_t imm); /* ws screen-X window lower bound (gpu.c) */\n";
        ss << "extern uint32_t psx_ws_cull_window_upper(uint32_t x, uint32_t cam);  /* ws screen-X window upper test (gpu.c) */\n";
    }
    ss << "extern int  psx_ws_cull_vxrange(uint32_t x, uint32_t imm); /* ws masked-u16 X window */\n";
    ss << "extern int32_t psx_ws_depth_bound(int32_t imm);            /* ws aspect-scaled far bound */\n";
    ss << "extern int32_t psx_ws_plane_nx(int32_t nx);                /* ws side-plane normal-X scale (gpu.c) */\n";
    ss << "extern uint32_t psx_ws_xclip_bound(uint32_t vanilla);      /* ws per-prim X reject bound load (gpu.c) */\n";
    ss << "extern uint32_t psx_ws_cull_keep_result(uint32_t vanilla, uint32_t forced); /* ws guarded keep compare (gpu.c) */\n";
    ss << "extern int32_t psx_ws_cull_scale(int32_t bound, int32_t half_extent); /* ws frustum-edge bound scale (gpu.c) */\n";
    if (!config_.ws_cull_packed_x_sites.empty())
        ss << "#include \"ws_cull_edge.h\"\n";
    ss << "extern uint32_t psx_ws_aspect_cone_result(uint32_t site, uint32_t vanilla, uint32_t object, int32_t x, int32_t z, int32_t y); /* aspect-aware participation cone */\n";
    ss << "extern uint32_t psx_ws_angle_widen(uint32_t vanilla); /* aspect-scaled 12-bit terrain-frustum half-angle */\n";
    ss << "extern int  psx_ws_backdrop_x(int x);  /* widescreen backdrop screenX squash (gpu.c) */\n";
    ss << "extern int  psx_ws_bg2d_cols(int base);                    /* ws 2D bg tile-loop widen: col count (gpu.c) */\n";
    ss << "extern int  psx_ws_bg2d_startcol(int col, unsigned mask);  /* ws 2D bg tile-loop widen: start tile col (gpu.c) */\n";
    ss << "extern int  psx_ws_bg2d_startx(int x);                     /* ws 2D bg tile-loop widen: start screen-x (gpu.c) */\n";
    ss << "extern int  psx_ws_bg2d_stream_left(int x);                /* ws 2D bg tile-ring streamer: left edge (gpu.c) */\n";
    ss << "extern int  psx_ws_bg2d_stream_right(int x);               /* ws 2D bg tile-ring streamer: right edge (gpu.c) */\n";
    ss << "extern int  psx_ws_bg2d_undercap(int counter, int native_cap); /* ws 2D BG packet cap (gpu.c) */\n";
    ss << "extern int  psx_ws_mmx6_bg_bufbase(int addr);   /* ws 2D bg packet-buffer relocation (gpu.c) */\n";
    ss << "extern int  psx_ws_mmx6_bg_undercap(int counter);/* ws 2D bg per-frame tile cap (gpu.c) */\n";
    ss << "extern int  psx_game_option_store(uint32_t addr, int val);  /* persisted OPTION restore-at-init (game_options.c) */\n";
    ss << "extern uint32_t psx_ws_backdrop_value(uint32_t orig, int is_end, int window_cols);  /* ws backdrop preload (gpu.c) */\n";
    ss << "extern void gte_ws_set_suppress(int on);  /* widescreen far-backdrop un-squash (gte.cpp) */\n";
    if (!config_.overlay_mode && !config_.draw_distance_clamp_sites.empty())
        ss << "extern uint32_t g_psx_draw_distance_clamp;  /* [[draw_distance.clamp]] switch (draw_distance.c) */\n";
    ss << "extern uint32_t g_debug_last_store_pc;  /* exact PC of the executing SW/SH/SB — wtrace/readtrace producer attribution (debug_server.c) */\n\n";
}

void CodeGenerator::emit_unaligned_helpers(std::ostream& ss, bool as_inline) const {
    const char* kw = as_inline ? "static inline " : "static ";

    // Emit reference implementations for unaligned memory helpers.
    // These implement the MIPS lwl/lwr/swl/swr semantics.
    // The runtime may override these by setting the corresponding function pointers
    // in CPUState, but these standalone functions provide correct reference behavior.
    ss << "/* --- Unaligned memory access helper implementations --- */\n";
    ss << "\n";
    ss << "/* LWL/LWR/SWL/SWR implement little-endian R3000A unaligned word\n";
    ss << " * semantics. Keep these switch tables in sync with psx_interpreter.c\n";
    ss << " * and dirty_ram_interp.c.\n";
    ss << " */\n";
    ss << "\n";
    ss << "/* LWL: Load Word Left - merges high bytes from aligned word into rt.\n";
    ss << " * addr is the effective (possibly unaligned) address.\n";
    ss << " * rt_value is the current value of the destination register.\n";
    ss << " */\n";
    ss << kw << "uint32_t psx_lwl(CPUState* cpu, uint32_t addr, uint32_t rt_value, uint32_t rt, uint32_t reg_mask) {\n";
    ss << "    uint32_t word = psx_cyc_load_word(cpu, addr & ~3u, rt, reg_mask);  /* full load interlock */\n";
    ss << "    switch (addr & 3u) {\n";
    ss << "        case 0: return (rt_value & 0x00FFFFFFu) | (word << 24);\n";
    ss << "        case 1: return (rt_value & 0x0000FFFFu) | (word << 16);\n";
    ss << "        case 2: return (rt_value & 0x000000FFu) | (word << 8);\n";
    ss << "        default: return word;\n";
    ss << "    }\n";
    ss << "}\n";
    ss << "\n";
    ss << "/* LWR: Load Word Right - merges low bytes from aligned word into rt.\n";
    ss << " * addr is the effective (possibly unaligned) address.\n";
    ss << " * rt_value is the current value of the destination register.\n";
    ss << " */\n";
    ss << kw << "uint32_t psx_lwr(CPUState* cpu, uint32_t addr, uint32_t rt_value, uint32_t rt, uint32_t reg_mask) {\n";
    ss << "    uint32_t word = psx_cyc_load_word(cpu, addr & ~3u, rt, reg_mask);  /* full load interlock */\n";
    ss << "    switch (addr & 3u) {\n";
    ss << "        case 0: return word;\n";
    ss << "        case 1: return (rt_value & 0xFF000000u) | (word >> 8);\n";
    ss << "        case 2: return (rt_value & 0xFFFF0000u) | (word >> 16);\n";
    ss << "        default: return (rt_value & 0xFFFFFF00u) | (word >> 24);\n";
    ss << "    }\n";
    ss << "}\n";
    ss << "\n";
    ss << "/* SWL: Store Word Left - stores the high bytes of rt_value into memory.\n";
    ss << " * addr is the effective (possibly unaligned) address.\n";
    ss << " * rt_value is the value of the source register.\n";
    ss << " */\n";
    ss << kw << "void psx_swl(CPUState* cpu, uint32_t addr, uint32_t rt_value) {\n";
    ss << "    psx_store_cycle_barrier();\n";
    ss << "    uint32_t aligned_addr = addr & ~3u;\n";
    ss << "    PSX_DEBUG_LOAD_PC(PSX_LOAD_PC_SKIP); /* a store: not a read for ramread */\n";
    ss << "    uint32_t word = cpu->read_word(aligned_addr);\n";
    ss << "    switch (addr & 3u) {\n";
    ss << "        case 0: word = (word & 0xFFFFFF00u) | (rt_value >> 24); break;\n";
    ss << "        case 1: word = (word & 0xFFFF0000u) | (rt_value >> 16); break;\n";
    ss << "        case 2: word = (word & 0xFF000000u) | (rt_value >> 8); break;\n";
    ss << "        default: word = rt_value; break;\n";
    ss << "    }\n";
    ss << "    PSX_STORE_WORD(cpu, aligned_addr, word);\n";
    ss << "}\n";
    ss << "\n";
    ss << "/* SWR: Store Word Right - stores the low bytes of rt_value into memory.\n";
    ss << " * addr is the effective (possibly unaligned) address.\n";
    ss << " * rt_value is the value of the source register.\n";
    ss << " */\n";
    ss << kw << "void psx_swr(CPUState* cpu, uint32_t addr, uint32_t rt_value) {\n";
    ss << "    psx_store_cycle_barrier();\n";
    ss << "    uint32_t aligned_addr = addr & ~3u;\n";
    ss << "    PSX_DEBUG_LOAD_PC(PSX_LOAD_PC_SKIP); /* a store: not a read for ramread */\n";
    ss << "    uint32_t word = cpu->read_word(aligned_addr);\n";
    ss << "    switch (addr & 3u) {\n";
    ss << "        case 0: word = rt_value; break;\n";
    ss << "        case 1: word = (word & 0x000000FFu) | (rt_value << 8); break;\n";
    ss << "        case 2: word = (word & 0x0000FFFFu) | (rt_value << 16); break;\n";
    ss << "        default: word = (word & 0x00FFFFFFu) | (rt_value << 24); break;\n";
    ss << "    }\n";
    ss << "    PSX_STORE_WORD(cpu, aligned_addr, word);\n";
    ss << "}\n";
    ss << "\n";
}

std::string CodeGenerator::build_shared_decls_header(const std::vector<GeneratedFunction>& gen_funcs,
                                                     const std::vector<std::string>& extra_decls) const {
    std::stringstream h;
    h << "/* Generated by PSXRecomp - shared declarations for split full.c shards. DO NOT EDIT. */\n";
    h << "#pragma once\n";
    h << "#include \"psx_runtime.h\"\n\n";
    h << "#include \"psx_native_span.h\"\n/* psx-direct-memory-v1 */\n/* psx-observation-edge-v1 */\n/* psx-pgxp-dataflow-v2 */\n/* psx-pgxp-demand-regions-v2; psx-pgxp-operations-v2 */\n\n";
    emit_runtime_externs(h);
    emit_unaligned_helpers(h, /*as_inline=*/true);
    if (!gen_funcs.empty()) {
        h << "/* Forward declarations for all recompiled functions */\n";
        for (const auto& gf : gen_funcs) h << gf.signature << ";\n";
        for (const auto& decl : alias_body_decls_) h << decl << ";\n";
        for (const auto& decl : extra_decls) h << decl << ";\n";
        h << "\n";
    }
    return h.str();
}

std::string CodeGenerator::generate_file(
    const std::vector<Function>& functions,
    const ControlFlowGraphs& cfgs) {

    std::stringstream ss;

    // File header
    ss << "/* Generated by PSXRecomp - PlayStation 1 Static Recompiler */\n\n";

    // Include the generic PSX runtime header.
    // This provides CPUState, GTE/trap declarations, and call_by_address().
    ss << "#include \"psx_runtime.h\"\n\n";
    ss << "#include \"psx_native_span.h\"\n/* psx-direct-memory-v1 */\n/* psx-observation-edge-v1 */\n/* psx-pgxp-dataflow-v2 */\n/* psx-pgxp-demand-regions-v2; psx-pgxp-operations-v2 */\n\n";
    emit_runtime_externs(ss);
    emit_unaligned_helpers(ss, /*as_inline=*/false);

    // Make mutable copies for potential function splitting
    std::vector<Function> functions_mut(functions);
    ControlFlowGraphs cfgs_mut(cfgs);

    // Build initial set of known functions
    std::set<uint32_t> known_addrs;
    for (const auto& func : functions_mut) {
        known_addrs.insert(func.start_addr);
    }

    // ---- Pre-pass: find mid-function branch/jump targets and split ----
    // Scan all CFGs for branch/jump targets that fall within a function's
    // range but are NOT at any function start. Split containing functions
    // at discovered targets. Iterate until convergence (no new mid-targets
    // found), since splitting creates new pieces whose branches may target
    // other mid-piece addresses. Each subsequent pass only scans CFGs that
    // were rebuilt in the prior pass.
    //
    // Previously hard-capped at 3 iterations; Tomba's `func_800905DC` had
    // 2 mid-func targets (0x800905E4, 0x80090600) that needed a 4th pass.
    // The unconverged stragglers fell through to the
    // `call_by_address(cpu, 0xX); return;` emit path (code_generator.cpp
    // lines 970/981/998), which at runtime missed the dispatch table and
    // hit `psx_unknown_dispatch`. Surfaced by Phase B2 audit. The 16-pass
    // cap is a safety limit; in practice each pass strictly reduces the
    // remaining target set so convergence is fast.
    //
    // Overlay exact mode disables this: overlay branch targets are basic-block
    // labels, not callable function entries, so splitting them into standalone
    // functions produces broken dispatch — the mid-function-seed failure mode.
    if (config_.split_mid_function_targets) {
        std::set<uint32_t> cfgs_to_scan;  // Which CFGs to scan (empty = all)
        uint32_t exe_start = exe_.header.load_address;
        // Analysis bound: a split at a trailing delay-slot guard word would
        // mint a function whose first instruction has no successor word.
        uint32_t exe_end = exe_.analysis_end_address();
        int total_new = 0;
        // Safety cap only — the loop must run to convergence. Unconverged
        // targets emit `call_by_address(mid-func); return;` which misses the
        // dispatch table at runtime. 16 proved too low once data-scan
        // promotions and alias entries widened the function set.
        const int MAX_PASSES = 256;
        bool converged = false;

        for (int pass = 0; pass < MAX_PASSES; pass++) {
            std::set<uint32_t> mid_targets;

            // Scan either all CFGs (pass 0) or only rebuilt CFGs (pass 1+)
            auto scan_cfg = [&](const ControlFlowGraph& cfg) {
                for (const auto& [baddr, block] : cfg.blocks) {
                    auto check_target = [&](uint32_t target) {
                        if (target == 0) return;
                        if (cfg.blocks.count(target)) return;
                        if (known_addrs.count(target)) return;
                        if (target < exe_start || target >= exe_end) return;
                        if (target & 3) return;
                        mid_targets.insert(target);
                    };

                    if (block.exit_instr.type == ControlFlowType::Branch) {
                        check_target(block.exit_instr.target);
                        check_target(block.exit_instr.address + 8);
                    } else if (block.exit_instr.type == ControlFlowType::Jump) {
                        check_target(block.exit_instr.target);
                    } else if (block.exit_instr.type == ControlFlowType::JumpLink ||
                               block.exit_instr.type == ControlFlowType::JumpLinkReg) {
                        // CPS jal/jalr publishes $ra = addr+8. When the delay slot
                        // was split into another piece, that return PC is often a
                        // mid-block address (not a function start / block leader) and
                        // was never registered — MotK 0x8001E7F0 fell to dirty_ram.
                        check_target(block.exit_instr.address + 8);
                    }
                }
            };

            if (cfgs_to_scan.empty()) {
                for (const auto& [cfg_addr, cfg] : cfgs_mut) scan_cfg(cfg);
            } else {
                for (uint32_t addr : cfgs_to_scan) {
                    auto it = cfgs_mut.find(addr);
                    if (it != cfgs_mut.end()) scan_cfg(it->second);
                }
            }

            if (mid_targets.empty()) { converged = true; break; }

            fmt::print("Pre-pass {}: {} mid-function branch targets\n", pass + 1, mid_targets.size());

            // Sort functions for binary search. Alias entries overlap their
            // host's range and must never be treated as the containing
            // function of a mid-target (that would split/truncate the alias
            // instead of the host) — exclude them from containment.
            std::sort(functions_mut.begin(), functions_mut.end(),
                [](const Function& a, const Function& b) { return a.start_addr < b.start_addr; });
            std::vector<uint32_t> func_starts;
            for (const auto& f : functions_mut) {
                if (f.alias_walk_lo == 0) func_starts.push_back(f.start_addr);
            }

            // Group targets by containing function. Some real compiler layouts
            // branch past an early jr-ra return into the bytes before the next
            // discovered function. Those targets are not "mid-function" by the
            // return-scanner's range, but they are executable and must still be
            // dispatchable CPS pieces.
            std::map<uint32_t, std::vector<uint32_t>> splits_by_func;
            std::set<uint32_t> gap_targets;
            for (uint32_t target : mid_targets) {
                auto it = std::upper_bound(func_starts.begin(), func_starts.end(), target);
                if (it == func_starts.begin()) {
                    gap_targets.insert(target);
                    continue;
                }
                --it;
                auto fit = std::find_if(functions_mut.begin(), functions_mut.end(),
                    [&](const Function& f) { return f.start_addr == *it; });
                if (fit != functions_mut.end() && target > fit->start_addr && target < fit->end_addr) {
                    splits_by_func[*it].push_back(target);
                } else {
                    gap_targets.insert(target);
                }
            }

            // Split each affected function
            std::vector<Function> new_funcs;
            std::set<uint32_t> affected;

            for (auto git = gap_targets.begin(); git != gap_targets.end(); ++git) {
                uint32_t target = *git;
                auto next_it = std::upper_bound(func_starts.begin(), func_starts.end(), target);
                uint32_t gap_end = (next_it != func_starts.end()) ? *next_it : exe_end;
                // Sibling gap targets PARTITION the gap, exactly as splits_by_func
                // below partitions a function it splits. func_starts is a snapshot
                // taken before this pass created anything, so without this bound
                // every target in one gap ends at the same gap_end and their bodies
                // nest: n targets in a gap re-emit the gap's tail n times. On
                // Galerians that cost 440 MB of duplicated bodies (27x). The
                // trailing piece still reaches the next one by fall-through, which
                // generate_functions emits as a tail call.
                auto sibling = std::next(git);
                if (sibling != gap_targets.end() && *sibling < gap_end)
                    gap_end = *sibling;
                if (target >= gap_end) continue;

                Function nf;
                nf.start_addr = target;
                nf.end_addr = gap_end;
                nf.size = nf.end_addr - nf.start_addr;
                nf.name = fmt::format("func_{:08X}", nf.start_addr);
                nf.has_prologue = false;
                nf.has_epilogue = false;
                nf.stack_frame_size = 0;
                nf.is_data_section = false;
                new_funcs.push_back(nf);
                known_addrs.insert(nf.start_addr);
                affected.insert(nf.start_addr);
            }

            for (auto& [func_start, targets] : splits_by_func) {
                std::sort(targets.begin(), targets.end());

                for (auto& f : functions_mut) {
                    if (f.start_addr != func_start) continue;
                    if (targets.back() >= f.end_addr) break;

                    uint32_t orig_end = f.end_addr;
                    bool orig_data = f.is_data_section;

                    f.end_addr = targets[0];
                    f.size = f.end_addr - f.start_addr;
                    affected.insert(f.start_addr);

                    for (size_t ti = 0; ti < targets.size(); ti++) {
                        Function nf;
                        nf.start_addr = targets[ti];
                        nf.end_addr = (ti + 1 < targets.size()) ? targets[ti + 1] : orig_end;
                        nf.size = nf.end_addr - nf.start_addr;
                        nf.name = fmt::format("func_{:08X}", nf.start_addr);
                        nf.has_prologue = false;
                        nf.has_epilogue = false;
                        nf.stack_frame_size = 0;
                        nf.is_data_section = orig_data;
                        new_funcs.push_back(nf);
                        known_addrs.insert(nf.start_addr);
                        affected.insert(nf.start_addr);
                    }
                    break;
                }
            }

            functions_mut.insert(functions_mut.end(), new_funcs.begin(), new_funcs.end());
            std::sort(functions_mut.begin(), functions_mut.end(),
                [](const Function& a, const Function& b) { return a.start_addr < b.start_addr; });

            // Rebuild CFGs for affected functions
            ControlFlowAnalyzer cfg_analyzer(exe_);
            cfgs_to_scan.clear();
            for (auto& f : functions_mut) {
                if (affected.count(f.start_addr)) {
                    cfgs_mut.set(f.start_addr, cfg_analyzer.analyze_function(f));
                    cfgs_to_scan.insert(f.start_addr);
                }
            }

            total_new += (int)new_funcs.size();
            fmt::print("  Created {} new entry points\n", new_funcs.size());
        }

        if (total_new > 0) {
            fmt::print("Pre-pass total: {} new entry points, {} functions now\n",
                       total_new, functions_mut.size());
        }
        if (!converged) {
            fmt::print("WARNING: mid-function split pre-pass did NOT converge after {} passes; "
                       "remaining targets will dispatch-miss at runtime\n", MAX_PASSES);
        }
    }

    set_known_functions(known_addrs);

    // Generate all functions first (to collect names)
    auto gen_funcs = generate_all_functions(functions_mut, cfgs_mut);

    // Forward declarations for all functions
    if (!gen_funcs.empty()) {
        ss << "/* Forward declarations */\n";
        for (const auto& gen_func : gen_funcs) {
            ss << gen_func.signature << ";\n";
        }
        for (const auto& decl : alias_body_decls_) ss << decl << ";\n";
        ss << "\n";
    }

    // Function definitions
    for (const auto& gen_func : gen_funcs) {
        ss << gen_func.full_code << "\n";
    }

    // Stash for the split-shard writer (main_psx); copy is intentional so the
    // caller can consume it after generate_file() returns the monolith text.
    last_gen_funcs_ = gen_funcs;

    // Preserve the exact post-split CFG inventory used by the emitted C. The
    // dispatch generator consumes this so synthesized fallthrough functions
    // receive the same byte-precise native-validity ranges as ordinary entries.
    last_ranges_manifest_ = generate_ranges_manifest(functions_mut, cfgs_mut);
    last_functions_ = std::move(functions_mut);
    last_cfgs_ = std::move(cfgs_mut);

    return ss.str();
}

std::string CodeGenerator::generate_ranges_manifest(
    const std::vector<Function>& functions,
    const ControlFlowGraphs& cfgs) {

    std::stringstream ss;
    ss << "# psxrecomp overlay code-range manifest v1\n";
    ss << "# F <entry>   one per function (virtual entry address)\n";
    ss << "# R <lo> <len>  one per coalesced code range (hex, virtual)\n";

    for (const auto& func : functions) {
        auto it = cfgs.find(func.start_addr);
        if (it == cfgs.end()) continue;
        const ControlFlowGraph& cfg = it->second;

        // Byte intervals [start_addr, end_addr+4) per block (end_addr is the
        // last instruction, inclusive).
        std::vector<std::pair<uint32_t, uint32_t>> iv;
        for (const auto& [baddr, blk] : cfg.blocks) {
            (void)baddr;
            uint32_t lo = blk.start_addr;
            uint32_t hi = blk.end_addr + 4u;
            /* translate_basic_block clones an out-of-block delay slot when the
             * control-flow instruction itself is the block's last word.  That
             * cloned instruction is compiled code too: include it in the exact
             * validity range so its bytes participate in the candidate CRC and
             * page-generation watch.  Otherwise a later write to the slot could
             * leave stale native semantics callable. */
            if (blk.exit_instr.has_delay_slot &&
                blk.exit_instr.type != ControlFlowType::None &&
                blk.exit_instr.address == blk.end_addr && hi <= UINT32_MAX - 4u) {
                hi += 4u;
            }
            /* A validity range may never claim a byte the shard never saw.
             * The candidate CRC and the page-generation watch are computed
             * over these ranges, so a range past the image end would validate
             * the shard against bytes that were not part of its input — the
             * cache would then "confirm" garbage.
             *
             * Two ways the +4 above can overrun, both real:
             *   - a block leading at a trailing guard word (the defect this
             *     manifest is a second-order victim of; fixed upstream by the
             *     analysis bound, clamped here as well so the invariant does
             *     not depend on that fix staying in place), and
             *   - a branch-likely opcode (0x14-0x17, RESERVED on the R3000A)
             *     as the image's very last word. translate_basic_block
             *     short-circuits those into an inline RI raise BEFORE reading
             *     any delay slot, so the mandatory-delay-slot throw never
             *     fires and generation succeeds with hi == image_end + 4.
             * Clamp to the READ bound, not the analysis bound: a guard word
             * genuinely IS compiled into the shard when it serves as a delay
             * slot, and must participate in the CRC. */
            const uint32_t image_hi = exe_.end_address();
            if (hi > image_hi) hi = image_hi;
            if (hi > lo) iv.emplace_back(lo, hi);
        }
        if (iv.empty()) continue;

        // Merge overlapping/adjacent intervals. A gap > 0 between blocks is
        // non-code (e.g. a jump table) and is intentionally left out.
        std::sort(iv.begin(), iv.end());
        std::vector<std::pair<uint32_t, uint32_t>> merged;
        for (const auto& r : iv) {
            if (!merged.empty() && r.first <= merged.back().second) {
                if (r.second > merged.back().second) merged.back().second = r.second;
            } else {
                merged.push_back(r);
            }
        }

        ss << fmt::format("F {:08X}\n", func.start_addr);
        for (const auto& r : merged)
            ss << fmt::format("R {:08X} {:X}\n", r.first, r.second - r.first);
    }
    return ss.str();
}

} // namespace PSXRecomp
