/*
 * SPDX-FileCopyrightText: 2026 Zeal 8-bit Computer <contact@zeal8bit.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdlib.h>
#include <inttypes.h>
#include "utils/helpers.h"
#include <string.h>

#include "frontend/headless/console.h"
#include "frontend/headless/console_debug.h"
#include "frontend/common/cli.h"
#include "debugger/debugger.h"
#include "debugger/zeal_debugger.h"


void console_debug_execute(zeal_t* machine, int argc, char** argv)
{
    if (machine->should_exit) {
        console_error("Guest execution has ended\n");
        return;
    }
    const char* cmd = argv[0];
    bool sample = strcmp(cmd, "sample") == 0;
    uint64_t hits = 1;
    if (sample && (!frontend_parse_number(argv[2], UINT32_MAX, &hits) || !hits)) {
        console_error("Expected positive sample count\n");
        return;
    }
    bool until = sample || strcmp(cmd, "until") == 0;
    bool over = strcmp(cmd, "so") == 0 || strcmp(cmd, "step_over") == 0;
    bool step = strcmp(cmd, "s") == 0 || strcmp(cmd, "step") == 0;
    uint64_t budget = 0;
    if (argc > 1 && (!frontend_parse_number(argv[argc-1], UINT64_MAX, &budget) || !budget)) {
        console_error("Invalid positive T-state budget: %s\n", argv[argc-1]);
        return;
    }
    hwaddr target = 0;
    bool owned = false;
    if (until || over) {
        if (over) {
            target = zeal_step_over_target(machine);
        } else if (!debugger_resolve_logical_address(&machine->dbg, argv[1], &target)) {
            console_set_error_code("unknown_symbol");
            console_error("Invalid checkpoint: %s\n", argv[1]);
            return;
        }
        if (!debugger_is_breakpoint_set(&machine->dbg, target)) {
            owned = debugger_set_temporary_breakpoint(&machine->dbg, target);
            if (!owned) {
                console_error("No free breakpoint for checkpoint 0x%04x\n", target);
                return;
            }
        }
    }
    uint64_t elapsed = 0, stamp;
    unsigned pc;
    watchpoint_hit_t hit;
    bool watched;
    zeal_run_result_t result;
    const char* reason;
    if (sample) {
        console_data("{\"samples\":[");
    }
    uint64_t samples = 0;
    do {
        if (samples > 0) {
            if (elapsed >= budget) {
                reason = "budget";
                break;
            }
            /* A hit consumes only the temporary checkpoint. */
            if (owned && !debugger_set_temporary_breakpoint(&machine->dbg, target)) {
                reason = "breakpoint_unavailable";
                break;
            }
        }
        if (step) {
            debugger_step(&machine->dbg);
        } else {
            debugger_continue(&machine->dbg);
        }
        result = zeal_debugger_run_result(machine, budget - elapsed);
        elapsed += result.elapsed_tstates;


        pc = machine->cpu.pc;
        stamp = machine->cpu.clock.now_ns / TSTATE_NS;
        watched = debugger_get_watchpoint_hit(&machine->dbg, &hit);
        reason = "budget";
        if (result.reason & ZEAL_STEP_FATAL) {
            reason = "fatal";
        } else if (result.reason & ZEAL_STEP_STOP) {
            reason = "exit";
        } else if (watched) {
            reason = "watchpoint";
        } else if (result.reason & ZEAL_STEP_DEBUG_STOP) {
            if ((until || over) && pc == target) {
                reason = until ? "target" : "step";
            } else if (machine->dbg.breakpoint_stopped) {
                reason = "breakpoint";
            } else {
                reason = step ? "step" : "debug_stop";
            }
        }
        if (!sample || strcmp(reason, "target") != 0) {
            break;
        }
        samples++;
        console_data("%s%" PRIu64, samples > 1 ? "," : "", stamp);
        console_print("[DBG] Sample %" PRIu64 " at %" PRIu64 " T-states\n", samples, stamp);
    } while (samples < hits);
    if (owned) {
        debugger_clear_breakpoint_if_temporary(&machine->dbg, target);
    }
    console_data(sample ? "]," : "{");
    console_stop_reason(reason);
    console_data("\"reason\":\"%s\",\"pc\":%u,\"tstates\":%" PRIu64
                 ",\"elapsed_tstates\":%" PRIu64, reason, pc, stamp, elapsed);
    if (watched) {
        const char* access = hit.type == WATCHPOINT_WRITE ? "write" : "read";
        console_data(",\"watch\":{\"pc\":%u,\"address\":%u,\"value\":%u,\"access\":\"%s\"}",
                     hit.pc, hit.addr, hit.value, access);
        console_print("[DBG] %s 0x%04x = 0x%02x by PC 0x%04x\n", access, hit.addr, hit.value, hit.pc);
    }
    console_data("}");
    dbg_instr_t instr;
    int size = debugger_disassemble_address(&machine->dbg, pc, &instr);
    console_print("[DBG] Paused @ 0x%04x (cyc=%lu): %s [%s, elapsed=%" PRIu64 ", tstates=%" PRIu64 "]\n",
                  pc, machine->cpu.cyc, size > 0 ? instr.instruction : "?", reason, elapsed, stamp);
    if ((until && strcmp(reason, "target")) || (over && !strcmp(reason, "budget")) ||
        (result.reason & ZEAL_STEP_FATAL)) {
        console_set_error_code(strcmp(reason, "budget") == 0 ? "budget_exhausted" : "execution_stopped");
        console_error("Execution stopped at 0x%04x (%s) during %s\n", pc, reason, cmd);
    }
}

