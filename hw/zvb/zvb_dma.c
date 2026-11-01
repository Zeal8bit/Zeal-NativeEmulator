/*
 * SPDX-FileCopyrightText: 2025-2026 Zeal 8-bit Computer <contact@zeal8bit.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */


#include <stdint.h>
#include "hw/mmu.h"
#include "hw/zvb/zvb_dma.h"

#define DMA_DESC_SRC_LOW                 (0)
#define DMA_DESC_SRC_MID                 (1)
#define DMA_DESC_SRC_HIGH                (2)
#define DMA_DESC_DST_LOW                 (3)
#define DMA_DESC_DST_MID                 (4)
#define DMA_DESC_DST_HIGH                (5)
#define DMA_DESC_LENGTH_LOW              (6)
#define DMA_DESC_LENGTH_HIGH             (7)
#define DMA_DESC_FLAGS                   (8)
#define DMA_DESC_HEIGHT                  (9)
#define DMA_DESC_RD_STRIDE               (10)
#define DMA_DESC_WR_STRIDE               (11)
#define DMA_DESC_SIZE                    (12)
#define DMA_DESC_PADDING                 (3)
#define DMA_DESC_DATA_BYTES              (DMA_DESC_FLAGS + 1)
#define DMA_2D_WIDTH_MASK                (0x3ff)
#define DMA_2D_MAX_WIDTH                 (256)
#define DMA_ADDRESS_HIGH_MASK            (0x3f)
#define DMA_LAST_FLAG                    (DMA_FLAG_LAST)
#define DMA_OPERATION_MASK               (3)
#define DMA_READ_OPERATION_SHIFT         (1)
#define DMA_WRITE_OPERATION_SHIFT        (3)
#define DMA_RESET_CLOCK_DIVIDER          (0x56)

#define DMA_CLOCK_NS 20UL
#define DMA_ADDRESS_MASK (MEM_SPACE_SIZE - 1u)
#define DMA_BATCH_NS (32000UL)

static void dma_schedule(zvb_dma_t* dma, uint32_t clocks)
{
    vtimer_schedule_ns(&dma->timer, clocks * DMA_CLOCK_NS);
}


static inline uint32_t dma_next_address(uint32_t address, uint32_t operation)
{
    if (operation == DMA_OP_INC) {
        address++;
    } else if (operation == DMA_OP_DEC) {
        address--;
    }
    return address & DMA_ADDRESS_MASK;
}

/**
 * @brief Advance both addresses by one consumed byte.
 *
 * 1D mode applies the descriptor's per-side increment/decrement. 2D mode
 * always increments inside a row and, at the end of a row, jumps to the start
 * of the next one: last address + 1 + stride*4 - width, which is
 * row_start + stride*4. The strides are stored divided by 4.
 */
static void dma_advance_addresses(zvb_dma_t* dma)
{
    if (!dma->ext_2d) {
        dma->rd_addr = dma_next_address(dma->rd_addr, (dma->flags >> DMA_READ_OPERATION_SHIFT) & DMA_OPERATION_MASK);
        dma->wr_addr = dma_next_address(dma->wr_addr, (dma->flags >> DMA_WRITE_OPERATION_SHIFT) & DMA_OPERATION_MASK);
        return;
    }

    dma->column_remaining--;
    if (dma->column_remaining == 0) {
        if (dma->height > 1) {
            dma->rd_addr = (dma->rd_addr + 1u + (uint32_t)dma->rd_stride * 4u - dma->width) & DMA_ADDRESS_MASK;
            dma->wr_addr = (dma->wr_addr + 1u + (uint32_t)dma->wr_stride * 4u - dma->width) & DMA_ADDRESS_MASK;
            dma->height--;
        }
        dma->column_remaining = dma->width;
    } else {
        dma->rd_addr = (dma->rd_addr + 1u) & DMA_ADDRESS_MASK;
        dma->wr_addr = (dma->wr_addr + 1u) & DMA_ADDRESS_MASK;
    }
}

