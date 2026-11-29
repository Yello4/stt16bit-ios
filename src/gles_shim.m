/* gles_shim.m -- EGL on top of EAGL (OpenGL ES 3), and GLES entry points
 * that need an ABI or framebuffer fix-up on iOS.
 *
 * Copyright (c) 2026 Yello4. MIT license, see LICENSE.
 *
 * - Android draws into "framebuffer 0" (the window surface). On iOS there is
 *   no default framebuffer: we create one (color renderbuffer backed by the
 *   CAEAGLLayer + depth/stencil) and translate 0 <-> ours in
 *   glBindFramebuffer / glGetIntegerv / glDeleteFramebuffers /
 *   glInvalidateFramebuffer.
 * - GLboolean (1 byte) arguments: Apple's ABI lets the callee assume the
 *   caller zero-extended them to 32 bits; Android's does not. Every GL entry
 *   point with a GLboolean parameter goes through a wrapper that takes a full
 *   32-bit value and masks it.
 * - Functions with more than 8 integer/pointer arguments pass the rest on the
 *   stack: Android gives each one an 8-byte slot, Apple packs 4-byte ints
 *   into 4-byte slots. Wrappers declare those arguments as 64-bit.
 * - eglSwapBuffers presents the renderbuffer.
 */
#import <Foundation/Foundation.h>
#import <OpenGLES/EAGL.h>
#import <OpenGLES/EAGLDrawable.h>
#import <OpenGLES/ES3/gl.h>
#import <OpenGLES/ES3/glext.h>
#import <OpenGLES/ES2/glext.h>
#import <QuartzCore/QuartzCore.h>
#include <dlfcn.h>
#include <string.h>

#include "gles_shim.h"
#include "imports.h"
#include "log.h"

static EAGLContext *g_ctx;
static CAEAGLLayer *g_layer;
static GLuint g_fbo, g_color_rb, g_depth_rb;
static GLint g_width, g_height;
static int g_api = 0;

static int create_buffers(void) {
  if (g_fbo) {
    glDeleteFramebuffers(1, &g_fbo);
    glDeleteRenderbuffers(1, &g_color_rb);
    glDeleteRenderbuffers(1, &g_depth_rb);
  }
  glGenFramebuffers(1, &g_fbo);
  glGenRenderbuffers(1, &g_color_rb);
  glGenRenderbuffers(1, &g_depth_rb);
  glBindFramebuffer(GL_FRAMEBUFFER, g_fbo);
  glBindRenderbuffer(GL_RENDERBUFFER, g_color_rb);
  if (![g_ctx renderbufferStorage:GL_RENDERBUFFER fromDrawable:g_layer]) {
    log_printf("gles: renderbufferStorage:fromDrawable: failed");
    return 0;
  }
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, g_color_rb);
  glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_WIDTH, &g_width);
  glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_HEIGHT, &g_height);
  glBindRenderbuffer(GL_RENDERBUFFER, g_depth_rb);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, g_width, g_height);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g_depth_rb);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, g_depth_rb);
  GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  log_printf("gles: default framebuffer %u (%dx%d), status 0x%x", g_fbo, g_width, g_height, st);
  glViewport(0, 0, g_width, g_height);
  return st == GL_FRAMEBUFFER_COMPLETE;
}

int gles_init(void *layer) {
  g_layer = (__bridge CAEAGLLayer *)layer;
  g_ctx = [[EAGLContext alloc] initWithAPI:kEAGLRenderingAPIOpenGLES3];
  g_api = 3;
  if (!g_ctx) { g_ctx = [[EAGLContext alloc] initWithAPI:kEAGLRenderingAPIOpenGLES2]; g_api = 2; }
  if (!g_ctx || ![EAGLContext setCurrentContext:g_ctx]) { log_printf("gles: could not create an EAGL context"); return 0; }
  log_printf("gles: OpenGL ES %d context: %s / %s / %s", g_api, glGetString(GL_VENDOR), glGetString(GL_RENDERER),
             glGetString(GL_VERSION));
  return create_buffers();
}

