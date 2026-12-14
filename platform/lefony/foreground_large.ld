/* Extended linker script for large NumPlay games on upgraded Lefony OS:
 *  - CODE:   0x10000000..0x10200000 (2 MiB RX)
 *  - DATA:   0x10201000..0x102ef000 (952 KiB RW, ABI-compatible with stock Lefony)
 *  - ASSETS: 0x10400000..0x10a00000 (6 MiB RO+XN for .rodata / data.bin) */
ENTRY(_start)
PHDRS {
  code PT_LOAD FLAGS(5);
  data PT_LOAD FLAGS(6);
  assets PT_LOAD FLAGS(4);
}
SECTIONS {
  . = 0x10000000;
  .text : { KEEP(*(.text.entry)) *(.text*) } :code
  .preinit_array ALIGN(4) : {
    PROVIDE_HIDDEN(__preinit_array_start = .);
    KEEP(*(.preinit_array*))
    PROVIDE_HIDDEN(__preinit_array_end = .);
  } :code
  .init_array ALIGN(4) : {
    PROVIDE_HIDDEN(__init_array_start = .);
    KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*))) KEEP(*(.init_array))
    PROVIDE_HIDDEN(__init_array_end = .);
  } :code
  .fini_array ALIGN(4) : {
    PROVIDE_HIDDEN(__fini_array_start = .);
    KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*))) KEEP(*(.fini_array))
    PROVIDE_HIDDEN(__fini_array_end = .);
  } :code
  ASSERT(. <= 0x10200000, "app code exceeds 2 MiB reservation")

  . = 0x10201000;
  .data : { *(.data*) } :data
  .lefony.heap_profile ALIGN(4) : { KEEP(*(.lefony.heap_profile)) } :data
  .bss (NOLOAD) : { *(.bss*) *(COMMON) } :data
  ASSERT(. <= 0x102ef000, "app data exceeds reservation")
  PROVIDE(_heap_start = ALIGN(16));
  PROVIDE(_heap_end = ABSOLUTE(0x102ef000));

  . = 0x10400000;
  .rodata : { *(.rodata*) } :assets
  ASSERT(. <= 0x10a00000, "app assets exceed 6 MiB reservation")

  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*) }
}
