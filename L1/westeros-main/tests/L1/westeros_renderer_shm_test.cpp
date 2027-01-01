#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "wayland-server.h"

#ifndef WL_SHM_FORMAT_BGRA8888
#define WL_SHM_FORMAT_BGRA8888 0x34324142
#endif
#ifndef WL_SHM_FORMAT_BGRX8888
#define WL_SHM_FORMAT_BGRX8888 0x34325842
#endif
#ifndef WL_SHM_FORMAT_ARGB4444
#define WL_SHM_FORMAT_ARGB4444 0x32315241
#endif

extern "C" {
struct wl_shm_buffer *wl_shm_buffer_get(struct wl_resource *resource);
void wl_shm_buffer_begin_access(struct wl_shm_buffer *buffer);
void wl_shm_buffer_end_access(struct wl_shm_buffer *buffer);
void *wl_shm_buffer_get_data(struct wl_shm_buffer *buffer);
int32_t wl_shm_buffer_get_stride(struct wl_shm_buffer *buffer);
uint32_t wl_shm_buffer_get_format(struct wl_shm_buffer *buffer);
int32_t wl_shm_buffer_get_width(struct wl_shm_buffer *buffer);
int32_t wl_shm_buffer_get_height(struct wl_shm_buffer *buffer);
}

#if defined(TEST_RENDERER_EMBEDDED)
#include "westeros-render-embedded.cpp"
#define TEST_RENDERER_TYPE WstRendererEMB
#define testRendererCommitShm wstRendererEMBCommitShm
#define testRendererFlushSurface wstRendererEMBFlushSurface
#else
#include "westeros-render-gl.cpp"
#define TEST_RENDERER_TYPE WstRendererGL
#define testRendererCommitShm wstRendererGLCommitShm
#define testRendererFlushSurface wstRendererGLFlushSurface
#endif

struct wl_shm_buffer
{
    void *data;
    int32_t width;
    int32_t height;
    int32_t stride;
    uint32_t format;
};

namespace {

wl_shm_buffer gShmBuffer = {};
int gBeginAccessCount = 0;
int gEndAccessCount = 0;

void setShmBuffer(std::vector<uint8_t> &data, int32_t width, int32_t height,
                  int32_t stride, uint32_t format)
{
    gShmBuffer.data = data.data();
    gShmBuffer.width = width;
    gShmBuffer.height = height;
    gShmBuffer.stride = stride;
    gShmBuffer.format = format;
    gBeginAccessCount = 0;
    gEndAccessCount = 0;
}

} // namespace

extern "C" {
struct wl_shm_buffer *wl_shm_buffer_get(struct wl_resource *resource)
{
    (void)resource;
    return &gShmBuffer;
}

void wl_shm_buffer_begin_access(struct wl_shm_buffer *buffer)
{
    (void)buffer;
    ++gBeginAccessCount;
}

void wl_shm_buffer_end_access(struct wl_shm_buffer *buffer)
{
    (void)buffer;
    ++gEndAccessCount;
}

void *wl_shm_buffer_get_data(struct wl_shm_buffer *buffer)
{
    return buffer->data;
}

int32_t wl_shm_buffer_get_stride(struct wl_shm_buffer *buffer)
{
    return buffer->stride;
}

uint32_t wl_shm_buffer_get_format(struct wl_shm_buffer *buffer)
{
    return buffer->format;
}

int32_t wl_shm_buffer_get_width(struct wl_shm_buffer *buffer)
{
    return buffer->width;
}

int32_t wl_shm_buffer_get_height(struct wl_shm_buffer *buffer)
{
    return buffer->height;
}
}

