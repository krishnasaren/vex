/* VEX CRT bridge.
 *
 * Linux/glibc owns ELF constructor and destructor execution.
 * This file only initializes VEX, calls the language entry point,
 * and finalizes VEX.
 */

#include "../include/vex_rt.h"

#if defined(__GNUC__) || defined(__clang__)
# define VEX_CRT_HIDDEN __attribute__((visibility("hidden")))
# define VEX_CRT_NOINLINE __attribute__((noinline))
# define VEX_CRT_WEAK __attribute__((weak))
#else
# define VEX_CRT_HIDDEN
# define VEX_CRT_NOINLINE
# define VEX_CRT_WEAK
#endif

extern int main(void);
extern void vex_rt_init(int argc, char **argv) VEX_CRT_WEAK;
extern void vex_rt_fini(void) VEX_CRT_WEAK;

_Static_assert(sizeof(int) == 4, "VEX CRT requires 32-bit int");

VEX_CRT_HIDDEN VEX_CRT_NOINLINE
int vex_crt_main(int argc, char **argv, char **envp)
{
    (void)envp;

    if (argc < 0 || argv == NULL)
        return 127;

    if (vex_rt_init)
        vex_rt_init(argc, argv);

    return main();
}

VEX_CRT_HIDDEN VEX_CRT_NOINLINE
void vex_crt_fini(void)
{
    if (vex_rt_fini)
        vex_rt_fini();
}
