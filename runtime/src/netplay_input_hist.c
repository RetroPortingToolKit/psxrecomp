#if !defined(PSX_HAS_RECOMP_NET)
/* Empty TU when recomp-net is not linked. */
#else

#include "netplay_input_hist.h"
#include "sio.h"

#include <string.h>

/* PSX pad ↔ RNetRbFrame only. Ring/invent/promote live in retcomm-rbengine. */

static int8_t u8_to_i8_stick(uint8_t v)
{
    int d = (int)v - 0x80;
    if (d > 127) d = 127;
    if (d < -128) d = -128;
    return (int8_t)d;
}

static uint8_t i8_to_u8_stick(int8_t v)
{
    return (uint8_t)((int)v + 0x80);
}

void netplay_ih_reset(NetplayInputHist *h, int slot_count)
{
    RNetRbFrame neutral;
    int slot;
    rnet_ih_reset(h, slot_count);
    /* recomp-net's own neutral leaves RX/RY at 0. Every real row of a released
     * pad has them centred, so an invented one read as a mispredict. */
    netplay_ih_pad_to_frame(NULL, 0u, 1u, &neutral);
    for (slot = 0; slot < NETPLAY_INPUT_HIST_MAX_SLOTS; ++slot)
        (void)rnet_ih_set_neutral(h, slot, &neutral);
}

int netplay_ih_predict(const NetplayInputHist *h, int slot, uint32_t tick, RNetRbFrame *out)
{
    uint32_t look;
    if (!h || !out || slot < 0 || slot >= h->slot_count)
        return 0;
    for (look = 1; look < NETPLAY_INPUT_HIST_DEPTH && look <= tick; ++look)
        if (rnet_ih_get(h, slot, tick - look, out) && !out->is_predicted)
            break;
    /* A stale prediction must not feed the next one: only a real row counts. */
    if (look >= NETPLAY_INPUT_HIST_DEPTH || look > tick)
        *out = h->neutral[slot];
    out->tick = tick;
    out->is_predicted = 1u;
    out->is_valid = 1u;
    return 1;
}

int netplay_ih_invent(NetplayInputHist *h, int slot, uint32_t tick, RNetRbFrame *out)
{
    RNetRbFrame row;
    if (!netplay_ih_predict(h, slot, tick, &row) || !rnet_ih_put(h, slot, &row))
        return 0;
    h->invent_count++;
    if (out) *out = row;
    return 1;
}

void netplay_ih_pad_to_frame(const PsxNetPad *pad, uint32_t tick, uint8_t predicted,
                             RNetRbFrame *out)
{
    PsxNetPad n;
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->tick = tick;
    out->is_predicted = predicted ? 1u : 0u;
    out->is_valid = 1u;
    out->analog = 0u; /* MotK default digital; tip/capture may override */
    if (pad) n = *pad;
    else psx_netplay_released_pad(&n, SIO_PAD_DIGITAL);
    psx_netplay_normalize_pad(&n);
    out->buttons = n.buttons;
    out->stick_x = u8_to_i8_stick(n.lx);
    out->stick_y = u8_to_i8_stick(n.ly);
    out->analog = n.analog;
    out->rx = n.rx; /* the rest of the pad: right stick, NeGcon I/II */
    out->ry = n.ry;
}

void netplay_ih_frame_to_pad(const RNetRbFrame *frame, PsxNetPad *pad)
{
    if (!pad) return;
    psx_netplay_released_pad(pad, SIO_PAD_DIGITAL); /* until a valid frame names a type */
    if (!frame || !frame->is_valid) return;
    pad->buttons = frame->buttons;
    pad->lx = i8_to_u8_stick(frame->stick_x);
    pad->ly = i8_to_u8_stick(frame->stick_y);
    pad->analog = frame->analog <= PSX_NETPAD_TYPE_MAX ? frame->analog : 0u;
    pad->rx = frame->rx;
    pad->ry = frame->ry;
    psx_netplay_normalize_pad(pad);
}

#endif /* PSX_HAS_RECOMP_NET */
