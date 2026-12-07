
/* VEX Runtime — UTF-8 strings */

#include "../include/vex_rt.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define VEX_STRING_ALIGNMENT 1u
#define VEX_STRING_INITIAL_CAPACITY 16u

static size_t string_checked_add(size_t a, size_t b)
{
    if (b > SIZE_MAX - a)
        vex_panic_overflow(__FILE__, __LINE__);
    return a + b;
}

static size_t string_checked_mul(size_t a, size_t b)
{
    if (a != 0 && b > SIZE_MAX / a)
        vex_panic_overflow(__FILE__, __LINE__);
    return a * b;
}

static void string_validate_slice(VexStr s)
{
    if (s.len != 0 && !s.ptr)
        vex_panic_null(__FILE__, __LINE__);
}

static void string_validate(const VexString *s)
{
    if (!s)
        vex_panic_null(__FILE__, __LINE__);

    if (s->len > s->cap || (s->cap != 0 && !s->ptr))
        vex_panic("corrupt string state",
                  sizeof("corrupt string state") - 1,
                  __FILE__, __LINE__);
}

VexStr vex_str_from_cstr(const char *s)
{
    return (VexStr){
        .ptr = s,
        .len = s ? strlen(s) : 0
    };
}

VexStr vex_str_slice(VexStr s, size_t start, size_t end)
{
    string_validate_slice(s);

    if (start > s.len)
        start = s.len;

    if (end > s.len)
        end = s.len;

    if (end < start)
        end = start;

    return (VexStr){
        .ptr = s.ptr ? s.ptr + start : "",
        .len = end - start
    };
}

bool vex_str_eq(VexStr a, VexStr b)
{
    string_validate_slice(a);
    string_validate_slice(b);

    return a.len == b.len &&
           (a.len == 0 || memcmp(a.ptr, b.ptr, a.len) == 0);
}

int vex_str_cmp(VexStr a, VexStr b)
{
    string_validate_slice(a);
    string_validate_slice(b);

    size_t n = a.len < b.len ? a.len : b.len;

    int result = n ? memcmp(a.ptr, b.ptr, n) : 0;

    if (result != 0)
        return result;

    return (a.len > b.len) - (a.len < b.len);
}

bool vex_str_contains(VexStr haystack, VexStr needle)
{
    string_validate_slice(haystack);
    string_validate_slice(needle);

    if (needle.len == 0)
        return true;

    if (needle.len > haystack.len)
        return false;

    for (size_t i = 0; i <= haystack.len - needle.len; ++i) {
        if (memcmp(haystack.ptr + i, needle.ptr, needle.len) == 0)
            return true;
    }

    return false;
}

bool vex_str_starts_with(VexStr s, VexStr prefix)
{
    string_validate_slice(s);
    string_validate_slice(prefix);

    return prefix.len <= s.len &&
           (prefix.len == 0 ||
            memcmp(s.ptr, prefix.ptr, prefix.len) == 0);
}

bool vex_str_ends_with(VexStr s, VexStr suffix)
{
    string_validate_slice(s);
    string_validate_slice(suffix);

    return suffix.len <= s.len &&
           (suffix.len == 0 ||
            memcmp(s.ptr + s.len - suffix.len,
                   suffix.ptr, suffix.len) == 0);
}

VexString vex_string_new(void)
{
    return (VexString){
        .ptr = NULL,
        .len = 0,
        .cap = 0
    };
}

VexString vex_string_with_capacity(size_t cap)
{
    size_t allocation_size = string_checked_add(cap, 1);

    char *ptr = (char *)vex_alloc(
        allocation_size, VEX_STRING_ALIGNMENT
    );

    ptr[0] = '\0';

    return (VexString){
        .ptr = ptr,
        .len = 0,
        .cap = cap
    };
}

static void string_reserve(VexString *s, size_t additional)
{
    string_validate(s);

    size_t required = string_checked_add(s->len, additional);

    if (required <= s->cap)
        return;

    size_t new_cap = s->cap ? s->cap : VEX_STRING_INITIAL_CAPACITY;

    while (new_cap < required) {
        if (new_cap > SIZE_MAX / 2) {
            new_cap = required;
            break;
        }
        new_cap *= 2;
    }

    size_t old_size = string_checked_add(s->cap, 1);
    size_t new_size = string_checked_add(new_cap, 1);

    s->ptr = (char *)vex_realloc(
        s->ptr, old_size, new_size, VEX_STRING_ALIGNMENT
    );

    s->cap = new_cap;
}

void vex_string_push(VexString *s, VexStr slice)
{
    string_validate(s);
    string_validate_slice(slice);

    if (slice.len == 0)
        return;

    /* Preserve source bytes when slice points into this string. */
    char *temporary = (char *)vex_alloc(
        slice.len, VEX_STRING_ALIGNMENT
    );

    memcpy(temporary, slice.ptr, slice.len);

    string_reserve(s, slice.len);

    memcpy(s->ptr + s->len, temporary, slice.len);

    s->len = string_checked_add(s->len, slice.len);
    s->ptr[s->len] = '\0';

    vex_free(temporary, slice.len, VEX_STRING_ALIGNMENT);
}

void vex_string_push_char(VexString *s, uint32_t cp)
{
    char buffer[4];
    size_t length;

    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        vex_panic("invalid Unicode code point",
                  sizeof("invalid Unicode code point") - 1,
                  __FILE__, __LINE__);

    if (cp < 0x80) {
        buffer[0] = (char)cp;
        length = 1;
    } else if (cp < 0x800) {
        buffer[0] = (char)(0xC0 | (cp >> 6));
        buffer[1] = (char)(0x80 | (cp & 0x3F));
        length = 2;
    } else if (cp < 0x10000) {
        buffer[0] = (char)(0xE0 | (cp >> 12));
        buffer[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buffer[2] = (char)(0x80 | (cp & 0x3F));
        length = 3;
    } else {
        buffer[0] = (char)(0xF0 | (cp >> 18));
        buffer[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        buffer[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buffer[3] = (char)(0x80 | (cp & 0x3F));
        length = 4;
    }

    vex_string_push(s, (VexStr){
        .ptr = buffer,
        .len = length
    });
}

VexStr vex_string_as_str(const VexString *s)
{
    string_validate(s);

    return (VexStr){
        .ptr = s->ptr ? s->ptr : "",
        .len = s->len
    };
}

void vex_string_free(VexString *s)
{
    if (!s)
        return;

    size_t allocation_size = s->cap == 0 ? 0 :
                             string_checked_add(s->cap, 1);

    vex_free(s->ptr, allocation_size, VEX_STRING_ALIGNMENT);

    s->ptr = NULL;
    s->len = 0;
    s->cap = 0;
}

VexString vex_string_concat(VexStr a, VexStr b)
{
    string_validate_slice(a);
    string_validate_slice(b);

    size_t capacity = string_checked_add(a.len, b.len);

    VexString result = vex_string_with_capacity(capacity);

    vex_string_push(&result, a);
    vex_string_push(&result, b);

    return result;
}

VexString vex_string_repeat(VexStr s, size_t count)
{
    string_validate_slice(s);

    size_t capacity = string_checked_mul(s.len, count);

    VexString result = vex_string_with_capacity(capacity);

    for (size_t i = 0; i < count; ++i)
        vex_string_push(&result, s);

    return result;
}
