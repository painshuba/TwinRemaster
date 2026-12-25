/* The part of EGL and OpenGL ES 3 that hd_gl.c uses, declared here so that a PC without their headers can build the tests too. */
#ifndef HD_GLES_H
#define HD_GLES_H
#include <stddef.h>
#include <stdint.h>
typedef void *EGLDisplay, *EGLConfig, *EGLContext, *EGLSurface; typedef int32_t EGLint; typedef unsigned EGLBoolean, EGLenum;
enum { EGL_NONE = 0x3038, EGL_RED_SIZE = 0x3024, EGL_GREEN_SIZE = 0x3023, EGL_BLUE_SIZE = 0x3022, EGL_SURFACE_TYPE = 0x3033, EGL_RENDERABLE_TYPE = 0x3040, EGL_WINDOW_BIT = 4, EGL_PBUFFER_BIT = 1,
       EGL_OPENGL_ES3_BIT = 0x40, EGL_CONTEXT_CLIENT_VERSION = 0x3098, EGL_WIDTH = 0x3057, EGL_HEIGHT = 0x3056, EGL_OPENGL_ES_API = 0x30A0, EGL_PLATFORM_SURFACELESS_MESA = 0x31DD };
EGLDisplay eglGetDisplay(void *); EGLBoolean eglInitialize(EGLDisplay, EGLint *, EGLint *); EGLBoolean eglTerminate(EGLDisplay); EGLBoolean eglBindAPI(EGLenum);
EGLBoolean eglChooseConfig(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *); EGLContext eglCreateContext(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
EGLBoolean eglDestroyContext(EGLDisplay, EGLContext); EGLSurface eglCreateWindowSurface(EGLDisplay, EGLConfig, void *, const EGLint *); EGLSurface eglCreatePbufferSurface(EGLDisplay, EGLConfig, const EGLint *);
EGLBoolean eglDestroySurface(EGLDisplay, EGLSurface); EGLBoolean eglMakeCurrent(EGLDisplay, EGLSurface, EGLSurface, EGLContext); EGLBoolean eglSwapBuffers(EGLDisplay, EGLSurface);
EGLBoolean eglSwapInterval(EGLDisplay, EGLint); EGLBoolean eglQuerySurface(EGLDisplay, EGLSurface, EGLint, EGLint *); EGLint eglGetError(void); void *eglGetProcAddress(const char *);

typedef unsigned GLenum, GLuint, GLbitfield; typedef int GLint, GLsizei; typedef float GLfloat; typedef unsigned char GLboolean, GLubyte; typedef char GLchar;
enum { GL_POINTS, GL_LINES, GL_TRIANGLES = 4, GL_ZERO = 0, GL_ONE = 1, GL_NONE = 0, GL_NEVER = 0x200, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS,
       GL_SRC_COLOR = 0x300, GL_SRC_ALPHA = 0x302, GL_ONE_MINUS_SRC_ALPHA = 0x303, GL_DST_COLOR = 0x306, GL_DEPTH_TEST = 0xB71, GL_STENCIL_TEST = 0xB90, GL_BLEND = 0xBE2, GL_SCISSOR_TEST = 0xC11, GL_CULL_FACE = 0xB44,
       GL_POLYGON_OFFSET_FILL = 0x8037, GL_TEXTURE_2D = 0xDE1, GL_BYTE = 0x1400, GL_UNSIGNED_BYTE, GL_SHORT, GL_UNSIGNED_SHORT, GL_INT, GL_UNSIGNED_INT, GL_FLOAT, GL_HALF_FLOAT = 0x140B, GL_KEEP = 0x1E00, GL_REPLACE = 0x1E01,
       GL_RED = 0x1903, GL_RGBA = 0x1908, GL_VENDOR = 0x1F00, GL_RENDERER, GL_VERSION, GL_EXTENSIONS, GL_NEAREST = 0x2600, GL_LINEAR, GL_NEAREST_MIPMAP_LINEAR = 0x2702, GL_LINEAR_MIPMAP_LINEAR = 0x2703, GL_TEXTURE_MAG_FILTER = 0x2800,
       GL_TEXTURE_MIN_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_REPEAT = 0x2901, GL_CLAMP_TO_EDGE = 0x812F, GL_MIRRORED_REPEAT = 0x8370, GL_TEXTURE0 = 0x84C0, GL_DEPTH_STENCIL = 0x84F9, GL_UNSIGNED_INT_24_8 = 0x84FA,
       GL_TEXTURE_MAX_ANISOTROPY = 0x84FE, GL_ARRAY_BUFFER = 0x8892, GL_STREAM_DRAW = 0x88E0, GL_FRAGMENT_SHADER = 0x8B30, GL_VERTEX_SHADER, GL_COMPILE_STATUS = 0x8B81, GL_LINK_STATUS, GL_DEPTH_COMPONENT = 0x1902, GL_DEPTH_COMPONENT24 = 0x81A6,
       GL_TEXTURE_COMPARE_MODE = 0x884C, GL_TEXTURE_COMPARE_FUNC, GL_COMPARE_REF_TO_TEXTURE = 0x884E, GL_DEPTH24_STENCIL8 = 0x88F0, GL_FRAMEBUFFER = 0x8D40, GL_COLOR_ATTACHMENT0 = 0x8CE0, GL_COLOR_ATTACHMENT1, GL_DEPTH_ATTACHMENT = 0x8D00,
       GL_DEPTH_STENCIL_ATTACHMENT = 0x821A, GL_FRAMEBUFFER_COMPLETE = 0x8CD5, GL_RGBA8 = 0x8058, GL_R8 = 0x8229, GL_RGBA16F = 0x881A, GL_RG = 0x8227, GL_R16UI = 0x8234, GL_RG32UI = 0x823C, GL_RGBA32UI = 0x8D70, GL_RED_INTEGER = 0x8D94,
       GL_RG_INTEGER = 0x8228, GL_RGBA_INTEGER = 0x8D99, GL_COLOR_BUFFER_BIT = 0x4000, GL_DEPTH_BUFFER_BIT = 0x100, GL_STENCIL_BUFFER_BIT = 0x400, GL_COLOR = 0x1800, GL_UNPACK_ALIGNMENT = 0xCF5, GL_FUNC_ADD = 0x8006,
       GL_MAJOR_VERSION = 0x821B, GL_MINOR_VERSION = 0x821C, GL_TEXTURE_2D_MULTISAMPLE = 0x9100, GL_RENDERBUFFER = 0x8D41, GL_READ_FRAMEBUFFER = 0x8CA8, GL_DRAW_FRAMEBUFFER = 0x8CA9, GL_STENCIL = 0x1802, GL_DEPTH = 0x1801 };
void glActiveTexture(GLenum); void glAttachShader(GLuint, GLuint); void glBindBuffer(GLenum, GLuint); void glBindFramebuffer(GLenum, GLuint); void glBindTexture(GLenum, GLuint); void glBindVertexArray(GLuint);
void glBlendFunc(GLenum, GLenum); void glBufferData(GLenum, ptrdiff_t, const void *, GLenum); GLenum glCheckFramebufferStatus(GLenum); void glClear(GLbitfield); void glClearColor(GLfloat, GLfloat, GLfloat, GLfloat);
void glClearBufferfv(GLenum, GLint, const GLfloat *); void glClearBufferiv(GLenum, GLint, const GLint *); void glClearBufferfi(GLenum, GLint, GLfloat, GLint); void glClearDepthf(GLfloat); void glColorMask(GLboolean, GLboolean, GLboolean, GLboolean); void glCompileShader(GLuint); GLuint glCreateProgram(void);
GLuint glCreateShader(GLenum); void glDeleteTextures(GLsizei, const GLuint *); void glDepthFunc(GLenum); void glDepthMask(GLboolean); void glDisable(GLenum); void glDrawArrays(GLenum, GLint, GLsizei); void glDrawBuffers(GLsizei, const GLenum *);
void glEnable(GLenum); void glEnableVertexAttribArray(GLuint); void glFramebufferTexture2D(GLenum, GLenum, GLenum, GLuint, GLint); void glGenBuffers(GLsizei, GLuint *); void glGenFramebuffers(GLsizei, GLuint *);
void glGenTextures(GLsizei, GLuint *); void glGenVertexArrays(GLsizei, GLuint *); void glGenerateMipmap(GLenum); GLenum glGetError(void); void glGetProgramInfoLog(GLuint, GLsizei, GLsizei *, GLchar *); void glGetProgramiv(GLuint, GLenum, GLint *);
void glGetShaderInfoLog(GLuint, GLsizei, GLsizei *, GLchar *); void glGetShaderiv(GLuint, GLenum, GLint *); const GLubyte *glGetString(GLenum); GLint glGetUniformLocation(GLuint, const GLchar *); void glLineWidth(GLfloat);
void glLinkProgram(GLuint); void glPixelStorei(GLenum, GLint); void glPolygonOffset(GLfloat, GLfloat); void glReadPixels(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *); void glScissor(GLint, GLint, GLsizei, GLsizei);
void glShaderSource(GLuint, GLsizei, const GLchar *const *, const GLint *); void glStencilFunc(GLenum, GLint, GLuint); void glStencilMask(GLuint); void glStencilOp(GLenum, GLenum, GLenum);
void glTexImage2D(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *); void glTexParameteri(GLenum, GLenum, GLint); void glTexSubImage2D(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
void glUniform1f(GLint, GLfloat); void glUniform1i(GLint, GLint); void glUniform2f(GLint, GLfloat, GLfloat); void glUniform3f(GLint, GLfloat, GLfloat, GLfloat); void glUniform3fv(GLint, GLsizei, const GLfloat *); void glUniform1fv(GLint, GLsizei, const GLfloat *);
void glUniform4f(GLint, GLfloat, GLfloat, GLfloat, GLfloat); void glUniformMatrix4fv(GLint, GLsizei, GLboolean, const GLfloat *); void glUseProgram(GLuint); void glVertexAttribPointer(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
void glBlitFramebuffer(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum); void glRenderbufferStorageMultisample(GLenum, GLsizei, GLenum, GLsizei, GLsizei); void glGenRenderbuffers(GLsizei, GLuint *);
void glBindRenderbuffer(GLenum, GLuint); void glFramebufferRenderbuffer(GLenum, GLenum, GLenum, GLuint); void glDeleteRenderbuffers(GLsizei, const GLuint *); void glGetIntegerv(GLenum, GLint *);
void glViewport(GLint, GLint, GLsizei, GLsizei); void glFlush(void); void glFinish(void);
#endif
