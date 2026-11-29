/* abi_tramp.S -- calling-convention bridges between Android (AAPCS64) and
 * Apple arm64 code.
 *
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE.
 *
 * Why this exists: Android follows the standard AAPCS64, where the anonymous
 * ("...") arguments of a variadic call travel in the same registers as named
 * ones (x0-x7, q0-q7) and only spill to the stack when those run out. Apple's
 * arm64 ABI puts every anonymous argument on the stack instead. So when the
 * game calls printf("%d", 5) the 5 sits in x1, but Apple's printf would look
 * for it on the stack.
 *
 * Each trampoline below is what the game actually calls. It saves x0-x7 and
 * q0-q7 into a register save area, builds a standard AAPCS64 va_list
 * (struct { stack, gr_top, vr_top, gr_offs, vr_offs }) over it, and calls a
 * normal (non-variadic) C function with the N named arguments untouched plus
 * a pointer to that va_list as argument N. The C side (aa_format.c,
 * jni_fake.c) reads the variadic arguments with the AAPCS64 rules.
 *
 * Frame layout (224 bytes below the saved fp/lr):
 *   [sp +   0] va_list { stack, gr_top, vr_top, gr_offs, vr_offs }  32 bytes
 *   [sp +  32] q0..q7                                               128 bytes
 *   [sp + 160] x0..x7                                                64 bytes
 */

#ifdef __APPLE__
#define SYM(x) _##x
#define FUNC_TYPE(x)
#define FUNC_SIZE(x)
#else
#define SYM(x) x
#define FUNC_TYPE(x) .type x, %function
#define FUNC_SIZE(x) .size x, .-x
#endif

        .text

.macro VA_TRAMP name, target, n
        .globl \name
        .p2align 2
