/*
 * SPDX-FileCopyrightText: 2026 Zeal 8-bit Computer <contact@zeal8bit.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */


/* Software blitter: renders all video modes on CPU */
#include "hw/zvb/zvb.h"
#include "hw/zvb/blitter/software.h"
#include "hw/host.h"
#include <stdlib.h>
#include <string.h>

#define BITMAP_256_WIDTH                 (256)
#define BITMAP_256_BORDER                (32)
#define BITMAP_256_END                   (288)
#define BITMAP_320_BORDER                (20)
#define BITMAP_320_END                   (220)
/* 4-bit packed linear bitmap, two pixels per byte, even x is the high nibble */
#define BITMAP4_WIDTH                    (320)
#define BITMAP4_HEIGHT                   (200)
#define BITMAP4_FULL_HEIGHT              (240)
#define BITMAP4_BORDER                   (20)
#define BITMAP4_PAGE_PIXELS              (64000)
#define BITMAP4_BORDER_COLOR             (0)
#define LOWRES_WIDTH                     (320)
#define LOWRES_HEIGHT                    (240)
#define BITMAP_BORDER_ADDR               (0xffff)
#define TEXT_COLOR_MASK                  (15)
#define TEXT_COLOR_SHIFT                 (4)
#define SPRITE_PALETTE_SHIFT             (4)
#define FONT_LEFT_PIXEL                  (0x80)
#define LOWRES_SCALE                     (2)
#define TILEMAP_PIXEL_WIDTH              (COLS * TILE_W)
#define TILEMAP_PIXEL_HEIGHT             (ROWS * TILE_H)
#define TILE_HIGH_BANK                   (256)
#define TILE_ATTR_HIGH_BANK              (1)
#define TILE_ATTR_FLIP_Y                 (4)
#define TILE_ATTR_FLIP_X                 (8)
#define TILE_ATTR_PALETTE                (0xf0)
#define COLOR_INDEX_MASK                 (0xff)
#define TILE_COLOR_MASK                  (0x0f)

#define FB_WIDTH    ZVB_MAX_RES_WIDTH
#define FB_HEIGHT   ZVB_MAX_RES_HEIGHT
#define FB_BYTES    (FB_WIDTH * FB_HEIGHT * 2)   /* RGB565 */

#define CHAR_W      8
#define CHAR_H      12
#define COLS        80
#define ROWS        40

#define TILE_W      16
#define TILE_H      16
#define TILESET_BYTES_PER_TILE  256
/* 8x8 tile mode (mode 8): 40x30 tiles of 64 bytes, one attribute plane */
#define TILE_8X8    8
#define TILESET_BYTES_PER_TILE_8X8  64
#define TILE_8X8_ATTR_HIGH_BANK     0x03
#define TILE_8X8_ATTR_FLIP_Y        0x04
#define TILE_8X8_ATTR_FLIP_X        0x08
#define TILE_8X8_ATTR_PALETTE       0xf0
#define SPRITE_COUNT            ZVB_SPRITES_COUNT
#define SPRITE_OPAQUE           1u
#define SPRITE_BEHIND_FG        2u

/* ------------------------------------------------------------------ */
/*  Helpers                                                            */
/* ------------------------------------------------------------------ */

#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__

static uint16_t* zvb_get_palette(zvb_t* zvb)
{
    return (uint16_t*)zvb->palette.raw_palette;
}

#else /* Big endian */

static uint16_t* zvb_get_palette(zvb_t* zvb)
{
    const uint8_t* pal = zvb->palette.raw_palette;
    uint16_t* pal_rgb = zvb->blitter.palette;
    for (int i = 0; i < 256; i++) {
        pal_rgb[i] = pal_rgb565(pal, i);
    }
    return pal_rgb;
}
#endif


/** Get 8-bit colour index from tileset at tile * 256 + offset. */
static inline uint8_t tileset_8bit(const uint8_t* raw, int tile, int offset)
{
    return raw[(tile * TILESET_BYTES_PER_TILE + offset) & (ZVB_TILESET_SIZE - 1)];
}

