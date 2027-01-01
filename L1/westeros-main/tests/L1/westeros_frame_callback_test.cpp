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
 * Westeros frame callback ownership L1 tests.
 *
 * A wl_surface.frame callback is owned by its wl_callback resource: the
 * resource destructor (wstFrameCallbackDestroy) unlinks the callback from its
 * surface's frameCallbackList and frees it. These tests cover each order in
 * which the callback can go away -- callback destroyed before its surface,
 * surface destroyed before its callbacks, and normal frame completion -- and
 * check every callback is unlinked and destroyed exactly once.
 *
 * The compositor's protocol handlers are static, so this file includes
 * westeros-compositor.cpp directly and is built as its own executable.
 */
#include <gtest/gtest.h>
#include <vector>

#include "westeros-compositor.cpp"

#include "wayland-server-mock-track.h"

namespace {

std::vector<struct wl_resource*> frameCallbackResources( WstSurface *surface )
{
    std::vector<struct wl_resource*> resources;
    WstSurfaceFrameCallback *fcb;
    wl_list_for_each( fcb, &surface->frameCallbackList, link )
    {
        resources.push_back( fcb->resource );
    }
    return resources;
}

} // namespace

class WesterosFrameCallbackL1Test : public ::testing::Test {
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

        // Register the client with the compositor so wstGetCompositorFromClient
        // resolves it without needing real client credentials.
        clientInfo = (WstClientInfo*)calloc(1, sizeof(WstClientInfo));
        ASSERT_NE(nullptr, clientInfo);
        clientInfo->ctx = ctx;
        clientInfo->wctx = wctx;
        wl_list_init(&clientInfo->destroyListener.link);
        ctx->clientInfoMap[client] = clientInfo;

        // The client's wl_compositor object: id 1, as in a real client.
        compositorResource = wl_resource_create(client, &wl_compositor_interface, 3, 1);
        ASSERT_NE(nullptr, compositorResource);
        wl_resource_set_implementation(compositorResource, &compositor_interface, ctx, nullptr);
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

    struct wl_resource* createSurface( uint32_t id )
    {
        size_t before = ctx->surfaceInfoMap.size();
        wstICompositorCreateSurface(client, compositorResource, id);
        if (ctx->surfaceInfoMap.size() != before + 1)
        {
            return nullptr;
        }
        for (auto &entry : ctx->surfaceInfoMap)
        {
            if (entry.first->id == id)
            {
                return entry.first;
            }
        }
        return nullptr;
    }

    WstSurface* surfaceOf( struct wl_resource *surfaceResource )
    {
        return (WstSurface*)wl_resource_get_user_data(surfaceResource);
    }

    bool surfaceAlive( struct wl_resource *surfaceResource )
    {
        return mockResourceIsLive(surfaceResource) &&
               (ctx->surfaceInfoMap.find(surfaceResource) != ctx->surfaceInfoMap.end());
    }

    void requestFrame( struct wl_resource *surfaceResource, uint32_t callbackId )
    {
        wstISurfaceFrame(client, surfaceResource, callbackId);
    }

    WstCompositor *wctx = nullptr;
    WstContext *ctx = nullptr;
    WstRenderer *renderer = nullptr;
    wl_client *client = nullptr;
    WstClientInfo *clientInfo = nullptr;
    struct wl_resource *compositorResource = nullptr;
};

// Callbacks with lower ids than their surface are destroyed first during
// client teardown. Each must unlink itself so the surface, destroyed next,
// never touches a freed callback.
TEST_F(WesterosFrameCallbackL1Test, CallbackFirstDestruction_ClientTeardown)
{
    // Ids 2..4 for callbacks, surface above them: a client reusing freed low ids.
    struct wl_resource *surfaceResource = createSurface(10);
    ASSERT_NE(nullptr, surfaceResource);
    WstSurface *surface = surfaceOf(surfaceResource);

    requestFrame(surfaceResource, 2);
    requestFrame(surfaceResource, 3);
    requestFrame(surfaceResource, 4);
    ASSERT_EQ(3, wl_list_length(&surface->frameCallbackList));

    std::vector<struct wl_resource*> callbacks = frameCallbackResources(surface);
    ASSERT_EQ(3u, callbacks.size());

    // Destroying one callback alone unlinks it and leaves the surface intact.
    wl_resource_destroy(callbacks[0]);
    EXPECT_FALSE(mockResourceIsLive(callbacks[0]));
    EXPECT_EQ(2, wl_list_length(&surface->frameCallbackList));
    EXPECT_TRUE(surfaceAlive(surfaceResource));
    EXPECT_EQ(1, mockResourceDestructorCalls(&wl_callback_interface));

    // Client teardown in id order: callbacks 3 and 4, then surface 10.
    mockClientDestroyResourcesInIdOrder(client);

    EXPECT_EQ(3, mockResourceDestructorCalls(&wl_callback_interface));
    EXPECT_EQ(1, mockResourceDestructorCalls(&wl_surface_interface));
    EXPECT_EQ(0, mockResourceInvalidDestroyCount());
    EXPECT_EQ(0, mockResourceLiveCountForClient(client));
    EXPECT_TRUE(ctx->surfaceInfoMap.empty());
    EXPECT_EQ(0, mockCallbackSendDoneCount());
}

