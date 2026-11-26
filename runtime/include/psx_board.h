#ifndef PSX_BOARD_H
#define PSX_BOARD_H
#include <stddef.h>
#include <stdint.h>
#include "psx_board_config.h"
#include "psx_board_frontend.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef enum PsxBoardBusResult {
    PSX_BOARD_UNHANDLED = 0,
    PSX_BOARD_HANDLED = 1,
    PSX_BOARD_INVALID = -1
} PsxBoardBusResult;

typedef struct PsxBoardBusRegion {
    uint32_t lo, hi; /* physical half-open aperture; no overlap allowed */
    unsigned widths; /* OR of supported byte widths: 1 | 2 | 4 */
    void *context;
    PsxBoardBusResult (*read)(void *, uint32_t, unsigned, uint32_t *, uint64_t);
    PsxBoardBusResult (*write)(void *, uint32_t, unsigned, uint32_t, uint64_t);
    /* Side-effect-free loaded-image view for instruction identity, debug
     * inspection and guarded mod writes. Device MMIO must not expose one.
     * Backing stays writable; the transaction owner supplies byte guards,
     * conflict/fingerprint checking and dispatch invalidation/rollback. */
    uint8_t *(*image)(void *, uint32_t, size_t *contiguous);
} PsxBoardBusRegion;

typedef struct PsxBoardDescriptor {
    const char *id;
    uint32_t version;
    const char *display_name;
    const char *qualification;
    const PsxBoardBusRegion *regions;
    uint32_t region_count;
    /* Initialization binds host-owned input/storage. reset changes device
     * state only. No callback may reenter guest execution or call the UI. */
    int (*initialize)(void);
    void (*reset)(void);
    void (*destroy)(void);
    /* Absolute guest CPU cycles. advance publishes device IRQ lines before
     * returning; next_event must be strictly after the serviced time. */
    void (*advance)(uint64_t);
    uint64_t (*next_event)(void);
    uint32_t state_bytes;
    int (*save)(uint8_t *, uint32_t);
    int (*load)(const uint8_t *, uint32_t);
    /* Independent board DACs add to the 44.1 kHz host block after the SPU
     * model, before presentation mods/mute. Called on the emulation thread. */
    void (*mix_audio)(int16_t *, uint32_t);
    /* Optional board-native saves use the launcher's resolved per-game save
     * directory. Called after initialization/reset, before guest execution.
     * UTF-8 host paths never enter serialized guest/device state. */
    int (*bind_save_directory)(const char *);
    int (*flush_saves)(void);
    const PsxBoardFrontend *frontend;
    /* Immutable original loaded input identity, independent of archive names
     * and subsequent guarded in-memory image patches. */
    int (*input_digest)(uint8_t out[32]);
    /* Reserve/remember original loaded-image bytes before a host mod store.
     * No guest bus write is implied. Return 0 before mutation on failure. */
    int (*prepare_image_write)(uint32_t physical_address,unsigned width);
} PsxBoardDescriptor;

/* External providers export this one immutable descriptor only in an explicit
 * external-board build. Ordinary PS1 binaries never link an arcade provider. */
#if PSX_BOARD_EXTERNAL
extern const PsxBoardDescriptor psx_board_external;
#endif
const PsxBoardDescriptor *psx_board_get(void);
const char *psx_board_validate(const PsxBoardDescriptor *board);
int psx_board_initialize(void);
int psx_board_claims(uint32_t physical_address);
void psx_board_reset(void);
void psx_board_destroy(void);
PsxBoardBusResult psx_board_read(uint32_t, unsigned, uint32_t *, uint64_t);
PsxBoardBusResult psx_board_write(uint32_t, unsigned, uint32_t, uint64_t);
uint8_t *psx_board_image(uint32_t, size_t *contiguous);
/* Atomic little-endian host store into loaded image views (1/2/4 bytes).
 * 1 success, 0 not fully image-backed, -1 preparation failure; never MMIO. */
int psx_board_write_image(uint32_t address,uint32_t value,unsigned width);
void psx_board_advance(uint64_t cycles);
uint64_t psx_board_next_event(void);
uint32_t psx_board_state_bytes(void);
int psx_board_save(uint8_t *, uint32_t);
int psx_board_load(const uint8_t *, uint32_t);
void psx_board_mix_audio(int16_t *, uint32_t);
int psx_board_bind_save_directory(const char *);
int psx_board_flush_saves(void);

#ifdef __cplusplus
}
#endif
#endif
