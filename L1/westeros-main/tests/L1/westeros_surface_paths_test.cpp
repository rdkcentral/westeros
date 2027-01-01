/*
 * Copyright 2026 RDK Management
 * Licensed under the Apache License, Version 2.0.
 * See the repository LICENSE for details.
 */
#include <gtest/gtest.h>
#include <algorithm>
#include <cstdint>
#include <future>
#include <string>
#include <thread>

#include "westeros-compositor.cpp"
#include "wayland-server-mock-track.h"

// Startup's orphan-file cleanup must not scan or delete the host's /tmp files.
extern "C" DIR *__real_opendir(const char *path);
extern "C" DIR *__wrap_opendir(const char *path)
{
    if (strcmp(path, "/tmp") == 0)
    {
        errno = EACCES;
        return nullptr;
    }
    return __real_opendir(path);
}

static bool failNextEventFd = false;
extern "C" int __real_eventfd(unsigned int initval, int flags);
extern "C" int __wrap_eventfd(unsigned int initval, int flags)
{
    if (failNextEventFd)
    {
        failNextEventFd = false;
        errno = EMFILE;
        return -1;
    }
    return __real_eventfd(initval, flags);
}

namespace {

struct RenderObservation
{
    std::vector<wl_resource*> commits;
    int updates = 0;
    std::vector<WstRect> returnedRects;
    std::vector<WstRect> punchedRects;
    std::vector<WstRenderSurface*> watchedSurfaces;
    std::vector<bool> visibleDuringUpdate;
    std::vector<int> resolutionChanges;
};

void recordCommit(WstRenderer *renderer, WstRenderSurface *, wl_resource *buffer)
{
    static_cast<RenderObservation*>(renderer->renderer)->commits.push_back(buffer);
}

void recordUpdate(WstRenderer *renderer)
{
    auto *observation = static_cast<RenderObservation*>(renderer->renderer);
    ++observation->updates;
    renderer->rects = observation->returnedRects;
    observation->visibleDuringUpdate.clear();
    for (auto *surface : observation->watchedSurfaces)
    {
        bool visible = false;
        WstRendererSurfaceGetVisible(renderer, surface, &visible);
        observation->visibleDuringUpdate.push_back(visible);
    }
}

void recordHolePunch(WstRenderer *renderer, int x, int y, int width, int height)
{
    static_cast<RenderObservation*>(renderer->renderer)->punchedRects.push_back({x, y, width, height});
}

void expectRect(const WstRect &rect, int x, int y, int width, int height)
{
    EXPECT_EQ(x, rect.x);
    EXPECT_EQ(y, rect.y);
    EXPECT_EQ(width, rect.width);
    EXPECT_EQ(height, rect.height);
}

} // namespace

class WesterosSurfacePathsTest : public testing::Test
{
protected:
    void SetUp() override
    {
        mockResourceTrackingReset();
        wctx = WstCompositorCreate();
        ASSERT_NE(nullptr, wctx);
        ctx = wctx->ctx;
        // Do not let device/runtime environment variables choose the tested path.
        ctx->betterBufferSync = false;
        ctx->betterBufferHandling = false;
        ctx->betterFrameDone = false;
        ctx->betterInvalidate = false;
        ctx->frameDoneWatchdog = false;
        ctx->renderer = WstRendererCreate("mock", 0, nullptr, nullptr, nullptr);
        ASSERT_NE(nullptr, ctx->renderer);
        ctx->renderer->renderer = &render;
        ctx->renderer->surfaceCommit = recordCommit;
        ctx->renderer->updateScene = recordUpdate;
        client = new wl_client{};
        clientInfo = static_cast<WstClientInfo*>(calloc(1, sizeof(WstClientInfo)));
        ASSERT_NE(nullptr, clientInfo);
        clientInfo->ctx = ctx;
        clientInfo->wctx = wctx;
        wl_list_init(&clientInfo->destroyListener.link);
        ctx->clientInfoMap[client] = clientInfo;
        compositor = wl_resource_create(client, &wl_compositor_interface, 3, nextId++);
        ASSERT_NE(nullptr, compositor);
        wl_resource_set_implementation(compositor, &compositor_interface, ctx, nullptr);
    }

    void TearDown() override
    {
        if (client)
        {
            mockClientDestroyResourcesInIdOrder(client);
            EXPECT_EQ(0, mockResourceLiveCountForClient(client));
        }
        EXPECT_EQ(0, mockResourceInvalidDestroyCount());
        EXPECT_EQ(0, mockInvalidBufferReleaseCount());
        if (ctx)
        {
            ctx->clientInfoMap.erase(client);
            if (ctx->seat) wstSeatTerm(ctx);
            if (ctx->finishFrameFd >= 0)
            {
                close(ctx->finishFrameFd);
                ctx->finishFrameFd = -1;
            }
            if (ctx->output) wstOutputTerm(ctx);
            if (ctx->display) wl_display_destroy(ctx->display);
            ctx->display = nullptr;
            WstRendererDestroy(ctx->renderer);
            ctx->renderer = nullptr;
        }
        free(clientInfo);
        delete client;
	// Tests may temporarily mark the owning compositor as virtual.
        if (wctx) wctx->isVirtual = false;
        WstCompositorDestroy(wctx);
    }

    WstSurface *createSurface()
    {
        const uint32_t id = nextId++;
        wstICompositorCreateSurface(client, compositor, id);
        for (const auto &entry : ctx->surfaceInfoMap)
        {
            if (entry.first->id == id) return entry.second->surface;
        }
        ADD_FAILURE() << "Surface creation failed";
        return nullptr;
    }

    wl_resource *createBuffer()
    {
        wl_resource *buffer = wl_resource_create(client, &wl_buffer_interface, 1, nextId++);
        EXPECT_NE(nullptr, buffer);
        return buffer;
    }

    void attach(WstSurface *surface, wl_resource *buffer)
    {
        wstISurfaceAttach(client, surface->resource, buffer, 13, 27);
    }

    void commit(WstSurface *surface)
    {
        wstISurfaceCommit(client, surface->resource);
    }

    WstSurfaceFrameCallback *requestFrame(WstSurface *surface)
    {
        wstISurfaceFrame(client, surface->resource, nextId++);
        WstSurfaceFrameCallback *callback;
        return wl_container_of(surface->frameCallbackList.prev, callback, link);
    }

    WstCompositor *wctx = nullptr;
    WstContext *ctx = nullptr;
    wl_client *client = nullptr;
    WstClientInfo *clientInfo = nullptr;
    wl_resource *compositor = nullptr;
    uint32_t nextId = 1;
    RenderObservation render;
};

class BufferHandlingTest : public WesterosSurfacePathsTest,
                           public testing::WithParamInterface<bool>
{
protected:
    void SetUp() override
    {
        WesterosSurfacePathsTest::SetUp();
        if (ctx) ctx->betterBufferHandling = GetParam();
    }
};

TEST_P(BufferHandlingTest, ReattachingSamePendingBufferKeepsOneListener)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    auto *buffer = createBuffer();
    attach(surface, buffer);
    attach(surface, buffer);
    EXPECT_EQ(buffer, surface->attachedBufferResource);
    EXPECT_EQ(13, surface->attachedX);
    EXPECT_EQ(27, surface->attachedY);
    EXPECT_EQ(1, wl_list_length(&buffer->destroy_signal));
    EXPECT_EQ(0, mockBufferReleaseCount(buffer));
    EXPECT_TRUE(render.commits.empty());
}

TEST_P(BufferHandlingTest, ThreeCommitsReleaseBuffersInConfiguredOrder)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    auto *a = createBuffer();
    auto *b = createBuffer();
    auto *c = createBuffer();
    attach(surface, a);
    commit(surface);
    EXPECT_EQ(0, mockBufferReleaseCount(a));
    attach(surface, b);
    commit(surface);
    EXPECT_EQ(GetParam() ? 1 : 0, mockBufferReleaseCount(a));
    EXPECT_EQ(b, GetParam() ? surface->detachedBufferResource : surface->attachedBufferResource);
    attach(surface, c);
    commit(surface);
    EXPECT_EQ(1, mockBufferReleaseCount(a));
    EXPECT_EQ(GetParam() ? 1 : 0, mockBufferReleaseCount(b));
    EXPECT_EQ(0, mockBufferReleaseCount(c));
    EXPECT_EQ((std::vector<wl_resource*>{a, b, c}), render.commits);
    EXPECT_EQ(3, surface->commitCount);
    EXPECT_TRUE(ctx->needRepaint);
    EXPECT_TRUE(wctx->clientCommit);
    EXPECT_EQ(1000, wctx->clientCommitPid);
}

TEST_P(BufferHandlingTest, ReplacingUncommittedBufferDoesNotSendItToRenderer)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    auto *a = createBuffer();
    auto *b = createBuffer();
    attach(surface, a);
    attach(surface, b);
    EXPECT_EQ(GetParam() ? 1 : 0, mockBufferReleaseCount(a));
    commit(surface);
    EXPECT_EQ((std::vector<wl_resource*>{b}), render.commits);
    if (!GetParam()) wstCompositorReleaseDetachedBuffers(ctx);
    EXPECT_EQ(1, mockBufferReleaseCount(a));
    EXPECT_TRUE(wl_list_empty(&a->destroy_signal));
}

TEST_P(BufferHandlingTest, DestroyedBufferIsNotCommittedOrReleasedAgain)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    auto *a = createBuffer();
    auto *b = createBuffer();
    attach(surface, a);
    commit(surface);
    attach(surface, b);
    ASSERT_EQ(a, surface->detachedBufferResource);
    ASSERT_EQ(b, surface->attachedBufferResource);
    wl_resource_destroy(a);
    wl_resource_destroy(b);
    EXPECT_EQ(nullptr, surface->detachedBufferResource);
    EXPECT_EQ(nullptr, surface->attachedBufferResource);
    commit(surface);
    wstCompositorReleaseDetachedBuffers(ctx);
    EXPECT_EQ(nullptr, render.commits.back());
    EXPECT_EQ(0, mockInvalidBufferReleaseCount());
}

TEST_P(BufferHandlingTest, SurfaceDestroyedWithPendingBuffersReleasesEachOnce)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    auto *a = createBuffer();
    auto *b = createBuffer();
    attach(surface, a);
    commit(surface);
    attach(surface, b);
    wl_resource_destroy(surface->resource);
    EXPECT_EQ(1, mockBufferReleaseCount(a));
    EXPECT_EQ(1, mockBufferReleaseCount(b));
    EXPECT_TRUE(wl_list_empty(&a->destroy_signal));
    EXPECT_TRUE(wl_list_empty(&b->destroy_signal));
    EXPECT_TRUE(ctx->surfaces.empty());
}

TEST_P(BufferHandlingTest, ComposeReleasesDetachedBuffersOnlyInLegacyMode)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    auto *a = createBuffer();
    auto *b = createBuffer();
    attach(surface, a);
    commit(surface);
    attach(surface, b);
    wstCompositorComposeFrame(ctx, 123);
    EXPECT_EQ(1, render.updates);
    EXPECT_FALSE(ctx->needRepaint);
    EXPECT_EQ(GetParam() ? 0 : 1, mockBufferReleaseCount(a));
    wstCompositorComposeFrame(ctx, 124);
    EXPECT_EQ(GetParam() ? 0 : 1, mockBufferReleaseCount(a));
}

INSTANTIATE_TEST_SUITE_P(LegacyAndOptimized, BufferHandlingTest, testing::Bool());

TEST_F(WesterosSurfacePathsTest, NullCommitDoesNotReleaseAnotherSurfacesDisplayedBuffer)
{
    ctx->betterBufferHandling = true;
    auto *first = createSurface();
    auto *second = createSurface();
    ASSERT_NE(nullptr, first);
    ASSERT_NE(nullptr, second);
    auto *a = createBuffer();
    auto *b = createBuffer();
    attach(first, a);
    commit(first);
    attach(second, b);
    commit(second);
    attach(first, nullptr);
    commit(first);
    EXPECT_EQ(1, mockBufferReleaseCount(a));
    EXPECT_EQ(0, mockBufferReleaseCount(b));
    EXPECT_EQ(b, second->detachedBufferResource);
    EXPECT_EQ(nullptr, render.commits.back());
    commit(first);
    EXPECT_EQ(1, mockBufferReleaseCount(a));
    EXPECT_EQ(0, mockBufferReleaseCount(b));
}

TEST_F(WesterosSurfacePathsTest, VpcPathTransitionUsesCommittedBufferAfterOwnershipMove)
{
    ctx->betterBufferHandling = true;
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    wstIVpcGetVpcSurface(client, nullptr, nextId++, surface->resource);
    ASSERT_NE(nullptr, surface->vpcSurface);
    auto *vpc = surface->vpcSurface;
    vpc->pathTransitionPending = true;
    vpc->useHWPathNext = false;
    attach(surface, createBuffer());
    commit(surface);
    EXPECT_EQ(nullptr, surface->attachedBufferResource);
    EXPECT_FALSE(vpc->pathTransitionPending);
    EXPECT_FALSE(vpc->useHWPath);
    bool visible = false;
    ASSERT_TRUE(WstRendererSurfaceGetVisible(ctx->renderer, surface->surface, &visible));
    EXPECT_TRUE(visible);

    vpc->pathTransitionPending = true;
    vpc->useHWPathNext = true;
    attach(surface, nullptr);
    commit(surface);
    EXPECT_FALSE(vpc->pathTransitionPending);
    EXPECT_TRUE(vpc->useHWPath);
    ASSERT_TRUE(WstRendererSurfaceGetVisible(ctx->renderer, surface->surface, &visible));
    EXPECT_FALSE(visible);
}

TEST_F(WesterosSurfacePathsTest, EmbeddedComposeDefersRenderingAndFrameDoneUntilFinish)
{
    ctx->isEmbedded = true;
    ctx->betterFrameDone = true;
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    requestFrame(surface);
    ctx->needRepaint = true;
    wstCompositorComposeFrame(ctx, 100);
    EXPECT_FALSE(ctx->needRepaint);
    EXPECT_EQ(0, render.updates);
    EXPECT_EQ(0, mockCallbackSendDoneCount());
    EXPECT_EQ(1, wl_list_length(&surface->frameCallbackList));
}

TEST_F(WesterosSurfacePathsTest, CommitStampsOnlyNewCallbacksForWatchdog)
{
    ctx->frameDoneWatchdog = true;
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    auto *old = requestFrame(surface);
    commit(surface);
    EXPECT_TRUE(old->committed);
    EXPECT_GT(old->commitTimeMillis, 0);
    old->commitTimeMillis = 42;
    auto *fresh = requestFrame(surface);
    EXPECT_FALSE(fresh->committed);
    commit(surface);
    EXPECT_EQ(42, old->commitTimeMillis);
    EXPECT_TRUE(fresh->committed);
    EXPECT_GT(fresh->commitTimeMillis, 42);
}

