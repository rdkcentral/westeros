/**
* If not stated otherwise in this file or this component's LICENSE
* file the following copyright and licenses apply:
*
* Copyright 2025 RDK Management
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
 * Westeros vpc surface lifecycle and input event queue L1 tests.
 *
 * vpc surfaces: a wl_vpc_surface is owned by its resource and linked both to
 * its wl_surface and to the context's vpc surface list. These tests cover each
 * order in which the vpc surface and its surface can go away (client request,
 * surface destroyed first, client teardown in either id order) and check the
 * vpc surface is unlinked from both and destroyed exactly once.
 *
 * Event queue: input events are queued in a fixed array of WST_EVENT_QUEUE_SIZE
 * entries until the next frame drains it.
 *
 * The compositor's handlers are static, so this file includes
 * westeros-compositor.cpp directly and is built as its own executable.
 */
#include <gtest/gtest.h>
#include <vector>

#include "westeros-compositor.cpp"

#include "wayland-server-mock-track.h"

namespace {

struct wl_resource* createVpcManager( struct wl_client *client, uint32_t id )
{
    struct wl_resource *resource = wl_resource_create(client, &wl_vpc_interface, 1, id);
    if ( resource )
    {
        wl_resource_set_implementation(resource, &vpc_interface_impl, nullptr, nullptr);
    }
    return resource;
}

} // namespace

class WesterosVpcL1Test : public ::testing::Test {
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

        // Register the client so wstGetCompositorFromClient resolves it without
        // real client credentials.
        clientInfo = (WstClientInfo*)calloc(1, sizeof(WstClientInfo));
        ASSERT_NE(nullptr, clientInfo);
        clientInfo->ctx = ctx;
        clientInfo->wctx = wctx;
        wl_list_init(&clientInfo->destroyListener.link);
        ctx->clientInfoMap[client] = clientInfo;

        compositorResource = wl_resource_create(client, &wl_compositor_interface, 3, 1);
        ASSERT_NE(nullptr, compositorResource);
        wl_resource_set_implementation(compositorResource, &compositor_interface, ctx, nullptr);

        vpcResource = createVpcManager(client, 2);
        ASSERT_NE(nullptr, vpcResource);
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

    // wl_vpc.get_vpc_surface as the client sends it
    WstVpcSurface* getVpcSurface( struct wl_resource *surfaceResource, uint32_t id )
    {
        vpc_interface_impl.get_vpc_surface(client, vpcResource, id, surfaceResource);
        return surfaceOf(surfaceResource)->vpcSurface;
    }

    WstCompositor *wctx = nullptr;
    WstContext *ctx = nullptr;
    WstRenderer *renderer = nullptr;
    wl_client *client = nullptr;
    WstClientInfo *clientInfo = nullptr;
    struct wl_resource *compositorResource = nullptr;
    struct wl_resource *vpcResource = nullptr;
};

TEST_F(WesterosVpcL1Test, GetVpcSurface_LinksTheSurfaceAndTheContext)
{
    struct wl_resource *surfaceResource = createSurface(10);
    ASSERT_NE(nullptr, surfaceResource);
    WstSurface *surface = surfaceOf(surfaceResource);
    ctx->needRepaint = false;

    WstVpcSurface *vpcSurface = getVpcSurface(surfaceResource, 11);

    ASSERT_NE(nullptr, vpcSurface);
    EXPECT_EQ(surface, vpcSurface->surface);
    EXPECT_EQ(surface->compositor, vpcSurface->compositor);
    ASSERT_NE(nullptr, vpcSurface->resource);
    EXPECT_TRUE(mockResourceIsLive(vpcSurface->resource));
    EXPECT_EQ(11u, vpcSurface->resource->id);
    ASSERT_EQ(1u, ctx->vpcSurfaces.size());
    EXPECT_EQ(vpcSurface, ctx->vpcSurfaces[0]);
    EXPECT_TRUE(ctx->needRepaint);
}