/** Get 4-bit colour index from tileset (2 pixels per byte). */
static inline uint8_t tileset_4bit(const uint8_t* raw, int byte_idx)
{
    uint8_t byte = raw[(byte_idx / 2) & (ZVB_TILESET_SIZE - 1)];
    return (byte_idx & 1) ? (byte & TILE_COLOR_MASK) : (byte >> 4);
}

/* ------------------------------------------------------------------ */
/*  Public API                                                         */
/* ------------------------------------------------------------------ */

void zvb_blitter_init(zvb_t* zvb)
{
    zvb_blitter_t* bl = &zvb->blitter;


    bl->framebuffer = (uint16_t*)malloc(FB_BYTES);
    if (!bl->framebuffer) {
        hw_log_error(zvb->parent.host, "Software blitter: framebuffer allocation failed\n");
        return;
    }
    memset(bl->framebuffer, 0, FB_BYTES);

    bl->width = FB_WIDTH;
    bl->height = FB_HEIGHT;
}

void zvb_blitter_deinit(zvb_t* zvb)
{
    free(zvb->blitter.framebuffer);
    zvb->blitter.framebuffer = NULL;
}

void zvb_blitter_fill_black(zvb_t* zvb)
{
    memset(zvb->blitter.framebuffer, 0, ZVB_MAX_RES_WIDTH * ZVB_MAX_RES_HEIGHT * sizeof(uint16_t));
    zvb->blitter.width = ZVB_MAX_RES_WIDTH;
    zvb->blitter.height = ZVB_MAX_RES_HEIGHT;
    zvb->blitter.sequence++;
}

/* ================================================================== */
/*  TEXT MODE                                                          */
/* ================================================================== */

void zvb_blitter_prepare_render_text_mode(zvb_t* zvb)
{
    (void)zvb;
    /* Nothing to prepare — we read raw arrays directly. */
}

static bool low_resolution(const zvb_t* zvb)
{
    return zvb->mode == MODE_TEXT_320 || zvb_is_bitmap_mode(zvb) ||
           zvb->mode == MODE_GFX_320_8BIT || zvb->mode == MODE_GFX_320_4BIT ||
           zvb->mode == MODE_GFX_320_8BIT_8X8 || zvb_is_bitmap4_mode(zvb);
}

static void render_text_scanline(zvb_t* zvb, int y, uint16_t* output)
{
    const uint16_t* pal = zvb_get_palette(zvb);
    const int columns = low_resolution(zvb) ? LOWRES_WIDTH / CHAR_W : COLS;
    const int font_row = y % CHAR_H;
    zvb_text_info_t info;
    const bool cursor_shown = zvb_text_get_info(&zvb->text, &info);
    const uint32_t cursor_address = zvb_text_cursor_address(&zvb->text);
    const int row_base = ((y / CHAR_H + info.scroll[1]) % ROWS) * COLS;
    for (int col = 0; col < columns; col++) {
        const int index = row_base + (col + info.scroll[0]) % COLS;
        uint8_t tile = zvb->layers.raw_layer0[index];
        uint8_t attr = zvb->layers.raw_layer1[index];
        if (cursor_shown && (uint32_t)index == cursor_address) {
            tile = info.charidx;
            attr = (info.color[0] << TEXT_COLOR_SHIFT) | info.color[1];
        }
        const uint16_t foreground = pal[attr & TEXT_COLOR_MASK];
        const uint16_t background = pal[attr >> TEXT_COLOR_SHIFT];
        uint8_t bits = zvb->font.raw_font[tile * CHAR_H + font_row];
        for (int x = 0; x < CHAR_W; x++) {
            *output++ = (bits & FONT_LEFT_PIXEL) ? foreground : background;
            bits <<= 1;
        }
    }
}

