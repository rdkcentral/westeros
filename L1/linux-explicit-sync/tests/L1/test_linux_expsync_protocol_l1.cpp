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
 * L1 tests for the linux-explicit-sync request handlers and buffer_release
 * lifecycle.
 *
 * Requests go through the implementation tables a client reaches. The mocks
 * record protocol errors, buffer_release events and every descriptor closed,
 * so each test states which errors were posted, whether a descriptor was
 * closed exactly once, and that nothing is freed twice or used after free (the
 * fixes for the surface-destroyed-before-release use-after-free in 2.1.3).
 */
#include <gtest/gtest.h>
#include <stdint.h>
#include <stdlib.h>

#include "westeros-linux-expsync.h"
#include "westeros-context-mock.h"

extern "C" {
#include "wayland-stubs.h"
#include "linux-explicit-synchronization-unstable-v1-server-protocol.h"
#include "sync-file-stubs.h"
}
#include "expsync-mock-control.h"

extern void wstExplicitSyncBind(struct wl_client *client, void *data, uint32_t version, uint32_t id);
extern const struct zwp_linux_explicit_synchronization_v1_interface linux_explicit_synchronization_implementation;
extern const struct zwp_linux_surface_synchronization_v1_interface linux_surface_synchronization_implementation;

namespace {

const int kErrInvalidFence = ZWP_LINUX_SURFACE_SYNCHRONIZATION_V1_ERROR_INVALID_FENCE;
const int kErrDuplicateFence = ZWP_LINUX_SURFACE_SYNCHRONIZATION_V1_ERROR_DUPLICATE_FENCE;
const int kErrDuplicateRelease = ZWP_LINUX_SURFACE_SYNCHRONIZATION_V1_ERROR_DUPLICATE_RELEASE;
const int kErrNoSurface = ZWP_LINUX_SURFACE_SYNCHRONIZATION_V1_ERROR_NO_SURFACE;

const uint32_t kManagerId = 60;
const uint32_t kSyncId = 61;
const uint32_t kReleaseId = 70;
const uint32_t kSurfaceId = 50;

} // namespace

class ExpSyncProtocolTest : public ::testing::Test
{
protected:
   void SetUp() override
   {
      mock_reset_protocol_error();
      mock_reset_no_memory();
      mock_fail_resource_create(0);
      mock_close_reset();
      mock_expsync_events_reset();
      mock_set_ioctl_failure(0);
      mock_set_num_fences(1);

      ctx = mock_create_context();
      ASSERT_NE(nullptr, ctx);
      client = (struct wl_client*)calloc(1, sizeof(struct wl_client));
      ASSERT_NE(nullptr, client);
      surface = mock_create_surface(ctx);
      ASSERT_NE(nullptr, surface);

      // Stand-in for the client's wl_surface resource, owned by the surface.
      surfaceResource = wl_resource_create(client, NULL, 1, kSurfaceId);
      ASSERT_NE(nullptr, surfaceResource);
      wl_resource_set_user_data(surfaceResource, surface);
      surface->resource = surfaceResource;
   }

   void TearDown() override
   {
      if (surface)
      {
         if (surface->syncRes)
         {
            wl_resource_destroy(surface->syncRes);
         }
         destroyReleaseOf(&surface->createdBufferSync);
         destroyReleaseOf(&surface->attachedBufferSync);
         destroyReleaseOf(&surface->detachedBufferSync);
      }
      if (surfaceResource)
      {
         wl_resource_destroy(surfaceResource);
      }
      if (managerResource)
      {
         wl_resource_destroy(managerResource);
      }
      if (surface)
      {
         mock_destroy_surface(surface);
      }
      free(client);
      mock_destroy_context(ctx);
   }

   void destroyReleaseOf(WstExplicitSync *sync)
   {
      if (sync->bufferRelease && sync->bufferRelease->resource)
      {
         wl_resource_destroy(sync->bufferRelease->resource);
      }
   }

   // zwp_linux_explicit_synchronization_v1.get_synchronization for the surface
   struct wl_resource* createSyncObject(uint32_t version = 2)
   {
      managerResource = wl_resource_create(client, &zwp_linux_explicit_synchronization_v1_interface,
                                           version, kManagerId);
      if (!managerResource)
      {
         return NULL;
      }
      linux_explicit_synchronization_implementation.get_synchronization(client, managerResource,
                                                                        kSyncId, surfaceResource);
      return surface->syncRes;
   }