TEST_F(WesterosSurfacePathsTest, WatchdogReleasesOnlyCommittedCallbacksStrictlyPastDeadline)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    const long long now = (1LL << 33) + 2000;
    auto *expired = requestFrame(surface);
    auto *boundary = requestFrame(surface);
    auto *pending = requestFrame(surface);
    expired->committed = boundary->committed = true;
    expired->commitTimeMillis = now - FRAME_DONE_WATCHDOG_MILLIS - 1;
    boundary->commitTimeMillis = now - FRAME_DONE_WATCHDOG_MILLIS;
    auto *expiredResource = expired->resource;
    wstCompositorFrameDoneWatchdog(ctx, now);
    EXPECT_FALSE(mockResourceIsLive(expiredResource));
    EXPECT_TRUE(mockResourceIsLive(boundary->resource));
    EXPECT_TRUE(mockResourceIsLive(pending->resource));
    EXPECT_EQ(1, mockCallbackSendDoneCount());
    EXPECT_EQ(2, wl_list_length(&surface->frameCallbackList));
    wstCompositorFrameDoneWatchdog(ctx, now + 1);
    EXPECT_EQ(2, mockCallbackSendDoneCount());
    EXPECT_EQ(1, wl_list_length(&surface->frameCallbackList));
    EXPECT_FALSE(pending->committed);
}

TEST_F(WesterosSurfacePathsTest, WatchdogLogRateLimitResetsAfterInterval)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    const long long now = (1LL << 33);
    for (int i = 0; i < 3; ++i)
    {
        auto *callback = requestFrame(surface);
        callback->committed = true;
        callback->commitTimeMillis = now - 2000;
    }
    wstCompositorFrameDoneWatchdog(ctx, now);
    EXPECT_EQ(3, mockCallbackSendDoneCount());
    EXPECT_EQ(now, ctx->frameDoneWatchdogLastLogMillis);
    EXPECT_EQ(2u, ctx->frameDoneWatchdogSuppressedLogCount);
    auto *callback = requestFrame(surface);
    callback->committed = true;
    callback->commitTimeMillis = now - 2000;
    wstCompositorFrameDoneWatchdog(ctx, now + FRAME_DONE_WATCHDOG_LOG_INTERVAL_MILLIS);
    EXPECT_EQ(4, mockCallbackSendDoneCount());
    EXPECT_EQ(0u, ctx->frameDoneWatchdogSuppressedLogCount);
}

TEST_F(WesterosSurfacePathsTest, FinishFrameConsumesWakeupsAndDeliversCallbacksOnce)
{
    ctx->betterFrameDone = true;
    ctx->finishFrameFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    ASSERT_GE(ctx->finishFrameFd, 0);
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    requestFrame(surface);
    WstCompositorFinishFrame(wctx);
    WstCompositorFinishFrame(wctx);
    const auto before = wstGetCurrentTimeMillis();
    EXPECT_EQ(0, wstCompositorFinishFrame(ctx->finishFrameFd, WL_EVENT_READABLE, ctx));
    EXPECT_GE(ctx->lastFinishFrameMillis, before);
    EXPECT_LE(ctx->lastFinishFrameMillis, wstGetCurrentTimeMillis());
    EXPECT_EQ(1, mockCallbackSendDoneCount());
    uint64_t value;
    EXPECT_EQ(-1, read(ctx->finishFrameFd, &value, sizeof(value)));
    EXPECT_EQ(EAGAIN, errno);
    EXPECT_EQ(0, wstCompositorFinishFrame(ctx->finishFrameFd, WL_EVENT_READABLE, ctx));
    EXPECT_EQ(1, mockCallbackSendDoneCount());
}

TEST_F(WesterosSurfacePathsTest, FinishFrameReadErrorKeepsCallbacksPending)
{
    ctx->betterFrameDone = true;
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    requestFrame(surface);
    EXPECT_EQ(-1, wstCompositorFinishFrame(-1, WL_EVENT_READABLE, ctx));
    EXPECT_EQ(0, mockCallbackSendDoneCount());
    EXPECT_EQ(1, wl_list_length(&surface->frameCallbackList));
}

TEST_F(WesterosSurfacePathsTest, LegacyFinishDoesNotSendCallbacksBeforeCompose)
{
    ctx->finishFrameFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    ASSERT_GE(ctx->finishFrameFd, 0);
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    requestFrame(surface);
    EXPECT_EQ(0, wstCompositorFinishFrame(ctx->finishFrameFd, WL_EVENT_READABLE, ctx));
    EXPECT_EQ(0, mockCallbackSendDoneCount());
    wstCompositorComposeFrame(ctx, 100);
    EXPECT_EQ(1, mockCallbackSendDoneCount());
    EXPECT_EQ(1, render.updates);
}

TEST_F(WesterosSurfacePathsTest, EmbeddedAttachAcquiresRenderLockUntilRendererConsumesBuffer)
{
    ctx->isEmbedded = true;
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    attach(surface, createBuffer());
    EXPECT_TRUE(surface->needsRender);
    int lockResult = 0;
    std::thread probe([&] {
        lockResult = pthread_mutex_trylock(&surface->renderMutex);
        if (lockResult == 0) pthread_mutex_unlock(&surface->renderMutex);
    });
    probe.join();
    EXPECT_EQ(EBUSY, lockResult);
    surface->needsRender = false;
    EXPECT_EQ(0, pthread_mutex_unlock(&surface->renderMutex));
}

TEST_F(WesterosSurfacePathsTest, SyncBufferContentionTimesOutWithoutClaimingRenderLock)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    std::promise<void> locked, release;
    auto canRelease = release.get_future();
    std::thread renderer([&] {
        pthread_mutex_lock(&surface->renderMutex);
        locked.set_value();
        canRelease.wait();
        pthread_mutex_unlock(&surface->renderMutex);
    });
    locked.get_future().wait();
    ctx->framePeriodMillis = 1;
    wstSurfaceSyncBuffers(ctx, surface);
    EXPECT_FALSE(surface->needsRender);
    release.set_value();
    renderer.join();
    wstSurfaceSyncBuffers(ctx, surface);
    EXPECT_TRUE(surface->needsRender);
    surface->needsRender = false;
    EXPECT_EQ(0, pthread_mutex_unlock(&surface->renderMutex));
}

TEST_F(WesterosSurfacePathsTest, OutputInitializationResizeAndUnbind)
{
    ctx->display = wl_display_create();
    ASSERT_NE(nullptr, ctx->display);
    ctx->isEmbedded = true;
    ASSERT_TRUE(wstOutputInit(ctx));
    EXPECT_STREQ("Westeros-embedded", ctx->output->model);
    EXPECT_EQ(ctx->frameRate, ctx->output->refreshRate);
    wstOutputBind(client, ctx->output, 1, nextId++);
    wstOutputBind(client, ctx->output, 2, nextId++);
    EXPECT_EQ(2, wl_list_length(&ctx->output->resourceList));
    ASSERT_TRUE(WstCompositorSetOutputSize(wctx, 1920, 1080));
    ctx->needRepaint = false;
    wstOutputChangeSize(wctx);
    EXPECT_FALSE(wctx->outputSizeChanged);
    EXPECT_EQ(1920, ctx->renderer->outputWidth);
    EXPECT_EQ(1080, ctx->renderer->outputHeight);
    EXPECT_TRUE(ctx->needRepaint);
    wstOutputTerm(ctx);
    EXPECT_EQ(nullptr, ctx->output);
    EXPECT_EQ(2, mockResourceDestructorCalls(&wl_output_interface));
}

class WesterosStartupPathsTest : public testing::Test
{
protected:
    void SetUp() override
    {
        mockResourceTrackingReset();
        wctx = WstCompositorCreate();
        ASSERT_NE(nullptr, wctx);
        ctx = wctx->ctx;
        ASSERT_TRUE(WstCompositorSetRendererModule(wctx, "mock"));
        ctx->betterFrameDone = true;
        ctx->isEmbedded = false;
        failNextEventFd = false;
    }

    void TearDown() override
    {
        mockDisplayRunHook(nullptr, nullptr);
        failNextEventFd = false;
        if (ctx)
        {
            // Tests invoke the entry point synchronously, not via pthread_create.
            ctx->compositorThreadStarted = false;
            pthread_mutex_lock(&ctx->mutex);
            wstCompositorReleaseResources(ctx);
            pthread_mutex_unlock(&ctx->mutex);
        }
        WstCompositorDestroy(wctx);
    }

    WstCompositor *wctx = nullptr;
    WstContext *ctx = nullptr;
};

TEST_F(WesterosStartupPathsTest, StartupRegistersFinishEventAndClosesItOnExit)
{
    int finishFd = -1;
    struct State { WstContext *ctx; int *fd; bool entered; } state{ctx, &finishFd, false};
    mockDisplayRunHook([](wl_display *, void *data) {
        auto *state = static_cast<State*>(data);
        state->entered = true;
        EXPECT_TRUE(state->ctx->compositorReady);
        EXPECT_NE(nullptr, state->ctx->renderer);
        EXPECT_NE(nullptr, state->ctx->output);
        EXPECT_NE(nullptr, state->ctx->seat);
        EXPECT_NE(nullptr, state->ctx->finishFrameSource);
        *state->fd = state->ctx->finishFrameFd;
        EXPECT_GE(*state->fd, 0);
    }, &state);
    wstCompositorThread(wctx);
    EXPECT_TRUE(state.entered);
    EXPECT_FALSE(ctx->compositorAborted);
    EXPECT_FALSE(ctx->compositorReady);
    EXPECT_EQ(nullptr, ctx->displayTimer);
    EXPECT_EQ(nullptr, ctx->finishFrameSource);
    EXPECT_EQ(-1, ctx->finishFrameFd);
    ASSERT_GE(finishFd, 0);
    EXPECT_EQ(-1, fcntl(finishFd, F_GETFD));
    EXPECT_EQ(EBADF, errno);
}

class FinishSourceFailureTest : public WesterosStartupPathsTest,
                                public testing::WithParamInterface<bool>
{
};

TEST_P(FinishSourceFailureTest, FallsBackToTimerCallbacks)
{
    struct State { WstContext *ctx; bool entered; } state{ctx, false};
    if (GetParam()) failNextEventFd = true;
    else mockFailNextEventSourceFd();
    mockDisplayRunHook([](wl_display *, void *data) {
        auto *state = static_cast<State*>(data);
        state->entered = true;
        EXPECT_TRUE(state->ctx->compositorReady);
        EXPECT_FALSE(state->ctx->betterFrameDone);
        EXPECT_EQ(-1, state->ctx->finishFrameFd);
        EXPECT_EQ(nullptr, state->ctx->finishFrameSource);
        EXPECT_NE(nullptr, state->ctx->displayTimer);
        // A pending callback must still complete after either startup failure.
        wl_client client{};
        WstSurface surface{};
        WstSurfaceInfo info{};
        wl_list_init(&surface.frameCallbackList);
        auto *resource = wl_resource_create(&client, &wl_surface_interface, 3, 1);
        ASSERT_NE(nullptr, resource);
        wl_resource_set_user_data(resource, &surface);
        info.surface = &surface;
        state->ctx->surfaceInfoMap[resource] = &info;
        wstISurfaceFrame(&client, resource, 2);
        EXPECT_EQ(0, wstCompositorDisplayTimeOut(state->ctx));
        EXPECT_EQ(1, mockCallbackSendDoneCount());
        EXPECT_TRUE(wl_list_empty(&surface.frameCallbackList));
        state->ctx->surfaceInfoMap.erase(resource);
        mockClientDestroyResourcesInIdOrder(&client);
    }, &state);
    wstCompositorThread(wctx);
    EXPECT_TRUE(state.entered);
    EXPECT_FALSE(ctx->compositorAborted);
}

INSTANTIATE_TEST_SUITE_P(EventFdAndEventSource, FinishSourceFailureTest, testing::Bool());

TEST_F(WesterosStartupPathsTest, OutputGlobalFailureAbortsBeforeStartingEventLoop)
{
    bool entered = false;
    mockDisplayRunHook([](wl_display *, void *data) { *static_cast<bool*>(data) = true; }, &entered);
    mockFailNextGlobalCreate(&wl_output_interface);
    wstCompositorThread(wctx);
    EXPECT_TRUE(ctx->compositorAborted);
    EXPECT_FALSE(entered);
    EXPECT_EQ(nullptr, ctx->output);
    EXPECT_EQ(nullptr, ctx->renderer);
    EXPECT_EQ(-1, ctx->finishFrameFd);
}

TEST_F(WesterosStartupPathsTest, MissingRendererModuleAbortsWithoutStartingEventLoop)
{
    ASSERT_TRUE(WstCompositorSetRendererModule(wctx, "/nonexistent/westeros-l1-renderer.so"));
    bool entered = false;
    mockDisplayRunHook([](wl_display *, void *data) { *static_cast<bool*>(data) = true; }, &entered);
    wstCompositorThread(wctx);
    EXPECT_TRUE(ctx->compositorAborted);
    EXPECT_FALSE(entered);
    EXPECT_EQ(nullptr, ctx->renderer);
}

TEST_F(WesterosStartupPathsTest, NestedRendererReceivesConfiguredOutputDimensions)
{
    ctx->isNested = true;
    wctx->outputWidth = 1920;
    wctx->outputHeight = 1080;
    ASSERT_TRUE(wstCompositorCreateRenderer(ctx));
    ASSERT_NE(nullptr, ctx->renderer);
    EXPECT_EQ(1920, ctx->renderer->outputWidth);
    EXPECT_EQ(1080, ctx->renderer->outputHeight);
    ctx->isNested = false;
}

class EmbeddedCompositionTest : public WesterosSurfacePathsTest
{
protected:
    void SetUp() override
    {
        WesterosSurfacePathsTest::SetUp();
        if (!ctx || !ctx->renderer) return;
        ctx->isEmbedded = true;
        ctx->running = true;
        ctx->compositorReady = true;
        ctx->haveRepeaterSupport = false;
        ctx->renderer->holePunch = recordHolePunch;
    }

    void TearDown() override
    {
        if (ctx)
        {
            // Surface resources must go away before their virtual compositors.
            if (client) mockClientDestroyResourcesInIdOrder(client);
            for (auto *virt : ctx->virt) WstCompositorDestroy(virt);
            wstContextProcessEvents(ctx);
            // This fixture does not start an actual compositor thread.
            ctx->running = false;
            ctx->compositorReady = false;
        }
        WesterosSurfacePathsTest::TearDown();
    }

    bool compose(unsigned int hints = WstHints_noRotation)
    {
        rects.clear();
        needHolePunch = false;
        return WstCompositorComposeEmbedded(wctx, 7, 11, 640, 360, matrix, 0.75f,
                                            hints, &needHolePunch, rects);
    }

    WstVpcSurface *createVpc(WstSurface *surface)
    {
        wstIVpcGetVpcSurface(client, nullptr, nextId++, surface->resource);
        EXPECT_NE(nullptr, surface->vpcSurface);
        return surface->vpcSurface;
    }