void gles_resize(void) { if (g_ctx) create_buffers(); }
int gles_width(void) { return g_width; }
int gles_height(void) { return g_height; }

void gles_present(void) {
  GLint prev = 0;
  glGetIntegerv(GL_RENDERBUFFER_BINDING, &prev);
  glBindRenderbuffer(GL_RENDERBUFFER, g_color_rb);
  [g_ctx presentRenderbuffer:GL_RENDERBUFFER];
  glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)prev);
}

void gles_make_current(void) { if (g_ctx) [EAGLContext setCurrentContext:g_ctx]; }

// ---------------------------------------------------------------------------
// framebuffer 0 remap
// ---------------------------------------------------------------------------

static GLuint g_bound_draw = 0, g_bound_read = 0; // as the game sees them

static void w_glBindFramebuffer(GLenum target, GLuint fb) {
  if (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER) g_bound_draw = fb;
  if (target == GL_FRAMEBUFFER || target == GL_READ_FRAMEBUFFER) g_bound_read = fb;
  glBindFramebuffer(target, fb ? fb : g_fbo);
}
static void w_glGetIntegerv(GLenum pname, GLint *v) {
  glGetIntegerv(pname, v);
  if ((pname == GL_FRAMEBUFFER_BINDING || pname == GL_READ_FRAMEBUFFER_BINDING) && v && (GLuint)*v == g_fbo) *v = 0;
}
static void w_glDeleteFramebuffers(GLsizei n, const GLuint *fbs) {
  for (GLsizei i = 0; i < n; i++) if (fbs[i] && fbs[i] != g_fbo) glDeleteFramebuffers(1, &fbs[i]);
}
static GLenum map_default_attachment(GLenum a) {
  switch (a) {
    case GL_COLOR: return GL_COLOR_ATTACHMENT0;
    case GL_DEPTH: return GL_DEPTH_ATTACHMENT;
    case GL_STENCIL: return GL_STENCIL_ATTACHMENT;
    default: return a;
  }
}
static void w_glInvalidateFramebuffer(GLenum target, GLsizei n, const GLenum *att) {
  GLuint bound = (target == GL_READ_FRAMEBUFFER) ? g_bound_read : g_bound_draw;
  if (bound != 0 || n <= 0 || n > 8) { glInvalidateFramebuffer(target, n, att); return; }
  GLenum m[8];
  for (GLsizei i = 0; i < n; i++) m[i] = map_default_attachment(att[i]);
  glInvalidateFramebuffer(target, n, m);
}
static void w_glDiscardFramebufferEXT(GLenum target, GLsizei n, const GLenum *att) {
  GLuint bound = g_bound_draw;
  if (bound != 0 || n <= 0 || n > 8) { glDiscardFramebufferEXT(target, n, att); return; }
  GLenum m[8];
  for (GLsizei i = 0; i < n; i++) m[i] = map_default_attachment(att[i]);
  glDiscardFramebufferEXT(target, n, m);
}
static void w_glReadBuffer(GLenum src) { glReadBuffer((src == GL_BACK && g_bound_read == 0) ? GL_COLOR_ATTACHMENT0 : src); }
static void w_glDrawBuffers(GLsizei n, const GLenum *bufs) {
  if (g_bound_draw == 0 && n == 1 && bufs && bufs[0] == GL_BACK) { GLenum b = GL_COLOR_ATTACHMENT0; glDrawBuffers(1, &b); return; }
  glDrawBuffers(n, bufs);
}

// ---------------------------------------------------------------------------
// GLboolean arguments (received as full registers, masked here)
// ---------------------------------------------------------------------------