   void setAcquireFence(int fd)
   {
      linux_surface_synchronization_implementation.set_acquire_fence(client, surface->syncRes, fd);
   }

   void getRelease(uint32_t id)
   {
      linux_surface_synchronization_implementation.get_release(client, surface->syncRes, id);
   }

   WstExplicitSyncBufferRelease* currentRelease()
   {
      return surface->createdBufferSync.bufferRelease;
   }

   // The client destroyed its wl_surface and the surface was freed.
   void destroySurface()
   {
      if (surface->syncRes)
      {
         wl_resource_destroy(surface->syncRes);
      }
      wl_resource_destroy(surfaceResource);
      surfaceResource = NULL;
      mock_destroy_surface(surface);
      surface = NULL;
   }

   WstContext *ctx = NULL;
   struct wl_client *client = NULL;
   WstSurface *surface = NULL;
   struct wl_resource *surfaceResource = NULL;
   struct wl_resource *managerResource = NULL;
};

//==============================================================================
// Binding and get_synchronization
//==============================================================================

TEST_F(ExpSyncProtocolTest, Bind_CreatesManagerResourceAtRequestedVersion)
{
   wstExplicitSyncBind(client, ctx, 2, kManagerId);

   managerResource = mock_get_last_resource();
   ASSERT_NE(nullptr, managerResource);
   EXPECT_EQ(2u, wl_resource_get_version(managerResource));
   EXPECT_EQ(kManagerId, wl_resource_get_id(managerResource));
   EXPECT_EQ((void*)ctx, wl_resource_get_user_data(managerResource));
   EXPECT_EQ(0, mock_get_no_memory_count());
}

TEST_F(ExpSyncProtocolTest, Bind_ResourceAllocationFails_PostsNoMemory)
{
   mock_fail_resource_create(1);

   wstExplicitSyncBind(client, ctx, 2, kManagerId);

   EXPECT_EQ(1, mock_get_no_memory_count());
   EXPECT_EQ(surfaceResource, mock_get_last_resource());
}

TEST_F(ExpSyncProtocolTest, GetSynchronization_CreatesSyncObjectBoundToSurface)
{
   struct wl_resource *sync = createSyncObject();

   ASSERT_NE(nullptr, sync);
   EXPECT_EQ(kSyncId, wl_resource_get_id(sync));
   EXPECT_EQ(2u, wl_resource_get_version(sync));
   EXPECT_EQ((void*)surface, wl_resource_get_user_data(sync));
   EXPECT_EQ(0, mock_get_protocol_error_count());
}

TEST_F(ExpSyncProtocolTest, GetSynchronization_ResourceAllocationFails_PostsNoMemory)
{
   managerResource = wl_resource_create(client, &zwp_linux_explicit_synchronization_v1_interface, 2, kManagerId);
   ASSERT_NE(nullptr, managerResource);

   mock_fail_resource_create(1);
   linux_explicit_synchronization_implementation.get_synchronization(client, managerResource,
                                                                     kSyncId, surfaceResource);

   EXPECT_EQ(1, mock_get_no_memory_count());
   EXPECT_EQ(nullptr, surface->syncRes);
}

TEST_F(ExpSyncProtocolTest, DestroyingSyncObject_AllowsANewOne)
{
   struct wl_resource *first = createSyncObject();
   ASSERT_NE(nullptr, first);

   wl_resource_destroy(first);
   EXPECT_EQ(nullptr, surface->syncRes);

   linux_explicit_synchronization_implementation.get_synchronization(client, managerResource,
                                                                     kSyncId + 1, surfaceResource);
   ASSERT_NE(nullptr, surface->syncRes);
   EXPECT_EQ(0, mock_get_protocol_error_count());
}

//==============================================================================
// set_acquire_fence
//==============================================================================

TEST_F(ExpSyncProtocolTest, SetAcquireFence_ValidFence_IsStoredAndNotClosed)
{
   ASSERT_NE(nullptr, createSyncObject());
   int fd = mock_create_fence_fd();

   setAcquireFence(fd);

   EXPECT_EQ(0, mock_get_protocol_error_count());
   EXPECT_EQ(fd, surface->createdBufferSync.acquireFenceFd);
   EXPECT_EQ(0, mock_close_count(fd));
}

