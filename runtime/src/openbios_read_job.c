/* Build-selected OpenBIOS blocking CD request. All continuation state lives
 * in the original guest frame/registers: no host stack survives a dispatch,
 * IRQ, thread switch, snapshot or rollback. Commands and TestEvent still use
 * the guest A0/B0 vectors, including installed hooks and error callbacks. */
#include "cpu_state.h"
#include "interrupts.h"
#include "psx_cycles.h"

extern void psx_lle_OpenBIOS_func_1FC048FC(CPUState *cpu);
/* Diagnostic totals only; never read by simulation or serialized as job state.
 * started, finished, failed, deadline waits, elapsed deadline-wait cycles. */
uint64_t g_psx_openbios_read_jobs[5];

/* g_cdEventERR, g_cdEventEND and g_cdEventDNE: the request's event handles. */
enum { EVENT_ERR = 0x61FC, EVENT_END = 0x6200, EVENT_DNE = 0x6208 };

static void constant(CPUState *cpu, unsigned reg, uint32_t value) {
    cpu->gpr[reg] = value;
    /* Integer service values have exact halves, no inherited projection. */
    PGXP_ALU(0x3C000000u | (reg << 16u) | (value >> 16u),
             value & 0xFFFF0000u, 0u, 0u);
    PGXP_ALU(0x34000000u | (reg << 21u) | (reg << 16u) | (value & 0xFFFFu),
             value, value & 0xFFFF0000u, 0u);
}

static void call(CPUState *cpu, uint32_t vector, uint32_t selector,
                 uint32_t resume) {
    /* The image calls through its syscall thunks: li t2,vector; jr t2; li t1. */
    constant(cpu, 10, vector);
    constant(cpu, 9, selector);
    constant(cpu, 31, resume);
    cpu->pc = vector;
}

static void test(CPUState *cpu, uint32_t handle_word, uint32_t resume) {
    cpu->gpr[4] = cpu->read_word(handle_word);
    PGXP_LOAD(0x8C040000u, handle_word, cpu->gpr[4]);
    call(cpu, 0xB0u, 0x0Bu, resume);
}

static void error(CPUState *cpu, uint32_t code, uint32_t resume) {
    constant(cpu, 4, 0x44u);
    constant(cpu, 5, code);
    call(cpu, 0xA0u, 0xA1u, resume);
}

static void retry(CPUState *cpu, uint32_t code) {
    constant(cpu, 19, cpu->gpr[19] - 1u);
    error(cpu, code, 0xBFC04B38u);
}

static int stock_event_poll(CPUState *cpu) {
    /* A custom TestEvent/vector may do work on each poll. Keep calling it
     * without deadline skips. Recheck at each wait; callbacks may patch it. */
    static const uint32_t vector[] = { 0x24080F84u, 0x01000008u, 0u };
    static const uint32_t handler[] = {
        0x3C080000u, 0x2508600Cu, 0x00095080u, 0x01485020u,
        0x8D4A0000u, 0x240800B0u, 0x01400008u, 0x00000000u
    };
    /* testEvent runs from kernel RAM, so its body can be patched too. */
    static const uint32_t test_event[] = {
        0x3084FFFFu, 0x000410C0u, 0x3C030000u, 0x00441023u,
        0x8C630120u, 0x00021080u, 0x00621821u, 0x8C650004u,
        0x24044000u, 0x14A40004u, 0x00001025u, 0x24022000u,
        0xAC620004u, 0x24020001u, 0x03E00008u, 0x00000000u
    };
    if ((cpu->read_word(0x6038u) & 0x1FFFFFFFu) != 0x3B50u) return 0;
    for (unsigned i = 0; i < sizeof(vector) / sizeof(vector[0]); ++i)
        if (cpu->read_word(0xB0u + i * 4u) != vector[i]) return 0;
    for (unsigned i = 0; i < sizeof(handler) / sizeof(handler[0]); ++i)
        if (cpu->read_word(0xF84u + i * 4u) != handler[i]) return 0;
    for (unsigned i = 0; i < sizeof(test_event) / sizeof(test_event[0]); ++i)
        if (cpu->read_word(0x3B50u + i * 4u) != test_event[i]) return 0;
    return 1;
}

