/* so_util.c -- load, relocate and link Android ARM64 .so files
 *
 * Copyright (C) 2021 Andy Nguyen, fgsfds
 * Copyright (c) 2026 BESK Entertainment (stt16bit_nx)
 * Copyright (c) 2026 Yello4 (iOS port)
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See LICENSE and THIRD_PARTY_NOTICES.md.
 *
 * Derived from the Switch wrapper's so_util.c. Changes for iOS:
 *  - portable (no libnx): the image lives in ordinary page-aligned memory and
 *    the platform layer (jit.c) is asked to make code pages executable;
 *  - 16 KB page handling: each host page is executable only if it holds code
 *    and no writable non-RELRO data (mixed pages are reported);
 *  - every `mrs Xt, TPIDR_EL0` is rewritten to `adrp Xt, <fake TLS page>`,
 *    because iOS keeps the CPU number in TPIDR_EL0 while Android code expects
 *    a thread pointer with the stack-protector canary at +0x28;
 *  - relocations come from the dynamic section (RELA, JMPREL, RELR and
 *    Android APS2 packed relocations), not from section names;
 *  - weak undefined symbols resolve to NULL; other unresolved imports are
 *    poisoned with a value the crash handler can map back to the name;
 *  - static (shared) handling of ELF TLS relocations as a fallback.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "so_util.h"
#include "log.h"

#ifdef __APPLE__
#include <libkern/OSCacheControl.h>
#endif

#define ALIGN_UP(x, a) (((x) + ((a) - 1)) & ~((uint64_t)(a) - 1))
#define ALIGN_DOWN(x, a) ((x) & ~((uint64_t)(a) - 1))

static so_module *so_list = NULL;

static void *default_alloc(size_t size) {
  void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  return p == MAP_FAILED ? NULL : p;
}
static so_alloc_fn g_alloc = default_alloc;
void so_set_allocator(so_alloc_fn fn) { g_alloc = fn ? fn : default_alloc; }

so_module *so_first_module(void) { return so_list; }

static void *vaddr_ptr(so_module *mod, uint64_t vaddr) { return mod->base + vaddr; }

// ---------------------------------------------------------------------------
// Android APS2 packed relocations (DT_ANDROID_RELA)
// ---------------------------------------------------------------------------

static int read_sleb(const uint8_t **p, const uint8_t *end, int64_t *out) {
  int64_t v = 0; int shift = 0; uint8_t b;
  do {
    if (*p >= end || shift >= 64) return -1;
    b = *(*p)++;
    v |= (int64_t)(b & 0x7f) << shift;
    shift += 7;
  } while (b & 0x80);
  if (shift < 64 && (b & 0x40)) v |= -((int64_t)1 << shift);
  *out = v;
  return 0;
}

int so_decode_aps2(const uint8_t *data, size_t size, Elf64_Rela **out, size_t *out_count) {
  enum { BY_INFO = 1, BY_OFFSET_DELTA = 2, BY_ADDEND = 4, HAS_ADDEND = 8 };
  const uint8_t *p = data, *end = data + size;
  *out = NULL; *out_count = 0;
  if (size < 4 || memcmp(p, "APS2", 4) != 0) return -1;
  p += 4;
  int64_t count, offset;
  if (read_sleb(&p, end, &count) || read_sleb(&p, end, &offset) || count < 0) return -1;
  Elf64_Rela *rels = calloc((size_t)count ? (size_t)count : 1, sizeof(Elf64_Rela));
  if (!rels) return -1;
  size_t n = 0;
  int64_t info = 0, addend = 0;
  while ((int64_t)n < count) {
    int64_t gsize, gflags, gdelta = 0;
    if (read_sleb(&p, end, &gsize) || read_sleb(&p, end, &gflags)) goto fail;
    if (gflags & BY_OFFSET_DELTA) { if (read_sleb(&p, end, &gdelta)) goto fail; }
    if (gflags & BY_INFO) { if (read_sleb(&p, end, &info)) goto fail; }
    if ((gflags & HAS_ADDEND) && (gflags & BY_ADDEND)) {
      int64_t d; if (read_sleb(&p, end, &d)) goto fail; addend += d;
    } else if (!(gflags & HAS_ADDEND)) {
      addend = 0;
    }
    for (int64_t i = 0; i < gsize && (int64_t)n < count; i++) {
      if (gflags & BY_OFFSET_DELTA) offset += gdelta;
      else { int64_t d; if (read_sleb(&p, end, &d)) goto fail; offset += d; }
      if (!(gflags & BY_INFO)) { if (read_sleb(&p, end, &info)) goto fail; }
      if ((gflags & HAS_ADDEND) && !(gflags & BY_ADDEND)) {
        int64_t d; if (read_sleb(&p, end, &d)) goto fail; addend += d;
      }
      rels[n].r_offset = (Elf64_Addr)offset;
      rels[n].r_info = (Elf64_Xword)info;
      rels[n].r_addend = addend;
      n++;
    }
  }
  *out = rels; *out_count = n;
  return 0;
fail:
  free(rels);
  return -1;
}

// ---------------------------------------------------------------------------
// loading
// ---------------------------------------------------------------------------

static size_t count_syms_gnu_hash(const uint32_t *gh) {
  const uint32_t nbuckets = gh[0], symoffset = gh[1], bloom_size = gh[2];
  const uint32_t *buckets = gh + 4 + bloom_size * 2; // 64-bit bloom words
  const uint32_t *chain = buckets + nbuckets;
  uint32_t last = 0;
  for (uint32_t i = 0; i < nbuckets; i++) if (buckets[i] > last) last = buckets[i];
  if (last < symoffset) return symoffset;
  while (!(chain[last - symoffset] & 1)) last++;
  return (size_t)last + 1;
}

int so_load(so_module *mod, const char *path, size_t page_size) {
  memset(mod, 0, sizeof(*mod));
  const char *slash = strrchr(path, '/');
  snprintf(mod->name, sizeof(mod->name), "%s", slash ? slash + 1 : path);
  mod->page_size = page_size;

  int fd = open(path, O_RDONLY);
  if (fd < 0) { log_printf("so_load: cannot open %s", path); return -1; }
  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof(Elf64_Ehdr)) { close(fd); return -1; }
  size_t file_size = (size_t)st.st_size;
  uint8_t *file = malloc(file_size);
  if (!file) { close(fd); return -2; }
  size_t got = 0;
  while (got < file_size) {
    ssize_t r = read(fd, file + got, file_size - got);
    if (r <= 0) break;
    got += (size_t)r;
  }
  close(fd);
  if (got != file_size) { free(file); log_printf("so_load: short read on %s", path); return -1; }

  const Elf64_Ehdr *eh = (const Elf64_Ehdr *)file;
  if (memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0 || eh->e_ident[4] != ELFCLASS64 ||
      eh->e_machine != EM_AARCH64) {
    log_printf("so_load: %s is not an ARM64 ELF file", mod->name);
    free(file);
    return -3;
  }
  if (eh->e_phnum > SO_MAX_PHDR || eh->e_phoff + (size_t)eh->e_phnum * sizeof(Elf64_Phdr) > file_size) {
    log_printf("so_load: bad program headers in %s", mod->name);
    free(file);
    return -4;
  }
  mod->phnum = eh->e_phnum;
  memcpy(mod->phdr, file + eh->e_phoff, (size_t)mod->phnum * sizeof(Elf64_Phdr));

  uint64_t max_end = 0;
  for (int i = 0; i < mod->phnum; i++) {
    const Elf64_Phdr *p = &mod->phdr[i];
    if (p->p_type == PT_LOAD && p->p_vaddr + p->p_memsz > max_end) max_end = p->p_vaddr + p->p_memsz;
    if (p->p_type == PT_GNU_RELRO) { mod->relro_start = p->p_vaddr; mod->relro_end = p->p_vaddr + p->p_memsz; }
    if (p->p_type == PT_TLS) {
      mod->has_tls = 1;
      mod->tls_vaddr = p->p_vaddr; mod->tls_filesz = p->p_filesz; mod->tls_memsz = p->p_memsz;
      mod->tls_align = p->p_align ? p->p_align : 1;
    }
  }
  mod->load_size = ALIGN_UP(max_end, page_size);
  mod->tls_block_off = ALIGN_UP(SO_TLS_BLOCK_OFF, mod->has_tls ? mod->tls_align : 16);
  size_t tls_region = ALIGN_UP(mod->tls_block_off + mod->tls_memsz + 16, page_size);
  mod->map_size = mod->load_size + tls_region;

  mod->base = g_alloc(mod->map_size);
  if (!mod->base) { free(file); log_printf("so_load: out of memory (%zu bytes)", mod->map_size); return -2; }
  memset(mod->base, 0, mod->map_size);
  mod->tls_page = mod->base + mod->load_size;
  *(uint64_t *)(mod->tls_page + 0x28) = SO_TLS_GUARD_VALUE;

  for (int i = 0; i < mod->phnum; i++) {
    const Elf64_Phdr *p = &mod->phdr[i];
    if (p->p_type != PT_LOAD) continue;
    if (p->p_offset + p->p_filesz > file_size) { log_printf("so_load: segment past EOF"); free(file); return -4; }
    memcpy(mod->base + p->p_vaddr, file + p->p_offset, p->p_filesz);
  }
  if (mod->has_tls && mod->tls_filesz)
    memcpy(mod->tls_page + mod->tls_block_off, mod->base + mod->tls_vaddr, mod->tls_filesz);

  // dynamic section
  for (int i = 0; i < mod->phnum; i++)
    if (mod->phdr[i].p_type == PT_DYNAMIC) mod->dynamic = vaddr_ptr(mod, mod->phdr[i].p_vaddr);
  if (!mod->dynamic) { log_printf("so_load: %s has no PT_DYNAMIC", mod->name); free(file); return -5; }

  uint64_t relasz = 0, pltrelsz = 0, init_arraysz = 0, android_relasz = 0;
  const uint32_t *hash = NULL, *gnu_hash = NULL;
  const uint8_t *android_rela = NULL;
  for (Elf64_Dyn *d = mod->dynamic; d->d_tag != DT_NULL; d++) {
    switch (d->d_tag) {
      case DT_SYMTAB: mod->syms = vaddr_ptr(mod, d->d_un.d_ptr); break;
      case DT_STRTAB: mod->strtab = vaddr_ptr(mod, d->d_un.d_ptr); break;
      case DT_HASH: hash = vaddr_ptr(mod, d->d_un.d_ptr); break;
      case DT_GNU_HASH: gnu_hash = vaddr_ptr(mod, d->d_un.d_ptr); break;
      case DT_RELA: mod->rela = vaddr_ptr(mod, d->d_un.d_ptr); break;
      case DT_RELASZ: relasz = d->d_un.d_val; break;
      case DT_JMPREL: mod->jmprel = vaddr_ptr(mod, d->d_un.d_ptr); break;
      case DT_PLTRELSZ: pltrelsz = d->d_un.d_val; break;
      case DT_RELR: case DT_ANDROID_RELR: mod->relr = vaddr_ptr(mod, d->d_un.d_ptr); break;
      case DT_RELRSZ: case DT_ANDROID_RELRSZ: mod->relr_size = d->d_un.d_val; break;
      case DT_ANDROID_RELA: android_rela = vaddr_ptr(mod, d->d_un.d_ptr); break;
      case DT_ANDROID_RELASZ: android_relasz = d->d_un.d_val; break;
      case DT_ANDROID_REL: case DT_ANDROID_RELSZ:
        log_printf("so_load: %s uses REL packed relocations (unsupported on arm64)", mod->name);
        break;
      case DT_INIT: mod->init_func = (uintptr_t)vaddr_ptr(mod, d->d_un.d_ptr); break;
      case DT_INIT_ARRAY: mod->init_array = vaddr_ptr(mod, d->d_un.d_ptr); break;
      case DT_INIT_ARRAYSZ: init_arraysz = d->d_un.d_val; break;
      default: break;
    }
  }
  mod->rela_count = relasz / sizeof(Elf64_Rela);
  mod->jmprel_count = pltrelsz / sizeof(Elf64_Rela);
  mod->init_array_count = init_arraysz / sizeof(uintptr_t);
  if (android_rela && android_relasz) {
    if (so_decode_aps2(android_rela, android_relasz, &mod->aps2_rela, &mod->aps2_count) != 0) {
      log_printf("so_load: %s: could not decode APS2 packed relocations", mod->name);
      free(file);
      return -6;
    }
    log_printf("so_load: %s: decoded %zu APS2 packed relocations", mod->name, mod->aps2_count);
  }

  // number of dynamic symbols: section headers if present, else hash tables
  if (eh->e_shoff && eh->e_shnum && eh->e_shoff + (size_t)eh->e_shnum * sizeof(Elf64_Shdr) <= file_size) {
    const Elf64_Shdr *sh = (const Elf64_Shdr *)(file + eh->e_shoff);
    for (int i = 0; i < eh->e_shnum; i++)
      if (sh[i].sh_type == 11 /* SHT_DYNSYM */ && sh[i].sh_entsize == sizeof(Elf64_Sym))
        mod->num_syms = sh[i].sh_size / sizeof(Elf64_Sym);
  }
  if (!mod->num_syms && hash) mod->num_syms = hash[1];
  if (!mod->num_syms && gnu_hash) mod->num_syms = count_syms_gnu_hash(gnu_hash);
  free(file);

  if (!mod->syms || !mod->strtab || !mod->num_syms) {
    log_printf("so_load: %s: missing dynamic symbol table", mod->name);
    return -5;
  }

  mod->next = NULL;
  if (!so_list) so_list = mod;
  else { so_module *m = so_list; while (m->next) m = m->next; m->next = mod; }

  log_printf("so_load: %s at %p, image 0x%zx bytes, %zu syms, %zu rela + %zu plt + %zu relr bytes%s",
             mod->name, (void *)mod->base, mod->load_size, mod->num_syms, mod->rela_count,
             mod->jmprel_count, mod->relr_size, mod->has_tls ? ", has PT_TLS" : "");
  crash_register_module(mod->name, (uintptr_t)mod->base, mod->load_size);
  return 0;
}