TEST_F(ExpSyncProtocolTest, SetAcquireFence_InvalidFence_PostsInvalidFenceAndClosesFd)
{
   ASSERT_NE(nullptr, createSyncObject());
   int fd = mock_create_fence_fd();
   mock_set_num_fences(0);

   setAcquireFence(fd);

   EXPECT_EQ(1, mock_get_protocol_error_count());
   EXPECT_EQ(kErrInvalidFence, mock_get_protocol_error_code());
   EXPECT_EQ(-1, surface->createdBufferSync.acquireFenceFd);
   EXPECT_EQ(1, mock_close_count(fd));
}

TEST_F(ExpSyncProtocolTest, SetAcquireFence_IoctlFails_PostsInvalidFenceAndClosesFd)
{
   ASSERT_NE(nullptr, createSyncObject());
   int fd = mock_create_fence_fd();
   mock_set_ioctl_failure(1);

   setAcquireFence(fd);

   EXPECT_EQ(1, mock_get_protocol_error_count());
   EXPECT_EQ(kErrInvalidFence, mock_get_protocol_error_code());
   EXPECT_EQ(-1, surface->createdBufferSync.acquireFenceFd);
   EXPECT_EQ(1, mock_close_count(fd));
}

TEST_F(ExpSyncProtocolTest, SetAcquireFence_SecondFence_PostsDuplicateFenceKeepsFirstClosesSecond)
{
   ASSERT_NE(nullptr, createSyncObject());
   int first = mock_create_fence_fd();
   int second = mock_create_fence_fd();
   setAcquireFence(first);
   ASSERT_EQ(0, mock_get_protocol_error_count());

   setAcquireFence(second);

   EXPECT_EQ(1, mock_get_protocol_error_count());
   EXPECT_EQ(kErrDuplicateFence, mock_get_protocol_error_code());
   EXPECT_EQ(first, surface->createdBufferSync.acquireFenceFd);
   EXPECT_EQ(0, mock_close_count(first));
   EXPECT_EQ(1, mock_close_count(second));
}

TEST_F(ExpSyncProtocolTest, SetAcquireFence_SurfaceGone_PostsNoSurfaceAndClosesFd)
{
   ASSERT_NE(nullptr, createSyncObject());
   int fd = mock_create_fence_fd();
   wl_resource_set_user_data(surface->syncRes, NULL);

   setAcquireFence(fd);

   EXPECT_EQ(1, mock_get_protocol_error_count());
   EXPECT_EQ(kErrNoSurface, mock_get_protocol_error_code());
   EXPECT_EQ(-1, surface->createdBufferSync.acquireFenceFd);
   EXPECT_EQ(1, mock_close_count(fd));
}

TEST_F(ExpSyncProtocolTest, SetAcquireFence_AfterRelease_AcceptsNextFrameFence)
{
   ASSERT_NE(nullptr, createSyncObject());
   int first = mock_create_fence_fd();
   int next = mock_create_fence_fd();
   setAcquireFence(first);
   getRelease(kReleaseId);
   WstLExpSyncFireRelease(&surface->createdBufferSync);
   ASSERT_EQ(1, mock_close_count(first));

   setAcquireFence(next);

   EXPECT_EQ(0, mock_get_protocol_error_count());
   EXPECT_EQ(next, surface->createdBufferSync.acquireFenceFd);
}

//==============================================================================
// get_release lifecycle
//==============================================================================

TEST_F(ExpSyncProtocolTest, GetRelease_CreatesReleaseLinkedToSurface)
{
   ASSERT_NE(nullptr, createSyncObject());

   getRelease(kReleaseId);

   WstExplicitSyncBufferRelease *release = currentRelease();
   ASSERT_NE(nullptr, release);
   ASSERT_NE(nullptr, release->resource);
   EXPECT_EQ(0, mock_get_protocol_error_count());
   EXPECT_EQ(kReleaseId, wl_resource_get_id(release->resource));
   EXPECT_EQ(2u, wl_resource_get_version(release->resource));
   EXPECT_EQ(-1, release->renderFenceFd);
   EXPECT_EQ(surface, release->surface);
   EXPECT_EQ(1, wl_list_length(&surfaceResource->destroy_signal));
}

