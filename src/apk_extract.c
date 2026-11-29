/* apk_extract.c -- pull libyoyo.so, libc++_shared.so and assets/ out of the
 * user's APK (a zip file) with miniz.
 *
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE.
 * Nothing is downloaded: the APK is the one the user put in Documents.
 */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <strings.h>

#include "../third_party/miniz/miniz.h"
#include "apk_extract.h"
#include "log.h"

#define LIB_PREFIX "lib/arm64-v8a/"
static const char *needed_libs[] = { "libyoyo.so", "libc++_shared.so" };

static void mkdirs(const char *path) {
  char tmp[1200];
  snprintf(tmp, sizeof(tmp), "%s", path);
  for (char *p = tmp + 1; *p; p++) {
    if (*p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
  }
  mkdir(tmp, 0755);
}

static void marker_text(const char *apk, char *out, size_t n) {
  struct stat st;
  if (stat(apk, &st) != 0) { snprintf(out, n, "missing"); return; }
  snprintf(out, n, "v2 size=%lld mtime=%lld\n", (long long)st.st_size, (long long)st.st_mtime);
}

int apk_is_extracted(const char *apk, const char *game_dir) {
  char want[128], have[128] = "", path[1200];
  marker_text(apk, want, sizeof(want));
  snprintf(path, sizeof(path), "%s/.extracted", game_dir);
  FILE *f = fopen(path, "r");
  if (!f) return 0;
  size_t r = fread(have, 1, sizeof(have) - 1, f);
  have[r] = 0;
  fclose(f);
  return strcmp(want, have) == 0;
}

int apk_find(const char *dir, char *out, size_t n) {
  DIR *d = opendir(dir);
  if (!d) return 0;
  struct dirent *e;
  time_t best = 0;
  int found = 0;
  while ((e = readdir(d))) {
    size_t l = strlen(e->d_name);
    if (l < 5 || strcasecmp(e->d_name + l - 4, ".apk") != 0) continue;
    char full[1200];
    snprintf(full, sizeof(full), "%s/%s", dir, e->d_name);
    struct stat st;
    if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
    if (!found || st.st_mtime > best) { best = st.st_mtime; snprintf(out, n, "%s", full); found = 1; }
  }
  closedir(d);
  return found;
}

static int safe_rel(const char *p) { return p[0] != '/' && !strstr(p, "../") && strcmp(p, "..") != 0; }

int apk_extract(const char *apk, const char *game_dir, apk_progress_fn cb, void *ctx, char *err, size_t errn) {
  mz_zip_archive zip;
  memset(&zip, 0, sizeof(zip));
  if (!mz_zip_reader_init_file(&zip, apk, 0)) {
    snprintf(err, errn, "Could not open the APK as a zip file (%s). Is it the full download from Game Jolt?",
             mz_zip_get_error_string(mz_zip_get_last_error(&zip)));
    return -1;
  }
  int total = (int)mz_zip_reader_get_num_files(&zip);
  char lib_dir[1200], asset_dir[1200], marker[1200];
  snprintf(lib_dir, sizeof(lib_dir), "%s/lib", game_dir);
  snprintf(asset_dir, sizeof(asset_dir), "%s/assets", game_dir);
  snprintf(marker, sizeof(marker), "%s/.extracted", game_dir);
  unlink(marker);
  mkdirs(lib_dir);
  mkdirs(asset_dir);

  int libs_found = 0, assets = 0, have_droid = 0, rc = 0;
  for (int i = 0; i < total; i++) {
    mz_zip_archive_file_stat st;
    if (!mz_zip_reader_file_stat(&zip, (mz_uint)i, &st) || st.m_is_directory) continue;
    const char *name = st.m_filename;
    char dest[1600];
    dest[0] = 0;
    if (!strncmp(name, LIB_PREFIX, strlen(LIB_PREFIX))) {
      const char *base = name + strlen(LIB_PREFIX);
      for (unsigned k = 0; k < sizeof(needed_libs) / sizeof(needed_libs[0]); k++)
        if (!strcmp(base, needed_libs[k])) { snprintf(dest, sizeof(dest), "%s/%s", lib_dir, base); libs_found++; }
    } else if (!strncmp(name, "assets/", 7) && safe_rel(name + 7)) {
      snprintf(dest, sizeof(dest), "%s/%s", game_dir, name);
      char *slash = strrchr(dest, '/');
      if (slash) { *slash = 0; mkdirs(dest); *slash = '/'; }
      assets++;
      if (!strcmp(name, "assets/game.droid")) have_droid = 1;
    }
    if (dest[0]) {
      if (!mz_zip_reader_extract_to_file(&zip, (mz_uint)i, dest, 0)) {
        snprintf(err, errn, "Could not extract %s (%s). Is there enough free space on the iPhone?", name,
                 mz_zip_get_error_string(mz_zip_get_last_error(&zip)));
        rc = -2;
        break;
      }
    }
    if (cb && (i % 16 == 0 || i == total - 1)) cb(ctx, i + 1, total);
  }
  mz_zip_reader_end(&zip);
  if (rc) return rc;

  log_printf("apk: extracted %d of 2 libraries and %d asset files (game.droid %s)", libs_found, assets,
             have_droid ? "found" : "MISSING");
  if (libs_found < 2) {
    snprintf(err, errn, "This APK has no arm64-v8a libyoyo.so / libc++_shared.so. Please download the "
                        "Android (arm64-v8a) build of Sonic Triple Trouble 16-Bit from Game Jolt.");
    return -3;
  }
  if (!have_droid) log_printf("apk: warning: assets/game.droid not found; the game may not start");
  char text[128];
  marker_text(apk, text, sizeof(text));
  FILE *f = fopen(marker, "w");
  if (f) { fputs(text, f); fclose(f); }
  return 0;
}
