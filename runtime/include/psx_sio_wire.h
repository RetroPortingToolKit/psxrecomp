#ifndef PSX_SIO_WIRE_H
#define PSX_SIO_WIRE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* SIO0 synchronous transport for boards with real serial peripheral pins.
 * No pad/card byte protocol or guest execution lives here. The owner merges
 * deadlines with its peripherals on one integer device timeline. */
typedef struct PsxSioWire {
    uint64_t now, deadline, phase_floor, irq_edges;
    uint32_t timeline_hz, source_hz, phase_remainder;
    uint16_t mode, control, baud;
    uint8_t holding, holding_full, latched_tx_enable;
    uint8_t tx_shift, rx_shift, bits_left, rx_count;
    uint8_t fifo[8], dsr_level, irq;
} PsxSioWire;

typedef struct PsxSioWirePins {
    void *context;
    void (*clock)(void *, int, uint64_t);
    void (*txd)(void *, int, uint64_t);
    int (*rxd)(void *);
} PsxSioWirePins;

void psx_sio_wire_init(PsxSioWire *, uint32_t timeline_hz, uint32_t source_hz);
/* One due serial bit, at exactly deadline. Zero reports an unsupported wire
 * format or invalid owner time; it never invents a peripheral response. */
int psx_sio_wire_tick(PsxSioWire *, uint64_t, const PsxSioWirePins *);
void psx_sio_wire_dsr(PsxSioWire *, int electrical_level);
int psx_sio_wire_read(PsxSioWire *, unsigned byte_offset, unsigned width, uint32_t *);
int psx_sio_wire_write(PsxSioWire *, unsigned byte_offset, unsigned width, uint32_t,
                       const PsxSioWirePins *);
#ifdef __cplusplus
}
#endif
#endif
