/* tramp_stubs.c -- weak stand-ins for trampoline targets that live in the
 * iOS-only parts of the app, so the Linux tests can link abi_tramp.S.
 * Copyright (c) 2026 Yello4. MIT license. */
#include <stdint.h>
#define STUB(n) __attribute__((weak)) uint64_t n(void) { return 0; }
STUB(aa_printf) STUB(aa_fprintf) STUB(aa_dprintf) STUB(aa_fscanf) STUB(aa_syslog)
STUB(aa_android_log_print) STUB(aa_android_log_assert)
STUB(jni_CallObjectMethodV) STUB(jni_CallBooleanMethodV) STUB(jni_CallByteMethodV)
STUB(jni_CallCharMethodV) STUB(jni_CallShortMethodV) STUB(jni_CallIntMethodV)
STUB(jni_CallLongMethodV) STUB(jni_CallFloatMethodV) STUB(jni_CallDoubleMethodV)
STUB(jni_CallVoidMethodV)
STUB(jni_CallStaticObjectMethodV) STUB(jni_CallStaticBooleanMethodV) STUB(jni_CallStaticByteMethodV)
STUB(jni_CallStaticCharMethodV) STUB(jni_CallStaticShortMethodV) STUB(jni_CallStaticIntMethodV)
STUB(jni_CallStaticLongMethodV) STUB(jni_CallStaticFloatMethodV) STUB(jni_CallStaticDoubleMethodV)
STUB(jni_CallStaticVoidMethodV) STUB(jni_NewObjectV)
STUB(jni_CallNonvirtualObjectMethodV) STUB(jni_CallNonvirtualBooleanMethodV)
STUB(jni_CallNonvirtualIntMethodV) STUB(jni_CallNonvirtualLongMethodV)
STUB(jni_CallNonvirtualFloatMethodV) STUB(jni_CallNonvirtualDoubleMethodV)
STUB(jni_CallNonvirtualVoidMethodV)