    float matrix[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    bool needHolePunch = false;
    std::vector<WstRect> rects;
};

TEST_F(EmbeddedCompositionTest, ComposeForwardsViewportAndFiltersEmptyRendererRectangles)
{
    render.returnedRects = {{10, 20, 100, 50}, {0, 0, 0, 50}, {0, 0, 50, 0}};
    ASSERT_TRUE(compose());
    EXPECT_EQ(1, render.updates);
    EXPECT_EQ(7, ctx->renderer->outputX);
    EXPECT_EQ(11, ctx->renderer->outputY);
    EXPECT_EQ(640, ctx->renderer->outputWidth);
    EXPECT_EQ(360, ctx->renderer->outputHeight);
    EXPECT_EQ(matrix, ctx->renderer->matrix);
    EXPECT_FLOAT_EQ(0.75f, ctx->renderer->alpha);
    EXPECT_TRUE(ctx->renderer->fastHint);
    EXPECT_TRUE(needHolePunch);
    ASSERT_EQ(1u, rects.size());
    expectRect(rects[0], 10, 20, 100, 50);
    ASSERT_TRUE(compose(WstHints_holePunch));
    EXPECT_TRUE(rects.empty());
    EXPECT_FALSE(needHolePunch);
}

TEST_F(EmbeddedCompositionTest, HiddenFrameDoesNotRenderOrSignalClientFirstFrame)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    int firstFrames = 0;
    wctx->clientStatusCB = [](WstCompositor *, int status, int pid, int detail, void *data) {
        EXPECT_EQ(WstClient_firstFrame, status);
        EXPECT_EQ(1000, pid);
        EXPECT_EQ(0, detail);
        ++*static_cast<int*>(data);
    };
    wctx->clientStatusUserData = &firstFrames;
    attach(surface, createBuffer());
    commit(surface);
    ASSERT_TRUE(surface->needsRender);
    ASSERT_TRUE(compose(WstHints_hidden));
    EXPECT_EQ(0, render.updates);
    EXPECT_EQ(0, firstFrames);
    EXPECT_FALSE(wctx->clientFirstFrame);
    EXPECT_FALSE(surface->needsRender);
    EXPECT_EQ(0, surface->commitCount);
    ASSERT_TRUE(compose());
    EXPECT_EQ(1, firstFrames);
    EXPECT_TRUE(wctx->clientFirstFrame);
    ASSERT_TRUE(compose());
    EXPECT_EQ(1, firstFrames);
}

TEST_F(EmbeddedCompositionTest, NotReadyDefersRenderingButSignalsFinishEvent)
{
    ctx->display = wl_display_create();
    ASSERT_NE(nullptr, ctx->display);
    ctx->finishFrameFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    ASSERT_GE(ctx->finishFrameFd, 0);
    ctx->finishFrameSource = wl_event_loop_add_fd(wl_display_get_event_loop(ctx->display),
        ctx->finishFrameFd, WL_EVENT_READABLE, wstCompositorFinishFrame, ctx);
    ASSERT_NE(nullptr, ctx->finishFrameSource);
    ctx->compositorReady = false;
    ASSERT_TRUE(compose());
    EXPECT_EQ(0, render.updates);
    uint64_t wake = 0;
    ASSERT_EQ(static_cast<ssize_t>(sizeof(wake)), read(ctx->finishFrameFd, &wake, sizeof(wake)));
    EXPECT_EQ(1u, wake);
}

TEST_F(EmbeddedCompositionTest, VirtualCompositionTemporarilyHidesOtherCompositorsSurfaces)
{
    auto *mainSurface = createSurface();
    ASSERT_NE(nullptr, mainSurface);
    simpleShellSetVisible(ctx, mainSurface->surfaceId, true);
    auto *virt = WstCompositorCreateVirtualEmbedded(wctx);
    ASSERT_NE(nullptr, virt);
    virt->outputWidth = wctx->outputWidth;
    virt->outputHeight = wctx->outputHeight;
    clientInfo->wctx = virt;
    auto *virtualSurface = createSurface();
    clientInfo->wctx = wctx;
    ASSERT_NE(nullptr, virtualSurface);
    simpleShellSetVisible(ctx, virtualSurface->surfaceId, true);
    render.watchedSurfaces = {mainSurface->surface, virtualSurface->surface};
    ASSERT_TRUE(WstCompositorComposeEmbedded(virt, 0, 0, 640, 360, matrix, 1,
                                            WstHints_noRotation, &needHolePunch, rects));
    EXPECT_EQ((std::vector<bool>{false, true}), render.visibleDuringUpdate);
    bool visible = false;
    ASSERT_TRUE(WstRendererSurfaceGetVisible(ctx->renderer, mainSurface->surface, &visible));
    EXPECT_TRUE(visible);
}

TEST_F(EmbeddedCompositionTest, VpcTransformClipsAtOutputBoundaryAndProducesScaledHole)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    auto *vpc = createVpc(surface);
    ASSERT_NE(nullptr, vpc);
    wstIVpcSurfaceSetGeometry(client, vpc->resource, 1200, 680, 200, 100);
    matrix[0] = 0.5f;
    matrix[5] = 0.25f;
    matrix[12] = 10;
    matrix[13] = 20;
    ASSERT_TRUE(compose());
    EXPECT_TRUE(vpc->videoPathSet);
    EXPECT_TRUE(vpc->useHWPath);
    EXPECT_EQ(50000, vpc->xScaleNum);
    EXPECT_EQ(25000, vpc->yScaleNum);
    EXPECT_EQ(10, vpc->xTrans);
    EXPECT_EQ(20, vpc->yTrans);
    EXPECT_TRUE(needHolePunch);
    ASSERT_EQ(1u, rects.size());
    expectRect(rects[0], 610, 190, 40, 10);
    ASSERT_TRUE(compose(WstHints_noRotation | WstHints_holePunch));
    EXPECT_TRUE(rects.empty());
    ASSERT_EQ(1u, render.punchedRects.size());
    expectRect(render.punchedRects[0], 610, 190, 40, 10);
}

TEST_F(EmbeddedCompositionTest, RotationKeepsHardwareHoleUntilGraphicsCommitArrives)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    auto *vpc = createVpc(surface);
    ASSERT_NE(nullptr, vpc);
    ctx->haveRepeaterSupport = true;
    wstIVpcSurfaceSetGeometry(client, vpc->resource, 10, 20, 100, 50);
    ASSERT_TRUE(compose());
    matrix[0] = matrix[5] = 0;
    matrix[1] = 2;
    matrix[4] = -3;
    ASSERT_TRUE(compose(WstHints_none));
    EXPECT_TRUE(vpc->pathTransitionPending);
    EXPECT_TRUE(vpc->useHWPath);
    EXPECT_FALSE(vpc->useHWPathNext);
    EXPECT_EQ(200000, vpc->xScaleNum);
    EXPECT_EQ(300000, vpc->yScaleNum);
    ASSERT_EQ(1u, rects.size());
    expectRect(rects[0], 10, 20, 100, 50);
    attach(surface, createBuffer());
    commit(surface);
    ASSERT_TRUE(compose(WstHints_none));
    EXPECT_FALSE(vpc->pathTransitionPending);
    EXPECT_FALSE(vpc->useHWPath);
    EXPECT_TRUE(rects.empty());
}

TEST_F(EmbeddedCompositionTest, AnimationDefersMovingHoleUntilHardwarePathReturns)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    auto *vpc = createVpc(surface);
    ASSERT_NE(nullptr, vpc);
    ctx->haveRepeaterSupport = true;
    wstIVpcSurfaceSetGeometry(client, vpc->resource, 10, 20, 100, 50);
    ASSERT_TRUE(compose());
    matrix[12] = 80;
    ASSERT_TRUE(compose(WstHints_noRotation | WstHints_animating));
    ASSERT_EQ(1u, rects.size());
    expectRect(rects[0], 10, 20, 100, 50);
    attach(surface, createBuffer());
    commit(surface);
    ASSERT_TRUE(compose());
    EXPECT_TRUE(vpc->pathTransitionPending);
    EXPECT_FALSE(vpc->useHWPath);
    EXPECT_TRUE(vpc->useHWPathNext);
    ASSERT_EQ(1u, rects.size());
    expectRect(rects[0], 90, 20, 100, 50);
    attach(surface, nullptr);
    commit(surface);
    EXPECT_TRUE(vpc->useHWPath);
    EXPECT_FALSE(vpc->pathTransitionPending);
}

TEST_F(EmbeddedCompositionTest, VpcBridgeCombinesTransformsAndCanForceGraphicsPath)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    auto *vpc = createVpc(surface);
    ASSERT_NE(nullptr, vpc);
    vpc->xScaleNumVpcBridge = 3;
    vpc->xScaleDenomVpcBridge = 2;
    vpc->yScaleNumVpcBridge = 1;
    vpc->yScaleDenomVpcBridge = 2;
    vpc->xTransVpcBridge = 7;
    vpc->yTransVpcBridge = 9;
    matrix[0] = 2;
    matrix[5] = 4;
    matrix[12] = 10;
    matrix[13] = 20;
    ASSERT_TRUE(compose());
    EXPECT_EQ(300000, vpc->xScaleNum);
    EXPECT_EQ(200000, vpc->yScaleNum);
    EXPECT_EQ(22, vpc->xTrans);
    EXPECT_EQ(19, vpc->yTrans);
    vpc->useHWPathVpcBridge = false;
    wctx->outputWidth = 1920;
    wctx->outputHeight = 1080;
    ASSERT_TRUE(compose());
    EXPECT_FALSE(vpc->useHWPath);
    EXPECT_TRUE(rects.empty());
    int x, y, width, height;
    WstRendererSurfaceGetGeometry(ctx->renderer, surface->surface, &x, &y, &width, &height);
    EXPECT_EQ(1920, width);
    EXPECT_EQ(1080, height);
}

TEST_F(WesterosSurfacePathsTest, ShellPropertiesRoundTripThroughRendererAndReorderSurfaces)
{
    auto *first = createSurface();
    auto *second = createSurface();
    ASSERT_NE(nullptr, first);
    ASSERT_NE(nullptr, second);
    simpleShellSetName(ctx, first->surfaceId, "video");
    simpleShellSetVisible(ctx, first->surfaceId, true);
    simpleShellSetGeometry(ctx, first->surfaceId, 20, 30, 400, 200);
    simpleShellSetOpacity(ctx, first->surfaceId, 0.5f);
    simpleShellSetZOrder(ctx, first->surfaceId, second->zorder + 1);
    const char *name = nullptr;
    simpleShellGetName(ctx, first->surfaceId, &name);
    EXPECT_STREQ("video", name);
    bool visible = false;
    int x, y, width, height;
    float opacity, zorder;
    simpleShellGetStatus(ctx, first->surfaceId, &visible, &x, &y, &width, &height, &opacity, &zorder);
    EXPECT_TRUE(visible);
    EXPECT_EQ(20, x);
    EXPECT_EQ(30, y);
    EXPECT_EQ(400, width);
    EXPECT_EQ(200, height);
    EXPECT_FLOAT_EQ(0.5f, opacity);
    EXPECT_FLOAT_EQ(first->zorder, zorder);
    EXPECT_EQ(first, ctx->surfaces.back());
    EXPECT_TRUE(ctx->needRepaint);
}

TEST_F(WesterosSurfacePathsTest, ShellGeometryRespectsVpcSizeOverrideAndVideoVisibility)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    wstIVpcGetVpcSurface(client, nullptr, nextId++, surface->resource);
    auto *vpc = surface->vpcSurface;
    ASSERT_NE(nullptr, vpc);
    simpleShellSetGeometry(ctx, surface->surfaceId, 10, 20, 640, 360);
    EXPECT_EQ(50000, vpc->xScaleNum);
    EXPECT_EQ(50000, vpc->yScaleNum);
    EXPECT_EQ(10, vpc->hwX);
    EXPECT_EQ(640, vpc->hwWidth);
    wstIVpcSurfaceSetGeometry(client, vpc->resource, 30, 40, 300, 200);
    simpleShellSetGeometry(ctx, surface->surfaceId, 0, 0, 100, 100);
    simpleShellSetVisible(ctx, surface->surfaceId, false);
    bool visible = false;
    int x, y, width, height;
    float opacity, zorder;
    simpleShellGetStatus(ctx, surface->surfaceId, &visible, &x, &y, &width, &height, &opacity, &zorder);
    EXPECT_TRUE(visible);
    EXPECT_EQ(30, x);
    EXPECT_EQ(40, y);
    EXPECT_EQ(300, width);
    EXPECT_EQ(200, height);
}

class InputDispatchTest : public WesterosSurfacePathsTest
{
protected:
    void SetUp() override
    {
        WesterosSurfacePathsTest::SetUp();
        if (!ctx) return;
        ctx->display = wl_display_create();
        ASSERT_NE(nullptr, ctx->display);
        ASSERT_TRUE(wstSeatInit(ctx));
        ASSERT_NE(nullptr, wctx->keyboard);
        ASSERT_NE(nullptr, wctx->pointer);
        ASSERT_NE(nullptr, wctx->touch);
        wstSeatBind(client, ctx->seat, 4, nextId++);
        ASSERT_FALSE(wl_list_empty(&ctx->seat->resourceList));
        auto *seatResource = wl_resource_from_link(ctx->seat->resourceList.next);
        wstISeatGetKeyboard(client, seatResource, nextId++);
        wstISeatGetPointer(client, seatResource, nextId++);
        wstISeatGetTouch(client, seatResource, nextId++);
        ASSERT_FALSE(wl_list_empty(&wctx->keyboard->focusResourceList));
        ASSERT_FALSE(wl_list_empty(&wctx->pointer->resourceList));
        ASSERT_FALSE(wl_list_empty(&wctx->touch->resourceList));
        keyboardResource = wl_resource_from_link(wctx->keyboard->focusResourceList.next);
        pointerResource = wl_resource_from_link(wctx->pointer->resourceList.next);
        touchResource = wl_resource_from_link(wctx->touch->resourceList.next);
        mockInputEventsReset();
    }

    WstSurface *createWindow(int x = 10, int y = 20)
    {
        auto *surface = createSurface();
        if (surface)
        {
            simpleShellSetGeometry(ctx, surface->surfaceId, x, y, 200, 100);
            simpleShellSetVisible(ctx, surface->surfaceId, true);
        }
        return surface;
    }

    std::vector<MockInputEvent> events(MockInputEventType type)
    {
        std::vector<MockInputEvent> result;
        for (const auto &event : mockInputEvents())
            if (event.type == type) result.push_back(event);
        return result;
    }

    wl_resource *keyboardResource = nullptr;
    wl_resource *pointerResource = nullptr;
    wl_resource *touchResource = nullptr;
};

