/*
 * SPDX-FileCopyrightText: 2025-2026 Zeal 8-bit Computer <contact@zeal8bit.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */


#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "hw/mmu.h"
#include "utils/vtimer.h"


/**
 * @brief I/O registers address, relative to the controller
 */
#define DMA_REG_CTRL       0x0
#define DMA_REG_DESC_ADDR0 0x1
#define DMA_REG_DESC_ADDR1 0x2
#define DMA_REG_DESC_ADDR2 0x3
/* Alpha mode, kept in its own register so a start write cannot alter it:
 * bit 0 selects the 4bpp nibble substitution (ALPHA_VAL low nibble is the key,
 * high nibble the replacement), bit 1 skips bytes whose two nibbles are the
 * key in that mode. */
#define DMA_REG_ALPHA_MODE 0x7
#define DMA_ALPHA_MODE_NIBBLE  0x01
#define DMA_ALPHA_MODE_SKIP    0x02
#define DMA_REG_ALPHA_VAL  0x8
#define DMA_REG_CLK_DIV    0x9

#define DMA_CTRL_START     0x80

#define DMA_OP_INC  0
#define DMA_OP_DEC  1

/* Descriptor flags, in the byte at offset 8 */
#define DMA_FLAG_LAST   (1u << 0)
#define DMA_FLAG_FILL   (1u << 5)   /* rd_addr's low byte is the pattern */
#define DMA_FLAG_ALPHA  (1u << 6)   /* bytes equal to ALPHA_VAL are not written */
#define DMA_FLAG_2D     (1u << 7)   /* width/height/strides descriptor */

/**
 * @brief DMA clock register type
 */

#ifdef __cplusplus
extern "C" {
#endif

typedef union {
    struct {
        uint8_t rd_cycle : 4;
        uint8_t wr_cycle : 4;
    };
    uint8_t raw;
} zvb_dma_clk_t;


typedef struct {
    /* Address of the current DMA descriptor */
    union {
        struct {
            uint8_t desc_addr0;
            uint8_t desc_addr1;
            uint8_t desc_addr2;
            uint8_t desc_rvd;
        };
        uint32_t desc_addr;
    };
    /* Clock divider for all the transfers */
    zvb_dma_clk_t      clk;
    /* Bus state; ordinary memory transfers are batched between timer events. */
    vtimer_node_t timer;
    enum { DMA_IDLE, DMA_REQUEST, DMA_DESCRIPTOR, DMA_READ, DMA_WRITE,
           DMA_RELEASE } state;
    uint8_t flags;
    uint8_t data;
    uint32_t rd_addr;
    uint32_t wr_addr;
    uint16_t remaining;
    uint16_t batch_remaining;
    /* 2D / fill / alpha state decoded from the current descriptor */
    uint8_t  alpha_val;
    uint16_t width;             /* Row width in bytes, 2D mode only */
    uint16_t column_remaining;  /* Bytes left in the current row */
    uint8_t  height;            /* Rows left, including the current one */
    uint8_t  rd_stride;         /* Stored divided by 4, like the hardware */
    uint8_t  wr_stride;
    bool     fill;
    bool     alpha;
    bool     ext_2d;
    bool     alpha_nibble;   /* 4bpp nibble substitution instead of byte skip */
    bool     alpha_skip;     /* nibble mode: skip bytes with both nibbles = key */
    bool     skip_write;     /* the current byte is transparent, do not write it */
    /* MMU for physical memory access */
    mmu_t* mmu;
    /* CPU-owned request line; must remain valid for the DMA lifetime. */
    bool* bus_requested;
    bool bus_connected; /* Physical handshake wiring, retained across reset */
} zvb_dma_t;


/**
 * @brief Initialize the DMA controller with physical bus handshake connectivity.
 * @param bus_requested Non-NULL CPU request line, valid until DMA teardown.
 */
void zvb_dma_init(zvb_dma_t* dma, vtimer_t* clock, mmu_t* mmu, bool* bus_requested, bool bus_connected);


/**
 * @brief Simulate a hardware reset on the DMA controller.
 */
void zvb_dma_reset(zvb_dma_t* dma);


/**
 * @brief Function to call when a read occurs on the dma I/O controller.
 *
 * @param port DMA register to read
 */
uint8_t zvb_dma_read(zvb_dma_t* dma, uint32_t port);


/**
 * @brief Function to call when a write occurs on the DMA I/O controller.
 *
 * @param port DMA register to write
 * @param value Value of the register
 */
void zvb_dma_write(zvb_dma_t* dma, uint32_t port, uint8_t value);

#ifdef __cplusplus
} /* extern "C" */
#endif
