/* nx_pack_start.s -- the packed NRO: the pack itself, and what is not C (nx_pack_main.c). */

/* hbloader sends the faults of the process to this NRO's first instruction, and crt0 here: on to the program's first
 * instruction, whose crt0 sees a fault in x0 and x1 as this one did. x2 is free, the kernel keeps x0..x8. */
    .section .text.unlikely.nx_exception_entry, "ax", %progbits
    .global __libnx_exception_entry
    .type   __libnx_exception_entry, %function
    .align  2
__libnx_exception_entry:
    adrp    x2, nx_pack_program
    ldr     x2, [x2, :lo12:nx_pack_program]
    cbz     x2, 1f
    br      x2
1:  mov     w0, #0xf801                 /* a fault of the loader's own: the kernel ends the process */
    svc     0x28
    b       .
    .size   __libnx_exception_entry, . - __libnx_exception_entry

/* nx_pack_go(ctx, program): the program, as hbloader starts one: x0 the list, x1 = -1, and nx_pack_exit to return to. */
    .section .text.nx_pack_go, "ax", %progbits
    .global nx_pack_go
    .type   nx_pack_go, %function
    .align  2
nx_pack_go:
    mov     x9, x1
    mov     x1, #-1
    adrp    x30, nx_pack_exit
    add     x30, x30, :lo12:nx_pack_exit
    mov     x29, xzr
    br      x9
    .size   nx_pack_go, . - nx_pack_go

    .section .rodata.nx_pack_data, "a", %progbits
    .global nx_pack_data
    .align  6
nx_pack_data:
    .incbin "nx_pack.bin"
nx_pack_data_end:
    .size   nx_pack_data, . - nx_pack_data
