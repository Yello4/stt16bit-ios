/* jni_fake.c -- a small fake JNIEnv / JavaVM for the GameMaker runner
 *
 * Copyright (c) 2026 BESK Entertainment (stt16bit_nx jni_fake.c)
 * Copyright (c) 2026 Yello4 (iOS port: common argument reader, GameMaker-only)
 * This software may be modified and distributed under the terms of the MIT
 * license. See LICENSE and THIRD_PARTY_NOTICES.md.
 *
 * libyoyo.so talks to its Java side (RunnerJNILib, RunnerActivity...) only
 * through JNI. We answer FindClass / GetMethodID with fake handles and
 * dispatch Call*Method by the Java method's name.
 *
 * Arguments: JNI has three flavours of every Call*Method -- "..." (variadic),
 * "V" (va_list) and "A" (jvalue array). On iOS the variadic one arrives
 * through abi_tramp.S, which turns it into the same AAPCS64 va_list the "V"
 * flavour gets from the game, so both share one reader; the "A" flavour reads
 * 8-byte jvalues. The JArgs reader below hides which one is in use.
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aa_format.h"
#include "jni_fake.h"
#include "libc_shim.h"
#include "log.h"

#define JNI_OK 0
#define JNI_VERSION_1_6 0x00010006

// ---------------------------------------------------------------------------
// fake object model
// ---------------------------------------------------------------------------

enum { TAG_OBJECT = 0x4f424a31, TAG_STRING = 0x53545231, TAG_OBJARR = 0x4f415231,
       TAG_PRIARR = 0x50415231, TAG_ID = 0x4d494431, TAG_CLASS = 0x434c5331 };

typedef struct { uint32_t tag; char label[96]; } FakeObject;
typedef struct { uint32_t tag; char *utf; } FakeString;
typedef struct { uint32_t tag; int len; void **items; } FakeObjArray;
typedef struct { uint32_t tag; int len; int elem_size; void *data; } FakePriArray;
typedef struct { uint32_t tag; char name[96]; char cls[96]; char sig[128]; } FakeID;

volatile int jni_quit_requested = 0;
int jni_gamepad_added = 0;
void *jni_onGPDeviceAdded = NULL, *jni_onGamepadChange = NULL;
void *jni_dsMapCreate = NULL, *jni_dsMapAddString = NULL, *jni_dsMapAddInt = NULL;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_save_dir[1024] = ".";
static char g_device_name[64] = "iPhone";

void jni_set_paths(const char *save_dir) { snprintf(g_save_dir, sizeof(g_save_dir), "%s", save_dir); }
static int g_screen_w = 1280, g_screen_h = 720;
void jni_set_screen_size(int w, int h) { g_screen_w = w; g_screen_h = h; }
void jni_set_device_name(const char *name) { snprintf(g_device_name, sizeof(g_device_name), "%s", name); }

// local reference registry: things we create for the game are freed when it
// deletes them or pops the frame
#define MAX_LOCALS 32768
#define MAX_FRAMES 128
static void *locals[MAX_LOCALS];
static int locals_top = 0;
static int frames[MAX_FRAMES];
static int frame_top = 0;

static void *reg_local(void *ref) {
  if (!ref) return ref;
  pthread_mutex_lock(&g_lock);
  if (locals_top < MAX_LOCALS) locals[locals_top++] = ref;
  pthread_mutex_unlock(&g_lock);
  return ref;
}

static void free_ref(void *ref) {
  if (!ref) return;
  switch (*(uint32_t *)ref) {
    case TAG_STRING: { FakeString *s = ref; free(s->utf); s->tag = 0; free(s); break; }
    case TAG_PRIARR: { FakePriArray *a = ref; free(a->data); a->tag = 0; free(a); break; }
    case TAG_OBJARR: { FakeObjArray *a = ref; free(a->items); a->tag = 0; free(a); break; }
    case TAG_OBJECT: ((FakeObject *)ref)->tag = 0; free(ref); break;
    default: break; // classes and ids are pooled
  }
}

static void delete_local(void *ref) {
  if (!ref) return;
  pthread_mutex_lock(&g_lock);
  for (int i = locals_top - 1; i >= 0; i--) {
    if (locals[i] == ref) { locals[i] = locals[--locals_top]; free_ref(ref); break; }
  }
  pthread_mutex_unlock(&g_lock);
}

void *jni_make_object(const char *label) {
  FakeObject *o = calloc(1, sizeof(*o));
  o->tag = TAG_OBJECT;
  if (label) snprintf(o->label, sizeof(o->label), "%s", label);
  return reg_local(o);
}
void *jni_make_string(const char *utf) {
  FakeString *s = calloc(1, sizeof(*s));
  s->tag = TAG_STRING;
  s->utf = strdup(utf ? utf : "");
  return reg_local(s);
}
static void *make_pri_array(void *data, int len, int esz) {
  FakePriArray *a = calloc(1, sizeof(*a));
  a->tag = TAG_PRIARR; a->len = len; a->elem_size = esz; a->data = data;
  return reg_local(a);
}
void jni_delete_ref(void *ref) { delete_local(ref); }

static const char *str_of(void *j) {
  FakeString *s = j;
  return (s && s->tag == TAG_STRING) ? s->utf : "";
}

// classes and method ids (pooled, never freed)
#define MAX_CLASSES 256
static FakeObject class_pool[MAX_CLASSES];
static int class_count = 0;
static void *get_class(const char *name) {
  if (!name) name = "";
  pthread_mutex_lock(&g_lock);
  for (int i = 0; i < class_count; i++)
    if (!strcmp(class_pool[i].label, name)) { pthread_mutex_unlock(&g_lock); return &class_pool[i]; }
  FakeObject *c = &class_pool[class_count < MAX_CLASSES ? class_count++ : 0];
  c->tag = TAG_CLASS;
  snprintf(c->label, sizeof(c->label), "%s", name);
  pthread_mutex_unlock(&g_lock);
  return c;
}
static FakeObject g_classloader = { TAG_CLASS, "java/lang/ClassLoader#instance" };

#define MAX_IDS 1024
static FakeID id_pool[MAX_IDS];
static int id_count = 0;
static FakeID *get_id(const char *cls, const char *name, const char *sig) {
  cls = cls ? cls : ""; name = name ? name : ""; sig = sig ? sig : "";
  pthread_mutex_lock(&g_lock);
  for (int i = 0; i < id_count; i++)
    if (!strcmp(id_pool[i].name, name) && !strcmp(id_pool[i].cls, cls) && !strcmp(id_pool[i].sig, sig)) {
      pthread_mutex_unlock(&g_lock);
      return &id_pool[i];
    }
  FakeID *id = &id_pool[id_count < MAX_IDS ? id_count++ : 0];
  id->tag = TAG_ID;
  snprintf(id->name, sizeof(id->name), "%s", name);
  snprintf(id->cls, sizeof(id->cls), "%s", cls);
  snprintf(id->sig, sizeof(id->sig), "%s", sig);
  pthread_mutex_unlock(&g_lock);
  log_printf("JNI: id %s.%s %s", cls, name, sig);
  return id;
}

// ---------------------------------------------------------------------------
// common argument reader
// ---------------------------------------------------------------------------

typedef struct { aa_va_list *va; const uint64_t *jv; int i; } JArgs;

static uint64_t ja_word(JArgs *a) { return a->jv ? a->jv[a->i++] : aa_va_gp(a->va); }
static int ja_int(JArgs *a) { return (int)(uint32_t)ja_word(a); }
__attribute__((unused)) static int ja_bool(JArgs *a) { return (int)(ja_word(a) & 0xff); }
static void *ja_obj(JArgs *a) { return (void *)(uintptr_t)ja_word(a); }
static const char *ja_str(JArgs *a) { return str_of(ja_obj(a)); }
__attribute__((unused)) static double ja_double(JArgs *a) {
  if (a->jv) { double d; memcpy(&d, &a->jv[a->i++], 8); return d; }
  return aa_va_double(a->va);
}
__attribute__((unused)) static float ja_float(JArgs *a) {
  if (a->jv) { float f; memcpy(&f, &a->jv[a->i++], 4); return f; } // jvalue.f: low 4 bytes
  return (float)aa_va_double(a->va); // floats are promoted to double in "..."/va_list
}

// ---------------------------------------------------------------------------
// method dispatch by name (GameMaker RunnerJNILib & friends)
// ---------------------------------------------------------------------------

typedef void (*onGPDeviceAddedFn)(void *env, void *thiz, int id, void *name, void *desc, int product,
                                  int vendor, int axes, int64_t hats, int64_t buttons); // 9th/10th: 8-byte stack slots
typedef void (*onGamepadChangeFn)(void *env, void *thiz);

static void announce_gamepad(void) {
  if (jni_gamepad_added || !jni_onGPDeviceAdded) return;
  void *n = jni_make_string("iPhone Controller");
  void *d = jni_make_string("iPhone Controller");
  ((onGPDeviceAddedFn)jni_onGPDeviceAdded)(fake_env, NULL, 0, n, d, 0x028e, 0x045e, 6, 1, 0xffffffffLL);
  jni_delete_ref(n);
  jni_delete_ref(d);
  if (jni_onGamepadChange) ((onGamepadChangeFn)jni_onGamepadChange)(fake_env, NULL);
  jni_gamepad_added = 1;
  log_printf("JNI: announced gamepad 0 to the engine");
}

static int unhandled(const char *kind, const FakeID *id) {
  log_printf("JNI: %s %s.%s %s UNHANDLED", kind, id->cls, id->name, id->sig);
  return 0;
}

static int64_t call_int(const FakeID *id, JArgs *a) {
  const char *n = id->name;
  if (!strcmp(n, "getDPI") || !strcmp(n, "GetDPI")) return 326;
  if (!strcmp(n, "getDeviceMaxAudioInstances")) return 24;
  if (!strcmp(n, "GamepadsCount")) return 1;
  if (!strcmp(n, "GamepadGMLMapping") || !strcmp(n, "ShowQuestion") || !strcmp(n, "HasVsyncHandler") ||
      !strcmp(n, "VirtualKeyboardGetHeight") || !strcmp(n, "PushGetLocalNotification") ||
      !strcmp(n, "DynamicAssetExists") || !strcmp(n, "GetDefaultFrameBuffer") || !strcmp(n, "checkPermission") ||
      !strcmp(n, "CheckPermission") || !strcmp(n, "checkCallingOrSelfPermission"))
    return 0;
  if (!strcmp(n, "isNetworkConnected") || !strcmp(n, "UsingGL2") || !strcmp(n, "initGLFuncs")) return 1;
  if (!strcmp(n, "getMinBufferSize")) return 4096;
  if (!strcmp(n, "getGuiWidth") || !strcmp(n, "getScreenWidth") || !strcmp(n, "GetScreenWidth")) return g_screen_w;
  if (!strcmp(n, "getGuiHeight") || !strcmp(n, "getScreenHeight") || !strcmp(n, "GetScreenHeight")) return g_screen_h;
  if (!strcmp(n, "write")) { (void)ja_obj(a); (void)ja_int(a); return ja_int(a); }
  if (!strcmp(n, "OsGetInfo")) {
    if (!jni_dsMapCreate || !jni_dsMapAddString || !jni_dsMapAddInt) { log_printf("JNI: OsGetInfo: ds_map helpers missing"); return -1; }
    int (*mk)(void *, void *) = jni_dsMapCreate;
    void (*adds)(void *, void *, int, void *, void *) = jni_dsMapAddString;
    void (*addi)(void *, void *, int, void *, int) = jni_dsMapAddInt;
    int map = mk(fake_env, NULL);
    adds(fake_env, NULL, map, jni_make_string("os"), jni_make_string("android"));
    adds(fake_env, NULL, map, jni_make_string("version"), jni_make_string("10"));
    addi(fake_env, NULL, map, jni_make_string("sdk_int"), 29);
    adds(fake_env, NULL, map, jni_make_string("device"), jni_make_string(g_device_name));
    adds(fake_env, NULL, map, jni_make_string("model"), jni_make_string(g_device_name));
    adds(fake_env, NULL, map, jni_make_string("manufacturer"), jni_make_string("Apple"));
    log_printf("JNI: OsGetInfo -> ds_map %d", map);
    return map;
  }
  return unhandled("int", id);
}

static int call_bool(const FakeID *id, JArgs *a) {
  const char *n = id->name;
  if (!strcmp(n, "GamepadConnected")) return ja_int(a) == 0;
  if (!strcmp(n, "restrictOrientation") || !strcmp(n, "setupOrientation") || !strcmp(n, "isNetworkConnected")) return 1;
  if (!strcmp(n, "hasSystemFeature") || !strcmp(n, "PlayingMP3") || !strcmp(n, "VirtualKeyboardGetStatus") ||
      !strcmp(n, "openURL") || !strcmp(n, "isTablet"))
    return 0;
  return unhandled("bool", id);
}

static float call_float(const FakeID *id, JArgs *a) { (void)a; unhandled("float", id); return 0.0f; }
static double call_double(const FakeID *id, JArgs *a) { (void)a; unhandled("double", id); return 0.0; }
static int64_t call_long(const FakeID *id, JArgs *a) { (void)a; return unhandled("long", id); }

static void *call_object(const FakeID *id, JArgs *a) {
  const char *n = id->name;
  if (!strcmp(n, "loadClass")) return get_class(ja_str(a));
  if (!strcmp(n, "getClassLoader")) return &g_classloader;
  if (!strcmp(n, "getCurrentLanguage") || !strcmp(n, "getLanguage") || !strcmp(n, "getDeviceLanguage") ||
      !strcmp(n, "GetLocale"))
    return jni_make_string("en");
  if (!strcmp(n, "getDefault")) return jni_make_object("java/util/Locale");
  if (!strcmp(n, "getCountry") || !strcmp(n, "getDeviceCountry")) return jni_make_string("US");
  if (!strcmp(n, "getWritablePath") || !strcmp(n, "getAbsolutePath") || !strcmp(n, "getPath")) {
    char p[1100];
    snprintf(p, sizeof(p), "%s/", g_save_dir);
    return jni_make_string(p);
  }
  if (!strcmp(n, "getPackageName") || !strcmp(n, "GetAppID")) return jni_make_string("com.noahncopeland.game");
  if (!strcmp(n, "getDeviceModel")) return jni_make_string(g_device_name);
  if (!strcmp(n, "getVersion")) return jni_make_string("1.2.8");
  if (!strcmp(n, "GetUDID")) return jni_make_string("0123456789abcdef");
  if (!strcmp(n, "GetSaveFileName")) return jni_make_string("save.dat");
  if (!strcmp(n, "GamepadDescription")) return ja_int(a) == 0 ? jni_make_string("iPhone Controller") : NULL;
  if (!strcmp(n, "getAssets") || !strcmp(n, "GetAssetManager")) return jni_make_object("android/content/res/AssetManager");
  if (!strcmp(n, "getFilesDir") || !strcmp(n, "getCacheDir") || !strcmp(n, "getExternalFilesDir"))
    return jni_make_object("java/io/File");
  if (!strcmp(n, "getPackageManager")) return jni_make_object("android/content/pm/PackageManager");
  if (!strcmp(n, "getPackageInfo")) return jni_make_object("android/content/pm/PackageInfo");
  if (!strcmp(n, "getSystemService")) return jni_make_object("SystemService");
  if (!strcmp(n, "getApplicationContext") || !strcmp(n, "GetApplicationContext")) return jni_make_object("android/content/Context");
  if (!strcmp(n, "LoadDynamicAsset") || !strcmp(n, "CallExtensionFunction") || !strcmp(n, "EnumerateCertificates") ||
      !strcmp(n, "cloudStringSave") || !strcmp(n, "cloudSynchronise"))
    return NULL;
  unhandled("object", id);
  return NULL;
}

static void call_void(const FakeID *id, JArgs *a) {
  const char *n = id->name;
  (void)a;
  if (!strcmp(n, "EnumerateGamepadDevices")) { announce_gamepad(); return; }
  if (!strcmp(n, "terminateProcess") || !strcmp(n, "finish") || !strcmp(n, "exitGame") || !strcmp(n, "ExitApplication") ||
      !strcmp(n, "EndApplication")) {
    log_printf("JNI: game asked to quit (%s)", n);
    jni_quit_requested = 1;
    return;
  }
  static const char *noops[] = {
    "ClearGamepads", "analyticsEvent", "analyticsEventExt", "cloudStringSave", "cloudSynchronise",
    "RequestPermission", "MoveTaskToBack", "DumpUsedMemory", "PushLocalNotification",
    "PushCancelLocalNotification", "WaitForVsync", "VirtualKeyboardToggle", "OnKeyboardStringSet",
    "setSystemUIVisibilityFlags", "ShowMessage", "ShowMessageAsync", "InputStringAsync",
    "ShowQuestionAsync", "ShowLogin", "play", "stop", "release", "PlayMP3", "StopMP3", "PauseMP3",
    "ResumeMP3", "SetMP3Volume", "LeaveRating", "HttpGet", "HttpPost", "HttpRequest",
    "restrictOrientation", "setupOrientation", "RestrictOrientation", "hideSplash", "showSplash",
    "powersaveEnable", "vibrate", "setKeepScreenOn", "OpenURL", "SetThreadPriority", NULL };
  for (int i = 0; noops[i]; i++) if (!strcmp(n, noops[i])) return;
  unhandled("void", id);
}

// ---------------------------------------------------------------------------
// Call*Method entry points (V = AAPCS64 va_list, A = jvalue array)
// ---------------------------------------------------------------------------

#define VA(va) { (va), NULL, 0 }
#define AR(jv) { NULL, (const uint64_t *)(jv), 0 }

#define DEFINE_CALLS(Type, ret_t, expr)                                                               \
  ret_t jni_Call##Type##MethodV(void *env, void *obj, FakeID *id, aa_va_list *va) {                   \
    (void)env; (void)obj; JArgs a = VA(va); return expr; }                                           \
  static ret_t jni_Call##Type##MethodA(void *env, void *obj, FakeID *id, const void *jv) {           \
    (void)env; (void)obj; JArgs a = AR(jv); return expr; }                                           \
  ret_t jni_CallStatic##Type##MethodV(void *env, void *cls, FakeID *id, aa_va_list *va) {             \
    (void)env; (void)cls; JArgs a = VA(va); return expr; }                                           \
  static ret_t jni_CallStatic##Type##MethodA(void *env, void *cls, FakeID *id, const void *jv) {     \
    (void)env; (void)cls; JArgs a = AR(jv); return expr; }

DEFINE_CALLS(Object, void *, call_object(id, &a))
DEFINE_CALLS(Boolean, int, call_bool(id, &a))
DEFINE_CALLS(Byte, int, (int)(int8_t)call_int(id, &a))
DEFINE_CALLS(Char, int, (int)(uint16_t)call_int(id, &a))
DEFINE_CALLS(Short, int, (int)(int16_t)call_int(id, &a))
DEFINE_CALLS(Int, int, (int)call_int(id, &a))
DEFINE_CALLS(Long, int64_t, call_long(id, &a))
DEFINE_CALLS(Float, float, call_float(id, &a))
DEFINE_CALLS(Double, double, call_double(id, &a))

void jni_CallVoidMethodV(void *env, void *obj, FakeID *id, aa_va_list *va) { (void)env; (void)obj; JArgs a = VA(va); call_void(id, &a); }
static void jni_CallVoidMethodA(void *env, void *obj, FakeID *id, const void *jv) { (void)env; (void)obj; JArgs a = AR(jv); call_void(id, &a); }
void jni_CallStaticVoidMethodV(void *env, void *cls, FakeID *id, aa_va_list *va) { (void)env; (void)cls; JArgs a = VA(va); call_void(id, &a); }
static void jni_CallStaticVoidMethodA(void *env, void *cls, FakeID *id, const void *jv) { (void)env; (void)cls; JArgs a = AR(jv); call_void(id, &a); }

// Nonvirtual: (env, obj, cls, id, ...)
#define DEFINE_NONVIRT(Type, ret_t, expr) \
  ret_t jni_CallNonvirtual##Type##MethodV(void *env, void *obj, void *cls, FakeID *id, aa_va_list *va) { \
    (void)env; (void)obj; (void)cls; JArgs a = VA(va); return expr; }
DEFINE_NONVIRT(Object, void *, call_object(id, &a))
DEFINE_NONVIRT(Boolean, int, call_bool(id, &a))
DEFINE_NONVIRT(Int, int, (int)call_int(id, &a))
DEFINE_NONVIRT(Long, int64_t, call_long(id, &a))
DEFINE_NONVIRT(Float, float, call_float(id, &a))
DEFINE_NONVIRT(Double, double, call_double(id, &a))
void jni_CallNonvirtualVoidMethodV(void *env, void *obj, void *cls, FakeID *id, aa_va_list *va) {
  (void)env; (void)obj; (void)cls; JArgs a = VA(va); call_void(id, &a);
}

void *jni_NewObjectV(void *env, void *cls, FakeID *id, aa_va_list *va) {
  (void)env; (void)id; (void)va;
  FakeObject *c = cls;
  return jni_make_object(c && c->tag == TAG_CLASS ? c->label : "object");
}
static void *jni_NewObjectA(void *env, void *cls, FakeID *id, const void *jv) { (void)jv; return jni_NewObjectV(env, cls, id, NULL); }
static void *jni_AllocObject(void *env, void *cls) { return jni_NewObjectV(env, cls, NULL, NULL); }

// ---------------------------------------------------------------------------
// fields
// ---------------------------------------------------------------------------

static void *j_GetObjectField(void *env, void *obj, FakeID *f) {
  (void)env; (void)obj;
  if (!strcmp(f->name, "versionName")) return jni_make_string("1.2.8");
  log_printf("JNI: GetObjectField %s UNHANDLED", f->name);
  return NULL;
}
static int j_GetIntField(void *env, void *obj, FakeID *f) {
  (void)env; (void)obj;
  if (!strcmp(f->name, "versionCode")) return 128;
  log_printf("JNI: GetIntField %s UNHANDLED", f->name);
  return 0;
}
static void *j_GetStaticObjectField(void *env, void *cls, FakeID *f) {
  (void)env; (void)cls;
  if (!strcmp(f->name, "MODEL") || !strcmp(f->name, "PRODUCT") || !strcmp(f->name, "DEVICE")) return jni_make_string(g_device_name);
  if (!strcmp(f->name, "MANUFACTURER") || !strcmp(f->name, "BRAND")) return jni_make_string("Apple");
  if (!strcmp(f->name, "ms_context")) return jni_make_object("android/content/Context");
  log_printf("JNI: GetStaticObjectField %s UNHANDLED", f->name);
  return NULL;
}
static int j_GetStaticIntField(void *env, void *cls, FakeID *f) {
  (void)env; (void)cls;
  if (!strcmp(f->name, "SDK_INT")) return 29;
  log_printf("JNI: GetStaticIntField %s UNHANDLED", f->name);
  return 0;
}
static int64_t j_zero(void) { return 0; }
static void j_set_field_ignored(void *env, void *obj, FakeID *f, uint64_t v) { (void)env; (void)obj; (void)v; log_printf("JNI: Set*Field %s ignored", f ? f->name : "?"); }

// ---------------------------------------------------------------------------
// misc JNIEnv functions
// ---------------------------------------------------------------------------

static int j_GetVersion(void *env) { (void)env; return JNI_VERSION_1_6; }
static void *j_FindClass(void *env, const char *name) { (void)env; return get_class(name); }
static void *j_GetSuperclass(void *env, void *cls) { (void)env; (void)cls; return get_class("java/lang/Object"); }
static int j_IsAssignableFrom(void *env, void *a, void *b) { (void)env; (void)a; (void)b; return 1; }
static void *j_GetObjectClass(void *env, void *obj) {
  (void)env;
  FakeObject *o = obj;
  if (o && o->tag == TAG_OBJECT) return get_class(o->label);
  if (o && o->tag == TAG_STRING) return get_class("java/lang/String");
  return get_class("java/lang/Object");
}
static int j_IsInstanceOf(void *env, void *obj, void *cls) { (void)env; (void)obj; (void)cls; return 1; }
static void *j_GetMethodID(void *env, void *cls, const char *name, const char *sig) {
  (void)env;
  FakeObject *c = cls;
  return get_id(c && c->tag == TAG_CLASS ? c->label : "?", name, sig);
}
static void *j_NewGlobalRef(void *env, void *obj) {
  (void)env;
  pthread_mutex_lock(&g_lock);
  for (int i = locals_top - 1; i >= 0; i--)
    if (locals[i] == obj) { locals[i] = locals[--locals_top]; break; } // global now: never auto-freed
  pthread_mutex_unlock(&g_lock);
  return obj;
}
static void j_DeleteGlobalRef(void *env, void *obj) { (void)env; (void)obj; /* leak rather than risk a double free */ }
static void j_DeleteLocalRef(void *env, void *obj) { (void)env; delete_local(obj); }
static void *j_NewLocalRef(void *env, void *obj) { (void)env; return obj; }
static int j_IsSameObject(void *env, void *a, void *b) { (void)env; return a == b; }
static int j_EnsureLocalCapacity(void *env, int n) { (void)env; (void)n; return 0; }
static int j_PushLocalFrame(void *env, int n) {
  (void)env; (void)n;
  pthread_mutex_lock(&g_lock);
  if (frame_top < MAX_FRAMES) frames[frame_top++] = locals_top;
  pthread_mutex_unlock(&g_lock);
  return 0;
}
static void *j_PopLocalFrame(void *env, void *result) {
  (void)env;
  pthread_mutex_lock(&g_lock);
  int mark = frame_top > 0 ? frames[--frame_top] : 0;
  for (int i = mark; i < locals_top; i++) if (locals[i] != result) free_ref(locals[i]);
  locals_top = mark;
  if (result && locals_top < MAX_LOCALS) locals[locals_top++] = result;
  pthread_mutex_unlock(&g_lock);
  return result;
}
static int j_Throw(void *env, void *t) { (void)env; (void)t; log_printf("JNI: Throw"); return 0; }
static int j_ThrowNew(void *env, void *cls, const char *msg) { (void)env; (void)cls; log_printf("JNI: ThrowNew: %s", msg ? msg : ""); return 0; }
static void *j_ExceptionOccurred(void *env) { (void)env; return NULL; }
static void j_void_env(void *env) { (void)env; }
static void j_FatalError(void *env, const char *msg) { (void)env; log_printf("JNI: FatalError: %s", msg ? msg : ""); abort(); }
static int j_ExceptionCheck(void *env) { (void)env; return 0; }
static int j_MonitorEnter(void *env, void *o) { (void)env; (void)o; return 0; }
static int j_RegisterNatives(void *env, void *cls, void *m, int n) { (void)env; (void)cls; (void)m; log_printf("JNI: RegisterNatives (%d methods) ignored", n); return 0; }
static int j_GetJavaVM(void *env, void **vm) { (void)env; *vm = fake_vm; return JNI_OK; }
static int j_GetObjectRefType(void *env, void *o) { (void)env; (void)o; return 1; }

