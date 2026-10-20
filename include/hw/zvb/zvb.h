/*
 * SPDX-FileCopyrightText: 2025-2026 Zeal 8-bit Computer <contact@zeal8bit.com>; David Higgins <zoul0813@me.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "hw/device.h"
#include "hw/mmu.h"
#include "hw/pio.h"
#include "utils/vtimer.h"
#include "hw/zvb/zvb_font.h"
#include "hw/zvb/zvb_palette.h"
#include "hw/zvb/zvb_tilemap.h"
#include "hw/zvb/zvb_tileset.h"
#include "hw/zvb/zvb_text.h"
#include "hw/zvb/zvb_sprites.h"
#include "hw/zvb/zvb_spi.h"
#include "hw/zvb/zvb_crc32.h"
#include "hw/zvb/zvb_sound.h"
#include "hw/zvb/zvb_dma.h"
#include "hw/zvb/zvb_dpu.h"
#include "hw/zvb/zvb_math.h"
#include "hw/zvb/zvb_affine.h"
#include "hw/zvb/zvb_rpu.h"
#include "hw/zvb/zvb_timer.h"
#include "debugger/debugger_types.h"

#include "hw/zvb/blitter/software.h"


/**
 * @file Emulation for the Zeal 8-bit VideoBoard
 */
#define ZVB_EMULATED_REV    0
#define ZVB_EMULATED_MINOR  0
#define ZVB_EMULATED_MAJOR  1

#define ZVB_MAX_RES_WIDTH   640
#define ZVB_MAX_RES_HEIGHT  480

/* Raster timing: 25 MHz pixel clock, 800 x 524 pixels per frame (~59.6 Hz) */
#define ZVB_PIXEL_NS                (40)
#define ZVB_TOTAL_PIXELS_PER_LINE   (800)
#define ZVB_TOTAL_SCANLINES         (524)
#define ZVB_PHYS_ADDR_BASE  (0x100000U)

/**
 * @brief Width and height for the debug textures, account for the grid of 1px
 */
#define ZVB_DBG_RES_WIDTH   1361    // 80 tiles * (16px + 1px grid) + 1px grid right border
#define ZVB_DBG_RES_HEIGHT  681     // 40 tiles * (16px + 1px grid) + 1px grid bottom border

/**
 * @brief Macros for the I/O registers
 */
#define ZVB_IO_REV_REG      0x00
#define ZVB_IO_MINOR_REG    0x01
#define ZVB_IO_MAJOR_REG    0x02
#define ZVB_IO_BITMAP_CTRL_REG 0x0c
#define ZVB_IO_SCRAT0_REG   0x08
#define ZVB_IO_SCRAT1_REG   0x09
#define ZVB_IO_SCRAT2_REG   0x0a
#define ZVB_IO_SCRAT3_REG   0x0b
#define ZVB_IO_BANK_REG     0x0e
#define ZVB_MEM_START_REG   0x0f
#define ZVB_IO_CONF_START   0x10
    #define ZVB_IO_CONFIG_VPOS_LOW      0x00
    #define ZVB_IO_CONFIG_VPOS_HIGH     0x01
    #define ZVB_IO_CONFIG_HPOS_LOW      0x02
    #define ZVB_IO_CONFIG_HPOS_HIGH     0x03
    #define ZVB_IO_CONFIG_L0_SCR_Y_LOW  0x04
    #define ZVB_IO_CONFIG_L0_SCR_Y_HIGH 0x05
    #define ZVB_IO_CONFIG_L0_SCR_X_LOW  0x06
    #define ZVB_IO_CONFIG_L0_SCR_X_HIGH 0x07
    #define ZVB_IO_CONFIG_L1_SCR_Y_LOW  0x08
    #define ZVB_IO_CONFIG_L1_SCR_Y_HIGH 0x09
    #define ZVB_IO_CONFIG_L1_SCR_X_LOW  0x0a
    #define ZVB_IO_CONFIG_L1_SCR_X_HIGH 0x0b
    #define ZVB_IO_CONFIG_MODE_REG      0x0c
    #define ZVB_IO_CONFIG_STATUS_REG    0x0d
    #define ZVB_IO_CONFIG_INT_STATUS_REG 0x0e
    #define ZVB_IO_CONFIG_EXT_STATUS_REG 0x0f
#define ZVB_IO_CONF_END     0x20
#define ZVB_IO_BANK_START   0x20
#define ZVB_IO_BANK_END     0x30

/**
 * @brief Each I/O controller can be mapped in the I/O bank, get them an index
 */
#define ZVB_IO_MAPPING_TEXT     0
#define ZVB_IO_MAPPING_SPI      1
#define ZVB_IO_MAPPING_CRC      2
#define ZVB_IO_MAPPING_SOUND    3
#define ZVB_IO_MAPPING_DMA      4
#define ZVB_IO_MAPPING_RPU      5
#define ZVB_IO_MAPPING_TIMER    6
#define ZVB_IO_MAPPING_AFFINE   7
#define ZVB_IO_MAPPING_MATH     8

