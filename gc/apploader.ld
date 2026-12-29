ENTRY(entry)
SECTIONS { . = 0x81200000; .all : { *(.entry) *(.text*) *(.rodata*) *(.data*) *(.sdata*) *(.sbss*) *(.bss*) *(COMMON) . = ALIGN(32); } /DISCARD/ : { *(*) } }
