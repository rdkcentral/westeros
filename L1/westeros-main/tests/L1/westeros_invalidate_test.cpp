/**
* If not stated otherwise in this file or this component's LICENSE
* file the following copyright and licenses apply:
*
* Copyright 2026 RDK Management
*
* Licensed under the Apache License, Version 2.0 (the "License");
* you may not use this file except in compliance with the License.
* You may obtain a copy of the License at
*
* http://www.apache.org/licenses/LICENSE-2.0
*
* Unless required by applicable law or agreed to in writing, software
* distributed under the License is distributed on an "AS IS" BASIS,
* WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
* See the License for the specific language governing permissions and
* limitations under the License.
**/
/*
 * Westeros invalidate callback L1 tests.
 *
 * The embedder's invalidate callback must never be called while ctx->mutex is
 * held: the embedder's render thread takes ctx->mutex in
 * WstCompositorComposeEmbedded, so a callback that takes an embedder lock
 * could deadlock the compositor.
 *
 * With betterInvalidate, a surface commit calls the callback itself, as soon
 * as it releases ctx->mutex. Other repaint requests are delivered by the
 * display timer.
 *
 * The compositor's handlers are static, so this file includes
 * westeros-compositor.cpp directly and is built as its own executable.
 */
#include <gtest/gtest.h>
#include <thread>

#include "westeros-compositor.cpp"

#include "wayland-server-mock-track.h"

namespace {

struct InvalidateState
{
    WstContext *ctx= nullptr;
    int calls= 0;
    int callsWithLockHeld= 0;
    std::thread::id lastThread;
};

// ctx->mutex is recursive, so check from another thread whether it is held.
bool mutexHeldByAnotherThread( pthread_mutex_t *mutex )
{
    bool held= false;
    std::thread probe([&]() {
        if ( pthread_mutex_trylock( mutex ) == 0 )
        {
            pthread_mutex_unlock( mutex );
        }
        else
        {
            held= true;
        }
    });
    probe.join();
    return held;
}

void invalidateCallback( WstCompositor *wctx, void *userData )
{
    (void)wctx;
    InvalidateState *state= (InvalidateState*)userData;
    ++state->calls;
    state->lastThread= std::this_thread::get_id();
    if ( mutexHeldByAnotherThread( &state->ctx->mutex ) )
    {
        ++state->callsWithLockHeld;
    }
}

} // namespace

class WesterosInvalidateL1Test : public ::testing::Test {
protected:
    void SetUp() override
    {
        mockResourceTrackingReset();

        wctx = WstCompositorCreate();
        ASSERT_NE(nullptr, wctx);
        ctx = wctx->ctx;
        ASSERT_NE(nullptr, ctx);

        renderer = WstRendererCreate("mock", 0, nullptr, nullptr, nullptr);
        ASSERT_NE(nullptr, renderer);
        ctx->renderer = renderer;

        client = new wl_client{};
        clientInfo = (WstClientInfo*)calloc(1, sizeof(WstClientInfo));
        ASSERT_NE(nullptr, clientInfo);
        clientInfo->ctx = ctx;
        clientInfo->wctx = wctx;
        wl_list_init(&clientInfo->destroyListener.link);
        ctx->clientInfoMap[client] = clientInfo;

        compositorResource = wl_resource_create(client, &wl_compositor_interface, 3, 1);
        ASSERT_NE(nullptr, compositorResource);
        wl_resource_set_implementation(compositorResource, &compositor_interface, ctx, nullptr);

        state.ctx = ctx;
        ASSERT_TRUE(WstCompositorSetInvalidateCallback(wctx, invalidateCallback, &state));
        ctx->betterInvalidate = true;
        ctx->needRepaint = false;
        ctx->invalidatePending = false;
    }

    void TearDown() override
    {
        if (client)
        {
            mockClientDestroyResourcesInIdOrder(client);
        }
        if (ctx)
        {
            ctx->clientInfoMap.erase(client);
            ctx->renderer = nullptr;
        }
        free(clientInfo);
        delete client;
        if (renderer)
        {
            WstRendererDestroy(renderer);
        }
        if (wctx)
        {
            WstCompositorDestroy(wctx);
        }
    }

    // One tick of the display timer, as the wayland loop runs it.
    void runDisplayTimer()
    {
        ASSERT_EQ(0, wstCompositorDisplayTimeOut(ctx));
    }

