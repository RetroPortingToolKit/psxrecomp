/* Two Psy-Q install forms in the compiled BIOS exception path. The active
 * backend owns the bounds and continuation. Check live words on every entry:
 * the card driver can replace a slot without changing the rest of the page.
 * An unrecognized install must still execute from RAM. */
#include "psx_bios_image.h"
#include "psx_direct_memory.h"

uint64_t psx_native_exception_saves, psx_native_card_calls;

/* The surrounding dispatch frame restores both observer flags on return.
 * Publish before the nested call, since the handler can exit via RFE. */
static void enter_native_install(uint32_t words) {
    g_dirty_interp_active = 0;
    g_exec_phase = 3;
    ++g_dirty_ram_native_handoffs;
#ifdef PSX_EXECUTION_COUNTS
    psx_native_instruction_count_add(words);
#else
    (void)words;
#endif
}

static int native_install_ram_address(uint32_t addr) {
    const uint32_t segment = addr >> 29;
    return segment == 0 || segment == 4 || segment == 5;
}

static int native_kernel_install(CPUState *cpu, uint32_t addr, uint32_t stop) {
    const uint32_t phys = addr & 0x1fffffffu;
    if (phys >= DIRTY_RAM_KERNEL_WINDOW_END || !native_install_ram_address(addr) ||
        g_ds_recording || g_psx_render_pass_active || g_dma_exec_depth ||
        s_ld_pend_armed || g_precise_mode || g_ls_replay_active || g_ls_mode)
        return 0;
    const PsxKernelPatchRange *slot = NULL;
    for (uint32_t i = 0; i < psx_bios_kernel_patch_range_count; ++i) {
        if (psx_bios_kernel_patch_ranges[i].lo == phys) {
            slot = &psx_bios_kernel_patch_ranges[i];
            break;
        }
    }
    if (!slot || slot->hi > DIRTY_RAM_KERNEL_WINDOW_END) return 0;
    const uint32_t size = slot->hi - phys;
    if ((stop && stop - addr < size) ||
        (g_psx_mod_instruction_hooks && psx_mod_instruction_range_has_hook(addr, addr + size)) ||
        !psx_kernel_bless_dispatchable(slot->hi)) return 0;

    if (size == 48u) {
        /* _patch_gte moves the register save earlier to read Cause. Both
         * loads and the COP0 read have an explicit delay-slot NOP. */
        static const uint32_t save[] = {
            0x241a0100, 0x8f5a0008, 0, 0x8f5a0000, 0, 0x235a0008,
            0xaf410004, 0xaf420008, 0xaf43000c, 0xaf5f007c, 0x40026800, 0
        };
        for (unsigned i = 0; i < sizeof save / sizeof save[0]; ++i)
            if (fetch_word(phys + i * 4u) != save[i]) return 0;
        /* Only take the fast path for a thread record in ordinary RAM.
         * Check before any architectural effect, including the first load. */
        if (cpu->read_word != psx_read_word || cpu->write_word != psx_write_word)
            return 0;
        const uint32_t thread = fetch_word(0x108u);
        const uint32_t pointer = thread & 0x1fffffffu;
        if ((thread & 3u) || !native_install_ram_address(thread) || pointer >= psx_ram_live_bytes())
            return 0;
        const uint32_t tcb = fetch_word(pointer);
        const uint32_t base = tcb & 0x1fffffffu;
        if ((tcb & 3u) || !native_install_ram_address(tcb) || base < 0x100u ||
            base > psx_ram_live_bytes() - 0x88u ||
            (base + 0x88u > phys && base < slot->hi)) return 0;
        enter_native_install(12u);
        ++psx_native_exception_saves;
        psx_cpu_charge(16u);
        cpu->gpr[26] = 0x100u;
        psx_pgxp_alu(cpu, save[0], 0x100u, 0, 0x100u);
        cpu->gpr[26] = cpu->read_word(0x108u);
        psx_pgxp_load(cpu, save[1], 0x108u, cpu->gpr[26]);
        cpu->gpr[26] = cpu->read_word(thread);
        psx_pgxp_load(cpu, save[3], thread, cpu->gpr[26]);
        cpu->gpr[26] += 8u;
        psx_pgxp_alu(cpu, save[5], cpu->gpr[26], tcb, 8u);
        for (unsigned i = 6; i < 10; ++i) {
            const uint32_t value = cpu->gpr[(save[i] >> 16) & 31u];
            const uint32_t dest = cpu->gpr[26] + (save[i] & 0xffffu);
            g_debug_last_store_pc = addr + i * 4u;
            cpu->write_word(dest, value);
            psx_pgxp_store(cpu, save[i], dest, value);
        }
        cpu->gpr[2] = cpu->cop0[13];
        psx_pgxp_alu(cpu, save[10], cpu->gpr[2], 0, 0);
        cpu->pc = addr + size;
    } else if (size == 16u) {
        /* lui v0,hi / addiu v0,v0,lo / jalr ra,v0 / nop. Use the normal
         * nested call contract so the installed handler may unwind. */
        const uint32_t hi = fetch_word(phys), lo = fetch_word(phys + 4u);
        if ((hi >> 16) != 0x3c02u || (lo >> 16) != 0x2442u ||
            fetch_word(phys + 8u) != 0x0040f809u || fetch_word(phys + 12u)) return 0;
        const uint32_t imm = (uint32_t)(int32_t)(int16_t)lo;
        const uint32_t target = (hi << 16) + imm;
        if (!target || (target >= phys && target < slot->hi) || (target & 3u) || target >= DIRTY_RAM_KERNEL_WINDOW_END ||
            !psx_kernel_bless_dispatchable(target)) return 0;
        enter_native_install(4u);
        ++psx_native_card_calls;
        psx_cpu_charge(4u);
        cpu->gpr[2] = hi << 16;
        psx_pgxp_alu(cpu, hi, cpu->gpr[2], 0, 0);
        cpu->gpr[2] = target;
        psx_pgxp_alu(cpu, lo, target, hi << 16, imm);
        cpu->gpr[31] = addr + size;
        uint32_t next;
        if (!dispatch_nonlocal_call(cpu, target, addr + size, &next))
            cpu->pc = next;
    } else return 0;
    return 1;
}