TEST_F(InputDispatchTest, PointerQueueDeliversLocalCoordinatesButtonsAndLeaveInOrder)
{
    auto *surface = createWindow();
    ASSERT_NE(nullptr, surface);
    mockInputEventsReset();
    WstCompositorPointerEnter(wctx);
    WstCompositorPointerMoveEvent(wctx, 40, 60);
    WstCompositorPointerButtonEvent(wctx, 272, WstPointer_buttonState_depressed);
    WstCompositorPointerButtonEvent(wctx, 272, WstPointer_buttonState_released);
    WstCompositorPointerLeave(wctx);
    EXPECT_TRUE(mockInputEvents().empty());
    wstCompositorProcessEvents(wctx);
    const auto &sent = mockInputEvents();
    ASSERT_EQ(5u, sent.size());
    EXPECT_EQ(MockInputEventType::PointerEnter, sent[0].type);
    EXPECT_EQ(surface->resource, sent[0].surface);
    EXPECT_EQ((std::vector<int64_t>{wl_fixed_from_int(30), wl_fixed_from_int(40)}), sent[0].values);
    EXPECT_EQ(MockInputEventType::PointerMotion, sent[1].type);
    ASSERT_EQ(3u, sent[1].values.size());
    EXPECT_EQ(30 * 256, sent[1].values[1]);
    EXPECT_EQ(40 * 256, sent[1].values[2]);
    EXPECT_EQ(MockInputEventType::PointerButton, sent[2].type);
    ASSERT_EQ(3u, sent[2].values.size());
    EXPECT_EQ(272, sent[2].values[1]);
    EXPECT_EQ(WL_POINTER_BUTTON_STATE_PRESSED, sent[2].values[2]);
    EXPECT_EQ(MockInputEventType::PointerButton, sent[3].type);
    ASSERT_EQ(3u, sent[3].values.size());
    EXPECT_EQ(WL_POINTER_BUTTON_STATE_RELEASED, sent[3].values[2]);
    EXPECT_EQ(MockInputEventType::PointerLeave, sent[4].type);
    for (const auto &event : sent) EXPECT_EQ(pointerResource, event.resource);
    EXPECT_FALSE(wctx->pointer->entered);
    EXPECT_EQ(nullptr, wctx->pointer->focus);
    EXPECT_EQ(0, wctx->eventIndex);
    wstCompositorProcessEvents(wctx);
    EXPECT_EQ(5u, mockInputEvents().size());
}

TEST_F(InputDispatchTest, KeyboardFocusChangesKeepListenersAndReleaseSendsNoFurtherKeys)
{
    auto *first = createWindow();
    auto *second = createWindow(300, 20);
    ASSERT_NE(nullptr, first);
    ASSERT_NE(nullptr, second);
    mockInputEventsReset();
    wstKeyboardSetFocus(wctx->keyboard, second);
    wstKeyboardSetFocus(wctx->keyboard, first);
    EXPECT_EQ(2u, events(MockInputEventType::KeyboardLeave).size());
    EXPECT_EQ(2u, events(MockInputEventType::KeyboardEnter).size());
    EXPECT_EQ(1, wl_list_length(&wctx->keyboard->focusResourceList));
    WstCompositorKeyEvent(wctx, 30, WstKeyboard_keyState_depressed, WstKeyboard_shift);
    WstCompositorKeyEvent(wctx, 30, WstKeyboard_keyState_released, 0);
    wstCompositorProcessEvents(wctx);
    auto keys = events(MockInputEventType::Key);
    ASSERT_EQ(2u, keys.size());
    ASSERT_EQ(3u, keys[0].values.size());
    ASSERT_EQ(3u, keys[1].values.size());
    EXPECT_EQ(keyboardResource, keys[0].resource);
    EXPECT_EQ(30, keys[0].values[1]);
    EXPECT_EQ(WL_KEYBOARD_KEY_STATE_PRESSED, keys[0].values[2]);
    EXPECT_EQ(WL_KEYBOARD_KEY_STATE_RELEASED, keys[1].values[2]);
    wstIKeyboardRelease(client, keyboardResource);
    EXPECT_TRUE(wl_list_empty(&wctx->keyboard->focusResourceList));
    WstCompositorKeyEvent(wctx, 31, WstKeyboard_keyState_depressed, 0);
    wstCompositorProcessEvents(wctx);
    EXPECT_EQ(2u, events(MockInputEventType::Key).size());
}

TEST_F(InputDispatchTest, NestedKeyboardAndButtonEventsPreserveProvidedPayloads)
{
    auto *surface = createWindow();
    ASSERT_NE(nullptr, surface);
    wstPointerSetFocus(wctx->pointer, surface, 0, 0);
    mockInputEventsReset();
    wstDefaultNestedKeyboardHandleKey(ctx, 123, 42, WL_KEYBOARD_KEY_STATE_PRESSED);
    wstDefaultNestedKeyboardHandleModifiers(ctx, 1, 2, 4, 3);
    wstDefaultNestedPointerHandleButton(ctx, 456, 273, WL_POINTER_BUTTON_STATE_RELEASED);
    wstCompositorProcessEvents(wctx);
    ASSERT_EQ(3u, mockInputEvents().size());
    EXPECT_EQ(MockInputEventType::Key, mockInputEvents()[0].type);
    EXPECT_EQ((std::vector<int64_t>{123, 42, WL_KEYBOARD_KEY_STATE_PRESSED}), mockInputEvents()[0].values);
    EXPECT_EQ(MockInputEventType::Modifiers, mockInputEvents()[1].type);
    EXPECT_EQ((std::vector<int64_t>{1, 2, 4, 3}), mockInputEvents()[1].values);
    EXPECT_EQ(MockInputEventType::PointerButton, mockInputEvents()[2].type);
    EXPECT_EQ((std::vector<int64_t>{456, 273, WL_POINTER_BUTTON_STATE_RELEASED}), mockInputEvents()[2].values);
}

TEST_F(InputDispatchTest, TouchBatchesDeliverDownMotionUpAndFrameBoundaries)
{
    auto *surface = createWindow();
    ASSERT_NE(nullptr, surface);
    mockInputEventsReset();
    WstTouchSet touches{};
    touches.touch[0].valid = true;
    touches.touch[0].starting = true;
    touches.touch[0].id = 7;
    touches.touch[0].x = 40;
    touches.touch[0].y = 60;
    WstCompositorTouchEvent(wctx, &touches);
    wstCompositorProcessEvents(wctx);
    touches.touch[0].starting = false;
    touches.touch[0].moved = true;
    touches.touch[0].x = 45;
    WstCompositorTouchEvent(wctx, &touches);
    wstCompositorProcessEvents(wctx);
    touches.touch[0].moved = false;
    touches.touch[0].stopping = true;
    WstCompositorTouchEvent(wctx, &touches);
    wstCompositorProcessEvents(wctx);
    const auto &sent = mockInputEvents();
    ASSERT_EQ(6u, sent.size());
    EXPECT_EQ(MockInputEventType::TouchDown, sent[0].type);
    ASSERT_EQ(4u, sent[0].values.size());
    ASSERT_EQ(4u, sent[2].values.size());
    ASSERT_EQ(2u, sent[4].values.size());
    EXPECT_EQ(surface->resource, sent[0].surface);
    EXPECT_EQ(7, sent[0].values[1]);
    EXPECT_EQ(30 * 256, sent[0].values[2]);
    EXPECT_EQ(40 * 256, sent[0].values[3]);
    EXPECT_EQ(MockInputEventType::TouchMotion, sent[2].type);
    EXPECT_EQ(35 * 256, sent[2].values[2]);
    EXPECT_EQ(40 * 256, sent[2].values[3]);
    EXPECT_EQ(MockInputEventType::TouchUp, sent[4].type);
    EXPECT_EQ(7, sent[4].values[1]);
    for (size_t i = 1; i < sent.size(); i += 2)
        EXPECT_EQ(MockInputEventType::TouchFrame, sent[i].type);
    for (const auto &event : sent) EXPECT_EQ(touchResource, event.resource);
    EXPECT_EQ(0, wctx->eventIndex);
}

TEST_F(InputDispatchTest, ModalPopupBlocksClickThroughAndReturnsFocusToParentOnDestroy)
{
    auto *parent = createWindow(0, 0);
    auto *popup = createWindow(20, 20);
    ASSERT_NE(nullptr, parent);
    ASSERT_NE(nullptr, popup);
    simpleShellSetZOrder(ctx, parent->surfaceId, 5.0f);
    simpleShellGetPopup(ctx, popup->surfaceId, parent->surfaceId, 20, 20, 50, 40);
    EXPECT_GT(popup->zorder, parent->zorder);
    EXPECT_EQ(popup, ctx->surfaces.back());
    EXPECT_EQ(popup, wctx->keyboard->focus);
    EXPECT_EQ(popup, wstGetSurfaceFromPoint(wctx, 30, 30));
    EXPECT_EQ(nullptr, wstGetSurfaceFromPoint(wctx, 5, 5));
    EXPECT_EQ(nullptr, wstGetSurfaceFromPoint(wctx, 70, 30));
    bool isPopup = false;
    uint32_t parentId = 0;
    simpleShellIsSurfacePopup(ctx, popup->surfaceId, &isPopup, &parentId);
    EXPECT_TRUE(isPopup);
    EXPECT_EQ(parent->surfaceId, parentId);
    wl_resource_destroy(popup->resource);
    EXPECT_EQ(parent, wctx->keyboard->focus);
    EXPECT_EQ(parent, wstGetSurfaceFromPoint(wctx, 5, 5));
}

TEST_F(InputDispatchTest, InvalidPopupParentDoesNotLeaveSurfaceModal)
{
    auto *surface = createWindow();
    ASSERT_NE(nullptr, surface);
    simpleShellGetPopup(ctx, surface->surfaceId, 0xFFFFFFFFu, 10, 20, 50, 40);
    bool popup = true;
    uint32_t parentId = 1;
    simpleShellIsSurfacePopup(ctx, surface->surfaceId, &popup, &parentId);
    EXPECT_FALSE(popup);
    EXPECT_EQ(0u, parentId);
    EXPECT_FALSE(surface->isPopup);
}

TEST_F(InputDispatchTest, CursorTracksHotspotAndHidesWhenPointerLeaves)
{
    auto *window = createWindow();
    auto *cursor = createWindow(0, 0);
    ASSERT_NE(nullptr, window);
    ASSERT_NE(nullptr, cursor);
    wstPointerSetFocus(wctx->pointer, window, 0, 0);
    ctx->allowModifyCursor = true;
    wctx->pointer->pointerX = 40;
    wctx->pointer->pointerY = 60;
    wstIPointerSetCursor(client, pointerResource, 0, cursor->resource, 3, 4);
    EXPECT_EQ(cursor, wctx->pointer->pointerSurface);
    EXPECT_STREQ("wl_pointer-cursor", cursor->roleName);
    int x, y, width, height;
    WstRendererSurfaceGetGeometry(ctx->renderer, cursor->surface, &x, &y, &width, &height);
    EXPECT_EQ(37, x);
    EXPECT_EQ(56, y);
    EXPECT_EQ(window, wstGetSurfaceFromPoint(wctx, 40, 60));
    WstCompositorPointerMoveEvent(wctx, 50, 70);
    wstCompositorProcessEvents(wctx);
    WstRendererSurfaceGetGeometry(ctx->renderer, cursor->surface, &x, &y, &width, &height);
    EXPECT_EQ(47, x);
    EXPECT_EQ(66, y);
    WstCompositorPointerLeave(wctx);
    wstCompositorProcessEvents(wctx);
    bool visible = true;
    ASSERT_TRUE(WstRendererSurfaceGetVisible(ctx->renderer, cursor->surface, &visible));
    EXPECT_FALSE(visible);
    EXPECT_EQ(nullptr, wctx->pointer->pointerSurface);
}

TEST_F(InputDispatchTest, NoFocusSuppressesKeyboardPointerAndTouchDelivery)
{
    wstKeyboardSetFocus(wctx->keyboard, nullptr);
    wstKeyboardMoveFocusToClient(wctx->keyboard, nullptr);
    mockInputEventsReset();
    WstCompositorKeyEvent(wctx, 30, WstKeyboard_keyState_depressed, 0);
    WstCompositorPointerButtonEvent(wctx, 272, WstPointer_buttonState_depressed);
    wstProcessTouchUpEvent(wctx->touch, 100, 1);
    wstProcessTouchMotionEvent(wctx->touch, 101, 1, 1, 2);
    wstProcessTouchFrameEvent(wctx->touch);
    wstCompositorProcessEvents(wctx);
    EXPECT_TRUE(mockInputEvents().empty());
    EXPECT_EQ(1, wl_list_length(&wctx->keyboard->resourceList));
}

TEST_F(InputDispatchTest, ResolutionEventsReachRendererInOrderAndResizeOutput)
{
    ASSERT_TRUE(wstOutputInit(ctx));
    ctx->renderer->resolutionChangeBegin = [](WstRenderer *renderer) {
        static_cast<RenderObservation*>(renderer->renderer)->resolutionChanges.push_back(1);
    };
    ctx->renderer->resolutionChangeEnd = [](WstRenderer *renderer) {
        static_cast<RenderObservation*>(renderer->renderer)->resolutionChanges.push_back(2);
    };
    // The size setter schedules an output update only for a running compositor.
    const bool wasRunning = ctx->running;
    ctx->running = true;
    WstCompositorResolutionChangeBegin(wctx);
    WstCompositorResolutionChangeEnd(wctx, 1920, 1080);
    ctx->running = wasRunning;
    ASSERT_TRUE(wctx->outputSizeChanged);
    EXPECT_EQ(1920, wctx->outputWidth);
    EXPECT_EQ(1080, wctx->outputHeight);
    EXPECT_TRUE(render.resolutionChanges.empty());
    wstCompositorProcessEvents(wctx);
    EXPECT_EQ((std::vector<int>{1, 2}), render.resolutionChanges);
    EXPECT_EQ(1920, ctx->renderer->outputWidth);
    EXPECT_EQ(1080, ctx->renderer->outputHeight);
    EXPECT_FALSE(wctx->outputSizeChanged);
    EXPECT_EQ(0, wctx->eventIndex);
}

class ShellLifecycleTest : public InputDispatchTest,
                           public testing::WithParamInterface<bool>
{
protected:
    wl_resource *bindShell()
    {
        const uint32_t id = nextId++;
        if (GetParam()) wstXdgShellBind(client, ctx, 3, id);
        else wstShellBind(client, ctx, 3, id);
        return mockResourceForId(client, id);
    }

    void getShellSurface(wl_resource *manager, WstSurface *surface, uint32_t id)
    {
        if (GetParam()) wstIXdgGetXdgSurface(client, manager, id, surface->resource);
        else wstIShellGetShellSurface(client, manager, id, surface->resource);
    }

    void setTitle(wl_resource *resource, const char *title)
    {
        if (GetParam()) wstIXdgShellSurfaceSetTitle(client, resource, title);
        else wstIShellSurfaceSetTitle(client, resource, title);
    }

    const struct wl_interface *shellInterface()
    {
        return GetParam() ? &xdg_surface_interface : &wl_shell_surface_interface;
    }
};

TEST_P(ShellLifecycleTest, ShellDestroyedFirstUnlinksFromSurfaceAndOwnsTitleCopy)
{
    auto *manager = bindShell();
    ASSERT_NE(nullptr, manager);
    EXPECT_EQ(1u, wl_resource_get_version(manager));
    auto *surface = createWindow();
    ASSERT_NE(nullptr, surface);
    getShellSurface(manager, surface, nextId++);
    ASSERT_EQ(1u, surface->shellSurface.size());
    auto *shell = surface->shellSurface.front();
    char title[] = "player";
    setTitle(shell->resource, title);
    title[0] = 'X';
    EXPECT_STREQ("player", shell->title);
    setTitle(shell->resource, "replacement");
    EXPECT_STREQ("replacement", shell->title);
    setTitle(shell->resource, nullptr);
    EXPECT_EQ(nullptr, shell->title);
    if (!GetParam())
    {
        wstIShellSurfaceSetClass(client, shell->resource, "application");
        EXPECT_STREQ("application", shell->className);
        wstIShellSurfaceSetClass(client, shell->resource, "video");
        EXPECT_STREQ("video", shell->className);
        wstIShellSurfaceSetClass(client, shell->resource, nullptr);
        EXPECT_EQ(nullptr, shell->className);
    }
    wl_resource_destroy(shell->resource);
    EXPECT_TRUE(surface->shellSurface.empty());
    EXPECT_TRUE(mockResourceIsLive(surface->resource));
    EXPECT_EQ(1, mockResourceDestructorCalls(shellInterface()));
}