static bool dma_memory_access_can_defer(const mmu_t* mmu, uint32_t address)
{
    const map_entry_t* entry = &mmu->mem_mapping[address / MEM_SPACE_ALIGN];
    const device_t* dev = entry->dev;
    return dev != NULL && dev->mem_region.dma_access_can_defer != NULL &&
           dev->mem_region.dma_access_can_defer(entry->dev, address - entry->page_from * MEM_SPACE_ALIGN);
}

static void dma_schedule_writes(zvb_dma_t* dma, uint32_t read_clocks, uint32_t write_clocks)
{
    dma->batch_remaining = 1;
    if (!dma_memory_access_can_defer(dma->mmu, dma->wr_addr) || !dma_memory_access_can_defer(dma->mmu, dma->rd_addr)) {
        dma_schedule(dma, write_clocks);
        return;
    }
    uint32_t source = dma->rd_addr;
    uint32_t destination = dma->wr_addr;
    uint64_t deadline = vtimer_now_ns(dma->timer.clock) + write_clocks * DMA_CLOCK_NS;
    const uint64_t next_event = vtimer_next_deadline_ns(dma->timer.clock);
    const uint64_t batch_end = vtimer_now_ns(dma->timer.clock) + DMA_BATCH_NS;
    const uint64_t limit = next_event < batch_end ? next_event : batch_end;
    const uint32_t byte_ns = (read_clocks + write_clocks) * DMA_CLOCK_NS;
    while (dma->batch_remaining < dma->remaining && deadline + byte_ns < limit) {
        source = dma_next_address(source, (dma->flags >> DMA_READ_OPERATION_SHIFT) & DMA_OPERATION_MASK);
        destination = dma_next_address(destination, (dma->flags >> DMA_WRITE_OPERATION_SHIFT) & DMA_OPERATION_MASK);
        if (!dma_memory_access_can_defer(dma->mmu, destination) || !dma_memory_access_can_defer(dma->mmu, source)) {
            break;
        }
        dma->batch_remaining++;
        deadline += byte_ns;
    }
    /* Additional bytes stay strictly before the next observer; individual
     * transfers retain the timer queue's equal-deadline ordering. */
    vtimer_schedule_at_ns(&dma->timer, deadline);
}