#define B(x) ((GLboolean)(((x) & 0xffu) != 0))
static void w_glColorMask(GLuint r, GLuint g, GLuint b, GLuint a) { glColorMask(B(r), B(g), B(b), B(a)); }
static void w_glDepthMask(GLuint f) { glDepthMask(B(f)); }
static void w_glSampleCoverage(GLfloat v, GLuint inv) { glSampleCoverage(v, B(inv)); }
static void w_glVertexAttribPointer(GLuint i, GLint s, GLenum t, GLuint norm, GLsizei st, const void *p) { glVertexAttribPointer(i, s, t, B(norm), st, p); }
#define UMAT(fn) static void w_##fn(GLint loc, GLsizei n, GLuint tr, const GLfloat *v) { fn(loc, n, B(tr), v); }
UMAT(glUniformMatrix2fv) UMAT(glUniformMatrix3fv) UMAT(glUniformMatrix4fv)
UMAT(glUniformMatrix2x3fv) UMAT(glUniformMatrix3x2fv) UMAT(glUniformMatrix2x4fv)
UMAT(glUniformMatrix4x2fv) UMAT(glUniformMatrix3x4fv) UMAT(glUniformMatrix4x3fv)

// ---------------------------------------------------------------------------
// more than 8 integer/pointer arguments: 64-bit stack slots like Android
// ---------------------------------------------------------------------------

static void w_glTexImage3D(GLenum t, GLint l, GLint ifmt, GLsizei w, GLsizei h, GLsizei d, GLint border, GLenum fmt,
                           int64_t type, int64_t pixels) {
  glTexImage3D(t, l, ifmt, w, h, d, border, fmt, (GLenum)type, (const void *)(intptr_t)pixels);
}
static void w_glTexSubImage3D(GLenum t, GLint l, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d,
                              int64_t fmt, int64_t type, int64_t pixels) {
  glTexSubImage3D(t, l, x, y, z, w, h, d, (GLenum)fmt, (GLenum)type, (const void *)(intptr_t)pixels);
}
static void w_glCompressedTexImage3D(GLenum t, GLint l, GLenum ifmt, GLsizei w, GLsizei h, GLsizei d, GLint border,
                                     GLsizei size, int64_t data) {
  glCompressedTexImage3D(t, l, ifmt, w, h, d, border, size, (const void *)(intptr_t)data);
}
static void w_glCompressedTexSubImage3D(GLenum t, GLint l, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d,
                                        int64_t fmt, int64_t size, int64_t data) {
  glCompressedTexSubImage3D(t, l, x, y, z, w, h, d, (GLenum)fmt, (GLsizei)size, (const void *)(intptr_t)data);
}
static void w_glCopyTexSubImage3D(GLenum t, GLint l, GLint xo, GLint yo, GLint zo, GLint x, GLint y, GLsizei w,
                                  int64_t h) {
  glCopyTexSubImage3D(t, l, xo, yo, zo, x, y, w, (GLsizei)h);
}
static void w_glBlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1,
                                int64_t mask, int64_t filter) {
  glBlitFramebuffer(sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, (GLbitfield)mask, (GLenum)filter);
}
// 9 arguments where the 9th is a pointer: same slot on both ABIs, but wrap anyway
static void w_glTexSubImage2D(GLenum t, GLint l, GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum ty, int64_t px) {
  glTexSubImage2D(t, l, x, y, w, h, f, ty, (const void *)(intptr_t)px);
}
static void w_glTexImage2D(GLenum t, GLint l, GLint ifmt, GLsizei w, GLsizei h, GLint b, GLenum f, GLenum ty, int64_t px) {
  if (w <= 0 || h <= 0) { log_printf("gles: glTexImage2D %dx%d clamped to 1x1", w, h); w = w <= 0 ? 1 : w; h = h <= 0 ? 1 : h; px = 0; }
  glTexImage2D(t, l, ifmt, w, h, b, f, ty, (const void *)(intptr_t)px);
}
static void w_glCompressedTexSubImage2D(GLenum t, GLint l, GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLsizei sz, int64_t d) {
  glCompressedTexSubImage2D(t, l, x, y, w, h, f, sz, (const void *)(intptr_t)d);
}

