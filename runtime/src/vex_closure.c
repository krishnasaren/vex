/* VEX Runtime — closure environments.
 *
 * A closure value is { code, env }.  `env` is NULL for closures that capture nothing, otherwise it
 * points just past this header:  Closures that borrow their captures keep the environment on the
 * creator's stack with an immortal count; `copy` / `move` closures heap-allocate it and share it
 * by reference counting.
 */

#include "../include/vex_rt.h"

#include <stdatomic.h>

typedef struct {
    _Atomic uint64_t rc;
    void           (*drop)(void* env);   /* drops the captures and frees the block */
} VexEnvHdr;

#define VEX_ENV_IMMORTAL UINT64_MAX

void vex_closure_retain(void* env)
{
    if (!env) return;
    VexEnvHdr* h = (VexEnvHdr*)env;
    if (atomic_load_explicit(&h->rc, memory_order_relaxed) == VEX_ENV_IMMORTAL) return;
    atomic_fetch_add_explicit(&h->rc, 1, memory_order_relaxed);
}

void vex_closure_release(void* env)
{
    if (!env) return;
    VexEnvHdr* h = (VexEnvHdr*)env;
    if (atomic_load_explicit(&h->rc, memory_order_relaxed) == VEX_ENV_IMMORTAL) return;
    if (atomic_fetch_sub_explicit(&h->rc, 1, memory_order_acq_rel) == 1 && h->drop)
        h->drop(env);
}
