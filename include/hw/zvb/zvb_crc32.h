/*
 * SPDX-FileCopyrightText: 2025 Zeal 8-bit Computer <contact@zeal8bit.com>; David Higgins <zoul0813@me.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */


#pragma once

#include <stdint.h>
#include "hw/device.h"
#include "hw/pio.h"


#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t sum;
} zvb_crc32_t;

int zvb_crc32_init(zvb_crc32_t* crc32);

void zvb_crc32_update(zvb_crc32_t* crc32, uint8_t byte);
void zvb_crc32_reset(zvb_crc32_t* crc32);

void zvb_crc32_write(zvb_crc32_t* crc32, uint16_t subaddr, uint8_t data);

uint8_t zvb_crc32_read(zvb_crc32_t* crc32, uint16_t subaddr);

#ifdef __cplusplus
} /* extern "C" */
#endif
