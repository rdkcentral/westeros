#ifndef WESTEROS_L1_RENDERER_GRAPHICS_MOCK_H
#define WESTEROS_L1_RENDERER_GRAPHICS_MOCK_H

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <array>
#include <string>
#include <vector>
#include "wayland-server.h"

// The shared L1 Wayland stub only declares the compositor's SHM formats.
constexpr uint32_t WL_SHM_FORMAT_BGRA8888 = 0x34324142;
constexpr uint32_t WL_SHM_FORMAT_BGRX8888 = 0x34325842;
constexpr uint32_t WL_SHM_FORMAT_ARGB4444 = 0x32315241;

extern "C"
{
wl_shm_buffer* wl_shm_buffer_get(wl_resource* resource);
void* wl_shm_buffer_get_data(wl_shm_buffer* buffer);
int32_t wl_shm_buffer_get_width(wl_shm_buffer* buffer);
int32_t wl_shm_buffer_get_height(wl_shm_buffer* buffer);
int32_t wl_shm_buffer_get_stride(wl_shm_buffer* buffer);
uint32_t wl_shm_buffer_get_format(wl_shm_buffer* buffer);
}

struct wl_shm_buffer
{
    int width = 2;
    int height = 2;
    int stride = 8;
    uint32_t format = WL_SHM_FORMAT_ARGB8888;
    std::vector<unsigned char> pixels;
};

struct MockRendererBuffer
{
    wl_resource resource = {};
    wl_shm_buffer shm;
    bool isShm = true;
    EGLint textureFormat = EGL_TEXTURE_RGBA;

    MockRendererBuffer();
    MockRendererBuffer(const MockRendererBuffer&) = delete;
    MockRendererBuffer& operator=(const MockRendererBuffer&) = delete;
};

struct MockRendererDraw
{
    GLuint program;
    std::array<GLuint, 2> textures;
    std::array<float, 8> vertices;
    std::array<float, 8> texcoords;
    std::array<float, 16> matrix;
    std::array<float, 2> resolution;
    float alpha;
    GLenum mode;
    GLsizei count;
};

struct MockRendererUpload
{
    GLuint texture;
    GLint width;
    GLint height;
    GLenum format;
    GLenum type;
    std::vector<unsigned char> pixels;
};

struct MockRendererGraphics
{
    std::string eglExtensions = "EGL_WL_bind_wayland_display";
    std::string glExtensions;
    std::string missingProc;
    std::string failEgl;
    bool noCurrentDisplay = false;
    bool bindWayland = true;
    bool failImage = false;
    bool failShaderCreate = false;
    bool compileShader = true;
    bool linkProgram = true;
    std::string missingUniform;
    int configCount = 1;
    bool suitableConfig = true;
    int shmBegin = 0;
    int shmEnd = 0;
    int binds = 0;
    int unbinds = 0;
    int swaps = 0;
    int windowsCreated = 0;
    int windowsDestroyed = 0;
    std::vector<std::array<int, 2>> windowResizes;
    int eglSurfacesCreated = 0;
    int eglSurfacesDestroyed = 0;
    int imagesCreated = 0;
    long long clockMs = 1000;
    std::vector<EGLImageKHR> imagesDestroyed;
    std::vector<int> imagePlanes;
    std::vector<EGLImageKHR> imageTargets;
    std::vector<GLuint> deletedTextures;
    std::vector<GLuint> deletedShaders;
    std::vector<GLuint> deletedPrograms;
    std::vector<std::string> shaderSources;
    std::vector<MockRendererDraw> draws;
    std::vector<MockRendererUpload> uploads;
    std::vector<std::array<int, 4>> clearBoxes;
    std::array<int, 4> viewport = {{0, 0, 1280, 720}};
    std::array<int, 4> scissor = {{3, 4, 5, 6}};
    std::array<float, 4> clearColor = {{0.1f, 0.2f, 0.3f, 0.4f}};
    bool scissorEnabled = false;
    GLuint program = 77;
    GLuint nextId = 100;
    GLenum activeTexture = GL_TEXTURE1;
    std::array<GLuint, 2> textures = {{0, 0}};
    std::array<float, 8> vertices = {};
    std::array<float, 8> texcoords = {};
    std::array<float, 16> matrix = {};
    std::array<float, 2> resolution = {};
    float alpha = 1.0f;
};

MockRendererGraphics& mockRendererGraphics();
void mockRendererGraphicsReset();

#endif
