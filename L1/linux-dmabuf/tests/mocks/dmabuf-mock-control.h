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
 * Test-only controls and observers for the linux-dmabuf L1 mocks
 * (wayland-server-mock.cpp and westeros-render-mock.cpp).
 */
#ifndef DMABUF_MOCK_CONTROL_H
#define DMABUF_MOCK_CONTROL_H

#include <stdint.h>
#include <vector>

#include "wayland-stubs.h"
#include "westeros-render.h"

struct DmabufMockModifierEvent
{
   uint32_t format;
   uint32_t hi;
   uint32_t lo;
};

namespace dmabuf_mock
{
   // Clear every recorded event, pending failure and renderer setting.
   void reset();

   // Simulate client disconnect before destroying the component; globals stay production-owned.
   void destroyResources();

   // Make the nth following wl_resource_create call (1 = the next one) return NULL.
   void failResourceCreate(int nth);

   // wl_resource_post_error calls since reset().
   const std::vector<uint32_t>& errors();
   // wl_resource_post_no_memory calls since reset().
   int resourceNoMemoryCount();
   // wl_client_post_no_memory calls since reset().
   int clientNoMemoryCount();

   // zwp_linux_buffer_params_v1 created/failed events since reset().
   int createdCount();
   int failedCount();

   // zwp_linux_dmabuf_v1 format/modifier events since reset().
   const std::vector<uint32_t>& formats();
   const std::vector<DmabufMockModifierEvent>& modifiers();

   // Most recent resource returned by wl_resource_create, NULL if none.
   struct wl_resource* lastResource();

   // Renderer whose supported dmabuf formats/modifiers are set below. Any other
   // renderer pointer reports no formats.
   WstRenderer* renderer();
   void setRendererFormats(const std::vector<int>& formats);
   void setRendererModifiers(int format, const std::vector<uint64_t>& modifiers);
   void resetRenderer();
}

#endif /* DMABUF_MOCK_CONTROL_H */
