/*
 * vk_gl.h - the renderer's graphics calls on Vulkan (GL_BACKEND=vulkan, docs/nx/vulkan.md).
 *
 * The renderer issues a small, fixed set of draw, state, buffer, texture and shader calls under their OpenGL names. This
 * header keeps the names' types and constants and points each call at renderer/vk/, so a program built this way neither
 * links nor loads an OpenGL library. A call the renderer does not make is not here: using one fails at the link.
 */
#ifndef vk_gl_h
#define vk_gl_h

#include <SDL2/SDL.h>
#include <GL/gl.h>
#include <GL/glext.h>

void vkgl_ActiveTexture(GLenum unit);
void vkgl_AttachShader(GLuint program, GLuint shader);
void vkgl_BindAttribLocation(GLuint program, GLuint index, GLchar const *name);
void vkgl_BindBuffer(GLenum target, GLuint name);
void vkgl_BindFramebuffer(GLenum target, GLuint name);
void vkgl_BindRenderbuffer(GLenum target, GLuint name);
void vkgl_BindTexture(GLenum target, GLuint name);
void vkgl_BindVertexArray(GLuint name);
void vkgl_BlendEquation(GLenum mode);
void vkgl_BlendFunc(GLenum src, GLenum dst);
void vkgl_BlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1,
                          GLbitfield mask, GLenum filter);
void vkgl_BufferData(GLenum target, GLsizeiptr size, void const *data, GLenum usage);
void vkgl_BufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, void const *data);
GLenum vkgl_CheckFramebufferStatus(GLenum target);
void vkgl_Clear(GLbitfield mask);
void vkgl_ClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void vkgl_ColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a);
void vkgl_CompileShader(GLuint shader);
void vkgl_CompressedTexImage2D(GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h, GLint border,
                               GLsizei size, void const *data);
void vkgl_CopyBufferSubData(GLenum from, GLenum to, GLintptr read, GLintptr write, GLsizeiptr size);
GLuint vkgl_CreateProgram(void);
GLuint vkgl_CreateShader(GLenum stage);
void vkgl_CullFace(GLenum face);
void vkgl_DeleteBuffers(GLsizei n, GLuint const *names);
void vkgl_DeleteFramebuffers(GLsizei n, GLuint const *names);
void vkgl_DeleteProgram(GLuint name);
void vkgl_DeleteRenderbuffers(GLsizei n, GLuint const *names);
void vkgl_DeleteShader(GLuint name);
void vkgl_DeleteTextures(GLsizei n, GLuint const *names);
void vkgl_DeleteVertexArrays(GLsizei n, GLuint const *names);
void vkgl_DepthFunc(GLenum func);
void vkgl_DepthMask(GLboolean on);
void vkgl_Disable(GLenum cap);
void vkgl_DrawArrays(GLenum mode, GLint first, GLsizei count);
void vkgl_DrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei instances);
void vkgl_DrawBuffers(GLsizei n, GLenum const *buffers);
void vkgl_DrawElements(GLenum mode, GLsizei count, GLenum type, void const *offset);
void vkgl_DrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, void const *offset, GLsizei instances);
void vkgl_Enable(GLenum cap);
void vkgl_EnableVertexAttribArray(GLuint index);
void vkgl_FramebufferRenderbuffer(GLenum target, GLenum attachment, GLenum kind, GLuint name);
void vkgl_FramebufferTexture2D(GLenum target, GLenum attachment, GLenum kind, GLuint name, GLint level);
void vkgl_GenBuffers(GLsizei n, GLuint *names);
void vkgl_GenFramebuffers(GLsizei n, GLuint *names);
void vkgl_GenRenderbuffers(GLsizei n, GLuint *names);
void vkgl_GenTextures(GLsizei n, GLuint *names);
void vkgl_GenVertexArrays(GLsizei n, GLuint *names);
void vkgl_GenerateMipmap(GLenum target);
GLenum vkgl_GetError(void);
void vkgl_GetFloatv(GLenum name, GLfloat *value);
void vkgl_GetIntegerv(GLenum name, GLint *value);
void vkgl_GetProgramInfoLog(GLuint name, GLsizei size, GLsizei *length, GLchar *log);
void vkgl_GetProgramiv(GLuint name, GLenum what, GLint *value);
void vkgl_GetShaderInfoLog(GLuint name, GLsizei size, GLsizei *length, GLchar *log);
void vkgl_GetShaderiv(GLuint name, GLenum what, GLint *value);
GLubyte const *vkgl_GetString(GLenum name);
GLubyte const *vkgl_GetStringi(GLenum name, GLuint index);
GLint vkgl_GetUniformLocation(GLuint program, GLchar const *name);
GLboolean vkgl_IsEnabled(GLenum cap);
void vkgl_LinkProgram(GLuint name);
void *vkgl_MapBuffer(GLenum target, GLenum access);
void *vkgl_MapBufferRange(GLenum target, GLintptr offset, GLsizeiptr size, GLbitfield access);
void vkgl_MultiDrawArrays(GLenum mode, GLint const *first, GLsizei const *count, GLsizei draws);
void vkgl_PixelStorei(GLenum name, GLint value);
void vkgl_PolygonOffset(GLfloat factor, GLfloat units);
void vkgl_ReadBuffer(GLenum buffer);
void vkgl_ReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void *pixels);
void vkgl_RenderbufferStorage(GLenum target, GLenum format, GLsizei w, GLsizei h);
void vkgl_Scissor(GLint x, GLint y, GLsizei w, GLsizei h);
void vkgl_ShaderSource(GLuint shader, GLsizei n, GLchar const *const *text, GLint const *length);
void vkgl_TexImage2D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border, GLenum format,
                     GLenum type, void const *data);