/* External-source ordering is provisional; public documentation does not
 * specify the ext_int_st source order. */
#define ZVB_EXT_INT_SOUND (1u << 0)
#define ZVB_EXT_INT_RPU   (1u << 1)
#define ZVB_EXT_INT_TIMER (1u << 2)
/* Motherboard wiring: https://zeal8bit.com/docs/en/pio/#system-port
 * ZVB INT1 uses the H-sync input; INT0 uses the V-sync input. */
#define ZVB_PIO_GP_PIN      5
#define ZVB_PIO_VBLANK_PIN  6


/**
 * @brief BITMAP_CTRL register (0x8c): 4-bit linear bitmap controls
 */
#define ZVB_BITMAP_CTRL_BANK_MASK   0x0f    /* palette bank, upper palette bits */
#define ZVB_BITMAP_CTRL_PAGE_BIT    4       /* displayed page, 320x200 mode only */
#define ZVB_BITMAP_CTRL_PAGE_DEFER  5       /* reserved, not wired */
#define ZVB_BITMAP_CTRL_SPR_8X8     6       /* 8x8 sprites in the bitmap modes */

/**
 * @brief Macros for the raster state
 */
#define STATE_RENDERING     0     // Raster in non-vblank area
#define STATE_HBLANK        1     // Raster in horizontal blanking area
#define STATE_COUNT         2



#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MODE_TEXT_640     = 0,
    MODE_TEXT_320     = 1,
    MODE_BITMAP_256   = 2,
    MODE_BITMAP_320   = 3,
    MODE_GFX_640_8BIT = 4,
    MODE_GFX_320_8BIT = 5,
    MODE_GFX_640_4BIT = 6,
    MODE_GFX_320_4BIT = 7,
    MODE_GFX_320_8BIT_8X8 = 8,
    MODE_BITMAP_320_200_4BIT = 9,
    MODE_BITMAP_320_240_4BIT = 10,
    MODE_LAST         = MODE_BITMAP_320_240_4BIT,
    MODE_DEFAULT      = MODE_TEXT_640,
} zvb_video_mode_t;


/**
 * @brief Status register in the configuration "bank"
 */
typedef union {
    struct {
        uint8_t h_blank : 1;
        uint8_t v_blank : 1;
        uint8_t h_int_ena : 1;
        uint8_t v_int_ena : 1;
        uint8_t rsvd    : 2;
        uint8_t bitmap_spr_ena : 1;
        uint8_t vid_ena : 1;
    };
    uint8_t raw;
} zvb_status_t;


typedef struct {
    uint8_t  vpos_latch;
    uint8_t  hpos_latch;
    uint8_t  scroll_x_latch;
    uint8_t  scroll_y_latch;
    uint32_t l0_scroll_x;
    uint32_t l0_scroll_y;
    uint32_t l1_scroll_x;
    uint32_t l1_scroll_y;
} zvb_ctrl_t;


typedef struct {
    const hw_host_t* host;
    bool rendering_enabled;
#if ZVB_SCANLINE_RENDERING
    bool scanline_disabled;
#endif
    bool dma_disabled; /* Missing BUSREQ/BUSACK wiring; other ZVB features remain active */
    pio_t* pio;
} zvb_config_t;


typedef struct {
    device_t         parent;
#if CONFIG_PROFILE_RENDER
    void* profile_userdata;
    double (*profile_time)(void*);
    void (*profile_render)(void*, double);
#endif
    zvb_video_mode_t mode;
    zvb_tilemap_t    layers;
    zvb_font_t       font;
    zvb_tileset_t    tileset;
    zvb_palette_t    palette;
    zvb_sprites_t    sprites;

    /* I/O controllers */
    zvb_text_t       text;
    zvb_spi_t        spi;
    zvb_crc32_t      peri_crc32;
    zvb_sound_t      sound;
    zvb_dma_t        dma;
    zvb_dpu_t        dpu;
    zvb_math_t       math;
    zvb_affine_t     affine;
    zvb_rpu_t        rpu;
    zvb_timer_t      peri_timer;

    /* Blitter/renderer related */
    zvb_blitter_t blitter;


    /* Internal values */
    zvb_status_t     status;
    zvb_ctrl_t       ctrl;
    bool             screen_enabled; /* VGA enable latched during vertical blank */
    uint8_t          bitmap_ctrl;    /* 4-bit linear bitmap: palette bank + page */
    uint8_t          io_bank;
    uint8_t          scratch[4];
    uint8_t          blank_latches;
    pio_t*           pio;

    /* Raster FSM */
    int              state; // Any of the STATE_* macros
    vtimer_node_t    timer;
    int              current_scanline;
    uint64_t         frame_count;     /* frames started since reset */
    uint64_t         vblank_count;    /* vertical blank edges since initialization */
    int              current_hpos;
    vtimer_node_t    sound_event;
    uint64_t         line_start_ns;
    uint64_t         sound_clock_ns;
    uint64_t         rpu_clock_ns;
#if ZVB_SCANLINE_RENDERING
    bool             scanline_requested;
    bool             scanline_rendering;
#endif
    bool             need_render;
    bool             rendering_enabled;
} zvb_t;