void console_debug_pause(zeal_t* machine, int argc, char** argv)
{
    (void) argc;
    (void) argv;
    debugger_pause(&machine->dbg);
    console_print("[DBG] Paused\n");
}


void console_debug_bp(zeal_t* machine, int argc, char** argv)
{
    (void)argc;
    hwaddr addr;
    if (!debugger_resolve_logical_address(&machine->dbg, argv[1], &addr)) {
        console_set_error_code("unknown_symbol");
        console_error("[CONSOLE] Invalid address or symbol: '%s'\n", argv[1]);
        return;
    }
    if (debugger_is_breakpoint_enabled(&machine->dbg, addr) || debugger_set_breakpoint(&machine->dbg, addr)) {
        console_data("{\"address\":%u}", addr);
        console_print("[DBG] Breakpoint set @ 0x%04x\n", addr);
    } else {
        console_error("[CONSOLE] Failed to set breakpoint @ 0x%04x\n", addr);
    }
}


void console_debug_bc(zeal_t* machine, int argc, char** argv)
{
    (void)argc;
    hwaddr addr;
    if (!debugger_resolve_logical_address(&machine->dbg, argv[1], &addr)) {
        console_set_error_code("unknown_symbol");
        console_error("[CONSOLE] Invalid address or symbol: '%s'\n", argv[1]);
        return;
    }
    if (debugger_clear_breakpoint(&machine->dbg, addr)) {
        console_print("[DBG] Breakpoint cleared @ 0x%04x\n", addr);
    } else {
        console_print("[DBG] No breakpoint @ 0x%04x\n", addr);
    }
}


void console_debug_bl(zeal_t* machine, int argc, char** argv)
{
    (void) argc;
    (void) argv;
    hwaddr bps[DBG_MAX_POINTS];
    const int count = debugger_get_breakpoints(&machine->dbg, bps, DBG_MAX_POINTS);
    console_data("[");
    for (int i = 0; i < count; i++) {
        console_data("%s%u", i ? "," : "", bps[i]);
    }
    console_data("]");
    if (count == 0) {
        console_print("[DBG] No breakpoints\n");
        return;
    }
    for (int i = 0; i < count; i++) {
        const char* sym = debugger_get_symbol(&machine->dbg, bps[i]);
        if (sym != NULL) {
            console_print("[DBG] %2d: 0x%04x (%s)\n", i, bps[i], sym);
        } else {
            console_print("[DBG] %2d: 0x%04x\n", i, bps[i]);
        }
    }
}