TEST_F(ExpSyncProtocolTest, GetRelease_Twice_PostsDuplicateReleaseAndKeepsFirst)
{
   ASSERT_NE(nullptr, createSyncObject());
   getRelease(kReleaseId);
   WstExplicitSyncBufferRelease *first = currentRelease();
   ASSERT_NE(nullptr, first);
   struct wl_resource *firstResource = first->resource;

   getRelease(kReleaseId + 1);

   EXPECT_EQ(1, mock_get_protocol_error_count());
   EXPECT_EQ(kErrDuplicateRelease, mock_get_protocol_error_code());
   EXPECT_EQ(first, currentRelease());
   EXPECT_EQ(firstResource, currentRelease()->resource);
   EXPECT_EQ(1, wl_list_length(&surfaceResource->destroy_signal));
   EXPECT_EQ(firstResource, mock_get_last_resource());
}

TEST_F(ExpSyncProtocolTest, GetRelease_SurfaceGone_PostsNoSurface)
{
   ASSERT_NE(nullptr, createSyncObject());
   wl_resource_set_user_data(surface->syncRes, NULL);

   getRelease(kReleaseId);

   EXPECT_EQ(1, mock_get_protocol_error_count());
   EXPECT_EQ(kErrNoSurface, mock_get_protocol_error_code());
   EXPECT_EQ(nullptr, currentRelease());
}

TEST_F(ExpSyncProtocolTest, GetRelease_ResourceAllocationFails_PostsNoMemoryAndLeavesNoRelease)
{
   ASSERT_NE(nullptr, createSyncObject());
   mock_fail_resource_create(1);

   getRelease(kReleaseId);

   EXPECT_EQ(1, mock_get_no_memory_count());
   EXPECT_EQ(0, mock_get_protocol_error_count());
   EXPECT_EQ(nullptr, currentRelease());
   EXPECT_EQ(0, wl_list_length(&surfaceResource->destroy_signal));
}

TEST_F(ExpSyncProtocolTest, ReleaseDestroyed_DetachesFromSurfaceAndAllowsAnother)
{
   ASSERT_NE(nullptr, createSyncObject());
   getRelease(kReleaseId);
   ASSERT_NE(nullptr, currentRelease());

   wl_resource_destroy(currentRelease()->resource);

   EXPECT_EQ(nullptr, currentRelease());
   EXPECT_EQ(0, wl_list_length(&surfaceResource->destroy_signal));
   EXPECT_EQ(0, mock_close_total());

   getRelease(kReleaseId + 1);
   EXPECT_EQ(0, mock_get_protocol_error_count());
   EXPECT_NE(nullptr, currentRelease());
}

TEST_F(ExpSyncProtocolTest, ReleaseDestroyed_ClosesRenderFenceOnce)
{
   ASSERT_NE(nullptr, createSyncObject());
   getRelease(kReleaseId);
   int fence = mock_create_fence_fd();
   currentRelease()->renderFenceFd = fence;

   wl_resource_destroy(currentRelease()->resource);

   EXPECT_EQ(1, mock_close_count(fence));
}

TEST_F(ExpSyncProtocolTest, ReleaseDestroyed_ClearsEverySurfaceReferenceToIt)
{
   ASSERT_NE(nullptr, createSyncObject());
   getRelease(kReleaseId);
   WstExplicitSyncBufferRelease *release = currentRelease();
   ASSERT_NE(nullptr, release);
   WstLExpSyncCopy(&surface->attachedBufferSync, &surface->createdBufferSync);
   WstLExpSyncCopy(&surface->detachedBufferSync, &surface->createdBufferSync);

   wl_resource_destroy(release->resource);

   EXPECT_EQ(nullptr, surface->createdBufferSync.bufferRelease);
   EXPECT_EQ(nullptr, surface->attachedBufferSync.bufferRelease);
   EXPECT_EQ(nullptr, surface->detachedBufferSync.bufferRelease);
}

//==============================================================================
// Firing the release: fenced versus immediate
//==============================================================================

TEST_F(ExpSyncProtocolTest, FireRelease_WithoutRenderFence_SendsImmediateRelease)
{
   ASSERT_NE(nullptr, createSyncObject());
   getRelease(kReleaseId);
   struct wl_resource *releaseResource = currentRelease()->resource;

   WstLExpSyncFireRelease(&surface->createdBufferSync);

   EXPECT_EQ(1, mock_expsync_immediate_count());
   EXPECT_EQ(0, mock_expsync_fenced_count());
   EXPECT_EQ(releaseResource, mock_expsync_last_event_resource());
   EXPECT_EQ(nullptr, surface->createdBufferSync.bufferRelease);
   EXPECT_EQ(-1, surface->createdBufferSync.acquireFenceFd);
   EXPECT_EQ(0, wl_list_length(&surfaceResource->destroy_signal));
   EXPECT_EQ(0, mock_close_total());
}