// strings (our strings are UTF-8; Java's UTF-16 API converts)
static uint16_t *u8_to_u16(const char *s, size_t *units) {
  size_t n = strlen(s);
  uint16_t *out = malloc((n + 1) * sizeof(uint16_t));
  size_t u = 0;
  const unsigned char *p = (const unsigned char *)s;
  while (out && *p) {
    uint32_t c = *p++;
    if (c >= 0xf0 && p[0] && p[1] && p[2]) { c = ((c & 7) << 18) | ((p[0] & 63u) << 12) | ((p[1] & 63u) << 6) | (p[2] & 63u); p += 3; }
    else if (c >= 0xe0 && p[0] && p[1]) { c = ((c & 15) << 12) | ((p[0] & 63u) << 6) | (p[1] & 63u); p += 2; }
    else if (c >= 0xc0 && p[0]) { c = ((c & 31) << 6) | (p[0] & 63u); p += 1; }
    if (c < 0x10000) out[u++] = (uint16_t)c;
    else { c -= 0x10000; out[u++] = (uint16_t)(0xd800 + (c >> 10)); out[u++] = (uint16_t)(0xdc00 + (c & 0x3ff)); }
  }
  if (out) out[u] = 0;
  if (units) *units = u;
  return out;
}
static void *j_NewStringUTF(void *env, const char *s) { (void)env; return jni_make_string(s); }
static const char *j_GetStringUTFChars(void *env, void *s, uint8_t *copy) { (void)env; if (copy) *copy = 0; return str_of(s); }
static void j_ReleaseStringUTFChars(void *env, void *s, const char *c) { (void)env; (void)s; (void)c; }
static int j_GetStringUTFLength(void *env, void *s) { (void)env; return (int)strlen(str_of(s)); }
static int j_GetStringLength(void *env, void *s) { (void)env; size_t u = 0; free(u8_to_u16(str_of(s), &u)); return (int)u; }
static const uint16_t *j_GetStringChars(void *env, void *s, uint8_t *copy) { (void)env; if (copy) *copy = 1; return u8_to_u16(str_of(s), NULL); }
static void j_ReleaseStringChars(void *env, void *s, const uint16_t *c) { (void)env; (void)s; free((void *)c); }
static void *j_NewString(void *env, const uint16_t *chars, int len) {
  (void)env;
  char *u8 = malloc((size_t)(len > 0 ? len : 0) * 4 + 1);
  size_t o = 0;
  for (int i = 0; u8 && i < len; i++) {
    uint32_t c = chars[i];
    if (c >= 0xd800 && c <= 0xdbff && i + 1 < len) c = 0x10000 + ((c - 0xd800) << 10) + (chars[++i] - 0xdc00u);
    if (c < 0x80) u8[o++] = (char)c;
    else if (c < 0x800) { u8[o++] = (char)(0xc0 | (c >> 6)); u8[o++] = (char)(0x80 | (c & 63)); }
    else if (c < 0x10000) { u8[o++] = (char)(0xe0 | (c >> 12)); u8[o++] = (char)(0x80 | ((c >> 6) & 63)); u8[o++] = (char)(0x80 | (c & 63)); }
    else { u8[o++] = (char)(0xf0 | (c >> 18)); u8[o++] = (char)(0x80 | ((c >> 12) & 63)); u8[o++] = (char)(0x80 | ((c >> 6) & 63)); u8[o++] = (char)(0x80 | (c & 63)); }
  }
  if (u8) u8[o] = 0;
  void *r = jni_make_string(u8 ? u8 : "");
  free(u8);
  return r;
}
static void j_GetStringUTFRegion(void *env, void *s, int start, int len, char *buf) {
  (void)env;
  const char *t = str_of(s);
  int sl = (int)strlen(t);
  if (start < 0 || start > sl) return;
  if (start + len > sl) len = sl - start;
  if (len > 0) memcpy(buf, t + start, (size_t)len);
  buf[len > 0 ? len : 0] = 0;
}
static void j_GetStringRegion(void *env, void *s, int start, int len, uint16_t *buf) {
  (void)env;
  size_t u = 0;
  uint16_t *t = u8_to_u16(str_of(s), &u);
  if (t && start >= 0 && len > 0 && (size_t)(start + len) <= u) memcpy(buf, t + start, (size_t)len * 2);
  free(t);
}

