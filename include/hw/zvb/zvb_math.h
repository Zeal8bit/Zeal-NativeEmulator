/*
 * SPDX-FileCopyrightText: 2026 Zeal 8-bit Computer <contact@zeal8bit.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>

/**
 * @file Emulation for the ZVB fixed-point math coprocessor.
 *
 * One 16x16 multiplier and a restoring divider, exposed as 16-bit operands and
 * a 32-bit result. AUX is the fixed-point shift: the post-shift of a multiply
 * or the pre-shift of a divide, so Q8.8 uses AUX=8, Q2.14 uses 14 and Q0.16
 * uses 16. AUX=0 is a plain integer multiply.
 *
 * The result is computed as soon as CTRL is written: there is no observable
 * latency, so STATUS.BUSY always reads back as 0.
 */
#define ZVB_MATH_REG_A0      0x0
#define ZVB_MATH_REG_A1      0x1
#define ZVB_MATH_REG_B0      0x2
#define ZVB_MATH_REG_B1      0x3
#define ZVB_MATH_REG_REM0    0x4
#define ZVB_MATH_REG_REM1    0x5
#define ZVB_MATH_REG_R0      0x8
#define ZVB_MATH_REG_R1      0x9
#define ZVB_MATH_REG_R2      0xa
#define ZVB_MATH_REG_R3      0xb
#define ZVB_MATH_REG_CTRL    0xc
#define ZVB_MATH_REG_STATUS  0xd
#define ZVB_MATH_REG_AUX     0xe
#define ZVB_MATH_REG_VERSION 0xf

/* CTRL bits */
#define ZVB_MATH_CTRL_SUB    (1u << 3)
#define ZVB_MATH_CTRL_SIGNED (1u << 4)
#define ZVB_MATH_CTRL_START  (1u << 7)

/* CTRL operations */
#define ZVB_MATH_OP_MUL 0
#define ZVB_MATH_OP_MAC 1
#define ZVB_MATH_OP_DIV 2
#define ZVB_MATH_OP_CLR 3

/* STATUS bits */
#define ZVB_MATH_ST_BUSY (1u << 0)
#define ZVB_MATH_ST_DIV0 (1u << 1)
#define ZVB_MATH_ST_ZERO (1u << 2)
#define ZVB_MATH_ST_NEG  (1u << 3)
#define ZVB_MATH_ST_OVF  (1u << 4)

#define ZVB_MATH_MODULE_VERSION 0x10

typedef struct {
    uint16_t a;
    uint16_t b;
    uint16_t rem;
    uint32_t r;
    uint8_t  aux;
    uint8_t  status;
} zvb_math_t;


void zvb_math_init(zvb_math_t* math);


void zvb_math_reset(zvb_math_t* math);


uint8_t zvb_math_read(zvb_math_t* math, uint32_t reg);


void zvb_math_write(zvb_math_t* math, uint32_t reg, uint8_t value);