// ---------------------------------------------------------------------------
// relocation (local part: everything that does not need other modules)
// ---------------------------------------------------------------------------

static void process_relr(so_module *mod) {
  if (!mod->relr || !mod->relr_size) return;
  uint64_t where = 0;
  const size_t count = mod->relr_size / sizeof(uint64_t);
  for (size_t i = 0; i < count; i++) {
    const uint64_t e = mod->relr[i];
    if ((e & 1) == 0) {
      where = e;
      *(uint64_t *)(mod->base + where) += (uint64_t)(uintptr_t)mod->base;
      where += 8;
    } else {
      for (int bit = 1; bit < 64; bit++)
        if (e & (1ull << bit))
          *(uint64_t *)(mod->base + where + (uint64_t)(bit - 1) * 8) += (uint64_t)(uintptr_t)mod->base;
      where += 63 * 8;
    }
  }
}

typedef void (*rel_visit_fn)(so_module *mod, Elf64_Rela *r, void *ctx);
static void for_each_rela(so_module *mod, rel_visit_fn fn, void *ctx) {
  for (size_t i = 0; i < mod->rela_count; i++) fn(mod, &mod->rela[i], ctx);
  for (size_t i = 0; i < mod->aps2_count; i++) fn(mod, &mod->aps2_rela[i], ctx);
  for (size_t i = 0; i < mod->jmprel_count; i++) fn(mod, &mod->jmprel[i], ctx);
}

