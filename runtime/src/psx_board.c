#include "psx_board.h"
#include <string.h>

#if !PSX_BOARD_EXTERNAL
static const PsxBoardDescriptor retail = {
    "PS1_RETAIL", 1, "PlayStation", "Retail PS1 hardware",
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};
#endif

const PsxBoardDescriptor *psx_board_get(void) {
#if PSX_BOARD_EXTERNAL
    return &psx_board_external;
#else
    return &retail;
#endif
}

const char *psx_board_validate(const PsxBoardDescriptor *board) {
    uint32_t i, j;
    if (!board || !board->id || !board->id[0] || !board->version)
        return "missing board identity/version";
    if (board->region_count && !board->regions) return "missing board bus table";
    if ((board->save != 0) != (board->load != 0) ||
        ((board->state_bytes != 0) != (board->save != 0)))
        return "incomplete board state lifecycle";
    if ((board->advance != 0) != (board->next_event != 0))
        return "incomplete board event lifecycle";
    for (i = 0; i < board->region_count; ++i) {
        const PsxBoardBusRegion *r = board->regions + i;
        if (r->lo >= r->hi || r->hi > 0x20000000u || !r->widths ||
            (r->widths & ~7u) || (!r->read && !r->write))
            return "invalid board bus aperture";
        for (j = 0; j < i; ++j)
            if (r->lo < board->regions[j].hi && board->regions[j].lo < r->hi)
                return "overlapping board bus apertures";
    }
    return 0;
}

int psx_board_initialize(void) {
    const PsxBoardDescriptor *b = psx_board_get();
    if (psx_board_validate(b) || strcmp(b->id, PSX_BOARD_ID)) return 0;
    return b->initialize ? b->initialize() : 1;
}
void psx_board_reset(void) { if (psx_board_get()->reset) psx_board_get()->reset(); }
void psx_board_destroy(void) { if (psx_board_get()->destroy) psx_board_get()->destroy(); }

static const PsxBoardBusRegion *region_at(uint32_t address) {
    const PsxBoardDescriptor *b = psx_board_get();
    uint32_t i;
    for (i = 0; i < b->region_count; ++i)
        if (address >= b->regions[i].lo && address < b->regions[i].hi)
            return b->regions + i;
    return 0;
}
int psx_board_claims(uint32_t address) { return region_at(address) != 0; }
static int valid_access(const PsxBoardBusRegion *r, uint32_t a, unsigned w) {
    return (w == 1 || w == 2 || w == 4) && (r->widths & w) &&
           !(a & (w - 1u)) && w <= r->hi - a;
}
PsxBoardBusResult psx_board_read(uint32_t a, unsigned w, uint32_t *v, uint64_t t) {
    const PsxBoardBusRegion *r = region_at(a);
    if (!r) return PSX_BOARD_UNHANDLED;
    if (!v || !valid_access(r, a, w) || !r->read) return PSX_BOARD_INVALID;
    return r->read(r->context, a, w, v, t);
}
PsxBoardBusResult psx_board_write(uint32_t a, unsigned w, uint32_t v, uint64_t t) {
    const PsxBoardBusRegion *r = region_at(a);
    if (!r) return PSX_BOARD_UNHANDLED;
    if (!valid_access(r, a, w) || !r->write) return PSX_BOARD_INVALID;
    return r->write(r->context, a, w, v, t);
}
uint8_t *psx_board_image(uint32_t a, size_t *contiguous) {
    const PsxBoardBusRegion *r = region_at(a);
    uint8_t *image;
    size_t size = 0;
    if (!r || !r->image || !contiguous) return 0;
    image = r->image(r->context, a, &size);
    if (!image || !size) return 0;
    if (size > r->hi - a) size = r->hi - a;
    *contiguous = size;
    return image;
}
int psx_board_write_image(uint32_t address,uint32_t value,unsigned width) {
    uint8_t *target[4];
    const uint32_t physical=address&0x1fffffffu;
    if (address>=0xc0000000u || (width!=1 && width!=2 && width!=4)) return 0;
    for (unsigned i=0;i<width;++i) {
        size_t bytes=0;
        target[i]=psx_board_image(physical+i,&bytes);
        if (!target[i] || !bytes) return 0;
    }
    const PsxBoardDescriptor *board=psx_board_get();
    if (board->prepare_image_write && !board->prepare_image_write(physical,width)) return -1;
    for (unsigned i=0;i<width;++i) *target[i]=(uint8_t)(value>>(i*8u));
    return 1;
}
void psx_board_advance(uint64_t t) { if (psx_board_get()->advance) psx_board_get()->advance(t); }
uint64_t psx_board_next_event(void) {
    return psx_board_get()->next_event ? psx_board_get()->next_event() : UINT64_MAX;
}
uint32_t psx_board_state_bytes(void) { return psx_board_get()->state_bytes; }
void psx_board_mix_audio(int16_t *stereo,uint32_t frames) {
    if (psx_board_get()->mix_audio) psx_board_get()->mix_audio(stereo,frames);
}
int psx_board_bind_save_directory(const char *directory) {
    const PsxBoardDescriptor *b = psx_board_get();
    return b->bind_save_directory ? b->bind_save_directory(directory) : 1;
}
int psx_board_flush_saves(void) {
    const PsxBoardDescriptor *b = psx_board_get();
    return b->flush_saves ? b->flush_saves() : 1;
}
int psx_board_save(uint8_t *out, uint32_t bytes) {
    const PsxBoardDescriptor *b = psx_board_get();
    if (bytes != b->state_bytes || (bytes && !out)) return 0;
    return bytes ? b->save(out, bytes) : 1;
}
int psx_board_load(const uint8_t *in, uint32_t bytes) {
    const PsxBoardDescriptor *b = psx_board_get();
    if (bytes != b->state_bytes || (bytes && !in)) return 0;
    return bytes ? b->load(in, bytes) : 1;
}
