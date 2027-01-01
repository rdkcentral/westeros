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
 * L1 tests for the linux-dmabuf request handlers.
 *
 * Requests are dispatched through the same function tables a client reaches
 * (zwp_linux_dmabuf_v1 -> zwp_linux_buffer_params_v1 -> wl_buffer). Each test
 * asserts the protocol error or event produced and, wherever a file descriptor
 * is handed to the component, whether it was closed. The descriptors are real
 * (/dev/null), so a leak or a double close is visible: the 2.1.3 FD-leak,
 * double-free and use-after-free fixes in this module are what these tests guard.
 */
#include <gtest/gtest.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>
#include <algorithm>
#include <utility>
#include <vector>

#include "westeros-linux-dmabuf.h"
#include "linux-dmabuf-unstable-v1-server-protocol.h"
#include "dmabuf-mock-control.h"

extern void wstLDBBind(struct wl_client *client, void *data, uint32_t version, uint32_t id);
extern const struct zwp_linux_buffer_params_v1_interface zwp_linux_buffer_params_interface;
extern const struct zwp_linux_dmabuf_v1_interface linux_dmabuf_interface;
extern const struct wl_buffer_interface linux_dmabuf_buffer_interface;

namespace {

const uint32_t kErrAlreadyUsed = ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_ALREADY_USED;
const uint32_t kErrPlaneIdx = ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_IDX;
const uint32_t kErrPlaneSet = ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_SET;
const uint32_t kErrIncomplete = ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INCOMPLETE;
const uint32_t kErrInvalidDimensions = ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_DIMENSIONS;
const uint32_t kErrInvalidWlBuffer = ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_WL_BUFFER;

const uint64_t kVendorModifier = 0x0100000000000001ULL;

struct wl_resource *gBoundResource = NULL;
int gBindCalls = 0;

void onBind(void *userData, struct wl_client *client, struct wl_resource *resource)
{
   (void)userData;
   (void)client;
   gBoundResource = resource;
   ++gBindCalls;
}

// True once the descriptor no longer refers to an open file.
bool isClosed(int fd)
{
   errno = 0;
   return (fcntl(fd, F_GETFD) == -1) && (errno == EBADF);
}

} // namespace

class DmabufProtocolTest : public ::testing::Test
{
protected:
   void SetUp() override
   {
      dmabuf_mock::reset();
      gBoundResource = NULL;
      gBindCalls = 0;
      nextId = 100;

      display = (struct wl_display*)calloc(1, sizeof(struct wl_display));
      client = (struct wl_client*)calloc(1, sizeof(struct wl_client));
      ASSERT_NE(nullptr, display);
      ASSERT_NE(nullptr, client);

      callbacks.bind = onBind;
      ldb = WstLDBInit(display, &callbacks, NULL);
      ASSERT_NE(nullptr, ldb);
   }

   void TearDown() override
   {
      while (!live.empty())
      {
         struct wl_resource *resource = live.back();
         live.pop_back();
         wl_resource_destroy(resource);
      }
      for (size_t i = 0; i < openedFds.size(); ++i)
      {
         if (!isClosed(openedFds[i]))
         {
            close(openedFds[i]);
         }
      }
      if (ldb)
      {
         WstLDBUninit(ldb);
      }
      free(display);
      free(client);
   }

   int openFd()
   {
      int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
      if (fd >= 0)
      {
         openedFds.push_back(fd);
      }
      return fd;
   }

   struct wl_resource* track(struct wl_resource *resource)
   {
      if (resource)
      {
         live.push_back(resource);
      }
      return resource;
   }

   // Stop tracking a resource the test or the component destroyed itself.
   void forget(struct wl_resource *resource)
   {
      live.erase(std::remove(live.begin(), live.end(), resource), live.end());
   }

   void destroy(struct wl_resource *resource)
   {
      forget(resource);
      wl_resource_destroy(resource);
   }

   struct wl_resource* bind(uint32_t version)
   {
      gBoundResource = NULL;
      wstLDBBind(client, ldb, version, ++nextId);
      return track(gBoundResource);
   }

   struct wl_resource* newParams(uint32_t version = 3)
   {
      struct wl_resource *dmabuf = bind(version);
      if (!dmabuf)
      {
         return NULL;
      }
      linux_dmabuf_interface.create_params(client, dmabuf, ++nextId);
      return track(dmabuf_mock::lastResource());
   }

   const struct zwp_linux_buffer_params_v1_interface* paramsImpl(struct wl_resource *params)
   {
      return (const struct zwp_linux_buffer_params_v1_interface*)params->implementation;
   }

