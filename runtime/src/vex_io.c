
/* VEX Runtime — Standard I/O */

#include "../include/vex_rt.h"

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>

static void io_validate_str(VexStr s)
{
    if (s.len != 0 && !s.ptr)
        vex_panic_null(__FILE__, __LINE__);
}

void vex_print(VexStr s)
{
    io_validate_str(s);
    if (s.len != 0)
        (void)fwrite(s.ptr, 1, s.len, stdout);
}

void vex_println(VexStr s)
{
    vex_print(s);
    (void)fputc('\n', stdout);
}

void vex_eprint(VexStr s)
{
    io_validate_str(s);
    if (s.len != 0)
        (void)fwrite(s.ptr, 1, s.len, stderr);
}

void vex_eprintln(VexStr s)
{
    vex_eprint(s);
    (void)fputc('\n', stderr);
}

void vex_print_i64(int64_t v)
{
    (void)printf("%lld", (long long)v);
}

void vex_print_u64(uint64_t v)
{
    (void)printf("%llu", (unsigned long long)v);
}

void vex_print_f64(double v)
{
    (void)printf("%.17g", v);
}

void vex_print_bool(bool v)
{
    (void)fputs(v ? "true" : "false", stdout);
}

void vex_print_char(uint32_t cp)
{
    char bytes[4];
    size_t n;

    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        vex_panic("invalid Unicode code point",
                  sizeof("invalid Unicode code point") - 1,
                  __FILE__, __LINE__);

    if (cp < 0x80) {
        bytes[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        bytes[0] = (char)(0xC0 | (cp >> 6));
        bytes[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        bytes[0] = (char)(0xE0 | (cp >> 12));
        bytes[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        bytes[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        bytes[0] = (char)(0xF0 | (cp >> 18));
        bytes[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        bytes[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        bytes[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    }

    (void)fwrite(bytes, 1, n, stdout);
}

void vex_flush_stdout(void)
{
    (void)fflush(stdout);
}

void vex_flush_stderr(void)
{
    (void)fflush(stderr);
}

/*
 * Returns a malloc-owned line buffer, matching the existing implementation's
 * ownership model. The caller must release a non-empty returned buffer with
 * free(). The returned VexStr length excludes the trailing newline.
 */
VexStr vex_readline(void)
{
    char *buffer = NULL;
    size_t capacity = 0;

    ssize_t length = getline(&buffer, &capacity, stdin);

    if (length < 0) {
        free(buffer);
        return (VexStr){ .ptr = "", .len = 0 };
    }

    size_t n = (size_t)length;

    if (n != 0 && buffer[n - 1] == '\n')
        --n;

    if (n != 0 && buffer[n - 1] == '\r')
        --n;

    buffer[n] = '\0';

    return (VexStr){
        .ptr = buffer,
        .len = n
    };
}

VexString vex_format(const char *fmt, ...)
{
    if (!fmt)
        vex_panic_null(__FILE__, __LINE__);

    va_list args;
    va_start(args, fmt);

    va_list measure_args;
    va_copy(measure_args, args);

    int required = vsnprintf(NULL, 0, fmt, measure_args);

    va_end(measure_args);

    if (required < 0) {
        va_end(args);
        return vex_string_new();
    }

    VexString result = vex_string_with_capacity((size_t)required);

    int written = vsnprintf(
        result.ptr,
        (size_t)required + 1,
        fmt,
        args
    );

    va_end(args);

    if (written < 0 || written != required) {
        vex_string_free(&result);
        return vex_string_new();
    }

    result.len = (size_t)written;
    return result;
}
