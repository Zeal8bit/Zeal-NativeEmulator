/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <inttypes.h>
#include <string.h>
#include "frontend/common/cli.h"
#include "debugger/debugger.h"
#include "utils/helpers.h"
#include "frontend/headless/console.h"

#include "frontend/headless/console_screenshot.h"
#include "hw/zvb/zvb.h"
#include "utils/log.h"

static uint32_t crc32_byte(uint32_t crc, uint8_t byte)
{
    crc ^= byte;
    for (unsigned bit = 0; bit < 8; bit++) {
        /* Reflected IEEE CRC-32 polynomial, least significant bit first. */
        crc = (crc >> 1) ^ ((crc & 1) ? UINT32_C(0xedb88320) : 0);
    }
    return crc;
}

static bool output_pixels(zvb_frame_t frame, const char* path, uint32_t* checksum)
{
    if (frame.pixels == NULL || frame.width <= 0 || frame.height <= 0) {
        console_error("[CONSOLE] No frame available\n");
        return false;
    }
    FILE* f = NULL;
    if (path) {
        f = fopen(path, "wb");
        if (!f) {
            console_error("Cannot open screenshot '%s'\n", path);
            return false;
        }
        fprintf(f, "P6\n%d %d\n255\n", frame.width, frame.height);
    }
    uint32_t crc = UINT32_MAX;
    for (int y = 0; y < frame.height; y++) {
        const uint16_t* row = (const uint16_t*) ((const uint8_t*) frame.pixels + y * frame.stride_bytes);
        for (int x = 0; x < frame.width; x++) {
            const uint16_t c = row[x];
            const uint8_t r5 = (c >> 11) & 0x1f, g6 = (c >> 5) & 0x3f, b5 = c & 0x1f;
            const uint8_t rgb[3] = {
                (uint8_t) ((r5 << 3) | (r5 >> 2)),
                (uint8_t) ((g6 << 2) | (g6 >> 4)),
                (uint8_t) ((b5 << 3) | (b5 >> 2)),
            };
            if (checksum) {
                for (unsigned channel = 0; channel < 3; channel++) {
                    crc = crc32_byte(crc, rgb[channel]);
                }
            }
            if (f) {
                fwrite(rgb, 1, 3, f);
            }
        }
    }
    if (f) {
        bool failed = ferror(f);
        if (fclose(f) || failed) {
            console_error("Failed writing screenshot %s\n", path);
            return false;
        }
    }
    if (checksum) {
        *checksum = ~crc;
    }
    return true;
}

/* Frames are only rendered when frame output is enabled, which headless
 * leaves off by default. The first screenshot turns it on and renders the
 * current video state (without mid-frame raster effects); later captures
 * return the last frame completed by normal execution, raster effects
 * included. Run at least one frame of T-states between captures for that. */
void console_screenshot(zeal_t* machine, int argc, char** argv)
{
    (void)argc;
    zvb_t* zvb = &machine->zvb;
    if (!zvb->rendering_enabled) {
        if (zvb_set_frame_output(zvb, true) != 0) {
            console_error("[CONSOLE] Could not enable frame output\n");
            return;
        }
        zvb_force_render(zvb);
    } else if (zvb_frame(zvb).sequence == 0) {
        zvb_force_render(zvb);
    }

    const zvb_frame_t frame = zvb_frame(zvb);
    if (!output_pixels(frame, argv[1], NULL)) {
        return;
    }
    console_print("[CONSOLE] Screenshot %dx%d (frame %llu) written to %s\n", frame.width, frame.height,
               (unsigned long long) frame.sequence, argv[1]);
}

void console_frame(zeal_t* machine, int argc, char** argv)
{
    uint64_t budget;
    if (!frontend_parse_number(argv[1], UINT64_MAX, &budget) || !budget) {
        console_error("Expected positive frame budget\n");
        return;
    }
    zvb_t* zvb = &machine->zvb;
    if (zvb_set_frame_output(zvb, true)) {
        console_error("Cannot enable frame output\n");
        return;
    }
    /* Wait for a new scanout to start, then for its visible rows to finish. */
    uint64_t initial_frame = zvb->frame_count;
    uint64_t start = machine->cpu.clock.now_ns;
    uint64_t elapsed = 0;
    const char* reason = "budget";
    bool preserve = machine->preserve_scanout_on_pause;
    machine->preserve_scanout_on_pause = true;
    debugger_continue(&machine->dbg);
    do {
        uint64_t vblank = zvb->vblank_count;
        zeal_step_result_t step = zeal_step(machine, true);
        elapsed = (machine->cpu.clock.now_ns - start) / TSTATE_NS;
        if (step & ZEAL_STEP_FATAL) {
            reason = "fatal";
            break;
        }
        if (step & ZEAL_STEP_STOP) {
            reason = "exit";
            break;
        }
        if (step & ZEAL_STEP_DEBUG_STOP) {
            reason = machine->dbg.watch_stopped ? "watchpoint" :
                     machine->dbg.breakpoint_stopped ? "breakpoint" : "debug_stop";
            break;
        }
        if (zvb->frame_count != initial_frame && zvb->vblank_count != vblank && (step & ZEAL_STEP_FRAME)) {
            reason = "frame";
            break;
        }
    } while (elapsed < budget);
    machine->preserve_scanout_on_pause = preserve;
    debugger_pause(&machine->dbg);
    console_stop_reason(reason);
    console_data("{\"reason\":\"%s\",\"pc\":%u,\"elapsed_tstates\":%" PRIu64 ",\"tstates\":%" PRIu64,
                 reason, machine->cpu.pc, elapsed, machine->cpu.clock.now_ns / TSTATE_NS);
    if (strcmp(reason, "frame")) {
        console_data("}");
        console_set_error_code(!strcmp(reason, "budget") ? "budget_exhausted" : "execution_stopped");
        console_error("Scanout interrupted at 0x%04x (%s)\n", machine->cpu.pc, reason);
        return;
    }
    zvb_frame_t frame = zvb_frame(zvb);
    uint32_t crc;
    if (output_pixels(frame, argc == 3 ? argv[2] : NULL, &crc)) {
        console_data(",\"width\":%d,\"height\":%d,\"sequence\":%" PRIu64 ",\"crc32\":\"%08" PRIx32 "\"",
                     frame.width, frame.height, (uint64_t)frame.sequence, crc);
        console_print("Frame %" PRIu64 " %dx%d RGB CRC32 %08" PRIx32 "\n",
                      (uint64_t)frame.sequence, frame.width, frame.height, crc);
    }
    console_data("}");
}