\name:
        stp     x29, x30, [sp, #-16]!
        mov     x29, sp
        sub     sp, sp, #224
        stp     q0, q1, [sp, #32]
        stp     q2, q3, [sp, #64]
        stp     q4, q5, [sp, #96]
        stp     q6, q7, [sp, #128]
        stp     x0, x1, [sp, #160]
        stp     x2, x3, [sp, #176]
        stp     x4, x5, [sp, #192]
        stp     x6, x7, [sp, #208]
        add     x9, x29, #16            // caller's stack args start here
        str     x9, [sp, #0]            // __stack
        add     x9, sp, #224
        str     x9, [sp, #8]            // __gr_top (end of x save area)
        add     x9, sp, #160
        str     x9, [sp, #16]           // __vr_top (end of q save area)
        mov     w9, #(-((8 - \n) * 8))
        str     w9, [sp, #24]           // __gr_offs: skip the named args
        mov     w9, #-128
        str     w9, [sp, #28]           // __vr_offs: no named FP args
        mov     x\n, sp                 // argument N = &va_list
        bl      \target
        mov     sp, x29
        ldp     x29, x30, [sp], #16
        ret
.endm

/* ---- libc printf / scanf family ---- */
VA_TRAMP SYM(tramp_printf),              SYM(aa_printf),              1
VA_TRAMP SYM(tramp_fprintf),             SYM(aa_fprintf),             2
VA_TRAMP SYM(tramp_sprintf),             SYM(aa_sprintf),             2
VA_TRAMP SYM(tramp_snprintf),            SYM(aa_snprintf),            3
VA_TRAMP SYM(tramp_asprintf),            SYM(aa_asprintf),            2
VA_TRAMP SYM(tramp_dprintf),             SYM(aa_dprintf),             2
VA_TRAMP SYM(tramp_swprintf),            SYM(aa_swprintf),            3
VA_TRAMP SYM(tramp_sscanf),              SYM(aa_sscanf),              2
VA_TRAMP SYM(tramp_fscanf),              SYM(aa_fscanf),              2
VA_TRAMP SYM(tramp_syslog),              SYM(aa_syslog),              2
VA_TRAMP SYM(tramp_android_log_print),   SYM(aa_android_log_print),   3
VA_TRAMP SYM(tramp_android_log_assert),  SYM(aa_android_log_assert),  3
VA_TRAMP SYM(tramp_snprintf_chk),        SYM(aa_snprintf_chk),        5
VA_TRAMP SYM(tramp_sprintf_chk),         SYM(aa_sprintf_chk),         4

/* ---- JNI Call<Type>Method(env, obj, methodID, ...) ---- */
VA_TRAMP SYM(tramp_CallObjectMethod),   SYM(jni_CallObjectMethodV),   3
VA_TRAMP SYM(tramp_CallBooleanMethod),  SYM(jni_CallBooleanMethodV),  3
VA_TRAMP SYM(tramp_CallByteMethod),     SYM(jni_CallByteMethodV),     3
VA_TRAMP SYM(tramp_CallCharMethod),     SYM(jni_CallCharMethodV),     3
VA_TRAMP SYM(tramp_CallShortMethod),    SYM(jni_CallShortMethodV),    3
VA_TRAMP SYM(tramp_CallIntMethod),      SYM(jni_CallIntMethodV),      3
VA_TRAMP SYM(tramp_CallLongMethod),     SYM(jni_CallLongMethodV),     3
VA_TRAMP SYM(tramp_CallFloatMethod),    SYM(jni_CallFloatMethodV),    3
VA_TRAMP SYM(tramp_CallDoubleMethod),   SYM(jni_CallDoubleMethodV),   3
VA_TRAMP SYM(tramp_CallVoidMethod),     SYM(jni_CallVoidMethodV),     3

/* ---- JNI CallStatic<Type>Method(env, cls, methodID, ...) ---- */
VA_TRAMP SYM(tramp_CallStaticObjectMethod),   SYM(jni_CallStaticObjectMethodV),   3
VA_TRAMP SYM(tramp_CallStaticBooleanMethod),  SYM(jni_CallStaticBooleanMethodV),  3
VA_TRAMP SYM(tramp_CallStaticByteMethod),     SYM(jni_CallStaticByteMethodV),     3
VA_TRAMP SYM(tramp_CallStaticCharMethod),     SYM(jni_CallStaticCharMethodV),     3
VA_TRAMP SYM(tramp_CallStaticShortMethod),    SYM(jni_CallStaticShortMethodV),    3
VA_TRAMP SYM(tramp_CallStaticIntMethod),      SYM(jni_CallStaticIntMethodV),      3
VA_TRAMP SYM(tramp_CallStaticLongMethod),     SYM(jni_CallStaticLongMethodV),     3
VA_TRAMP SYM(tramp_CallStaticFloatMethod),    SYM(jni_CallStaticFloatMethodV),    3
VA_TRAMP SYM(tramp_CallStaticDoubleMethod),   SYM(jni_CallStaticDoubleMethodV),   3
VA_TRAMP SYM(tramp_CallStaticVoidMethod),     SYM(jni_CallStaticVoidMethodV),     3

/* ---- JNI NewObject(env, cls, methodID, ...) ---- */
VA_TRAMP SYM(tramp_NewObject),          SYM(jni_NewObjectV),          3

/* ---- JNI CallNonvirtual<Type>Method(env, obj, cls, methodID, ...) ---- */
VA_TRAMP SYM(tramp_CallNonvirtualObjectMethod),   SYM(jni_CallNonvirtualObjectMethodV),   4
VA_TRAMP SYM(tramp_CallNonvirtualBooleanMethod),  SYM(jni_CallNonvirtualBooleanMethodV),  4
VA_TRAMP SYM(tramp_CallNonvirtualIntMethod),      SYM(jni_CallNonvirtualIntMethodV),      4
VA_TRAMP SYM(tramp_CallNonvirtualLongMethod),     SYM(jni_CallNonvirtualLongMethodV),     4
VA_TRAMP SYM(tramp_CallNonvirtualFloatMethod),    SYM(jni_CallNonvirtualFloatMethodV),    4
VA_TRAMP SYM(tramp_CallNonvirtualDoubleMethod),   SYM(jni_CallNonvirtualDoubleMethodV),   4
VA_TRAMP SYM(tramp_CallNonvirtualVoidMethod),     SYM(jni_CallNonvirtualVoidMethodV),     4

/* ---- static TLSDESC resolver: x0 = descriptor; return its offset word.
 * (TLSDESC resolvers must preserve every register except x0.) ---- */
        .globl SYM(so_tlsdesc_static)
        .p2align 2
SYM(so_tlsdesc_static):
        ldr     x0, [x0, #8]
        ret

/* ---- iOS 26 (TXM) JIT requests, StikDebug "universal" protocol ----
 * x16 = 1: prepare region (x0 = address or 0, x1 = length) -> x0 = RX address
 * x16 = 0: detach the debugger
 * Only call these while a debugger running the universal script is attached
 * (jit.c checks); with nothing attached the SIGTRAP handler in log.c skips
 * the brk and returns 0 so the app can show an error instead of dying. */
        .globl SYM(jit26_prepare_region)
        .p2align 2
SYM(jit26_prepare_region):
        mov     x16, #1
        brk     #0xf00d
        ret

        .globl SYM(jit26_detach)
        .p2align 2
SYM(jit26_detach):
        mov     x16, #0
        brk     #0xf00d
        ret

#ifndef __APPLE__
        .section .note.GNU-stack,"",%progbits
#endif
