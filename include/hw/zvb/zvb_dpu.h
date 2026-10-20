/*
 * SPDX-FileCopyrightText: 2026 Zeal 8-bit Computer <contact@zeal8bit.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "hw/mmu.h"

/**
 * @file Emulation for the ZVB Data Port Unit.
 *
 * A VDP-style data port: the CPU programs a 16-bit offset inside one of the
 * two 64KB regions, chooses an auto-increment step, then streams bytes through
 * the data register. Every data access moves the pointer, so bulk VRAM
 * uploads, fills and dumps become a single OUT/IN loop.
 *
 * The registers live in the video board configuration block, at I/O 0x83-0x86
 * (relative 0x03-0x06). The DPU is an internal bus master, so a data access
 * never touches the external bus.
 */
#define ZVB_DPU_REG_ADDR_LO 0x03
#define ZVB_DPU_REG_ADDR_HI 0x04
#define ZVB_DPU_REG_CTRL    0x05
#define ZVB_DPU_REG_DATA    0x06

/* Step encoding in DPU_CTRL[1:0] */
#define ZVB_DPU_STEP_1  0x0   /* byte streams */
#define ZVB_DPU_STEP_2  0x1   /* word streams */
#define ZVB_DPU_STEP_M1 0x2   /* reverse streams */
#define ZVB_DPU_STEP_0  0x3   /* repeated writes to one address: fills */

/* DPU_CTRL[2]: 0 = main 64KB (tilemaps, palette, sprites, font) */
#define ZVB_DPU_CTRL_REGION 0x4
/* DPU_CTRL[2]: 1 = tileset 64KB */

typedef struct {
    uint16_t pointer;   /* Offset inside the selected 64KB region */
    uint8_t  step;      /* One of the ZVB_DPU_STEP_* values */
    bool     region;    /* false: main 64KB, true: tileset 64KB */
    mmu_t*   mmu;       /* Physical bus used for the internal accesses */
} zvb_dpu_t;


/**
 * @brief Initialize the data port, it stays disabled until programmed.
 */
void zvb_dpu_init(zvb_dpu_t* dpu, mmu_t* mmu);


/**
 * @brief Simulate a hardware reset: pointer and step back to their defaults,
 * the region and the MMU stay as they are.
 */
void zvb_dpu_reset(zvb_dpu_t* dpu);


/**
 * @brief Read one of the DPU registers, performing the memory access for DATA.
 */
uint8_t zvb_dpu_read(zvb_dpu_t* dpu, uint32_t reg);


/**
 * @brief Write one of the DPU registers, performing the memory access for DATA.
 */
void zvb_dpu_write(zvb_dpu_t* dpu, uint32_t reg, uint8_t value);
