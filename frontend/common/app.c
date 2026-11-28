/*
 * SPDX-FileCopyrightText: 2026 Zeal 8-bit Computer <contact@zeal8bit.com>; David Higgins <zoul0813@me.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "frontend/common/app.h"
#include "frontend/common/host.h"
#include "frontend/common/media.h"
#include "frontend/common/hostfs.h"
#include "utils/config.h"
#include "utils/log.h"
#if CONFIG_ENABLE_DEBUGGER
#include "frontend/common/symbols.h"
#endif

static void frontend_reset(void* userdata, zeal_t* machine, bool after_devices)
{
    (void) userdata;
    if (!after_devices) {
        frontend_reset_input(machine);
    } else if (config.arguments.uprog_filename) {
        /* If a user program was specified, re-read the ROM and re-inject it so
         * that recompiled programs are picked up automatically on reset. */
        flash_load_from_file(&machine->rom, config.images.rom, config.arguments.uprog_filename);
    }
}

int frontend_init(zeal_t* machine, bool frames, bool debug)
{
#if !CONFIG_ENABLE_DEBUGGER
    debug = false;
#endif
    frontend_open();
    const zeal_options_t options = {
        .host = &frontend_host,
        .frames = frames,
        .debugger = debug,
        .stop_on_reset = config.arguments.no_reset,
        .no_dma = config.arguments.no_dma,
#if ZVB_SCANLINE_RENDERING
        .no_scanline_rendering = config.arguments.no_scanline_rendering,
#endif
    };
    int err = zeal_init(machine, &options);
    if (err) {
        return err;
    }
    machine->reset_hook = frontend_reset;
#if CONFIG_ENABLE_DEBUGGER
    /* Load symbols if provided. */
    if (config.arguments.map_file) {
        if (!debugger_load_symbols(&machine->dbg, config.arguments.map_file, true) && config.arguments.strict) return 1;
    }
    if (config.arguments.breakpoints) {
        if (!debugger_set_breakpoints_str(&machine->dbg, config.arguments.breakpoints) && config.arguments.strict) {
            log_err_printf("Invalid startup breakpoint list: %s\n", config.arguments.breakpoints);
            return 1;
        }
    }
#endif
    frontend_bind_input(machine);
    frontend_rtc_bind(&machine->rtc, config.arguments.rtc_epoch ? &machine->cpu.clock.now_ns : NULL);
    if (!frontend_cf_init(&frontend_media, &machine->compactflash, config.arguments.cf_filename)) {
        machine->compactflash.parent.host = &frontend_host;
        mmu_register_io_device(&machine->cpu.mmu, 0x70, &machine->compactflash.parent);
    } else if (config.arguments.cf_filename && config.arguments.strict) {
        return 1;
    }
    err = frontend_eeprom_init(&frontend_media, &machine->eeprom, config.images.eeprom);
    if (err) {
        return err;
    }
    if (!config.arguments.isolated || config.arguments.hostfs_path) frontend_hostfs_bind(&machine->hostfs);
    if (options.frames) {
        v_log_printf(1, "[RENDER] Blitter: software\n");
    }
    return frontend_bind_output(machine);
}

void frontend_deinit(zeal_t* machine)
{
    frontend_hostfs_close();
    frontend_close(machine);
    frontend_media_close(&frontend_media);
    zeal_deinit(machine);
}