static void present_frame(zvb_t* zvb)
{
    zvb_blitter_t* bl = &zvb->blitter;
    const bool lowres = low_resolution(zvb);
    int width = lowres ? LOWRES_WIDTH : FB_WIDTH;
    int height = lowres ? LOWRES_HEIGHT : FB_HEIGHT;

    bl->width = width;
    bl->height = height;
    bl->sequence++;
#if ZVB_SCANLINE_RENDERING
    bl->raster_frame = false;
#endif
}

/* ================================================================== */
/*  BITMAP MODE                                                        */
/* ================================================================== */

void zvb_blitter_prepare_render_bitmap_mode(zvb_t* zvb)
{
    (void)zvb;
}

static void render_bitmap_scanline(zvb_t* zvb, int y, uint16_t* output,
                                   const uint16_t* sprites, const uint8_t* sprite_flags,
                                   int width)
{
    const uint8_t* vram = zvb->tileset.raw;
    const uint16_t* pal = zvb_get_palette(zvb);
    const bool sprites_ena = zvb->status.bitmap_spr_ena;

    if (zvb_is_bitmap4_mode(zvb)) {
        const bool full = (zvb->mode == MODE_BITMAP_320_240_4BIT);
        const int top = full ? 0 : BITMAP4_BORDER;
        const int bottom = full ? BITMAP4_FULL_HEIGHT : BITMAP4_BORDER + BITMAP4_HEIGHT;
        const int bank = (zvb->bitmap_ctrl & ZVB_BITMAP_CTRL_BANK_MASK) << 4;
        const int page = (!full && (zvb->bitmap_ctrl & (1u << ZVB_BITMAP_CTRL_PAGE_BIT))) ?
                         BITMAP4_PAGE_PIXELS : 0;
        if (y < top || y >= bottom) {
            /* Top/bottom border: the compositor forces palette entry 0 */
            for (int x = 0; x < width; x++) {
                output[x] = pal[BITMAP4_BORDER_COLOR];
            }
            return;
        }
        /* The framebuffer is addressed in *pixels*, two per byte */
        const int row_base = (y - top) * BITMAP4_WIDTH + page;
        for (int x = 0; x < width; x++) {
            int px = row_base + x;
            uint8_t byte = vram[(px >> 1) & (ZVB_TILESET_SIZE - 1)];
            uint8_t nibble = (px & 1) ? (byte & 0x0f) : (byte >> 4);
            uint16_t pixel = pal[(nibble + bank) & COLOR_INDEX_MASK];
            /* Sprite pixels are 4bpp here, transparent when their low nibble is 0 */
            if (sprites_ena && (sprite_flags[x] & SPRITE_OPAQUE)) {
                pixel = sprites[x];
            }
            output[x] = pixel;
        }
        return;
    }

    const uint16_t border = pal[vram[BITMAP_BORDER_ADDR]];
    if (zvb->mode == MODE_BITMAP_256) {
        for (int x = 0; x < BITMAP_256_BORDER; x++) {
            output[x] = border;
        }
        const uint8_t* row = vram + y * BITMAP_256_WIDTH;
        for (int x = 0; x < BITMAP_256_WIDTH; x++) {
            uint16_t pixel = pal[row[x]];
            if (sprites_ena && (sprite_flags[BITMAP_256_BORDER + x] & SPRITE_OPAQUE)) {
                pixel = sprites[BITMAP_256_BORDER + x];
            }
            output[BITMAP_256_BORDER + x] = pixel;
        }
        for (int x = BITMAP_256_END; x < LOWRES_WIDTH; x++) {
            output[x] = border;
        }
    } else if (y >= BITMAP_320_BORDER && y < BITMAP_320_END) {
        const uint8_t* row = vram + (y - BITMAP_320_BORDER) * LOWRES_WIDTH;
        for (int x = 0; x < LOWRES_WIDTH; x++) {
            uint16_t pixel = pal[row[x]];
            if (sprites_ena && (sprite_flags[x] & SPRITE_OPAQUE)) {
                pixel = sprites[x];
            }
            output[x] = pixel;
        }
    } else {
        for (int x = 0; x < LOWRES_WIDTH; x++) {
            output[x] = border;
        }
    }
}