TEST_F(ExpSyncProtocolTest, FireRelease_WithRenderFence_SendsFencedReleaseAndClosesServerCopyOnce)
{
   ASSERT_NE(nullptr, createSyncObject());
   getRelease(kReleaseId);
   int fence = mock_create_fence_fd();
   currentRelease()->renderFenceFd = fence;

   WstLExpSyncFireRelease(&surface->createdBufferSync);

   EXPECT_EQ(1, mock_expsync_fenced_count());
   EXPECT_EQ(0, mock_expsync_immediate_count());
   EXPECT_EQ(fence, mock_expsync_last_fence());
   EXPECT_EQ(1, mock_close_count(fence));
   EXPECT_EQ(nullptr, surface->createdBufferSync.bufferRelease);
}

TEST_F(ExpSyncProtocolTest, FireRelease_ClosesAcquireAndRenderFencesOnceEach)
{
   ASSERT_NE(nullptr, createSyncObject());
   int acquire = mock_create_fence_fd();
   int render = mock_create_fence_fd();
   setAcquireFence(acquire);
   getRelease(kReleaseId);
   currentRelease()->renderFenceFd = render;

   WstLExpSyncFireRelease(&surface->createdBufferSync);

   EXPECT_EQ(1, mock_close_count(acquire));
   EXPECT_EQ(1, mock_close_count(render));
   EXPECT_EQ(-1, surface->createdBufferSync.acquireFenceFd);
}

TEST_F(ExpSyncProtocolTest, FireRelease_WithoutRelease_ClosesAcquireFenceOnly)
{
   ASSERT_NE(nullptr, createSyncObject());
   int acquire = mock_create_fence_fd();
   setAcquireFence(acquire);

   WstLExpSyncFireRelease(&surface->createdBufferSync);

   EXPECT_EQ(1, mock_close_count(acquire));
   EXPECT_EQ(0, mock_expsync_fenced_count());
   EXPECT_EQ(0, mock_expsync_immediate_count());
   EXPECT_EQ(-1, surface->createdBufferSync.acquireFenceFd);
}

TEST_F(ExpSyncProtocolTest, FireRelease_OnAttachedSync_UnlinksTheReleaseFromTheSurface)
{
   ASSERT_NE(nullptr, createSyncObject());
   getRelease(kReleaseId);
   // The commit moves the pending sync state onto the attached buffer.
   WstLExpSyncMove(&surface->attachedBufferSync, &surface->createdBufferSync);
   ASSERT_NE(nullptr, surface->attachedBufferSync.bufferRelease);
   ASSERT_EQ(nullptr, surface->createdBufferSync.bufferRelease);

   WstLExpSyncFireRelease(&surface->attachedBufferSync);

   EXPECT_EQ(1, mock_expsync_immediate_count());
   EXPECT_EQ(nullptr, surface->attachedBufferSync.bufferRelease);
   EXPECT_EQ(nullptr, surface->detachedBufferSync.bufferRelease);
   EXPECT_EQ(0, wl_list_length(&surfaceResource->destroy_signal));
}

TEST_F(ExpSyncProtocolTest, FireRelease_Twice_SendsOneEvent)
{
   ASSERT_NE(nullptr, createSyncObject());
   getRelease(kReleaseId);

   WstLExpSyncFireRelease(&surface->createdBufferSync);
   WstLExpSyncFireRelease(&surface->createdBufferSync);

   EXPECT_EQ(1, mock_expsync_immediate_count());
   EXPECT_EQ(0, mock_expsync_fenced_count());
}

//==============================================================================
// Sync object destruction
//==============================================================================

TEST_F(ExpSyncProtocolTest, SyncDestroyed_ClosesEveryPendingAcquireFence)
{
   struct wl_resource *sync = createSyncObject();
   ASSERT_NE(nullptr, sync);
   int created = mock_create_fence_fd();
   int attached = mock_create_fence_fd();
   int detached = mock_create_fence_fd();
   surface->createdBufferSync.acquireFenceFd = created;
   surface->attachedBufferSync.acquireFenceFd = attached;
   surface->detachedBufferSync.acquireFenceFd = detached;

   wl_resource_destroy(sync);

   EXPECT_EQ(1, mock_close_count(created));
   EXPECT_EQ(1, mock_close_count(attached));
   EXPECT_EQ(1, mock_close_count(detached));
   EXPECT_EQ(-1, surface->createdBufferSync.acquireFenceFd);
   EXPECT_EQ(-1, surface->attachedBufferSync.acquireFenceFd);
   EXPECT_EQ(-1, surface->detachedBufferSync.acquireFenceFd);
   EXPECT_EQ(nullptr, surface->syncRes);
}