void console_debug_regs(zeal_t* machine, int argc, char** argv)
{
    (void) argc;
    (void) argv;
    regs_t regs;
    debugger_get_registers(&machine->dbg, &regs);
    console_data("{\"pc\":%u,\"sp\":%u,\"af\":%u,\"bc\":%u,\"de\":%u,\"hl\":%u,\"ix\":%u,\"iy\":%u,\"i\":%u,\"r\":%u}",
                 regs.pc, regs.sp, regs.af, regs.bc, regs.de, regs.hl, regs.ix, regs.iy, regs.i, regs.r);
    console_print("[DBG] PC=%04x SP=%04x\n", regs.pc, regs.sp);
    console_print("[DBG] AF=%04x BC=%04x DE=%04x HL=%04x\n", regs.af, regs.bc, regs.de, regs.hl);
    console_print("[DBG] IX=%04x IY=%04x I=%02x R=%02x\n", regs.ix, regs.iy, regs.i, regs.r);
}


void console_debug_rb(zeal_t* machine, int argc, char** argv)
{
    hwaddr addr;
    if (!debugger_resolve_logical_address(&machine->dbg, argv[1], &addr)) {
        console_set_error_code("unknown_symbol");
        console_error("[CONSOLE] Invalid address or symbol: '%s'\n", argv[1]);
        return;
    }
    int count = 16;
    if (argc >= 3) {
        char* endptr = NULL;
        const long n = strtol(argv[2], &endptr, 0);
        if (endptr == argv[2] || *endptr != '\0' || n < 1 || n > 256) {
            console_error("[CONSOLE] Invalid count: '%s'\n", argv[2]);
            return;
        }
        count = (int) n;
    }
    uint8_t buf[256];
    debugger_read_memory(&machine->dbg, addr, count, buf);
    console_data("{\"address\":%u,\"bytes\":[", addr);
    for (int i = 0; i < count; i++) {
        console_data("%s%u", i ? "," : "", buf[i]);
    }
    console_data("]}");
    for (int i = 0; i < count; i += 16) {
        console_print("[DBG] %04x: ", (uint16_t)(addr + i));
        for (int j = 0; j < 16 && (i + j) < count; j++) {
            console_print("%02x ", buf[i + j]);
        }
        console_print("\n");
    }
}


void console_debug_r16(zeal_t* machine, int argc, char** argv)
{
    (void)argc;
    hwaddr addr;
    if (!debugger_resolve_logical_address(&machine->dbg, argv[1], &addr)) {
        console_set_error_code("unknown_symbol");
        console_error("[CONSOLE] Invalid address or symbol: '%s'\n", argv[1]);
        return;
    }
    uint8_t buf[2];
    debugger_read_memory(&machine->dbg, addr, 2, buf);
    console_data("%u", (unsigned)(buf[0] | (buf[1] << 8)));
    console_print("[DBG] 0x%04x: %04x\n", (uint16_t) addr, (unsigned int)(buf[0] | (buf[1] << 8)));
}


void console_debug_r32(zeal_t* machine, int argc, char** argv)
{
    (void)argc;
    hwaddr addr;
    if (!debugger_resolve_logical_address(&machine->dbg, argv[1], &addr)) {
        console_set_error_code("unknown_symbol");
        console_error("[CONSOLE] Invalid address or symbol: '%s'\n", argv[1]);
        return;
    }
    uint8_t buf[4];
    debugger_read_memory(&machine->dbg, addr, 4, buf);
    const uint32_t v = buf[0] | (buf[1] << 8) | (buf[2] << 16) | ((uint32_t)buf[3] << 24);
    console_data("%" PRIu32, v);
    console_print("[DBG] 0x%04x: %08x\n", (uint16_t) addr, (unsigned int) v);
}