// Callbacks with higher ids than their surface (the usual case) are still
// pending when the surface is destroyed. The surface sends done on each to
// release any client thread throttled on it, then destroys them; each must
// be destroyed once and not again by the rest of the teardown.
TEST_F(WesterosFrameCallbackL1Test, SurfaceFirstDestruction_ClientTeardown)
{
    struct wl_resource *surfaceResource = createSurface(2);
    ASSERT_NE(nullptr, surfaceResource);
    WstSurface *surface = surfaceOf(surfaceResource);

    requestFrame(surfaceResource, 10);
    requestFrame(surfaceResource, 11);
    requestFrame(surfaceResource, 12);
    ASSERT_EQ(3, wl_list_length(&surface->frameCallbackList));

    std::vector<struct wl_resource*> callbacks = frameCallbackResources(surface);
    ASSERT_EQ(3u, callbacks.size());

    // Client teardown in id order: surface 2 first, which drains its callbacks.
    mockClientDestroyResourcesInIdOrder(client);

    for (struct wl_resource *callback : callbacks)
    {
        EXPECT_FALSE(mockResourceIsLive(callback));
    }
    EXPECT_EQ(3, mockResourceDestructorCalls(&wl_callback_interface));
    EXPECT_EQ(1, mockResourceDestructorCalls(&wl_surface_interface));
    EXPECT_EQ(0, mockResourceInvalidDestroyCount());
    EXPECT_EQ(0, mockResourceLiveCountForClient(client));
    EXPECT_TRUE(ctx->surfaceInfoMap.empty());
    EXPECT_EQ(3, mockCallbackSendDoneCount());
}

// Destroying a surface explicitly (wl_surface.destroy) with callbacks pending.
// Each pending callback gets done before it is destroyed.
TEST_F(WesterosFrameCallbackL1Test, SurfaceFirstDestruction_ExplicitSurfaceDestroy)
{
    struct wl_resource *surfaceResource = createSurface(2);
    ASSERT_NE(nullptr, surfaceResource);

    requestFrame(surfaceResource, 3);
    requestFrame(surfaceResource, 4);
    std::vector<struct wl_resource*> callbacks = frameCallbackResources(surfaceOf(surfaceResource));
    ASSERT_EQ(2u, callbacks.size());

    wstISurfaceDestroy(client, surfaceResource);

    EXPECT_FALSE(mockResourceIsLive(surfaceResource));
    for (struct wl_resource *callback : callbacks)
    {
        EXPECT_FALSE(mockResourceIsLive(callback));
    }
    EXPECT_EQ(2, mockResourceDestructorCalls(&wl_callback_interface));
    EXPECT_EQ(0, mockResourceInvalidDestroyCount());
    EXPECT_EQ(2, mockCallbackSendDoneCount());

    // Teardown finds no callbacks left and sends no further done events.
    mockClientDestroyResourcesInIdOrder(client);
    EXPECT_EQ(2, mockResourceDestructorCalls(&wl_callback_interface));
    EXPECT_EQ(0, mockResourceInvalidDestroyCount());
    EXPECT_EQ(2, mockCallbackSendDoneCount());
}

// Normal frame completion: every pending callback gets done once, is
// destroyed once and unlinked, and the surfaces stay usable.
TEST_F(WesterosFrameCallbackL1Test, NormalFrameCompletion)
{
    struct wl_resource *surfaceA = createSurface(2);
    struct wl_resource *surfaceB = createSurface(3);
    ASSERT_NE(nullptr, surfaceA);
    ASSERT_NE(nullptr, surfaceB);

    requestFrame(surfaceA, 10);
    requestFrame(surfaceA, 11);
    requestFrame(surfaceB, 12);
    std::vector<struct wl_resource*> callbacks = frameCallbackResources(surfaceOf(surfaceA));
    std::vector<struct wl_resource*> callbacksB = frameCallbackResources(surfaceOf(surfaceB));
    callbacks.insert(callbacks.end(), callbacksB.begin(), callbacksB.end());
    ASSERT_EQ(3u, callbacks.size());

    wstCompositorSendFrameDone(ctx, 1000);

    EXPECT_EQ(3, mockCallbackSendDoneCount());
    EXPECT_EQ(3, mockResourceDestructorCalls(&wl_callback_interface));
    EXPECT_EQ(0, mockResourceInvalidDestroyCount());
    for (struct wl_resource *callback : callbacks)
    {
        EXPECT_FALSE(mockResourceIsLive(callback));
    }
    EXPECT_TRUE(wl_list_empty(&surfaceOf(surfaceA)->frameCallbackList));
    EXPECT_TRUE(wl_list_empty(&surfaceOf(surfaceB)->frameCallbackList));
    EXPECT_TRUE(surfaceAlive(surfaceA));
    EXPECT_TRUE(surfaceAlive(surfaceB));

    // A second frame with nothing pending sends nothing.
    wstCompositorSendFrameDone(ctx, 1016);
    EXPECT_EQ(3, mockCallbackSendDoneCount());

    // The surfaces keep working: a new frame request completes normally.
    requestFrame(surfaceA, 13);
    wstCompositorSendFrameDone(ctx, 1033);
    EXPECT_EQ(4, mockCallbackSendDoneCount());
    EXPECT_EQ(4, mockResourceDestructorCalls(&wl_callback_interface));

    // Teardown finds no callbacks left to destroy.
    mockClientDestroyResourcesInIdOrder(client);
    EXPECT_EQ(4, mockResourceDestructorCalls(&wl_callback_interface));
    EXPECT_EQ(2, mockResourceDestructorCalls(&wl_surface_interface));
    EXPECT_EQ(0, mockResourceInvalidDestroyCount());
    EXPECT_EQ(0, mockResourceLiveCountForClient(client));
}