static uint64_t tls_offset(so_module *mod, const Elf64_Sym *sym, int64_t addend) {
  return mod->tls_block_off + (sym ? sym->st_value : 0) + (uint64_t)addend;
}

static void relocate_one(so_module *mod, Elf64_Rela *r, void *ctx) {
  int *bad = ctx;
  uint64_t *ptr = (uint64_t *)(mod->base + r->r_offset);
  const uint32_t type = ELF64_R_TYPE(r->r_info);
  const uint32_t si = ELF64_R_SYM(r->r_info);
  const Elf64_Sym *sym = si ? &mod->syms[si] : NULL;
  const int defined = sym && sym->st_shndx != SHN_UNDEF;
  switch (type) {
    case R_AARCH64_NONE: break;
    case R_AARCH64_RELATIVE:
      *ptr = (uint64_t)(uintptr_t)mod->base + (uint64_t)r->r_addend;
      break;
    case R_AARCH64_ABS64:
    case R_AARCH64_GLOB_DAT:
    case R_AARCH64_JUMP_SLOT:
      if (!sym) *ptr = (uint64_t)r->r_addend;
      else if (defined) *ptr = (uint64_t)(uintptr_t)mod->base + sym->st_value + (uint64_t)r->r_addend;
      // imports are filled by so_resolve()
      break;
    case R_AARCH64_TLS_TPREL64:
      mod->stat_tls_relocs++;
      if (!sym || defined) *ptr = tls_offset(mod, sym, r->r_addend);
      break;
    case R_AARCH64_TLSDESC:
      mod->stat_tls_relocs++;
      if (!sym || defined) {
        ptr[0] = (uint64_t)(uintptr_t)&so_tlsdesc_static;
        ptr[1] = tls_offset(mod, sym, r->r_addend);
      }
      break;
    case R_AARCH64_TLS_DTPMOD64:
      mod->stat_tls_relocs++;
      *ptr = 1;
      break;
    case R_AARCH64_TLS_DTPREL64:
      mod->stat_tls_relocs++;
      *ptr = (sym ? sym->st_value : 0) + (uint64_t)r->r_addend;
      break;
    case R_AARCH64_IRELATIVE:
      // resolver addresses are relocated now and called later in so_resolve
      break;
    default:
      if (*bad < 16) log_printf("so_relocate: %s: unsupported relocation type %u at 0x%llx",
                                mod->name, type, (unsigned long long)r->r_offset);
      (*bad)++;
      break;
  }
}