   void add(struct wl_resource *params, int fd, uint32_t plane, uint32_t offset = 0,
            uint32_t stride = 256, uint32_t modifierHi = 0, uint32_t modifierLo = 0)
   {
      paramsImpl(params)->add(client, params, fd, plane, offset, stride, modifierHi, modifierLo);
   }

   void create(struct wl_resource *params, int32_t width, int32_t height, uint32_t format = DRM_FORMAT_XRGB8888)
   {
      paramsImpl(params)->create(client, params, width, height, format, 0);
   }

   void createImmed(struct wl_resource *params, uint32_t bufferId, int32_t width, int32_t height,
                    uint32_t format = DRM_FORMAT_XRGB8888)
   {
      paramsImpl(params)->create_immed(client, params, bufferId, width, height, format, 0);
   }

   struct wl_ldb_buffer* bufferOf(struct wl_resource *params)
   {
      return (struct wl_ldb_buffer*)wl_resource_get_user_data(params);
   }

   // The wl_buffer a successful create left as the last resource created.
   struct wl_resource* createdBufferResource(struct wl_resource *params)
   {
      struct wl_resource *buffer = dmabuf_mock::lastResource();
      if (buffer == params)
      {
         return NULL;
      }
      return track(buffer);
   }

   void expectSingleError(uint32_t code)
   {
      ASSERT_EQ(1u, dmabuf_mock::errors().size());
      EXPECT_EQ(code, dmabuf_mock::errors()[0]);
   }

   struct wl_display *display = NULL;
   struct wl_client *client = NULL;
   struct wayland_ldb_callbacks callbacks;
   struct wl_ldb *ldb = NULL;
   uint32_t nextId = 100;
   std::vector<struct wl_resource*> live;
   std::vector<int> openedFds;
};

//==============================================================================
// params.add
//==============================================================================

TEST_F(DmabufProtocolTest, Add_StoresPlaneDescription)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd = openFd();
   ASSERT_GE(fd, 0);

   add(params, fd, 0, 64, 1024, 0x01000000u, 0x00000002u);

   struct wl_ldb_buffer *buffer = bufferOf(params);
   ASSERT_NE(nullptr, buffer);
   EXPECT_EQ(1, buffer->info.planeCount);
   EXPECT_EQ(fd, buffer->info.fd[0]);
   EXPECT_EQ(64u, buffer->info.offset[0]);
   EXPECT_EQ(1024u, buffer->info.stride[0]);
   EXPECT_EQ((((uint64_t)0x01000000u) << 32) | 2u, buffer->info.modifier[0]);
   EXPECT_TRUE(dmabuf_mock::errors().empty());
   EXPECT_FALSE(isClosed(fd));
}

TEST_F(DmabufProtocolTest, Add_OnVersion2Params_IgnoresModifier)
{
   struct wl_resource *params = newParams(2);
   ASSERT_NE(nullptr, params);
   int fd = openFd();
   ASSERT_GE(fd, 0);

   add(params, fd, 0, 0, 256, 0x01000000u, 0x00000002u);

   struct wl_ldb_buffer *buffer = bufferOf(params);
   ASSERT_NE(nullptr, buffer);
   EXPECT_EQ((uint64_t)DRM_FORMAT_MOD_INVALID, buffer->info.modifier[0]);
}

TEST_F(DmabufProtocolTest, Add_EachPlaneKeepsItsOwnModifier)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd0 = openFd();
   int fd1 = openFd();
   ASSERT_GE(fd0, 0);
   ASSERT_GE(fd1, 0);

   add(params, fd0, 0, 0, 1920, 0, 0);
   add(params, fd1, 1, 4096, 960, 0x01000000u, 0x00000001u);
   create(params, 1920, 1080, DRM_FORMAT_NV12);

   struct wl_resource *bufferResource = createdBufferResource(params);
   ASSERT_NE(nullptr, bufferResource);
   struct wl_ldb_buffer *buffer = WstLDBBufferGet(bufferResource);
   ASSERT_NE(nullptr, buffer);
   EXPECT_EQ((uint64_t)DRM_FORMAT_MOD_LINEAR, WstLDBBufferGetPlaneModifier(buffer, 0));
   EXPECT_EQ(kVendorModifier, WstLDBBufferGetPlaneModifier(buffer, 1));
   EXPECT_EQ((uint64_t)DRM_FORMAT_MOD_INVALID, WstLDBBufferGetPlaneModifier(buffer, 2));
}