// One surface with callbacks on both sides of its id: teardown destroys some
// callbacks before the surface and the surface destroys the rest.
TEST_F(WesterosFrameCallbackL1Test, MixedOrder_ClientTeardown)
{
    struct wl_resource *surfaceResource = createSurface(5);
    ASSERT_NE(nullptr, surfaceResource);
    WstSurface *surface = surfaceOf(surfaceResource);

    requestFrame(surfaceResource, 2);
    requestFrame(surfaceResource, 8);
    requestFrame(surfaceResource, 3);
    requestFrame(surfaceResource, 9);
    ASSERT_EQ(4, wl_list_length(&surface->frameCallbackList));

    mockClientDestroyResourcesInIdOrder(client);

    EXPECT_EQ(4, mockResourceDestructorCalls(&wl_callback_interface));
    EXPECT_EQ(1, mockResourceDestructorCalls(&wl_surface_interface));
    EXPECT_EQ(0, mockResourceInvalidDestroyCount());
    EXPECT_EQ(0, mockResourceLiveCountForClient(client));
    EXPECT_TRUE(ctx->surfaceInfoMap.empty());
}

TEST_F(WesterosFrameCallbackL1Test, VpcSurfaceCannotBeAttachedTwiceToOneSurface)
{
    struct wl_resource *surfaceResource = createSurface(10);
    ASSERT_NE(nullptr, surfaceResource);
    struct wl_resource *vpcResource = wl_resource_create(client, &wl_vpc_interface, 1, 20);
    ASSERT_NE(nullptr, vpcResource);
    wl_resource_set_user_data(vpcResource, ctx);

    wstIVpcGetVpcSurface(client, vpcResource, 21, surfaceResource);

    WstSurface *surface = surfaceOf(surfaceResource);
    ASSERT_NE(nullptr, surface->vpcSurface);
    WstVpcSurface *attachedVpcSurface = surface->vpcSurface;
    const size_t vpcSurfaceCount = ctx->vpcSurfaces.size();
    const int liveResourceCount = mockResourceLiveCountForClient(client);

    wstIVpcGetVpcSurface(client, vpcResource, 22, surfaceResource);

    EXPECT_EQ(attachedVpcSurface, surface->vpcSurface);
    EXPECT_EQ(vpcSurfaceCount, ctx->vpcSurfaces.size());
    EXPECT_EQ(liveResourceCount, mockResourceLiveCountForClient(client));
    EXPECT_EQ(0, mockResourceInvalidDestroyCount());
}

TEST_F(WesterosFrameCallbackL1Test, VpcSurfaceCanBeAttachedToDifferentSurfaces)
{
    struct wl_resource *surfaceA = createSurface(10);
    struct wl_resource *surfaceB = createSurface(11);
    ASSERT_NE(nullptr, surfaceA);
    ASSERT_NE(nullptr, surfaceB);
    struct wl_resource *vpcResource = wl_resource_create(client, &wl_vpc_interface, 1, 20);
    ASSERT_NE(nullptr, vpcResource);
    wl_resource_set_user_data(vpcResource, ctx);

    wstIVpcGetVpcSurface(client, vpcResource, 21, surfaceA);
    wstIVpcGetVpcSurface(client, vpcResource, 22, surfaceB);

    EXPECT_NE(nullptr, surfaceOf(surfaceA)->vpcSurface);
    EXPECT_NE(nullptr, surfaceOf(surfaceB)->vpcSurface);
    EXPECT_NE(surfaceOf(surfaceA)->vpcSurface, surfaceOf(surfaceB)->vpcSurface);
    EXPECT_EQ(2u, ctx->vpcSurfaces.size());
    EXPECT_EQ(0, mockResourceInvalidDestroyCount());
}
