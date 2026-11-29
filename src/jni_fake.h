/* jni_fake.h -- fake JNIEnv / JavaVM for the GameMaker runner (jni_fake.c)
 * Copyright (c) 2026 Yello4; derived from stt16bit_nx (c) 2026 BESK
 * Entertainment. MIT license, see LICENSE and THIRD_PARTY_NOTICES.md. */
#ifndef STT_JNI_FAKE_H
#define STT_JNI_FAKE_H
#include <stdint.h>

extern void *fake_vm;  // JavaVM *
extern void *fake_env; // JNIEnv *
extern volatile int jni_quit_requested;
extern int jni_gamepad_added;

// engine natives we call back into (resolved by game.c)
extern void *jni_onGPDeviceAdded, *jni_onGamepadChange;
extern void *jni_dsMapCreate, *jni_dsMapAddString, *jni_dsMapAddInt;

void jni_init(void);
void jni_set_paths(const char *save_dir);
void jni_set_device_name(const char *name);
void jni_set_screen_size(int w, int h);
void *jni_make_string(const char *utf);
void *jni_make_object(const char *label);
void jni_delete_ref(void *ref);
#endif