TEST_P(ShellLifecycleTest, ParentSurfaceDestroyDestroysEveryShellResourceOnce)
{
    auto *manager = bindShell();
    ASSERT_NE(nullptr, manager);
    auto *surface = createWindow();
    ASSERT_NE(nullptr, surface);
    getShellSurface(manager, surface, nextId++);
    ASSERT_EQ(1u, surface->shellSurface.size());
    auto *resource = surface->shellSurface.front()->resource;
    setTitle(resource, "owned title");
    if (!GetParam()) wstIShellSurfaceSetClass(client, resource, "owned class");
    wl_resource_destroy(surface->resource);
    EXPECT_FALSE(mockResourceIsLive(resource));
    EXPECT_EQ(1, mockResourceDestructorCalls(shellInterface()));
    EXPECT_TRUE(ctx->surfaceInfoMap.empty());
    mockClientDestroyResourcesInIdOrder(client);
    EXPECT_EQ(1, mockResourceDestructorCalls(shellInterface()));
}

TEST_P(ShellLifecycleTest, ConflictingCursorRoleRejectsShellWithoutAllocatingResource)
{
    auto *manager = bindShell();
    ASSERT_NE(nullptr, manager);
    auto *surface = createWindow();
    ASSERT_NE(nullptr, surface);
    ASSERT_TRUE(wstSurfaceSetRole(surface, "wl_pointer-cursor", manager, WL_DISPLAY_ERROR_INVALID_OBJECT));
    const uint32_t id = nextId++;
    const int before = mockResourceLiveCountForClient(client);
    getShellSurface(manager, surface, id);
    ASSERT_EQ(1u, mockProtocolErrors().size());
    EXPECT_EQ(manager, mockProtocolErrors()[0].resource);
    EXPECT_EQ(static_cast<uint32_t>(WL_DISPLAY_ERROR_INVALID_OBJECT), mockProtocolErrors()[0].code);
    EXPECT_EQ(nullptr, mockResourceForId(client, id));
    EXPECT_EQ(before, mockResourceLiveCountForClient(client));
    EXPECT_TRUE(surface->shellSurface.empty());
    EXPECT_STREQ("wl_pointer-cursor", surface->roleName);
}

TEST_P(ShellLifecycleTest, ResourceAllocationFailureReportsNoMemoryWithoutShellReference)
{
    auto *manager = bindShell();
    ASSERT_NE(nullptr, manager);
    auto *surface = createWindow();
    ASSERT_NE(nullptr, surface);
    const uint32_t id = nextId++;
    mockFailNextResourceCreate(shellInterface());
    getShellSurface(manager, surface, id);
    EXPECT_EQ(1, mockNoMemoryCount());
    EXPECT_EQ(nullptr, mockResourceForId(client, id));
    EXPECT_TRUE(surface->shellSurface.empty());
    EXPECT_TRUE(mockResourceIsLive(surface->resource));
}

INSTANTIATE_TEST_SUITE_P(LegacyAndXdg, ShellLifecycleTest, testing::Bool());

TEST_F(InputDispatchTest, XdgRoleDefersKeyboardFocusAndEmbeddedResizeSendsConfigure)
{
    const uint32_t managerId = nextId++;
    wstXdgShellBind(client, ctx, 1, managerId);
    auto *manager = mockResourceForId(client, managerId);
    ASSERT_NE(nullptr, manager);
    EXPECT_TRUE(clientInfo->usesXdgShell);
    auto *surface = createWindow();
    ASSERT_NE(nullptr, surface);
    EXPECT_EQ(nullptr, wctx->keyboard->focus);
    ctx->isEmbedded = true;
    const uint32_t shellId = nextId++;
    wstIXdgGetXdgSurface(client, manager, shellId, surface->resource);
    auto *shell = mockResourceForId(client, shellId);
    ASSERT_NE(nullptr, shell);
    EXPECT_EQ(surface, wctx->keyboard->focus);
    ASSERT_EQ(1u, mockXdgConfigures().size());
    EXPECT_EQ(shell, mockXdgConfigures()[0].resource);
    const auto firstSerial = mockXdgConfigures()[0].serial;
    ASSERT_TRUE(wstOutputInit(ctx));
    ASSERT_TRUE(WstCompositorSetOutputSize(wctx, 1920, 1080));
    wstOutputChangeSize(wctx);
    ASSERT_EQ(2u, mockXdgConfigures().size());
    EXPECT_EQ(shell, mockXdgConfigures()[1].resource);
    EXPECT_GT(mockXdgConfigures()[1].serial, firstSerial);
    wstIXdgShellSurfaceDestroy(client, shell);
    EXPECT_TRUE(surface->shellSurface.empty());
    wstIXdgDestroy(client, manager);
    EXPECT_FALSE(mockResourceIsLive(manager));
}

TEST_F(WesterosSurfacePathsTest, FailedSurfaceAndFrameResourceCreationLeavesOwnershipIntact)
{
    const int before = mockResourceLiveCountForClient(client);
    mockFailNextResourceCreate(&wl_surface_interface);
    const uint32_t id = nextId++;
    wstICompositorCreateSurface(client, compositor, id);
    EXPECT_EQ(nullptr, mockResourceForId(client, id));
    EXPECT_EQ(1, mockNoMemoryCount());
    EXPECT_TRUE(ctx->surfaceMap.empty());
    EXPECT_TRUE(ctx->surfaceInfoMap.empty());
    EXPECT_TRUE(ctx->surfaces.empty());
    EXPECT_EQ(before, mockResourceLiveCountForClient(client));

    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    mockFailNextResourceCreate(&wl_callback_interface);
    wstISurfaceFrame(client, surface->resource, nextId++);
    EXPECT_EQ(2, mockNoMemoryCount());
    EXPECT_TRUE(wl_list_empty(&surface->frameCallbackList));
    EXPECT_TRUE(mockResourceIsLive(surface->resource));
}

TEST_F(WesterosSurfacePathsTest, VpcResourceFailureDoesNotLinkSurfaceOrContext)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    mockFailNextResourceCreate(&wl_vpc_surface_interface);
    wstIVpcGetVpcSurface(client, nullptr, nextId++, surface->resource);
    EXPECT_EQ(1, mockNoMemoryCount());
    EXPECT_EQ(nullptr, surface->vpcSurface);
    EXPECT_TRUE(ctx->vpcSurfaces.empty());
}

TEST_F(WesterosSurfacePathsTest, CompositorBindingReportsConnectAndDisconnectAndReleasesClientInfo)
{
    std::vector<int> statuses;
    wctx->clientStatusCB = [](WstCompositor *, int status, int pid, int detail, void *data) {
        EXPECT_EQ(1000, pid);
        EXPECT_EQ(0, detail);
        static_cast<std::vector<int>*>(data)->push_back(status);
    };
    wctx->clientStatusUserData = &statuses;
    const uint32_t id = nextId++;
    wctx->clientCommit = true;
    wstCompositorBind(client, ctx, 9, id);
    auto *binding = mockResourceForId(client, id);
    ASSERT_NE(nullptr, binding);
    EXPECT_EQ(3u, wl_resource_get_version(binding));
    EXPECT_FALSE(wctx->clientCommit);
    EXPECT_EQ((std::vector<int>{WstClient_connected}), statuses);
    ctx->compositorReady = true;
    wctx->clientCommit = true;
    wctx->clientCommitPid = 1000;
    wl_resource_destroy(binding);
    // The production binding destructor frees the client-info object.
    clientInfo = nullptr;
    ctx->compositorReady = false;
    wctx->clientStatusCB = nullptr;
    wctx->clientStatusUserData = nullptr;
    EXPECT_EQ((std::vector<int>{WstClient_connected, WstClient_disconnected}), statuses);
    EXPECT_FALSE(wctx->clientCommit);
    EXPECT_EQ(0, wctx->clientCommitPid);
    EXPECT_EQ(0u, ctx->clientInfoMap.count(client));
}

TEST_F(WesterosSurfacePathsTest, CompositorBindAllocationFailureDoesNotNotifyConnected)
{
    int connected = 0;
    wctx->clientStatusCB = [](WstCompositor *, int, int, int, void *data) { ++*static_cast<int*>(data); };
    wctx->clientStatusUserData = &connected;
    const uint32_t id = nextId++;
    mockFailNextResourceCreate(&wl_compositor_interface);
    wstCompositorBind(client, ctx, 3, id);
    EXPECT_EQ(1, mockNoMemoryCount());
    EXPECT_EQ(nullptr, mockResourceForId(client, id));
    EXPECT_EQ(0, connected);
    wctx->clientStatusCB = nullptr;
    wctx->clientStatusUserData = nullptr;
}

class KeymapOwnershipTest : public WesterosSurfacePathsTest
{
protected:
    void TearDown() override
    {
        if (wctx) wstTerminateKeymap(wctx);
        WesterosSurfacePathsTest::TearDown();
    }
};

TEST_F(KeymapOwnershipTest, KeymapIsReadOnlyMappedAndItsTemporaryFileIsRemovedOnTermination)
{
    ASSERT_TRUE(wstInitializeKeymap(wctx));
    ASSERT_GE(ctx->xkbKeymapFd, 0);
    ASSERT_NE(nullptr, ctx->xkbKeymapArea);
    ASSERT_NE(MAP_FAILED, ctx->xkbKeymapArea);
    EXPECT_EQ(WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, ctx->xkbKeymapFormat);
    EXPECT_EQ(O_RDONLY, fcntl(ctx->xkbKeymapFd, F_GETFL) & O_ACCMODE);
    EXPECT_NE(0, fcntl(ctx->xkbKeymapFd, F_GETFD) & FD_CLOEXEC);
    EXPECT_EQ(ctx->xkbKeymapSize, strlen(ctx->xkbKeymapArea) + 1);
    std::vector<char> contents(ctx->xkbKeymapSize);
    ASSERT_EQ(static_cast<ssize_t>(contents.size()),
              pread(ctx->xkbKeymapFd, contents.data(), contents.size(), 0));
    EXPECT_EQ(0, memcmp(contents.data(), ctx->xkbKeymapArea, contents.size()));
    EXPECT_EQ(-1, write(ctx->xkbKeymapFd, "x", 1));
    EXPECT_EQ(EBADF, errno);

    const int fd = ctx->xkbKeymapFd;
    char procPath[64], filePath[256];
    snprintf(procPath, sizeof(procPath), "/proc/self/fd/%d", fd);
    const ssize_t length = readlink(procPath, filePath, sizeof(filePath) - 1);
    ASSERT_GT(length, 0);
    filePath[length] = '\0';
    EXPECT_EQ(0, access(filePath, F_OK));
    wstTerminateKeymap(wctx);
    EXPECT_EQ(nullptr, ctx->xkbCtx);
    EXPECT_EQ(nullptr, ctx->xkbKeymap);
    EXPECT_EQ(nullptr, ctx->xkbKeymapArea);
    EXPECT_EQ(-1, ctx->xkbKeymapFd);
    EXPECT_EQ(-1, fcntl(fd, F_GETFD));
    EXPECT_EQ(EBADF, errno);
    EXPECT_EQ(-1, access(filePath, F_OK));
    EXPECT_EQ(ENOENT, errno);
}

TEST_F(InputDispatchTest, NestedOutputUpdatesGeometryModeScaleAndEmbeddedMasterDetection)
{
    ASSERT_TRUE(wstOutputInit(ctx));
    ctx->nestedListener.outputHandleGeometry(ctx, 10, 20, 600, 340, 2,
                                            "upstream", "embedded-master", 1);
    EXPECT_EQ(10, ctx->output->x);
    EXPECT_EQ(20, ctx->output->y);
    EXPECT_EQ(600, ctx->output->mmWidth);
    EXPECT_EQ(340, ctx->output->mmHeight);
    EXPECT_EQ(2, ctx->output->subPixel);
    EXPECT_EQ(1, ctx->output->transform);
    EXPECT_STREQ("upstream", ctx->output->make);
    EXPECT_STREQ("embedded-master", ctx->output->model);
    EXPECT_TRUE(ctx->hasEmbeddedMaster);
    // A second geometry event replaces the previously owned strings.
    ctx->nestedListener.outputHandleGeometry(ctx, 0, 0, 500, 300, 1, "other", "monitor", 0);
    EXPECT_STREQ("other", ctx->output->make);
    EXPECT_STREQ("monitor", ctx->output->model);
    ctx->nestedListener.outputHandleMode(ctx, WL_OUTPUT_MODE_CURRENT, 1920, 1080, 60000);
    ctx->nestedListener.outputHandleScale(ctx, 2);
    EXPECT_EQ(1920, wctx->outputWidth);
    EXPECT_EQ(1080, wctx->outputHeight);
    EXPECT_EQ(60000, ctx->output->refreshRate);
    EXPECT_EQ(2, ctx->output->currentScale);
    EXPECT_TRUE(wctx->outputSizeChanged);
    wstCompositorProcessEvents(wctx);
    EXPECT_EQ(1920, ctx->renderer->outputWidth);
    EXPECT_EQ(1080, ctx->renderer->outputHeight);
    EXPECT_FALSE(wctx->outputSizeChanged);
}

namespace {
struct NestedObservation
{
    std::vector<std::vector<int64_t>> events;
    std::string make, model;
    wl_array *keys = nullptr;
};
}

TEST_F(InputDispatchTest, CustomOutputListenerReceivesPayloadWithoutUpdatingLocalOutput)
{
    ASSERT_TRUE(wstOutputInit(ctx));
    const int originalX = ctx->output->x;
    const int originalWidth = wctx->outputWidth;
    const int originalScale = ctx->output->currentScale;
    NestedObservation observed;
    WstOutputNestedListener listener{};
    listener.outputHandleGeometry = [](void *data, int32_t x, int32_t y, int32_t w,
            int32_t h, int32_t subpixel, const char *make, const char *model, int32_t transform) {
        auto *o = static_cast<NestedObservation*>(data);
        o->events.push_back({x, y, w, h, subpixel, transform});
        o->make = make;
        o->model = model;
    };
    listener.outputHandleMode = [](void *data, uint32_t flags, int32_t w, int32_t h, int32_t rate) {
        static_cast<NestedObservation*>(data)->events.push_back({flags, w, h, rate});
    };
    listener.outputHandleScale = [](void *data, int32_t scale) {
        static_cast<NestedObservation*>(data)->events.push_back({scale});
    };
    listener.outputHandleDone = [](void *data) {
        static_cast<NestedObservation*>(data)->events.push_back({});
    };
    ctx->isNested = true;
    ASSERT_TRUE(WstCompositorSetOutputNestedListener(wctx, &listener, &observed));
    ctx->nestedListener.outputHandleGeometry(ctx, 5, 6, 700, 400, 2, "maker", "model", 3);
    ctx->nestedListener.outputHandleMode(ctx, 1, 1920, 1080, 50000);
    ctx->nestedListener.outputHandleScale(ctx, 3);
    ctx->nestedListener.outputHandleDone(ctx);
    EXPECT_TRUE(WstCompositorSetOutputNestedListener(wctx, nullptr, nullptr));
    ctx->isNested = false;
    EXPECT_EQ((std::vector<std::vector<int64_t>>{{5,6,700,400,2,3}, {1,1920,1080,50000}, {3}, {}}),
              observed.events);
    EXPECT_EQ("maker", observed.make);
    EXPECT_EQ("model", observed.model);
    EXPECT_EQ(originalX, ctx->output->x);
    EXPECT_EQ(originalWidth, wctx->outputWidth);
    EXPECT_EQ(originalScale, ctx->output->currentScale);
}

