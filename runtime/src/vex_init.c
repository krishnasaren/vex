
/* VEX Runtime — Process environment and initialization */

#include "../include/vex_rt.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#define VEX_INIT_ALIGNMENT 8u

static int vex_argc = 0;
static char **vex_argv = NULL;
static int vex_initialized = 0;
static int vex_finalized = 0;

void vex_rt_init(int argc, char **argv)
{
    if (argc < 0 || (argc > 0 && !argv))
        vex_panic("invalid process arguments",
                  sizeof("invalid process arguments") - 1,
                  __FILE__, __LINE__);

    if (vex_initialized && !vex_finalized)
        return;

    vex_argc = argc;
    vex_argv = argv;
    vex_initialized = 1;
    vex_finalized = 0;
}

void vex_rt_fini(void)
{
    if (!vex_initialized || vex_finalized)
        return;

    vex_finalized = 1;

    fflush(stdout);
    fflush(stderr);
}

VexVec vex_env_args(void)
{
    VexVec result = vex_vec_new(sizeof(VexStr));

    if (!vex_initialized || !vex_argv)
        return result;

    for (int i = 0; i < vex_argc; ++i) {
        VexStr argument = vex_str_from_cstr(vex_argv[i]);
        vex_vec_push(&result, &argument);
    }

    return result;
}

VexStr vex_env_get(VexStr key)
{
    if (key.len != 0 && !key.ptr)
        vex_panic_null(__FILE__, __LINE__);

    if (key.len == SIZE_MAX)
        vex_panic_overflow(__FILE__, __LINE__);

    char *name = (char *)vex_alloc(key.len + 1, VEX_INIT_ALIGNMENT);

    if (key.len != 0)
        memcpy(name, key.ptr, key.len);

    name[key.len] = '\0';

    /* Environment names cannot contain embedded NUL bytes. */
    if (key.len != 0 && memchr(name, '\0', key.len) != NULL) {
        vex_free(name, key.len + 1, VEX_INIT_ALIGNMENT);
        return (VexStr){ .ptr = "", .len = 0 };
    }

    const char *value = getenv(name);

    vex_free(name, key.len + 1, VEX_INIT_ALIGNMENT);

    if (!value)
        return (VexStr){ .ptr = "", .len = 0 };

    /* The returned pointer is owned by the process environment. */
    return vex_str_from_cstr(value);
}

_Noreturn void vex_process_exit(int32_t code)
{
    vex_rt_fini();
    exit((int)code);
}
