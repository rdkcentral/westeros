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
 * Test-only controls and observers for the simplebuffer L1 wayland mock
 * (wayland_mock.cpp).
 */
#ifndef SIMPLEBUFFER_MOCK_CONTROL_H
#define SIMPLEBUFFER_MOCK_CONTROL_H

#include <stdint.h>
#include <vector>

struct wl_resource;

struct SbMockEvent
{
   uint32_t opcode;
   uint32_t arg;
};

namespace sb_mock
{
   // Clear every recorded event and pending failure.
   void reset();

   // Simulate client disconnect before destroying the component; globals stay production-owned.
   void destroyResources();

   // Make the nth following wl_resource_create call (1 = the next one) return NULL.
   void failResourceCreate(int nth);

   // wl_resource_post_error codes since reset().
   const std::vector<uint32_t>& errors();
   // wl_resource_post_no_memory / wl_client_post_no_memory calls since reset().
   int resourceNoMemoryCount();
   int clientNoMemoryCount();

   // wl_resource_post_event calls since reset(); arg is the first argument,
   // only meaningful for events that carry a single uint32.
   const std::vector<SbMockEvent>& events();

   // Most recent resource returned by wl_resource_create, NULL if none.
   struct wl_resource* lastResource();
}

#endif /* SIMPLEBUFFER_MOCK_CONTROL_H */
