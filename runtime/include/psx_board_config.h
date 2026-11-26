#ifndef PSX_BOARD_CONFIG_H
#define PSX_BOARD_CONFIG_H

/* Per-target hardware constants. Old consumers and standalone fixtures keep
 * retail PS1 defaults; no runtime board probing or global compiler flags. */
#ifndef PSX_BOARD_EXTERNAL
#define PSX_BOARD_EXTERNAL 0
#endif
#ifndef PSX_BOARD_LLE_STATE_RESTORE
#define PSX_BOARD_LLE_STATE_RESTORE 0
#endif
#ifndef PSX_BOARD_ID
#define PSX_BOARD_ID "PS1_RETAIL"
#endif
#ifndef PSX_BOARD_MAIN_RAM_BYTES
#define PSX_BOARD_MAIN_RAM_BYTES 0x00200000u
#endif
#ifndef PSX_BOARD_VRAM_HEIGHT
#define PSX_BOARD_VRAM_HEIGHT 512
#endif
#ifndef PSX_BOARD_CPU_HZ
#define PSX_BOARD_CPU_HZ 33868800u
#endif

#define PSX_GPU_VRAM_WIDTH 1024
#define PSX_GPU_VRAM_HEIGHT PSX_BOARD_VRAM_HEIGHT
#define PSX_GPU_VRAM_Y_MASK (PSX_GPU_VRAM_HEIGHT - 1)
#define PSX_GPU_VRAM_WORDS (PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT)
#define PSX_GPU_VRAM_BYTES (PSX_GPU_VRAM_WORDS * 2u)
#if PSX_BOARD_VRAM_HEIGHT == 512
#define PSX_GPU_TPAGE_MASK 0x01ffu
#define PSX_GPU_TPAGE_Y_BITS(t) (((t) >> 4) & 1u)
#define PSX_GPU_VRAM_HEIGHT_GLSL "512"
#define PSX_GPU_VRAM_Y_MASK_GLSL "511"
#elif PSX_BOARD_VRAM_HEIGHT == 1024
#define PSX_GPU_TPAGE_MASK 0x09ffu
#define PSX_GPU_TPAGE_Y_BITS(t) ((((t) >> 4) & 1u) | (((t) >> 10) & 2u))
#define PSX_GPU_VRAM_HEIGHT_GLSL "1024"
#define PSX_GPU_VRAM_Y_MASK_GLSL "1023"
#else
#error Unsupported GPU backing geometry
#endif
#if PSX_BOARD_MAIN_RAM_BYTES != 0x00200000u && \
    PSX_BOARD_MAIN_RAM_BYTES != 0x00400000u && \
    PSX_BOARD_MAIN_RAM_BYTES != 0x00800000u
#error Unsupported main RAM base geometry
#endif
#endif
