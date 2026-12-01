/* Linker script for a freestanding RV64 kernel on QEMU's virt machine.
 *
 * OpenSBI (loaded with -bios default) runs in M-mode and jumps to
 * 0x80200000 in S-mode, so the image is placed there.
 *
 * Symbols exported for the entry stub and C code:
 *   _start        entry point (must be first in .text.entry)
 *   __bss_start   start of BSS (16-byte aligned)
 *   __bss_end     end of BSS   (16-byte aligned)
 *   __stack_top   initial stack pointer (16-byte aligned)
 *   __kernel_start / __kernel_end   whole image, handy for the memory allocator
 *   __rodata_start, __data_start    page-aligned section starts; the paging
 *                                   code maps [__kernel_start, __rodata_start)
 *                                   as R+X, [__rodata_start, __data_start) as
 *                                   R, and everything from __data_start up as
 *                                   R+W
 */

OUTPUT_ARCH(riscv)
ENTRY(_start)

BASE_ADDRESS = 0x80200000;
STACK_SIZE   = 16K;

SECTIONS
{
    . = BASE_ADDRESS;
    __kernel_start = .;

    .text : ALIGN(4K) {
        *(.text.entry)          /* entry stub first */
        *(.text .text.*)
    }

    .rodata : ALIGN(4K) {
        __rodata_start = .;
        *(.rodata .rodata.*)
        *(.srodata .srodata.*)
    }

    .data : ALIGN(4K) {
        __data_start = .;
        *(.data .data.*)
        *(.sdata .sdata.*)
    }

    .bss : ALIGN(4K) {
        __bss_start = .;
        *(.bss .bss.*)
        *(.sbss .sbss.*)
        *(COMMON)
        . = ALIGN(16);
        __bss_end = .;
    }

    /* Boot stack, placed after BSS so clearing BSS never touches it. */
    .stack (NOLOAD) : ALIGN(16) {
        . += STACK_SIZE;
        __stack_top = .;
    }

    . = ALIGN(4K);
    __kernel_end = .;

    /* Not needed in a freestanding kernel with no unwinding. */
    /DISCARD/ : {
        *(.eh_frame .eh_frame_hdr)
        *(.comment)
    }
}
