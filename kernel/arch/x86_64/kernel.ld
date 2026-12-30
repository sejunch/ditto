/*
 * kernel.ld: link the kernel at -2 GiB, load it at 1 MiB.
 *
 * The .boot.* sections run before paging, so their virtual and load
 * addresses are both physical.  Everything else is linked at
 * KERNEL_VMA + physical address.  `objcopy -O binary` then produces a flat
 * image starting at __load_start, which the Multiboot header describes.
 *
 * SPDX-License-Identifier: MIT
 */
OUTPUT_FORMAT("elf64-x86-64")
ENTRY(_start)

KERNEL_VMA = 0xFFFFFFFF80000000;

SECTIONS
{
    . = 0x100000;
    __load_start = .;

    .boot.header : { KEEP(*(.boot.header)) }
    .boot.text   : { *(.boot.text) }
    .boot.data   : { *(.boot.data) }

    . = ALIGN(4096);
    . += KERNEL_VMA;

    __kernel_start = .;
    __text_start = .;
    .text : AT(ADDR(.text) - KERNEL_VMA) {
        *(.text .text.*)
    }
    . = ALIGN(4096);
    __text_end = .;

    __rodata_start = .;
    .rodata : AT(ADDR(.rodata) - KERNEL_VMA) {
        *(.rodata .rodata.*)
        . = ALIGN(8);
        __initcall_start = .;
        KEEP(*(.initcall))
        __initcall_end = .;
        . = ALIGN(8);
        __ktest_start = .;
        KEEP(*(.ktest))
        __ktest_end = .;
        . = ALIGN(8);
        __ex_table_start = .;
        KEEP(*(__ex_table))
        __ex_table_end = .;
        . = ALIGN(8);
        __ksymtab_start = .;
        KEEP(*(.ksymtab))
        __ksymtab_end = .;
        /* linuxkpi module parameters (kernel/linux/include/linux/moduleparam.h) */
        . = ALIGN(8);
        __start_lkpi_param = .;
        KEEP(*(lkpi_param))
        __stop_lkpi_param = .;
    }
    .eh_frame : AT(ADDR(.eh_frame) - KERNEL_VMA) { *(.eh_frame) }
    . = ALIGN(4096);
    __rodata_end = .;

    __data_start = .;
    .data : AT(ADDR(.data) - KERNEL_VMA) {
        *(.data .data.*)
    }
    /* Last loaded section, so generating it never moves code or data. */
    .kallsyms : AT(ADDR(.kallsyms) - KERNEL_VMA) {
        KEEP(*(.kallsyms))
    }
    __load_end = .;
    __load_end_phys = . - KERNEL_VMA;

    .bss : AT(ADDR(.bss) - KERNEL_VMA) {
        *(.bss .bss.*)
        *(COMMON)
    }
    . = ALIGN(4096);
    __bss_end = .;
    __bss_end_phys = . - KERNEL_VMA;
    __kernel_end = .;

    /DISCARD/ : { *(.comment) *(.note*) }
}
