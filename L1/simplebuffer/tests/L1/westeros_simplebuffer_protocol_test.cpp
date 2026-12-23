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
 * L1 tests for the simplebuffer create requests.
 *
 * Every create request is dispatched through sb_interface, as a client reaches
 * it. The tests check which formats each request accepts, the protocol error
 * for the others, and who owns each file descriptor: a descriptor is closed by
 * the request when it is rejected and by the buffer's destructor otherwise,
 * never twice and never left open. The descriptors are real (/dev/null), so a
 * leak or a double close is visible.
 */
#include <gtest/gtest.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <algorithm>
#include <vector>

#include "wayland-server.h"
#include "simplebuffer/protocol/simplebuffer-server-protocol.h"
#include "westeros-simplebuffer.h"
#include "simplebuffer-mock-control.h"

extern void wstSBBind(struct wl_client *client, void *data, uint32_t version, uint32_t id);
extern const struct wl_buffer_interface bufferInterface;
extern const struct wl_sb_interface sb_interface;

namespace {

const uint32_t kErrInvalidFormat = WL_SB_ERROR_INVALID_FORMAT;

struct CallbackState
{
   int bindCalls;
   int referenceCalls;
   int releaseCalls;
   uint32_t lastNativeHandle;
   struct wl_resource *boundResource;
   std::vector<struct wl_sb_buffer*> released;
};

CallbackState gCb;

void onBind(void *userData, struct wl_client *client, struct wl_resource *resource)
{
   (void)userData;
   (void)client;
   ++gCb.bindCalls;
   gCb.boundResource = resource;
}

void onReference(void *userData, struct wl_client *client, uint32_t nativeHandle, struct wl_sb_buffer *buffer)
{
   (void)userData;
   (void)client;
   (void)buffer;
   ++gCb.referenceCalls;
   gCb.lastNativeHandle = nativeHandle;
}

void onRelease(void *userData, struct wl_sb_buffer *buffer)
{
   (void)userData;
   ++gCb.releaseCalls;
   gCb.released.push_back(buffer);
}

// True once the descriptor no longer refers to an open file.
bool isClosed(int fd)
{
   errno = 0;
   return (fcntl(fd, F_GETFD) == -1) && (errno == EBADF);
}

const uint32_t kSingleHandleFormats[] = {
   WL_SB_FORMAT_ARGB8888, WL_SB_FORMAT_XRGB8888, WL_SB_FORMAT_YUYV, WL_SB_FORMAT_RGB565
};

const uint32_t kPlanarFormats[] = {
   WL_SB_FORMAT_YUV410, WL_SB_FORMAT_YUV411, WL_SB_FORMAT_YUV420, WL_SB_FORMAT_YUV422,
   WL_SB_FORMAT_YUV444, WL_SB_FORMAT_NV12, WL_SB_FORMAT_NV16
};

} // namespace

class SimpleBufferProtocolTest : public ::testing::Test
{
protected:
   void SetUp() override
   {
      sb_mock::reset();
      gCb = CallbackState();

      display = wl_display_create();
      ASSERT_NE(nullptr, display);
      memset(&callbacks, 0, sizeof(callbacks));
      callbacks.bind = onBind;
      callbacks.reference_buffer = onReference;
      callbacks.release_buffer = onRelease;
      sb = WstSBInit(display, &callbacks, NULL);
      ASSERT_NE(nullptr, sb);

      client = reinterpret_cast<struct wl_client*>(0x1000);
      wstSBBind(client, sb, 3, 1);
      sbResource = gCb.boundResource;
      ASSERT_NE(nullptr, sbResource);
      bindEvents = sb_mock::events();
      sb_mock::reset();
   }

