/* boot.ld: lay out the second-stage loader at 0x8000, flat. */
OUTPUT_FORMAT("elf32-i386")
ENTRY(_start)
SECTIONS
{
    . = 0x8000;
    .text : { *(.text) }
    .data : { *(.data) }
    __file_end = .;
    .bss (NOLOAD) : { *(.bss) }
    __bss_end = .;
    /DISCARD/ : { *(.note*) *(.comment) *(.eh_frame) }
}
