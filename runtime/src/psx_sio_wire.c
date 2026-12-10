/* SPDX-License-Identifier: BSD-3-Clause
 * Copyright (c) 2026 Matthew Stan
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 * 3. Neither the name of the copyright holder nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 *
 * Register/FIFO contract: PSX-SPX, Serial Interfaces (SIO), checked 2026-11-25.
 * Pin order cross-check: MAME 182207084d1e54dad27d7e67df251f68b90195b3,
 * src/devices/cpu/psx/sio.cpp. This is a standalone transport, not MAME code.
 */
#include "psx_sio_wire.h"
#include <stddef.h>
#include <string.h>

#define TX_EN 0x0001u
#define SELECT 0x0002u
#define RX_FORCE 0x0004u
#define ACK 0x0010u
#define RESET 0x0040u
#define TX_IRQ 0x0400u
#define RX_IRQ 0x0800u
#define DSR_IRQ 0x1000u

static uint32_t status(const PsxSioWire *s) {
    uint32_t result = (!s->holding_full ? 1u : 0u) |
        (s->rx_count ? 2u : 0u) | ((!s->holding_full && !s->bits_left) ? 4u : 0u) |
        (!s->dsr_level ? 0x80u : 0u) | (s->irq ? 0x200u : 0u);
    if (s->deadline != UINT64_MAX && s->deadline > s->now) {
        uint64_t remaining = s->deadline - s->now;
        uint64_t clocks = (remaining * s->source_hz + s->timeline_hz - 1u) / s->timeline_hz;
        result |= (uint32_t)(clocks & 0x1fffffu) << 11;
    }
    return result;
}
static void interrupt_conditions(PsxSioWire *s) {
    int condition = ((s->control & TX_IRQ) && !s->holding_full) ||
        ((s->control & RX_IRQ) && s->rx_count >= (1u << ((s->control >> 8) & 3u))) ||
        ((s->control & DSR_IRQ) && !s->dsr_level);
    if (condition && !s->irq) { s->irq = 1; ++s->irq_edges; }
}
static unsigned factor(const PsxSioWire *s) {
    unsigned n = s->mode & 3u;
    return n < 2 ? 1u : n == 2 ? 16u : 64u;
}
static int sending(const PsxSioWire *s) {
    return s->bits_left || (s->holding_full && ((s->control & TX_EN) || s->latched_tx_enable));
}
static void next_bit(PsxSioWire *s) {
    uint64_t numerator;
    uint32_t remainder;
    if (!sending(s) || !s->baud || !s->source_hz || !s->timeline_hz) { s->deadline = UINT64_MAX; return; }
    numerator = (uint64_t)s->timeline_hz * factor(s) * s->baud;
    remainder = (uint32_t)(numerator % s->source_hz);
    s->phase_floor += numerator / s->source_hz;
    s->phase_remainder += remainder;
    if (s->phase_remainder >= s->source_hz) {
        ++s->phase_floor; s->phase_remainder -= s->source_hz;
    }
    s->deadline = s->phase_floor + (s->phase_remainder != 0);
}
static void restart_timer(PsxSioWire *s) {
    s->phase_floor = s->now;
    s->phase_remainder = 0;
    next_bit(s);
}
void psx_sio_wire_init(PsxSioWire *s, uint32_t timeline_hz, uint32_t source_hz) {
    memset(s, 0, sizeof *s);
    s->timeline_hz = timeline_hz;
    s->source_hz = source_hz;
    s->dsr_level = 1;
    s->deadline = UINT64_MAX;
}
void psx_sio_wire_dsr(PsxSioWire *s, int level) {
    s->dsr_level = level ? 1 : 0;
    interrupt_conditions(s);
}
int psx_sio_wire_tick(PsxSioWire *s, uint64_t tick, const PsxSioWirePins *pins) {
    if (!pins || !pins->clock || !pins->txd || !pins->rxd ||
        tick != s->deadline || tick < s->now || !s->source_hz || !s->timeline_hz)
        return 0;
    /* The supported synchronous peripheral contract uses idle-high clock and
     * no parity. Reject other wire formats visibly until they are qualified. */
    if (s->mode & 0x110u) return 0;
    s->now = tick;
    if (!s->bits_left) {
        if (!s->holding_full || !((s->control & TX_EN) || s->latched_tx_enable)) return 0;
        s->bits_left = (uint8_t)(5u + ((s->mode >> 2) & 3u));
        s->tx_shift = s->holding;
        s->rx_shift = 0;
        s->holding_full = 0;
    }
    pins->clock(pins->context, 0, tick);
    pins->txd(pins->context, s->tx_shift & 1u, tick);
    pins->clock(pins->context, 1, tick);
    s->tx_shift >>= 1;
    s->rx_shift = (uint8_t)((s->rx_shift >> 1) | ((pins->rxd(pins->context) != 0) << 7));
    --s->bits_left;
    if (!s->bits_left && (s->control & (SELECT | RX_FORCE))) {
        unsigned n = s->rx_count;
        uint8_t byte = s->rx_shift >> (8u - (5u + ((s->mode >> 2) & 3u)));
        /* Incoming bytes fill unused previews too; full FIFO overwrites its
         * last entry, with no visible overrun flag on SIO0. */
        if (n == 8) s->fifo[7] = byte;
        else {
            for (; n < 8; ++n) s->fifo[n] = byte;
            ++s->rx_count;
        }
        s->control &= (uint16_t)~RX_FORCE;
    }
    interrupt_conditions(s);
    next_bit(s);
    return 1;
}
static int valid(unsigned offset, unsigned width) {
    return (width == 1 || width == 2 || width == 4) &&
           !(offset & (width - 1u)) && offset < 16 && width <= 16 - offset;
}
int psx_sio_wire_read(PsxSioWire *s, unsigned offset, unsigned width, uint32_t *out) {
    uint32_t value;
    if (!out || !valid(offset, width) || !s->source_hz || !s->timeline_hz) return 0;
    switch (offset & ~3u) {
    case 0:
        value = (uint32_t)s->fifo[0] | (uint32_t)s->fifo[1] << 8 |
            (uint32_t)s->fifo[2] << 16 | (uint32_t)s->fifo[3] << 24;
        if (!offset) {
            unsigned i, count = width == 4 ? 4 : 1;
            for (i = 0; i < count; ++i) {
                memmove(s->fifo, s->fifo + 1, 7); s->fifo[7] = 0;
                if (s->rx_count) --s->rx_count;
            }
        }
        break;
    case 4: value = status(s); break;
    case 8: value = (uint32_t)s->mode | (uint32_t)s->control << 16; break;
    default: value = (uint32_t)s->baud << 16; break;
    }
    value >>= (offset & 3u) * 8u;
    *out = width == 4 ? value : value & ((1u << (width * 8u)) - 1u);
    return 1;
}
int psx_sio_wire_write(PsxSioWire *s, unsigned offset, unsigned width, uint32_t value,
                       const PsxSioWirePins *pins) {
    uint32_t mask, shifted;
    if (!valid(offset, width) || !s->source_hz || !s->timeline_hz) return 0;
    mask = width == 4 ? UINT32_MAX : (1u << (width * 8u)) - 1u;
    mask <<= (offset & 3u) * 8u;
    shifted = value << ((offset & 3u) * 8u);
    switch (offset & ~3u) {
    case 0:
        if (!(mask & 255u)) return 1;
        s->holding = (uint8_t)value;
        s->holding_full = 1;
        s->latched_tx_enable = (s->control & TX_EN) != 0;
        if (s->deadline == UINT64_MAX) restart_timer(s);
        break;
    case 4: return 1; /* read-only status */
    case 8:
        if (mask & 0xffffu) s->mode = (uint16_t)((s->mode & ~mask) | (shifted & mask)) & 0x013fu;
        if (mask >> 16) {
            uint16_t ctrl_mask = (uint16_t)(mask >> 16);
            uint16_t ctrl = (uint16_t)((s->control & ~ctrl_mask) | ((shifted >> 16) & ctrl_mask));
            if (ctrl & RESET) {
                s->holding_full = s->bits_left = s->rx_count = s->irq = 0;
                memset(s->fifo, 0, sizeof s->fifo);
                s->deadline = UINT64_MAX;
                if (pins && pins->txd) pins->txd(pins->context, 1, s->now);
            }
            if (ctrl & ACK) s->irq = 0;
            s->control = ctrl & 0x3f07u;
        }
        restart_timer(s);
        break;
    case 12:
        if (mask >> 16) {
            uint16_t half_mask = (uint16_t)(mask >> 16);
            s->baud = (uint16_t)((s->baud & ~half_mask) | ((shifted >> 16) & half_mask));
            restart_timer(s);
        }
        break;
    }
    interrupt_conditions(s);
    return 1;
}