   void TearDown() override
   {
      while (!live.empty())
      {
         struct wl_resource *resource = live.back();
         live.pop_back();
         wl_resource_destroy(resource);
      }
      if (sbResource)
      {
         wl_resource_destroy(sbResource);
      }
      for (size_t i = 0; i < openedFds.size(); ++i)
      {
         if (!isClosed(openedFds[i]))
         {
            close(openedFds[i]);
         }
      }
      WstSBUninit(sb);
      wl_display_destroy(display);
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

   void forget(struct wl_resource *resource)
   {
      live.erase(std::remove(live.begin(), live.end(), resource), live.end());
   }

   // The wl_buffer the last successful create request made, NULL if it made none.
   struct wl_resource* createdBuffer()
   {
      struct wl_resource *buffer = sb_mock::lastResource();
      if (buffer)
      {
         live.push_back(buffer);
      }
      return buffer;
   }

   // wl_buffer.destroy as the client sends it
   void destroyBuffer(struct wl_resource *buffer)
   {
      forget(buffer);
      bufferInterface.destroy(client, buffer);
   }

   void expectInvalidFormatOnly()
   {
      ASSERT_EQ(1u, sb_mock::errors().size());
      EXPECT_EQ(kErrInvalidFormat, sb_mock::errors()[0]);
      EXPECT_EQ(0, gCb.referenceCalls);
      EXPECT_EQ(nullptr, sb_mock::lastResource());
   }

   void createBuffer(uint32_t id, uint32_t nativeHandle, uint32_t format)
   {
      sb_interface.create_buffer(client, sbResource, id, nativeHandle, 640, 480, 2560, format);
   }

   void createPlanar(uint32_t id, uint32_t nativeHandle, uint32_t format)
   {
      sb_interface.create_planar_buffer(client, sbResource, id, nativeHandle, 640, 480, format,
                                        0, 4096, 8192, 640, 320, 160);
   }

   void createPlanarFd(uint32_t id, int fd, uint32_t format)
   {
      sb_interface.create_planar_buffer_fd(client, sbResource, id, fd, 640, 480, format,
                                           0, 4096, 8192, 640, 320, 160);
   }

   void createPlanarFd2(uint32_t id, int fd0, int fd1, int fd2, uint32_t format)
   {
      sb_interface.create_planar_buffer_fd2(client, sbResource, id, fd0, fd1, fd2, 640, 480, format,
                                            0, 4096, 8192, 640, 320, 160);
   }

   struct wl_display *display = NULL;
   struct wl_sb *sb = NULL;
   struct wayland_sb_callbacks callbacks;
   struct wl_client *client = NULL;
   struct wl_resource *sbResource = NULL;
   std::vector<SbMockEvent> bindEvents;
   std::vector<struct wl_resource*> live;
   std::vector<int> openedFds;
};

//==============================================================================
// Bind
//==============================================================================

TEST_F(SimpleBufferProtocolTest, Bind_AnnouncesArgb8888)
{
   EXPECT_EQ(1, gCb.bindCalls);
   EXPECT_EQ(3u, wl_resource_get_version(sbResource));
   ASSERT_EQ(1u, bindEvents.size());
   EXPECT_EQ((uint32_t)WL_SB_FORMAT, bindEvents[0].opcode);
   EXPECT_EQ((uint32_t)WL_SB_FORMAT_ARGB8888, bindEvents[0].arg);
}

TEST_F(SimpleBufferProtocolTest, Bind_ClampsVersionToThree)
{
   wstSBBind(client, sb, 7, 2);
   struct wl_resource *newest = gCb.boundResource;
   wstSBBind(client, sb, 2, 3);
   struct wl_resource *older = gCb.boundResource;
   live.push_back(newest);
   live.push_back(older);

   EXPECT_EQ(3u, wl_resource_get_version(newest));
   EXPECT_EQ(2u, wl_resource_get_version(older));
}

TEST_F(SimpleBufferProtocolTest, Bind_ResourceAllocationFails_PostsClientNoMemory)
{
   const int bindsBefore = gCb.bindCalls;
   sb_mock::failResourceCreate(1);

   wstSBBind(client, sb, 3, 2);

   EXPECT_EQ(1, sb_mock::clientNoMemoryCount());
   EXPECT_EQ(bindsBefore, gCb.bindCalls);
   EXPECT_TRUE(sb_mock::events().empty());
}

//==============================================================================
// create_buffer
//==============================================================================

class CreateBufferFormatTest : public SimpleBufferProtocolTest,
                               public ::testing::WithParamInterface<uint32_t>
{
};

TEST_P(CreateBufferFormatTest, AcceptsSingleHandleFormat)
{
   createBuffer(5, 0xABCD, GetParam());

   EXPECT_TRUE(sb_mock::errors().empty());
   EXPECT_EQ(1, gCb.referenceCalls);
   EXPECT_EQ(0xABCDu, gCb.lastNativeHandle);
   struct wl_resource *bufferResource = createdBuffer();
   ASSERT_NE(nullptr, bufferResource);
   EXPECT_EQ(5u, bufferResource->id);

   struct wl_sb_buffer *buffer = WstSBBufferGet(bufferResource);
   ASSERT_NE(nullptr, buffer);
   EXPECT_EQ(640, WstSBBufferGetWidth(buffer));
   EXPECT_EQ(480, WstSBBufferGetHeight(buffer));
   EXPECT_EQ(GetParam(), WstSBBufferGetFormat(buffer));
   EXPECT_EQ(2560, WstSBBufferGetStride(buffer));
   EXPECT_EQ(0xABCDu, buffer->native_handle);
   for (int plane = 0; plane < 3; ++plane)
   {
      EXPECT_EQ(-1, WstSBBufferGetPlaneFd(buffer, plane));
   }

   struct wl_sb_buffer *created = buffer;
   destroyBuffer(bufferResource);
   EXPECT_EQ(1, gCb.releaseCalls);
   ASSERT_EQ(1u, gCb.released.size());
   EXPECT_EQ(created, gCb.released[0]);
}

INSTANTIATE_TEST_SUITE_P(SingleHandleFormats, CreateBufferFormatTest,
                         ::testing::ValuesIn(kSingleHandleFormats));

class RejectedCreateBufferFormatTest : public SimpleBufferProtocolTest,
                                       public ::testing::WithParamInterface<uint32_t>
{
};

TEST_P(RejectedCreateBufferFormatTest, PostsInvalidFormatAndCreatesNothing)
{
   createBuffer(5, 0xABCD, GetParam());

   expectInvalidFormatOnly();
}

INSTANTIATE_TEST_SUITE_P(PlanarAndUnknownFormats, RejectedCreateBufferFormatTest,
                         ::testing::Values((uint32_t)WL_SB_FORMAT_NV12, (uint32_t)WL_SB_FORMAT_YUV420,
                                           (uint32_t)WL_SB_FORMAT_ARGB4444, (uint32_t)0,
                                           (uint32_t)0xFFFFFFFFu));

//==============================================================================
// create_planar_buffer
//==============================================================================

class CreatePlanarFormatTest : public SimpleBufferProtocolTest,
                               public ::testing::WithParamInterface<uint32_t>
{
};

TEST_P(CreatePlanarFormatTest, AcceptsPlanarFormatAndKeepsPlaneLayout)
{
   createPlanar(6, 0x1234, GetParam());

   EXPECT_TRUE(sb_mock::errors().empty());
   EXPECT_EQ(1, gCb.referenceCalls);
   EXPECT_EQ(0x1234u, gCb.lastNativeHandle);
   struct wl_resource *bufferResource = createdBuffer();
   ASSERT_NE(nullptr, bufferResource);
   struct wl_sb_buffer *buffer = WstSBBufferGet(bufferResource);
   ASSERT_NE(nullptr, buffer);
   EXPECT_EQ(GetParam(), WstSBBufferGetFormat(buffer));

   const int32_t offsets[3] = { 0, 4096, 8192 };
   const int32_t strides[3] = { 640, 320, 160 };
   for (int plane = 0; plane < 3; ++plane)
   {
      int32_t offset = -1;
      int32_t stride = -1;
      WstSBBufferGetPlaneOffsetAndStride(buffer, plane, &offset, &stride);
      EXPECT_EQ(offsets[plane], offset);
      EXPECT_EQ(strides[plane], stride);
      EXPECT_EQ(-1, WstSBBufferGetPlaneFd(buffer, plane));
   }

   destroyBuffer(bufferResource);
   EXPECT_EQ(1, gCb.releaseCalls);
}

INSTANTIATE_TEST_SUITE_P(PlanarFormats, CreatePlanarFormatTest, ::testing::ValuesIn(kPlanarFormats));

class RejectedPlanarFormatTest : public SimpleBufferProtocolTest,
                                 public ::testing::WithParamInterface<uint32_t>
{
};

TEST_P(RejectedPlanarFormatTest, PostsInvalidFormatAndCreatesNothing)
{
   createPlanar(6, 0x1234, GetParam());

   expectInvalidFormatOnly();
}

INSTANTIATE_TEST_SUITE_P(SingleHandleAndUnknownFormats, RejectedPlanarFormatTest,
                         ::testing::Values((uint32_t)WL_SB_FORMAT_ARGB8888, (uint32_t)WL_SB_FORMAT_YUYV,
                                           (uint32_t)WL_SB_FORMAT_NV21, (uint32_t)WL_SB_FORMAT_NV61,
                                           (uint32_t)0));

//==============================================================================
// create_planar_buffer_fd
//==============================================================================

class CreatePlanarFdFormatTest : public SimpleBufferProtocolTest,
                                 public ::testing::WithParamInterface<uint32_t>
{
};

TEST_P(CreatePlanarFdFormatTest, TakesOwnershipOfTheFdUntilTheBufferIsDestroyed)
{
   int fd = openFd();
   ASSERT_GE(fd, 0);

   createPlanarFd(7, fd, GetParam());

   EXPECT_TRUE(sb_mock::errors().empty());
   EXPECT_EQ(1, gCb.referenceCalls);
   EXPECT_EQ(0u, gCb.lastNativeHandle);
   struct wl_resource *bufferResource = createdBuffer();
   ASSERT_NE(nullptr, bufferResource);
   struct wl_sb_buffer *buffer = WstSBBufferGet(bufferResource);
   ASSERT_NE(nullptr, buffer);
   EXPECT_EQ(fd, WstSBBufferGetFd(buffer));
   EXPECT_EQ(-1, WstSBBufferGetPlaneFd(buffer, 1));
   EXPECT_EQ(-1, WstSBBufferGetPlaneFd(buffer, 2));
   EXPECT_FALSE(isClosed(fd));

   destroyBuffer(bufferResource);

   EXPECT_TRUE(isClosed(fd));
   EXPECT_EQ(1, gCb.releaseCalls);
}

INSTANTIATE_TEST_SUITE_P(AllSupportedFormats, CreatePlanarFdFormatTest,
                         ::testing::Values((uint32_t)WL_SB_FORMAT_ARGB8888, (uint32_t)WL_SB_FORMAT_XRGB8888,
                                           (uint32_t)WL_SB_FORMAT_YUYV, (uint32_t)WL_SB_FORMAT_RGB565,
                                           (uint32_t)WL_SB_FORMAT_YUV410, (uint32_t)WL_SB_FORMAT_YUV411,
                                           (uint32_t)WL_SB_FORMAT_YUV420, (uint32_t)WL_SB_FORMAT_YUV422,
                                           (uint32_t)WL_SB_FORMAT_YUV444, (uint32_t)WL_SB_FORMAT_NV12,
                                           (uint32_t)WL_SB_FORMAT_NV16));

class RejectedPlanarFdFormatTest : public SimpleBufferProtocolTest,
                                   public ::testing::WithParamInterface<uint32_t>
{
};

TEST_P(RejectedPlanarFdFormatTest, ClosesTheFdAndPostsInvalidFormat)
{
   int fd = openFd();
   ASSERT_GE(fd, 0);

   createPlanarFd(7, fd, GetParam());

   expectInvalidFormatOnly();
   EXPECT_TRUE(isClosed(fd));
}

INSTANTIATE_TEST_SUITE_P(FormatsOnlyFd2Supports, RejectedPlanarFdFormatTest,
                         ::testing::Values((uint32_t)WL_SB_FORMAT_NV21, (uint32_t)WL_SB_FORMAT_NV61,
                                           (uint32_t)WL_SB_FORMAT_YVU420, (uint32_t)0xDEADu));

TEST_F(SimpleBufferProtocolTest, CreatePlanarBufferFd_NegativeFd_IsAcceptedAndNothingIsClosed)
{
   createPlanarFd(7, -1, WL_SB_FORMAT_NV12);

   EXPECT_TRUE(sb_mock::errors().empty());
   struct wl_resource *bufferResource = createdBuffer();
   ASSERT_NE(nullptr, bufferResource);
   EXPECT_EQ(-1, WstSBBufferGetFd(WstSBBufferGet(bufferResource)));
   destroyBuffer(bufferResource);
   EXPECT_EQ(1, gCb.releaseCalls);
}

//==============================================================================
// create_planar_buffer_fd2
//==============================================================================

class CreatePlanarFd2FormatTest : public SimpleBufferProtocolTest,
                                  public ::testing::WithParamInterface<uint32_t>
{
};

TEST_P(CreatePlanarFd2FormatTest, TakesOwnershipOfEveryFdUntilTheBufferIsDestroyed)
{
   int fd0 = openFd();
   int fd1 = openFd();
   int fd2 = openFd();
   ASSERT_GE(fd0, 0);
   ASSERT_GE(fd1, 0);
   ASSERT_GE(fd2, 0);

   createPlanarFd2(8, fd0, fd1, fd2, GetParam());

   EXPECT_TRUE(sb_mock::errors().empty());
   EXPECT_EQ(1, gCb.referenceCalls);
   struct wl_resource *bufferResource = createdBuffer();
   ASSERT_NE(nullptr, bufferResource);
   struct wl_sb_buffer *buffer = WstSBBufferGet(bufferResource);
   ASSERT_NE(nullptr, buffer);
   EXPECT_EQ(fd0, WstSBBufferGetPlaneFd(buffer, 0));
   EXPECT_EQ(fd1, WstSBBufferGetPlaneFd(buffer, 1));
   EXPECT_EQ(fd2, WstSBBufferGetPlaneFd(buffer, 2));
   EXPECT_FALSE(isClosed(fd0));
   EXPECT_FALSE(isClosed(fd1));
   EXPECT_FALSE(isClosed(fd2));

   destroyBuffer(bufferResource);

   EXPECT_TRUE(isClosed(fd0));
   EXPECT_TRUE(isClosed(fd1));
   EXPECT_TRUE(isClosed(fd2));
   EXPECT_EQ(1, gCb.releaseCalls);
}

INSTANTIATE_TEST_SUITE_P(AllSupportedFormats, CreatePlanarFd2FormatTest,
                         ::testing::Values((uint32_t)WL_SB_FORMAT_ARGB8888, (uint32_t)WL_SB_FORMAT_RGB565,
                                           (uint32_t)WL_SB_FORMAT_YUV420, (uint32_t)WL_SB_FORMAT_YUV444,
                                           (uint32_t)WL_SB_FORMAT_NV12, (uint32_t)WL_SB_FORMAT_NV21,
                                           (uint32_t)WL_SB_FORMAT_NV16, (uint32_t)WL_SB_FORMAT_NV61));

class RejectedPlanarFd2FormatTest : public SimpleBufferProtocolTest,
                                    public ::testing::WithParamInterface<uint32_t>
{
};

TEST_P(RejectedPlanarFd2FormatTest, ClosesEveryFdAndPostsInvalidFormat)
{
   int fd0 = openFd();
   int fd1 = openFd();
   int fd2 = openFd();
   ASSERT_GE(fd0, 0);
   ASSERT_GE(fd1, 0);
   ASSERT_GE(fd2, 0);

   createPlanarFd2(8, fd0, fd1, fd2, GetParam());

   expectInvalidFormatOnly();
   EXPECT_TRUE(isClosed(fd0));
   EXPECT_TRUE(isClosed(fd1));
   EXPECT_TRUE(isClosed(fd2));
}

INSTANTIATE_TEST_SUITE_P(UnsupportedFormats, RejectedPlanarFd2FormatTest,
                         ::testing::Values((uint32_t)WL_SB_FORMAT_YVU420, (uint32_t)WL_SB_FORMAT_AYUV,
                                           (uint32_t)0xDEADu));

TEST_F(SimpleBufferProtocolTest, CreatePlanarBufferFd2_InvalidFormatWithUnusedPlanes_ClosesOnlyTheOpenFds)
{
   int fd0 = openFd();
   int fd1 = openFd();
   ASSERT_GE(fd0, 0);
   ASSERT_GE(fd1, 0);

   createPlanarFd2(8, fd0, -1, fd1, 0xDEADu);

   expectInvalidFormatOnly();
   EXPECT_TRUE(isClosed(fd0));
   EXPECT_TRUE(isClosed(fd1));
}

//==============================================================================
// Failure and teardown ordering
//==============================================================================

TEST_F(SimpleBufferProtocolTest, CreatePlanarBufferFd2_BufferResourceAllocationFails_ClosesEveryFd)
{
   int fd0 = openFd();
   int fd1 = openFd();
   int fd2 = openFd();
   ASSERT_GE(fd0, 0);
   ASSERT_GE(fd1, 0);
   ASSERT_GE(fd2, 0);

   sb_mock::failResourceCreate(1);
   createPlanarFd2(8, fd0, fd1, fd2, WL_SB_FORMAT_YUV420);

   EXPECT_EQ(1, sb_mock::resourceNoMemoryCount());
   EXPECT_TRUE(sb_mock::errors().empty());
   EXPECT_EQ(nullptr, sb_mock::lastResource());
   EXPECT_EQ(0, gCb.releaseCalls);
   EXPECT_TRUE(isClosed(fd0));
   EXPECT_TRUE(isClosed(fd1));
   EXPECT_TRUE(isClosed(fd2));
}

TEST_F(SimpleBufferProtocolTest, CreateBuffer_BufferResourceAllocationFails_PostsNoMemory)
{
   sb_mock::failResourceCreate(1);

   createBuffer(5, 0xABCD, WL_SB_FORMAT_ARGB8888);

   EXPECT_EQ(1, sb_mock::resourceNoMemoryCount());
   EXPECT_TRUE(sb_mock::errors().empty());
   EXPECT_EQ(nullptr, sb_mock::lastResource());
}

TEST_F(SimpleBufferProtocolTest, CreatePlanarBuffer_BufferResourceAllocationFails_PostsNoMemory)
{
   sb_mock::failResourceCreate(1);

   createPlanar(7, 0xABCD, WL_SB_FORMAT_YUV420);

   EXPECT_EQ(1, sb_mock::resourceNoMemoryCount());
   EXPECT_TRUE(sb_mock::errors().empty());
   EXPECT_EQ(nullptr, sb_mock::lastResource());
   EXPECT_EQ(0, gCb.releaseCalls);
}

TEST_F(SimpleBufferProtocolTest, CreatePlanarBufferFd_BufferResourceAllocationFails_ClosesOnlyTransferredFd)
{
   int transferredFd = openFd();
   int unrelatedFd = openFd();
   ASSERT_GE(transferredFd, 0);
   ASSERT_GE(unrelatedFd, 0);
   sb_mock::failResourceCreate(1);

   createPlanarFd(7, transferredFd, WL_SB_FORMAT_NV12);

   EXPECT_EQ(1, sb_mock::resourceNoMemoryCount());
   EXPECT_TRUE(sb_mock::errors().empty());
   EXPECT_EQ(nullptr, sb_mock::lastResource());
   EXPECT_EQ(0, gCb.releaseCalls);
   EXPECT_TRUE(isClosed(transferredFd));
   EXPECT_FALSE(isClosed(unrelatedFd));
}

TEST_F(SimpleBufferProtocolTest, DestroyWithoutUse_ReleasesOnceAndKeepsOtherBuffersFds)
{
   int fdA = openFd();
   int fdB = openFd();
   ASSERT_GE(fdA, 0);
   ASSERT_GE(fdB, 0);
   createPlanarFd(10, fdA, WL_SB_FORMAT_ARGB8888);
   struct wl_resource *bufferA = createdBuffer();
   createPlanarFd(11, fdB, WL_SB_FORMAT_ARGB8888);
   struct wl_resource *bufferB = createdBuffer();
   ASSERT_NE(nullptr, bufferA);
   ASSERT_NE(nullptr, bufferB);
   ASSERT_NE(bufferA, bufferB);

   destroyBuffer(bufferA);

   EXPECT_TRUE(isClosed(fdA));
   EXPECT_FALSE(isClosed(fdB));
   EXPECT_EQ(1, gCb.releaseCalls);
   EXPECT_NE(nullptr, WstSBBufferGet(bufferB));
}

TEST_F(SimpleBufferProtocolTest, SimpleBufferResourceDestroyedFirst_BufferStillReleases)
{
   int fd = openFd();
   ASSERT_GE(fd, 0);
   createPlanarFd(10, fd, WL_SB_FORMAT_NV12);
   struct wl_resource *bufferResource = createdBuffer();
   ASSERT_NE(nullptr, bufferResource);

   wl_resource_destroy(sbResource);
   sbResource = NULL;
   destroyBuffer(bufferResource);

   EXPECT_EQ(1, gCb.releaseCalls);
   EXPECT_TRUE(isClosed(fd));
}
