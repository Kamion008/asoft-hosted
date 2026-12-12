/* The stub as a flat blob linked at 0: position independent, entry at offset 0. */
ENTRY(xs_entry)
SECTIONS {
  . = 0;
  __xs_start = .;
  .text.entry : { *(.text.entry) }
  ASSERT(SIZEOF(.text.entry) <= 0x100, "the stub entry must not reach the GPU gate")
  . = 0x100;
  .text.gpu : { *(.text.gpu) }
  ASSERT(SIZEOF(.text.gpu) <= 0x800, "the GPU gate must stay inside the seccomp filter's range")
  .text : { *(.text .text.*) *(.rodata .rodata.*) }
  __xs_end = .;
  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.ARM.*) *(.gnu*) *(.data .data.* .bss .bss.* COMMON) }
}
