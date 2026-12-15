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
 * With betterInvalidate, a repaint request (surface commit, InvalidateScene)
 * must not call the embedder's invalidate callback while ctx->mutex is held:
 * the embedder's render thread takes ctx->mutex in WstCompositorComposeEmbedded,
 * so a callback that takes an embedder lock could deadlock the compositor.
 * The request wakes the wayland loop instead, which calls the callback with
 * ctx->mutex released.
 *
 * The compositor's handlers are static, so this file includes
 * westeros-compositor.cpp directly and is built as its own executable.
 */
#include <gtest/gtest.h>
#include <poll.h>
#include <thread>

#include "westeros-compositor.cpp"

#include "wayland-server-mock-track.h"

namespace {

struct InvalidateState
{
    WstContext *ctx= nullptr;
    int calls= 0;
    int callsWithLockHeld= 0;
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
    if ( mutexHeldByAnotherThread( &state->ctx->mutex ) )
    {
        ++state->callsWithLockHeld;
    }
}

bool fdReadable( int fd )
{
    struct pollfd pfd= { fd, POLLIN, 0 };
    return poll( &pfd, 1, 0 ) == 1 && (pfd.revents & POLLIN);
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

        // State the compositor thread sets up when betterInvalidate is on.
        state.ctx = ctx;
        ASSERT_TRUE(WstCompositorSetInvalidateCallback(wctx, invalidateCallback, &state));
        ctx->betterInvalidate = true;
        ctx->needRepaint = false;
        ctx->invalidateFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        ASSERT_GE(ctx->invalidateFd, 0);
    }

    void TearDown() override
    {
        if (ctx && ctx->invalidateFd >= 0)
        {
            close(ctx->invalidateFd);
            ctx->invalidateFd = -1;
        }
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

    // What the wayland loop does when the invalidate eventfd is readable.
    void runInvalidateSource()
    {
        ASSERT_EQ(0, wstCompositorInvalidate(ctx->invalidateFd, WL_EVENT_READABLE, ctx));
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

// WstCompositorInvalidateScene holds ctx->mutex while scheduling a repaint:
// the callback must run later, from the wayland loop, without the lock.
TEST_F(WesterosInvalidateL1Test, InvalidateSceneDefersCallbackUntilLockReleased)
{
    WstCompositorInvalidateScene(wctx);

    EXPECT_EQ(0, state.calls);
    EXPECT_TRUE(ctx->needRepaint);
    EXPECT_TRUE(fdReadable(ctx->invalidateFd));

    runInvalidateSource();

    EXPECT_EQ(1, state.calls);
    EXPECT_EQ(0, state.callsWithLockHeld);
    EXPECT_FALSE(fdReadable(ctx->invalidateFd));
}

// A surface commit, the most frequent repaint request, behaves the same way.
TEST_F(WesterosInvalidateL1Test, SurfaceCommitDefersCallbackUntilLockReleased)
{
    struct wl_resource *surfaceResource = createSurface(2);
    ASSERT_NE(nullptr, surfaceResource);

    wstISurfaceCommit(client, surfaceResource);

    EXPECT_EQ(0, state.calls);
    EXPECT_TRUE(fdReadable(ctx->invalidateFd));

    runInvalidateSource();

    EXPECT_EQ(1, state.calls);
    EXPECT_EQ(0, state.callsWithLockHeld);
}

// Several requests before the loop runs result in a single callback.
TEST_F(WesterosInvalidateL1Test, RepeatedRequestsCoalesce)
{
    WstCompositorInvalidateScene(wctx);
    WstCompositorInvalidateScene(wctx);
    WstCompositorInvalidateScene(wctx);

    runInvalidateSource();

    EXPECT_EQ(1, state.calls);
    EXPECT_EQ(0, state.callsWithLockHeld);
    EXPECT_FALSE(fdReadable(ctx->invalidateFd));
}

// A request from another thread (as the embedder may do) while the wayland
// loop is idle is picked up by the loop.
TEST_F(WesterosInvalidateL1Test, RequestFromAnotherThread)
{
    std::thread embedder([&]() { WstCompositorInvalidateScene(wctx); });
    embedder.join();

    EXPECT_EQ(0, state.calls);
    EXPECT_TRUE(fdReadable(ctx->invalidateFd));

    runInvalidateSource();

    EXPECT_EQ(1, state.calls);
    EXPECT_EQ(0, state.callsWithLockHeld);
}

// Without betterInvalidate the display timer calls the callback after
// composing, as before; scheduling a repaint does not call it.
TEST_F(WesterosInvalidateL1Test, TimerPathUnchangedWithoutBetterInvalidate)
{
    ctx->betterInvalidate = false;

    WstCompositorInvalidateScene(wctx);

    EXPECT_EQ(0, state.calls);
    EXPECT_TRUE(ctx->needRepaint);
    EXPECT_FALSE(fdReadable(ctx->invalidateFd));
}