TEST_F(InputDispatchTest, NestedKeyboardEnterCopiesKeysAndRepeatSettingsWithoutAliasing)
{
    uint32_t keys[] = {30, 42};
    wl_array incoming{sizeof(keys), sizeof(keys), keys};
    ctx->nestedListener.keyboardHandleEnter(ctx, &incoming);
    ASSERT_EQ(sizeof(keys), wctx->keyboard->keys.size);
    ASSERT_NE(nullptr, wctx->keyboard->keys.data);
    EXPECT_NE(incoming.data, wctx->keyboard->keys.data);
    keys[0] = 99;
    auto *copied = static_cast<uint32_t*>(wctx->keyboard->keys.data);
    EXPECT_EQ(30u, copied[0]);
    EXPECT_EQ(42u, copied[1]);
    ctx->nestedListener.keyboardHandleRepeatInfo(ctx, 25, 500);
    EXPECT_EQ(25, ctx->seat->keyRepeatRate);
    EXPECT_EQ(500, ctx->seat->keyRepeatDelay);
}

TEST_F(InputDispatchTest, CustomKeyboardListenerInterceptsEventsInsteadOfQueuing)
{
    NestedObservation observed;
    WstKeyboardNestedListener listener{};
    listener.keyboardHandleKeyMap = [](void *data, uint32_t format, int fd, uint32_t size) {
        static_cast<NestedObservation*>(data)->events.push_back({format, fd, size});
    };
    listener.keyboardHandleEnter = [](void *data, wl_array *keys) {
        static_cast<NestedObservation*>(data)->keys = keys;
    };
    listener.keyboardHandleLeave = [](void *data) {
        static_cast<NestedObservation*>(data)->events.push_back({});
    };
    listener.keyboardHandleKey = [](void *data, uint32_t time, uint32_t key, uint32_t state) {
        static_cast<NestedObservation*>(data)->events.push_back({time, key, state});
    };
    listener.keyboardHandleModifiers = [](void *data, uint32_t d, uint32_t l, uint32_t locked, uint32_t group) {
        static_cast<NestedObservation*>(data)->events.push_back({d, l, locked, group});
    };
    listener.keyboardHandleRepeatInfo = [](void *data, int32_t rate, int32_t delay) {
        static_cast<NestedObservation*>(data)->events.push_back({rate, delay});
    };
    ctx->finishFrameFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    ASSERT_GE(ctx->finishFrameFd, 0);
    ctx->isNested = true;
    ASSERT_TRUE(WstCompositorSetKeyboardNestedListener(wctx, &listener, &observed));
    wl_array keys{};
    ctx->nestedListener.keyboardHandleKeyMap(ctx, 1, ctx->finishFrameFd, 128);
    ctx->nestedListener.keyboardHandleEnter(ctx, &keys);
    ctx->nestedListener.keyboardHandleKey(ctx, 123, 30, 1);
    ctx->nestedListener.keyboardHandleModifiers(ctx, 1, 2, 4, 3);
    ctx->nestedListener.keyboardHandleRepeatInfo(ctx, 25, 500);
    ctx->nestedListener.keyboardHandleLeave(ctx);
    EXPECT_TRUE(WstCompositorSetKeyboardNestedListener(wctx, nullptr, nullptr));
    ctx->isNested = false;
    EXPECT_EQ((std::vector<std::vector<int64_t>>{
        {1,ctx->finishFrameFd,128}, {123,30,1}, {1,2,4,3}, {25,500}, {}}), observed.events);
    EXPECT_EQ(&keys, observed.keys);
    EXPECT_EQ(1u, ctx->xkbKeymapFormat);
    EXPECT_EQ(128u, ctx->xkbKeymapSize);
    EXPECT_EQ(ctx->finishFrameFd, ctx->xkbKeymapFd);
    ctx->xkbKeymapFd = -1; // finishFrameFd owns the descriptor in this fixture.
    EXPECT_EQ(0, wctx->eventIndex);
    EXPECT_TRUE(mockInputEvents().empty());
}

TEST_F(InputDispatchTest, CustomPointerListenerPreservesFixedPointCoordinatesAndAxis)
{
    NestedObservation observed;
    WstPointerNestedListener listener{};
    listener.pointerHandleEnter = [](void *data, wl_fixed_t x, wl_fixed_t y) {
        static_cast<NestedObservation*>(data)->events.push_back({x, y});
    };
    listener.pointerHandleMotion = [](void *data, uint32_t time, wl_fixed_t x, wl_fixed_t y) {
        static_cast<NestedObservation*>(data)->events.push_back({time, x, y});
    };
    listener.pointerHandleButton = [](void *data, uint32_t time, uint32_t button, uint32_t state) {
        static_cast<NestedObservation*>(data)->events.push_back({time, button, state});
    };
    listener.pointerHandleAxis = [](void *data, uint32_t time, uint32_t axis, wl_fixed_t value) {
        static_cast<NestedObservation*>(data)->events.push_back({time, axis, value});
    };
    listener.pointerHandleLeave = [](void *data) {
        static_cast<NestedObservation*>(data)->events.push_back({});
    };
    ctx->isNested = true;
    ASSERT_TRUE(WstCompositorSetPointerNestedListener(wctx, &listener, &observed));
    ctx->nestedListener.pointerHandleEnter(ctx, nullptr, 384, 640);
    ctx->nestedListener.pointerHandleMotion(ctx, 10, 448, 704);
    ctx->nestedListener.pointerHandleButton(ctx, 11, 272, 1);
    ctx->nestedListener.pointerHandleAxis(ctx, 12, 0, -128);
    ctx->nestedListener.pointerHandleLeave(ctx, nullptr);
    EXPECT_TRUE(WstCompositorSetPointerNestedListener(wctx, nullptr, nullptr));
    ctx->isNested = false;
    EXPECT_EQ((std::vector<std::vector<int64_t>>{
        {384,640}, {10,448,704}, {11,272,1}, {12,0,-128}, {}}), observed.events);
    EXPECT_EQ(0, wctx->eventIndex);
    EXPECT_TRUE(mockInputEvents().empty());
}

TEST_F(InputDispatchTest, CustomTouchListenerInterceptsEntireGesture)
{
    NestedObservation observed;
    WstTouchNestedListener listener{};
    listener.touchHandleDown = [](void *data, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y) {
        static_cast<NestedObservation*>(data)->events.push_back({time, id, x, y});
    };
    listener.touchHandleMotion = listener.touchHandleDown;
    listener.touchHandleUp = [](void *data, uint32_t time, int32_t id) {
        static_cast<NestedObservation*>(data)->events.push_back({time, id});
    };
    listener.touchHandleFrame = [](void *data) {
        static_cast<NestedObservation*>(data)->events.push_back({});
    };
    // Unlike the other listener types, touch has no public registration API.
    ctx->touchNestedListener = &listener;
    ctx->touchNestedListenerUserData = &observed;
    ctx->nestedListener.touchHandleDown(ctx, nullptr, 10, 7, 384, 640);
    ctx->nestedListener.touchHandleMotion(ctx, 11, 7, 448, 704);
    ctx->nestedListener.touchHandleUp(ctx, 12, 7);
    ctx->nestedListener.touchHandleFrame(ctx);
    ctx->touchNestedListener = nullptr;
    ctx->touchNestedListenerUserData = nullptr;
    EXPECT_EQ((std::vector<std::vector<int64_t>>{
        {10,7,384,640}, {11,7,448,704}, {12,7}, {}}), observed.events);
    EXPECT_EQ(0, wctx->eventIndex);
    EXPECT_TRUE(mockInputEvents().empty());
}

TEST_F(InputDispatchTest, DefaultNestedPointerCallbacksQueueAndTranslateIntoLocalCoordinates)
{
    auto *surface = createWindow();
    ASSERT_NE(nullptr, surface);
    mockInputEventsReset();
    ctx->isNested = true;
    ctx->nestedListener.pointerHandleEnter(ctx, nullptr, wl_fixed_from_int(40), wl_fixed_from_int(60));
    ctx->nestedListener.pointerHandleMotion(ctx, 100, wl_fixed_from_int(45), wl_fixed_from_int(65));
    ctx->nestedListener.pointerHandleLeave(ctx, nullptr);
    EXPECT_EQ(3, wctx->eventIndex);
    EXPECT_TRUE(mockInputEvents().empty());
    wstCompositorProcessEvents(wctx);
    ctx->isNested = false;
    const auto &sent = mockInputEvents();
    ASSERT_EQ(3u, sent.size());
    EXPECT_EQ(MockInputEventType::PointerEnter, sent[0].type);
    EXPECT_EQ(surface->resource, sent[0].surface);
    EXPECT_EQ((std::vector<int64_t>{30*256,40*256}), sent[0].values);
    EXPECT_EQ(MockInputEventType::PointerMotion, sent[1].type);
    ASSERT_EQ(3u, sent[1].values.size());
    EXPECT_EQ(35*256, sent[1].values[1]);
    EXPECT_EQ(45*256, sent[1].values[2]);
    EXPECT_EQ(MockInputEventType::PointerLeave, sent[2].type);
    EXPECT_EQ(nullptr, wctx->pointer->focus);
}

TEST_F(InputDispatchTest, DefaultNestedTouchCallbacksQueueGestureWithOriginalTimeAndId)
{
    auto *surface = createWindow();
    ASSERT_NE(nullptr, surface);
    mockInputEventsReset();
    ctx->isNested = true;
    ctx->nestedListener.touchHandleDown(ctx, nullptr, 100, 3, wl_fixed_from_int(40), wl_fixed_from_int(60));
    ctx->nestedListener.touchHandleMotion(ctx, 101, 3, wl_fixed_from_int(45), wl_fixed_from_int(65));
    ctx->nestedListener.touchHandleUp(ctx, 102, 3);
    ctx->nestedListener.touchHandleFrame(ctx);
    EXPECT_EQ(4, wctx->eventIndex);
    EXPECT_TRUE(mockInputEvents().empty());
    wstCompositorProcessEvents(wctx);
    ctx->isNested = false;
    const auto &sent = mockInputEvents();
    ASSERT_EQ(4u, sent.size());
    EXPECT_EQ(MockInputEventType::TouchDown, sent[0].type);
    EXPECT_EQ(surface->resource, sent[0].surface);
    EXPECT_EQ((std::vector<int64_t>{100,3,30*256,40*256}), sent[0].values);
    EXPECT_EQ(MockInputEventType::TouchMotion, sent[1].type);
    EXPECT_EQ((std::vector<int64_t>{101,3,35*256,45*256}), sent[1].values);
    EXPECT_EQ(MockInputEventType::TouchUp, sent[2].type);
    EXPECT_EQ((std::vector<int64_t>{102,3}), sent[2].values);
    EXPECT_EQ(MockInputEventType::TouchFrame, sent[3].type);
}

TEST_F(WesterosSurfacePathsTest, NestedVpcBridgeUpdatesOnlyMatchingSurfaceAndSchedulesRepaint)
{
    auto *first = createSurface();
    auto *second = createSurface();
    ASSERT_NE(nullptr, first);
    ASSERT_NE(nullptr, second);
    wstIVpcGetVpcSurface(client, nullptr, nextId++, first->resource);
    wstIVpcGetVpcSurface(client, nullptr, nextId++, second->resource);
    ASSERT_NE(nullptr, first->vpcSurface);
    ASSERT_NE(nullptr, second->vpcSurface);
    wl_surface nestedA{}, nestedB{}, unknown{};
    first->surfaceNested = &nestedA;
    second->surfaceNested = &nestedB;
    ctx->hasVpcBridge = true;
    ctx->needRepaint = false;
    ctx->nestedListener.vpcVideoXformChange(ctx, &unknown, 1, 2, 3, 4, 5, 6, 1920, 1080);
    EXPECT_FALSE(ctx->needRepaint);
    ctx->nestedListener.vpcVideoPathChange(ctx, &nestedB, WL_VPC_SURFACE_PATHWAY_GRAPHICS);
    ctx->nestedListener.vpcVideoXformChange(ctx, &nestedB, 10, 20, 3, 2, 5, 4, 1920, 1080);
    // These proxy identities are borrowed by the test, not owned by a connection.
    first->surfaceNested = second->surfaceNested = nullptr;
    ctx->hasVpcBridge = false;
    EXPECT_TRUE(ctx->needRepaint);
    EXPECT_TRUE(first->vpcSurface->useHWPathVpcBridge);
    EXPECT_FALSE(second->vpcSurface->useHWPathVpcBridge);
    EXPECT_EQ(0, first->vpcSurface->xTransVpcBridge);
    auto *vpc = second->vpcSurface;
    EXPECT_EQ(10, vpc->xTransVpcBridge);
    EXPECT_EQ(20, vpc->yTransVpcBridge);
    EXPECT_EQ(3, vpc->xScaleNumVpcBridge);
    EXPECT_EQ(2, vpc->xScaleDenomVpcBridge);
    EXPECT_EQ(5, vpc->yScaleNumVpcBridge);
    EXPECT_EQ(4, vpc->yScaleDenomVpcBridge);
    EXPECT_EQ(1920, vpc->outputWidthVpcBridge);
    EXPECT_EQ(1080, vpc->outputHeightVpcBridge);
}

class StartupGlobalFailureTest : public WesterosStartupPathsTest,
                                public testing::WithParamInterface<const struct wl_interface*>
{
};

TEST_P(StartupGlobalFailureTest, AbortsBeforeEventLoopAndReleasesPartialInitialization)
{
    bool entered = false;
    mockDisplayRunHook([](wl_display *, void *data) { *static_cast<bool*>(data) = true; }, &entered);
    mockFailNextGlobalCreate(GetParam());
    wstCompositorThread(wctx);
    EXPECT_TRUE(ctx->compositorAborted);
    EXPECT_FALSE(ctx->compositorReady);
    EXPECT_FALSE(entered);
    EXPECT_EQ(nullptr, ctx->displayTimer);
    EXPECT_EQ(nullptr, ctx->finishFrameSource);
    EXPECT_EQ(-1, ctx->finishFrameFd);
    ctx->compositorThreadStarted = false;
    pthread_mutex_lock(&ctx->mutex);
    wstCompositorReleaseResources(ctx);
    pthread_mutex_unlock(&ctx->mutex);
    EXPECT_EQ(nullptr, ctx->display);
    EXPECT_EQ(nullptr, ctx->output);
    EXPECT_EQ(nullptr, ctx->seat);
    EXPECT_EQ(nullptr, ctx->renderer);
    EXPECT_EQ(nullptr, wctx->keyboard);
    EXPECT_EQ(nullptr, wctx->pointer);
    EXPECT_EQ(nullptr, wctx->touch);
}