TEST_F(DmabufProtocolTest, Add_PlaneIndexOutOfRange_PostsPlaneIdxAndClosesFd)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fdAtLimit = openFd();
   int fdFarOut = openFd();
   ASSERT_GE(fdAtLimit, 0);
   ASSERT_GE(fdFarOut, 0);

   add(params, fdAtLimit, WST_LDB_MAX_PLANES);
   add(params, fdFarOut, 0xFFFFFFFFu);

   ASSERT_EQ(2u, dmabuf_mock::errors().size());
   EXPECT_EQ(kErrPlaneIdx, dmabuf_mock::errors()[0]);
   EXPECT_EQ(kErrPlaneIdx, dmabuf_mock::errors()[1]);
   EXPECT_TRUE(isClosed(fdAtLimit));
   EXPECT_TRUE(isClosed(fdFarOut));
   EXPECT_EQ(0, bufferOf(params)->info.planeCount);
}

TEST_F(DmabufProtocolTest, Add_SamePlaneTwice_PostsPlaneSetKeepsFirstFdClosesSecond)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int first = openFd();
   int second = openFd();
   ASSERT_GE(first, 0);
   ASSERT_GE(second, 0);

   add(params, first, 0, 0, 256);
   add(params, second, 0, 128, 512);

   expectSingleError(kErrPlaneSet);
   struct wl_ldb_buffer *buffer = bufferOf(params);
   EXPECT_EQ(1, buffer->info.planeCount);
   EXPECT_EQ(first, buffer->info.fd[0]);
   EXPECT_EQ(0u, buffer->info.offset[0]);
   EXPECT_EQ(256u, buffer->info.stride[0]);
   EXPECT_FALSE(isClosed(first));
   EXPECT_TRUE(isClosed(second));
}

TEST_F(DmabufProtocolTest, Add_PlanesOutOfOrder_AreAccepted)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd0 = openFd();
   int fd1 = openFd();
   ASSERT_GE(fd0, 0);
   ASSERT_GE(fd1, 0);

   add(params, fd1, 1);
   add(params, fd0, 0);
   create(params, 640, 480, DRM_FORMAT_NV12);

   EXPECT_TRUE(dmabuf_mock::errors().empty());
   EXPECT_EQ(1, dmabuf_mock::createdCount());
   struct wl_resource *bufferResource = createdBufferResource(params);
   ASSERT_NE(nullptr, bufferResource);
   struct wl_ldb_buffer *buffer = WstLDBBufferGet(bufferResource);
   ASSERT_NE(nullptr, buffer);
   EXPECT_EQ(fd0, WstLDBBufferGetPlaneFd(buffer, 0));
   EXPECT_EQ(fd1, WstLDBBufferGetPlaneFd(buffer, 1));
}

TEST_F(DmabufProtocolTest, Add_NegativeFd_CreateFailsIncomplete)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);

   add(params, -1, 0);
   EXPECT_TRUE(dmabuf_mock::errors().empty());

   create(params, 640, 480);

   expectSingleError(kErrIncomplete);
   EXPECT_EQ(0, dmabuf_mock::createdCount());
   EXPECT_EQ(nullptr, wl_resource_get_user_data(params));
}

//==============================================================================
// params.create / params.create_immed
//==============================================================================

TEST_F(DmabufProtocolTest, Create_SendsCreatedAndMovesOwnershipToBuffer)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd = openFd();
   ASSERT_GE(fd, 0);
   add(params, fd, 0, 0, 2560);

   create(params, 640, 480, DRM_FORMAT_ARGB8888);

   EXPECT_TRUE(dmabuf_mock::errors().empty());
   EXPECT_EQ(1, dmabuf_mock::createdCount());
   EXPECT_EQ(0, dmabuf_mock::failedCount());
   EXPECT_EQ(nullptr, wl_resource_get_user_data(params));

   struct wl_resource *bufferResource = createdBufferResource(params);
   ASSERT_NE(nullptr, bufferResource);
   struct wl_ldb_buffer *buffer = WstLDBBufferGet(bufferResource);
   ASSERT_NE(nullptr, buffer);
   EXPECT_EQ(640, WstLDBBufferGetWidth(buffer));
   EXPECT_EQ(480, WstLDBBufferGetHeight(buffer));
   EXPECT_EQ((uint32_t)DRM_FORMAT_ARGB8888, WstLDBBufferGetFormat(buffer));
   EXPECT_EQ(2560, WstLDBBufferGetStride(buffer));
   EXPECT_EQ(fd, WstLDBBufferGetFd(buffer));
   EXPECT_FALSE(isClosed(fd));

   destroy(bufferResource);
   EXPECT_TRUE(isClosed(fd));
}