TEST_F(WesterosVpcL1Test, GetVpcSurface_StartsOnTheHardwarePathWithAnIdentityTransform)
{
    struct wl_resource *surfaceResource = createSurface(10);
    ASSERT_NE(nullptr, surfaceResource);
    WstSurface *surface = surfaceOf(surfaceResource);

    WstVpcSurface *vpcSurface = getVpcSurface(surfaceResource, 11);

    ASSERT_NE(nullptr, vpcSurface);
    EXPECT_TRUE(vpcSurface->useHWPath);
    EXPECT_TRUE(vpcSurface->useHWPathNext);
    EXPECT_FALSE(vpcSurface->videoPathSet);
    EXPECT_FALSE(vpcSurface->pathTransitionPending);
    EXPECT_FALSE(vpcSurface->sizeOverride);
    EXPECT_EQ(1, vpcSurface->xScaleNum);
    EXPECT_EQ(1, vpcSurface->xScaleDenom);
    EXPECT_EQ(1, vpcSurface->yScaleNum);
    EXPECT_EQ(1, vpcSurface->yScaleDenom);
    EXPECT_EQ(wctx->outputWidth, vpcSurface->outputWidth);
    EXPECT_EQ(wctx->outputHeight, vpcSurface->outputHeight);
    EXPECT_EQ(0, vpcSurface->hwX);
    EXPECT_EQ(0, vpcSurface->hwY);
    EXPECT_EQ(wctx->outputWidth, vpcSurface->hwWidth);
    EXPECT_EQ(wctx->outputHeight, vpcSurface->hwHeight);
    EXPECT_EQ(DEFAULT_OUTPUT_WIDTH, surface->width);
    EXPECT_EQ(DEFAULT_OUTPUT_HEIGHT, surface->height);

    // The hardware path shows the video elsewhere, so the graphics surface is hidden.
    bool visible = true;
    ASSERT_TRUE(WstRendererSurfaceGetVisible(renderer, surface->surface, &visible));
    EXPECT_FALSE(visible);
}

TEST_F(WesterosVpcL1Test, VpcSurfaceDestroyedByClient_UnlinksFromSurfaceAndContext)
{
    struct wl_resource *surfaceResource = createSurface(10);
    ASSERT_NE(nullptr, surfaceResource);
    WstSurface *surface = surfaceOf(surfaceResource);
    WstVpcSurface *vpcSurface = getVpcSurface(surfaceResource, 11);
    ASSERT_NE(nullptr, vpcSurface);
    struct wl_resource *vpcSurfaceResource = vpcSurface->resource;

    wl_resource_destroy(vpcSurfaceResource);

    EXPECT_FALSE(mockResourceIsLive(vpcSurfaceResource));
    EXPECT_EQ(nullptr, surface->vpcSurface);
    EXPECT_TRUE(ctx->vpcSurfaces.empty());
    EXPECT_EQ(1, mockResourceDestructorCalls(&wl_vpc_surface_interface));
    EXPECT_EQ(0, mockResourceInvalidDestroyCount());
    EXPECT_TRUE(mockResourceIsLive(surfaceResource));
}

TEST_F(WesterosVpcL1Test, SurfaceDestroyedFirst_DestroysTheVpcSurfaceOnce)
{
    struct wl_resource *surfaceResource = createSurface(10);
    ASSERT_NE(nullptr, surfaceResource);
    WstVpcSurface *vpcSurface = getVpcSurface(surfaceResource, 11);
    ASSERT_NE(nullptr, vpcSurface);
    struct wl_resource *vpcSurfaceResource = vpcSurface->resource;

    wstISurfaceDestroy(client, surfaceResource);

    EXPECT_FALSE(mockResourceIsLive(surfaceResource));
    EXPECT_FALSE(mockResourceIsLive(vpcSurfaceResource));
    EXPECT_TRUE(ctx->vpcSurfaces.empty());
    EXPECT_EQ(1, mockResourceDestructorCalls(&wl_vpc_surface_interface));
    EXPECT_EQ(0, mockResourceInvalidDestroyCount());

    // Client teardown finds nothing left to destroy.
    mockClientDestroyResourcesInIdOrder(client);
    EXPECT_EQ(1, mockResourceDestructorCalls(&wl_vpc_surface_interface));
    EXPECT_EQ(0, mockResourceInvalidDestroyCount());
}