static void wait(CPUState *cpu, uint32_t resume) {
    cpu->pc = resume;
    /* The deadline accessor describes future events. A delivery already due
     * (including a deferred thread switch) must run before waiting again. */
    if (psx_interrupt_delivery_needed(cpu)) {
        psx_check_interrupts_at(cpu, resume);
        return;
    }
    uint32_t cycles = 32u;
    if (stock_event_poll(cpu)) {
        cycles = psx_idle_cycles_to_next_observable_event();
        /* Bound host maintenance as well as device/audio/IRQ progress. Device
         * service replays masked intermediate events inside this interval. */
        if (cycles > 16384u) cycles = 16384u;
        if (cycles == 0u) cycles = 1u;
        ++g_psx_openbios_read_jobs[3];
        g_psx_openbios_read_jobs[4] += cycles;
    }
    psx_advance_cycles(cycles);
    psx_check_interrupts_at(cpu, resume);
}

/* s1 holds the sector count for the whole request, or -1 once it failed. */
static void finish(CPUState *cpu) {
    uint32_t result = cpu->gpr[17];
    ++g_psx_openbios_read_jobs[1];
    if (result == UINT32_MAX) ++g_psx_openbios_read_jobs[2];
    uint32_t sp = cpu->gpr[29];
    cpu->gpr[31] = cpu->read_word(sp + 60u);
    PGXP_LOAD(0x8FBF003Cu, sp + 60u, cpu->gpr[31]);
    cpu->gpr[2] = result;
    PGXP_ALU(0x02201025u, result, result, 0u);
    for (unsigned i = 0; i < 8; ++i) {
        cpu->gpr[16u + i] = cpu->read_word(sp + 28u + i * 4u);
        PGXP_LOAD(0x8FB0001Cu + (i << 16u) + i * 4u,
                  sp + 28u + i * 4u, cpu->gpr[16u + i]);
    }
    constant(cpu, 29, sp + 64u);
    cpu->pc = cpu->gpr[31];
}

static uint32_t bcd(uint32_t value) { return (value / 10u) * 16u + value % 10u; }