int so_relocate(so_module *mod) {
  int bad = 0;
  process_relr(mod);
  for_each_rela(mod, relocate_one, &bad);
  if (mod->stat_tls_relocs)
    log_printf("so_relocate: %s: %d ELF TLS relocations handled as one shared static block "
               "(thread_local data is NOT per-thread in this fallback)", mod->name, mod->stat_tls_relocs);
  if (bad) log_printf("so_relocate: %s: %d unsupported relocations", mod->name, bad);
  return bad ? -1 : 0;
}

// ---------------------------------------------------------------------------
// symbol lookup
// ---------------------------------------------------------------------------

static so_module *g_sort_mod; // qsort has no context argument on all platforms
static int cmp_export(const void *a, const void *b) {
  const char *na = g_sort_mod->strtab + g_sort_mod->syms[*(const uint32_t *)a].st_name;
  const char *nb = g_sort_mod->strtab + g_sort_mod->syms[*(const uint32_t *)b].st_name;
  return strcmp(na, nb);
}

static void build_export_index(so_module *mod) {
  if (mod->export_idx) return;
  mod->export_idx = malloc(mod->num_syms * sizeof(uint32_t) + 4);
  if (!mod->export_idx) return;
  size_t n = 0;
  for (size_t i = 1; i < mod->num_syms; i++) {
    const Elf64_Sym *s = &mod->syms[i];
    if (s->st_shndx == SHN_UNDEF || ELF64_ST_BIND(s->st_info) == STB_LOCAL) continue;
    if (ELF64_ST_TYPE(s->st_info) == STT_TLS) continue;
    mod->export_idx[n++] = (uint32_t)i;
  }
  mod->export_count = n;
  g_sort_mod = mod;
  qsort(mod->export_idx, n, sizeof(uint32_t), cmp_export);
}