TEST_F(DmabufProtocolTest, CreateImmed_UsesClientBufferIdAndSendsNoCreatedEvent)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd = openFd();
   ASSERT_GE(fd, 0);
   add(params, fd, 0);

   createImmed(params, 777, 320, 240);

   EXPECT_TRUE(dmabuf_mock::errors().empty());
   EXPECT_EQ(0, dmabuf_mock::createdCount());
   EXPECT_EQ(0, dmabuf_mock::failedCount());
   EXPECT_EQ(nullptr, wl_resource_get_user_data(params));

   struct wl_resource *bufferResource = createdBufferResource(params);
   ASSERT_NE(nullptr, bufferResource);
   EXPECT_EQ(777u, bufferResource->id);
   ASSERT_NE(nullptr, WstLDBBufferGet(bufferResource));

   destroy(bufferResource);
   EXPECT_TRUE(isClosed(fd));
}

TEST_F(DmabufProtocolTest, BufferGet_OnParamsResource_ReturnsNull)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);

   EXPECT_EQ(nullptr, WstLDBBufferGet(params));
}

TEST_F(DmabufProtocolTest, Create_WithoutPlanes_PostsIncompleteAndReleasesBuffer)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);

   create(params, 640, 480);

   expectSingleError(kErrIncomplete);
   EXPECT_EQ(0, dmabuf_mock::createdCount());
   EXPECT_EQ(nullptr, wl_resource_get_user_data(params));
   EXPECT_EQ(params, dmabuf_mock::lastResource());
}

TEST_F(DmabufProtocolTest, CreateImmed_WithoutPlanes_PostsIncomplete)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);

   createImmed(params, 55, 640, 480);

   expectSingleError(kErrIncomplete);
   EXPECT_EQ(nullptr, wl_resource_get_user_data(params));
   EXPECT_EQ(params, dmabuf_mock::lastResource());
}

TEST_F(DmabufProtocolTest, Create_ZeroDimensions_AreNotRejected)
{
   // Only negative sizes are rejected today; a zero-sized buffer is created.
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd = openFd();
   ASSERT_GE(fd, 0);
   add(params, fd, 0);

   create(params, 0, 0);

   EXPECT_TRUE(dmabuf_mock::errors().empty());
   EXPECT_EQ(1, dmabuf_mock::createdCount());
   struct wl_resource *bufferResource = createdBufferResource(params);
   ASSERT_NE(nullptr, bufferResource);
   struct wl_ldb_buffer *buffer = WstLDBBufferGet(bufferResource);
   ASSERT_NE(nullptr, buffer);
   EXPECT_EQ(0, WstLDBBufferGetWidth(buffer));
   EXPECT_EQ(0, WstLDBBufferGetHeight(buffer));
}

class NegativeDimensionTest : public DmabufProtocolTest,
                              public ::testing::WithParamInterface<std::pair<int, int> >
{
};

TEST_P(NegativeDimensionTest, Create_PostsInvalidDimensionsAndClosesFds)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd0 = openFd();
   int fd1 = openFd();
   ASSERT_GE(fd0, 0);
   ASSERT_GE(fd1, 0);
   add(params, fd0, 0);
   add(params, fd1, 1);

   create(params, GetParam().first, GetParam().second, DRM_FORMAT_NV12);

   expectSingleError(kErrInvalidDimensions);
   EXPECT_EQ(0, dmabuf_mock::createdCount());
   EXPECT_EQ(nullptr, wl_resource_get_user_data(params));
   EXPECT_EQ(params, dmabuf_mock::lastResource());
   EXPECT_TRUE(isClosed(fd0));
   EXPECT_TRUE(isClosed(fd1));
}

TEST_P(NegativeDimensionTest, CreateImmed_PostsInvalidDimensionsAndClosesFds)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd = openFd();
   ASSERT_GE(fd, 0);
   add(params, fd, 0);

   createImmed(params, 900, GetParam().first, GetParam().second);

   expectSingleError(kErrInvalidDimensions);
   EXPECT_EQ(nullptr, wl_resource_get_user_data(params));
   EXPECT_EQ(params, dmabuf_mock::lastResource());
   EXPECT_TRUE(isClosed(fd));
}

INSTANTIATE_TEST_SUITE_P(Dimensions, NegativeDimensionTest,
                         ::testing::Values(std::make_pair(-1, 480),
                                           std::make_pair(640, -1),
                                           std::make_pair(-1, -1),
                                           std::make_pair((int)INT32_MIN, 1),
                                           std::make_pair(1, (int)INT32_MIN)));

//==============================================================================
// Plane sets: planeCount versus the per-plane fd checks
//==============================================================================

class SparsePlaneTest : public DmabufProtocolTest,
                        public ::testing::WithParamInterface<std::vector<uint32_t> >
{
};

