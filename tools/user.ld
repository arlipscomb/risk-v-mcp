/* Linker script for user programs and libraries (see tools/rvcfwrap.c).
 *
 * The image is linked at address 0: every address the linker computes is an
 * offset from the image base, which is what a code file records. The loader
 * puts the image at USER_BASE and adds that to each word listed in the
 * .rvcf_reloc section.
 *
 *   text segment   page 0 onward, readable + executable: code and read-only data
 *   data segment   next page boundary, readable + writable: .data then .bss
 *
 * The two segments are declared explicitly so that the ELF headers are not
 * part of either one. Never mark a segment both writable and executable; the
 * loader refuses it. A library has no data, and its (empty) data segment is
 * ignored by rvcfwrap.
 */
OUTPUT_ARCH(riscv)
ENTRY(_start)

PHDRS
{
    text PT_LOAD FLAGS(5); /* R X */
    data PT_LOAD FLAGS(6); /* R W */
}

SECTIONS
{
    . = 0;
    .text : {
        *(.text .text.*)
        *(.rodata .rodata.* .srodata .srodata.*)
    } :text

    . = ALIGN(4096);
    .data : {
        *(.data .data.* .sdata .sdata.*)
    } :data
    .bss : {
        *(.sbss .sbss.* .bss .bss.* COMMON)
    } :data

    /* Not loaded: a list of 32-bit offsets of 64-bit words in .data that hold
     * addresses (written in assembly as ".section .rvcf_reloc,"",@progbits"
     * then ".word label"). rvcfwrap copies it into the code file's relocation
     * table. */
    .rvcf_reloc 0 : { *(.rvcf_reloc) }

    /DISCARD/ : { *(.eh_frame*) *(.note*) *(.comment) }
}