// arrays
static int j_GetArrayLength(void *env, void *arr) {
  (void)env;
  FakeObjArray *a = arr;
  return (a && (a->tag == TAG_PRIARR || a->tag == TAG_OBJARR)) ? a->len : 0;
}
static void *new_pri(int len, int esz) { return make_pri_array(calloc(len > 0 ? (size_t)len : 1, (size_t)esz), len, esz); }
static void *j_NewArray1(void *env, int len) { (void)env; return new_pri(len, 1); }
static void *j_NewArray2(void *env, int len) { (void)env; return new_pri(len, 2); }
static void *j_NewArray4(void *env, int len) { (void)env; return new_pri(len, 4); }
static void *j_NewArray8(void *env, int len) { (void)env; return new_pri(len, 8); }
static void *j_GetArrayElements(void *env, void *arr, uint8_t *copy) {
  (void)env; if (copy) *copy = 0;
  FakePriArray *a = arr;
  return (a && a->tag == TAG_PRIARR) ? a->data : NULL;
}
static void j_ReleaseArrayElements(void *env, void *arr, void *e, int mode) { (void)env; (void)arr; (void)e; (void)mode; }
static void j_GetArrayRegion(void *env, void *arr, int start, int len, void *buf) {
  (void)env;
  FakePriArray *a = arr;
  if (a && a->tag == TAG_PRIARR && start >= 0 && len >= 0 && start + len <= a->len)
    memcpy(buf, (char *)a->data + (size_t)start * (size_t)a->elem_size, (size_t)len * (size_t)a->elem_size);
}
static void j_SetArrayRegion(void *env, void *arr, int start, int len, const void *buf) {
  (void)env;
  FakePriArray *a = arr;
  if (a && a->tag == TAG_PRIARR && start >= 0 && len >= 0 && start + len <= a->len)
    memcpy((char *)a->data + (size_t)start * (size_t)a->elem_size, buf, (size_t)len * (size_t)a->elem_size);
}
static void *j_NewObjectArray(void *env, int len, void *cls, void *init) {
  (void)env; (void)cls;
  FakeObjArray *a = calloc(1, sizeof(*a));
  a->tag = TAG_OBJARR;
  a->len = len;
  a->items = calloc(len > 0 ? (size_t)len : 1, sizeof(void *));
  for (int i = 0; i < len; i++) a->items[i] = init;
  return reg_local(a);
}
static void *j_GetObjectArrayElement(void *env, void *arr, int i) {
  (void)env;
  FakeObjArray *a = arr;
  return (a && a->tag == TAG_OBJARR && i >= 0 && i < a->len) ? a->items[i] : NULL;
}
static void j_SetObjectArrayElement(void *env, void *arr, int i, void *v) {
  (void)env;
  FakeObjArray *a = arr;
  if (a && a->tag == TAG_OBJARR && i >= 0 && i < a->len) a->items[i] = v;
}
static void *j_NewDirectByteBuffer(void *env, void *addr, int64_t cap) {
  (void)env;
  FakePriArray *a = calloc(1, sizeof(*a));
  a->tag = TAG_PRIARR; a->len = (int)cap; a->elem_size = 1; a->data = addr;
  return a; // not registered: the memory belongs to the caller
}
static void *j_GetDirectBufferAddress(void *env, void *buf) { (void)env; FakePriArray *a = buf; return (a && a->tag == TAG_PRIARR) ? a->data : NULL; }
static int64_t j_GetDirectBufferCapacity(void *env, void *buf) { (void)env; FakePriArray *a = buf; return (a && a->tag == TAG_PRIARR) ? a->len : -1; }