// shader compile/link logging helps when a log comes back from a phone
static void w_glCompileShader(GLuint s) {
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) { char buf[1024] = ""; glGetShaderInfoLog(s, sizeof(buf), NULL, buf); log_printf("gles: shader %u failed to compile: %s", s, buf); }
}
static void w_glLinkProgram(GLuint p) {
  glLinkProgram(p);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) { char buf[1024] = ""; glGetProgramInfoLog(p, sizeof(buf), NULL, buf); log_printf("gles: program %u failed to link: %s", p, buf); }
}

// ---------------------------------------------------------------------------
// EGL
// ---------------------------------------------------------------------------

typedef int32_t EGLint;
typedef uint32_t EGLBoolean;
typedef void *EGLDisplay, *EGLConfig, *EGLSurface, *EGLContext;
#define EGL_SUCCESS 0x3000
#define EGL_WIDTH 0x3057
#define EGL_HEIGHT 0x3056
#define EGL_CONFIG_ID 0x3028
#define EGL_RED_SIZE 0x3024
#define EGL_GREEN_SIZE 0x3023
#define EGL_BLUE_SIZE 0x3022
#define EGL_ALPHA_SIZE 0x3021
#define EGL_DEPTH_SIZE 0x3025
#define EGL_STENCIL_SIZE 0x3026
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_SURFACE_TYPE 0x3033
#define EGL_NATIVE_VISUAL_ID 0x302E
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define EGL_VENDOR 0x3053
#define EGL_VERSION 0x3054
#define EGL_EXTENSIONS 0x3055
#define EGL_CLIENT_APIS 0x308D

static void *const DISPLAY = (void *)0xE6D1, *const CONFIG = (void *)0xE6C0, *const SURFACE = (void *)0xE65F,
                   *const CONTEXT = (void *)0xE6C7;

