#include "renderer-graphics-mock.h"
#include <GLES2/gl2ext.h>
#include <algorithm>
#include <cstring>
#include <sys/time.h>
#include "wayland-egl.h"
#include "westeros-nested.h"

// westeros-render.cpp calls these; the nested connection is not linked here.
wl_display* WstNestedConnectionGetDisplay(WstNestedConnection*) { return nullptr; }
wl_surface* WstNestedConnectionGetCompositionSurface(WstNestedConnection*) { return nullptr; }

namespace
{
MockRendererGraphics graphics;

template<typename T>
T handle(uintptr_t id)
{
    return reinterpret_cast<T>(id);
}

EGLImageKHR EGLAPIENTRY createImage(EGLDisplay, EGLContext, EGLenum,
                                    EGLClientBuffer, const EGLint* attrs)
{
    if (graphics.failImage) return EGL_NO_IMAGE_KHR;
    int plane = 0;
    if (attrs)
    {
        for (int i = 0; attrs[i] != EGL_NONE; i += 2)
        {
            if (attrs[i] == EGL_WAYLAND_PLANE_WL) plane = attrs[i + 1];
        }
    }
    graphics.imagePlanes.push_back(plane);
    ++graphics.imagesCreated;
    return handle<EGLImageKHR>(graphics.nextId++);
}

EGLBoolean EGLAPIENTRY destroyImage(EGLDisplay, EGLImageKHR image)
{
    graphics.imagesDestroyed.push_back(image);
    return EGL_TRUE;
}

void GL_APIENTRY imageTarget(GLenum, GLeglImageOES image)
{
    graphics.imageTargets.push_back(image);
}

EGLBoolean EGLAPIENTRY bindWayland(EGLDisplay, wl_display*)
{
    ++graphics.binds;
    return graphics.bindWayland ? EGL_TRUE : EGL_FALSE;
}

EGLBoolean EGLAPIENTRY unbindWayland(EGLDisplay, wl_display*)
{
    ++graphics.unbinds;
    return EGL_TRUE;
}

EGLBoolean EGLAPIENTRY queryWayland(EGLDisplay, wl_resource* resource,
                                    EGLint attribute, EGLint* value)
{
    auto* buffer = static_cast<MockRendererBuffer*>(resource->data);
    if (!buffer || buffer->isShm) return EGL_FALSE;
    switch (attribute)
    {
        case EGL_WIDTH: *value = buffer->shm.width; break;
        case EGL_HEIGHT: *value = buffer->shm.height; break;
        case EGL_TEXTURE_FORMAT: *value = buffer->textureFormat; break;
        default: return EGL_FALSE;
    }
    return EGL_TRUE;
}
}

MockRendererBuffer::MockRendererBuffer()
{
    resource.data = this;
    shm.pixels.resize(shm.stride * shm.height);
}

MockRendererGraphics& mockRendererGraphics() { return graphics; }
void mockRendererGraphicsReset() { graphics = MockRendererGraphics(); }

