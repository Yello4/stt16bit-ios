/* test_jni.c -- calls the fake JNIEnv the way libyoyo.so would (Linux
 * aarch64 == Android calling convention): "...", va_list and jvalue[] forms.
 * Copyright (c) 2026 Yello4. MIT license. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../src/jni_fake.h"
#include "../src/log.h"

static int fails = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

typedef void *(*FindClassFn)(void *, const char *);
typedef void *(*GetMethodIDFn)(void *, void *, const char *, const char *);
typedef int (*CallIntFn)(void *, void *, void *, ...);
typedef int (*CallIntVFn)(void *, void *, void *, va_list);
typedef int (*CallIntAFn)(void *, void *, void *, const uint64_t *);
typedef void *(*NewStringUTFFn)(void *, const char *);
typedef const char *(*GetStringUTFCharsFn)(void *, void *, uint8_t *);
typedef void *(*CallObjFn)(void *, void *, void *, ...);

static void **T(void) { return *(void ***)fake_env; }

static int call_v(void *env, void *cls, void *id, ...) {
  va_list ap; va_start(ap, id);
  int r = ((CallIntVFn)T()[130])(env, cls, id, ap); // CallStaticIntMethodV
  va_end(ap);
  return r;
}

int main(void) {
  log_init(".");
  jni_init();
  void *env = fake_env;
  void *cls = ((FindClassFn)T()[6])(env, "android/media/AudioTrack");
  void *id = ((GetMethodIDFn)T()[113])(env, cls, "write", "([BII)I");
  void *arr = (void *)0x1234;

  // "..." through abi_tramp.S (x3.. registers)
  CHECK(((CallIntFn)T()[129])(env, cls, id, arr, 5, 777) == 777);
  // va_list form
  CHECK(call_v(env, cls, id, arr, 5, 4242) == 4242);
  // jvalue[] form
  uint64_t jv[3] = { (uintptr_t)arr, 5, 31337 };
  CHECK(((CallIntAFn)T()[131])(env, cls, id, jv) == 31337);

  // boolean dispatch with an int argument
  void *gid = ((GetMethodIDFn)T()[113])(env, cls, "GamepadConnected", "(I)Z");
  CHECK(((CallIntFn)T()[117])(env, cls, gid, 0) == 1);
  CHECK(((CallIntFn)T()[117])(env, cls, gid, 3) == 0);

  // strings round trip
  void *s = ((NewStringUTFFn)T()[167])(env, "héllo");
  CHECK(strcmp(((GetStringUTFCharsFn)T()[169])(env, s, NULL), "héllo") == 0);
  CHECK(((int (*)(void *, void *))T()[164])(env, s) == 5); // UTF-16 length

  // object call returning a string
  void *lid = ((GetMethodIDFn)T()[113])(env, cls, "getCurrentLanguage", "()Ljava/lang/String;");
  void *lang = ((CallObjFn)T()[114])(env, cls, lid);
  CHECK(lang && strcmp(((GetStringUTFCharsFn)T()[169])(env, lang, NULL), "en") == 0);

  // an unimplemented slot returns 0 and logs its number
  CHECK(((uint64_t (*)(void))T()[5])() == 0);

  printf("test_jni: %d checks, %d failures\n", checks, fails);
  return fails ? 1 : 0;
}