void console_debug_wb(zeal_t* machine, int argc, char** argv)
{
    bool expect = !strcmp(argv[0], "expect");
    if (expect && strcmp(argv[1], "mem")) {
        console_error("Usage: expect mem <address> <bytes...>\n");
        return;
    }
    int index = expect ? 2 : 1;
    hwaddr addr;
    if (!debugger_resolve_logical_address(&machine->dbg, argv[index], &addr)) {
        console_set_error_code("unknown_symbol");
        console_error("Invalid address or symbol: %s\n", argv[index]);
        return;
    }
    uint8_t buf[256];
    if (argc - index - 1 > (int) sizeof(buf)) {
        console_error("Too many bytes (maximum 256)\n");
        return;
    }
    int n = 0;
    for (int i = index + 1; i < argc; i++) {
        uint64_t value;
        if (!frontend_parse_number(argv[i], UINT8_MAX, &value)) {
            console_error("Invalid byte: %s\n", argv[i]);
            return;
        }
        buf[n++] = (uint8_t)value;
    }
    if (expect) {
        uint8_t actual[sizeof(buf)];
        debugger_read_memory(&machine->dbg, addr, n, actual);
        for (int i = 0; i < n; i++) {
            if (actual[i] != buf[i]) {
                console_mismatch((uint16_t)(addr+i), buf[i], actual[i]);
                console_set_error_code("memory_mismatch");
                console_error("Memory 0x%04x: expected 0x%02x, got 0x%02x\n",
                              (uint16_t)(addr+i), buf[i], actual[i]);
                return;
            }
        }
        return;
    }
    debugger_write_memory(&machine->dbg, addr, n, buf);
    console_print("[DBG] Wrote %d byte(s) @ 0x%04x\n", n, (uint16_t) addr);
}


void console_debug_disasm(zeal_t* machine, int argc, char** argv)
{
    hwaddr addr = machine->cpu.pc;
    if (argc >= 2 && !debugger_resolve_logical_address(&machine->dbg, argv[1], &addr)) {
        console_set_error_code("unknown_symbol");
        console_error("[CONSOLE] Invalid address or symbol: '%s'\n", argv[1]);
        return;
    }
    int count = 8;
    if (argc >= 3) {
        char* endptr = NULL;
        const long n = strtol(argv[2], &endptr, 0);
        if (endptr == argv[2] || *endptr != '\0' || n < 1 || n > 64) {
            console_error("[CONSOLE] Invalid count: '%s'\n", argv[2]);
            return;
        }
        count = (int) n;
    }
    console_data("[");
    for (int i = 0; i < count; i++) {
        dbg_instr_t instr;
        const int size = debugger_disassemble_address(&machine->dbg, addr, &instr);
        if (size <= 0) {
            console_print("[DBG] %04x: <invalid>\n", (uint16_t) addr);
            break;
        }
        const char* sym = debugger_get_symbol(&machine->dbg, addr);
        console_data("%s{\"address\":%u,\"size\":%d,\"instruction\":", i ? "," : "", addr, size);
        console_string(instr.instruction);
        if (sym) {
            console_data(",\"symbol\":");
            console_string(sym);
        }
        console_data("}");
        if (sym != NULL) {
            console_print("[DBG] %04x: <%s>\n", (uint16_t) addr, sym);
        }
        console_print("[DBG] %04x: %s\n", (uint16_t) addr, instr.instruction);
        addr = (uint16_t)(addr + size);
    }
    console_data("]");
}


void console_debug_mmu(zeal_t* machine, int argc, char** argv)
{
    (void) argc;
    (void) argv;
    dbg_mmu_t mmu;
    if (!debugger_custom(&machine->dbg, ZEAL_DBG_OP_GET_MMU, &mmu)) {
        console_error("[CONSOLE] Failed to get MMU info\n");
        return;
    }
    console_data("[");
    for (int i = 0; i < ZEAL_DBG_MMU_PAGES; i++) {
        const dbg_mmu_entry_t* e = &mmu.entries[i];
        console_data("%s{\"virtual\":%u,\"physical\":%u,\"device\":", i ? "," : "", e->virt_addr, e->phys_addr);
        console_string(e->device ? e->device : "?");
        console_data("}");
        console_print("[DBG] %04x -> %06x (%s)\n", e->virt_addr, (unsigned int) e->phys_addr,
                   e->device != NULL ? e->device : "?");
    }
    console_data("]");
}