extern "C"
{
int __wrap_gettimeofday(timeval* time, void*)
{
    time->tv_sec = graphics.clockMs / 1000;
    time->tv_usec = (graphics.clockMs % 1000) * 1000;
    return 0;
}

wl_shm_buffer* wl_shm_buffer_get(wl_resource* resource)
{
    if (!resource) return nullptr;
    auto* buffer = static_cast<MockRendererBuffer*>(resource->data);
    return buffer && buffer->isShm ? &buffer->shm : nullptr;
}
void wl_shm_buffer_begin_access(wl_shm_buffer*) { ++graphics.shmBegin; }
void wl_shm_buffer_end_access(wl_shm_buffer*) { ++graphics.shmEnd; }
void* wl_shm_buffer_get_data(wl_shm_buffer* buffer) { return buffer->pixels.data(); }
int32_t wl_shm_buffer_get_width(wl_shm_buffer* buffer) { return buffer->width; }
int32_t wl_shm_buffer_get_height(wl_shm_buffer* buffer) { return buffer->height; }
int32_t wl_shm_buffer_get_stride(wl_shm_buffer* buffer) { return buffer->stride; }
uint32_t wl_shm_buffer_get_format(wl_shm_buffer* buffer) { return buffer->format; }

wl_egl_window* wl_egl_window_create(wl_surface*, int, int)
{
    ++graphics.windowsCreated;
    return handle<wl_egl_window*>(1);
}
void wl_egl_window_destroy(wl_egl_window*) { ++graphics.windowsDestroyed; }
void wl_egl_window_resize(wl_egl_window*, int width, int height, int, int)
{
    graphics.windowResizes.push_back({{width, height}});
}

EGLDisplay eglGetDisplay(EGLNativeDisplayType)
{
    return graphics.failEgl == "display" ? EGL_NO_DISPLAY : handle<EGLDisplay>(1);
}
EGLDisplay eglGetCurrentDisplay()
{
    return graphics.noCurrentDisplay ? EGL_NO_DISPLAY : handle<EGLDisplay>(1);
}
EGLBoolean eglInitialize(EGLDisplay, EGLint* major, EGLint* minor)
{
    if (major) *major = 1;
    if (minor) *minor = 4;
    return graphics.failEgl == "initialize" ? EGL_FALSE : EGL_TRUE;
}
EGLBoolean eglGetConfigs(EGLDisplay, EGLConfig*, EGLint, EGLint* count)
{
    *count = graphics.configCount;
    return graphics.failEgl == "configs" ? EGL_FALSE : EGL_TRUE;
}
EGLBoolean eglChooseConfig(EGLDisplay, const EGLint*, EGLConfig* configs,
                           EGLint size, EGLint* count)
{
    *count = std::min(size, graphics.configCount);
    for (int i = 0; i < *count; ++i) configs[i] = handle<EGLConfig>(i + 1);
    return graphics.failEgl == "choose" ? EGL_FALSE : EGL_TRUE;
}
EGLBoolean eglGetConfigAttrib(EGLDisplay, EGLConfig, EGLint attribute, EGLint* value)
{
    *value = attribute == EGL_DEPTH_SIZE ? 0 : (graphics.suitableConfig ? 8 : 5);
    return EGL_TRUE;
}
EGLSurface eglCreateWindowSurface(EGLDisplay, EGLConfig, EGLNativeWindowType,
                                  const EGLint*)
{
    ++graphics.eglSurfacesCreated;
    return handle<EGLSurface>(2);
}
EGLBoolean eglDestroySurface(EGLDisplay, EGLSurface)
{
    ++graphics.eglSurfacesDestroyed;
    return EGL_TRUE;
}
EGLContext eglCreateContext(EGLDisplay, EGLConfig, EGLContext, const EGLint*)
{
    return graphics.failEgl == "context" ? EGL_NO_CONTEXT : handle<EGLContext>(3);
}
EGLContext eglGetCurrentContext() { return handle<EGLContext>(3); }
EGLBoolean eglMakeCurrent(EGLDisplay, EGLSurface, EGLSurface, EGLContext) { return EGL_TRUE; }
EGLBoolean eglSwapInterval(EGLDisplay, EGLint) { return EGL_TRUE; }
EGLBoolean eglSwapBuffers(EGLDisplay, EGLSurface)
{
    ++graphics.swaps;
    return EGL_TRUE;
}
EGLint eglGetError() { return EGL_BAD_ALLOC; }
const char* eglQueryString(EGLDisplay, EGLint) { return graphics.eglExtensions.c_str(); }
__eglMustCastToProperFunctionPointerType eglGetProcAddress(const char* name)
{
    if (graphics.missingProc == name) return nullptr;
    if (!std::strcmp(name, "eglCreateImageKHR"))
        return reinterpret_cast<__eglMustCastToProperFunctionPointerType>(createImage);
    if (!std::strcmp(name, "eglDestroyImageKHR"))
        return reinterpret_cast<__eglMustCastToProperFunctionPointerType>(destroyImage);
    if (!std::strcmp(name, "glEGLImageTargetTexture2DOES"))
        return reinterpret_cast<__eglMustCastToProperFunctionPointerType>(imageTarget);
    if (!std::strcmp(name, "eglBindWaylandDisplayWL"))
        return reinterpret_cast<__eglMustCastToProperFunctionPointerType>(bindWayland);
    if (!std::strcmp(name, "eglUnbindWaylandDisplayWL"))
        return reinterpret_cast<__eglMustCastToProperFunctionPointerType>(unbindWayland);
    if (!std::strcmp(name, "eglQueryWaylandBufferWL"))
        return reinterpret_cast<__eglMustCastToProperFunctionPointerType>(queryWayland);
    return nullptr;
}

const GLubyte* glGetString(GLenum) { return reinterpret_cast<const GLubyte*>(graphics.glExtensions.c_str()); }
GLenum glGetError() { return GL_NO_ERROR; }
GLuint glCreateShader(GLenum) { return graphics.failShaderCreate ? 0 : graphics.nextId++; }
void glShaderSource(GLuint, GLsizei count, const GLchar* const* strings, const GLint* lengths)
{
    std::string source;
    for (int i = 0; i < count; ++i)
    {
        if (lengths && lengths[i] >= 0) source.append(strings[i], lengths[i]);
        else source.append(strings[i]);
    }
    graphics.shaderSources.push_back(source);
}
void glCompileShader(GLuint) {}
void glGetShaderiv(GLuint, GLenum, GLint* value) { *value = graphics.compileShader; }
void glGetShaderInfoLog(GLuint, GLsizei size, GLsizei* length, GLchar* log)
{
    if (size > 0) log[0] = '\0';
    if (length) *length = 0;
}
GLuint glCreateProgram() { return graphics.nextId++; }
void glAttachShader(GLuint, GLuint) {}
void glBindAttribLocation(GLuint, GLuint, const GLchar*) {}
void glLinkProgram(GLuint) {}
void glGetProgramiv(GLuint, GLenum, GLint* value) { *value = graphics.linkProgram; }
void glGetProgramInfoLog(GLuint, GLsizei size, GLsizei* length, GLchar* log)
{
    if (size > 0) log[0] = '\0';
    if (length) *length = 0;
}
GLint glGetUniformLocation(GLuint, const GLchar* name)
{
    if (graphics.missingUniform == name) return -1;
    if (!std::strcmp(name, "resolution")) return 1;
    if (!std::strcmp(name, "matrix")) return 2;
    if (!std::strcmp(name, "alpha")) return 3;
    if (!std::strcmp(name, "texture")) return 4;
    if (!std::strcmp(name, "textureuv")) return 5;
    return -1;
}
void glDetachShader(GLuint, GLuint) {}
void glDeleteShader(GLuint id) { graphics.deletedShaders.push_back(id); }
void glDeleteProgram(GLuint id) { graphics.deletedPrograms.push_back(id); }
void glUseProgram(GLuint id) { graphics.program = id; }
void glUniformMatrix4fv(GLint, GLsizei, GLboolean, const GLfloat* matrix)
{
    std::copy(matrix, matrix + 16, graphics.matrix.begin());
}
void glUniform2f(GLint, GLfloat width, GLfloat height) { graphics.resolution = {{width, height}}; }
void glUniform1f(GLint, GLfloat value) { graphics.alpha = value; }
void glUniform1i(GLint, GLint) {}
void glActiveTexture(GLenum texture) { graphics.activeTexture = texture; }
void glBindTexture(GLenum, GLuint texture)
{
    if (graphics.activeTexture >= GL_TEXTURE1 && graphics.activeTexture <= GL_TEXTURE2)
        graphics.textures[graphics.activeTexture - GL_TEXTURE1] = texture;
}
void glGenTextures(GLsizei count, GLuint* textures)
{
    for (int i = 0; i < count; ++i) textures[i] = graphics.nextId++;
}
void glDeleteTextures(GLsizei count, const GLuint* textures)
{
    graphics.deletedTextures.insert(graphics.deletedTextures.end(), textures, textures + count);
}
void glTexImage2D(GLenum, GLint, GLint, GLsizei width, GLsizei height, GLint,
                  GLenum format, GLenum type, const void* pixels)
{
    MockRendererUpload upload = {};
    upload.texture = graphics.textures[graphics.activeTexture - GL_TEXTURE1];
    upload.width = width;
    upload.height = height;
    upload.format = format;
    upload.type = type;
    const auto* bytes = static_cast<const unsigned char*>(pixels);
    const int bpp = type == GL_UNSIGNED_BYTE ? 4 : 2;
    upload.pixels.assign(bytes, bytes + width * height * bpp);
    graphics.uploads.push_back(upload);
}
void glTexParameteri(GLenum, GLenum, GLint) {}
void glTexParameterf(GLenum, GLenum, GLfloat) {}
void glVertexAttribPointer(GLuint index, GLint, GLenum, GLboolean, GLsizei, const void* data)
{
    auto& values = index == 0 ? graphics.vertices : graphics.texcoords;
    const auto* floats = static_cast<const float*>(data);
    std::copy(floats, floats + 8, values.begin());
}
void glEnableVertexAttribArray(GLuint) {}
void glDisableVertexAttribArray(GLuint) {}
void glDrawArrays(GLenum mode, GLint, GLsizei count)
{
    graphics.draws.push_back({graphics.program, graphics.textures, graphics.vertices,
                             graphics.texcoords, graphics.matrix, graphics.resolution,
                             graphics.alpha, mode, count});
}
void glViewport(GLint x, GLint y, GLsizei width, GLsizei height)
{
    graphics.viewport = {{x, y, width, height}};
}
void glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    graphics.clearColor = {{r, g, b, a}};
}
void glClear(GLbitfield)
{
    graphics.clearBoxes.push_back(graphics.scissorEnabled ? graphics.scissor : graphics.viewport);
}
void glEnable(GLenum capability)
{
    if (capability == GL_SCISSOR_TEST) graphics.scissorEnabled = true;
}
void glDisable(GLenum capability)
{
    if (capability == GL_SCISSOR_TEST) graphics.scissorEnabled = false;
}
GLboolean glIsEnabled(GLenum capability)
{
    return capability == GL_SCISSOR_TEST && graphics.scissorEnabled ? GL_TRUE : GL_FALSE;
}
void glBlendColor(GLfloat, GLfloat, GLfloat, GLfloat) {}
void glBlendFuncSeparate(GLenum, GLenum, GLenum, GLenum) {}
void glGetIntegerv(GLenum name, GLint* values)
{
    if (name == GL_CURRENT_PROGRAM) *values = graphics.program;
    else if (name == GL_VIEWPORT) std::copy(graphics.viewport.begin(), graphics.viewport.end(), values);
    else if (name == GL_SCISSOR_BOX) std::copy(graphics.scissor.begin(), graphics.scissor.end(), values);
}
void glGetFloatv(GLenum name, GLfloat* values)
{
    if (name == GL_COLOR_CLEAR_VALUE)
        std::copy(graphics.clearColor.begin(), graphics.clearColor.end(), values);
}
void glScissor(GLint x, GLint y, GLsizei width, GLsizei height)
{
    graphics.scissor = {{x, y, width, height}};
}
}