// A vpc surface with a lower id than its surface is destroyed first by
// client teardown and must unlink itself so the surface never uses it again.
TEST_F(WesterosVpcL1Test, ClientTeardown_VpcSurfaceDestroyedBeforeItsSurface)
{
    struct wl_resource *surfaceResource = createSurface(20);
    ASSERT_NE(nullptr, surfaceResource);
    ASSERT_NE(nullptr, getVpcSurface(surfaceResource, 5));

    mockClientDestroyResourcesInIdOrder(client);

    EXPECT_EQ(1, mockResourceDestructorCalls(&wl_vpc_surface_interface));
    EXPECT_EQ(1, mockResourceDestructorCalls(&wl_surface_interface));
    EXPECT_EQ(0, mockResourceInvalidDestroyCount());
    EXPECT_EQ(0, mockResourceLiveCountForClient(client));
    EXPECT_TRUE(ctx->vpcSurfaces.empty());
    EXPECT_TRUE(ctx->surfaceInfoMap.empty());
}

// A vpc surface with a higher id than its surface (the usual case) is
// destroyed by the surface; teardown must not destroy it a second time.
TEST_F(WesterosVpcL1Test, ClientTeardown_SurfaceDestroyedBeforeItsVpcSurface)
{
    struct wl_resource *surfaceResource = createSurface(20);
    ASSERT_NE(nullptr, surfaceResource);
    ASSERT_NE(nullptr, getVpcSurface(surfaceResource, 30));

    mockClientDestroyResourcesInIdOrder(client);

    EXPECT_EQ(1, mockResourceDestructorCalls(&wl_vpc_surface_interface));
    EXPECT_EQ(1, mockResourceDestructorCalls(&wl_surface_interface));
    EXPECT_EQ(0, mockResourceInvalidDestroyCount());
    EXPECT_EQ(0, mockResourceLiveCountForClient(client));
    EXPECT_TRUE(ctx->vpcSurfaces.empty());
    EXPECT_TRUE(ctx->surfaceInfoMap.empty());
}

TEST_F(WesterosVpcL1Test, SeveralSurfaces_EachKeepItsOwnVpcSurface)
{
    struct wl_resource *surfaceA = createSurface(10);
    struct wl_resource *surfaceB = createSurface(11);
    ASSERT_NE(nullptr, surfaceA);
    ASSERT_NE(nullptr, surfaceB);
    WstVpcSurface *vpcA = getVpcSurface(surfaceA, 20);
    WstVpcSurface *vpcB = getVpcSurface(surfaceB, 21);
    ASSERT_NE(nullptr, vpcA);
    ASSERT_NE(nullptr, vpcB);
    ASSERT_NE(vpcA, vpcB);
    ASSERT_EQ(2u, ctx->vpcSurfaces.size());

    wl_resource_destroy(vpcA->resource);

    ASSERT_EQ(1u, ctx->vpcSurfaces.size());
    EXPECT_EQ(vpcB, ctx->vpcSurfaces[0]);
    EXPECT_EQ(nullptr, surfaceOf(surfaceA)->vpcSurface);
    EXPECT_EQ(vpcB, surfaceOf(surfaceB)->vpcSurface);
    EXPECT_EQ(1, mockResourceDestructorCalls(&wl_vpc_surface_interface));
}

