/* gl_api.h - tipos, enums e carregamento das funcoes OpenGL usadas.
 * Evita depender de GL/glext.h: tudo vem de SDL_GL_GetProcAddress.   */
#ifndef VCAP_GL_API_H
#define VCAP_GL_API_H

#include <stdint.h>
#include <stddef.h>

typedef unsigned int  GLenum;
typedef unsigned char GLboolean;
typedef unsigned int  GLbitfield;
typedef int           GLint;
typedef unsigned int  GLuint;
typedef int           GLsizei;
typedef float         GLfloat;
typedef char          GLchar;
typedef ptrdiff_t     GLintptr;
typedef ptrdiff_t     GLsizeiptr;
typedef uint64_t      GLuint64;
typedef struct __GLsync *GLsync;

#define GL_FALSE 0
#define GL_TRUE  1
#define GL_NO_ERROR 0
#define GL_TRIANGLES 0x0004
#define GL_UNSIGNED_BYTE 0x1401
#define GL_FLOAT 0x1406
#define GL_RED 0x1903
#define GL_RGB 0x1907
#define GL_RGBA 0x1908
#define GL_VENDOR 0x1F00
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02
#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_NEAREST 0x2600
#define GL_LINEAR 0x2601
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_BLEND 0x0BE2
#define GL_SRC_ALPHA 0x0302
#define GL_ONE_MINUS_SRC_ALPHA 0x0303
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_PACK_ALIGNMENT 0x0D05
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_RGB8 0x8051
#define GL_RGBA8 0x8058
#define GL_TEXTURE0 0x84C0
#define GL_ARRAY_BUFFER 0x8892
#define GL_STREAM_DRAW 0x88E0
#define GL_PIXEL_UNPACK_BUFFER 0x88EC
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_INFO_LOG_LENGTH 0x8B84
#define GL_FRAMEBUFFER 0x8D40
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_RG 0x8227
#define GL_R8 0x8229
#define GL_RG8 0x822B
#define GL_MAP_WRITE_BIT 0x0002
#define GL_MAP_INVALIDATE_BUFFER_BIT 0x0008
#define GL_TIME_ELAPSED 0x88BF
#define GL_QUERY_RESULT 0x8866
#define GL_QUERY_RESULT_AVAILABLE 0x8867

/* lista de funcoes: X(tipo_retorno, nome, (parametros)) */
#define VCAP_GL_FUNCS(X) \
 X(const unsigned char*, glGetString, (GLenum)) \
 X(GLenum, glGetError, (void)) \
 X(void, glViewport, (GLint, GLint, GLsizei, GLsizei)) \
 X(void, glClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
 X(void, glClear, (GLbitfield)) \
 X(void, glEnable, (GLenum)) \
 X(void, glDisable, (GLenum)) \
 X(void, glBlendFunc, (GLenum, GLenum)) \
 X(void, glDrawArrays, (GLenum, GLint, GLsizei)) \
 X(void, glPixelStorei, (GLenum, GLint)) \
 X(void, glReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*)) \
 X(void, glFinish, (void)) \
 X(void, glGenTextures, (GLsizei, GLuint*)) \
 X(void, glDeleteTextures, (GLsizei, const GLuint*)) \
 X(void, glBindTexture, (GLenum, GLuint)) \
 X(void, glActiveTexture, (GLenum)) \
 X(void, glTexParameteri, (GLenum, GLenum, GLint)) \
 X(void, glTexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*)) \
 X(void, glTexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*)) \
 X(GLuint, glCreateShader, (GLenum)) \
 X(void, glShaderSource, (GLuint, GLsizei, const GLchar* const*, const GLint*)) \
 X(void, glCompileShader, (GLuint)) \
 X(void, glGetShaderiv, (GLuint, GLenum, GLint*)) \
 X(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*)) \
 X(void, glDeleteShader, (GLuint)) \
 X(GLuint, glCreateProgram, (void)) \
 X(void, glAttachShader, (GLuint, GLuint)) \
 X(void, glLinkProgram, (GLuint)) \
 X(void, glGetProgramiv, (GLuint, GLenum, GLint*)) \
 X(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*)) \
 X(void, glDeleteProgram, (GLuint)) \
 X(void, glUseProgram, (GLuint)) \
 X(GLint, glGetUniformLocation, (GLuint, const GLchar*)) \
 X(void, glUniform1i, (GLint, GLint)) \
 X(void, glUniform1f, (GLint, GLfloat)) \
 X(void, glUniform2f, (GLint, GLfloat, GLfloat)) \
 X(void, glUniform2i, (GLint, GLint, GLint)) \
 X(void, glUniform3f, (GLint, GLfloat, GLfloat, GLfloat)) \
 X(void, glUniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat)) \
 X(void, glUniform4uiv, (GLint, GLsizei, const GLuint*)) \
 X(void, glUniformMatrix3fv, (GLint, GLsizei, GLboolean, const GLfloat*)) \
 X(void, glGenVertexArrays, (GLsizei, GLuint*)) \
 X(void, glBindVertexArray, (GLuint)) \
 X(void, glDeleteVertexArrays, (GLsizei, const GLuint*)) \
 X(void, glGenBuffers, (GLsizei, GLuint*)) \
 X(void, glDeleteBuffers, (GLsizei, const GLuint*)) \
 X(void, glBindBuffer, (GLenum, GLuint)) \
 X(void, glBufferData, (GLenum, GLsizeiptr, const void*, GLenum)) \
 X(void*, glMapBufferRange, (GLenum, GLintptr, GLsizeiptr, GLbitfield)) \
 X(GLboolean, glUnmapBuffer, (GLenum)) \
 X(void, glEnableVertexAttribArray, (GLuint)) \
 X(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*)) \
 X(void, glGenFramebuffers, (GLsizei, GLuint*)) \
 X(void, glDeleteFramebuffers, (GLsizei, const GLuint*)) \
 X(void, glBindFramebuffer, (GLenum, GLuint)) \
 X(void, glFramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) \
 X(GLenum, glCheckFramebufferStatus, (GLenum)) \
 X(void, glGenQueries, (GLsizei, GLuint*)) \
 X(void, glDeleteQueries, (GLsizei, const GLuint*)) \
 X(void, glBeginQuery, (GLenum, GLuint)) \
 X(void, glEndQuery, (GLenum)) \
 X(void, glGetQueryObjectiv, (GLuint, GLenum, GLint*)) \
 X(void, glGetQueryObjectui64v, (GLuint, GLenum, GLuint64*))

