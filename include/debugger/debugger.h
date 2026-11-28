/*
 * SPDX-FileCopyrightText: 2025-2026 Zeal 8-bit Computer <contact@zeal8bit.com>; David Higgins <zoul0813@me.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */


#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "debugger_types.h"
#include "debugger_impl.h"


/* Breakpoint management */

#ifdef __cplusplus
extern "C" {
#endif

bool debugger_set_temporary_breakpoint(dbg_t *dbg, hwaddr address);
bool debugger_clear_breakpoint_if_temporary(dbg_t *dbg, hwaddr address);
bool debugger_set_breakpoint(dbg_t *dbg, hwaddr address);
bool debugger_resolve_logical_address(dbg_t* dbg, const char* token, hwaddr* address);
bool debugger_set_breakpoints_str(dbg_t *dbg, const char* list);
bool debugger_clear_breakpoint(dbg_t *dbg, hwaddr address);
bool debugger_toggle_breakpoint(dbg_t *dbg, hwaddr address);
/* True if execution stops at the address (an enabled or temporary breakpoint) */
bool debugger_is_breakpoint_set(dbg_t *dbg, hwaddr address);
/* True if a user breakpoint exists at the address, enabled or disabled */
bool debugger_has_breakpoint(dbg_t *dbg, hwaddr address);
/* Enable or disable an existing user breakpoint, keeping it in the list */
bool debugger_enable_breakpoint(dbg_t *dbg, hwaddr address, bool enabled);
bool debugger_is_breakpoint_enabled(dbg_t *dbg, hwaddr address);
int debugger_get_breakpoints(dbg_t *dbg, hwaddr *bp, unsigned int size);

/* Watchpoint management (logical addresses, 0x0000-0xFFFF). A watchpoint is
 * identified by its start address. Adding one where another starts merges the
 * types, takes the new end and enables it. */
bool debugger_add_watchpoint(dbg_t *dbg, watchpoint_t wp);
/* Remove the watchpoint starting at the address */
bool debugger_remove_watchpoint(dbg_t *dbg, hwaddr address);
/* Change the type of the watchpoint starting at the address (0 removes it) */
bool debugger_set_watchpoint_type(dbg_t *dbg, hwaddr address, watchpoint_type_t type);
bool debugger_enable_watchpoint(dbg_t *dbg, hwaddr address, bool enabled);
void debugger_clear_watchpoints(dbg_t *dbg);
/* True if a watchpoint (enabled or not) covers the address */
bool debugger_is_watchpoint_set(dbg_t *dbg, hwaddr address);
/* First watchpoint (enabled or not) covering the address */
bool debugger_find_watchpoint(dbg_t *dbg, hwaddr address, watchpoint_t *wp);
/* Types of the enabled watchpoints covering the address, 0 if none */
watchpoint_type_t debugger_watchpoint_type_at(dbg_t *dbg, hwaddr address);
int debugger_get_watchpoints(dbg_t *dbg, watchpoint_t* wps, unsigned int size);
/* Report an access that hit a watchpoint; the machine pauses after the instruction */
void debugger_watchpoint_hit(dbg_t *dbg, hwaddr address, hwaddr pc, uint8_t value, watchpoint_type_t type);
/* The hit that stopped the machine, false once execution resumed */
bool debugger_get_watchpoint_hit(dbg_t *dbg, watchpoint_hit_t *hit);
void debugger_clear_watchpoint_hit(dbg_t *dbg);
/* Forget the current stop when resuming or resetting; retain hit counts. */
void debugger_clear_stop_reason(dbg_t *dbg);

/* Memory inspection */
void debugger_read_memory(dbg_t *dbg, hwaddr addr, int len, uint8_t *val);
void debugger_write_memory(dbg_t *dbg, hwaddr addr, int len, uint8_t *val);

/* Custom operations for the current target */
bool debugger_custom(dbg_t *dbg, int operation, void* arg);

/* Register access */
void debugger_get_registers(dbg_t *dbg, regs_t *regs);
void debugger_set_registers(dbg_t *dbg, regs_t *regs);

/* Execution control */
typedef void (*debugger_callback_t)(dbg_t *dbg);
void debugger_step(dbg_t *dbg);
void debugger_step_over(dbg_t *dbg);
void debugger_continue(dbg_t *dbg);
void debugger_pause(dbg_t *dbg);
void debugger_reset(dbg_t *dbg);
void debugger_breakpoint(dbg_t *dbg);
bool debugger_is_paused(dbg_t *dbg);

/* Event handling */
debug_event_t debugger_check_event(dbg_t *dbg);
void debugger_handle_event(dbg_t *dbg, debug_event_t event);

/* Symbol management */
const char* debugger_get_symbol(dbg_t *dbg, hwaddr address);
bool debugger_find_symbol(dbg_t *dbg, const char *symbol_name, hwaddr *address);
/* Remove every loaded symbol (e.g. before loading another map file) */
void debugger_clear_symbols(dbg_t *dbg);

/* Disassembly */
// int debugger_disassemble(dbg_t *dbg, hwaddr address, char *buffer, int size);
int debugger_disassemble_address(dbg_t *dbg, hwaddr address, dbg_instr_t* instr);

/* Debugger initialization */
void debugger_init(dbg_t *dbg);
void debugger_deinit(dbg_t *dbg);


#ifdef __cplusplus
} /* extern "C" */
#endif
