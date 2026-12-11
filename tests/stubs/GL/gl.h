// Test-only stand-in for <GL/gl.h> (no GL on this machine; never called).
#pragma once
typedef unsigned GLuint; typedef int GLint; typedef int GLsizei; typedef unsigned GLenum;
#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_NEAREST 0x2600
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
inline void glGenTextures(GLsizei, GLuint*) {}
inline void glBindTexture(GLenum, GLuint) {}
inline void glTexParameteri(GLenum, GLenum, GLint) {}
inline void glPixelStorei(GLenum, GLint) {}
inline void glTexImage2D(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*) {}
inline void glDeleteTextures(GLsizei, const GLuint*) {}
