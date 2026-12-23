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
 * Test-only hooks into the wayland-server mock for checking resource lifetimes.
 */
#ifndef WESTEROS_L1_MAIN_WAYLAND_SERVER_MOCK_TRACK_H
#define WESTEROS_L1_MAIN_WAYLAND_SERVER_MOCK_TRACK_H

#include "wayland-server.h"
#include <vector>

enum class MockInputEventType {
    KeyboardEnter, KeyboardLeave, Key, Modifiers,
    PointerEnter, PointerLeave, PointerMotion, PointerButton,
    TouchDown, TouchUp, TouchMotion, TouchFrame
};

struct MockInputEvent {
    MockInputEventType type;
    struct wl_resource *resource;
    struct wl_resource *surface;
    // Protocol payload in argument order, excluding serial and surface.
    std::vector<int64_t> values;
};

const std::vector<MockInputEvent>& mockInputEvents(void);
void mockInputEventsReset(void);

struct MockProtocolError {
    struct wl_resource *resource;
    uint32_t code;
};
struct MockXdgConfigure {
    struct wl_resource *resource;
    uint32_t serial;
};
const std::vector<MockProtocolError>& mockProtocolErrors(void);
const std::vector<MockXdgConfigure>& mockXdgConfigures(void);
struct wl_resource *mockResourceForId(struct wl_client *client, uint32_t id);
void mockFailNextResourceCreate(const struct wl_interface *interface);
int mockNoMemoryCount(void);

// Reset the destructor, invalid-destroy and send_done counters. Live resource
// tracking is not reset.
void mockResourceTrackingReset(void);

// True between wl_resource_create and wl_resource_destroy.
bool mockResourceIsLive(struct wl_resource *resource);

// Number of live resources owned by client.
int mockResourceLiveCountForClient(struct wl_client *client);

// Number of times a resource destructor ran for resources of this interface.
int mockResourceDestructorCalls(const struct wl_interface *interface);

// Number of wl_resource_destroy calls on a resource that was not live
// (already destroyed, or never created by wl_resource_create).
int mockResourceInvalidDestroyCount(void);

// Number of wl_callback_send_done calls on live resources.
int mockCallbackSendDoneCount(void);

int mockBufferReleaseCount(struct wl_resource *resource);
int mockInvalidBufferReleaseCount(void);

// One-shot failures used to exercise compositor startup fallback paths.
void mockFailNextGlobalCreate(const struct wl_interface *interface);
void mockFailNextEventSourceFd(void);

// Runs synchronously from the mocked wl_display_run, instead of a real loop.
void mockDisplayRunHook(void (*hook)(struct wl_display *, void *), void *data);

// Destroy every live resource of client in ascending object-id order, the
// order libwayland's wl_client_destroy uses.
void mockClientDestroyResourcesInIdOrder(struct wl_client *client);

#endif /* WESTEROS_L1_MAIN_WAYLAND_SERVER_MOCK_TRACK_H */
