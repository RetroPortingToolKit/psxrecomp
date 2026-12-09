/* dma.h — PS1 DMA controller simulation (Phase 3).
 *
 * 7 DMA channels:
 *   Ch0: MDEC in       0x1F801080
 *   Ch1: MDEC out      0x1F801090
 *   Ch2: GPU           0x1F8010A0
 *   Ch3: CDROM         0x1F8010B0
 *   Ch4: SPU           0x1F8010C0
 *   Ch5: PIO           0x1F8010D0
 *   Ch6: OTC           0x1F8010E0
 *
 * Global:
 *   DPCR: 0x1F8010F0   (DMA control — enable bits per channel)
 *   DICR: 0x1F8010F4   (DMA interrupt control)
 */

#ifndef PSXRECOMP_DMA_H
#define PSXRECOMP_DMA_H

#include <stdint.h>
#include "psx_diagnostics_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

void     dma_init(void);
uint32_t dma_read(uint32_t addr);
void     dma_write(uint32_t addr, uint32_t val);
void     dma_write_masked(uint32_t addr, uint32_t val, uint32_t mask);
void     dma_advance(uint32_t cycles);
/* Cycle-budgeted precise event slicing: guest CPU cycles until a DELIVERABLE
 * DMA IRQ (bit3 unmasked in i_mask). UINT32_MAX if none. */
uint32_t dma_cycles_to_irq(uint32_t i_mask);
/* Mask-blind scheduler boundary: next selected DMA publication or delayed
 * completion, not merely the final IRQ. REFERENCE exposes individual words;
 * native MDEC jobs coalesce to a FIFO-sized minimum publication threshold.
 * A late service consumes all overdue ready words rather than losing credit. */
uint32_t dma_cycles_to_internal_event(void);
/* Strict deliverability form for wait-loop elision: unlike the conservative
 * scheduler bound, ignores channel completions whose DICR IRQ is disabled. */
uint32_t dma_cycles_to_deliverable_irq(uint32_t i_mask);
uint32_t dma_get_dicr(void);
uint32_t dma_get_dpcr(void);
int      dma_cdrom_transfer_active(void);
int      dma_gpu_linked_list_active(void);
/* Future guest-RAM ownership, distinct from a completion-only busy bit.
 * Conservative for pending/async transfers; false after synchronous payload
 * movement even while its authentic completion IRQ is still delayed. */
int      dma_channel_retains_ram(unsigned channel);
/* RAM-side effects of a completed CD-ROM (ch3) transfer of host-supplied
 * sector data, for seamless-loading adapters serving a game's own CdGetSector
 * or read loop: overlay capture before the first word, per-word RAM stores
 * under DMA attribution, executable-page invalidation, the CD DMA log (when
 * lba >= 0) and overlay capture on completion. Channel registers, IRQs and
 * guest timing are untouched. dest/bytes word aligned; returns 0 if the span
 * leaves live RAM. */
int      dma_host_cdrom_write(uint32_t dest, const uint8_t* src, uint32_t bytes, int lba);

typedef struct DMAChannelDebugState {
    uint32_t madr;
    uint32_t bcr;
    uint32_t chcr;
    uint32_t active;
    uint32_t remaining_words;
    uint32_t cycles_accum;
} DMAChannelDebugState;

typedef struct DMADebugState {
    uint32_t dpcr;
    uint32_t dicr;
    DMAChannelDebugState channels[7];
} DMADebugState;

typedef struct DMATraceEntry {
    uint64_t seq;
    uint32_t frame;
    uint32_t kind;
    uint32_t channel;
    uint32_t total_words;
    uint32_t addr;
    uint32_t val;
    uint32_t mask;
    uint32_t madr;
    uint32_t bcr;
    uint32_t chcr;
    uint32_t dpcr;
    uint32_t dicr_before;
    uint32_t dicr_after;
    uint32_t i_stat_before;
    uint32_t i_stat_after;
    uint32_t func;
    uint32_t pc;
} DMATraceEntry;

#define DMA_TRACE_CAP PSX_DIAGNOSTIC_RING_CAP(1 << 14)
#define DMA_CDROM_HISTORY_CAP PSX_DIAGNOSTIC_RING_CAP(1 << 13)
#define DMA_CDROM_HISTORY_WORDS 16