static void dma_advance(void* userdata)
{
    zvb_dma_t* dma = userdata;
    const uint32_t read_clocks = 1u + dma->clk.rd_cycle;
    const uint32_t write_clocks = 1u + dma->clk.wr_cycle;

    switch (dma->state) {
        case DMA_REQUEST:
            /* Connected requests begin directly; chained requests reach this
             * state after one additional master clock. */
            dma->state = DMA_DESCRIPTOR;
            dma_schedule(dma, DMA_DESC_DATA_BYTES * read_clocks);
            break;

        case DMA_DESCRIPTOR: {
            /* Decode the consumed bytes together after their combined bus
             * delay. The first nine bytes are common to both descriptor
             * layouts; a 2D descriptor consumes bytes 9-11 as height and
             * strides, a 1D one skips them as padding. */
            uint8_t descriptor[DMA_DESC_SIZE];
            for (uint32_t i = 0; i < DMA_DESC_DATA_BYTES; i++) {
                descriptor[i] = mmu_phys_read_byte(dma->mmu, dma->desc_addr);
                dma->desc_addr = (dma->desc_addr + 1) & DMA_ADDRESS_MASK;
            }
            dma->rd_addr = descriptor[DMA_DESC_SRC_LOW] |
                (uint32_t)descriptor[DMA_DESC_SRC_MID] << 8 |
                (uint32_t)(descriptor[DMA_DESC_SRC_HIGH] & DMA_ADDRESS_HIGH_MASK) << 16;
            dma->wr_addr = descriptor[DMA_DESC_DST_LOW] |
                (uint32_t)descriptor[DMA_DESC_DST_MID] << 8 |
                (uint32_t)(descriptor[DMA_DESC_DST_HIGH] & DMA_ADDRESS_HIGH_MASK) << 16;
            dma->flags = descriptor[DMA_DESC_FLAGS];
            dma->fill  = (dma->flags & DMA_FLAG_FILL) != 0;
            dma->alpha = (dma->flags & DMA_FLAG_ALPHA) != 0;
            dma->ext_2d = (dma->flags & DMA_FLAG_2D) != 0;

            const uint16_t length = descriptor[DMA_DESC_LENGTH_LOW] |
                (uint16_t)descriptor[DMA_DESC_LENGTH_HIGH] << 8;
            if (dma->ext_2d) {
                for (uint32_t i = DMA_DESC_HEIGHT; i < DMA_DESC_SIZE; i++) {
                    descriptor[i] = mmu_phys_read_byte(dma->mmu, dma->desc_addr);
                    dma->desc_addr = (dma->desc_addr + 1) & DMA_ADDRESS_MASK;
                }
                /* Only the low 10 bits are the row width; 0 means 256 bytes,
                 * the widest a row can be. A zero height still transfers one
                 * row, like the hardware. */
                dma->width = length & DMA_2D_WIDTH_MASK;
                if (dma->width == 0) {
                    dma->width = DMA_2D_MAX_WIDTH;
                }
                dma->height = descriptor[DMA_DESC_HEIGHT];
                if (dma->height == 0) {
                    dma->height = 1;
                }
                dma->rd_stride = descriptor[DMA_DESC_RD_STRIDE];
                dma->wr_stride = descriptor[DMA_DESC_WR_STRIDE];
                dma->column_remaining = dma->width;
                dma->remaining = dma->width * dma->height;
            } else {
                dma->width = 0;
                dma->height = 0;
                dma->column_remaining = 0;
                dma->remaining = length;
                dma->desc_addr = (dma->desc_addr + DMA_DESC_PADDING) & DMA_ADDRESS_MASK;
            }

            if (dma->remaining == 0) {
                dma->state = (dma->flags & DMA_LAST_FLAG) ? DMA_RELEASE : DMA_REQUEST;
                dma_schedule(dma, 1);
            } else if (dma->fill) {
                /* No bus read: the source address's low byte is the pattern. */
                dma->data = dma->rd_addr & 0xff;
                dma->batch_remaining = 1;
                dma->state = DMA_WRITE;
                dma_schedule(dma, write_clocks);
            } else {
                dma->state = DMA_READ;
                dma_schedule(dma, read_clocks);
            }
            break;
        }

        case DMA_READ: {
            uint8_t data = mmu_phys_read_byte(dma->mmu, dma->rd_addr);
            bool skip = false;
            if (dma->alpha) {
                if (dma->alpha_nibble) {
                    /* 4bpp: substitute each nibble that matches the key, no
                     * destination read is needed since the whole byte is
                     * written (unless both nibbles are the key and skipping
                     * was requested). */
                    const uint8_t key = dma->alpha_val & 0x0f;
                    const uint8_t rep = dma->alpha_val >> 4;
                    const uint8_t hi = (uint8_t)(data >> 4);
                    const uint8_t lo = (uint8_t)(data & 0x0f);
                    skip = dma->alpha_skip && hi == key && lo == key;
                    data = (uint8_t)(((hi == key ? rep : hi) << 4) |
                                     (lo == key ? rep : lo));
                } else {
                    skip = data == dma->alpha_val;
                }
            }
            dma->data = data;
            dma->skip_write = skip;
            dma->state = DMA_WRITE;
            /* A skipped write only costs one clock. 2D rows also advance byte
             * by byte, so the multi-byte batch is reserved for plain 1D. */
            if (dma->alpha || dma->ext_2d) {
                dma->batch_remaining = 1;
                dma_schedule(dma, skip ? 1u : write_clocks);
            } else {
                dma_schedule_writes(dma, read_clocks, write_clocks);
            }
            break;
        }

        case DMA_WRITE:
            do {
                if (!dma->skip_write) {
                    mmu_phys_write_byte(dma->mmu, dma->wr_addr, dma->data);
                }
                if (dma->state != DMA_WRITE) {
                    return;
                }
                dma_advance_addresses(dma);
                dma->remaining--;
                dma->batch_remaining--;
                if (dma->batch_remaining != 0) {
                    dma->data = mmu_phys_read_byte(dma->mmu, dma->rd_addr);
                }
            } while (dma->batch_remaining != 0);
            if (dma->remaining == 0) {
                dma->state = (dma->flags & DMA_LAST_FLAG) ? DMA_RELEASE : DMA_REQUEST;
                dma_schedule(dma, 1);
            } else if (dma->fill) {
                dma->state = DMA_WRITE;
                dma->batch_remaining = 1;
                dma_schedule(dma, write_clocks);
            } else {
                dma->state = DMA_READ;
                dma_schedule(dma, read_clocks);
            }
            break;

        case DMA_RELEASE:
            dma->state = DMA_IDLE;
            if (dma->bus_requested) {
                *dma->bus_requested = false;
            }
            break;

        case DMA_IDLE:
            break;
    }
}