// create validates planes 0..planeCount-1, so any set that is not 0..n-1 must
// be rejected, and the fds already added must still be closed.
TEST_P(SparsePlaneTest, Create_PostsIncompleteAndClosesEveryAddedFd)
{
   const std::vector<uint32_t> &planes = GetParam();
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);

   std::vector<int> fds;
   for (size_t i = 0; i < planes.size(); ++i)
   {
      int fd = openFd();
      ASSERT_GE(fd, 0);
      fds.push_back(fd);
   }
   for (size_t i = 0; i < planes.size(); ++i)
   {
      add(params, fds[i], planes[i]);
   }
   ASSERT_TRUE(dmabuf_mock::errors().empty());

   create(params, 640, 480, DRM_FORMAT_NV12);

   expectSingleError(kErrIncomplete);
   EXPECT_EQ(0, dmabuf_mock::createdCount());
   EXPECT_EQ(nullptr, wl_resource_get_user_data(params));
   EXPECT_EQ(params, dmabuf_mock::lastResource());
   for (size_t i = 0; i < fds.size(); ++i)
   {
      EXPECT_TRUE(isClosed(fds[i])) << "plane " << planes[i] << " fd leaked";
   }
}

TEST_P(SparsePlaneTest, CreateImmed_PostsIncompleteAndClosesEveryAddedFd)
{
   const std::vector<uint32_t> &planes = GetParam();
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);

   std::vector<int> fds;
   for (size_t i = 0; i < planes.size(); ++i)
   {
      int fd = openFd();
      ASSERT_GE(fd, 0);
      fds.push_back(fd);
   }
   for (size_t i = 0; i < planes.size(); ++i)
   {
      add(params, fds[i], planes[i]);
   }

   createImmed(params, 901, 640, 480, DRM_FORMAT_NV12);

   expectSingleError(kErrIncomplete);
   EXPECT_EQ(params, dmabuf_mock::lastResource());
   for (size_t i = 0; i < fds.size(); ++i)
   {
      EXPECT_TRUE(isClosed(fds[i])) << "plane " << planes[i] << " fd leaked";
   }
}

INSTANTIATE_TEST_SUITE_P(MissingLowerPlane, SparsePlaneTest,
                         ::testing::Values(std::vector<uint32_t>{1},
                                           std::vector<uint32_t>{2},
                                           std::vector<uint32_t>{3},
                                           std::vector<uint32_t>{0, 2},
                                           std::vector<uint32_t>{0, 3},
                                           std::vector<uint32_t>{1, 2},
                                           std::vector<uint32_t>{0, 1, 3},
                                           std::vector<uint32_t>{0, 2, 3},
                                           std::vector<uint32_t>{1, 2, 3}));

class ContiguousPlaneTest : public DmabufProtocolTest,
                            public ::testing::WithParamInterface<int>
{
};

TEST_P(ContiguousPlaneTest, Create_AcceptsPlanesZeroToNMinusOne)
{
   const int planeCount = GetParam();
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);

   std::vector<int> fds;
   for (int i = 0; i < planeCount; ++i)
   {
      int fd = openFd();
      ASSERT_GE(fd, 0);
      fds.push_back(fd);
      add(params, fd, (uint32_t)i, (uint32_t)(i * 4096), (uint32_t)(256 * (i + 1)));
   }

   create(params, 640, 480, DRM_FORMAT_YUV420);

   EXPECT_TRUE(dmabuf_mock::errors().empty());
   EXPECT_EQ(1, dmabuf_mock::createdCount());
   struct wl_resource *bufferResource = createdBufferResource(params);
   ASSERT_NE(nullptr, bufferResource);
   struct wl_ldb_buffer *buffer = WstLDBBufferGet(bufferResource);
   ASSERT_NE(nullptr, buffer);
   for (int i = 0; i < WST_LDB_MAX_PLANES; ++i)
   {
      EXPECT_EQ(i < planeCount ? fds[i] : -1, WstLDBBufferGetPlaneFd(buffer, i));
   }
   for (int i = 0; i < planeCount; ++i)
   {
      int32_t offset = -1;
      int32_t stride = -1;
      WstLDBBufferGetPlaneOffsetAndStride(buffer, i, &offset, &stride);
      EXPECT_EQ(i * 4096, offset);
      EXPECT_EQ(256 * (i + 1), stride);
   }

   destroy(bufferResource);
   for (size_t i = 0; i < fds.size(); ++i)
   {
      EXPECT_TRUE(isClosed(fds[i]));
   }
}

INSTANTIATE_TEST_SUITE_P(PlaneCounts, ContiguousPlaneTest, ::testing::Range(1, WST_LDB_MAX_PLANES + 1));

//==============================================================================
// Used params objects
//==============================================================================

