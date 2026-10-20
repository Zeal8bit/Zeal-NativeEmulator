/*
 * SPDX-FileCopyrightText: 2026 Zeal 8-bit Computer <contact@zeal8bit.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdbool.h>
#include "hw/zvb/zvb.h"
#include "hw/zvb/zvb_dpu.h"

#define ZVB_DPU_REGION_SIZE 0x10000u

/**
 * @brief Physical address the pointer currently targets.
 *
 * Region 0 is the board's first 64KB (tilemaps, palette, sprites, font),
 * region 1 is the 64KB tileset RAM that follows it.
 */
static uint32_t zvb_dpu_address(const zvb_dpu_t* dpu)
{
    return ZVB_PHYS_ADDR_BASE + (dpu->region ? ZVB_DPU_REGION_SIZE : 0) + dpu->pointer;
}


/**
 * @brief Move the pointer by one step, wrapping inside the 16-bit offset.
 */
static void zvb_dpu_advance(zvb_dpu_t* dpu)
{
    switch (dpu->step) {
        case ZVB_DPU_STEP_2:
            dpu->pointer += 2;
            break;
        case ZVB_DPU_STEP_M1:
            dpu->pointer -= 1;
            break;
        case ZVB_DPU_STEP_0:
            break;
        default:
            dpu->pointer += 1;
            break;
    }
}


void zvb_dpu_init(zvb_dpu_t* dpu, mmu_t* mmu)
{
    dpu->mmu = mmu;
    zvb_dpu_reset(dpu);
}


void zvb_dpu_reset(zvb_dpu_t* dpu)
{
    dpu->pointer = 0;
    dpu->step = ZVB_DPU_STEP_1;
    dpu->region = false;
}


uint8_t zvb_dpu_read(zvb_dpu_t* dpu, uint32_t reg)
{
    switch (reg) {
        case ZVB_DPU_REG_ADDR_LO:
            return dpu->pointer & 0xff;
        case ZVB_DPU_REG_ADDR_HI:
            return (dpu->pointer >> 8) & 0xff;
        case ZVB_DPU_REG_CTRL:
            return (uint8_t)((dpu->region ? ZVB_DPU_CTRL_REGION : 0) | (dpu->step & 0x3));
        case ZVB_DPU_REG_DATA: {
            /* The access and the pointer move are one operation on hardware:
             * the pointer is advanced as the transfer starts. */
            const uint8_t data = mmu_phys_read_byte(dpu->mmu, zvb_dpu_address(dpu));
            zvb_dpu_advance(dpu);
            return data;
        }
        default:
            return 0;
    }
}


void zvb_dpu_write(zvb_dpu_t* dpu, uint32_t reg, uint8_t value)
{
    switch (reg) {
        case ZVB_DPU_REG_ADDR_LO:
            dpu->pointer = (dpu->pointer & 0xff00) | value;
            break;
        case ZVB_DPU_REG_ADDR_HI:
            dpu->pointer = (dpu->pointer & 0x00ff) | (uint16_t)value << 8;
            break;
        case ZVB_DPU_REG_CTRL:
            dpu->step = value & 0x3;
            dpu->region = (value & ZVB_DPU_CTRL_REGION) != 0;
            break;
        case ZVB_DPU_REG_DATA:
            mmu_phys_write_byte(dpu->mmu, zvb_dpu_address(dpu), value);
            zvb_dpu_advance(dpu);
            break;
        default:
            break;
    }
}