typedef struct DMACDROMHistoryEntry {
    uint64_t seq;
    uint32_t frame_start;
    uint32_t frame_end;
    uint32_t start_addr;
    uint32_t final_addr;
    uint32_t requested_words;
    uint32_t moved_words;
    uint32_t bcr;
    uint32_t chcr;
    uint32_t dpcr;
    uint32_t dicr_start;
    uint32_t dicr_end;
    uint32_t i_stat_start;
    uint32_t i_stat_end;
    uint32_t func;
    uint32_t pc;
    int lba;
    int sector_size;
    int sector_read_pos_start;
    int sector_read_pos_end;
    uint8_t mode;
    uint8_t sector_available_start;
    uint8_t sector_available_end;
    uint8_t completed;
    uint8_t first_count;
    uint8_t last_count;
    uint32_t first_words[DMA_CDROM_HISTORY_WORDS];
    uint32_t last_words[DMA_CDROM_HISTORY_WORDS];
} DMACDROMHistoryEntry;

/* GPU (CH2) linked-list / ordering-table walk observability.
 *
 * These counters make DMA2 geometry loss countable without screenshots:
 *   - starts_dropped: the guest asked for a new OT transfer while the previous
 *     walk was still running. start_async_gpu_linked_list() returns early in
 *     that case, so a whole ordering table is never sent to GP0.
 *   - chcr_reads_in_walk: guest polls of CHCR(2) while the linked-list walk is
 *     still active, useful for distinguishing timeout loops from blind aborts.
 */
typedef struct {
    uint32_t pc;      /* guest PC of the CHCR store that aborted the walk */
    uint32_t chcr;    /* CHCR value after that store */
    uint32_t nodes;   /* ordering-table nodes walked before the abort */
    uint32_t words;   /* DMA words read before the abort, including headers */
    uint32_t cycles;  /* guest cycles the walk had been running */
    uint32_t polls;   /* guest reads of CHCR(2) during this walk */
} DMAGpuOtCancel;

#define DMA_GPU_OT_CANCEL_RING 8

typedef struct {
    uint64_t starts;
    uint64_t starts_dropped;
    uint64_t completes;
    uint64_t cancels;
    uint32_t nodes_last;
    uint32_t nodes_max;
    uint32_t words_last;
    uint32_t words_max;
    uint64_t cycles_last;
    uint64_t cycles_max;
    uint8_t  active;
    uint64_t chcr_reads_total;
    uint64_t chcr_reads_in_walk;
    uint32_t initiator_pc;
    uint32_t cancel_ring_count;
    DMAGpuOtCancel cancel_ring[DMA_GPU_OT_CANCEL_RING];
} DMAGpuOtStats;

uint64_t dma_debug_get_trace(const DMATraceEntry** out_entries);
void dma_debug_clear_trace(void);
void dma_debug_get_state(DMADebugState* out);
void dma_debug_get_gpu_ot_stats(DMAGpuOtStats* out);
uint64_t dma_debug_get_cdrom_history(const DMACDROMHistoryEntry** out_entries);
void dma_debug_clear_cdrom_history(void);

/* Always-on record of every CPU hold for a kicked GPU linked-list walk
 * (the kicking store returns only when the walk ends). Ring is the newest
 * DMA_GPU_HOLD_RING_CAP holds; stats are cumulative since boot. */
#define DMA_GPU_HOLD_RING_CAP PSX_DIAGNOSTIC_RING_CAP(4096u)
typedef struct {
    uint64_t seq;
    uint64_t cycle;         /* guest cycle at the kick */
    uint32_t held_cycles;   /* guest cycles the CPU was held */
    uint32_t words;         /* list words the walk moved during the hold */
    uint32_t steps;         /* advance+service iterations the hold ran */
    uint32_t host_us;       /* host wall time spent inside the hold */
    uint32_t frame;
    uint32_t kick_pc;       /* guest store PC that kicked the walk */
    uint32_t madr;
    uint8_t  in_exception;  /* kick came from inside an exception handler */
    uint8_t  still_active;  /* hold ended with the walk still running */
} DMAGpuHoldEntry;
typedef struct {
    uint64_t count, held_cycles, host_us, words, steps;
    uint64_t exc_count, exc_held_cycles, exc_host_us;
} DMAGpuHoldStats;
void dma_debug_get_gpu_hold(DMAGpuHoldStats *out_stats,
                            const DMAGpuHoldEntry **out_ring);
typedef struct {
    uint64_t lists, nodes, words, direct_words, observed_words, service_requests, fallbacks;
} DMAGpuNativeStats;
void dma_debug_get_gpu_native(DMAGpuNativeStats *out);

#ifdef __cplusplus
}
#endif

#endif /* PSXRECOMP_DMA_H */
