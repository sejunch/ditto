/*
 * pe.h: the PE32+ file format, as far as winrun reads it.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef W64_PE_H
#define W64_PE_H

#include <stdint.h>

struct pe_file {
    uint16_t machine, number_of_sections;
    uint32_t time_date_stamp, pointer_to_symbol_table, number_of_symbols;
    uint16_t size_of_optional_header, characteristics;
};

struct pe_dirent {
    uint32_t rva, size;
};

struct pe_opt {
    uint16_t magic;
    uint8_t major_linker, minor_linker;
    uint32_t size_of_code, size_of_initialized_data, size_of_uninitialized_data;
    uint32_t address_of_entry_point, base_of_code;
    uint64_t image_base;
    uint32_t section_alignment, file_alignment;
    uint16_t major_os, minor_os, major_image, minor_image, major_subsystem, minor_subsystem;
    uint32_t win32_version, size_of_image, size_of_headers, checksum;
    uint16_t subsystem, dll_characteristics;
    uint64_t size_of_stack_reserve, size_of_stack_commit, size_of_heap_reserve, size_of_heap_commit;
    uint32_t loader_flags, number_of_rva_and_sizes;
    struct pe_dirent dir[16];
};

enum {
    PE_DIR_EXPORT, PE_DIR_IMPORT, PE_DIR_RESOURCE, PE_DIR_EXCEPTION, PE_DIR_SECURITY,
    PE_DIR_BASERELOC, PE_DIR_DEBUG, PE_DIR_ARCH, PE_DIR_GLOBALPTR, PE_DIR_TLS,
    PE_DIR_LOAD_CONFIG, PE_DIR_BOUND_IMPORT, PE_DIR_IAT, PE_DIR_DELAY_IMPORT, PE_DIR_CLR
};

extern const struct pe_opt *w64_opt;
static const struct pe_dirent pe_no_dir;
static inline const struct pe_dirent *pe_dir(int i)
{
    return w64_opt && i < (int)w64_opt->number_of_rva_and_sizes ? &w64_opt->dir[i] : &pe_no_dir;
}
static inline const struct pe_dirent *pe_dir_of(const struct pe_opt *o, int i)
{
    return o && i < (int)o->number_of_rva_and_sizes ? &o->dir[i] : &pe_no_dir;
}
#define im_dir(im, i) (*pe_dir_of((im)->opt, i))

struct pe_section {
    char name[8];
    uint32_t virtual_size, virtual_address, size_of_raw_data, pointer_to_raw_data;
    uint32_t pointer_to_relocations, pointer_to_linenumbers;
    uint16_t number_of_relocations, number_of_linenumbers;
    uint32_t characteristics;
};

struct pe_import {
    uint32_t original_first_thunk, time_date_stamp, forwarder_chain, name, first_thunk;
};

struct pe_delay {
    uint32_t attributes, dll_name, module_handle, import_address_table, import_name_table;
    uint32_t bound_import_address_table, unload_information_table, time_date_stamp;
};

struct pe_tls {
    uint64_t start_address_of_raw_data, end_address_of_raw_data, address_of_index;
    uint64_t address_of_callbacks;
    uint32_t size_of_zero_fill, characteristics;
};

/* .pdata */
struct pe_runtime_function {
    uint32_t begin, end, unwind_info;
};

#endif
