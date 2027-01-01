/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Minimal 4 KiB page-aligned Hexagon ELF32 shared-object linker script for
 * SM8750 fastrpc_shell_unsigned_3 QuRT dlopen (PT_LOAD R E + PT_LOAD RW + PT_DYNAMIC).
 */
PHDRS {
  text PT_LOAD FILEHDR PHDRS FLAGS(5);
  data PT_LOAD FLAGS(6);
  dynamic PT_DYNAMIC FLAGS(6);
}
SECTIONS {
  . = SIZEOF_HEADERS;
  .hash     : { *(.hash) } :text
  .dynsym   : { *(.dynsym) } :text
  .dynstr   : { *(.dynstr) } :text
  .rela.dyn : { *(.rela.dyn) } :text
  .rela.plt : { *(.rela.plt) } :text
  .text     : { *(.text .text.*) } :text
  .plt      : { *(.plt) } :text
  .rodata   : { *(.rodata .rodata.*) } :text
  . = ALIGN(0x1000);
  .dynamic  : { *(.dynamic) } :data :dynamic
  .got      : { *(.got) } :data
  .got.plt  : { *(.got.plt) } :data
  .data     : { *(.data .data.*) } :data
  .bss      : { *(.bss .bss.* COMMON) } :data
  /DISCARD/ : { *(.comment) *(.hexagon.attributes) *(.note.*) *(.eh_frame) }
}
