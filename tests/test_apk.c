/* test_apk.c -- builds a FAKE apk (a zip with dummy text files; no game data)
 * and checks apk_extract(): right files out, wrong ABI ignored, path
 * traversal blocked, re-extraction marker. Copyright (c) 2026 Yello4. MIT. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../third_party/miniz/miniz.h"
#include "../src/apk_extract.h"
#include "../src/log.h"

static int fails = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
static int exists(const char *p) { struct stat st; return stat(p, &st) == 0; }
static void add(mz_zip_archive *z, const char *name, const char *text) {
  mz_zip_writer_add_mem(z, name, text, strlen(text), MZ_DEFAULT_COMPRESSION);
}

int main(void) {
  log_init(".");
  system("rm -rf apktest && mkdir -p apktest/docs apktest/game");
  mz_zip_archive z;
  memset(&z, 0, sizeof(z));
  CHECK(mz_zip_writer_init_file(&z, "apktest/docs/fake.apk", 0));
  add(&z, "AndroidManifest.xml", "dummy");
  add(&z, "lib/arm64-v8a/libyoyo.so", "dummy yoyo");
  add(&z, "lib/arm64-v8a/libc++_shared.so", "dummy cxx");
  add(&z, "lib/arm64-v8a/libother.so", "not needed");
  add(&z, "lib/armeabi-v7a/libyoyo.so", "wrong abi");
  add(&z, "assets/game.droid", "dummy droid");
  add(&z, "assets/sub/dir/a.dat", "dummy dat");
  add(&z, "assets/../escape.txt", "must not be written");
  CHECK(mz_zip_writer_finalize_archive(&z));
  mz_zip_writer_end(&z);

  char found[512];
  CHECK(apk_find("apktest/docs", found, sizeof(found)) == 1);
  CHECK(strstr(found, "fake.apk") != NULL);
  CHECK(!apk_is_extracted(found, "apktest/game"));
  char err[512] = "";
  CHECK(apk_extract(found, "apktest/game", NULL, NULL, err, sizeof(err)) == 0);
  CHECK(exists("apktest/game/lib/libyoyo.so"));
  CHECK(exists("apktest/game/lib/libc++_shared.so"));
  CHECK(!exists("apktest/game/lib/libother.so"));
  CHECK(exists("apktest/game/assets/game.droid"));
  CHECK(exists("apktest/game/assets/sub/dir/a.dat"));
  CHECK(!exists("apktest/game/escape.txt") && !exists("apktest/escape.txt"));
  CHECK(apk_is_extracted(found, "apktest/game"));
  FILE *f = fopen("apktest/game/lib/libyoyo.so", "r");
  char buf[32] = ""; if (f) { fgets(buf, sizeof(buf), f); fclose(f); }
  CHECK(strcmp(buf, "dummy yoyo") == 0); // the arm64 one, not armeabi-v7a

  // an APK without arm64 libraries is rejected with a helpful message
  memset(&z, 0, sizeof(z));
  mz_zip_writer_init_file(&z, "apktest/docs/bad.apk", 0);
  add(&z, "lib/armeabi-v7a/libyoyo.so", "wrong abi");
  mz_zip_writer_finalize_archive(&z);
  mz_zip_writer_end(&z);
  CHECK(apk_extract("apktest/docs/bad.apk", "apktest/game2", NULL, NULL, err, sizeof(err)) != 0);
  CHECK(strstr(err, "arm64") != NULL);
  system("rm -rf apktest");
  printf("test_apk: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
