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
};

void recordCommit(WstRenderer *renderer, WstRenderSurface *, wl_resource *buffer)
{
    static_cast<RenderObservation*>(renderer->renderer)->commits.push_back(buffer);
}

void recordUpdate(WstRenderer *renderer)
{
    ++static_cast<RenderObservation*>(renderer->renderer)->updates;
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
