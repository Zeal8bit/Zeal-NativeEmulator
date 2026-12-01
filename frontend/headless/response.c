/*
 * SPDX-FileCopyrightText: 2026 Zeal 8-bit Computer <contact@zeal8bit.com>; David Higgins <zoul0813@me.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdarg.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include "frontend/headless/console.h"
#include "utils/config.h"
#include "frontend/headless/console_debug.h"

/* One synchronous request at a time. Keep the original stdout exclusively
 * for replies; even libraries and guest UART writes now go to stderr. */
static FILE* protocol;
static FILE* data_output;
static char input_line[4096];
static const char* last_stop = "startup";
static bool mismatch;
static unsigned mismatch_address, expected_byte, actual_byte;
static unsigned sequence, line_number;
static const char* error_code;
static bool failed, has_data;
static char* message;
static size_t used, capacity;

bool console_open_protocol(void)
{
    fflush(stdout);
    int fd = dup(fileno(stdout));
    if (fd < 0) {
        return false;
    }
    protocol = fdopen(fd, "w");
    if (!protocol) {
        close(fd);
        return false;
    }
    return dup2(fileno(stderr), fileno(stdout)) >= 0;
}

bool console_json(void)
{
    return protocol != NULL;
}

void console_stop_reason(const char* reason)
{
    last_stop = reason;
}

void console_mismatch(unsigned address, unsigned expected, unsigned actual)
{
    mismatch = true;
    mismatch_address = address;
    expected_byte = expected;
    actual_byte = actual;
}

void console_begin(unsigned line, const char* command)
{
    data_output = protocol;
    if (config.arguments.failure_report) {
        snprintf(input_line, sizeof(input_line), "%s", command);
    }
    mismatch = false;
    line_number = line;
    error_code = "command_error";
    failed = has_data = false;
    used = 0;
    if (protocol) {
        fprintf(protocol, "{\"seq\":%u,\"line\":%u,\"data\":", ++sequence, line);
    }
}

void console_data(const char* format, ...)
{
    if (!data_output) {
        return;
    }
    has_data = true;
    va_list args;
    va_start(args, format);
    vfprintf(data_output, format, args);
    va_end(args);
}

void console_set_error_code(const char* code)
{
    error_code = code;
}

static void json_string(FILE* out, const char* bytes, size_t length)
{
    fputc('"', out);
    for (size_t i = 0; i < length; i++) {
        unsigned char c = bytes[i];
        if (c == '"' || c == '\\') {
            fputc('\\', out);
        }
        if (c < 32 || c >= 128) {
            fprintf(out, "\\u%04x", c);
        } else {
            fputc(c, out);
        }
    }
    fputc('"', out);
}

void console_string(const char* value)
{
    if (data_output) {
        json_string(data_output, value, strlen(value));
    }
}

static void append(const char* format, va_list args)
{
    va_list copy;
    va_copy(copy, args);
    int length = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    if (length < 0) {
        failed = true;
        return;
    }
    size_t need = used + (size_t)length + 1;
    if (need > capacity) {
        char* buf = realloc(message, 2 * need);
        if (!buf) {
            failed = true;
            return;
        }
        message = buf;
        capacity = 2 * need;
    }
    vsnprintf(message + used, capacity - used, format, args);
    used += (size_t)length;
}

void console_print(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    if (data_output != protocol) {
        va_end(args);
        return;
    }
    if (!protocol) {
        vprintf(format, args);
    } else if (!has_data) {
        append(format, args);
    }
    va_end(args);
}

void console_error(const char* format, ...)
{
    failed = true;
    va_list args;
    va_start(args, format);
    if (protocol) {
        append(format, args);
    } else {
        if (config.arguments.strict) {
            fprintf(stderr, "line %u: ", line_number);
        }
        if (config.arguments.failure_report) {
            va_list copy;
            va_copy(copy, args);
            append(format, copy);
            va_end(copy);
        }
        vfprintf(stderr, format, args);
    }
    va_end(args);
}

bool console_end(void)
{
    if (protocol) {
        if (!has_data) {
            fputs("null", protocol);
        }
        fprintf(protocol, ",\"ok\":%s", failed ? "false" : "true");
        if (failed) {
            fprintf(protocol, ",\"code\":\"%s\"", error_code);
        }
        if (used) {
            fputs(failed ? ",\"error\":" : ",\"text\":", protocol);
            json_string(protocol, message, used);
        }
        fputs("}\n", protocol);
        if (fflush(protocol) || ferror(protocol)) {
            return false;
        }
    } else {
        fflush(stdout);
    }
    return !failed;
}

/* Use the same JSON field renderers as a live debugger request. */
void console_failure_report(zeal_t* machine)
{
    FILE* out = fopen(config.arguments.failure_report, "wb");
    if (!out) {
        perror(config.arguments.failure_report);
        return;
    }
    data_output = out;
    fprintf(out, "{\"line\":%u,\"command\":", line_number);
    console_string(input_line);
    fprintf(out, ",\"code\":\"%s\",\"stop_reason\":\"%s\",\"error\":", error_code, last_stop);
    json_string(out, message, used);
    if (mismatch) {
        fprintf(out, ",\"mismatch\":{\"address\":%u,\"expected\":%u,\"actual\":%u}",
                mismatch_address, expected_byte, actual_byte);
    }
    fputs(",\"registers\":", out);
    console_debug_regs(machine, 0, NULL);
    fputs(",\"mmu\":", out);
    console_debug_mmu(machine, 0, NULL);
    fputs(",\"stack\":", out);
    if (zeal_trace_capacity()) {
        console_debug_stack(machine, 0, NULL);
    } else {
        fputs("null", out);
    }
    fputs(",\"trace\":", out);
    if (zeal_trace_capacity()) {
        console_debug_trace(machine, 0, NULL);
    } else {
        fputs("[]", out);
    }
    fputs("}\n", out);
    data_output = protocol;
    bool error = ferror(out);
    if (fclose(out) || error) {
        fprintf(stderr, "Error writing failure report %s\n", config.arguments.failure_report);
    }
}
