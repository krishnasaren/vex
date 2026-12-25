
/*
 * VEX Runtime — Aligned Memory Allocator
 *
 * Public ABI is defined by runtime/include/vex_rt.h.
 *
 * Guarantees:
 *   - Requested alignment is respected.
 *   - Reallocation preserves the requested alignment.
 *   - Reallocation copies no more than min(old_size, new_size).
 *   - Zero-size allocation returns NULL.
 *   - Allocation failures terminate through VEX panic handling.
 */

#include "../include/vex_rt.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <stdio.h>
#include <unistd.h>

#if defined(_WIN32)
    #include <malloc.h>
#elif defined(__unix__) || defined(__APPLE__)
    #include <errno.h>
#else
    #error "VEX allocator: unsupported platform"
#endif

/* ── allocation accounting ────────────────────────────────────────────────────
 * Every allocation is counted.  With VEX_LEAK_CHECK=1 in the environment, the process
 * reports (and exits with status 99) if allocations are still live at exit; the test suite
 * uses this to prove programs free everything they allocate. */
static _Atomic long long vex_live_allocs;
static atomic_flag       vex_leak_hook = ATOMIC_FLAG_INIT;

static void vex_leak_report(void)
{
    long long n = atomic_load(&vex_live_allocs);
    fflush(NULL);
    if (n != 0) {
        fprintf(stderr, "vex: leak check: %lld allocation(s) still live at exit\n", n);
        _exit(99);
    }
}

static void vex_account_alloc(void)
{
    atomic_fetch_add_explicit(&vex_live_allocs, 1, memory_order_relaxed);
    if (!atomic_flag_test_and_set(&vex_leak_hook) && getenv("VEX_LEAK_CHECK"))
        atexit(vex_leak_report);
}

static size_t vex_normalize_alignment(size_t alignment)
{
    if (alignment == 0)
        alignment = sizeof(void*);

    if (alignment < sizeof(void*))
        alignment = sizeof(void*);

    /* Alignment must be a power of two. */
    if ((alignment & (alignment - 1)) != 0)
        vex_panic(
            "invalid allocation alignment",
            sizeof("invalid allocation alignment") - 1,
            __FILE__,
            __LINE__
        );

    return alignment;
}

static void* vex_platform_alloc(size_t size, size_t alignment)
{
    void* ptr = NULL;

#if defined(_WIN32)

    ptr = _aligned_malloc(size, alignment);

    if (!ptr)
        vex_panic(
            "out of memory",
            sizeof("out of memory") - 1,
            __FILE__,
            __LINE__
        );

#elif defined(__unix__) || defined(__APPLE__)

    int result = posix_memalign(&ptr, alignment, size);

    if (result != 0 || !ptr)
        vex_panic(
            "out of memory",
            sizeof("out of memory") - 1,
            __FILE__,
            __LINE__
        );

#endif

    vex_account_alloc();
    return ptr;
}

static void vex_platform_free(void* ptr)
{
    if (!ptr)
        return;
    atomic_fetch_sub_explicit(&vex_live_allocs, 1, memory_order_relaxed);

#if defined(_WIN32)
    _aligned_free(ptr);
#else
    free(ptr);
#endif
}

/* Allocate aligned memory. */
void* vex_alloc(size_t size, size_t align)
{
    if (size == 0)
        return NULL;

    align = vex_normalize_alignment(align);

    return vex_platform_alloc(size, align);
}

/* Allocate and zero-initialize aligned memory. */
void* vex_alloc_zeroed(size_t size, size_t align)
{
    if (size == 0)
        return NULL;

    void* ptr = vex_alloc(size, align);

    memset(ptr, 0, size);

    return ptr;
}

/*
 * Reallocate while preserving alignment.
 *
 * We deliberately do not use the system realloc():
 * ordinary realloc() does not guarantee preservation of
 * an extended alignment requirement.
 */
void* vex_realloc(
    void* ptr,
    size_t old_size,
    size_t new_size,
    size_t align
)
{
    if (!ptr)
        return vex_alloc(new_size, align);

    if (new_size == 0) {
        vex_free(ptr, old_size, align);
        return NULL;
    }

    align = vex_normalize_alignment(align);

    void* new_ptr = vex_platform_alloc(new_size, align);

    if (old_size != 0) {
        size_t copy_size =
            old_size < new_size ? old_size : new_size;

        memcpy(new_ptr, ptr, copy_size);
    }

    vex_platform_free(ptr);

    return new_ptr;
}

/* Free memory allocated by the VEX allocator. */
void vex_free(void* ptr, size_t size, size_t align)
{
    (void)size;
    (void)align;

    vex_platform_free(ptr);
}
