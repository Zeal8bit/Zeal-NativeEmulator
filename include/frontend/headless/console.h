/*
 * SPDX-FileCopyrightText: 2026 Zeal 8-bit Computer <contact@zeal8bit.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "hw/zeal.h"

/* Command handler signature used by the console dispatch table. argv[0] is
 * always the command name. */
typedef void (*console_cmd_fn)(zeal_t* machine, int argc, char** argv);

int console_run(zeal_t* machine);
bool console_open_protocol(void);
void console_print(const char* format, ...);
void console_set_error_code(const char* code);
void console_string(const char* value);
void console_error(const char* format, ...);
/* Optional typed JSON value; fragments must consist only of trusted JSON. */
void console_data(const char* format, ...);
void console_begin(unsigned line, const char* command);
void console_stop_reason(const char* reason);
void console_mismatch(unsigned address, unsigned expected, unsigned actual);
void console_failure_report(zeal_t* machine);
bool console_end(void);
bool console_json(void);