INSTANTIATE_TEST_SUITE_P(RequiredGlobals, StartupGlobalFailureTest,
    testing::Values(&wl_compositor_interface, &wl_shell_interface, &xdg_wm_base_interface,
                    &wl_vpc_interface, &wl_seat_interface));

TEST_F(EmbeddedCompositionTest, UnboundClientCallbackRoutesBindingToMatchingVirtualCompositor)
{
    auto *virt = WstCompositorCreateVirtualEmbedded(wctx);
    ASSERT_NE(nullptr, virt);
    struct State { WstCompositor *virt; int calls; } state{virt, 0};
    ctx->unboundClientCB = [](WstCompositor *, int pid, void *data) {
        auto *state = static_cast<State*>(data);
        ++state->calls;
        state->virt->clientPid = pid;
    };
    ctx->unboundClientUserData = &state;
    const uint32_t id = nextId++;
    wstCompositorBind(client, ctx, 3, id);
    ctx->unboundClientCB = nullptr;
    ctx->unboundClientUserData = nullptr;
    auto *binding = mockResourceForId(client, id);
    ASSERT_NE(nullptr, binding);
    EXPECT_EQ(1, state.calls);
    EXPECT_EQ(1000, virt->clientPid);
    EXPECT_EQ(virt, clientInfo->wctx);
    EXPECT_EQ(virt, wstGetCompositorFromClient(ctx, client));
    EXPECT_TRUE(WstCompositorStart(virt));
    wl_resource_destroy(binding);
    clientInfo = nullptr;
    EXPECT_EQ(0u, ctx->clientInfoMap.count(client));
}

TEST_F(WesterosSurfacePathsTest, ShellAndXdgBindingFailuresDoNotRegisterResources)
{
    const int before = mockResourceLiveCountForClient(client);
    mockFailNextResourceCreate(&wl_shell_interface);
    const uint32_t shellId = nextId++;
    wstShellBind(client, ctx, 1, shellId);
    EXPECT_EQ(nullptr, mockResourceForId(client, shellId));
    EXPECT_EQ(1, mockNoMemoryCount());
    mockFailNextResourceCreate(&xdg_wm_base_interface);
    const uint32_t xdgId = nextId++;
    wstXdgShellBind(client, ctx, 1, xdgId);
    EXPECT_EQ(nullptr, mockResourceForId(client, xdgId));
    EXPECT_EQ(2, mockNoMemoryCount());
    EXPECT_FALSE(clientInfo->usesXdgShell);
    EXPECT_EQ(before, mockResourceLiveCountForClient(client));
}

TEST_F(WesterosSurfacePathsTest, RegionAndSurfaceUnsupportedProtocolsStaySafe)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);

    wstISurfaceDamage(client, surface->resource, 10, 20, 100, 50);
    wstISurfaceSetBufferTransform(client, surface->resource, 7);
    wstISurfaceSetBufferScale(client, surface->resource, 4);
    wstISurfaceSetOpaqueRegion(client, surface->resource, nullptr);
    wstISurfaceSetInputRegion(client, surface->resource, nullptr);

    const uint32_t regionId = nextId++;
    wstICompositorCreateRegion(client, compositor, regionId);
    wl_resource *regionResource = mockResourceForId(client, regionId);
    ASSERT_NE(nullptr, regionResource);
    EXPECT_TRUE(mockResourceIsLive(regionResource));

    wstIRegionAdd(client, regionResource, 1, 2, 30, 40);
    wstIRegionSubtract(client, regionResource, 5, 6, 10, 12);
    wstIRegionDestroy(client, regionResource);
    EXPECT_FALSE(mockResourceIsLive(regionResource));
    EXPECT_EQ(0, mockResourceInvalidDestroyCount());
}

TEST_F(WesterosSurfacePathsTest, RepeaterShmLifecycleCreatesResizesAndDestroysPoolBuffer)
{
    ctx->display = wl_display_create();
    ASSERT_NE(nullptr, ctx->display);
    ctx->isRepeater = true;
    ctx->nc = WstNestedConnectionCreate(wctx, "wayland-0", 1920, 1080, nullptr, ctx);
    ASSERT_NE(nullptr, ctx->nc);
    EXPECT_TRUE(wstShmInit(ctx));
    ASSERT_NE(nullptr, ctx->shm);

    const uint32_t shmId = nextId++;
    wstShmBind(client, ctx->shm, 1, shmId);
    wl_resource *shmResource = mockResourceForId(client, shmId);
    ASSERT_NE(nullptr, shmResource);
    EXPECT_EQ(ctx->shm, wl_resource_get_user_data(shmResource));

    int fd[2];
    ASSERT_EQ(0, pipe(fd));
    const uint32_t poolId = nextId++;
    wstIShmCreatePool(client, shmResource, poolId, fd[0], 4096);
    close(fd[1]);
    wl_resource *poolResource = mockResourceForId(client, poolId);
    ASSERT_NE(nullptr, poolResource);
    WstShmPool *pool = static_cast<WstShmPool*>(wl_resource_get_user_data(poolResource));
    ASSERT_NE(nullptr, pool);
    EXPECT_EQ(1, pool->refCount);

    wstIShmPoolResize(client, poolResource, 8192);
    const uint32_t bufferId = nextId++;
    wstIShmPoolCreateBuffer(client, poolResource, bufferId, 0, 64, 32, 256, WL_SHM_FORMAT_ARGB8888);
    wl_resource *bufferResource = mockResourceForId(client, bufferId);
    ASSERT_NE(nullptr, bufferResource);
    WstShmBuffer *buffer = static_cast<WstShmBuffer*>(wl_resource_get_user_data(bufferResource));
    ASSERT_NE(nullptr, buffer);
    EXPECT_EQ(64, buffer->width);
    EXPECT_EQ(32, buffer->height);
    EXPECT_EQ(256, buffer->stride);
    EXPECT_EQ(pool, buffer->pool);

    wstIShmBufferDestroy(client, bufferResource);
    EXPECT_FALSE(mockResourceIsLive(bufferResource));
    wstIShmPoolDestroy(client, poolResource);
    EXPECT_FALSE(mockResourceIsLive(poolResource));
    wstShmTerm(ctx);
    EXPECT_EQ(nullptr, ctx->shm);
    WstNestedConnectionDestroy(ctx->nc);
    ctx->nc = nullptr;
}

TEST_P(ShellLifecycleTest, ShellAndXdgRequestHandlersAreSafeOnSurfaceResources)
{
    wl_resource *manager = bindShell();
    ASSERT_NE(nullptr, manager);
    auto *surface = createWindow();
    ASSERT_NE(nullptr, surface);
    wl_resource *shellResource = mockResourceForId(client, 1);
    if (!shellResource)
    {
        // Stable and legacy shell resources use the next live protocol ID.
        shellResource = surface->shellSurface.empty() ? nullptr : surface->shellSurface.back()->resource;
    }
    if (!GetParam())
    {
        // Legacy shell: create the shell surface explicitly.
        const uint32_t shellSurfaceId = nextId++;
        wstIShellGetShellSurface(client, manager, shellSurfaceId, surface->resource);
        shellResource = mockResourceForId(client, shellSurfaceId);
        ASSERT_NE(nullptr, shellResource);
        wstIShellSurfacePong(client, shellResource, 11);
        wstIShellSurfaceMove(client, shellResource, compositor, 12);
        wstIShellSurfaceResize(client, shellResource, compositor, 13, 4);
        wstIShellSurfaceSetTopLevel(client, shellResource);
        wstIShellSurfaceSetTransient(client, shellResource, surface->resource, 1, 2, 3);
        wstIShellSurfaceSetFullscreen(client, shellResource, 1, 60, nullptr);
        wstIShellSurfaceSetPopup(client, shellResource, compositor, 14, surface->resource, 3, 4, 5);
        wstIShellSurfaceSetMaximized(client, shellResource, nullptr);
        wstIShellSurfaceSetTitle(client, shellResource, "new title");
        wstIShellSurfaceSetClass(client, shellResource, "new class");
        EXPECT_STREQ("new title", static_cast<WstShellSurface*>(wl_resource_get_user_data(shellResource))->title);
        EXPECT_STREQ("new class", static_cast<WstShellSurface*>(wl_resource_get_user_data(shellResource))->className);
    }
    else
    {
        const uint32_t xdgSurfaceId = nextId++;
        wstIXdgGetXdgSurface(client, manager, xdgSurfaceId, surface->resource);
        shellResource = mockResourceForId(client, xdgSurfaceId);
        ASSERT_NE(nullptr, shellResource);
        wstIXdgPong(client, manager, 21);
        wstIXdgShellSurfaceSetParent(client, shellResource, surface->resource);
        wstIXdgShellSurfaceSetTitle(client, shellResource, "xdg title");
        wstIXdgShellSurfaceSetAppId(client, shellResource, "com.example.app");
        wstIXdgShellSurfaceShowWindowMenu(client, shellResource, compositor, 22, 1, 2);
        wstIXdgShellSurfaceMove(client, shellResource, compositor, 23);
        wstIXdgShellSurfaceResize(client, shellResource, compositor, 24, 8);
        wstIXdgShellSurfaceAckConfigure(client, shellResource, 25);
        wstIXdgShellSurfaceSetWindowGeometry(client, shellResource, 10, 20, 640, 480);
        wstIXdgShellSurfaceSetMaximized(client, shellResource);
        wstIXdgShellSurfaceUnSetMaximized(client, shellResource);
        wstIXdgShellSurfaceSetFullscreen(client, shellResource, nullptr);
        wstIXdgShellSurfaceUnSetFullscreen(client, shellResource);
        wstIXdgShellSurfaceSetMinimized(client, shellResource);
#if defined(USE_XDG_STABLE)
        wstIXdgShellGetTopLevel(client, shellResource, nextId++);
        wstIXdgShellGetPopup(client, shellResource, nextId++, surface->resource, nullptr);
        wstIXdgShellAckConfigure(client, shellResource, 26);
        wstIXdgCreatePositioner(client, shellResource, nextId++);
#endif
        WstShellSurface *shellSurface = static_cast<WstShellSurface*>(wl_resource_get_user_data(shellResource));
        ASSERT_NE(nullptr, shellSurface);
        EXPECT_STREQ("xdg title", shellSurface->title);
    }
}

TEST_P(ShellLifecycleTest, XdgPopupAndShellRequestPathsDoNotCreateUnexpectedResources)
{
    wl_resource *manager = bindShell();
    ASSERT_NE(nullptr, manager);
    auto *surface = createWindow();
    ASSERT_NE(nullptr, surface);

    if (GetParam())
    {
        const uint32_t id = nextId++;
        wstIXdgGetXdgSurface(client, manager, id, surface->resource);
        wl_resource *xdgSurface = mockResourceForId(client, id);
        ASSERT_NE(nullptr, xdgSurface);
        wstIXdgGetXdgPopup(client, manager, nextId++, surface->resource,
                           surface->resource, compositor, 30, 5, 6);
        wstIXdgUseUnstableVersion(client, manager, 5);
        wstIXdgPong(client, manager, 31);
        wstIXdgShellSurfaceSetAppId(client, xdgSurface, "popup.app");
    }
    else
    {
        const uint32_t id = nextId++;
        wstIShellGetShellSurface(client, manager, id, surface->resource);
        wl_resource *shellSurface = mockResourceForId(client, id);
        ASSERT_NE(nullptr, shellSurface);
        wstIShellSurfacePong(client, shellSurface, 40);
        wstIShellSurfaceSetFullscreen(client, shellSurface, 2, 30, nullptr);
        wstIShellSurfaceSetPopup(client, shellSurface, compositor, 41,
                                 surface->resource, 7, 8, 9);
    }
}

TEST_F(WesterosSurfacePathsTest, VirtualEmbeddedListenerBindAndSurfaceOwnershipPaths)
{
    ctx->isEmbedded = true;
    wctx->isVirtual = true;

    struct State
    {
        WstCompositor *compositor;
        int calls;
    } state{wctx, 0};

    EXPECT_TRUE(WstCompositorSetVirtualEmbeddedUnBoundClientListener(
        wctx,
        [](WstCompositor *compositor, int pid, void *data)
        {
            auto *state = static_cast<State*>(data);
            ++state->calls;
            EXPECT_EQ(compositor, state->compositor);
            EXPECT_EQ(1234, pid);
        },
        &state));
    EXPECT_EQ(&state, ctx->unboundClientUserData);
    EXPECT_NE(nullptr, ctx->unboundClientCB);

    EXPECT_TRUE(WstCompositorVirtualEmbeddedBindClient(wctx, 1234));
    EXPECT_EQ(1234, wctx->clientPid);

    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    EXPECT_TRUE(WstCompositorVirtualEmbeddedSetSurfaceOwner(wctx, surface->surfaceId));
    EXPECT_EQ(wctx, surface->compositor);
    EXPECT_TRUE(WstCompositorHasSurface(wctx, surface->surfaceId));
    EXPECT_FALSE(WstCompositorHasSurface(wctx, surface->surfaceId + 100000));

    ctx->unboundClientCB = nullptr;
    ctx->unboundClientUserData = nullptr;
}

TEST_F(WesterosSurfacePathsTest, InvalidVirtualEmbeddedSettingsAreRejected)
{
    ctx->isEmbedded = false;
    wctx->isVirtual = false;
    EXPECT_FALSE(WstCompositorSetVirtualEmbeddedUnBoundClientListener(wctx, nullptr, nullptr));
    EXPECT_NE('\0', wctx->lastErrorDetail[0]);

    memset(wctx->lastErrorDetail, 0, sizeof(wctx->lastErrorDetail));
    EXPECT_FALSE(WstCompositorVirtualEmbeddedBindClient(wctx, 55));
    EXPECT_NE('\0', wctx->lastErrorDetail[0]);
    EXPECT_FALSE(WstCompositorVirtualEmbeddedSetSurfaceOwner(wctx, 123));
}

TEST_F(WesterosSurfacePathsTest, PointerTouchAndVpcReleaseHandlersDestroyTheirResources)
{
    wl_resource *pointer = wl_resource_create(client, &wl_pointer_interface, 7, nextId++);
    ASSERT_NE(nullptr, pointer);
    wl_resource_set_implementation(pointer, nullptr, nullptr, nullptr);
    wstIPointerRelease(client, pointer);
    EXPECT_FALSE(mockResourceIsLive(pointer));

    wl_resource *touch = wl_resource_create(client, &wl_touch_interface, 7, nextId++);
    ASSERT_NE(nullptr, touch);
    wl_resource_set_implementation(touch, nullptr, nullptr, nullptr);
    wstITouchRelease(client, touch);
    EXPECT_FALSE(mockResourceIsLive(touch));

    const uint32_t vpcId = nextId++;
    wstVpcBind(client, ctx, 1, vpcId);
    wl_resource *vpc = mockResourceForId(client, vpcId);
    ASSERT_NE(nullptr, vpc);
    EXPECT_EQ(ctx, wl_resource_get_user_data(vpc));
}

TEST_F(WesterosSurfacePathsTest, VpcBindingAllocationFailurePostsNoMemory)
{
    mockFailNextResourceCreate(&wl_vpc_interface);
    const uint32_t id = nextId++;
    wstVpcBind(client, ctx, 1, id);
    EXPECT_EQ(nullptr, mockResourceForId(client, id));
    EXPECT_GE(mockNoMemoryCount(), 1);
}

