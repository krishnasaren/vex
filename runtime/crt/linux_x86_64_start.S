.text
.p2align 2

.globl _start
.type _start, @function

.extern vex_crt_main
.extern vex_crt_fini
.extern __libc_start_main

_start:
    xorl %ebp, %ebp

    movq %rsp, %r10
    movq %rdx, %r9

    movq (%r10), %rsi
    leaq 8(%r10), %rdx

    leaq vex_crt_main(%rip), %rdi

    /* Let the ELF loader handle executable constructors. */
    xorl %ecx, %ecx

    leaq vex_crt_fini(%rip), %r8

    andq $-16, %rsp
    subq $16, %rsp

    movq %r10, (%rsp)

    call __libc_start_main

    hlt

.size _start, .-_start

.globl _init
.hidden _init
.type _init, @function
_init:
    ret
.size _init, .-_init

.globl _fini
.hidden _fini
.type _fini, @function
_fini:
    ret
.size _fini, .-_fini

/*
 * glibc's non-PIE crt1.o provides this no-op hook.  Static libc may pull
 * dl-reloc-static-pie.o through __libc_start_main; that object must not be
 * selected for a fixed-address ET_EXEC binary.  Supplying the same hook as
 * the platform's non-PIE crt1.o keeps VEX's bundled entry point self-contained.
 */
.globl _dl_relocate_static_pie
.hidden _dl_relocate_static_pie
.type _dl_relocate_static_pie, @function
_dl_relocate_static_pie:
    ret
.size _dl_relocate_static_pie, .-_dl_relocate_static_pie

.section .note.GNU-stack,"",@progbits