TEST(WesterosRendererShmL1Test, PaddedRowsTransformUsingStride)
{
    std::vector<uint8_t> data = {
        1, 2, 3, 4, 5, 6, 7, 8, 0xEE, 0xEE, 0xEE, 0xEE,
        9, 10, 11, 12, 13, 14, 15, 16, 0xDD, 0xDD, 0xDD, 0xDD
    };
    setShmBuffer(data, 2, 2, 12, WL_SHM_FORMAT_XRGB8888);

    TEST_RENDERER_TYPE renderer = {};
    WstRenderSurface surface = {};
    renderer.haveWaylandEGL = false;
    testRendererCommitShm(&renderer, &surface, reinterpret_cast<wl_resource*>(0x1));

    ASSERT_NE(nullptr, surface.mem);
#if defined(BIG_ENDIAN_CPU)
    const uint8_t expected[24] = {
        2, 3, 4, 0xFF, 6, 7, 8, 0xFF, 0xEE, 0xEE, 0xEE, 0xEE,
        10, 11, 12, 0xFF, 14, 15, 16, 0xFF, 0xDD, 0xDD, 0xDD, 0xDD
    };
#else
    const uint8_t expected[24] = {
        3, 2, 1, 0xFF, 7, 6, 5, 0xFF, 0xEE, 0xEE, 0xEE, 0xEE,
        11, 10, 9, 0xFF, 15, 14, 13, 0xFF, 0xDD, 0xDD, 0xDD, 0xDD
    };
#endif
    EXPECT_EQ(0, std::memcmp(expected, surface.mem, sizeof(expected)));
    EXPECT_EQ(1, gBeginAccessCount);
    EXPECT_EQ(1, gEndAccessCount);
    testRendererFlushSurface(&renderer, &surface);
    EXPECT_EQ(nullptr, surface.mem);
}

TEST(WesterosRendererShmL1Test, PaddedRowsTransformArgbWordsUsingStride)
{
    std::vector<uint8_t> data = {
        1, 2, 3, 4, 5, 6, 7, 8, 0xEE, 0xEE, 0xEE, 0xEE,
        9, 10, 11, 12, 13, 14, 15, 16, 0xDD, 0xDD, 0xDD, 0xDD
    };
    std::vector<uint8_t> expected = data;
    for (int y = 0; y < 2; ++y)
    {
        for (int x = 0; x < 2; ++x)
        {
            const size_t offset = static_cast<size_t>(y) * 12u + static_cast<size_t>(x) * 4u;
#if defined(BIG_ENDIAN_CPU)
            std::swap(expected[offset], expected[offset + 2]);
#else
            uint32_t pixel = 0;
            std::memcpy(&pixel, data.data() + offset, sizeof(pixel));
            pixel = (pixel << 8) | (pixel >> 24);
            std::memcpy(expected.data() + offset, &pixel, sizeof(pixel));
#endif
        }
    }
    setShmBuffer(data, 2, 2, 12, WL_SHM_FORMAT_BGRA8888);

    TEST_RENDERER_TYPE renderer = {};
    WstRenderSurface surface = {};
    renderer.haveWaylandEGL = false;
    testRendererCommitShm(&renderer, &surface, reinterpret_cast<wl_resource*>(0x1));

    ASSERT_NE(nullptr, surface.mem);
    EXPECT_EQ(0, std::memcmp(expected.data(), surface.mem, expected.size()));
    testRendererFlushSurface(&renderer, &surface);
}

TEST(WesterosRendererShmL1Test, RejectUnderStrideAndUnalignedRgb565Stride)
{
    std::vector<uint8_t> underStrided(14, 0);
    setShmBuffer(underStrided, 2, 2, 7, WL_SHM_FORMAT_XRGB8888);
    TEST_RENDERER_TYPE renderer = {};
    WstRenderSurface surface = {};
    renderer.haveWaylandEGL = false;

    testRendererCommitShm(&renderer, &surface, reinterpret_cast<wl_resource*>(0x1));
    EXPECT_EQ(nullptr, surface.mem);
    EXPECT_EQ(0, gBeginAccessCount);
    EXPECT_EQ(0, gEndAccessCount);

    std::vector<uint8_t> rgb565(6, 0);
    setShmBuffer(rgb565, 3, 1, 6, WL_SHM_FORMAT_RGB565);
    testRendererCommitShm(&renderer, &surface, reinterpret_cast<wl_resource*>(0x1));
    EXPECT_EQ(nullptr, surface.mem);
    EXPECT_EQ(0, gBeginAccessCount);
    EXPECT_EQ(0, gEndAccessCount);
}

TEST(WesterosRendererShmL1Test, FlushClearsMemoryAndCanBeRepeated)
{
    TEST_RENDERER_TYPE renderer = {};
    WstRenderSurface surface = {};
    surface.mem = static_cast<unsigned char*>(std::malloc(16));
    ASSERT_NE(nullptr, surface.mem);

    testRendererFlushSurface(&renderer, &surface);
    ASSERT_EQ(nullptr, surface.mem);
    testRendererFlushSurface(&renderer, &surface);
    EXPECT_EQ(nullptr, surface.mem);
}