void zvb_dma_init(zvb_dma_t* dma, vtimer_t* clock, mmu_t* mmu, bool* bus_requested, bool bus_connected)
{
    dma->desc_addr = 0;
    dma->flags = 0;
    dma->mmu = mmu;
    dma->bus_requested = bus_requested;
    dma->bus_connected = bus_connected;
    vtimer_init_node(&dma->timer, clock, dma_advance, dma);
    zvb_dma_reset(dma);
}


void zvb_dma_reset(zvb_dma_t* dma)
{
    vtimer_cancel(&dma->timer);
    dma->state = DMA_IDLE;
    if (dma->bus_requested) {
        *dma->bus_requested = false;
    }
    dma->remaining = 0;
    dma->batch_remaining = 0;
    dma->wr_addr = 0;
    dma->rd_addr = 0;
    dma->alpha_val = 0;
    dma->fill = false;
    dma->alpha = false;
    dma->ext_2d = false;
    dma->alpha_nibble = false;
    dma->alpha_skip = false;
    dma->skip_write = false;
    dma->width = 0;
    dma->height = 0;
    dma->column_remaining = 0;
    dma->rd_stride = 0;
    dma->wr_stride = 0;
    /* CLK_DIV reset value in ZVB 1.0.0; descriptor address is unchanged. */
    dma->clk.raw = DMA_RESET_CLOCK_DIVIDER;
}


uint8_t zvb_dma_read(zvb_dma_t* dma, uint32_t port)
{
    switch (port) {
        case DMA_REG_DESC_ADDR0: return dma->desc_addr0;
        case DMA_REG_DESC_ADDR1: return dma->desc_addr1;
        case DMA_REG_DESC_ADDR2: return dma->desc_addr2;
        case DMA_REG_ALPHA_MODE: return (uint8_t)((dma->alpha_nibble ? DMA_ALPHA_MODE_NIBBLE : 0) |
                                                  (dma->alpha_skip ? DMA_ALPHA_MODE_SKIP : 0));
        case DMA_REG_ALPHA_VAL:  return dma->alpha_val;
        case DMA_REG_CLK_DIV:    return dma->clk.raw;
        default: return 0;
    }
}


void zvb_dma_write(zvb_dma_t* dma, uint32_t port, uint8_t value)
{
    switch (port) {
        case DMA_REG_CTRL:
            if ((value & DMA_CTRL_START) != 0) {
                if (dma->state == DMA_IDLE) {
                    dma->state = DMA_REQUEST;
                    /* A disconnected BUSREQ never reaches the CPU and no ACK
                     * returns. Keep the request pending without advancing it. */
                    if (dma->bus_connected) {
                        *dma->bus_requested = true;
                        dma_advance(dma);
                    }
                }
            }
            break;
        case DMA_REG_DESC_ADDR0:
            dma->desc_addr0 = value;
            break;
        case DMA_REG_DESC_ADDR1:
            dma->desc_addr1 = value;
            break;
        case DMA_REG_DESC_ADDR2:
            dma->desc_addr2 = value & DMA_ADDRESS_HIGH_MASK;
            break;
        case DMA_REG_ALPHA_MODE:
            dma->alpha_nibble = (value & DMA_ALPHA_MODE_NIBBLE) != 0;
            dma->alpha_skip = (value & DMA_ALPHA_MODE_SKIP) != 0;
            break;
        case DMA_REG_ALPHA_VAL:
            dma->alpha_val = value;
            break;
        case DMA_REG_CLK_DIV:
            dma->clk.raw = value;
            break;
        default:
            break;
    }
}