TEST_F(ExpSyncProtocolTest, SyncDestroyed_LeavesOutstandingReleaseUsable)
{
   struct wl_resource *sync = createSyncObject();
   ASSERT_NE(nullptr, sync);
   getRelease(kReleaseId);
   ASSERT_NE(nullptr, currentRelease());

   wl_resource_destroy(sync);
   ASSERT_NE(nullptr, currentRelease());
   WstLExpSyncFireRelease(&surface->createdBufferSync);

   EXPECT_EQ(1, mock_expsync_immediate_count());
   EXPECT_EQ(nullptr, currentRelease());
}

//==============================================================================
// Surface destroyed before its buffer_release
//==============================================================================

TEST_F(ExpSyncProtocolTest, SurfaceDestroyedFirst_ReleaseForgetsSurfaceAndIsFreedSafely)
{
   ASSERT_NE(nullptr, createSyncObject());
   getRelease(kReleaseId);
   WstExplicitSyncBufferRelease *release = currentRelease();
   ASSERT_NE(nullptr, release);
   struct wl_resource *releaseResource = release->resource;
   int fence = mock_create_fence_fd();
   release->renderFenceFd = fence;

   destroySurface();

   EXPECT_EQ(nullptr, release->surface);
   EXPECT_EQ(0, mock_close_count(fence));

   // The surface is gone: destroying the release must not touch it.
   wl_resource_destroy(releaseResource);
   EXPECT_EQ(1, mock_close_count(fence));
}

TEST_F(ExpSyncProtocolTest, SurfaceDestroyedFirst_FireReleaseStillDeliversAndFrees)
{
   ASSERT_NE(nullptr, createSyncObject());
   getRelease(kReleaseId);
   WstExplicitSync sync;
   WstLExpSyncCopy(&sync, &surface->createdBufferSync);
   ASSERT_NE(nullptr, sync.bufferRelease);
   int fence = mock_create_fence_fd();
   sync.bufferRelease->renderFenceFd = fence;

   destroySurface();
   WstLExpSyncFireRelease(&sync);

   EXPECT_EQ(1, mock_expsync_fenced_count());
   EXPECT_EQ(fence, mock_expsync_last_fence());
   EXPECT_EQ(1, mock_close_count(fence));
   EXPECT_EQ(nullptr, sync.bufferRelease);
}

TEST_F(ExpSyncProtocolTest, ReleaseDestroyedFirst_SurfaceDestructionDoesNotTouchIt)
{
   ASSERT_NE(nullptr, createSyncObject());
   getRelease(kReleaseId);
   ASSERT_NE(nullptr, currentRelease());

   wl_resource_destroy(currentRelease()->resource);
   ASSERT_EQ(0, wl_list_length(&surfaceResource->destroy_signal));

   // A listener left behind would now point into the freed buffer_release.
   wl_resource_destroy(surfaceResource);
   surfaceResource = NULL;
   surface->resource = NULL;

   EXPECT_EQ(0, mock_get_protocol_error_count());
}

TEST_F(ExpSyncProtocolTest, SurfaceDestroyedFirst_ImmediateReleaseIsDeliveredOnlyOnce)
{
   ASSERT_NE(nullptr, createSyncObject());
   getRelease(kReleaseId);
   WstExplicitSync sync;
   WstLExpSyncCopy(&sync, &surface->createdBufferSync);
   ASSERT_NE(nullptr, sync.bufferRelease);
   ASSERT_EQ(-1, sync.bufferRelease->renderFenceFd);

   destroySurface();
   EXPECT_EQ(nullptr, sync.bufferRelease->surface);
   WstLExpSyncFireRelease(&sync);
   EXPECT_EQ(nullptr, sync.bufferRelease);
   WstLExpSyncFireRelease(&sync);

   EXPECT_EQ(1, mock_expsync_immediate_count());
   EXPECT_EQ(0, mock_expsync_fenced_count());
   EXPECT_EQ(0, mock_get_protocol_error_count());
}
