/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The layout of a 32-bit ARM program before tools/elf2efi.py makes an EFI image of it:
 * linked at 0 as a static PIE, the first page left for the PE headers, each part on its
 * own pages. */
ENTRY(efi_main)

PHDRS
{
    text PT_LOAD FLAGS(5);
    rodata PT_LOAD FLAGS(4);
    data PT_LOAD FLAGS(6);
    dynamic PT_DYNAMIC FLAGS(6);
}

SECTIONS
{
    . = 0x1000;
    .text : { *(.text .text.*) } :text
    . = ALIGN(0x1000);
    .rodata : { *(.rodata .rodata.*) } :rodata
    /* panic=abort: nothing unwinds. */
    /DISCARD/ : { *(.ARM.exidx* .ARM.extab*) }
    . = ALIGN(0x1000);
    .rel.dyn : { *(.rel.*) } :data
    .dynamic : { *(.dynamic) } :data :dynamic
    .data : { *(.data.rel.ro .data.rel.ro.* .got .got.plt .data .data.*) } :data
    .bss : { *(.bss .bss.* COMMON) } :data
}