static uint64_t jni_unimpl(int slot) {
  log_printf("JNI: unimplemented JNIEnv function #%d called (returning 0)", slot);
  return 0;
}
#include "jni_unimpl.inc"

// ---------------------------------------------------------------------------
// tables
// ---------------------------------------------------------------------------

static void *env_table[233];
static void **env_ptr = env_table;
void *fake_env = &env_ptr;

static int vm_DestroyJavaVM(void *vm) { (void)vm; return JNI_OK; }
static int vm_AttachCurrentThread(void *vm, void **env, void *args) { (void)vm; (void)args; if (env) *env = fake_env; return JNI_OK; }
static int vm_DetachCurrentThread(void *vm) { (void)vm; return JNI_OK; }
static int vm_GetEnv(void *vm, void **env, int ver) { (void)vm; (void)ver; if (env) *env = fake_env; return JNI_OK; }
static void *vm_table[8];
static void **vm_ptr = vm_table;
void *fake_vm = &vm_ptr;

// abi_tramp.S
extern char tramp_CallObjectMethod[], tramp_CallBooleanMethod[], tramp_CallByteMethod[], tramp_CallCharMethod[],
    tramp_CallShortMethod[], tramp_CallIntMethod[], tramp_CallLongMethod[], tramp_CallFloatMethod[],
    tramp_CallDoubleMethod[], tramp_CallVoidMethod[], tramp_CallStaticObjectMethod[], tramp_CallStaticBooleanMethod[],
    tramp_CallStaticByteMethod[], tramp_CallStaticCharMethod[], tramp_CallStaticShortMethod[], tramp_CallStaticIntMethod[],
    tramp_CallStaticLongMethod[], tramp_CallStaticFloatMethod[], tramp_CallStaticDoubleMethod[],
    tramp_CallStaticVoidMethod[], tramp_NewObject[], tramp_CallNonvirtualObjectMethod[],
    tramp_CallNonvirtualBooleanMethod[], tramp_CallNonvirtualIntMethod[], tramp_CallNonvirtualLongMethod[],
    tramp_CallNonvirtualFloatMethod[], tramp_CallNonvirtualDoubleMethod[], tramp_CallNonvirtualVoidMethod[];