/* ================================================================== */
/*  GFX MODE                                                           */
/* ================================================================== */

void zvb_blitter_prepare_render_gfx_mode(zvb_t* zvb)
{
    (void)zvb;
}

static void zvb_blitter_sprites_scanline(zvb_t* zvb, int scanline,
                                         uint16_t* sprites_scanline, uint8_t* sprites_flags,
                                         const uint16_t* pal_rgb)
{
    const zvb_sprite_t* sprites = zvb->sprites.data;
    const uint8_t* tileset = zvb->tileset.raw;
    const bool bitmap_mode = zvb_is_bitmap_mode(zvb) || zvb_is_bitmap4_mode(zvb);
    /* The 8x8 sprite datapath is always used by the 8x8 tile mode and can be
     * selected in the bitmap modes through BITMAP_CTRL[6]. */
    const bool tile_8x8 = zvb_is_8x8_mode(zvb) ||
                          (bitmap_mode && (zvb->bitmap_ctrl & (1u << ZVB_BITMAP_CTRL_SPR_8X8)) != 0);
    const int tile_w = tile_8x8 ? TILE_8X8 : TILE_W;
    const bool color_4bit = zvb_is_4bit_mode(zvb);
    const int scr_w = bitmap_mode ? 320 : zvb_screen_width(zvb);

    memset(sprites_scanline, 0, scr_w * sizeof(uint16_t));
    memset(sprites_flags, 0, scr_w);

    /* Get the list of visible sprites for this scanline */
    uint8_t visible_sprites[ZVB_SPRITES_COUNT];
    int num_visible = zvb_sprites_get_visible_sprites(&zvb->sprites, scanline, visible_sprites);

    for (int si = 0; si < num_visible; si++) {
        uint8_t sprite_idx = visible_sprites[si];
        const zvb_sprite_t* sp = &sprites[sprite_idx];

        /* The sprite attributes carry a +16 bias, and the hardware's output
         * pipeline delays the visible sprite by one pixel/line. Vertically the
         * 8x8 datapath starts at attr-8, the 16x16 one at attr-15. */
        const int sy = (int)sp->y - (tile_8x8 ? TILE_8X8 : TILE_H);
        const int sh = tile_8x8 ? (sp->extra_flags.bitmap.height_32 ? 16 : 8)
                                : zvb_sprite_height(sp);
        if (scanline >= sy + sh) {
            continue;
        }

        const int sx = (int)sp->x - (TILE_W - 1);
        int sp_oy = scanline - sy;
        if (sp->flags.bitmap.flip_y) {
            sp_oy = sh - 1 - sp_oy;
        }

        /* In 8x8 mode, bit 8 of the sprite flags extends the tile index to 9
         * bits (1024 tiles); elsewhere it selects the second 4bpp tile set. */
        int tile_num = sp->flags.bitmap.tile_number;
        if (tile_8x8) {
            tile_num |= (int)sp->flags.bitmap.tileset_idx << 8;
        } else if (sp->flags.bitmap.tileset_idx && color_4bit) {
            tile_num += TILE_HIGH_BANK;
        }

        int start_x = sx;
        int end_x = sx + tile_w;
        if (start_x < 0) {
            start_x = 0;
        }
        if (end_x > scr_w) {
            end_x = scr_w;
        }

        for (int px = start_x; px < end_x; px++) {
            int sp_ox = px - sx;
            if (sp->flags.bitmap.flip_x) {
                sp_ox = (tile_w - 1) - sp_ox;
            }

            uint8_t color_idx;
            if (tile_8x8) {
                const int pixel_addr = tile_num * TILESET_BYTES_PER_TILE_8X8 +
                                       sp_oy * TILE_8X8 + sp_ox;
                if (color_4bit) {
                    const int byte_addr = (sp->flags.bitmap.tileset_idx ? 0x8000 : 0) |
                                          ((pixel_addr & 0x7fff) >> 1);
                    const uint8_t byte = tileset[byte_addr & 0xffff];
                    color_idx = (pixel_addr & 1) ? (byte & TILE_COLOR_MASK) : (byte >> 4);
                } else {
                    color_idx = tileset[pixel_addr & 0xffff];
                }
            } else if (color_4bit) {
                color_idx = tileset_4bit(tileset, tile_num * TILESET_BYTES_PER_TILE +
                                                  sp_oy * TILE_W + sp_ox);
            } else {
                color_idx = tileset[tile_num * TILESET_BYTES_PER_TILE +
                                    sp_oy * TILE_W + sp_ox];
            }

            if (color_idx == 0) {
                continue;
            }

            /* The sprite palette field takes part in the color index: it is
             * prepended in 4bpp mode and added (16 colors per bank) in 8bpp. */
            int final_idx;
            if (color_4bit) {
                final_idx = (sp->flags.bitmap.palette << SPRITE_PALETTE_SHIFT) | color_idx;
            } else {
                final_idx = color_idx + (sp->flags.bitmap.palette << SPRITE_PALETTE_SHIFT);
            }

            sprites_scanline[px] = pal_rgb[final_idx & COLOR_INDEX_MASK];
            sprites_flags[px] = SPRITE_OPAQUE |
                (sp->flags.bitmap.behind_fg ? SPRITE_BEHIND_FG : 0);
        }
    }
}


