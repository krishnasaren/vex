/* VEX CRT main wrapper.
 *
 * linux_x86_64_start.S enters this function through __libc_start_main. libc
 * has already performed process-level initialization at this point; this
 * bridge owns only VEX initialization, the language entry point, and VEX
 * teardown. Keeping those responsibilities separate makes the ABI boundary
 * explicit and prevents the runtime from depending on compiler-generated
 * startup code.
 */
#include "../include/vex_rt.h"
#if defined(__GNUC__) || defined(__clang__)
#  define VEX_CRT_HIDDEN   __attribute__((visibility("hidden")))
#  define VEX_CRT_NOINLINE __attribute__((noinline))
#  define VEX_CRT_WEAK    __attribute__((weak))
#else
#  define VEX_CRT_HIDDEN
#  define VEX_CRT_NOINLINE
#  define VEX_CRT_WEAK
#endif

/* VEX currently emits a C-ABI `int main(void)` entry for programs. */
extern int main(void);
/* Runtime entry points are optional when a program uses --no-runtime. */
extern void vex_rt_init(int argc, char** argv) VEX_CRT_WEAK;
extern void vex_rt_fini(void) VEX_CRT_WEAK;

typedef void (*vex_crt_callback)(void);

/* ELF linkers provide these bounds when init/fini arrays are present. Weak
   declarations keep the CRT valid for programs that contain no constructors
   or destructors. */
extern vex_crt_callback __init_array_start[] VEX_CRT_WEAK;
extern vex_crt_callback __init_array_end[] VEX_CRT_WEAK;
extern vex_crt_callback __fini_array_start[] VEX_CRT_WEAK;
extern vex_crt_callback __fini_array_end[] VEX_CRT_WEAK;

_Static_assert(sizeof(int) == 4, "VEX CRT requires a 32-bit C int");

static void vex_crt_run_init_array(void) {
    if (!__init_array_start || !__init_array_end) return;
    for (vex_crt_callback* fn = __init_array_start;
         fn < __init_array_end; ++fn) {
        if (*fn) (*fn)();
    }
}

static void vex_crt_run_fini_array(void) {
    if (!__fini_array_start || !__fini_array_end) return;
    for (vex_crt_callback* fn = __fini_array_end;
         fn != __fini_array_start;) {
        --fn;
        if (*fn) (*fn)();
    }
}

/* Passed as __libc_start_main's init callback. */
VEX_CRT_HIDDEN VEX_CRT_NOINLINE
void vex_crt_init(void) {
    vex_crt_run_init_array();
}

/* Passed as __libc_start_main's fini callback. libc invokes this for both a
   normal return from main and an exit() path. Destructors run before the VEX
   runtime is finalized so they may still use VEX runtime services. */
VEX_CRT_HIDDEN VEX_CRT_NOINLINE
void vex_crt_fini(void) {
    vex_crt_run_fini_array();
    if (vex_rt_fini) vex_rt_fini();
}

VEX_CRT_HIDDEN VEX_CRT_NOINLINE
int vex_crt_main(int argc, char** argv, char** envp) {
    /* These conditions cannot occur through a conforming Linux process entry,
       but fail closed instead of passing invalid state into the runtime if a
       custom loader or test harness calls the wrapper directly. */
    if (argc < 0 || argv == NULL) return 127;

    (void)envp;
    if (vex_rt_init) vex_rt_init(argc, argv);
    /* __libc_start_main invokes vex_crt_fini after this returns, including
       when user code calls exit(). */
    return main();
}