void jni_init(void) {
  for (int i = 0; i < 233; i++) env_table[i] = jni_unimpl_stubs[i];
  void **t = env_table;
  t[4] = (void *)j_GetVersion;           t[6] = (void *)j_FindClass;
  t[10] = (void *)j_GetSuperclass;       t[11] = (void *)j_IsAssignableFrom;
  t[13] = (void *)j_Throw;               t[14] = (void *)j_ThrowNew;
  t[15] = (void *)j_ExceptionOccurred;   t[16] = (void *)j_void_env;  t[17] = (void *)j_void_env;
  t[18] = (void *)j_FatalError;          t[19] = (void *)j_PushLocalFrame; t[20] = (void *)j_PopLocalFrame;
  t[21] = (void *)j_NewGlobalRef;        t[22] = (void *)j_DeleteGlobalRef; t[23] = (void *)j_DeleteLocalRef;
  t[24] = (void *)j_IsSameObject;        t[25] = (void *)j_NewLocalRef; t[26] = (void *)j_EnsureLocalCapacity;
  t[27] = (void *)jni_AllocObject;       t[28] = (void *)tramp_NewObject; t[29] = (void *)jni_NewObjectV;
  t[30] = (void *)jni_NewObjectA;        t[31] = (void *)j_GetObjectClass; t[32] = (void *)j_IsInstanceOf;
  t[33] = (void *)j_GetMethodID;

#define SET3(base, Type) \
  t[base] = (void *)tramp_Call##Type##Method; t[base + 1] = (void *)jni_Call##Type##MethodV; t[base + 2] = (void *)jni_Call##Type##MethodA;
  SET3(34, Object) SET3(37, Boolean) SET3(40, Byte) SET3(43, Char) SET3(46, Short)
  SET3(49, Int) SET3(52, Long) SET3(55, Float) SET3(58, Double) SET3(61, Void)
#define SETNV(base, Type) t[base] = (void *)tramp_CallNonvirtual##Type##Method; t[base + 1] = (void *)jni_CallNonvirtual##Type##MethodV;
  SETNV(64, Object) SETNV(67, Boolean) SETNV(79, Int) SETNV(82, Long) SETNV(85, Float) SETNV(88, Double) SETNV(91, Void)

  t[94] = (void *)j_GetMethodID; // GetFieldID
  t[95] = (void *)j_GetObjectField;
  for (int i = 96; i <= 103; i++) t[i] = (void *)j_zero; // Get<Prim>Field
  t[100] = (void *)j_GetIntField;
  for (int i = 104; i <= 112; i++) t[i] = (void *)j_set_field_ignored;
  t[113] = (void *)j_GetMethodID; // GetStaticMethodID
#define SETS3(base, Type) \
  t[base] = (void *)tramp_CallStatic##Type##Method; t[base + 1] = (void *)jni_CallStatic##Type##MethodV; t[base + 2] = (void *)jni_CallStatic##Type##MethodA;
  SETS3(114, Object) SETS3(117, Boolean) SETS3(120, Byte) SETS3(123, Char) SETS3(126, Short)
  SETS3(129, Int) SETS3(132, Long) SETS3(135, Float) SETS3(138, Double) SETS3(141, Void)
  t[144] = (void *)j_GetMethodID; // GetStaticFieldID
  t[145] = (void *)j_GetStaticObjectField;
  for (int i = 146; i <= 153; i++) t[i] = (void *)j_zero;
  t[150] = (void *)j_GetStaticIntField;
  for (int i = 154; i <= 162; i++) t[i] = (void *)j_set_field_ignored;
  t[163] = (void *)j_NewString;          t[164] = (void *)j_GetStringLength;
  t[165] = (void *)j_GetStringChars;     t[166] = (void *)j_ReleaseStringChars;
  t[167] = (void *)j_NewStringUTF;       t[168] = (void *)j_GetStringUTFLength;
  t[169] = (void *)j_GetStringUTFChars;  t[170] = (void *)j_ReleaseStringUTFChars;
  t[171] = (void *)j_GetArrayLength;     t[172] = (void *)j_NewObjectArray;
  t[173] = (void *)j_GetObjectArrayElement; t[174] = (void *)j_SetObjectArrayElement;
  t[175] = (void *)j_NewArray1; t[176] = (void *)j_NewArray1; t[177] = (void *)j_NewArray2; t[178] = (void *)j_NewArray2;
  t[179] = (void *)j_NewArray4; t[180] = (void *)j_NewArray8; t[181] = (void *)j_NewArray4; t[182] = (void *)j_NewArray8;
  for (int i = 183; i <= 190; i++) t[i] = (void *)j_GetArrayElements;
  for (int i = 191; i <= 198; i++) t[i] = (void *)j_ReleaseArrayElements;
  for (int i = 199; i <= 206; i++) t[i] = (void *)j_GetArrayRegion;
  for (int i = 207; i <= 214; i++) t[i] = (void *)j_SetArrayRegion;
  t[215] = (void *)j_RegisterNatives;    t[216] = (void *)j_zero;
  t[217] = (void *)j_MonitorEnter;       t[218] = (void *)j_MonitorEnter;
  t[219] = (void *)j_GetJavaVM;          t[220] = (void *)j_GetStringRegion; t[221] = (void *)j_GetStringUTFRegion;
  t[222] = (void *)j_GetArrayElements;   t[223] = (void *)j_ReleaseArrayElements;
  t[224] = (void *)j_GetStringChars;     t[225] = (void *)j_ReleaseStringChars;
  t[226] = (void *)j_NewGlobalRef;       t[227] = (void *)j_DeleteGlobalRef;
  t[228] = (void *)j_ExceptionCheck;     t[229] = (void *)j_NewDirectByteBuffer;
  t[230] = (void *)j_GetDirectBufferAddress; t[231] = (void *)j_GetDirectBufferCapacity;
  t[232] = (void *)j_GetObjectRefType;

  vm_table[3] = (void *)vm_DestroyJavaVM;
  vm_table[4] = (void *)vm_AttachCurrentThread;
  vm_table[5] = (void *)vm_DetachCurrentThread;
  vm_table[6] = (void *)vm_GetEnv;
  vm_table[7] = (void *)vm_AttachCurrentThread; // AttachCurrentThreadAsDaemon
}
