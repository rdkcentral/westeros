#include <gtest/gtest.h>
#include <algorithm>
#include <cstdlib>
#include <ostream>
#include <string>
#include "renderer-graphics-mock.h"

// Separate executables avoid the modules' identical renderer_init entry points.
#ifdef TEST_EMBEDDED_RENDERER
#include "westeros-render-embedded.cpp"
using RendererBackend = WstRendererEMB;
#define createShader wstRendererEMBCreateShader
#define destroyShader wstRendererEMBDestroyShader
#else
#include "westeros-render-gl.cpp"
using RendererBackend = WstRendererGL;
#define createShader wstRendererGLCreateShader
#define destroyShader wstRendererGLDestroyShader
#endif

namespace
{
static int g_resolutionBeginCalls = 0;
static int g_resolutionEndCalls = 0;
static int g_delegateUpdateCalls = 0;

class ScopedEnvironment
{
public:
    explicit ScopedEnvironment(const char* name) : name(name)
    {
        const char* value = getenv(name);
        present = value != nullptr;
        if (present) previous = value;
        unsetenv(name);
    }
    ~ScopedEnvironment()
    {
        if (present) setenv(name, previous.c_str(), 1);
        else unsetenv(name);
    }
private:
    const char* name;
    bool present;
    std::string previous;
};

class RendererTest : public testing::Test
{
protected:
    void SetUp() override
    {
        mockRendererGraphicsReset();
        emitFPS = false;
        renderer.outputWidth = 1280;
        renderer.outputHeight = 720;
        renderer.nativeWindow = &nativeWindow;
        renderer.display = &display;
        renderer.matrix = matrix.data();
        renderer.alpha = 1.0f;
    }

    void TearDown() override
    {
        if (!renderer.renderer) return;
        auto* impl = backend();
        while (!impl->surfaces.empty())
            renderer.surfaceDestroy(&renderer, impl->surfaces.back());
        // The backend uses C allocation/free; release test-populated vector storage.
        std::vector<WstRenderSurface*>().swap(impl->surfaces);
#ifdef TEST_EMBEDDED_RENDERER
        wstRendererProcessDeadTextures(impl);
        std::vector<GLuint>().swap(impl->deadTextures);
#endif
        if (impl->textureShaderExternal)
        {
            destroyShader(impl->textureShaderExternal);
            impl->textureShaderExternal = nullptr;
        }
        renderer.renderTerm(&renderer);
    }

    RendererBackend* backend() { return static_cast<RendererBackend*>(renderer.renderer); }
    MockRendererGraphics& graphics() { return mockRendererGraphics(); }

    void initialize()
    {
        ASSERT_EQ(0, renderer_init(&renderer, 0, nullptr));
        ASSERT_NE(nullptr, renderer.renderer);
    }

    WstRenderSurface* surface()
    {
        return renderer.surfaceCreate(&renderer);
    }

    void commit(WstRenderSurface* surf, MockRendererBuffer& buffer)
    {
        renderer.surfaceCommit(&renderer, surf, &buffer.resource);
    }