static inline bool zvb_is_bitmap_mode(const zvb_t* zvb)
{
    return zvb->mode == MODE_BITMAP_256 || zvb->mode == MODE_BITMAP_320;
}

/**
 * @brief 4-bit packed linear bitmap modes (9 and 10)
 */
static inline bool zvb_is_bitmap4_mode(const zvb_t* zvb)
{
    return zvb->mode == MODE_BITMAP_320_200_4BIT ||
           zvb->mode == MODE_BITMAP_320_240_4BIT;
}

static inline bool zvb_is_gfx_mode(const zvb_t* zvb)
{
    return zvb->mode == MODE_GFX_640_8BIT ||
           zvb->mode == MODE_GFX_320_8BIT ||
           zvb->mode == MODE_GFX_640_4BIT ||
           zvb->mode == MODE_GFX_320_4BIT ||
           zvb->mode == MODE_GFX_320_8BIT_8X8;
}

/**
 * @brief 8x8 tile mode: 320x240, 8bpp, one tile layer plus an attribute plane
 */
static inline bool zvb_is_8x8_mode(const zvb_t* zvb)
{
    return zvb->mode == MODE_GFX_320_8BIT_8X8;
}

static inline bool zvb_is_text_mode(const zvb_t* zvb)
{
    return zvb->mode == MODE_TEXT_640 || zvb->mode == MODE_TEXT_320;
}

/* 320-pixel modes render at half the horizontal resolution. */
static inline bool zvb_is_320_mode(const zvb_t* zvb)
{
    return zvb->mode == MODE_TEXT_320 || zvb->mode == MODE_BITMAP_320 ||
           zvb->mode == MODE_GFX_320_8BIT || zvb->mode == MODE_GFX_320_4BIT ||
           zvb->mode == MODE_GFX_320_8BIT_8X8 || zvb_is_bitmap4_mode(zvb);
}

/* Modes using 4-bit palette indices out of the tileset. */
static inline bool zvb_is_4bit_mode(const zvb_t* zvb)
{
    return zvb->mode == MODE_GFX_640_4BIT || zvb->mode == MODE_GFX_320_4BIT ||
           zvb_is_bitmap4_mode(zvb);
}

static inline int zvb_screen_width(const zvb_t* zvb)
{
    return zvb_is_320_mode(zvb) ? 320 : 640;
}

static inline int zvb_screen_height(const zvb_t* zvb)
{
    return zvb_is_320_mode(zvb) ? 240 : 480;
}

/**
 * @brief Initialize the video board
 *
 * @param zvb Context to fill and return
 * @param config Initialization options for the video board
 * @param mmu Physical memory bus used by DMA
 * @param bus_requested CPU-owned request line, valid until board teardown
 */
int zvb_init(zvb_t* zvb, vtimer_t* clock, const zvb_config_t* config, mmu_t* mmu, bool* bus_requested);


/**
 * @brief Function to call to let the video board be aware of how many
 * interrupts have elapsed.
 */
/**
 * @brief Prepare the rendering, this will update the textures and images.
 * Must be called before `zvb_render`!
 *
 * @returns true if ZVB is ready to render (display reached refresh state), false else
 */
bool zvb_prepare_render(zvb_t* zvb);


/**
 * @brief Perform any rendering operation if necessary
 */
void zvb_render(zvb_t* zvb);


/**
 * @brief Used for debugging purpose to show the current rendering when the CPU is stopped
 */
void zvb_force_render(zvb_t* zvb);


#if ZVB_SCANLINE_RENDERING
/* Runtime requests take effect at the next frame boundary. */
void zvb_set_scanline_rendering(zvb_t* zvb, bool enabled);
bool zvb_scanline_rendering_requested(const zvb_t* zvb);
#endif


/**
 * @brief Deinitialize the video board, closing the window and unloading all assets
 */
void zvb_deinit(zvb_t* zvb);


/** Native-resolution pixels owned by the ZVB; valid until the next mutating
 * call. */
static inline zvb_frame_t zvb_frame(const zvb_t* zvb)
{
    return (zvb_frame_t){zvb->blitter.framebuffer, zvb->blitter.width,
                          zvb->blitter.height, ZVB_MAX_RES_WIDTH * sizeof(uint16_t), zvb->blitter.sequence};
}

/* Frame pixels are RGB565, owned by the ZVB until deinit. Rows have the
 * reported byte stride even at 320px width. The view is updated by execution
 * or an explicit paused refresh; retrieving it has no hardware side effects. */
int zvb_set_frame_output(zvb_t*, bool enabled);

#ifdef __cplusplus
} /* extern "C" */
#endif
