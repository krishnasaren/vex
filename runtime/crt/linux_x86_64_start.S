/* VEX-owned Linux x86-64 process entry.
 * No GCC crt1.o/crti.o/crtn.o is used. libc is resolved by the selected
 * link mode (dynamic by default; static only when explicitly requested).
 */
.text
.p2align 2
.globl _start
.type _start, @function
.extern vex_crt_main
.extern vex_crt_init
.extern vex_crt_fini
.extern __libc_start_main

_start:
    xorl %ebp, %ebp
    movq  %rsp, %r10              /* preserve the initial stack pointer */
    movq  %rdx, %r9               /* rtld_fini supplied by the loader */
    movq  (%r10), %rsi            /* argc */
    leaq  8(%r10), %rdx           /* argv */
    leaq  vex_crt_main(%rip), %rdi
    leaq  vex_crt_init(%rip), %rcx /* init: VEX/ELF constructors */
    leaq  vex_crt_fini(%rip), %r8  /* fini: destructors/VEX teardown */

    andq  $-16, %rsp
    subq  $16, %rsp
    movq  %r10, 8(%rsp)           /* stack_end, seventh argument */
    call  __libc_start_main

    hlt                            /* __libc_start_main is _Noreturn */
.size _start, .-_start

.section .note.GNU-stack,"",@progbits