TEST_F(DmabufProtocolTest, UsedParams_AddPostsAlreadyUsedAndClosesFd)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd = openFd();
   int lateFd = openFd();
   ASSERT_GE(fd, 0);
   ASSERT_GE(lateFd, 0);
   add(params, fd, 0);
   create(params, 640, 480);
   ASSERT_TRUE(dmabuf_mock::errors().empty());
   ASSERT_NE(nullptr, createdBufferResource(params));

   add(params, lateFd, 1);

   expectSingleError(kErrAlreadyUsed);
   EXPECT_TRUE(isClosed(lateFd));
   EXPECT_FALSE(isClosed(fd));
}

TEST_F(DmabufProtocolTest, UsedParams_SecondCreateIsRejectedAndFirstBufferSurvives)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd = openFd();
   ASSERT_GE(fd, 0);
   add(params, fd, 0);
   create(params, 640, 480);
   struct wl_resource *bufferResource = createdBufferResource(params);
   ASSERT_NE(nullptr, bufferResource);

   create(params, 320, 240);
   createImmed(params, 902, 320, 240);

   ASSERT_EQ(2u, dmabuf_mock::errors().size());
   EXPECT_EQ(kErrAlreadyUsed, dmabuf_mock::errors()[0]);
   EXPECT_EQ(kErrAlreadyUsed, dmabuf_mock::errors()[1]);
   EXPECT_EQ(1, dmabuf_mock::createdCount());
   EXPECT_EQ(bufferResource, dmabuf_mock::lastResource());
   struct wl_ldb_buffer *buffer = WstLDBBufferGet(bufferResource);
   ASSERT_NE(nullptr, buffer);
   EXPECT_EQ(640, WstLDBBufferGetWidth(buffer));
   EXPECT_FALSE(isClosed(fd));
}

TEST_F(DmabufProtocolTest, UsedParams_AfterCreateImmed_RejectsReuseAndKeepsBufferFd)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd = openFd();
   int lateFd = openFd();
   ASSERT_GE(fd, 0);
   ASSERT_GE(lateFd, 0);
   add(params, fd, 0);
   createImmed(params, 901, 640, 480);
   ASSERT_TRUE(dmabuf_mock::errors().empty());
   struct wl_resource *bufferResource = createdBufferResource(params);
   ASSERT_NE(nullptr, bufferResource);

   add(params, lateFd, 1);
   create(params, 320, 240);
   createImmed(params, 902, 320, 240);

   ASSERT_EQ(3u, dmabuf_mock::errors().size());
   for (uint32_t error : dmabuf_mock::errors())
   {
      EXPECT_EQ(kErrAlreadyUsed, error);
   }
   EXPECT_EQ(0, dmabuf_mock::createdCount());
   EXPECT_EQ(0, dmabuf_mock::failedCount());
   EXPECT_EQ(bufferResource, dmabuf_mock::lastResource());
   EXPECT_TRUE(isClosed(lateFd));
   EXPECT_FALSE(isClosed(fd));
   struct wl_ldb_buffer *buffer = WstLDBBufferGet(bufferResource);
   ASSERT_NE(nullptr, buffer);
   EXPECT_EQ(640, WstLDBBufferGetWidth(buffer));
   EXPECT_EQ(fd, WstLDBBufferGetFd(buffer));

   destroy(params);
   EXPECT_FALSE(isClosed(fd));
   destroy(bufferResource);
   EXPECT_TRUE(isClosed(fd));
}

TEST_F(DmabufProtocolTest, FailedCreate_LeavesParamsUsed)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd = openFd();
   int lateFd = openFd();
   ASSERT_GE(fd, 0);
   ASSERT_GE(lateFd, 0);
   add(params, fd, 0);
   create(params, -1, 480);
   ASSERT_EQ(1u, dmabuf_mock::errors().size());
   ASSERT_TRUE(isClosed(fd));

   add(params, lateFd, 0);
   create(params, 640, 480);

   ASSERT_EQ(3u, dmabuf_mock::errors().size());
   EXPECT_EQ(kErrAlreadyUsed, dmabuf_mock::errors()[1]);
   EXPECT_EQ(kErrAlreadyUsed, dmabuf_mock::errors()[2]);
   EXPECT_TRUE(isClosed(lateFd));
   EXPECT_EQ(0, dmabuf_mock::createdCount());
}

//==============================================================================
// Ownership on destroy
//==============================================================================

TEST_F(DmabufProtocolTest, DestroyParamsBeforeCreate_ClosesAddedFds)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd0 = openFd();
   int fd1 = openFd();
   ASSERT_GE(fd0, 0);
   ASSERT_GE(fd1, 0);
   add(params, fd0, 0);
   add(params, fd1, 1);

   paramsImpl(params)->destroy(client, params);
   forget(params);

   EXPECT_TRUE(isClosed(fd0));
   EXPECT_TRUE(isClosed(fd1));
}

