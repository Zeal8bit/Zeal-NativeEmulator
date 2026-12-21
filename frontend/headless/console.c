/*
 * SPDX-FileCopyrightText: 2026 Zeal 8-bit Computer <contact@zeal8bit.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file console.c
 * @brief Interactive console for headless/automated runs.
 *
 * Reads one command per line from stdin and feeds keyboard events into the
 * existing keyboard device (key_pressed()/key_released()). The 'run' command
 * advances the emulation at instruction boundaries using a T-state budget, so test scripts
 * are deterministic and can run faster than real time.
 *
 * Debugger commands (see console_debug.c) are registered in the dispatch
 * table alongside the execution and input commands.
 */

#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

#include "frontend/headless/console.h"
#include "frontend/headless/console_debug.h"
#include "frontend/headless/console_keys.h"
#include "frontend/headless/console_screenshot.h"
#include "utils/helpers.h"
#include "utils/log.h"
#include "utils/version.h"

static bool quit_requested;

static void console_reset(zeal_t* machine, int argc, char** argv)
{
    (void) argc; (void) argv;
    if (machine->should_exit) {
        console_error("Guest execution has ended\n");
        return;
    }
    zeal_reset(machine);
    console_stop_reason("reset");
    console_print("[CONSOLE] Reset\n");
}


static void console_quit(zeal_t* machine, int argc, char** argv)
{
    (void) argc; (void) argv;
    quit_requested = true;
    console_print("[CONSOLE] Quit\n");
    zeal_exit(machine);
}


/* The grammar drives both command validation and interactive discovery. */
typedef struct {
    const char* name;
    const char* alias;
    unsigned min_args;
    unsigned max_args;
    console_cmd_fn handler;
    const char* usage;
} command_t;

static void console_info(zeal_t* machine, int argc, char** argv)
{
    (void)argc; (void)argv;
    bool scanlines = false;
#if ZVB_SCANLINE_RENDERING
    scanlines = machine->zvb.scanline_rendering;
#endif
    console_data("{\"protocol_version\":1,\"version\":\"%s\",\"cpu_hz\":%lu,\"trace_capacity\":%u,"
                 "\"dma\":%s,\"frame_output\":%s,\"scanline_rendering\":%s}",
                 ZEAL_NATIVE_VERSION, CPUFREQ, zeal_trace_capacity(), config.arguments.no_dma ? "false" : "true",
                 machine->zvb.rendering_enabled ? "true" : "false", scanlines ? "true" : "false");
    console_print("Protocol 1, emulator %s, %lu Hz, trace capacity %u, DMA %s, frame output %s, scanlines %s\n",
                  ZEAL_NATIVE_VERSION, CPUFREQ, zeal_trace_capacity(), config.arguments.no_dma ? "off" : "on",
                  machine->zvb.rendering_enabled ? "on" : "off", scanlines ? "on" : "off");
}

static void console_help(zeal_t* machine, int argc, char** argv);

static const command_t commands[] = {
    {"info", NULL, 0, 0, console_info, "info"},
    {"help", NULL, 0, 0, console_help, "help"},
    {"press", NULL, 1, 1, console_key, "press KEY"},
    {"release", NULL, 1, 1, console_key, "release KEY"},
    {"tap", NULL, 1, 1, console_tap, "tap KEY"},
    {"run", NULL, 1, 1, console_debug_execute, "run TSTATES"},
    {"sample", NULL, 3, 3, console_debug_execute, "sample ADDR HITS MAX_TOTAL_TSTATES"},
    {"until", NULL, 2, 2, console_debug_execute, "until ADDRESS_OR_SYMBOL MAX_TSTATES"},
    {"continue", "c", 0, 0, console_debug_execute, "c, continue"},
    {"step", "s", 0, 0, console_debug_execute, "s, step"},
    {"step_over", "so", 0, 1, console_debug_execute, "so, step_over [MAX_TSTATES]"},
    {"pause", "p", 0, 0, console_debug_pause, "p, pause"},
    {"reset", NULL, 0, 0, console_reset, "reset"},
    {"quit", NULL, 0, 0, console_quit, "quit"},
    {"bp", NULL, 1, 1, console_debug_bp, "bp ADDR"},
    {"bc", NULL, 1, 1, console_debug_bc, "bc ADDR"},
    {"bl", NULL, 0, 0, console_debug_bl, "bl"},
    {"regs", NULL, 0, 0, console_debug_regs, "regs"},
    {"rb", NULL, 1, 2, console_debug_rb, "rb ADDR [COUNT]"},
    {"r16", NULL, 1, 1, console_debug_r16, "r16 ADDR"},
    {"r32", NULL, 1, 1, console_debug_r32, "r32 ADDR"},
    {"wb", NULL, 2, 257, console_debug_wb, "wb ADDR BYTE... (1-256 bytes)"},
    {"expect", NULL, 3, 258, console_debug_wb, "expect mem ADDR BYTE... (1-256 bytes)"},
    {"u", NULL, 0, 2, console_debug_disasm, "u [ADDR [COUNT]]"},
    {"mmu", NULL, 0, 0, console_debug_mmu, "mmu"},
    {"wp", NULL, 2, 2, console_debug_watch, "wp ADDR r|w|rw"},
    {"wc", NULL, 1, 1, console_debug_watch, "wc ADDR"},
    {"trace", NULL, 0, 1, console_debug_trace, "trace [on|off|COUNT]"},
    {"stack", NULL, 0, 0, console_debug_stack, "stack"},
    {"frame", NULL, 1, 2, console_frame, "frame MAX_TSTATES [FILE.ppm]"},
    {"screenshot", NULL, 1, 1, console_screenshot, "screenshot FILE.ppm"},
};