uintptr_t so_symbol(so_module *mod, const char *name) {
  build_export_index(mod);
  if (!mod->export_idx) return 0;
  size_t lo = 0, hi = mod->export_count;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    const Elf64_Sym *s = &mod->syms[mod->export_idx[mid]];
    int c = strcmp(name, mod->strtab + s->st_name);
    if (c == 0) return (uintptr_t)mod->base + s->st_value;
    if (c < 0) hi = mid; else lo = mid + 1;
  }
  return 0;
}

const DynLibFunction *so_find_import(const DynLibFunction *funcs, size_t n, const char *name) {
  for (size_t i = 0; i < n; i++)
    if (funcs[i].symbol[0] == name[0] && strcmp(funcs[i].symbol, name) == 0)
      return &funcs[i];
  return NULL;
}

typedef struct {
  const DynLibFunction *funcs; size_t num_funcs; so_fallback_fn fallback; int logged;
} ResolveCtx;

static uintptr_t resolve_name(so_module *mod, ResolveCtx *c, const char *name) {
  // our shims win over other modules (as on the Switch)
  const DynLibFunction *f = so_find_import(c->funcs, c->num_funcs, name);
  if (f) return f->func;
  for (so_module *m = so_list; m; m = m->next) {
    if (m == mod) continue;
    uintptr_t a = so_symbol(m, name);
    if (a) return a;
  }
  if (c->fallback) return c->fallback(name);
  return 0;
}