    WstRenderer renderer = {};
    wl_display display = {};
    wl_display nestedDisplay = {};
    wl_surface nestedSurface = {};
    int nativeWindow = 0;
    std::array<float, 16> matrix = {{1, 0, 0, 0, 0, 1, 0, 0,
                                    0, 0, 1, 0, 0, 0, 0, 1}};
    ScopedEnvironment fastEnvironment{"WESTEROS_FAST_RENDER"};
    ScopedEnvironment glFpsEnvironment{"WESTEROS_RENDER_GL_FPS"};
    ScopedEnvironment embeddedFpsEnvironment{"WESTEROS_RENDER_EMBEDDED_FPS"};
};

TEST_F(RendererTest, InitializationBindsWaylandAndTerminationUnbindsOnce)
{
    initialize();
    ASSERT_TRUE(backend()->haveWaylandEGL);
    EXPECT_EQ(1, graphics().binds);
    renderer.renderTerm(&renderer);
    EXPECT_EQ(nullptr, renderer.renderer);
    EXPECT_EQ(1, graphics().unbinds);
    renderer.renderTerm(&renderer);
    EXPECT_EQ(1, graphics().unbinds);
}

class ExtensionTest : public RendererTest, public testing::WithParamInterface<int> {};

TEST_P(ExtensionTest, MissingOrFailedBindingFallsBackToShmRendering)
{
    switch (GetParam())
    {
        case 0: graphics().eglExtensions.clear(); break;
        case 1: graphics().missingProc = "eglBindWaylandDisplayWL"; break;
        case 2: graphics().missingProc = "eglUnbindWaylandDisplayWL"; break;
        case 3: graphics().missingProc = "eglQueryWaylandBufferWL"; break;
        case 4: graphics().bindWayland = false; break;
    }
    initialize();
    EXPECT_FALSE(backend()->haveWaylandEGL);
    auto* surf = surface();
    ASSERT_NE(nullptr, surf);
    MockRendererBuffer buffer;
    commit(surf, buffer);
    renderer.updateScene(&renderer);
    ASSERT_EQ(1u, graphics().draws.size());
    EXPECT_EQ(1u, graphics().uploads.size());
    EXPECT_EQ(0, graphics().unbinds);
}

INSTANTIATE_TEST_SUITE_P(WaylandSupport, ExtensionTest, testing::Range(0, 5));

TEST_F(RendererTest, ZOrderAndVisibilityControlDrawOrderAndGeometry)
{
    initialize();
    auto* bottom = surface();
    auto* middle = surface();
    auto* top = surface();
    ASSERT_NE(nullptr, bottom);
    ASSERT_NE(nullptr, middle);
    ASSERT_NE(nullptr, top);
    MockRendererBuffer buffer;
    commit(bottom, buffer);
    commit(middle, buffer);
    commit(top, buffer);
    renderer.surfaceSetZOrder(&renderer, bottom, 0.1f);
    renderer.surfaceSetZOrder(&renderer, top, 0.9f);
    renderer.surfaceSetGeometry(&renderer, bottom, 10, 20, 100, 50);
    renderer.surfaceSetOpacity(&renderer, bottom, 0.25f);
    renderer.surfaceSetVisible(&renderer, middle, false);
    EXPECT_EQ((std::vector<WstRenderSurface*>{bottom, middle, top}), backend()->surfaces);

    bool visible = true;
    EXPECT_FALSE(renderer.surfaceGetVisible(&renderer, middle, &visible));
    EXPECT_FALSE(visible);
    int gx, gy, gw, gh;
    renderer.surfaceGetGeometry(&renderer, bottom, &gx, &gy, &gw, &gh);
    EXPECT_EQ((std::array<int, 4>{{10, 20, 100, 50}}), (std::array<int, 4>{{gx, gy, gw, gh}}));
    float opacity = 0;
    EXPECT_FLOAT_EQ(0.25f, renderer.surfaceGetOpacity(&renderer, bottom, &opacity));
    float zorder = 0;
    EXPECT_FLOAT_EQ(0.1f, renderer.surfaceGetZOrder(&renderer, bottom, &zorder));

    renderer.updateScene(&renderer);
    ASSERT_EQ(2u, graphics().draws.size());
    const auto& draw = graphics().draws.front();
    EXPECT_EQ(bottom->textureId[0], draw.textures[0]);
    EXPECT_EQ(top->textureId[0], graphics().draws.back().textures[0]);
    EXPECT_EQ((std::array<float, 8>{{10, 20, 110, 20, 10, 70, 110, 70}}), draw.vertices);
    EXPECT_FLOAT_EQ(0.25f, draw.alpha);
    EXPECT_EQ(GL_TRIANGLE_STRIP, draw.mode);
    EXPECT_EQ(4, draw.count);

    renderer.surfaceSetVisible(&renderer, middle, true);
    renderer.surfaceSetZOrder(&renderer, top, 0.0f);
    graphics().draws.clear();
    renderer.updateScene(&renderer);
    ASSERT_EQ(3u, graphics().draws.size());
    EXPECT_EQ(top->textureId[0], graphics().draws.front().textures[0]);
    EXPECT_EQ(3u, graphics().uploads.size());
}

TEST_F(RendererTest, BufferResizeReplacesPixelStorageAndOnlyUploadsDirtyData)
{
    initialize();
    auto* surf = surface();
    ASSERT_NE(nullptr, surf);
    MockRendererBuffer buffer;
    commit(surf, buffer);
    renderer.updateScene(&renderer);
    EXPECT_FALSE(surf->memDirty);
    EXPECT_EQ(2, surf->width);
    EXPECT_EQ(2, surf->height);
    buffer.shm.width = 3;
    buffer.shm.height = 1;
    buffer.shm.stride = 12;
    buffer.shm.pixels.assign(12, 0x5A);
    commit(surf, buffer);
    ASSERT_TRUE(surf->memDirty);
    renderer.updateScene(&renderer);
    renderer.updateScene(&renderer);
    ASSERT_EQ(2u, graphics().uploads.size());
    EXPECT_EQ(3, graphics().uploads.back().width);
    EXPECT_EQ(1, graphics().uploads.back().height);
    EXPECT_EQ(buffer.shm.pixels, graphics().uploads.back().pixels);
    EXPECT_EQ(3, surf->width);
    EXPECT_EQ(1, surf->height);
    EXPECT_EQ(2, graphics().shmBegin);
    EXPECT_EQ(graphics().shmBegin, graphics().shmEnd);
}

struct ShmCase
{
    uint32_t format;
    bool wayland;
    GLenum glFormat;
    GLenum type;
    std::vector<unsigned char> input;
    std::vector<unsigned char> expected;
};

// Avoid GoogleTest's raw-byte fallback, which reads struct padding.
void PrintTo(const ShmCase& value, std::ostream* out)
{
    *out << "format=" << value.format << ", wayland=" << value.wayland
         << ", glFormat=" << value.glFormat << ", type=" << value.type;
}

class ShmFormatTest : public RendererTest, public testing::WithParamInterface<ShmCase> {};

TEST_P(ShmFormatTest, ConvertsChannelsAndAlphaBeforeTextureUpload)
{
    const auto& spec = GetParam();
    if (!spec.wayland) graphics().eglExtensions.clear();
    initialize();
    auto* surf = surface();
    ASSERT_NE(nullptr, surf);
    MockRendererBuffer buffer;
    buffer.shm.width = 1;
    buffer.shm.height = 1;
    buffer.shm.stride = spec.input.size();
    buffer.shm.format = spec.format;
    buffer.shm.pixels = spec.input;
    commit(surf, buffer);
    ASSERT_NE(nullptr, surf->mem);
    EXPECT_EQ(spec.expected, std::vector<unsigned char>(surf->mem, surf->mem + spec.expected.size()));
    renderer.updateScene(&renderer);
    ASSERT_EQ(1u, graphics().uploads.size());
    EXPECT_EQ(spec.glFormat, graphics().uploads[0].format);
    EXPECT_EQ(spec.type, graphics().uploads[0].type);
    EXPECT_EQ(spec.expected, graphics().uploads[0].pixels);
    EXPECT_EQ(1, graphics().shmBegin);
    EXPECT_EQ(1, graphics().shmEnd);
}

INSTANTIATE_TEST_SUITE_P(LittleEndianFormats, ShmFormatTest, testing::Values(
    ShmCase{WL_SHM_FORMAT_ARGB8888, true, GL_BGRA_EXT, GL_UNSIGNED_BYTE, {0x11,0x22,0x33,0x44}, {0x11,0x22,0x33,0x44}},
    ShmCase{WL_SHM_FORMAT_ARGB8888, false, GL_RGBA, GL_UNSIGNED_BYTE, {0x11,0x22,0x33,0x44}, {0x33,0x22,0x11,0x44}},
    ShmCase{WL_SHM_FORMAT_XRGB8888, true, GL_BGRA_EXT, GL_UNSIGNED_BYTE, {0x11,0x22,0x33,0x44}, {0x11,0x22,0x33,0xFF}},
    ShmCase{WL_SHM_FORMAT_XRGB8888, false, GL_RGBA, GL_UNSIGNED_BYTE, {0x11,0x22,0x33,0x44}, {0x33,0x22,0x11,0xFF}},
    ShmCase{WL_SHM_FORMAT_BGRA8888, true, GL_RGBA, GL_UNSIGNED_BYTE, {0x11,0x22,0x33,0x44}, {0x44,0x11,0x22,0x33}},
    ShmCase{WL_SHM_FORMAT_BGRX8888, true, GL_RGBA, GL_UNSIGNED_BYTE, {0x11,0x22,0x33,0x44}, {0xFF,0x11,0x22,0x33}},
    ShmCase{WL_SHM_FORMAT_RGB565, true, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, {0x11,0x22}, {0x11,0x22}},
    ShmCase{WL_SHM_FORMAT_ARGB4444, true, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, {0x11,0x22}, {0x11,0x22}}
));

class InvalidShmTest : public RendererTest, public testing::WithParamInterface<bool> {};

TEST_P(InvalidShmTest, RejectsUnsupportedFormatOrUnderStridedTransformWithoutAccess)
{
    graphics().eglExtensions.clear();
    initialize();
    auto* surf = surface();
    ASSERT_NE(nullptr, surf);
    MockRendererBuffer buffer;
    if (GetParam()) buffer.shm.stride = 4;
    else buffer.shm.format = 0xFFFFFFFF;
    commit(surf, buffer);
    EXPECT_EQ(nullptr, surf->mem);
    EXPECT_FALSE(surf->memDirty);
    EXPECT_EQ(0, graphics().shmBegin);
    EXPECT_EQ(0, graphics().shmEnd);
    renderer.updateScene(&renderer);
    EXPECT_TRUE(graphics().draws.empty());
    EXPECT_TRUE(graphics().uploads.empty());
}

INSTANTIATE_TEST_SUITE_P(InvalidBuffers, InvalidShmTest, testing::Bool());

class ImageFormatTest : public RendererTest, public testing::WithParamInterface<EGLint> {};

TEST_P(ImageFormatTest, ImportsSupportedPlanesAndRejectsUnsupportedTextureFormats)
{
    initialize();
    auto* surf = surface();
    ASSERT_NE(nullptr, surf);
    MockRendererBuffer buffer;
    buffer.isShm = false;
    buffer.textureFormat = GetParam();
    commit(surf, buffer);
    const int planes = GetParam() == EGL_TEXTURE_Y_UV_WL ? 2 :
                      (GetParam() == EGL_TEXTURE_RGB || GetParam() == EGL_TEXTURE_RGBA ? 1 : 0);
    EXPECT_EQ(planes, graphics().imagesCreated);
    if (!planes)
    {
        EXPECT_EQ(nullptr, surf->eglImage[0]);
        renderer.updateScene(&renderer);
        EXPECT_TRUE(graphics().draws.empty());
        return;
    }
    EXPECT_EQ(planes, surf->textureCount);
    if (planes == 2) EXPECT_EQ((std::vector<int>{0, 1}), graphics().imagePlanes);
    renderer.updateScene(&renderer);
    ASSERT_EQ(1u, graphics().draws.size());
    EXPECT_EQ(static_cast<size_t>(planes), graphics().imageTargets.size());
    EXPECT_TRUE(graphics().uploads.empty());
    if (planes == 2) EXPECT_NE(0u, graphics().draws[0].textures[1]);
}

INSTANTIATE_TEST_SUITE_P(WaylandImages, ImageFormatTest, testing::Values(
    EGL_TEXTURE_RGB, EGL_TEXTURE_RGBA, EGL_TEXTURE_Y_UV_WL,
    EGL_TEXTURE_Y_U_V_WL, EGL_TEXTURE_Y_XUXV_WL, EGLint(0x1234)));

TEST_F(RendererTest, RecommitAndNullCommitDestroyImagesAndTexturesExactlyOnce)
{
    initialize();
    auto* surf = surface();
    ASSERT_NE(nullptr, surf);
    MockRendererBuffer buffer;
    buffer.isShm = false;
    commit(surf, buffer);
    const EGLImageKHR firstImage = surf->eglImage[0];
    renderer.updateScene(&renderer);
    const GLuint firstTexture = surf->textureId[0];
    commit(surf, buffer);
    EXPECT_EQ(1, std::count(graphics().imagesDestroyed.begin(), graphics().imagesDestroyed.end(), firstImage));
    EXPECT_EQ(0u, surf->textureId[0]);
    renderer.updateScene(&renderer);
    const EGLImageKHR secondImage = surf->eglImage[0];
    const GLuint secondTexture = surf->textureId[0];
    renderer.surfaceCommit(&renderer, surf, nullptr);
    renderer.surfaceDestroy(&renderer, surf);
    renderer.updateScene(&renderer);
    EXPECT_EQ(1, std::count(graphics().imagesDestroyed.begin(), graphics().imagesDestroyed.end(), secondImage));
    EXPECT_EQ(1, std::count(graphics().deletedTextures.begin(), graphics().deletedTextures.end(), firstTexture));
    EXPECT_EQ(1, std::count(graphics().deletedTextures.begin(), graphics().deletedTextures.end(), secondTexture));
    EXPECT_TRUE(backend()->surfaces.empty());
}

TEST_F(RendererTest, FailedImageImportDoesNotGenerateTextureOrDraw)
{
    initialize();
    auto* surf = surface();
    ASSERT_NE(nullptr, surf);
    MockRendererBuffer buffer;
    buffer.isShm = false;
    graphics().failImage = true;
    commit(surf, buffer);
    renderer.updateScene(&renderer);
    EXPECT_EQ(nullptr, surf->eglImage[0]);
    EXPECT_EQ(0u, surf->textureId[0]);
    EXPECT_TRUE(graphics().draws.empty());
}

TEST_F(RendererTest, UnknownBufferDoesNotReplaceCommittedShm)
{
    initialize();
    auto* surf = surface();
    ASSERT_NE(nullptr, surf);
    MockRendererBuffer shm;
    commit(surf, shm);
    auto* memory = surf->mem;
    backend()->haveWaylandEGL = false;
    MockRendererBuffer unknown;
    unknown.isShm = false;
    commit(surf, unknown);
    EXPECT_EQ(memory, surf->mem);
    EXPECT_TRUE(surf->memDirty);
    // Restore ownership state so termination exercises the matching unbind.
    backend()->haveWaylandEGL = true;
}

TEST_F(RendererTest, ShaderCreationSelectsRgbYuvAndExternalSourcesAndReleasesPrograms)
{
    initialize();
    for (int type : {WstShaderType_rgb, WstShaderType_yuv, WstShaderType_external})
    {
        auto* shader = createShader(backend(), type);
        ASSERT_NE(nullptr, shader);
        ASSERT_NE(0u, shader->program);
        EXPECT_EQ(type == WstShaderType_yuv, shader->isYUV);
        destroyShader(shader);
    }
    ASSERT_EQ(6u, graphics().shaderSources.size());
    EXPECT_NE(std::string::npos, graphics().shaderSources[0].find(" * alpha"));
    EXPECT_NE(std::string::npos, graphics().shaderSources[2].find("textureuv"));
    EXPECT_NE(std::string::npos, graphics().shaderSources[4].find("samplerExternalOES"));
    EXPECT_EQ(6u, graphics().deletedShaders.size());
    EXPECT_EQ(3u, graphics().deletedPrograms.size());
    backend()->haveDmaBufImport = true;
    auto* yuv = createShader(backend(), WstShaderType_yuv);
    ASSERT_NE(nullptr, yuv);
    EXPECT_NE(std::string::npos, graphics().shaderSources[6].find("y_vec.r"));
    destroyShader(yuv);
}

class ShaderFailureTest : public RendererTest, public testing::WithParamInterface<int> {};

TEST_P(ShaderFailureTest, StopsAtDriverFailureWithoutSubmittingADraw)
{
    initialize();
    switch (GetParam())
    {
        case 0: graphics().failShaderCreate = true; break;
        case 1: graphics().compileShader = false; break;
        case 2: graphics().linkProgram = false; break;
        case 3: graphics().missingUniform = "resolution"; break;
        case 4: graphics().missingUniform = "matrix"; break;
        case 5: graphics().missingUniform = "alpha"; break;
        case 6: graphics().missingUniform = "texture"; break;
        case 7: graphics().missingUniform = "textureuv"; break;
    }
    // The current implementation returns a partial shader on driver errors.
    testing::internal::CaptureStdout();
    auto* shader = createShader(backend(), GetParam() == 7 ? WstShaderType_yuv : WstShaderType_rgb);
    const std::string error = testing::internal::GetCapturedStdout();
    const char* messages[] = {"glCreateShader", "compile error", "link error",
                              "'resolution'", "'matrix'", "'alpha'", "'texture'", "'textureuv'"};
    EXPECT_NE(std::string::npos, error.find(messages[GetParam()]));
    ASSERT_NE(nullptr, shader);
    if (GetParam() <= 1) EXPECT_EQ(0u, shader->program);
    if (GetParam() == 3) EXPECT_EQ(-1, shader->uniRes);
    if (GetParam() == 4) EXPECT_EQ(-1, shader->uniMatrix);
    if (GetParam() == 5) EXPECT_EQ(-1, shader->uniAlpha);
    if (GetParam() == 6) EXPECT_EQ(-1, shader->uniTexture);
    if (GetParam() == 7) EXPECT_EQ(-1, shader->uniTextureuv);
    EXPECT_TRUE(graphics().draws.empty());
    destroyShader(shader);
}

INSTANTIATE_TEST_SUITE_P(DriverErrors, ShaderFailureTest, testing::Range(0, 8));

TEST_F(RendererTest, InvertedImagesUseFlippedTextureCoordinates)
{
    initialize();
    auto* surf = surface();
    ASSERT_NE(nullptr, surf);
    MockRendererBuffer buffer;
    commit(surf, buffer);
    surf->invertedY = true;
    renderer.updateScene(&renderer);
    ASSERT_EQ(1u, graphics().draws.size());
    EXPECT_EQ((std::array<float, 8>{{0, 1, 1, 1, 0, 0, 1, 0}}), graphics().draws[0].texcoords);
}

TEST_F(RendererTest, FpsReportingWaitsPastFiveSecondsAndUsesElapsedTime)
{
#ifdef TEST_EMBEDDED_RENDERER
    ASSERT_EQ(0, setenv("WESTEROS_RENDER_EMBEDDED_FPS", "1", 1));
#else
    ASSERT_EQ(0, setenv("WESTEROS_RENDER_GL_FPS", "1", 1));
#endif
    initialize();
    ASSERT_TRUE(emitFPS);
    // Prime/reset the function's static reporting interval, also on repeated runs.
    static long long nextStart = 1000;
    const long long start = nextStart;
    nextStart += 20000;
    graphics().clockMs = start;
    renderer.updateScene(&renderer);
    graphics().clockMs = start + 6000;
    renderer.updateScene(&renderer);
    testing::internal::CaptureStdout();
    renderer.updateScene(&renderer);
    graphics().clockMs = start + 11000;
    renderer.updateScene(&renderer);
    EXPECT_EQ(std::string::npos, testing::internal::GetCapturedStdout().find("fps "));
    testing::internal::CaptureStdout();
    graphics().clockMs = start + 12000;
    renderer.updateScene(&renderer);
    EXPECT_NE(std::string::npos, testing::internal::GetCapturedStdout().find("fps 0.500000"));
}

#ifndef TEST_EMBEDDED_RENDERER
TEST_F(RendererTest, NestedOutputResizeResizesWindowAndUsesNewViewport)
{
    renderer.displayNested = &nestedDisplay;
    renderer.surfaceNested = &nestedSurface;
    initialize();
    EXPECT_EQ(1, graphics().windowsCreated);
    auto* surf = surface();
    ASSERT_NE(nullptr, surf);
    MockRendererBuffer buffer;
    commit(surf, buffer);
    renderer.outputWidth = 1920;
    renderer.outputHeight = 1080;
    renderer.updateScene(&renderer);
    ASSERT_EQ(1u, graphics().windowResizes.size());
    EXPECT_EQ((std::array<int, 2>{{1920, 1080}}), graphics().windowResizes[0]);
    EXPECT_EQ((std::array<int, 4>{{0, 0, 1920, 1080}}), graphics().viewport);
    ASSERT_EQ(1u, graphics().draws.size());
    EXPECT_EQ((std::array<float, 2>{{1920, 1080}}), graphics().draws[0].resolution);
    renderer.surfaceDestroy(&renderer, surf);
    std::vector<WstRenderSurface*>().swap(backend()->surfaces);
    renderer.renderTerm(&renderer);
    EXPECT_EQ(1, graphics().windowsDestroyed);
    EXPECT_EQ(1, graphics().eglSurfacesDestroyed);
}

class EglSetupFailureTest : public RendererTest, public testing::WithParamInterface<const char*> {};

TEST_P(EglSetupFailureTest, ReportsSetupFailureAndDoesNotCreateAContext)
{
    graphics().failEgl = GetParam();
    RendererBackend impl = {};
    impl.renderer = &renderer;
    impl.outputWidth = renderer.outputWidth;
    impl.outputHeight = renderer.outputHeight;
    EXPECT_FALSE(wstRendererGLSetupEGL(&impl));
    EXPECT_EQ(EGL_NO_CONTEXT, impl.eglContext);
    if (impl.eglSurface) eglDestroySurface(impl.eglDisplay, impl.eglSurface);
}

INSTANTIATE_TEST_SUITE_P(EglFailures, EglSetupFailureTest,
                        testing::Values("display", "initialize", "configs", "choose", "context"));

TEST_F(RendererTest, UnsuitableConfigurationStopsBeforeWindowCreation)
{
    graphics().suitableConfig = false;
    RendererBackend impl = {};
    impl.renderer = &renderer;
    EXPECT_FALSE(wstRendererGLSetupEGL(&impl));
    EXPECT_EQ(EGL_NO_CONTEXT, impl.eglContext);
    EXPECT_EQ(0, graphics().eglSurfacesCreated);
}

TEST_F(RendererTest, MissingOutputSurfaceSkipsSceneAndSwap)
{
    renderer.nativeWindow = nullptr;
    initialize();
    EXPECT_EQ(EGL_NO_SURFACE, backend()->eglSurface);
    renderer.updateScene(&renderer);
    EXPECT_TRUE(graphics().draws.empty());
    EXPECT_EQ(0, graphics().swaps);
}
#else
TEST_F(RendererTest, FallsBackToDefaultDisplayWhenNoCurrentDisplayExists)
{
    graphics().noCurrentDisplay = true;
    initialize();
    EXPECT_NE(EGL_NO_DISPLAY, backend()->eglDisplay);
    EXPECT_TRUE(backend()->haveWaylandEGL);
}

TEST_F(RendererTest, TransformAndFboHintsSetMatrixAlphaAndResolutionAndRestoreProgram)
{
    initialize();
    auto* surf = surface();
    ASSERT_NE(nullptr, surf);
    MockRendererBuffer buffer;
    commit(surf, buffer);
    renderer.surfaceSetOpacity(&renderer, surf, 0.5f);
    matrix[0] = 2;
    matrix[5] = 3;
    matrix[12] = 40;
    renderer.alpha = 0.5f;
    renderer.hints = WstHints_applyTransform | WstHints_fboTarget;
    renderer.outputWidth = 640;
    renderer.outputHeight = 480;
    graphics().program = 42;
    renderer.updateScene(&renderer);
    ASSERT_EQ(1u, graphics().draws.size());
    EXPECT_EQ(matrix, graphics().draws[0].matrix);
    EXPECT_FLOAT_EQ(0.25f, graphics().draws[0].alpha);
    EXPECT_EQ((std::array<float, 2>{{640, 480}}), graphics().draws[0].resolution);
    EXPECT_EQ(42u, graphics().program);
    EXPECT_EQ(0, graphics().swaps);
}

class CropTest : public RendererTest, public testing::WithParamInterface<bool> {};

TEST_P(CropTest, CropChangesUvsAndGeometryChangeClearsCrop)
{
    initialize();
    auto* surf = surface();
    ASSERT_NE(nullptr, surf);
    MockRendererBuffer buffer;
    commit(surf, buffer);
    renderer.surfaceSetGeometry(&renderer, surf, 0, 0, 100, 50);
    surf->invertedY = GetParam();
    renderer.surfaceSetCrop(&renderer, surf, 0.25f, 0.125f, 0.5f, 0.75f);
    ASSERT_TRUE(surf->haveCrop);
    renderer.updateScene(&renderer);
    ASSERT_EQ(1u, graphics().draws.size());
    const float top = GetParam() ? 0.875f : 0.125f;
    const float bottom = GetParam() ? 0.125f : 0.875f;
    EXPECT_EQ((std::array<float, 8>{{0.25f, top, 0.75f, top, 0.25f, bottom, 0.75f, bottom}}),
              graphics().draws[0].texcoords);
    renderer.surfaceSetGeometry(&renderer, surf, 10, 20, 200, 100);
    EXPECT_FALSE(surf->haveCrop);
}

INSTANTIATE_TEST_SUITE_P(CropOrientation, CropTest, testing::Bool());

class HolePunchTest : public RendererTest, public testing::WithParamInterface<bool> {};

TEST_P(HolePunchTest, ConvertsTopOriginAndRestoresScissorAndClearColor)
{
    initialize();
    graphics().scissorEnabled = GetParam();
    const auto color = graphics().clearColor;
    const auto box = graphics().scissor;
    renderer.holePunch(&renderer, 10, 20, 100, 50);
    ASSERT_EQ(1u, graphics().clearBoxes.size());
    EXPECT_EQ((std::array<int, 4>{{10, 650, 100, 50}}), graphics().clearBoxes[0]);
    EXPECT_EQ(color, graphics().clearColor);
    EXPECT_EQ(GetParam(), graphics().scissorEnabled);
    if (GetParam()) EXPECT_EQ(box, graphics().scissor);
}

INSTANTIATE_TEST_SUITE_P(ScissorState, HolePunchTest, testing::Bool());

TEST_F(RendererTest, DestroyQueuesTexturesUntilNextSceneAndDeletesThemOnce)
{
    initialize();
    auto* surf = surface();
    ASSERT_NE(nullptr, surf);
    MockRendererBuffer buffer;
    commit(surf, buffer);
    renderer.updateScene(&renderer);
    const GLuint texture = surf->textureId[0];
    renderer.surfaceDestroy(&renderer, surf);
    EXPECT_TRUE(graphics().deletedTextures.empty());
    EXPECT_EQ((std::vector<GLuint>{texture}), backend()->deadTextures);
    renderer.updateScene(&renderer);
    renderer.updateScene(&renderer);
    EXPECT_EQ((std::vector<GLuint>{texture}), graphics().deletedTextures);
    EXPECT_TRUE(backend()->deadTextures.empty());
}

TEST_F(RendererTest, DelegateUpdateSceneAndResolutionCallbacksUseRendererMethodSlots)
{
    initialize();
    g_resolutionBeginCalls = 0;
    g_resolutionEndCalls = 0;
    g_delegateUpdateCalls = 0;
    std::vector<WstRect> rects;

    renderer.resolutionChangeBegin = [](WstRenderer*)
    {
        ++g_resolutionBeginCalls;
    };
    renderer.resolutionChangeEnd = [](WstRenderer*)
    {
        ++g_resolutionEndCalls;
    };
    renderer.delegateUpdateScene = [](WstRenderer*, std::vector<WstRect>& passed)
    {
        ++g_delegateUpdateCalls;
        passed.push_back({5, 6, 70, 80});
    };

    WstRendererResolutionChangeBegin(&renderer);
    WstRendererResolutionChangeEnd(&renderer);
    WstRendererDelegateUpdateScene(&renderer, rects);
    EXPECT_EQ(1, g_resolutionBeginCalls);
    EXPECT_EQ(1, g_resolutionEndCalls);
    EXPECT_EQ(1, g_delegateUpdateCalls);
    ASSERT_EQ(1u, rects.size());
    EXPECT_EQ((std::array<int, 4>{{5, 6, 70, 80}}),
              (std::array<int, 4>{{rects[0].x, rects[0].y, rects[0].width, rects[0].height}}));

    renderer.resolutionChangeBegin = nullptr;
    renderer.resolutionChangeEnd = nullptr;
    renderer.delegateUpdateScene = nullptr;
    WstRendererResolutionChangeBegin(&renderer);
    WstRendererResolutionChangeEnd(&renderer);
    WstRendererDelegateUpdateScene(&renderer, rects);
    EXPECT_EQ(1u, rects.size());
}

class FastPathTest : public RendererTest
{
protected:
    void SetUp() override
    {
        RendererTest::SetUp();
        initialize();
        ASSERT_NE(nullptr, renderer.renderer);
        fast.renderer = this;
        fast.surfaceCreate = [](WstRenderer* renderer) -> WstRenderSurface*
        {
            auto* test = static_cast<FastPathTest*>(renderer->renderer);
            ++test->creates;
            if (test->creates == test->failCreateAt) return nullptr;
            return new WstRenderSurface{};
        };
        fast.surfaceDestroy = [](WstRenderer* renderer, WstRenderSurface* surf)
        {
            ++static_cast<FastPathTest*>(renderer->renderer)->destroys;
            delete surf;
        };
        fast.surfaceSetGeometry = [](WstRenderer*, WstRenderSurface* surf, int x, int y, int w, int h)
        {
            surf->x = x; surf->y = y; surf->width = w; surf->height = h;
        };
        fast.surfaceGetGeometry = [](WstRenderer*, WstRenderSurface* surf, int* x, int* y, int* w, int* h)
        {
            *x = surf->x; *y = surf->y; *w = surf->width; *h = surf->height;
        };
        fast.surfaceSetOpacity = [](WstRenderer*, WstRenderSurface* surf, float value) { surf->opacity = value; };
        fast.surfaceGetOpacity = [](WstRenderer*, WstRenderSurface* surf, float* value)
        {
            *value = surf->opacity;
            return *value;
        };
        fast.surfaceSetZOrder = [](WstRenderer*, WstRenderSurface* surf, float value) { surf->zorder = value; };
        fast.surfaceGetZOrder = [](WstRenderer*, WstRenderSurface* surf, float* value)
        {
            *value = surf->zorder;
            return *value;
        };
        fast.surfaceSetVisible = [](WstRenderer*, WstRenderSurface* surf, bool value) { surf->visible = value; };
        fast.surfaceGetVisible = [](WstRenderer*, WstRenderSurface* surf, bool* value)
        {
            *value = surf->visible;
            return *value;
        };
        fast.surfaceCommit = [](WstRenderer* renderer, WstRenderSurface*, wl_resource* resource)
        {
            auto* test = static_cast<FastPathTest*>(renderer->renderer);
            ++test->commits;
            test->lastResource = resource;
        };
        fast.delegateUpdateScene = [](WstRenderer* renderer, std::vector<WstRect>& rects)
        {
            ++static_cast<FastPathTest*>(renderer->renderer)->delegations;
            rects.push_back({10, 20, 100, 50});
        };
        backend()->rendererFast = &fast;
    }