TEST_F(WesterosVpcL1Test, SetGeometry_ResizesTheSurfaceAndMarksTheSizeOverridden)
{
    struct wl_resource *surfaceResource = createSurface(10);
    ASSERT_NE(nullptr, surfaceResource);
    WstSurface *surface = surfaceOf(surfaceResource);
    WstVpcSurface *vpcSurface = getVpcSurface(surfaceResource, 11);
    ASSERT_NE(nullptr, vpcSurface);

    vpc_surface_interface.set_geometry(client, vpcSurface->resource, 10, 20, 640, 360);

    EXPECT_TRUE(vpcSurface->sizeOverride);
    EXPECT_EQ(10, vpcSurface->hwX);
    EXPECT_EQ(20, vpcSurface->hwY);
    EXPECT_EQ(640, vpcSurface->hwWidth);
    EXPECT_EQ(360, vpcSurface->hwHeight);
    EXPECT_EQ(10, surface->x);
    EXPECT_EQ(20, surface->y);
    EXPECT_EQ(640, surface->width);
    EXPECT_EQ(360, surface->height);
    int x = -1, y = -1, width = -1, height = -1;
    WstRendererSurfaceGetGeometry(renderer, surface->surface, &x, &y, &width, &height);
    EXPECT_EQ(10, x);
    EXPECT_EQ(20, y);
    EXPECT_EQ(640, width);
    EXPECT_EQ(360, height);
}

TEST_F(WesterosVpcL1Test, SetGeometryWithCrop_ResizesTheSurfaceAndMarksTheSizeOverridden)
{
    struct wl_resource *surfaceResource = createSurface(10);
    ASSERT_NE(nullptr, surfaceResource);
    WstSurface *surface = surfaceOf(surfaceResource);
    WstVpcSurface *vpcSurface = getVpcSurface(surfaceResource, 11);
    ASSERT_NE(nullptr, vpcSurface);

    vpc_surface_interface.set_geometry_with_crop(client, vpcSurface->resource, 0, 0, 1280, 720,
                                                 0, 0, WL_VPC_SURFACE_CROP_DENOM, WL_VPC_SURFACE_CROP_DENOM);

    EXPECT_TRUE(vpcSurface->sizeOverride);
    EXPECT_EQ(1280, vpcSurface->hwWidth);
    EXPECT_EQ(720, vpcSurface->hwHeight);
    EXPECT_EQ(1280, surface->width);
    EXPECT_EQ(720, surface->height);
}

TEST_F(WesterosVpcL1Test, SetGeometry_AfterTheSurfaceIsGone_OnlyRecordsTheRectangle)
{
    struct wl_resource *surfaceResource = createSurface(10);
    ASSERT_NE(nullptr, surfaceResource);
    WstVpcSurface *vpcSurface = getVpcSurface(surfaceResource, 11);
    ASSERT_NE(nullptr, vpcSurface);
    vpcSurface->surface = nullptr;

    vpc_surface_interface.set_geometry(client, vpcSurface->resource, 1, 2, 3, 4);

    EXPECT_TRUE(vpcSurface->sizeOverride);
    EXPECT_EQ(3, vpcSurface->hwWidth);
    EXPECT_EQ(4, vpcSurface->hwHeight);

    // Restore the link so teardown unlinks the vpc surface from its surface.
    vpcSurface->surface = surfaceOf(surfaceResource);
}

//==============================================================================
// Input event queue
//==============================================================================

class WesterosEventQueueL1Test : public ::testing::Test {
protected:
    void SetUp() override
    {
        wctx = WstCompositorCreate();
        ASSERT_NE(nullptr, wctx);
        ctx = wctx->ctx;
        ASSERT_NE(nullptr, ctx);
        // Input events are only queued once the compositor has a seat.
        ctx->seat = &seat;
    }

    void TearDown() override
    {
        if (ctx)
        {
            ctx->seat = nullptr;
        }
        if (wctx)
        {
            WstCompositorDestroy(wctx);
        }
    }

    void queueKeys( int count )
    {
        for (int i = 0; i < count; ++i)
        {
            WstCompositorKeyEvent(wctx, 100 + i, i % 2, 0);
        }
    }

    WstCompositor *wctx = nullptr;
    WstContext *ctx = nullptr;
    WstSeat seat = WstSeat();
};

