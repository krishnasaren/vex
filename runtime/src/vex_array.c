
/* VEX Runtime — Dynamic array */

#include "../include/vex_rt.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define VEX_VEC_ALIGNMENT 8u
#define VEX_VEC_INITIAL_CAPACITY 8u

static size_t vec_checked_mul(size_t a, size_t b)
{
    if (a != 0 && b > SIZE_MAX / a)
        vex_panic_overflow(__FILE__, __LINE__);
    return a * b;
}

static size_t vec_checked_add(size_t a, size_t b)
{
    if (b > SIZE_MAX - a)
        vex_panic_overflow(__FILE__, __LINE__);
    return a + b;
}

static void vec_validate(const VexVec *v)
{
    if (!v)
        vex_panic_null(__FILE__, __LINE__);

    if (v->elem_size == 0)
        vex_panic("zero-sized vector element",
                  sizeof("zero-sized vector element") - 1,
                  __FILE__, __LINE__);

    if (v->len > v->cap || (v->cap != 0 && !v->ptr))
        vex_panic("corrupt vector state",
                  sizeof("corrupt vector state") - 1,
                  __FILE__, __LINE__);
}

VexVec vex_vec_new(size_t elem_size)
{
    if (elem_size == 0)
        vex_panic("zero-sized vector element",
                  sizeof("zero-sized vector element") - 1,
                  __FILE__, __LINE__);

    return (VexVec){
        .ptr = NULL,
        .len = 0,
        .cap = 0,
        .elem_size = elem_size
    };
}

VexVec vex_vec_with_capacity(size_t elem_size, size_t cap)
{
    VexVec v = vex_vec_new(elem_size);

    if (cap == 0)
        return v;

    size_t bytes = vec_checked_mul(elem_size, cap);

    v.ptr = vex_alloc(bytes, VEX_VEC_ALIGNMENT);
    v.cap = cap;
    return v;
}

static void vec_grow(VexVec *v, size_t min_cap)
{
    vec_validate(v);

    if (min_cap <= v->cap)
        return;

    size_t new_cap = v->cap ? v->cap : VEX_VEC_INITIAL_CAPACITY;

    while (new_cap < min_cap) {
        if (new_cap > SIZE_MAX / 2) {
            new_cap = min_cap;
            break;
        }
        new_cap *= 2;
    }

    size_t old_bytes = vec_checked_mul(v->cap, v->elem_size);
    size_t new_bytes = vec_checked_mul(new_cap, v->elem_size);

    v->ptr = vex_realloc(
        v->ptr, old_bytes, new_bytes, VEX_VEC_ALIGNMENT
    );
    v->cap = new_cap;
}

void vex_vec_push(VexVec *v, const void *elem)
{
    vec_validate(v);

    if (!elem)
        vex_panic_null(__FILE__, __LINE__);

    size_t new_len = vec_checked_add(v->len, 1);

    /* Stage the input so it remains valid if it aliases vector storage. */
    void *temporary = vex_alloc(v->elem_size, VEX_VEC_ALIGNMENT);
    memcpy(temporary, elem, v->elem_size);

    vec_grow(v, new_len);

    memcpy((char *)v->ptr + v->len * v->elem_size,
           temporary, v->elem_size);

    v->len = new_len;
    vex_free(temporary, v->elem_size, VEX_VEC_ALIGNMENT);
}

void *vex_vec_get(const VexVec *v, size_t idx)
{
    vec_validate(v);

    if (idx >= v->len)
        vex_panic_oob(idx, v->len, __FILE__, __LINE__);

    return (char *)v->ptr + idx * v->elem_size;
}

void vex_vec_set(VexVec *v, size_t idx, const void *elem)
{
    vec_validate(v);

    if (idx >= v->len)
        vex_panic_oob(idx, v->len, __FILE__, __LINE__);

    if (!elem)
        vex_panic_null(__FILE__, __LINE__);

    memmove((char *)v->ptr + idx * v->elem_size,
            elem, v->elem_size);
}

void vex_vec_pop(VexVec *v, void *out)
{
    vec_validate(v);

    if (v->len == 0)
        vex_panic("pop on empty vec",
                  sizeof("pop on empty vec") - 1,
                  __FILE__, __LINE__);

    --v->len;

    if (out)
        memcpy(out,
               (char *)v->ptr + v->len * v->elem_size,
               v->elem_size);
}

void vex_vec_insert(VexVec *v, size_t idx, const void *elem)
{
    vec_validate(v);

    if (!elem)
        vex_panic_null(__FILE__, __LINE__);

    if (idx > v->len)
        idx = v->len;

    size_t new_len = vec_checked_add(v->len, 1);

    void *temporary = vex_alloc(v->elem_size, VEX_VEC_ALIGNMENT);
    memcpy(temporary, elem, v->elem_size);

    vec_grow(v, new_len);

    char *base = (char *)v->ptr;
    size_t offset = vec_checked_mul(idx, v->elem_size);
    size_t tail_bytes = vec_checked_mul(
        v->len - idx, v->elem_size
    );

    memmove(base + offset + v->elem_size,
            base + offset, tail_bytes);

    memcpy(base + offset, temporary, v->elem_size);

    v->len = new_len;
    vex_free(temporary, v->elem_size, VEX_VEC_ALIGNMENT);
}

void vex_vec_remove(VexVec *v, size_t idx)
{
    vec_validate(v);

    if (idx >= v->len)
        vex_panic_oob(idx, v->len, __FILE__, __LINE__);

    char *base = (char *)v->ptr;
    size_t offset = vec_checked_mul(idx, v->elem_size);
    size_t tail_bytes = vec_checked_mul(
        v->len - idx - 1, v->elem_size
    );

    if (tail_bytes != 0)
        memmove(base + offset,
                base + offset + v->elem_size,
                tail_bytes);

    --v->len;
}

void vex_vec_clear(VexVec *v)
{
    vec_validate(v);
    v->len = 0;
}

void vex_vec_free(VexVec *v)
{
    if (!v)
        return;

    size_t bytes = 0;

    if (v->elem_size != 0 && v->cap != 0) {
        bytes = vec_checked_mul(v->cap, v->elem_size);
    }

    vex_free(v->ptr, bytes, VEX_VEC_ALIGNMENT);

    v->ptr = NULL;
    v->len = 0;
    v->cap = 0;
    v->elem_size = 0;
}

VexVec vex_vec_clone(const VexVec *v)
{
    vec_validate(v);

    VexVec result = vex_vec_with_capacity(v->elem_size, v->len);

    if (v->len != 0) {
        size_t bytes = vec_checked_mul(v->len, v->elem_size);
        memcpy(result.ptr, v->ptr, bytes);
    }

    result.len = v->len;
    return result;
}