static void console_help(zeal_t* machine, int argc, char** argv)
{
    (void) machine; (void) argc; (void) argv;
    for (unsigned i = 0; i < DIM(commands); i++) {
        console_print("  %s\n", commands[i].usage);
    }
    console_print("Keys: A-Z, 0-9, UP, DOWN, LEFT, RIGHT, ENTER, ESC, SPACE, BACKSPACE,\n");
    console_print("TAB, SHIFT, CTRL, ALT, HOME, END, DELETE, INSERT, PAGE_UP, PAGE_DOWN,\n");
    console_print("F1-F12, keypad and punctuation keys.\n");
}

static void dispatch(zeal_t* machine, char* line)
{
    char* argv[259]; /* expect mem ADDRESS + 256 bytes */
    unsigned argc = 0;
    for (char* token = strtok(line, " \t\r"); token != NULL; token = strtok(NULL, " \t\r")) {
        if (argc == DIM(argv)) {
            console_error("Too many arguments\n");
            return;
        }
        argv[argc++] = token;
    }
    for (unsigned i = 0; i < DIM(commands); i++) {
        const command_t* cmd = &commands[i];
        if (strcmp(cmd->name, argv[0]) != 0 && (cmd->alias == NULL || strcmp(cmd->alias, argv[0]) != 0)) {
            continue;
        }
        if (argc - 1 < cmd->min_args || argc - 1 > cmd->max_args) {
            console_error("Usage: %s\n", cmd->usage);
        } else {
            cmd->handler(machine, (int) argc, argv);
        }
        return;
    }
    console_error("Unknown command: %s\n", argv[0]);
}

int console_run(zeal_t* machine)
{
    bool prompt = !console_json() && isatty(fileno(stdin));
    quit_requested = false;
    /* A guest exit during run must not skip later assertions in a CI script.
     * Keep its final state inspectable until the strict client sends quit/EOF. */
    for (unsigned line = 1; !quit_requested && !machine->compactflash.failed; line++) {
        if (machine->should_exit && !config.arguments.strict) {
            break;
        }
        if (prompt) {
            fputs("debug> ", stdout);
            fflush(stdout);
        }
        char buf[4096];
        size_t n = 0;
        bool invalid = false;
        int c;
        /* Drain the whole line even after a NUL or overflow so its tail
         * cannot be interpreted as a separate command. */
        while ((c = getchar()) != EOF && c != '\n') {
            if (c == '\0' || n == sizeof(buf) - 1) {
                invalid = true;
            } else {
                buf[n++] = (char) c;
            }
        }
        if (ferror(stdin) != 0) {
            perror("console stdin");
            return 1;
        }
        if (n == 0 && c == EOF && !invalid) {
            break;
        }
        buf[n] = 0;
        /* Skip leading whitespace and ignore blank or comment lines.
         * Invalid lines still need an error reply, even if they look empty. */
        char* start = buf + strspn(buf, " \t\r");
        if (!invalid && (*start == '\0' || *start == '#')) {
            continue;
        }
        console_begin(line, start);
        if (invalid) {
            console_error("Command contains NUL or exceeds 4095 bytes\n");
        } else {
            dispatch(machine, start);
        }
        bool stop = !console_end() && config.arguments.strict;
        if (stop && config.arguments.failure_report != NULL) {
            console_failure_report(machine);
        }
        if (stop) {
            return 1;
        }
    }
    return 0;
}