TEST_F(WesterosSurfacePathsTest, ClientDestroyedListenerRemovesAndFreesClientInfo)
{
    ASSERT_NE(nullptr, clientInfo);
    ASSERT_EQ(1u, ctx->clientInfoMap.count(client));
    wstClientDestroyed(&clientInfo->destroyListener, client);
    clientInfo = nullptr;
    EXPECT_EQ(0u, ctx->clientInfoMap.count(client));
}

TEST_F(WesterosSurfacePathsTest, DirectNestedCallbacksObserveStartEndAndShmFormat)
{
    struct CallbackState
    {
        int terminatedCalls;
    } state{0};

    ctx->remoteBegin = [](struct wl_display *, struct wl_display *) -> bool
    {
        return true;
    };
    ctx->terminatedCB = [](WstCompositor *, void *data)
    {
        ++static_cast<CallbackState*>(data)->terminatedCalls;
    };
    ctx->terminatedUserData = &state;

    wstDefaultNestedConnectionStarted(ctx);
    EXPECT_EQ(nullptr, ctx->ncDisplay);

    wstDefaultNestedConnectionEnded(ctx);
    EXPECT_EQ(1, state.terminatedCalls);

    wstDefaultNestedShmFormat(ctx, WL_SHM_FORMAT_ARGB8888);
    wstDefaultNestedShmFormat(ctx, 0xFFFFFFFF);

    ctx->remoteBegin = nullptr;
    ctx->terminatedCB = nullptr;
    ctx->terminatedUserData = nullptr;
}

TEST_F(WesterosSurfacePathsTest, SimpleShellScaleAndTimingHelpersExecute)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    simpleShellSetScale(ctx, surface->surfaceId, 1.25f, 0.75f);
    simpleShellSetScale(ctx, surface->surfaceId + 100000, 1.0f, 1.0f);
    EXPECT_GT(GetTimeUS(), 0LL);
}

TEST_F(WesterosSurfacePathsTest, SurfaceNameCanBeReplacedAndReusedAsInput)
{
    auto *surface = createSurface();
    ASSERT_NE(nullptr, surface);
    simpleShellSetName(ctx, surface->surfaceId, "first");
    simpleShellSetName(ctx, surface->surfaceId, "second");
    EXPECT_STREQ("second", surface->name);
    simpleShellSetName(ctx, surface->surfaceId, surface->name);
    EXPECT_STREQ("second", surface->name);
}

TEST_F(WesterosSurfacePathsTest, ChildStdoutMonitorForwardsOutputAndClosesPipe)
{
    int descriptors[2];
    ASSERT_EQ(0, pipe(descriptors));
    const char output[] = "child output\nsecond line\n";
    EXPECT_EQ(static_cast<ssize_t>(sizeof(output) - 1),
              write(descriptors[WstPipeDescriptor_ChildWrite], output, sizeof(output) - 1));
    testing::internal::CaptureStdout();
    wstMonitorChildProcessStdout(descriptors);
    EXPECT_EQ(output, testing::internal::GetCapturedStdout());
    errno = 0;
    EXPECT_EQ(-1, fcntl(descriptors[WstPipeDescriptor_ParentRead], F_GETFD));
    EXPECT_EQ(EBADF, errno);
}

TEST_F(WesterosSurfacePathsTest, ChildStdoutMonitorReportsReadFailure)
{
    int descriptors[2] = {-1, -1};
    testing::internal::CaptureStderr();
    wstMonitorChildProcessStdout(descriptors);
    EXPECT_NE(std::string::npos, testing::internal::GetCapturedStderr().find("read failed!"));
}

TEST_F(WesterosSurfacePathsTest, DefaultCursorAndDcRegistryCallbacksAreSafeWhenObjectsAreNull)
{
    dcSeatName(ctx, ctx->dcSeat, "test-seat");
    dcSeatCapabilities(ctx, ctx->dcSeat, 0);
    dcRegistryHandleGlobal(ctx, nullptr, 1, "wl_compositor", 4);
    dcRegistryHandleGlobal(ctx, nullptr, 2, "wl_shm", 1);
    dcRegistryHandleGlobal(ctx, nullptr, 3, "wl_seat", 4);
    dcRegistryHandleGlobal(ctx, nullptr, 4, "unknown-interface", 1);
    dcRegistryHandleGlobalRemove(ctx, nullptr, 1);

    wstTerminateDefaultCursor(wctx);
    EXPECT_EQ(nullptr, ctx->dcCursorSurface);
    EXPECT_EQ(nullptr, ctx->dcPool);
    EXPECT_EQ(-1, ctx->dcPoolFd);
}
TEST_F(InputDispatchTest, RepeaterPointerAndTouchForwardEventsToSurfaceMatchedByNestedHandle)
{
    auto *surface = createWindow();
    ASSERT_NE(nullptr, surface);
    auto *nestedHandle = reinterpret_cast<wl_surface*>(static_cast<uintptr_t>(0x1000));
    surface->surfaceNested = nestedHandle;
    auto *unknownHandle = reinterpret_cast<wl_surface*>(static_cast<uintptr_t>(0x2000));
    mockInputEventsReset();

    // Surface teardown would hand the fake handle to a null nested connection.
    struct Restore
    {
        WstContext *ctx;
        WstSurface *surface;
        ~Restore()
        {
            surface->surfaceNested = nullptr;
            ctx->isRepeater = false;
            ctx->isNested = false;
        }
    } restore{ctx, surface};

    ctx->isNested = true;
    ctx->isRepeater = true;

    wstProcessPointerEnter(wctx->pointer, 7, 9, unknownHandle);
    EXPECT_EQ(nullptr, wctx->pointer->focus);
    EXPECT_TRUE(mockInputEvents().empty());

    wstProcessPointerEnter(wctx->pointer, 7, 9, nestedHandle);
    EXPECT_EQ(surface, wctx->pointer->focus);
    ASSERT_EQ(1u, events(MockInputEventType::PointerEnter).size());
    EXPECT_EQ((std::vector<int64_t>{7, 9}), events(MockInputEventType::PointerEnter)[0].values);

    wstProcessPointerMoveEvent(wctx->pointer, 11, 13);
    auto motion = events(MockInputEventType::PointerMotion);
    ASSERT_EQ(1u, motion.size());
    ASSERT_EQ(3u, motion[0].values.size());
    EXPECT_EQ(wl_fixed_from_int(11), motion[0].values[1]);
    EXPECT_EQ(wl_fixed_from_int(13), motion[0].values[2]);

    wstProcessPointerLeave(wctx->pointer, unknownHandle);
    EXPECT_TRUE(events(MockInputEventType::PointerLeave).empty());
    EXPECT_EQ(surface, wctx->pointer->focus);

    wstProcessPointerLeave(wctx->pointer, nestedHandle);
    EXPECT_EQ(1u, events(MockInputEventType::PointerLeave).size());
    EXPECT_EQ(nullptr, wctx->pointer->focus);

    wstProcessTouchDownEvent(wctx->touch, 500, 2, 21, 22, nestedHandle);
    auto down = events(MockInputEventType::TouchDown);
    ASSERT_EQ(1u, down.size());
    EXPECT_EQ((std::vector<int64_t>{500, 2, 21*256, 22*256}), down[0].values);
    EXPECT_EQ(surface, wctx->touch->focus);
}

TEST_F(WesterosSurfacePathsTest, SurfaceIdsListOnlySurfacesOwnedByTheCompositor)
{
    auto *first = createSurface();
    auto *second = createSurface();
    ASSERT_NE(nullptr, first);
    ASSERT_NE(nullptr, second);

    std::vector<int> ids{-1};
    EXPECT_TRUE(WstCompositorGetSurfaceIds(wctx, ids));
    EXPECT_EQ(2u, ids.size());
    EXPECT_NE(ids.end(), std::find(ids.begin(), ids.end(), first->surfaceId));
    EXPECT_NE(ids.end(), std::find(ids.begin(), ids.end(), second->surfaceId));

    EXPECT_FALSE(WstCompositorGetSurfaceIds(nullptr, ids));
    EXPECT_TRUE(ids.empty());
}

TEST_F(WesterosSurfacePathsTest, RendererCreateParsesSizeAndNativeWindowArgumentsAndForwardsModifierQueries)
{
    char widthArg[] = "--width", widthValue[] = "640";
    char heightArg[] = "--height", heightValue[] = "480";
    char windowArg[] = "--nativeWindow", windowValue[] = "0x1234";
    char badWidthArg[] = "--width", badWidthValue[] = "-5";
    char *argv[] = {widthArg, widthValue, heightArg, heightValue, windowArg, windowValue,
                    badWidthArg, badWidthValue};

    WstRenderer *renderer = WstRendererCreate("mock", 8, argv, nullptr, nullptr);
    ASSERT_NE(nullptr, renderer);
    EXPECT_EQ(640, renderer->outputWidth);
    EXPECT_EQ(480, renderer->outputHeight);
    EXPECT_EQ(reinterpret_cast<void*>(static_cast<uintptr_t>(0x1234)), renderer->nativeWindow);

    uint64_t *modifiers = reinterpret_cast<uint64_t*>(static_cast<uintptr_t>(0x10));
    int count = 7;
    renderer->queryDmabufModifiers = nullptr;
    WstRendererQueryDmabufModifiers(renderer, 0, &modifiers, &count);
    EXPECT_EQ(0, count);

    renderer->queryDmabufModifiers = [](WstRenderer*, int format, uint64_t **mods, int *num)
    {
        *mods = nullptr;
        *num = format + 1;
    };
    WstRendererQueryDmabufModifiers(renderer, 4, &modifiers, &count);
    EXPECT_EQ(5, count);
    EXPECT_EQ(nullptr, modifiers);

    WstRendererDestroy(renderer);
}

TEST_F(WesterosSurfacePathsTest, SettersRejectInvalidArgumentsRunningStateAndVirtualCompositors)
{
    auto rejected = [&](bool result)
    {
        EXPECT_FALSE(result);
        EXPECT_NE('\0', wctx->lastErrorDetail[0]);
        memset(wctx->lastErrorDetail, 0, sizeof(wctx->lastErrorDetail));
    };
    auto rejectAllMutations = [&]()
    {
        rejected(WstCompositorSetDisplayName(wctx, "wayland-test"));
        rejected(WstCompositorSetRendererModule(wctx, "renderer"));
        rejected(WstCompositorSetIsNested(wctx, true));
        rejected(WstCompositorSetIsRepeater(wctx, true));
        rejected(WstCompositorSetVpcBridge(wctx, nullptr));
        rejected(WstCompositorSetNestedDisplayName(wctx, "nested"));
        rejected(WstCompositorSetNestedSize(wctx, 10, 10));
        rejected(WstCompositorSetAllowCursorModification(wctx, true));
        rejected(WstCompositorAddModule(wctx, "missing-module"));
    };

    rejected(WstCompositorSetFrameRate(wctx, 0));
    rejected(WstCompositorSetOutputSize(wctx, 0, 10));
    rejected(WstCompositorSetOutputSize(wctx, 10, 0));
    rejected(WstCompositorSetNestedSize(wctx, 0, 10));
    rejected(WstCompositorSetNestedSize(wctx, 10, 0));
    rejected(WstCompositorSetNestedDisplayName(wctx, ""));
    rejected(WstCompositorSetNestedDisplayName(wctx, std::string(MAX_NESTED_NAME_LEN + 1, 'n').c_str()));
    rejected(WstCompositorSetVpcBridge(wctx, nullptr));
    rejected(WstCompositorSetDefaultCursor(wctx, nullptr, 0, 0, 0, 0));
    rejected(WstCompositorSetOutputNestedListener(wctx, nullptr, nullptr));
    rejected(WstCompositorSetKeyboardNestedListener(wctx, nullptr, nullptr));
    rejected(WstCompositorSetPointerNestedListener(wctx, nullptr, nullptr));
    rejected(WstCompositorAddModule(wctx, "westeros-l1-missing-module.so"));

    ctx->running = true;
    rejectAllMutations();
    rejected(WstCompositorSetNativeWindow(wctx, nullptr));
    rejected(WstCompositorSetIsEmbedded(wctx, true));
    rejected(WstCompositorSetOutputNestedListener(wctx, nullptr, nullptr));
    rejected(WstCompositorSetKeyboardNestedListener(wctx, nullptr, nullptr));
    rejected(WstCompositorSetPointerNestedListener(wctx, nullptr, nullptr));
    ctx->isNested = true;
    rejected(WstCompositorSetDefaultCursor(wctx, nullptr, 0, 0, 0, 0));
    ctx->isRepeater = true;
    rejected(WstCompositorSetDefaultCursor(wctx, nullptr, 0, 0, 0, 0));
    ctx->isRepeater = false;
    ctx->isNested = false;
    ctx->running = false;

    wctx->isVirtual = true;
    rejectAllMutations();
    rejected(WstCompositorSetFrameRate(wctx, 30));
    rejected(WstCompositorSetNativeWindow(wctx, nullptr));
    rejected(WstCompositorSetDefaultCursor(wctx, nullptr, 0, 0, 0, 0));
    EXPECT_TRUE(WstCompositorSetIsEmbedded(wctx, true));
    wctx->isVirtual = false;
}

TEST_F(WesterosSurfacePathsTest, LaunchClientRejectsUnsafeStateAndArgumentsWithoutForking)
{
    auto rejected = [&](const char *cmd)
    {
        EXPECT_FALSE(WstCompositorLaunchClient(wctx, cmd));
        EXPECT_NE('\0', wctx->lastErrorDetail[0]);
        memset(wctx->lastErrorDetail, 0, sizeof(wctx->lastErrorDetail));
    };

    rejected("true");
    ctx->running = true;
    wctx->clientPid = 4321;
    rejected("true");
    wctx->clientPid = 0;
    rejected(nullptr);
    rejected(std::string(1025, 'x').c_str());
    ctx->running = false;
    EXPECT_FALSE(WstCompositorLaunchClient(nullptr, "true"));
}

TEST_F(InputDispatchTest, FocusClientByIdAndNameMovesKeyboardFocusToMatchingSurface)
{
    auto *first = createWindow();
    auto *second = createWindow(30, 40);
    ASSERT_NE(nullptr, first);
    ASSERT_NE(nullptr, second);
    simpleShellSetName(ctx, second->surfaceId, "second-window");
    ASSERT_NE(nullptr, second->name);

    WstCompositorFocusClientById(wctx, first->surfaceId);
    EXPECT_EQ(first, wctx->keyboard->focus);
    WstCompositorFocusClientById(wctx, second->surfaceId + 100000);
    EXPECT_EQ(first, wctx->keyboard->focus);

    WstCompositorFocusClientByName(wctx, "missing-window");
    EXPECT_EQ(first, wctx->keyboard->focus);
    WstCompositorFocusClientByName(wctx, "second-window");
    EXPECT_EQ(second, wctx->keyboard->focus);

    WstCompositorFocusClientById(nullptr, first->surfaceId);
    WstCompositorFocusClientByName(nullptr, "second-window");

    free(const_cast<char*>(second->name));
    second->name = nullptr;
}
