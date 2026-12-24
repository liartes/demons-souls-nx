/* nx_image_start.s -- libnx's start, on the program's copy in 2 MB pages (nx_image.c). With -Wl,--wrap=__libnx_init.
 *
 * crt0 has cleared the .bss, applied the relocations and saved the stack when it calls this. If nx_image_move made a
 * copy, the call goes on in the copy, and returns to the copy's crt0; the return to hbloader goes through
 * nx_image_exit, here, which gives the copy's memory back. */

    .section .text.__wrap___libnx_init, "ax", %progbits
    .global __wrap___libnx_init
    .type   __wrap___libnx_init, %function
    .align  2
__wrap___libnx_init:
    stp     x29, x30, [sp, #-48]!
    mov     x29, sp
    stp     x0, x1, [sp, #16]
    str     x2, [sp, #32]
    bl      nx_image_move               /* x0 = how far the copy is from here, 0: no copy */
    mov     x9, x0
    ldp     x0, x1, [sp, #16]
    ldr     x2, [sp, #32]
    ldp     x29, x30, [sp], #48
    cbz     x9, 1f
    adrp    x2, nx_image_exit
    add     x2, x2, :lo12:nx_image_exit
    add     x30, x30, x9
    adrp    x10, 1f
    add     x10, x10, :lo12:1f
    add     x10, x10, x9
    br      x10
1:  b       __real___libnx_init
