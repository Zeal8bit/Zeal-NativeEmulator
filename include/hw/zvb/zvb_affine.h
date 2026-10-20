/*
 * SPDX-FileCopyrightText: 2026 Zeal 8-bit Computer <contact@zeal8bit.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/**
 * @file Emulation for the ZVB Affine2D controller.
 *
 * A per-scanline affine/perspective mapper for one of the two tile layers.
 * The matrix is 8.8 signed fixed point (A, B, C, D), the perspective terms are
 * Q2.14 (F, G) and the centre point is an integer (CX, CY). For every scanline
 * the hardware divides the matrix by the perspective denominator, then walks
 * the source coordinates one step per pixel:
 *
 *   z_y  = F*y + G
 *   A'..D' = A..D / z_y
 *   u = A'*(x + scroll_x - cx) + B'*(y + scroll_y - cy) + cx
 *   v = C'*(x + scroll_x - cx) + D'*(y + scroll_y - cy) + cy
 *
 * Out-of-range source coordinates are reported through `overflow`, which the
 * compositor turns into the all-ones coordinate ("void" area).
 */
#define ZVB_AFFINE_REG_CTRL 0x0
    #define ZVB_AFFINE_CTRL_LAYER (1u << 0)   /* 0 = layer 0, 1 = layer 1 */
    #define ZVB_AFFINE_CTRL_WRAP  (1u << 6)
    #define ZVB_AFFINE_CTRL_ENA   (1u << 7)
#define ZVB_AFFINE_REG_MATA 0x1
#define ZVB_AFFINE_REG_MATB 0x2
#define ZVB_AFFINE_REG_MATC 0x3
#define ZVB_AFFINE_REG_MATD 0x4
#define ZVB_AFFINE_REG_MATF 0x5
#define ZVB_AFFINE_REG_MATG 0x6
#define ZVB_AFFINE_REG_CX   0x7
#define ZVB_AFFINE_REG_CY   0x8

#define ZVB_AFFINE_MAX_SCROLL_X 1280
#define ZVB_AFFINE_MAX_SCROLL_Y 640

typedef struct {
    int16_t  mat_a;     /* 8.8 signed */
    int16_t  mat_b;
    int16_t  mat_c;
    int16_t  mat_d;
    int16_t  mat_f;     /* Q2.14 signed */
    int16_t  mat_g;
    int16_t  cx;
    int16_t  cy;
    bool     enable;
    bool     wrap;
    bool     layer;     /* false: layer 0, true: layer 1 */
    /* 16-bit parameters are written as two bytes, latched then committed */
    bool     latched;
    uint8_t  latch_data;
} zvb_affine_t;


/**
 * @brief One scanline of the transform, ready to be walked one pixel at a time.
 *
 * u/v are Q19.8 and du/dv Q8.8, the same fixed-point layout as the hardware
 * accumulator, so `u0 + du*x` matches the hardware's per-pixel result.
 */
typedef struct {
    int32_t u0;
    int32_t v0;
    int32_t du;
    int32_t dv;
} zvb_affine_line_t;


void zvb_affine_init(zvb_affine_t* af);
void zvb_affine_reset(zvb_affine_t* af);

uint8_t zvb_affine_read(zvb_affine_t* af, uint32_t reg);
void zvb_affine_write(zvb_affine_t* af, uint32_t reg, uint8_t value);

/**
 * @brief Compute the per-scanline constants.
 *
 * @param y        Scanline in the layer's coordinate space (0..479 or 0..239)
 * @param scroll_x Layer scroll, the transform is centred on it
 * @param scroll_y Layer scroll
 */
void zvb_affine_begin_line(const zvb_affine_t* af, int y, int scroll_x, int scroll_y,
                           zvb_affine_line_t* line);

/**
 * @brief Source coordinate for pixel @p x of the line.
 *
 * @param overflow Set to true when the coordinate is outside the 1280x640
 *                 render space, in which case the caller uses the void tile.
 */
static inline void zvb_affine_pixel(const zvb_affine_line_t* line, int x,
                                    int* u, int* v, bool* overflow)
{
    const int32_t u_fx = line->u0 + line->du * x;
    const int32_t v_fx = line->v0 + line->dv * x;
    const int ui = u_fx >> 8;
    const int vi = v_fx >> 8;
    *u = ui;
    *v = vi;
    *overflow = (ui < 0 || ui >= ZVB_AFFINE_MAX_SCROLL_X ||
                 vi < 0 || vi >= ZVB_AFFINE_MAX_SCROLL_Y);
}