static void resolve_one(so_module *mod, Elf64_Rela *r, void *ctx) {
  ResolveCtx *c = ctx;
  const uint32_t type = ELF64_R_TYPE(r->r_info);
  const uint32_t si = ELF64_R_SYM(r->r_info);
  uint64_t *ptr = (uint64_t *)(mod->base + r->r_offset);
  if (type == R_AARCH64_IRELATIVE) {
    uint64_t (*resolver)(uint64_t) = (void *)(mod->base + r->r_addend);
    log_printf("so_resolve: %s: IRELATIVE at 0x%llx deferred (resolver needs executable code); "
               "pointing at resolver result is not supported", mod->name, (unsigned long long)r->r_offset);
    (void)resolver;
    return;
  }
  if (type != R_AARCH64_ABS64 && type != R_AARCH64_GLOB_DAT && type != R_AARCH64_JUMP_SLOT) return;
  if (!si) return;
  const Elf64_Sym *sym = &mod->syms[si];
  if (sym->st_shndx != SHN_UNDEF) return;
  const char *name = mod->strtab + sym->st_name;
  uintptr_t addr = resolve_name(mod, c, name);
  if (addr) {
    *ptr = (uint64_t)addr + (uint64_t)r->r_addend;
  } else if (ELF64_ST_BIND(sym->st_info) == STB_WEAK) {
    *ptr = 0; // weak and missing: NULL, which callers are expected to check
    mod->stat_weak_null++;
  } else {
    mod->stat_unresolved++;
    if (c->logged < 400) { log_printf("%s: unresolved import: %s", mod->name, name); c->logged++; }
    *ptr = crash_register_poison(mod->name, name, r->r_offset);
  }
}

int so_resolve(so_module *mod, const DynLibFunction *funcs, size_t num_funcs, so_fallback_fn fallback) {
  ResolveCtx c = { funcs, num_funcs, fallback, 0 };
  for_each_rela(mod, resolve_one, &c);
  log_printf("so_resolve: %s: %d unresolved (poisoned), %d weak imports left NULL",
             mod->name, mod->stat_unresolved, mod->stat_weak_null);
  return 0;
}

// ---------------------------------------------------------------------------
// TPIDR_EL0 patching
// ---------------------------------------------------------------------------

uint32_t so_encode_adrp(unsigned rd, uint64_t pc, uint64_t target) {
  int64_t pages = ((int64_t)(target & ~0xfffull) - (int64_t)(pc & ~0xfffull)) >> 12;
  uint32_t immlo = (uint32_t)pages & 3u;
  uint32_t immhi = ((uint32_t)(pages >> 2)) & 0x7ffffu;
  return 0x90000000u | (immlo << 29) | (immhi << 5) | (rd & 31u);
}