    struct wl_resource* createSurface( uint32_t id )
    {
        wstICompositorCreateSurface(client, compositorResource, id);
        for (auto &entry : ctx->surfaceInfoMap)
        {
            if (entry.first->id == id)
            {
                return entry.first;
            }
        }
        return nullptr;
    }

    WstCompositor *wctx = nullptr;
    WstContext *ctx = nullptr;
    WstRenderer *renderer = nullptr;
    wl_client *client = nullptr;
    WstClientInfo *clientInfo = nullptr;
    struct wl_resource *compositorResource = nullptr;
    InvalidateState state;
};

// A surface commit calls the callback before returning, without the lock, so
// the embedder can start composing at once.
TEST_F(WesterosInvalidateL1Test, SurfaceCommitCallsCallbackWithoutLock)
{
    struct wl_resource *surfaceResource = createSurface(2);
    ASSERT_NE(nullptr, surfaceResource);

    wstISurfaceCommit(client, surfaceResource);

    EXPECT_EQ(1, state.calls);
    EXPECT_EQ(0, state.callsWithLockHeld);
    EXPECT_TRUE(ctx->needRepaint);
    EXPECT_FALSE(ctx->invalidatePending);
}

// The display timer does not repeat a callback a commit already made.
TEST_F(WesterosInvalidateL1Test, DisplayTimerDoesNotRepeatCommitCallback)
{
    struct wl_resource *surfaceResource = createSurface(2);
    ASSERT_NE(nullptr, surfaceResource);

    wstISurfaceCommit(client, surfaceResource);
    runDisplayTimer();

    EXPECT_EQ(1, state.calls);
    EXPECT_FALSE(ctx->needRepaint);
}

// WstCompositorInvalidateScene holds ctx->mutex while scheduling a repaint:
// the display timer calls the callback, without the lock.
TEST_F(WesterosInvalidateL1Test, InvalidateSceneDeliveredByDisplayTimer)
{
    WstCompositorInvalidateScene(wctx);

    EXPECT_EQ(0, state.calls);
    EXPECT_TRUE(ctx->invalidatePending);

    runDisplayTimer();

    EXPECT_EQ(1, state.calls);
    EXPECT_EQ(0, state.callsWithLockHeld);
    EXPECT_FALSE(ctx->invalidatePending);
}

// Several requests before the display timer runs result in a single callback.
TEST_F(WesterosInvalidateL1Test, RepeatedRequestsCoalesce)
{
    WstCompositorInvalidateScene(wctx);
    WstCompositorInvalidateScene(wctx);
    WstCompositorInvalidateScene(wctx);

    runDisplayTimer();
    runDisplayTimer();

    EXPECT_EQ(1, state.calls);
    EXPECT_EQ(0, state.callsWithLockHeld);
}

// A commit delivers a request still pending from elsewhere, once.
TEST_F(WesterosInvalidateL1Test, CommitDeliversPendingRequest)
{
    struct wl_resource *surfaceResource = createSurface(2);
    ASSERT_NE(nullptr, surfaceResource);

    WstCompositorInvalidateScene(wctx);
    wstISurfaceCommit(client, surfaceResource);
    runDisplayTimer();

    EXPECT_EQ(1, state.calls);
    EXPECT_EQ(0, state.callsWithLockHeld);
}

// A request from the embedder's thread does not call the callback on that
// thread; the wayland thread does.
TEST_F(WesterosInvalidateL1Test, RequestFromAnotherThread)
{
    std::thread embedder([&]() { WstCompositorInvalidateScene(wctx); });
    embedder.join();

    EXPECT_EQ(0, state.calls);

    runDisplayTimer();

    EXPECT_EQ(1, state.calls);
    EXPECT_EQ(0, state.callsWithLockHeld);
    EXPECT_EQ(std::this_thread::get_id(), state.lastThread);
}

// Without betterInvalidate a commit does not call the callback; the display
// timer calls it after composing, as before.
TEST_F(WesterosInvalidateL1Test, TimerPathUnchangedWithoutBetterInvalidate)
{
    ctx->betterInvalidate = false;
    struct wl_resource *surfaceResource = createSurface(2);
    ASSERT_NE(nullptr, surfaceResource);

    wstISurfaceCommit(client, surfaceResource);
    WstCompositorInvalidateScene(wctx);

    EXPECT_EQ(0, state.calls);
    EXPECT_TRUE(ctx->needRepaint);
    EXPECT_FALSE(ctx->invalidatePending);

    runDisplayTimer();

    EXPECT_EQ(1, state.calls);
    EXPECT_EQ(0, state.callsWithLockHeld);
}
