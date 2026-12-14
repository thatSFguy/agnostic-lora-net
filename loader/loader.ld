/* The loader runs from the application start address; LOADER_BASE is set on the command
   line (0x26000 for SoftDevice S140 v6, 0x27000 for v7). It ends where slot A begins. */
MEMORY
{
  FLASH (rx)  : ORIGIN = LOADER_BASE, LENGTH = 0x29000 - LOADER_BASE
  RAM   (rwx) : ORIGIN = 0x20020000, LENGTH = 0x20000
}
ENTRY(reset_handler)
SECTIONS
{
  .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) } > FLASH
  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.attributes) *(.comment) }
  .bss (NOLOAD) : { *(.bss*) *(COMMON) } > RAM
  .data : { *(.data*) } > RAM AT > FLASH
  __stack_top = ORIGIN(RAM) + LENGTH(RAM);
  ASSERT(SIZEOF(.data) == 0, "the loader has no start code: no initialised data")
}
