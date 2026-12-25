/* VEX Runtime — string operations and list helpers used by compiler-known methods.
 *
 * Everything returning a `str` returns a freshly allocated, reference-counted string
 * (see vex_strrc.c); everything returning a list fills a caller-provided VexVec.
 */

#include "../include/vex_rt.h"

#include <string.h>
#include <stdlib.h>
#include <stdint.h>

static bool is_space(unsigned char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

int64_t vex_str_index_of(VexStr hay, VexStr needle)
{
    if (needle.len == 0) return 0;
    if (needle.len > hay.len) return -1;
    for (size_t i = 0; i + needle.len <= hay.len; ++i)
        if (memcmp(hay.ptr + i, needle.ptr, needle.len) == 0) return (int64_t)i;
    return -1;
}

VexStr vex_str_trim(VexStr s)
{
    size_t a = 0, b = s.len;
    while (a < b && is_space((unsigned char)s.ptr[a])) ++a;
    while (b > a && is_space((unsigned char)s.ptr[b - 1])) --b;
    return vex_str_own((VexStr){ s.ptr + a, b - a });
}

VexStr vex_str_trim_start(VexStr s)
{
    size_t a = 0;
    while (a < s.len && is_space((unsigned char)s.ptr[a])) ++a;
    return vex_str_own((VexStr){ s.ptr + a, s.len - a });
}

VexStr vex_str_trim_end(VexStr s)
{
    size_t b = s.len;
    while (b > 0 && is_space((unsigned char)s.ptr[b - 1])) --b;
    return vex_str_own((VexStr){ s.ptr, b });
}

VexStr vex_str_upper(VexStr s)
{
    VexStr r = vex_str_own(s);
    char* d = (char*)(uintptr_t)r.ptr;
    for (size_t i = 0; i < r.len; ++i)
        if (d[i] >= 'a' && d[i] <= 'z') d[i] = (char)(d[i] - 32);
    return r;
}

VexStr vex_str_lower(VexStr s)
{
    VexStr r = vex_str_own(s);
    char* d = (char*)(uintptr_t)r.ptr;
    for (size_t i = 0; i < r.len; ++i)
        if (d[i] >= 'A' && d[i] <= 'Z') d[i] = (char)(d[i] + 32);
    return r;
}

VexStr vex_str_repeat(VexStr s, uint64_t n)
{
    if (s.len == 0 || n == 0) return (VexStr){ "", 0 };
    size_t total = s.len * (size_t)n;
    VexStr acc = (VexStr){ "", 0 };
    /* build once: concat_n over n copies keeps the allocation count at one */
    VexStr* parts = (VexStr*)vex_alloc(sizeof(VexStr) * (size_t)n, 8);
    for (uint64_t i = 0; i < n; ++i) parts[i] = s;
    acc = vex_str_concat_n(parts, (size_t)n);
    vex_free(parts, sizeof(VexStr) * (size_t)n, 8);
    (void)total;
    return acc;
}

VexStr vex_str_replace(VexStr s, VexStr from, VexStr to)
{
    if (from.len == 0) return vex_str_own(s);
    size_t count = 0;
    for (size_t i = 0; i + from.len <= s.len;) {
        if (memcmp(s.ptr + i, from.ptr, from.len) == 0) { ++count; i += from.len; } else ++i;
    }
    if (count == 0) return vex_str_own(s);
    VexStr* parts = (VexStr*)vex_alloc(sizeof(VexStr) * (2 * count + 1), 8);
    size_t n = 0, last = 0;
    for (size_t i = 0; i + from.len <= s.len;) {
        if (memcmp(s.ptr + i, from.ptr, from.len) == 0) {
            parts[n++] = (VexStr){ s.ptr + last, i - last };
            parts[n++] = to;
            i += from.len;
            last = i;
        } else ++i;
    }
    parts[n++] = (VexStr){ s.ptr + last, s.len - last };
    VexStr r = vex_str_concat_n(parts, n);
    vex_free(parts, sizeof(VexStr) * (2 * count + 1), 8);
    return r;
}

uint64_t vex_str_char_count(VexStr s)
{
    uint64_t n = 0;
    for (size_t i = 0; i < s.len; ++i)
        if (((unsigned char)s.ptr[i] & 0xC0) != 0x80) ++n;
    return n;
}

/* Splits `s` on `sep` into a list of owned strings. An empty separator splits into characters. */
void vex_str_split(VexVec* out, VexStr s, VexStr sep)
{
    *out = vex_vec_new(sizeof(VexStr));
    if (sep.len == 0) {
        for (size_t i = 0; i < s.len;) {
            size_t n = 1;
            while (i + n < s.len && ((unsigned char)s.ptr[i + n] & 0xC0) == 0x80) ++n;
            VexStr piece = vex_str_own((VexStr){ s.ptr + i, n });
            vex_vec_push(out, &piece);
            i += n;
        }
        return;
    }
    size_t last = 0;
    for (size_t i = 0; i + sep.len <= s.len;) {
        if (memcmp(s.ptr + i, sep.ptr, sep.len) == 0) {
            VexStr piece = vex_str_own((VexStr){ s.ptr + last, i - last });
            vex_vec_push(out, &piece);
            i += sep.len;
            last = i;
        } else ++i;
    }
    VexStr piece = vex_str_own((VexStr){ s.ptr + last, s.len - last });
    vex_vec_push(out, &piece);
}

/* ── lists ────────────────────────────────────────────────────────────────────── */

void vex_list_reserve(VexVec* v, size_t additional)
{
    if (v->len + additional <= v->cap) return;
    size_t want = v->len + additional;
    size_t cap = v->cap ? v->cap : 4;
    while (cap < want) cap *= 2;
    v->ptr = vex_realloc(v->ptr, v->cap * v->elem_size, cap * v->elem_size, 16);
    v->cap = cap;
}

/* ── parsing: strict, no surrounding whitespace ───────────────────────────────── */

bool vex_parse_i64(VexStr s, int64_t* out)
{
    if (s.len == 0) return false;
    size_t i = 0;
    bool neg = false;
    if (s.ptr[0] == '-' || s.ptr[0] == '+') { neg = s.ptr[0] == '-'; i = 1; }
    if (i >= s.len) return false;
    uint64_t v = 0;
    for (; i < s.len; ++i) {
        unsigned d = (unsigned)(s.ptr[i] - '0');
        if (d > 9) return false;
        if (v > (UINT64_MAX - d) / 10) return false;
        v = v * 10 + d;
    }
    if (neg) { if (v > (uint64_t)INT64_MAX + 1) return false; *out = (int64_t)(0 - v); }
    else     { if (v > (uint64_t)INT64_MAX) return false; *out = (int64_t)v; }
    return true;
}

bool vex_parse_u64(VexStr s, uint64_t* out)
{
    if (s.len == 0) return false;
    size_t i = s.ptr[0] == '+' ? 1 : 0;
    if (i >= s.len) return false;
    uint64_t v = 0;
    for (; i < s.len; ++i) {
        unsigned d = (unsigned)(s.ptr[i] - '0');
        if (d > 9) return false;
        if (v > (UINT64_MAX - d) / 10) return false;
        v = v * 10 + d;
    }
    *out = v;
    return true;
}

bool vex_parse_f64(VexStr s, double* out)
{
    if (s.len == 0 || s.len > 63) return false;
    char buf[64];
    memcpy(buf, s.ptr, s.len);
    buf[s.len] = '\0';
    char* end = NULL;
    double v = strtod(buf, &end);
    if (end != buf + s.len) return false;
    *out = v;
    return true;
}