typedef struct {
    int y;
    int width;
    uint16_t* output;
    const uint16_t* sprites;
    const uint8_t* sprite_flags;
    const uint16_t* palette;
    /* Affine2D on either layer: the line constants replace px + scroll */
    bool affine_l0;
    bool affine_l1;
    const zvb_affine_line_t* l0_line;
    const zvb_affine_line_t* l1_line;
} gfx_scanline_params_t;

/* Out-of-range affine coordinates fall back to the all-ones coordinate,
 * which is what the hardware uses for its "void" area. */
#define ZVB_AFFINE_VOID_X   (0x7ff)
#define ZVB_AFFINE_VOID_Y   (0x3ff)

/**
 * @brief Source pixel of one screen pixel: affine transform or plain scroll.
 */
static inline void gfx_source_px(int px, int py, bool affine,
                                 const zvb_affine_line_t* line,
                                 int scroll_x, int scroll_y, int* sx, int* sy)
{
    if (affine) {
        int u, v;
        bool overflow;
        zvb_affine_pixel(line, px, &u, &v, &overflow);
        if (overflow) {
            *sx = ZVB_AFFINE_VOID_X;
            *sy = ZVB_AFFINE_VOID_Y;
        } else {
            *sx = u;
            *sy = v;
        }
    } else {
        *sx = (px + scroll_x) % TILEMAP_PIXEL_WIDTH;
        *sy = (py + scroll_y) % TILEMAP_PIXEL_HEIGHT;
    }
}

/**
 * @brief Tilemap cell of a source pixel; the address is 12 bits wide.
 */
static inline int gfx_cell(int sx, int sy, int tile_size)
{
    int cell = (sy / tile_size) * COLS + (sx / tile_size);
    if (cell >= ZVB_TILEMAP_SIZE) {
        cell = (cell & 0x0fff) % ZVB_TILEMAP_SIZE;
    }
    return cell;
}