static EGLDisplay egl_GetDisplay(void *native) { (void)native; return DISPLAY; }
static EGLBoolean egl_Initialize(EGLDisplay d, EGLint *maj, EGLint *min) { (void)d; if (maj) *maj = 1; if (min) *min = 4; return 1; }
static EGLBoolean egl_Terminate(EGLDisplay d) { (void)d; return 1; }
static EGLBoolean egl_ChooseConfig(EGLDisplay d, const EGLint *attr, EGLConfig *cfgs, EGLint n, EGLint *num) {
  (void)d; (void)attr;
  if (cfgs && n > 0) cfgs[0] = CONFIG;
  if (num) *num = 1;
  return 1;
}
static EGLBoolean egl_GetConfigs(EGLDisplay d, EGLConfig *cfgs, EGLint n, EGLint *num) { return egl_ChooseConfig(d, NULL, cfgs, n, num); }
static EGLBoolean egl_GetConfigAttrib(EGLDisplay d, EGLConfig c, EGLint a, EGLint *v) {
  (void)d; (void)c;
  EGLint r = 0;
  switch (a) {
    case EGL_RED_SIZE: case EGL_GREEN_SIZE: case EGL_BLUE_SIZE: case EGL_ALPHA_SIZE: r = 8; break;
    case EGL_DEPTH_SIZE: r = 24; break;
    case EGL_STENCIL_SIZE: r = 8; break;
    case EGL_RENDERABLE_TYPE: r = 0x4 | 0x40; break; // ES2 | ES3
    case EGL_SURFACE_TYPE: r = 0x4; break;           // window
    case EGL_CONFIG_ID: r = 1; break;
    case EGL_NATIVE_VISUAL_ID: r = 1; break;         // WINDOW_FORMAT_RGBA_8888
    default: r = 0; break;
  }
  if (v) *v = r;
  return 1;
}
static EGLSurface egl_CreateWindowSurface(EGLDisplay d, EGLConfig c, void *win, const EGLint *a) { (void)d; (void)c; (void)win; (void)a; return SURFACE; }
static EGLSurface egl_CreatePbufferSurface(EGLDisplay d, EGLConfig c, const EGLint *a) { (void)d; (void)c; (void)a; return SURFACE; }
static EGLBoolean egl_DestroySurface(EGLDisplay d, EGLSurface s) { (void)d; (void)s; return 1; }
static EGLContext egl_CreateContext(EGLDisplay d, EGLConfig c, EGLContext share, const EGLint *a) { (void)d; (void)c; (void)share; (void)a; return CONTEXT; }
static EGLBoolean egl_DestroyContext(EGLDisplay d, EGLContext c) { (void)d; (void)c; return 1; }
static EGLBoolean egl_MakeCurrent(EGLDisplay d, EGLSurface dr, EGLSurface rd, EGLContext c) { (void)d; (void)dr; (void)rd; if (c) gles_make_current(); return 1; }
static EGLContext egl_GetCurrentContext(void) { return CONTEXT; }
static EGLDisplay egl_GetCurrentDisplay(void) { return DISPLAY; }
static EGLSurface egl_GetCurrentSurface(EGLint which) { (void)which; return SURFACE; }
static EGLBoolean egl_SwapBuffers(EGLDisplay d, EGLSurface s) { (void)d; (void)s; gles_present(); return 1; }
static EGLBoolean egl_SwapInterval(EGLDisplay d, EGLint i) { (void)d; (void)i; return 1; }
static EGLBoolean egl_QuerySurface(EGLDisplay d, EGLSurface s, EGLint a, EGLint *v) {
  (void)d; (void)s;
  if (!v) return 1;
  if (a == EGL_WIDTH) *v = g_width;
  else if (a == EGL_HEIGHT) *v = g_height;
  else *v = 0;
  return 1;
}
static EGLBoolean egl_QueryContext(EGLDisplay d, EGLContext c, EGLint a, EGLint *v) {
  (void)d; (void)c;
  if (v) *v = (a == EGL_CONTEXT_CLIENT_VERSION) ? g_api : 0;
  return 1;
}
static const char *egl_QueryString(EGLDisplay d, EGLint name) {
  (void)d;
  switch (name) {
    case EGL_VENDOR: return "STT16 iOS (EAGL)";
    case EGL_VERSION: return "1.4";
    case EGL_CLIENT_APIS: return "OpenGL_ES";
    default: return "";
  }
}
static EGLint egl_GetError(void) { return EGL_SUCCESS; }
static EGLBoolean egl_BindAPI(uint32_t api) { (void)api; return 1; }
static EGLBoolean egl_true0(void) { return 1; }
static void *egl_GetProcAddress(const char *name) { return (void *)imports_lookup(name); }

// ---------------------------------------------------------------------------
// tables
// ---------------------------------------------------------------------------