void vkgl_TexParameterf(GLenum target, GLenum name, GLfloat value);
void vkgl_TexParameteri(GLenum target, GLenum name, GLint value);
void vkgl_TexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type,
                        void const *data);
void vkgl_Uniform1fv(GLint loc, GLsizei n, GLfloat const *v);
void vkgl_Uniform2fv(GLint loc, GLsizei n, GLfloat const *v);
void vkgl_Uniform3fv(GLint loc, GLsizei n, GLfloat const *v);
void vkgl_Uniform4fv(GLint loc, GLsizei n, GLfloat const *v);
void vkgl_Uniform1iv(GLint loc, GLsizei n, GLint const *v);
void vkgl_Uniform2iv(GLint loc, GLsizei n, GLint const *v);
void vkgl_UniformMatrix3fv(GLint loc, GLsizei n, GLboolean transpose, GLfloat const *v);
void vkgl_UniformMatrix4fv(GLint loc, GLsizei n, GLboolean transpose, GLfloat const *v);
GLboolean vkgl_UnmapBuffer(GLenum target);
void vkgl_UseProgram(GLuint name);
void vkgl_VertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean norm, GLsizei stride, void const *offset);
void vkgl_Viewport(GLint x, GLint y, GLsizei w, GLsizei h);

/* The window half: SDL's OpenGL calls of r_main.c and r_profile.c. */
SDL_GLContext VKR_CreateContext(SDL_Window *window);
void VKR_DeleteContext(SDL_GLContext context);
void VKR_GetDrawableSize(SDL_Window *window, int *w, int *h);
int VKR_SetSwapInterval(int interval);
int VKR_GetSwapInterval(void);
void VKR_SwapWindow(SDL_Window *window);
void VKR_HoldPicture(bool hold); /* true: the next ones are drawn and not shown */
float VKR_FrameMs(void);
float VKR_TakeWaitMs(void); /* waited since the last call */
void VKR_TimePart(uint32_t part);
float const *VKR_PartsMs(void); /* of the frame VKR_FrameMs is of, FRAME_PARTS of them */
float VKR_TakeMemoryMs(void);
SDL_bool VKR_ExtensionSupported(char const *name);