int so_patch_tpidr(so_module *mod) {
  const uint64_t target = (uint64_t)(uintptr_t)mod->tls_page;
  for (int i = 0; i < mod->phnum; i++) {
    const Elf64_Phdr *p = &mod->phdr[i];
    if (p->p_type != PT_LOAD || !(p->p_flags & PF_X)) continue;
    uint32_t *insn = (uint32_t *)(mod->base + ALIGN_UP(p->p_vaddr, 4));
    uint32_t *end = (uint32_t *)(mod->base + p->p_vaddr + p->p_filesz);
    for (; insn < end; insn++) {
      const uint32_t v = *insn;
      if ((v & 0xffffffe0u) == 0xd53bd040u) {        // mrs Xt, tpidr_el0
        *insn = so_encode_adrp(v & 31u, (uint64_t)(uintptr_t)insn, target);
        mod->stat_tpidr_patched++;
      } else if ((v & 0xffffffe0u) == 0xd51bd040u) { // msr tpidr_el0, Xt
        *insn = 0xd503201fu;                          // nop
        mod->stat_tpidr_msr++;
      }
    }
  }
  int64_t dist = (int64_t)target - (int64_t)(uintptr_t)mod->base;
  log_printf("so_patch_tpidr: %s: %d 'mrs tpidr_el0' -> adrp fake TLS page %p (+0x%llx), %d msr nopped",
             mod->name, mod->stat_tpidr_patched, (void *)mod->tls_page, (unsigned long long)dist,
             mod->stat_tpidr_msr);
  return mod->stat_tpidr_patched;
}

// ---------------------------------------------------------------------------
// page permissions (16 KB aware)
// ---------------------------------------------------------------------------

int so_finalize(so_module *mod, so_exec_fn make_exec, void *ctx) {
  const size_t ps = mod->page_size;
  const size_t npages = mod->load_size / ps;
  uint8_t *has_x = calloc(npages + 1, 1), *has_w = calloc(npages + 1, 1);
  if (!has_x || !has_w) { free(has_x); free(has_w); return -1; }

  for (int i = 0; i < mod->phnum; i++) {
    const Elf64_Phdr *p = &mod->phdr[i];
    if (p->p_type != PT_LOAD || !p->p_memsz) continue;
    if (p->p_flags & PF_X) {
      for (uint64_t pg = p->p_vaddr / ps; pg <= (p->p_vaddr + p->p_memsz - 1) / ps && pg < npages; pg++)
        has_x[pg] = 1;
    }
    if (p->p_flags & PF_W) {
      // writable bytes that stay writable after relocation (outside RELRO)
      uint64_t a = p->p_vaddr, b = p->p_vaddr + p->p_memsz;
      uint64_t ranges[2][2] = { { a, b }, { 0, 0 } };
      int nr = 1;
      if (mod->relro_end > mod->relro_start && mod->relro_start < b && mod->relro_end > a) {
        nr = 0;
        if (mod->relro_start > a) { ranges[nr][0] = a; ranges[nr][1] = mod->relro_start; nr++; }
        if (mod->relro_end < b) { ranges[nr][0] = mod->relro_end; ranges[nr][1] = b; nr++; }
      }
      for (int r = 0; r < nr; r++) {
        if (ranges[r][1] <= ranges[r][0]) continue;
        for (uint64_t pg = ranges[r][0] / ps; pg <= (ranges[r][1] - 1) / ps && pg < npages; pg++)
          has_w[pg] = 1;
      }
    }
  }

  int rc = 0;
  for (size_t pg = 0; pg < npages; pg++) {
    if (has_x[pg] && has_w[pg]) {
      mod->stat_mixed_pages++;
      log_printf("so_finalize: WARNING %s page 0x%zx holds code AND writable data; it stays RW, so "
                 "code on it cannot run", mod->name, pg * ps);
      has_x[pg] = 0;
    }
  }
  size_t pg = 0;
  while (pg < npages) {
    if (!has_x[pg]) { pg++; continue; }
    size_t end = pg;
    while (end < npages && has_x[end]) end++;
    void *addr = mod->base + pg * ps;
    size_t len = (end - pg) * ps;
    mod->stat_exec_runs++;
    if (make_exec && make_exec(addr, len, ctx) != 0) {
      log_printf("so_finalize: %s: could not make %p (+0x%zx) executable", mod->name, addr, len);
      rc = -1;
      break;
    }
    pg = end;
  }
  free(has_x);
  free(has_w);
  log_printf("so_finalize: %s: %d executable run(s), %d mixed page(s), page size %zu",
             mod->name, mod->stat_exec_runs, mod->stat_mixed_pages, ps);
  return rc;
}

