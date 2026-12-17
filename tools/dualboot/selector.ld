/* 选择器链接脚本：0x1000 起，占 0xf00 字节，描述表放在 0x1f00。 */
ENTRY(selector_reset)
MEMORY { FLASH (rx) : ORIGIN = 0x1000, LENGTH = 0xf00 }
selector_stack = 0x20040000;
SECTIONS {
 .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) } > FLASH
 /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.note*) *(.comment*) }
}