    void TearDown() override
    {
        if (renderer.renderer)
        {
            wstRendererDeactivateFastPath(backend());
            backend()->rendererFast = nullptr;
            backend()->fastPathActive = false;
        }
        RendererTest::TearDown();
    }

    WstRenderer fast = {};
    int creates = 0;
    int destroys = 0;
    int failCreateAt = -1;
    int commits = 0;
    int delegations = 0;
    wl_resource* lastResource = nullptr;
};

TEST_F(FastPathTest, ActivationCopiesPropertiesAndDelegatesCommitAndScene)
{
    auto* surf = surface();
    ASSERT_NE(nullptr, surf);
    renderer.surfaceSetGeometry(&renderer, surf, 10, 20, 100, 50);
    renderer.surfaceSetOpacity(&renderer, surf, 0.25f);
    renderer.surfaceSetZOrder(&renderer, surf, 0.8f);
    renderer.fastHint = true;
    MockRendererBuffer buffer;
    commit(surf, buffer);
    ASSERT_TRUE(backend()->fastPathActive);
    ASSERT_NE(nullptr, surf->surfaceFast);
    EXPECT_EQ(10, surf->surfaceFast->x);
    EXPECT_EQ(50, surf->surfaceFast->height);
    EXPECT_FLOAT_EQ(0.25f, surf->surfaceFast->opacity);
    EXPECT_FLOAT_EQ(0.8f, surf->surfaceFast->zorder);
    EXPECT_EQ(1, commits);
    EXPECT_EQ(&buffer.resource, lastResource);
    renderer.updateScene(&renderer);
    EXPECT_EQ(1, delegations);
    EXPECT_TRUE(renderer.needHolePunch);
    ASSERT_EQ(1u, renderer.rects.size());
    EXPECT_EQ(100, renderer.rects[0].width);
    EXPECT_TRUE(graphics().draws.empty());

    renderer.surfaceSetVisible(&renderer, surf, false);
    bool visible = true;
    EXPECT_FALSE(renderer.surfaceGetVisible(&renderer, surf, &visible));
    EXPECT_FALSE(visible);
    renderer.surfaceSetGeometry(&renderer, surf, 30, 40, 200, 150);
    int x, y, w, h;
    renderer.surfaceGetGeometry(&renderer, surf, &x, &y, &w, &h);
    EXPECT_EQ(30, x);
    EXPECT_EQ(40, y);
    EXPECT_EQ(200, w);
    EXPECT_EQ(150, h);
    renderer.surfaceSetOpacity(&renderer, surf, 0.75f);
    float opacity;
    EXPECT_FLOAT_EQ(0.75f, renderer.surfaceGetOpacity(&renderer, surf, &opacity));
    renderer.surfaceSetZOrder(&renderer, surf, 0.2f);
    float zorder;
    EXPECT_FLOAT_EQ(0.2f, renderer.surfaceGetZOrder(&renderer, surf, &zorder));
}

TEST_F(FastPathTest, DisablingFastHintDestroysDelegatesAndResumesShmRendering)
{
    auto* surf = surface();
    ASSERT_NE(nullptr, surf);
    renderer.fastHint = true;
    MockRendererBuffer buffer;
    commit(surf, buffer);
    ASSERT_NE(nullptr, surf->surfaceFast);
    surf->surfaceFast->x = 25;
    renderer.fastHint = false;
    commit(surf, buffer);
    EXPECT_FALSE(backend()->fastPathActive);
    EXPECT_EQ(nullptr, surf->surfaceFast);
    EXPECT_EQ(1, destroys);
    EXPECT_EQ(25, surf->x);
    renderer.updateScene(&renderer);
    ASSERT_EQ(1u, graphics().draws.size());
    EXPECT_FLOAT_EQ(25, graphics().draws[0].vertices[0]);
    EXPECT_EQ(0, delegations);
}

TEST_F(FastPathTest, PartialActivationFailureFallsBackAndCanCleanUpCreatedDelegate)
{
    auto* first = surface();
    auto* second = surface();
    ASSERT_NE(nullptr, first);
    ASSERT_NE(nullptr, second);
    failCreateAt = 2;
    renderer.fastHint = true;
    MockRendererBuffer buffer;
    commit(first, buffer);
    EXPECT_FALSE(backend()->fastPathActive);
    EXPECT_EQ(0, commits);
    EXPECT_NE(nullptr, first->surfaceFast);
    EXPECT_EQ(nullptr, second->surfaceFast);
    EXPECT_NE(nullptr, first->mem);
    wstRendererDeactivateFastPath(backend());
    EXPECT_EQ(1, destroys);
    EXPECT_EQ(nullptr, first->surfaceFast);
}

TEST_F(FastPathTest, HolePunchDelegationTransformsVisibleSurfaceRectangle)
{
    auto* surf = surface();
    ASSERT_NE(nullptr, surf);
    renderer.surfaceSetGeometry(&renderer, surf, 10, 20, 100, 50);
    renderer.fastHint = true;
    renderer.hints = WstHints_holePunch;
    matrix[0] = 2;
    matrix[5] = 3;
    matrix[12] = 4;
    matrix[13] = 5;
    renderer.updateScene(&renderer);
    ASSERT_TRUE(backend()->fastPathActive);
    ASSERT_EQ(1u, graphics().clearBoxes.size());
    EXPECT_EQ((std::array<int, 4>{{24, 505, 200, 150}}), graphics().clearBoxes[0]);
    EXPECT_FALSE(renderer.needHolePunch);
    EXPECT_EQ(1, delegations);
}
#endif
}
