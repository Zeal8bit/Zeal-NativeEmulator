/*
 * SPDX-FileCopyrightText: 2026 Zeal 8-bit Computer <contact@zeal8bit.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdbool.h>
#include "hw/zvb/zvb_affine.h"


void zvb_affine_init(zvb_affine_t* af)
{
    zvb_affine_reset(af);
}


void zvb_affine_reset(zvb_affine_t* af)
{
    af->enable = false;
    af->wrap = false;
    af->layer = false;
    af->cx = 0;
    af->cy = 0;
    af->mat_a = 0x0100;   /* 1.0 in 8.8 */
    af->mat_b = 0;
    af->mat_c = 0;
    af->mat_d = 0x0100;
    af->mat_f = 0;
    af->mat_g = 0x4000;   /* 1.0 in Q2.14 */
    af->latched = false;
    af->latch_data = 0;
}


/**
 * @brief Divide a Q8.8 value by a Q11.14 one, returning Q8.8, saturating.
 *
 * This is the hardware divider's contract: it works on magnitudes, saturates
 * when the quotient does not fit in 16 bits and truncates toward zero.
 */
static int16_t affine_div_q8_8(int16_t num, int32_t denom)
{
    if (denom == 0) {
        return 0;
    }
    int64_t quotient = ((int64_t)num << 14) / denom;
    if (quotient > 32767) {
        quotient = 32767;
    } else if (quotient < -32768) {
        quotient = -32768;
    }
    return (int16_t)quotient;
}


void zvb_affine_begin_line(const zvb_affine_t* af, int y, int scroll_x, int scroll_y,
                           zvb_affine_line_t* line)
{
    /* Perspective denominator for this line, Q11.14 */
    const int32_t z_y = (int32_t)af->mat_f * y + af->mat_g;

    const int16_t a = affine_div_q8_8(af->mat_a, z_y);
    const int16_t b = affine_div_q8_8(af->mat_b, z_y);
    const int16_t c = affine_div_q8_8(af->mat_c, z_y);
    const int16_t d = affine_div_q8_8(af->mat_d, z_y);

    const int32_t x0 = scroll_x - af->cx;
    const int32_t y0 = y + scroll_y - af->cy;

    line->du = a;
    line->dv = c;
    /* k_x = B'*y0 + cx, u0 = A'*x0 + k_x; same in Q19.8 */
    line->u0 = a * x0 + (b * y0 + ((int32_t)af->cx << 8));
    line->v0 = c * x0 + (d * y0 + ((int32_t)af->cy << 8));
}


uint8_t zvb_affine_read(zvb_affine_t* af, uint32_t reg)
{
    if (reg == ZVB_AFFINE_REG_CTRL) {
        return (uint8_t)((af->enable ? ZVB_AFFINE_CTRL_ENA : 0) |
                         (af->wrap ? ZVB_AFFINE_CTRL_WRAP : 0) |
                         (af->layer ? ZVB_AFFINE_CTRL_LAYER : 0));
    }
    /* Reads and writes share the low/high byte alternation */
    const bool low = !af->latched;
    af->latched = !af->latched;
    switch (reg) {
        case ZVB_AFFINE_REG_MATA: return low ? (af->mat_a & 0xff) : ((af->mat_a >> 8) & 0xff);
        case ZVB_AFFINE_REG_MATB: return low ? (af->mat_b & 0xff) : ((af->mat_b >> 8) & 0xff);
        case ZVB_AFFINE_REG_MATC: return low ? (af->mat_c & 0xff) : ((af->mat_c >> 8) & 0xff);
        case ZVB_AFFINE_REG_MATD: return low ? (af->mat_d & 0xff) : ((af->mat_d >> 8) & 0xff);
        case ZVB_AFFINE_REG_MATF: return low ? (af->mat_f & 0xff) : ((af->mat_f >> 8) & 0xff);
        case ZVB_AFFINE_REG_MATG: return low ? (af->mat_g & 0xff) : ((af->mat_g >> 8) & 0xff);
        case ZVB_AFFINE_REG_CX:   return low ? (af->cx & 0xff) : ((af->cx >> 8) & 0x07);
        case ZVB_AFFINE_REG_CY:   return low ? (af->cy & 0xff) : ((af->cy >> 8) & 0x03);
        default: return 0;
    }
}


void zvb_affine_write(zvb_affine_t* af, uint32_t reg, uint8_t value)
{
    if (reg == ZVB_AFFINE_REG_CTRL) {
        af->enable = (value & ZVB_AFFINE_CTRL_ENA) != 0;
        af->wrap = (value & ZVB_AFFINE_CTRL_WRAP) != 0;
        af->layer = (value & ZVB_AFFINE_CTRL_LAYER) != 0;
        return;
    }

    if (!af->latched) {
        af->latch_data = value;
        af->latched = true;
        return;
    }

    /* Second byte: commit {high, low} into the selected parameter */
    const uint16_t param = (uint16_t)((value << 8) | af->latch_data);
    switch (reg) {
        case ZVB_AFFINE_REG_MATA: af->mat_a = (int16_t)param; break;
        case ZVB_AFFINE_REG_MATB: af->mat_b = (int16_t)param; break;
        case ZVB_AFFINE_REG_MATC: af->mat_c = (int16_t)param; break;
        case ZVB_AFFINE_REG_MATD: af->mat_d = (int16_t)param; break;
        case ZVB_AFFINE_REG_MATF: af->mat_f = (int16_t)param; break;
        case ZVB_AFFINE_REG_MATG: af->mat_g = (int16_t)param; break;
        case ZVB_AFFINE_REG_CX:
            af->cx = (int16_t)(param % ZVB_AFFINE_MAX_SCROLL_X);
            break;
        case ZVB_AFFINE_REG_CY:
            af->cy = (int16_t)(param % ZVB_AFFINE_MAX_SCROLL_Y);
            break;
        default:
            break;
    }
    af->latched = false;
}