TEST_F(DmabufProtocolTest, DestroyParamsAfterCreate_KeepsFdsForTheBuffer)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd = openFd();
   ASSERT_GE(fd, 0);
   add(params, fd, 0);
   create(params, 640, 480);
   struct wl_resource *bufferResource = createdBufferResource(params);
   ASSERT_NE(nullptr, bufferResource);

   paramsImpl(params)->destroy(client, params);
   forget(params);

   EXPECT_FALSE(isClosed(fd));
   ASSERT_NE(nullptr, WstLDBBufferGet(bufferResource));

   destroy(bufferResource);
   EXPECT_TRUE(isClosed(fd));
}

TEST_F(DmabufProtocolTest, DestroyBufferBeforeParams_ClosesFdsOnce)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd = openFd();
   ASSERT_GE(fd, 0);
   add(params, fd, 0);
   create(params, 640, 480);
   struct wl_resource *bufferResource = createdBufferResource(params);
   ASSERT_NE(nullptr, bufferResource);

   destroy(bufferResource);
   EXPECT_TRUE(isClosed(fd));

   // The params object outlives the buffer and must not touch it again.
   destroy(params);
}

TEST_F(DmabufProtocolTest, BufferDestroyRequest_DestroysResourceAndClosesFds)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd = openFd();
   ASSERT_GE(fd, 0);
   add(params, fd, 0);
   create(params, 640, 480);
   struct wl_resource *bufferResource = createdBufferResource(params);
   ASSERT_NE(nullptr, bufferResource);

   linux_dmabuf_buffer_interface.destroy(client, bufferResource);
   forget(bufferResource);

   EXPECT_TRUE(isClosed(fd));
}

//==============================================================================
// Allocation failures
//==============================================================================

TEST_F(DmabufProtocolTest, Create_BufferResourceAllocationFails_SendsFailedAndClosesFds)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd = openFd();
   ASSERT_GE(fd, 0);
   add(params, fd, 0);

   dmabuf_mock::failResourceCreate(1);
   create(params, 640, 480);

   EXPECT_EQ(1, dmabuf_mock::resourceNoMemoryCount());
   EXPECT_EQ(1, dmabuf_mock::failedCount());
   EXPECT_EQ(0, dmabuf_mock::createdCount());
   EXPECT_TRUE(dmabuf_mock::errors().empty());
   EXPECT_EQ(nullptr, wl_resource_get_user_data(params));
   EXPECT_TRUE(isClosed(fd));
}

TEST_F(DmabufProtocolTest, CreateImmed_BufferResourceAllocationFails_PostsInvalidWlBuffer)
{
   struct wl_resource *params = newParams();
   ASSERT_NE(nullptr, params);
   int fd = openFd();
   ASSERT_GE(fd, 0);
   add(params, fd, 0);

   dmabuf_mock::failResourceCreate(1);
   createImmed(params, 903, 640, 480);

   EXPECT_EQ(1, dmabuf_mock::resourceNoMemoryCount());
   EXPECT_EQ(0, dmabuf_mock::failedCount());
   expectSingleError(kErrInvalidWlBuffer);
   EXPECT_EQ(nullptr, wl_resource_get_user_data(params));
   EXPECT_TRUE(isClosed(fd));
}

TEST_F(DmabufProtocolTest, CreateParams_ParamsResourceAllocationFails_PostsNoMemory)
{
   struct wl_resource *dmabuf = bind(3);
   ASSERT_NE(nullptr, dmabuf);

   dmabuf_mock::failResourceCreate(1);
   linux_dmabuf_interface.create_params(client, dmabuf, ++nextId);

   EXPECT_EQ(1, dmabuf_mock::resourceNoMemoryCount());
   EXPECT_EQ(dmabuf, dmabuf_mock::lastResource());
}

//==============================================================================
// Bind: version negotiation, formats and modifiers
//==============================================================================

TEST_F(DmabufProtocolTest, Bind_ClampsVersionToThree)
{
   struct wl_resource *newest = bind(5);
   struct wl_resource *oldest = bind(1);

   ASSERT_NE(nullptr, newest);
   ASSERT_NE(nullptr, oldest);
   EXPECT_EQ(3u, wl_resource_get_version(newest));
   EXPECT_EQ(1u, wl_resource_get_version(oldest));
   EXPECT_EQ(2, gBindCalls);
}

TEST_F(DmabufProtocolTest, Bind_ResourceAllocationFails_PostsClientNoMemory)
{
   dmabuf_mock::failResourceCreate(1);
   wstLDBBind(client, ldb, 3, ++nextId);

   EXPECT_EQ(1, dmabuf_mock::clientNoMemoryCount());
   EXPECT_EQ(0, gBindCalls);
   EXPECT_TRUE(dmabuf_mock::formats().empty());
}