#define glActiveTexture vkgl_ActiveTexture
#define glAttachShader vkgl_AttachShader
#define glBindAttribLocation vkgl_BindAttribLocation
#define glBindBuffer vkgl_BindBuffer
#define glBindFramebuffer vkgl_BindFramebuffer
#define glBindRenderbuffer vkgl_BindRenderbuffer
#define glBindTexture vkgl_BindTexture
#define glBindVertexArray vkgl_BindVertexArray
#define glBlendEquation vkgl_BlendEquation
#define glBlendFunc vkgl_BlendFunc
#define glBlitFramebuffer vkgl_BlitFramebuffer
#define glBufferData vkgl_BufferData
#define glBufferSubData vkgl_BufferSubData
#define glCheckFramebufferStatus vkgl_CheckFramebufferStatus
#define glClear vkgl_Clear
#define glClearColor vkgl_ClearColor
#define glColorMask vkgl_ColorMask
#define glCompileShader vkgl_CompileShader
#define glCompressedTexImage2D vkgl_CompressedTexImage2D
#define glCopyBufferSubData vkgl_CopyBufferSubData
#define glCreateProgram vkgl_CreateProgram
#define glCreateShader vkgl_CreateShader
#define glCullFace vkgl_CullFace
#define glDeleteBuffers vkgl_DeleteBuffers
#define glDeleteFramebuffers vkgl_DeleteFramebuffers
#define glDeleteProgram vkgl_DeleteProgram
#define glDeleteRenderbuffers vkgl_DeleteRenderbuffers
#define glDeleteShader vkgl_DeleteShader
#define glDeleteTextures vkgl_DeleteTextures
#define glDeleteVertexArrays vkgl_DeleteVertexArrays
#define glDepthFunc vkgl_DepthFunc
#define glDepthMask vkgl_DepthMask
#define glDisable vkgl_Disable
#define glDrawArrays vkgl_DrawArrays
#define glDrawArraysInstanced vkgl_DrawArraysInstanced
#define glDrawBuffers vkgl_DrawBuffers
#define glDrawElements vkgl_DrawElements
#define glDrawElementsInstanced vkgl_DrawElementsInstanced
#define glEnable vkgl_Enable
#define glEnableVertexAttribArray vkgl_EnableVertexAttribArray
#define glFramebufferRenderbuffer vkgl_FramebufferRenderbuffer
#define glFramebufferTexture2D vkgl_FramebufferTexture2D
#define glGenBuffers vkgl_GenBuffers
#define glGenFramebuffers vkgl_GenFramebuffers
#define glGenRenderbuffers vkgl_GenRenderbuffers
#define glGenTextures vkgl_GenTextures
#define glGenVertexArrays vkgl_GenVertexArrays
#define glGenerateMipmap vkgl_GenerateMipmap
#define glGetError vkgl_GetError
#define glGetFloatv vkgl_GetFloatv
#define glGetIntegerv vkgl_GetIntegerv
#define glGetProgramInfoLog vkgl_GetProgramInfoLog
#define glGetProgramiv vkgl_GetProgramiv
#define glGetShaderInfoLog vkgl_GetShaderInfoLog
#define glGetShaderiv vkgl_GetShaderiv
#define glGetString vkgl_GetString
#define glGetStringi vkgl_GetStringi
#define glGetUniformLocation vkgl_GetUniformLocation
#define glIsEnabled vkgl_IsEnabled
#define glLinkProgram vkgl_LinkProgram
#define glMapBuffer vkgl_MapBuffer
#define glMapBufferRange vkgl_MapBufferRange
#define glMultiDrawArrays vkgl_MultiDrawArrays
#define glPixelStorei vkgl_PixelStorei
#define glPolygonOffset vkgl_PolygonOffset
#define glReadBuffer vkgl_ReadBuffer
#define glReadPixels vkgl_ReadPixels
#define glRenderbufferStorage vkgl_RenderbufferStorage
#define glScissor vkgl_Scissor
#define glShaderSource vkgl_ShaderSource
#define glTexImage2D vkgl_TexImage2D
#define glTexParameterf vkgl_TexParameterf
#define glTexParameteri vkgl_TexParameteri
#define glTexSubImage2D vkgl_TexSubImage2D
#define glUniform1fv vkgl_Uniform1fv
#define glUniform1iv vkgl_Uniform1iv
#define glUniform2fv vkgl_Uniform2fv
#define glUniform2iv vkgl_Uniform2iv
#define glUniform3fv vkgl_Uniform3fv
#define glUniform4fv vkgl_Uniform4fv
#define glUniformMatrix3fv vkgl_UniformMatrix3fv
#define glUniformMatrix4fv vkgl_UniformMatrix4fv
#define glUnmapBuffer vkgl_UnmapBuffer
#define glUseProgram vkgl_UseProgram
#define glVertexAttribPointer vkgl_VertexAttribPointer
#define glViewport vkgl_Viewport

#define SDL_GL_CreateContext VKR_CreateContext
#define SDL_GL_DeleteContext VKR_DeleteContext
#define SDL_GL_GetDrawableSize VKR_GetDrawableSize
#define SDL_GL_SetSwapInterval VKR_SetSwapInterval
#define SDL_GL_GetSwapInterval VKR_GetSwapInterval
#define SDL_GL_SwapWindow VKR_SwapWindow
#define SDL_GL_ExtensionSupported VKR_ExtensionSupported
#define SDL_GL_MakeCurrent(window, context) ((void)(window), (context) ? 0 : -1)
#define SDL_GL_SetAttribute(name, value) ((void)(name), (void)(value))
#define SDL_GL_GetAttribute(name, value) ((void)(name), *(value) = 0)
#define SDL_GL_GetProcAddress(name) ((void)(name), (void *)NULL)
void VKR_TextureGrows(void); /* vk_texture.c */
#undef SDL_WINDOW_OPENGL
#define SDL_WINDOW_OPENGL SDL_WINDOW_VULKAN

#endif