static void render_gfx_4bit_scanline(const zvb_t* zvb, const gfx_scanline_params_t* params)
{
    const int py = params->y;
    const int width = params->width;
    uint16_t* output = params->output;
    const uint16_t* sprites_scanline = params->sprites;
    const uint8_t* sprites_flags = params->sprite_flags;
    const uint16_t* pal_rgb = params->palette;
    const uint8_t* layer0   = zvb->layers.raw_layer0;
    const uint8_t* layer1   = zvb->layers.raw_layer1;
    const uint8_t* tileset  = zvb->tileset.raw;
    const int scroll_x = (int)zvb->ctrl.l0_scroll_x;
    const int scroll_y = (int)zvb->ctrl.l0_scroll_y;

    for (int px = 0; px < width; px++) {
        int sx, sy;
        gfx_source_px(px, py, params->affine_l0, params->l0_line, scroll_x, scroll_y, &sx, &sy);
        const int cell = gfx_cell(sx, sy, TILE_W);

        uint8_t l0_tile = layer0[cell];
        int attr        = layer1[cell];
        int tile_idx    = l0_tile;
        if (attr & TILE_ATTR_HIGH_BANK) {
            tile_idx += TILE_HIGH_BANK;
        }

        int ox = sx % TILE_W;
        int oy = sy % TILE_H;
        if (attr & TILE_ATTR_FLIP_X) {
            ox = (TILE_W - 1) - ox;
        }
        if (attr & TILE_ATTR_FLIP_Y) {
            oy = (TILE_H - 1) - oy;
        }

        uint8_t nibble    = tileset_4bit(tileset, tile_idx * TILESET_BYTES_PER_TILE + oy * TILE_W + ox);
        uint8_t color_idx = (uint8_t)((attr & TILE_ATTR_PALETTE) + nibble);
        uint16_t pixel_rgb = pal_rgb[color_idx];

        if (sprites_flags[px] & SPRITE_OPAQUE) {
            pixel_rgb = sprites_scanline[px];
        }

        output[px] = pixel_rgb;
    }
}

static void render_gfx_8bit_scanline(const zvb_t* zvb, const gfx_scanline_params_t* params)
{
    const int py = params->y;
    const int width = params->width;
    uint16_t* output = params->output;
    const uint16_t* sprites_scanline = params->sprites;
    const uint8_t* sprites_flags = params->sprite_flags;
    const uint16_t* pal_rgb = params->palette;
    const uint8_t* layer0   = zvb->layers.raw_layer0;
    const uint8_t* layer1   = zvb->layers.raw_layer1;
    const uint8_t* tileset  = zvb->tileset.raw;
    const int scroll_l0_x = (int)zvb->ctrl.l0_scroll_x;
    const int scroll_l0_y = (int)zvb->ctrl.l0_scroll_y;
    const int scroll_l1_x = (int)zvb->ctrl.l1_scroll_x;
    const int scroll_l1_y = (int)zvb->ctrl.l1_scroll_y;

    for (int px = 0; px < width; px++) {
        int sx0, sy0, sx1, sy1;
        gfx_source_px(px, py, params->affine_l0, params->l0_line,
                      scroll_l0_x, scroll_l0_y, &sx0, &sy0);
        gfx_source_px(px, py, params->affine_l1, params->l1_line,
                      scroll_l1_x, scroll_l1_y, &sx1, &sy1);

        const int cell0 = gfx_cell(sx0, sy0, TILE_W);
        const int cell1 = gfx_cell(sx1, sy1, TILE_W);
        const int l0c = tileset[layer0[cell0] * TILESET_BYTES_PER_TILE +
                                (sy0 % TILE_H) * TILE_W + (sx0 % TILE_W)];
        const int l1c = tileset[layer1[cell1] * TILESET_BYTES_PER_TILE +
                                (sy1 % TILE_H) * TILE_W + (sx1 % TILE_W)];

        uint16_t pixel_rgb;
        int opaque = 0;
        if (l1c == 0) {
            pixel_rgb = pal_rgb[l0c];
        } else {
            pixel_rgb = pal_rgb[l1c];
            opaque = 1;
        }

        if ((sprites_flags[px] & SPRITE_OPAQUE) &&
            !(opaque && (sprites_flags[px] & SPRITE_BEHIND_FG))) {
            pixel_rgb = sprites_scanline[px];
        }

        output[px] = pixel_rgb;
    }
}