void so_flush_icache(so_module *mod) {
#ifdef __APPLE__
  sys_icache_invalidate(mod->base, mod->load_size);
#else
  __builtin___clear_cache((char *)mod->base, (char *)mod->base + mod->load_size);
#endif
}

void so_run_init(so_module *mod) {
  typedef void (*init_fn)(int, char **, char **);
  if (mod->init_func) {
    log_printf("so_run_init: %s: DT_INIT %p", mod->name, (void *)mod->init_func);
    ((init_fn)mod->init_func)(0, NULL, NULL);
  }
  for (size_t i = 0; i < mod->init_array_count; i++) {
    uintptr_t f = mod->init_array[i];
    if (f == 0 || f == (uintptr_t)-1) continue;
    ((init_fn)f)(0, NULL, NULL);
  }
  log_printf("so_run_init: %s: ran %zu init_array entries", mod->name, mod->init_array_count);
}

// ---------------------------------------------------------------------------
// dl_iterate_phdr / dladdr
// ---------------------------------------------------------------------------

so_module *so_module_for_addr(uintptr_t addr) {
  for (so_module *m = so_list; m; m = m->next)
    if (addr >= (uintptr_t)m->base && addr < (uintptr_t)m->base + m->load_size) return m;
  return NULL;
}

struct so_dl_phdr_info { // bionic layout
  Elf64_Addr dlpi_addr;
  const char *dlpi_name;
  const Elf64_Phdr *dlpi_phdr;
  Elf64_Half dlpi_phnum;
};

int so_dl_iterate_phdr(int (*callback)(void *info, size_t size, void *data), void *data) {
  int ret = 0;
  for (so_module *m = so_list; m; m = m->next) {
    struct so_dl_phdr_info info;
    info.dlpi_addr = (Elf64_Addr)(uintptr_t)m->base;
    info.dlpi_name = m->name;
    info.dlpi_phdr = m->phdr;
    info.dlpi_phnum = (Elf64_Half)m->phnum;
    ret = callback(&info, sizeof(info), data);
    if (ret) break;
  }
  return ret;
}

typedef struct { const char *dli_fname; void *dli_fbase; const char *dli_sname; void *dli_saddr; } SoDlInfo;

int so_dladdr(const void *addr, void *out) {
  SoDlInfo *info = out;
  so_module *m = so_module_for_addr((uintptr_t)addr);
  if (!m || !info) return 0;
  info->dli_fname = m->name;
  info->dli_fbase = m->base;
  info->dli_sname = NULL;
  info->dli_saddr = NULL;
  uint64_t off = (uint64_t)((uintptr_t)addr - (uintptr_t)m->base), best = 0;
  for (size_t i = 1; i < m->num_syms; i++) {
    const Elf64_Sym *s = &m->syms[i];
    if (s->st_shndx == SHN_UNDEF || !s->st_value) continue;
    if (s->st_value <= off && s->st_value >= best && off < s->st_value + (s->st_size ? s->st_size : 1)) {
      best = s->st_value;
      info->dli_sname = m->strtab + s->st_name;
      info->dli_saddr = m->base + s->st_value;
    }
  }
  return 1;
}