void console_debug_watch(zeal_t* machine, int argc, char** argv)
{
    (void)argc;
    hwaddr addr;
    if (!debugger_resolve_logical_address(&machine->dbg, argv[1], &addr)) {
        console_set_error_code("unknown_symbol");
        console_error("Invalid watch address: %s\n", argv[1]);
        return;
    }
    if (!strcmp(argv[0], "wc")) {
        if (!debugger_remove_watchpoint(&machine->dbg, addr)) {
            console_error("No watchpoint at 0x%04x\n", addr);
        }
        return;
    }
    watchpoint_t wp = {.addr = addr, .end = addr};
    if (!strcmp(argv[2], "r")) {
        wp.type = WATCHPOINT_READ;
    } else if (!strcmp(argv[2], "w")) {
        wp.type = WATCHPOINT_WRITE;
    } else if (!strcmp(argv[2], "rw")) {
        wp.type = WATCHPOINT_READ | WATCHPOINT_WRITE;
    } else {
        console_error("Expected watch access r, w, or rw\n");
        return;
    }
    if (!debugger_add_watchpoint(&machine->dbg, wp)) {
        console_error("Cannot set watchpoint at 0x%04x\n", addr);
    }
}

void console_debug_trace(zeal_t* machine, int argc, char** argv)
{
    if (!zeal_trace_capacity()) {
        console_error("Trace recording unavailable in this build\n");
        return;
    }
    if (argc == 2 && (!strcmp(argv[1], "on") || !strcmp(argv[1], "off"))) {
        zeal_trace_set_enabled(machine, !strcmp(argv[1], "on"));
        return;
    }
    uint64_t count = 16;
    if (argc == 2 && (!frontend_parse_number(argv[1], UINT32_MAX, &count) || !count)) {
        console_error("Usage: trace [on|off|positive-count]\n");
        return;
    }
    unsigned available = zeal_trace_count(machine);
    unsigned n = count < available ? (unsigned)count : available;
    console_data("[");
    /* Age 0 is the newest entry. Emit the last n entries oldest first. */
    for (unsigned age = n; age != 0; age--) {
        zeal_trace_entry_t e;
        zeal_trace_get(machine, age - 1, &e);
        /* The trace records interrupt acceptance, resets and gaps as
         * separate events. Only instruction entries contain opcode bytes. */
        static const char* const kinds[] = {"instruction", "nmi", "im0", "im1", "im2", "reset", "gap"};
        const char* kind = e.kind < DIM(kinds) ? kinds[e.kind] : "unknown";
        console_data("%s{\"pc\":%u,\"cycle\":%" PRIu64 ",\"page\":%u,\"kind\":\"%s\"",
                     age == n ? "" : ",", e.pc, e.cycle, e.page, kind);
        if (e.kind == ZEAL_TRACE_INSTR) {
            dbg_instr_t instr;
            int size = zeal_debugger_disassemble_bytes(&machine->dbg, (uint16_t)(e.pc + e.skipped_prefixes),
                                                       e.bytes, &instr);
            console_data(",\"skipped_prefixes\":%u,\"bytes\":[", e.skipped_prefixes);
            for (int i = 0; i < size && i < 4; i++) {
                console_data("%s%u", i ? "," : "", e.bytes[i]);
            }
            console_data("]");
            console_print("[DBG] %04x page=%02x cyc=%" PRIu64 " %s\n",
                          e.pc, e.page, e.cycle, size > 0 ? instr.instruction : "?");
        } else {
            console_data(",\"target\":%u", e.target);
            console_print("[DBG] %04x cyc=%" PRIu64 " %s target=%04x\n", e.pc, e.cycle, kind, e.target);
        }
        console_data("}");
    }
    console_data("]");
}

void console_debug_stack(zeal_t* machine, int argc, char** argv)
{
    (void)argc; (void)argv;
    if (!zeal_trace_capacity()) {
        console_error("Call stack unavailable in this build\n");
        return;
    }
    zeal_frame_t frames[ZEAL_CALLSTACK_DEPTH];
    int n = zeal_callstack_get(machine, frames, ZEAL_CALLSTACK_DEPTH);
    bool truncated = zeal_callstack_truncated(machine);
    console_data("{\"truncated\":%s,\"frames\":[", truncated ? "true" : "false");
    console_print("[DBG] %d recorded frames%s\n", n, truncated ? " (truncated)" : "");
    for (int i = 0; i < n; i++) {
        zeal_frame_t f = frames[i];
        console_data("%s{\"call_pc\":%u,\"target\":%u,\"return\":%u,\"sp\":%u}", i ? "," : "", f.call_pc, f.target, f.ret, f.sp);
        console_print("[DBG] %04x -> %04x return=%04x sp=%04x\n", f.call_pc, f.target, f.ret, f.sp);
    }
    console_data("]}");
}
