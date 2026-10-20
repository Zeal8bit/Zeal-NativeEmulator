/*
 * SPDX-FileCopyrightText: 2026 Zeal 8-bit Computer <contact@zeal8bit.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdbool.h>
#include "hw/zvb/zvb_math.h"


void zvb_math_init(zvb_math_t* math)
{
    zvb_math_reset(math);
}


void zvb_math_reset(zvb_math_t* math)
{
    math->a = 0;
    math->b = 0;
    math->rem = 0;
    math->r = 0;
    math->aux = 0;
    math->status = 0;
}


static uint32_t math_shift_right(uint32_t value, uint8_t count, bool signed_op)
{
    while (count-- != 0) {
        value = signed_op ? (uint32_t)((int32_t)value >> 1) : (value >> 1);
    }
    return value;
}


static uint16_t math_magnitude(uint16_t value, bool signed_op, bool* negative)
{
    *negative = signed_op && (value & 0x8000) != 0;
    return *negative ? (uint16_t)(-(int16_t)value) : value;
}


/**
 * @brief Execute the operation selected by the CTRL byte.
 *
 * Mirrors the hardware: MUL loads the shifted product, MAC accumulates it in a
 * 33-bit sum (so the overflow is detectable), DIV keeps R and REM untouched
 * when B is zero and reports the fault through STATUS.DIV0.
 */
static void math_execute(zvb_math_t* math, uint8_t ctrl)
{
    const bool signed_op = (ctrl & ZVB_MATH_CTRL_SIGNED) != 0;
    const bool sub = (ctrl & ZVB_MATH_CTRL_SUB) != 0;
    const uint8_t op = ctrl & 0x7;

    math->status &= (uint8_t)~(ZVB_MATH_ST_DIV0 | ZVB_MATH_ST_OVF);

    switch (op) {
        case ZVB_MATH_OP_MUL:
        case ZVB_MATH_OP_MAC: {
            /* Operands are sign- or zero-extended to 17 bits before the
             * multiply, exactly like the DSP wrapper in the hardware. */
            const int64_t a = signed_op ? (int64_t)(int16_t)math->a : (int64_t)math->a;
            const int64_t b = signed_op ? (int64_t)(int16_t)math->b : (int64_t)math->b;
            const uint32_t product = (uint32_t)(a * b);
            const uint32_t shifted = math_shift_right(product, math->aux, signed_op);
            if (op == ZVB_MATH_OP_MUL) {
                math->r = shifted;
            } else {
                /* 33-bit accumulate: overflow shows as a sum that does not fit
                 * back in 32 bits, which is the same check as the RTL's
                 * carry-versus-sign comparison. */
                const int64_t r = (int64_t)(int32_t)math->r;
                const int64_t d = (int64_t)(int32_t)shifted;
                const int64_t sum = sub ? (r - d) : (r + d);
                if (sum < INT32_MIN || sum > INT32_MAX) {
                    math->status |= ZVB_MATH_ST_OVF;
                }
                math->r = (uint32_t)sum;
            }
            break;
        }
        case ZVB_MATH_OP_DIV: {
            bool a_neg, b_neg;
            const uint32_t a_mag = math_magnitude(math->a, signed_op, &a_neg);
            const uint32_t b_mag = math_magnitude(math->b, signed_op, &b_neg);
            if (b_mag == 0) {
                /* Reported, not corrected: R and REM keep their contents. */
                math->status |= ZVB_MATH_ST_DIV0;
                return;
            }
            /* The dividend is widened and pre-shifted by AUX, in 32 bits, so
             * the same bits are lost as on hardware. */
            const uint32_t dividend = a_mag << (math->aux & 0x1f);
            const uint32_t quotient = dividend / b_mag;
            const uint32_t remainder = dividend % b_mag;
            math->r = (a_neg != b_neg) ? (uint32_t)(-(int32_t)quotient) : quotient;
            math->rem = (uint16_t)(a_neg ? (uint16_t)(-(int16_t)remainder) : remainder);
            break;
        }
        case ZVB_MATH_OP_CLR:
        default:
            math->r = 0;
            break;
    }

    math->status &= (uint8_t)~ZVB_MATH_ST_BUSY;
    if (math->r == 0) {
        math->status |= ZVB_MATH_ST_ZERO;
    } else {
        math->status &= (uint8_t)~ZVB_MATH_ST_ZERO;
    }
    if (math->r & 0x80000000u) {
        math->status |= ZVB_MATH_ST_NEG;
    } else {
        math->status &= (uint8_t)~ZVB_MATH_ST_NEG;
    }
}


uint8_t zvb_math_read(zvb_math_t* math, uint32_t reg)
{
    switch (reg) {
        case ZVB_MATH_REG_A0:      return math->a & 0xff;
        case ZVB_MATH_REG_A1:      return (math->a >> 8) & 0xff;
        case ZVB_MATH_REG_B0:      return math->b & 0xff;
        case ZVB_MATH_REG_B1:      return (math->b >> 8) & 0xff;
        case ZVB_MATH_REG_REM0:    return math->rem & 0xff;
        case ZVB_MATH_REG_REM1:    return (math->rem >> 8) & 0xff;
        case ZVB_MATH_REG_R0:      return math->r & 0xff;
        case ZVB_MATH_REG_R1:      return (math->r >> 8) & 0xff;
        case ZVB_MATH_REG_R2:      return (math->r >> 16) & 0xff;
        case ZVB_MATH_REG_R3:      return (math->r >> 24) & 0xff;
        case ZVB_MATH_REG_STATUS:  return math->status;
        case ZVB_MATH_REG_AUX:     return math->aux;
        case ZVB_MATH_REG_VERSION: return ZVB_MATH_MODULE_VERSION;
        default:                   return 0;
    }
}


void zvb_math_write(zvb_math_t* math, uint32_t reg, uint8_t value)
{
    switch (reg) {
        case ZVB_MATH_REG_A0:
            math->a = (math->a & 0xff00) | value;
            break;
        case ZVB_MATH_REG_A1:
            math->a = (math->a & 0x00ff) | (uint16_t)value << 8;
            break;
        case ZVB_MATH_REG_B0:
            math->b = (math->b & 0xff00) | value;
            break;
        case ZVB_MATH_REG_B1:
            math->b = (math->b & 0x00ff) | (uint16_t)value << 8;
            break;
        case ZVB_MATH_REG_AUX:
            math->aux = value;
            break;
        case ZVB_MATH_REG_STATUS:
            /* Writing STATUS only clears the sticky fault flags. */
            math->status &= (uint8_t)~(ZVB_MATH_ST_DIV0 | ZVB_MATH_ST_OVF);
            break;
        case ZVB_MATH_REG_CTRL:
            if ((value & ZVB_MATH_CTRL_START) != 0) {
                /* A start while BUSY is ignored; this model never stays busy,
                 * so this only matters if STATUS is ever forced busy. */
                if ((math->status & ZVB_MATH_ST_BUSY) == 0) {
                    math_execute(math, value);
                }
            }
            break;
        default:
            break;
    }
}
