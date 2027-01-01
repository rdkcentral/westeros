/**
* If not stated otherwise in this file or this component's LICENSE
* file the following copyright and licenses apply:
*
* Copyright 2024 RDK Management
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
#ifdef UNIT_TEST
#include "wayland-stubs.h"
#else
#include "wayland-server.h"
#include "simplebuffer/protocol/simplebuffer-server-protocol.h"
#endif
#include <cstdlib>
#include <cstdio>
#include <cstdarg>
#include <map>
#include <vector>
#include <algorithm>
#include <unistd.h>
#include "simplebuffer-mock-control.h"

// Observation and fault-injection state, see simplebuffer-mock-control.h
static std::vector<uint32_t> g_errors;
static std::vector<SbMockEvent> g_events;
static int g_resourceNoMemory = 0;
static int g_clientNoMemory = 0;
static int g_failCreateCountdown = 0;
static struct wl_resource *g_lastResource = NULL;
static std::vector<struct wl_resource*> g_liveResources;
// Export protocol interface objects referenced by the implementation and tests.
extern "C" {
extern const struct wl_interface wl_sb_interface = {
    "wl_sb", 3, 0, NULL, 0, NULL,
};

extern const struct wl_interface wl_buffer_interface = {
    "wl_buffer", 1, 0, NULL, 0, NULL,
};
}

// Global state for mock implementation
static std::map<struct wl_display*, struct wl_event_loop*> g_display_loops;
static std::map<struct wl_event_loop*, std::vector<struct wl_event_source*>> g_loop_sources;
static std::map<struct wl_event_source*, wl_event_loop_timer_func_t> g_timer_callbacks;
static std::map<struct wl_event_source*, void*> g_timer_data;

// Mock Wayland server functions
struct wl_display* wl_display_create(void) {
    struct wl_display* display = (struct wl_display*)malloc(sizeof(struct wl_display));
    struct wl_event_loop* loop = (struct wl_event_loop*)malloc(sizeof(struct wl_event_loop));
    g_display_loops[display] = loop;
    return display;
}

void wl_display_destroy(struct wl_display *display) {
    if (display && g_display_loops.count(display)) {
        struct wl_event_loop* loop = g_display_loops[display];
        g_display_loops.erase(display);
        free(loop);
        free(display);
    }
}

struct wl_event_loop* wl_display_get_event_loop(struct wl_display *display) {
    if (display && g_display_loops.count(display)) {
        return g_display_loops[display];
    }
    return NULL;
}

struct wl_global* wl_global_create(struct wl_display *display, const struct wl_interface *interface, int version, void *data, wl_global_bind_func_t bind) {
    return (struct wl_global*)malloc(sizeof(struct wl_global));
}

void wl_global_destroy(struct wl_global *global) {
    if (global) {
        free(global);
    }
}

struct wl_resource* wl_resource_create(struct wl_client *client, const struct wl_interface *interface, int version, uint32_t id) {
    if (g_failCreateCountdown > 0 && --g_failCreateCountdown == 0) {
        return NULL;
    }
    struct wl_resource* resource = (struct wl_resource*)malloc(sizeof(struct wl_resource));
    if (resource) {
        resource->interface = interface;
        resource->implementation = NULL;
        resource->data = NULL;
        resource->destroy = NULL;
        resource->version = version;
        resource->id = id;
        g_lastResource = resource;
	g_liveResources.push_back(resource);
    }
    return resource;
}

void* wl_resource_get_user_data(struct wl_resource *resource) {
    if (resource) {
        return resource->data;
    }
    return NULL;
}

void wl_resource_set_user_data(struct wl_resource *resource, void *data) {
    if (resource) {
        resource->data = data;
    }
}

uint32_t wl_resource_get_version(struct wl_resource *resource) {
    return resource ? resource->version : 0;
}

void wl_resource_set_implementation(struct wl_resource *resource, const void *implementation, void *data, void (*destroy)(struct wl_resource *resource)) {
    if (resource) {
        resource->implementation = (void*)implementation;
        resource->data = data;
        resource->destroy = destroy;
    }
}

void wl_client_post_no_memory(struct wl_client *client) {
    ++g_clientNoMemory;
}

struct wl_event_source* wl_event_loop_add_timer(struct wl_event_loop *loop, wl_event_loop_timer_func_t func, void *data) {
    struct wl_event_source* source = (struct wl_event_source*)malloc(sizeof(struct wl_event_source));
    g_timer_callbacks[source] = func;
    g_timer_data[source] = data;
    if (loop) {
        g_loop_sources[loop].push_back(source);
    }
    return source;
}

int wl_event_source_timer_update(struct wl_event_source *source, int ms_delay) {
    // Mock implementation - just return success
    return 0;
}

int wl_event_source_remove(struct wl_event_source *source) {
    if (source) {
        g_timer_callbacks.erase(source);
        g_timer_data.erase(source);
        free(source);
    }
    return 0;
}

// Note: Interface definitions already defined at top of file (lines 12-24)

// Mock protocol functions
void wl_simple_shell_send_surface_created(struct wl_resource *resource, uint32_t surfaceId, const char *name) {
    // Mock implementation
}

void wl_simple_shell_send_surface_destroyed(struct wl_resource *resource, uint32_t surfaceId, const char *name) {
    // Mock implementation
}

void wl_simple_shell_send_surface_status(struct wl_resource *resource, uint32_t surfaceId, const char *name, uint32_t visible, int32_t x, int32_t y, int32_t width, int32_t height, wl_fixed_t opacity, wl_fixed_t zorder) {
    // Mock implementation
}

void wl_simple_shell_send_surface_id(struct wl_resource *resource, struct wl_resource *surface_resource, uint32_t surfaceId) {
    // Mock implementation
}

void wl_simple_shell_send_get_surfaces_done(struct wl_resource *resource) {
    // Mock implementation
}

// Simplebuffer protocol mock functions
void wl_resource_post_event(struct wl_resource *resource, uint32_t opcode, ...) {
    // Only the simplebuffer format event is posted; its single argument is a uint32.
    va_list args;
    va_start(args, opcode);
    SbMockEvent event = { opcode, va_arg(args, uint32_t) };
    va_end(args);
    g_events.push_back(event);
}

void wl_resource_post_error(struct wl_resource *resource, uint32_t code, const char *msg, ...) {
    g_errors.push_back(code);
}

void wl_resource_post_no_memory(struct wl_resource *resource) {
    // Mock implementation - resource out of memory error
    (void)resource;
    ++g_resourceNoMemory;
}

void wl_resource_destroy(struct wl_resource *resource) {
    if (resource) {
        auto it = std::find(g_liveResources.begin(), g_liveResources.end(), resource);
        if (it == g_liveResources.end()) {
            fprintf(stderr, "Destroying unknown or already destroyed Wayland resource\n");
            abort();
        }
        g_liveResources.erase(it);
        if (resource == g_lastResource) {
            g_lastResource = NULL;
        }
        if (resource->destroy) {
            resource->destroy(resource);
        }
        free(resource);
    }
}

int wl_resource_instance_of(struct wl_resource *resource, const struct wl_interface *interface, const void *implementation) {
    // Mock implementation - return 1 for success
    return 1;
}

// Test controls declared in simplebuffer-mock-control.h
namespace sb_mock {

void destroyResources() {
    while (!g_liveResources.empty()) {
        wl_resource_destroy(g_liveResources.back());
    }
}

void reset() {
    g_errors.clear();
    g_events.clear();
    g_resourceNoMemory = 0;
    g_clientNoMemory = 0;
    g_failCreateCountdown = 0;
    g_lastResource = NULL;
}

void failResourceCreate(int nth) {
    g_failCreateCountdown = nth;
}

const std::vector<uint32_t>& errors() {
    return g_errors;
}

int resourceNoMemoryCount() {
    return g_resourceNoMemory;
}

int clientNoMemoryCount() {
    return g_clientNoMemory;
}

const std::vector<SbMockEvent>& events() {
    return g_events;
}

struct wl_resource* lastResource() {
    return g_lastResource;
}

} // namespace sb_mock