TEST_F(DmabufProtocolTest, Bind_WithoutRenderer_AnnouncesBuiltInFormats)
{
   ASSERT_NE(nullptr, bind(3));

   std::vector<uint32_t> expected;
   expected.push_back(DRM_FORMAT_XRGB8888);
   expected.push_back(DRM_FORMAT_XBGR8888);
   expected.push_back(DRM_FORMAT_RGBX8888);
   expected.push_back(DRM_FORMAT_BGRX8888);
   expected.push_back(DRM_FORMAT_ARGB8888);
   expected.push_back(DRM_FORMAT_RGBA8888);
   expected.push_back(DRM_FORMAT_ABGR8888);
   expected.push_back(DRM_FORMAT_BGRA8888);
   EXPECT_EQ(expected, dmabuf_mock::formats());
   EXPECT_TRUE(dmabuf_mock::modifiers().empty());
}

TEST_F(DmabufProtocolTest, Bind_RendererWithoutFormats_FallsBackToBuiltInFormats)
{
   WstLDBSetRenderer(ldb, dmabuf_mock::renderer());

   ASSERT_NE(nullptr, bind(3));

   EXPECT_EQ(8u, dmabuf_mock::formats().size());
   EXPECT_TRUE(dmabuf_mock::modifiers().empty());
}

TEST_F(DmabufProtocolTest, Bind_Version3_ReportsEveryRendererModifier)
{
   std::vector<int> formats;
   formats.push_back(DRM_FORMAT_XRGB8888);
   formats.push_back(DRM_FORMAT_ARGB8888);
   dmabuf_mock::setRendererFormats(formats);
   std::vector<uint64_t> modifiers;
   modifiers.push_back(DRM_FORMAT_MOD_LINEAR);
   modifiers.push_back(kVendorModifier);
   dmabuf_mock::setRendererModifiers(DRM_FORMAT_XRGB8888, modifiers);
   WstLDBSetRenderer(ldb, dmabuf_mock::renderer());

   ASSERT_NE(nullptr, bind(3));

   // A format the renderer lists no modifier for is reported with the invalid modifier.
   const std::vector<DmabufMockModifierEvent> &events = dmabuf_mock::modifiers();
   ASSERT_EQ(3u, events.size());
   EXPECT_EQ((uint32_t)DRM_FORMAT_XRGB8888, events[0].format);
   EXPECT_EQ(0u, events[0].hi);
   EXPECT_EQ(0u, events[0].lo);
   EXPECT_EQ((uint32_t)DRM_FORMAT_XRGB8888, events[1].format);
   EXPECT_EQ(0x01000000u, events[1].hi);
   EXPECT_EQ(0x00000001u, events[1].lo);
   EXPECT_EQ((uint32_t)DRM_FORMAT_ARGB8888, events[2].format);
   EXPECT_EQ(0x00FFFFFFu, events[2].hi);
   EXPECT_EQ(0xFFFFFFFFu, events[2].lo);
   EXPECT_TRUE(dmabuf_mock::formats().empty());
}

TEST_F(DmabufProtocolTest, Bind_Version2_ReportsOnlyLinearAndUnqualifiedFormats)
{
   std::vector<int> formats;
   formats.push_back(DRM_FORMAT_XRGB8888);
   formats.push_back(DRM_FORMAT_ARGB8888);
   formats.push_back(DRM_FORMAT_NV12);
   dmabuf_mock::setRendererFormats(formats);
   std::vector<uint64_t> linearAndVendor;
   linearAndVendor.push_back(DRM_FORMAT_MOD_LINEAR);
   linearAndVendor.push_back(kVendorModifier);
   dmabuf_mock::setRendererModifiers(DRM_FORMAT_XRGB8888, linearAndVendor);
   std::vector<uint64_t> vendorOnly;
   vendorOnly.push_back(kVendorModifier);
   dmabuf_mock::setRendererModifiers(DRM_FORMAT_NV12, vendorOnly);
   WstLDBSetRenderer(ldb, dmabuf_mock::renderer());

   ASSERT_NE(nullptr, bind(2));

   // XRGB8888 is linear-capable, ARGB8888 lists no modifiers, NV12 is not linear.
   std::vector<uint32_t> expected;
   expected.push_back(DRM_FORMAT_XRGB8888);
   expected.push_back(DRM_FORMAT_ARGB8888);
   EXPECT_EQ(expected, dmabuf_mock::formats());
   EXPECT_TRUE(dmabuf_mock::modifiers().empty());
}
