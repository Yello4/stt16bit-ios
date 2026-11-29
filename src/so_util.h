/* so_util.h -- load, relocate and link Android ARM64 .so files
 *
 * Copyright (C) 2021 Andy Nguyen, fgsfds
 * Copyright (c) 2026 BESK Entertainment (stt16bit_nx)
 * Copyright (c) 2026 Yello4 (iOS port: portable loader, 16 KB pages,
 *   TPIDR_EL0 patching, TLS, APS2/RELR, poisoning)
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See LICENSE and THIRD_PARTY_NOTICES.md.
 */
#ifndef STT_SO_UTIL_H
#define STT_SO_UTIL_H

#include <stdint.h>
#include <stddef.h>
#include "elf_defs.h"

#define SO_MAX_PHDR 16
#define SO_TLS_GUARD_VALUE 0x5354543136ULL /* stack-protector canary at fake TP+0x28 */
#define SO_TLS_BLOCK_OFF 0x100 /* ELF TLS block offset from the fake TP */

typedef struct {
  const char *symbol;
  uintptr_t func;
} DynLibFunction;

typedef struct so_module {
  struct so_module *next;
  char name[64];

  uint8_t *base;        // runtime address of vaddr 0
  size_t load_size;     // size of the LOAD image, page aligned
  size_t map_size;      // load_size + fake TLS region
  size_t page_size;     // host page size (16384 on iOS)
  uint8_t *tls_page;    // fake TPIDR_EL0 value (first byte after the image)

  Elf64_Phdr phdr[SO_MAX_PHDR]; // link-time program headers (dl_iterate_phdr)
  int phnum;

  Elf64_Dyn *dynamic;
  Elf64_Sym *syms;
  size_t num_syms;
  const char *strtab;

  Elf64_Rela *rela; size_t rela_count;
  Elf64_Rela *jmprel; size_t jmprel_count;
  Elf64_Rela *aps2_rela; size_t aps2_count; // decoded Android packed relocs (heap)
  const uint64_t *relr; size_t relr_size;

  uintptr_t init_func;
  uintptr_t *init_array; size_t init_array_count;

  uint64_t relro_start, relro_end; // link-time vaddr range of PT_GNU_RELRO

  // ELF TLS (PT_TLS); handled as one shared static block at tls_page+off.
  int has_tls;
  uint64_t tls_vaddr, tls_filesz, tls_memsz, tls_align, tls_block_off;

  // sorted export index for fast lookups (built lazily)
  uint32_t *export_idx; size_t export_count;

  // statistics for the log
  int stat_tpidr_patched, stat_tpidr_msr, stat_unresolved, stat_weak_null,
      stat_tls_relocs, stat_mixed_pages, stat_exec_runs;
} so_module;

// Optional extra resolver tried after the import table and other modules
// (the GL/EGL dlsym fallback lives behind this). Return 0 if unknown.
typedef uintptr_t (*so_fallback_fn)(const char *name);

// Make [addr, addr+len) executable (read+exec). Both are page aligned.
// The bytes there are already final. Return 0 on success.
typedef int (*so_exec_fn)(void *addr, size_t len, void *ctx);

// Allocate `size` bytes of page-aligned RW memory for an image, or NULL.
typedef void *(*so_alloc_fn)(size_t size);

void so_set_allocator(so_alloc_fn fn);

int so_load(so_module *mod, const char *path, size_t page_size);
int so_relocate(so_module *mod);
int so_resolve(so_module *mod, const DynLibFunction *funcs, size_t num_funcs, so_fallback_fn fallback);
int so_patch_tpidr(so_module *mod);
int so_finalize(so_module *mod, so_exec_fn make_exec, void *ctx);
void so_flush_icache(so_module *mod);
void so_run_init(so_module *mod);

uintptr_t so_symbol(so_module *mod, const char *name); // exported symbol or 0
const DynLibFunction *so_find_import(const DynLibFunction *funcs, size_t n, const char *name);
so_module *so_module_for_addr(uintptr_t addr);
so_module *so_first_module(void);

// bionic-compatible dl_iterate_phdr / dladdr over the loaded modules
int so_dl_iterate_phdr(int (*callback)(void *info, size_t size, void *data), void *data);
int so_dladdr(const void *addr, void *info /* Dl_info */);

// encoders exposed for unit tests
uint32_t so_encode_adrp(unsigned rd, uint64_t pc, uint64_t target);
int so_decode_aps2(const uint8_t *data, size_t size, Elf64_Rela **out, size_t *out_count);

// static TLSDESC resolver (abi_tramp.S): returns desc[1]
extern void so_tlsdesc_static(void);

#endif