TEST_F(WesterosEventQueueL1Test, Events_AreQueuedInArrivalOrder)
{
    WstCompositorKeyEvent(wctx, 30, 1, 4);
    WstCompositorPointerEnter(wctx);
    WstCompositorPointerMoveEvent(wctx, 11, 22);
    WstCompositorPointerButtonEvent(wctx, 272, 1);
    WstCompositorPointerLeave(wctx);

    ASSERT_EQ(5, wctx->eventIndex);
    EXPECT_EQ(WstEventType_key, wctx->eventQueue[0].type);
    EXPECT_EQ(30u, wctx->eventQueue[0].v1);
    EXPECT_EQ(1u, wctx->eventQueue[0].v2);
    EXPECT_EQ(4u, wctx->eventQueue[0].v3);
    EXPECT_EQ(WstEventType_pointerEnter, wctx->eventQueue[1].type);
    EXPECT_EQ(WstEventType_pointerMove, wctx->eventQueue[2].type);
    EXPECT_EQ(11u, wctx->eventQueue[2].v1);
    EXPECT_EQ(22u, wctx->eventQueue[2].v2);
    EXPECT_EQ(WstEventType_pointerButton, wctx->eventQueue[3].type);
    EXPECT_EQ(272u, wctx->eventQueue[3].v1);
    EXPECT_EQ(WstEventType_pointerLeave, wctx->eventQueue[4].type);
}

TEST_F(WesterosEventQueueL1Test, Queue_HoldsOneFewerEventThanItsSize)
{
    queueKeys(WST_EVENT_QUEUE_SIZE - 1);

    ASSERT_EQ(WST_EVENT_QUEUE_SIZE - 1, wctx->eventIndex);
    EXPECT_EQ(100u, wctx->eventQueue[0].v1);
    EXPECT_EQ(100u + (WST_EVENT_QUEUE_SIZE - 2), wctx->eventQueue[WST_EVENT_QUEUE_SIZE - 2].v1);
}

TEST_F(WesterosEventQueueL1Test, ProcessingEvents_DrainsTheQueueForTheNextBatch)
{
    queueKeys(WST_EVENT_QUEUE_SIZE - 1);
    ASSERT_EQ(WST_EVENT_QUEUE_SIZE - 1, wctx->eventIndex);

    wstCompositorProcessEvents(wctx);
    EXPECT_EQ(0, wctx->eventIndex);

    queueKeys(WST_EVENT_QUEUE_SIZE - 1);
    EXPECT_EQ(WST_EVENT_QUEUE_SIZE - 1, wctx->eventIndex);
    EXPECT_EQ(100u, wctx->eventQueue[0].v1);
}

TEST_F(WesterosEventQueueL1Test, ProcessingAnEmptyQueue_ChangesNothing)
{
    wstCompositorProcessEvents(wctx);

    EXPECT_EQ(0, wctx->eventIndex);
}

TEST_F(WesterosEventQueueL1Test, Events_AreDroppedWithoutASeat)
{
    ctx->seat = nullptr;

    queueKeys(3);
    WstCompositorPointerMoveEvent(wctx, 1, 2);

    EXPECT_EQ(0, wctx->eventIndex);
}

TEST_F(WesterosEventQueueL1Test, Events_AreDroppedForANestedCompositor)
{
    ctx->isNested = true;

    queueKeys(3);
    WstCompositorPointerMoveEvent(wctx, 1, 2);

    EXPECT_EQ(0, wctx->eventIndex);
    ctx->isNested = false;
}

#ifndef NDEBUG
// The queue has no overflow handling: the event that fills the last slot trips
// an assert. Builds without asserts would write past the array instead.
using WesterosEventQueueDeathTest = WesterosEventQueueL1Test;

TEST_F(WesterosEventQueueDeathTest, FillingTheQueue_TripsTheOverflowAssert)
{
    EXPECT_DEATH_IF_SUPPORTED(queueKeys(WST_EVENT_QUEUE_SIZE), "WST_EVENT_QUEUE_SIZE");
}
#endif