void OpenBIOS_func_1FC048FC(CPUState *cpu) {
    uint32_t pc = cpu->pc & 0x1FFFFFFFu;
    /* Coarse native work charge, separate from elapsed device wait time. */
    psx_cpu_charge(32u);
    switch (pc) {
    case 0u:
    case 0x1FC048FCu: {
        /* Preserve signed-LBA overflow/negative behavior through the LLE
         * route, before creating a native frame. Normal disc LBAs are >=0. */
        if (cpu->gpr[5] > 0x7FFFFF69u) {
            psx_lle_OpenBIOS_func_1FC048FC(cpu);
            return;
        }
        ++g_psx_openbios_read_jobs[0];
        uint32_t lba = cpu->gpr[5] + 150u;
        uint32_t sp = cpu->gpr[29] - 64u;
        cpu->write_word(sp + 60u, cpu->gpr[31]);
        PGXP_STORE(0xAFBF003Cu, sp + 60u, cpu->gpr[31]);
        for (unsigned i = 0; i < 8; ++i) {
            cpu->write_word(sp + 28u + i * 4u, cpu->gpr[16u + i]);
            PGXP_STORE(0xAFB0001Cu + (i << 16u) + i * 4u,
                       sp + 28u + i * 4u, cpu->gpr[16u + i]);
        }
        cpu->write_word(sp + 72u, cpu->gpr[6]);
        PGXP_STORE(0xAFA60048u, sp + 72u, cpu->gpr[6]);
        cpu->write_byte(sp + 16u, (uint8_t)bcd(lba / 4500u));
        cpu->write_byte(sp + 17u, (uint8_t)bcd((lba % 4500u) / 75u));
        cpu->write_byte(sp + 18u, (uint8_t)bcd(lba % 75u));
        constant(cpu, 29, sp);
        cpu->gpr[17] = cpu->gpr[4];
        PGXP_ALU(0x00808825u, cpu->gpr[17], cpu->gpr[4], 0u);
        constant(cpu, 19, 10u);
        constant(cpu, 20, 0xBFC00310u);
        constant(cpu, 16, 0xBFC0040Cu);
        constant(cpu, 21, 0u);
        goto seek;
    }
    case 0x1FC04A04u:
    case 0x1FC04A08u:
    seek:
        constant(cpu, 18, 99999u);
        goto submit_seek;
    case 0x1FC04A0Cu:
    submit_seek:
        constant(cpu, 4, cpu->gpr[29] + 16u);
        call(cpu, 0xA0u, 0x78u, 0xBFC04A14u);
        return;
    case 0x1FC04A14u:
        if (!cpu->gpr[2]) {
            constant(cpu, 18, cpu->gpr[18] - 1u);
            if (cpu->gpr[18]) goto submit_seek;
            error(cpu, 0x0Bu, 0xBFC04AC4u);
            return;
        }
        constant(cpu, 22, 0u);
        /* fall through */
    case 0x1FC04A24u:
        test(cpu, EVENT_DNE, 0xBFC04A30u);
        return;
    case 0x1FC04A30u:
        if (!cpu->gpr[2]) {
            constant(cpu, 18, 0x10000u);
            test(cpu, EVENT_ERR, 0xBFC04B04u);
            return;
        }
        constant(cpu, 18, 99999u);
        constant(cpu, 23, 0xBFC00328u);
        goto submit_read;
    case 0x1FC04B04u:
        if (cpu->gpr[2]) retry(cpu, 0x0Cu);
        else wait(cpu, 0xBFC04A24u);
        return;
    case 0x1FC04A44u:
    submit_read:
        cpu->gpr[4] = cpu->gpr[17];
        PGXP_ALU(0x02202025u, cpu->gpr[4], cpu->gpr[17], 0u);
        cpu->gpr[5] = cpu->read_word(cpu->gpr[29] + 72u);
        PGXP_LOAD(0x8FA50048u, cpu->gpr[29] + 72u, cpu->gpr[5]);
        constant(cpu, 6, 0x80u);
        call(cpu, 0xA0u, 0x7Eu, 0xBFC04A54u);
        return;
    case 0x1FC04A54u:
        if (!cpu->gpr[2]) {
            constant(cpu, 18, cpu->gpr[18] - 1u);
            if (cpu->gpr[18]) goto submit_read;
            error(cpu, 0x0Cu, 0xBFC04AC4u);
            return;
        }
        constant(cpu, 23, 0u);
        constant(cpu, 18, 0u);
        /* fall through */
    case 0x1FC04A68u:
        test(cpu, EVENT_DNE, 0xBFC04A74u);
        return;
    case 0x1FC04A74u:
        if (cpu->gpr[2]) finish(cpu);
        else test(cpu, EVENT_ERR, 0xBFC04A88u);
        return;
    case 0x1FC04A88u:
        if (cpu->gpr[2]) retry(cpu, 0x16u);
        else test(cpu, EVENT_END, 0xBFC04A9Cu);
        return;
    case 0x1FC04A9Cu:
        if (cpu->gpr[2]) error(cpu, 0x17u, 0xBFC04AC4u);
        else wait(cpu, 0xBFC04A68u);
        return;
    case 0x1FC04B38u:
        /* A failed seek and a failed read spend the same ten attempts. */
        if (cpu->gpr[19]) goto seek;
        error(cpu, 0x0Cu, 0xBFC04AC4u);
        return;
    case 0x1FC04AC4u:
        constant(cpu, 17, UINT32_MAX);
        finish(cpu);
        return;
    default:
        /* Other original interior entries are not native continuation sites.
         * Their unchanged body remains available (e.g. diagnostic dispatch). */
        psx_lle_OpenBIOS_func_1FC048FC(cpu);
        return;
    }
}
