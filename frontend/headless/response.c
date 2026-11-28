/* SPDX-License-Identifier: Apache-2.0 */
#include <stdarg.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include "frontend/headless/console.h"
#include "utils/config.h"

/* One synchronous request at a time. Keep the original stdout exclusively
 * for replies; even libraries and guest UART writes now go to stderr. */
static FILE* protocol;
static unsigned sequence, line_number;
static const char* error_code;
static bool failed, has_data;
static char* message;
static size_t used, capacity;

bool console_open_protocol(void)
{
    fflush(stdout);
    int fd = dup(fileno(stdout));
    if (fd < 0) return false;
    protocol = fdopen(fd, "w");
    if (!protocol) {
        close(fd);
        return false;
    }
    return dup2(fileno(stderr), fileno(stdout)) >= 0;
}

bool console_json(void) { return protocol != NULL; }

void console_begin(unsigned line)
{
    line_number = line;
    error_code = "command_error";
    failed = has_data = false;
    used = 0;
    if (protocol) fprintf(protocol, "{\"seq\":%u,\"line\":%u,\"data\":", ++sequence, line);
}

void console_data(const char* format, ...)
{
    if (!protocol) return;
    has_data = true;
    va_list args;
    va_start(args, format);
    vfprintf(protocol, format, args);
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
        if (c == '"' || c == '\\') fputc('\\', out);
        if (c < 32 || c >= 128) fprintf(out, "\\u%04x", c);
        else fputc(c, out);
    }
    fputc('"', out);
}

void console_string(const char* value)
{
    if (protocol) json_string(protocol, value, strlen(value));
}

static void append(const char* format, va_list args)
{
    va_list copy;
    va_copy(copy, args);
    int length = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    if (length < 0) { failed = true; return; }
    size_t need = used + (size_t)length + 1;
    if (need > capacity) {
        char* buf = realloc(message, 2 * need);
        if (!buf) { failed = true; return; }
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
    if (!protocol) vprintf(format, args);
    else if (!has_data) append(format, args);
    va_end(args);
}

void console_error(const char* format, ...)
{
    failed = true;
    va_list args;
    va_start(args, format);
    if (protocol) append(format, args);
    else {
        if (config.arguments.strict) fprintf(stderr, "line %u: ", line_number);
        vfprintf(stderr, format, args);
    }
    va_end(args);
}

bool console_end(void)
{
    if (protocol) {
        if (!has_data) fputs("null", protocol);
        fprintf(protocol, ",\"ok\":%s", failed ? "false" : "true");
        if (failed) fprintf(protocol, ",\"code\":\"%s\"", error_code);
        if (used) {
            fputs(failed ? ",\"error\":" : ",\"text\":", protocol);
            json_string(protocol, message, used);
        }
        fputs("}\n", protocol);
        if (fflush(protocol) || ferror(protocol)) return false;
    } else fflush(stdout);
    return !failed;
}