#define X(ret, name, args) typedef ret (*PFN_##name) args; extern PFN_##name p_##name;
VCAP_GL_FUNCS(X)
#undef X

/* apelidos curtos */
#define glGetString p_glGetString
#define glGetError p_glGetError
#define glViewport p_glViewport
#define glClearColor p_glClearColor
#define glClear p_glClear
#define glEnable p_glEnable
#define glDisable p_glDisable
#define glBlendFunc p_glBlendFunc
#define glDrawArrays p_glDrawArrays
#define glPixelStorei p_glPixelStorei
#define glReadPixels p_glReadPixels
#define glFinish p_glFinish
#define glGenTextures p_glGenTextures
#define glDeleteTextures p_glDeleteTextures
#define glBindTexture p_glBindTexture
#define glActiveTexture p_glActiveTexture
#define glTexParameteri p_glTexParameteri
#define glTexImage2D p_glTexImage2D
#define glTexSubImage2D p_glTexSubImage2D
#define glCreateShader p_glCreateShader
#define glShaderSource p_glShaderSource
#define glCompileShader p_glCompileShader
#define glGetShaderiv p_glGetShaderiv
#define glGetShaderInfoLog p_glGetShaderInfoLog
#define glDeleteShader p_glDeleteShader
#define glCreateProgram p_glCreateProgram
#define glAttachShader p_glAttachShader
#define glLinkProgram p_glLinkProgram
#define glGetProgramiv p_glGetProgramiv
#define glGetProgramInfoLog p_glGetProgramInfoLog
#define glDeleteProgram p_glDeleteProgram
#define glUseProgram p_glUseProgram
#define glGetUniformLocation p_glGetUniformLocation
#define glUniform1i p_glUniform1i
#define glUniform1f p_glUniform1f
#define glUniform2f p_glUniform2f
#define glUniform2i p_glUniform2i
#define glUniform3f p_glUniform3f
#define glUniform4f p_glUniform4f
#define glUniform4uiv p_glUniform4uiv
#define glUniformMatrix3fv p_glUniformMatrix3fv
#define glGenVertexArrays p_glGenVertexArrays
#define glBindVertexArray p_glBindVertexArray
#define glDeleteVertexArrays p_glDeleteVertexArrays
#define glGenBuffers p_glGenBuffers
#define glDeleteBuffers p_glDeleteBuffers
#define glBindBuffer p_glBindBuffer
#define glBufferData p_glBufferData
#define glMapBufferRange p_glMapBufferRange
#define glUnmapBuffer p_glUnmapBuffer
#define glEnableVertexAttribArray p_glEnableVertexAttribArray
#define glVertexAttribPointer p_glVertexAttribPointer
#define glGenFramebuffers p_glGenFramebuffers
#define glDeleteFramebuffers p_glDeleteFramebuffers
#define glBindFramebuffer p_glBindFramebuffer
#define glFramebufferTexture2D p_glFramebufferTexture2D
#define glCheckFramebufferStatus p_glCheckFramebufferStatus
#define glGenQueries p_glGenQueries
#define glDeleteQueries p_glDeleteQueries
#define glBeginQuery p_glBeginQuery
#define glEndQuery p_glEndQuery
#define glGetQueryObjectiv p_glGetQueryObjectiv
#define glGetQueryObjectui64v p_glGetQueryObjectui64v

int gl_api_load(char *missing, size_t n);   /* 0 = ok */

#endif