#define E(name, fn) { name, (uintptr_t)&(fn) }
const DynLibFunction gles_table[] = {
  E("glBindFramebuffer", w_glBindFramebuffer), E("glGetIntegerv", w_glGetIntegerv),
  E("glDeleteFramebuffers", w_glDeleteFramebuffers), E("glInvalidateFramebuffer", w_glInvalidateFramebuffer),
  E("glDiscardFramebufferEXT", w_glDiscardFramebufferEXT), E("glReadBuffer", w_glReadBuffer),
  E("glDrawBuffers", w_glDrawBuffers),
  E("glColorMask", w_glColorMask), E("glDepthMask", w_glDepthMask), E("glSampleCoverage", w_glSampleCoverage),
  E("glVertexAttribPointer", w_glVertexAttribPointer),
  E("glUniformMatrix2fv", w_glUniformMatrix2fv), E("glUniformMatrix3fv", w_glUniformMatrix3fv),
  E("glUniformMatrix4fv", w_glUniformMatrix4fv), E("glUniformMatrix2x3fv", w_glUniformMatrix2x3fv),
  E("glUniformMatrix3x2fv", w_glUniformMatrix3x2fv), E("glUniformMatrix2x4fv", w_glUniformMatrix2x4fv),
  E("glUniformMatrix4x2fv", w_glUniformMatrix4x2fv), E("glUniformMatrix3x4fv", w_glUniformMatrix3x4fv),
  E("glUniformMatrix4x3fv", w_glUniformMatrix4x3fv),
  E("glTexImage3D", w_glTexImage3D), E("glTexImage3DOES", w_glTexImage3D),
  E("glTexSubImage3D", w_glTexSubImage3D), E("glTexSubImage3DOES", w_glTexSubImage3D),
  E("glCompressedTexImage3D", w_glCompressedTexImage3D), E("glCompressedTexSubImage3D", w_glCompressedTexSubImage3D),
  E("glCopyTexSubImage3D", w_glCopyTexSubImage3D), E("glBlitFramebuffer", w_glBlitFramebuffer),
  E("glTexSubImage2D", w_glTexSubImage2D), E("glTexImage2D", w_glTexImage2D),
  E("glCompressedTexSubImage2D", w_glCompressedTexSubImage2D),
  E("glCompileShader", w_glCompileShader), E("glLinkProgram", w_glLinkProgram),

  E("eglGetDisplay", egl_GetDisplay), E("eglInitialize", egl_Initialize), E("eglTerminate", egl_Terminate),
  E("eglChooseConfig", egl_ChooseConfig), E("eglGetConfigs", egl_GetConfigs), E("eglGetConfigAttrib", egl_GetConfigAttrib),
  E("eglCreateWindowSurface", egl_CreateWindowSurface), E("eglCreatePbufferSurface", egl_CreatePbufferSurface),
  E("eglDestroySurface", egl_DestroySurface), E("eglCreateContext", egl_CreateContext),
  E("eglDestroyContext", egl_DestroyContext), E("eglMakeCurrent", egl_MakeCurrent),
  E("eglGetCurrentContext", egl_GetCurrentContext), E("eglGetCurrentDisplay", egl_GetCurrentDisplay),
  E("eglGetCurrentSurface", egl_GetCurrentSurface), E("eglSwapBuffers", egl_SwapBuffers),
  E("eglSwapInterval", egl_SwapInterval), E("eglQuerySurface", egl_QuerySurface),
  E("eglQueryContext", egl_QueryContext), E("eglQueryString", egl_QueryString), E("eglGetError", egl_GetError),
  E("eglBindAPI", egl_BindAPI), E("eglReleaseThread", egl_true0), E("eglWaitGL", egl_true0),
  E("eglWaitClient", egl_true0), E("eglWaitNative", egl_true0), E("eglGetProcAddress", egl_GetProcAddress),
};
const size_t gles_count = sizeof(gles_table) / sizeof(gles_table[0]);

uintptr_t gles_lookup_dynamic(const char *name) {
  if (!name || name[0] != 'g' || name[1] != 'l') return 0;
  static void *h = NULL;
  if (!h) h = dlopen("/System/Library/Frameworks/OpenGLES.framework/OpenGLES", RTLD_LAZY);
  void *p = dlsym(h ? h : RTLD_DEFAULT, name);
  if (p) return (uintptr_t)p;
  // glFooOES / glFooEXT / glFooKHR -> core glFoo (ES3 has most of them)
  static const char *suffixes[] = { "OES", "EXT", "KHR", "ARB", "APPLE" };
  size_t n = strlen(name);
  for (unsigned i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); i++) {
    size_t sl = strlen(suffixes[i]);
    if (n > sl && !strcmp(name + n - sl, suffixes[i])) {
      char core[128];
      if (n - sl >= sizeof(core)) return 0;
      memcpy(core, name, n - sl);
      core[n - sl] = 0;
      uintptr_t a = imports_lookup(core); // picks up our wrappers too
      if (a) return a;
    }
  }
  // glFoo -> glFooOES / glFooAPPLE (ES2-only names)
  char alt[128];
  snprintf(alt, sizeof(alt), "%sOES", name);
  if ((p = dlsym(h ? h : RTLD_DEFAULT, alt))) return (uintptr_t)p;
  snprintf(alt, sizeof(alt), "%sAPPLE", name);
  if ((p = dlsym(h ? h : RTLD_DEFAULT, alt))) return (uintptr_t)p;
  return 0;
}