/**
 * @brief 8x8 tile mode scanline (mode 8).
 *
 * The tilemap is the shared 80x40 one, read in 8-pixel steps, so the mode
 * addresses a virtual 640x320 map. The tile index is 10 bits wide: the low
 * byte comes from layer0 and bits [9:8] from layer1[1:0], which is also the
 * attribute plane (flips in bits 3:2, palette bank in bits 7:4). The palette
 * bank is added to the pixel value, so a tile painted with the colours 0..15
 * reads entries bank*16 + colour, while index 0 stays transparent.
 */
static void render_gfx_8x8_scanline(const zvb_t* zvb, const gfx_scanline_params_t* params)
{
    const int py = params->y;
    const int width = params->width;
    uint16_t* output = params->output;
    const uint16_t* sprites_scanline = params->sprites;
    const uint8_t* sprites_flags = params->sprite_flags;
    const uint16_t* pal_rgb = params->palette;
    const uint8_t* layer0 = zvb->layers.raw_layer0;
    const uint8_t* layer1 = zvb->layers.raw_layer1;
    const uint8_t* tileset = zvb->tileset.raw;
    const int scroll_x = (int)zvb->ctrl.l0_scroll_x;
    const int scroll_y = (int)zvb->ctrl.l0_scroll_y;

    for (int px = 0; px < width; px++) {
        int sx, sy;
        gfx_source_px(px, py, params->affine_l0, params->l0_line, scroll_x, scroll_y, &sx, &sy);
        const int cell = gfx_cell(sx, sy, TILE_8X8);
        const int attr = layer1[cell];

        int ox = sx % TILE_8X8;
        int oy = sy % TILE_8X8;
        if (attr & TILE_8X8_ATTR_FLIP_X) {
            ox = (TILE_8X8 - 1) - ox;
        }
        if (attr & TILE_8X8_ATTR_FLIP_Y) {
            oy = (TILE_8X8 - 1) - oy;
        }

        const int tile_idx = layer0[cell] | ((attr & TILE_8X8_ATTR_HIGH_BANK) << 8);
        int color = tileset[tile_idx * TILESET_BYTES_PER_TILE_8X8 + oy * TILE_8X8 + ox];
        if (color != 0) {
            color = (color + (attr & TILE_8X8_ATTR_PALETTE)) & 0xff;
        }

        uint16_t pixel_rgb = pal_rgb[color];
        if (sprites_flags[px] & SPRITE_OPAQUE) {
            if (!(color != 0 && (sprites_flags[px] & SPRITE_BEHIND_FG))) {
                pixel_rgb = sprites_scanline[px];
            }
        }

        output[px] = pixel_rgb;
    }
}


