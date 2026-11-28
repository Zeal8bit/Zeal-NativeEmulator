/*
 * SPDX-FileCopyrightText: 2026 Zeal 8-bit Computer <contact@zeal8bit.com>; David Higgins <zoul0813@me.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A string takes a required argument, a number takes an optional argument,
 * and a flag records that the option appeared. */
typedef struct {
    char key;
    const char* name;
    const char* help;
    const char** argument;
    bool* flag;
    uint64_t* number;
    bool optional_bool; /* --flag=0 clears the flag; short form takes no value */
} frontend_cli_option_t;

bool frontend_parse_number(const char* text, uint64_t maximum, uint64_t* value);
int frontend_configure(int argc, char* argv[], const frontend_cli_option_t* options, size_t count);
