/*
 * Copyright 2026 RDK Management
 * Licensed under the Apache License, Version 2.0.
 * See the repository LICENSE for details.
 */
#include <gtest/gtest.h>
#include <future>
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