static void render_scanline(zvb_t* zvb, int y, uint16_t* output)
{
    if (zvb_is_text_mode(zvb)) {
        render_text_scanline(zvb, y, output);
    } else if (zvb_is_bitmap_mode(zvb) || zvb_is_bitmap4_mode(zvb)) {
        uint16_t sprites[FB_WIDTH];
        uint8_t flags[FB_WIDTH];
        const uint16_t* pal = zvb_get_palette(zvb);
        const int width = low_resolution(zvb) ? LOWRES_WIDTH : FB_WIDTH;
        zvb_blitter_sprites_scanline(zvb, y, sprites, flags, pal);
        render_bitmap_scanline(zvb, y, output, sprites, flags, width);
    } else {
        uint16_t sprites[FB_WIDTH];
        uint8_t flags[FB_WIDTH];
        const uint16_t* pal = zvb_get_palette(zvb);
        const int width = low_resolution(zvb) ? LOWRES_WIDTH : FB_WIDTH;
        zvb_blitter_sprites_scanline(zvb, y, sprites, flags, pal);

        /* Affine2D, when enabled, replaces the scrolled coordinates of the
         * selected layer with the per-scanline transform. */
        const bool affine_on = zvb->affine.enable;
        const bool affine_l0 = affine_on && !zvb->affine.layer;
        const bool affine_l1 = affine_on && zvb->affine.layer;
        zvb_affine_line_t l0_line = { 0 };
        zvb_affine_line_t l1_line = { 0 };
        if (affine_l0) {
            zvb_affine_begin_line(&zvb->affine, y,
                                  (int)zvb->ctrl.l0_scroll_x, (int)zvb->ctrl.l0_scroll_y,
                                  &l0_line);
        }
        if (affine_l1) {
            zvb_affine_begin_line(&zvb->affine, y,
                                  (int)zvb->ctrl.l0_scroll_x, (int)zvb->ctrl.l0_scroll_y,
                                  &l1_line);
        }

        const gfx_scanline_params_t params = {
            .y = y,
            .width = width,
            .output = output,
            .sprites = sprites,
            .sprite_flags = flags,
            .palette = pal,
            .affine_l0 = affine_l0,
            .affine_l1 = affine_l1,
            .l0_line = &l0_line,
            .l1_line = &l1_line,
        };
        if (zvb_is_4bit_mode(zvb)) {
            render_gfx_4bit_scanline(zvb, &params);
        } else if (zvb->mode == MODE_GFX_320_8BIT_8X8) {
            render_gfx_8x8_scanline(zvb, &params);
        } else {
            render_gfx_8bit_scanline(zvb, &params);
        }
    }
}

/* Compose the requested display state without touching scanout or its latches. */
void zvb_blitter_preview(zvb_t* zvb, uint16_t* pixels, int stride, int* width, int* height)
{
    const bool lowres = low_resolution(zvb);
    *width = lowres ? LOWRES_WIDTH : FB_WIDTH;
    *height = lowres ? LOWRES_HEIGHT : FB_HEIGHT;
    for (int y = 0; y < *height; y++) {
        if (zvb->status.vid_ena) {
            render_scanline(zvb, y, pixels);
        } else {
            memset(pixels, 0, *width * sizeof(*pixels));
        }
        pixels += stride;
    }
}

#if ZVB_SCANLINE_RENDERING
void zvb_blitter_render_scanline(zvb_t* zvb, int scanline)
{
    if (!zvb->scanline_rendering || zvb->blitter.framebuffer == NULL ||
        scanline < 0 || scanline >= FB_HEIGHT) {
        return;
    }
    const bool lowres = low_resolution(zvb);
    /* Each low-resolution row is captured once, on its first display line. */
    if (lowres && scanline % LOWRES_SCALE != 0) {
        return;
    }
    const int y = lowres ? scanline / LOWRES_SCALE : scanline;
    const int width = lowres ? LOWRES_WIDTH : FB_WIDTH;
    zvb->blitter.raster_frame = true;
    if (zvb->screen_enabled) {
        render_scanline(zvb, y, zvb->blitter.framebuffer + y * FB_WIDTH);
    } else {
        memset(zvb->blitter.framebuffer + y * FB_WIDTH, 0, width * sizeof(uint16_t));
    }
}
#endif

static void render_frame(zvb_t* zvb)
{
#if ZVB_SCANLINE_RENDERING
    if (!zvb->blitter.raster_frame) {
#endif
        const int height = low_resolution(zvb) ? LOWRES_HEIGHT : FB_HEIGHT;
        for (int y = 0; y < height; y++) {
            render_scanline(zvb, y, zvb->blitter.framebuffer + y * FB_WIDTH);
        }
#if ZVB_SCANLINE_RENDERING
    }
#endif
    present_frame(zvb);
}

void zvb_blitter_render_text_mode(zvb_t* zvb)
{
    render_frame(zvb);
}

void zvb_blitter_render_bitmap_mode(zvb_t* zvb)
{
    render_frame(zvb);
}

void zvb_blitter_render_gfx_mode(zvb_t* zvb)
{
    render_frame(zvb);
}
