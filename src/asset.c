/* asset.c -- Android AAssetManager API over the extracted assets/ folder
 *
 * Copyright (c) 2026 BESK Entertainment (stt16bit_nx asset.c)
 * Copyright (c) 2026 Yello4 (iOS port)
 * This software may be modified and distributed under the terms of the MIT
 * license. See LICENSE and THIRD_PARTY_NOTICES.md.
 *
 * The APK's assets/ folder is extracted once into the app's Library folder;
 * AAssetManager_open etc. read from there.
 */
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "asset.h"
#include "log.h"
#include "so_util.h"

static char g_root[1024] = "assets";
void asset_set_root(const char *dir) { snprintf(g_root, sizeof(g_root), "%s", dir); }
const char *asset_root(void) { return g_root; }

static void resolve(char *out, size_t n, const char *name) {
  if (!name) name = "";
  if (name[0] == '/') { snprintf(out, n, "%s", name); return; }
  while (name[0] == '.' && name[1] == '/') name += 2;
  if (!strncmp(name, "assets/", 7)) name += 7;
  snprintf(out, n, "%s/%s", g_root, name);
}

typedef struct {
  FILE *f;
  int64_t size, pos;
  uint8_t *whole;
} Asset;

static void *mgr_from_java(void *env, void *mgr) { (void)env; (void)mgr; return (void *)0xA55E7; }

static void *mgr_open(void *mgr, const char *path, int mode) {
  (void)mgr; (void)mode;
  char real[1200];
  resolve(real, sizeof(real), path);
  FILE *f = fopen(real, "rb");
  if (!f) { log_printf("AAssetManager_open(%s): not found", path ? path : "(null)"); return NULL; }
  Asset *a = calloc(1, sizeof(*a));
  if (!a) { fclose(f); return NULL; }
  setvbuf(f, NULL, _IOFBF, 128 * 1024);
  fseeko(f, 0, SEEK_END);
  a->size = ftello(f);
  fseeko(f, 0, SEEK_SET);
  a->f = f;
  return a;
}
static void asset_close(Asset *a) { if (!a) return; if (a->f) fclose(a->f); free(a->whole); free(a); }
static int asset_read(Asset *a, void *buf, size_t n) {
  if (!a || !a->f) return -1;
  size_t r = fread(buf, 1, n, a->f);
  a->pos += (int64_t)r;
  return (int)r;
}
static int64_t asset_seek64(Asset *a, int64_t off, int whence) {
  if (!a || !a->f) return -1;
  if (fseeko(a->f, off, whence) != 0) return -1;
  a->pos = ftello(a->f);
  return a->pos;
}
static long asset_seek(Asset *a, long off, int whence) { return (long)asset_seek64(a, off, whence); }
static long asset_len(Asset *a) { return a ? (long)a->size : 0; }
static int64_t asset_len64(Asset *a) { return a ? a->size : 0; }
static long asset_remaining(Asset *a) { return a ? (long)(a->size - a->pos) : 0; }
static int64_t asset_remaining64(Asset *a) { return a ? a->size - a->pos : 0; }
static const void *asset_buffer(Asset *a) {
  if (!a || !a->f) return NULL;
  if (!a->whole) {
    a->whole = malloc(a->size ? (size_t)a->size : 1);
    if (!a->whole) return NULL;
    off_t save = ftello(a->f);
    fseeko(a->f, 0, SEEK_SET);
    if (fread(a->whole, 1, (size_t)a->size, a->f) != (size_t)a->size) { free(a->whole); a->whole = NULL; }
    fseeko(a->f, save, SEEK_SET);
  }
  return a->whole;
}
static int asset_open_fd64(Asset *a, int64_t *start, int64_t *len) {
  if (!a || !a->f) return -1;
  int fd = dup(fileno(a->f));
  if (fd < 0) return -1;
  lseek(fd, 0, SEEK_SET);
  if (start) *start = 0;
  if (len) *len = a->size;
  return fd;
}
static int asset_open_fd(Asset *a, off_t *start, off_t *len) {
  int64_t s = 0, l = 0;
  int fd = asset_open_fd64(a, &s, &l);
  if (start) *start = (off_t)s;
  if (len) *len = (off_t)l;
  return fd;
}
static int asset_is_allocated(Asset *a) { (void)a; return 0; }

typedef struct { DIR *d; char base[1200]; char name[512]; } AssetDir;
static void *mgr_open_dir(void *mgr, const char *dir) {
  (void)mgr;
  AssetDir *ad = calloc(1, sizeof(*ad));
  if (!ad) return NULL;
  resolve(ad->base, sizeof(ad->base), dir ? dir : "");
  ad->d = opendir(ad->base);
  return ad;
}
static const char *dir_next(AssetDir *ad) {
  if (!ad || !ad->d) return NULL;
  struct dirent *e;
  while ((e = readdir(ad->d)) != NULL) {
    if (e->d_name[0] == '.') continue;
    char full[1800];
    snprintf(full, sizeof(full), "%s/%s", ad->base, e->d_name);
    struct stat st;
    if (stat(full, &st) == 0 && S_ISREG(st.st_mode)) {
      snprintf(ad->name, sizeof(ad->name), "%s", e->d_name);
      return ad->name;
    }
  }
  return NULL;
}
static void dir_rewind(AssetDir *ad) { if (ad && ad->d) rewinddir(ad->d); }
static void dir_close(AssetDir *ad) { if (!ad) return; if (ad->d) closedir(ad->d); free(ad); }

// Configuration / looper bits libandroid also offers; GameMaker probes a few.
static void *cfg_new(void) { return calloc(1, 64); }
static void cfg_delete(void *c) { free(c); }
static void cfg_from_mgr(void *c, void *m) { (void)c; (void)m; }
static int cfg_get_int0(void *c) { (void)c; return 0; }
static void cfg_get_lang(void *c, char *out) { (void)c; out[0] = 'e'; out[1] = 'n'; }
static void cfg_get_country(void *c, char *out) { (void)c; out[0] = 'U'; out[1] = 'S'; }

#define E(name, fn) { name, (uintptr_t)&(fn) }
const DynLibFunction asset_table[] = {
  E("AAssetManager_fromJava", mgr_from_java), E("AAssetManager_open", mgr_open),
  E("AAssetManager_openDir", mgr_open_dir), E("AAsset_close", asset_close), E("AAsset_read", asset_read),
  E("AAsset_seek", asset_seek), E("AAsset_seek64", asset_seek64), E("AAsset_getLength", asset_len),
  E("AAsset_getLength64", asset_len64), E("AAsset_getRemainingLength", asset_remaining),
  E("AAsset_getRemainingLength64", asset_remaining64), E("AAsset_getBuffer", asset_buffer),
  E("AAsset_openFileDescriptor", asset_open_fd), E("AAsset_openFileDescriptor64", asset_open_fd64),
  E("AAsset_isAllocated", asset_is_allocated), E("AAssetDir_getNextFileName", dir_next),
  E("AAssetDir_rewind", dir_rewind), E("AAssetDir_close", dir_close),
  E("AConfiguration_new", cfg_new), E("AConfiguration_delete", cfg_delete),
  E("AConfiguration_fromAssetManager", cfg_from_mgr), E("AConfiguration_getLanguage", cfg_get_lang),
  E("AConfiguration_getCountry", cfg_get_country), E("AConfiguration_getOrientation", cfg_get_int0),
  E("AConfiguration_getDensity", cfg_get_int0), E("AConfiguration_getSdkVersion", cfg_get_int0),
};
const size_t asset_count = sizeof(asset_table) / sizeof(asset_table[0]);
