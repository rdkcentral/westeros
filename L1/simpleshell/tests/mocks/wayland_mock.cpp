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
#include "simpleshell/protocol/simpleshell-server-protocol.h"
#include "simplebuffer/protocol/simplebuffer-server-protocol.h"
#endif
#include <cstdlib>
#include <cstdio>
#include <cstdarg>
#include <map>
#include <vector>
#include <unistd.h>
#include <algorithm>
#include <stdexcept>
#include <sys/time.h>
#include "simpleshell-server-protocol.h"
#include "simpleshell-mock-control.h"

// Protocol interface definitions for tests
const struct wl_interface wl_simple_shell_interface = {
    "wl_simple_shell", 1, 0, NULL, 0, NULL,
};

const struct wl_interface wl_sb_interface = {
    "wl_sb", 1, 0, NULL, 0, NULL,
};

// Global state for mock implementation
static std::map<struct wl_display*, struct wl_event_loop*> g_display_loops;
static std::map<struct wl_event_loop*, std::vector<struct wl_event_source*>> g_loop_sources;
static std::map<struct wl_event_source*, wl_event_loop_timer_func_t> g_timer_callbacks;
static std::map<struct wl_event_source*, void*> g_timer_data;
static std::vector<simpleshell_mock::Event> g_events;
static wl_resource *g_lastResource = nullptr;
static std::vector<wl_resource*> g_liveResources;
static bool g_failResource = false;
static bool g_failTimer = false;
static int g_clientNoMemory = 0;
static bool g_useMockTime = false;
static long long g_timeMillis = 0;

namespace simpleshell_mock {
void destroyResources() {
    while (!g_liveResources.empty()) {
        wl_resource_destroy(g_liveResources.back());
    }
}
void reset() {
    g_events.clear();
    g_lastResource = nullptr;
    g_failResource = false;
    g_failTimer = false;
    g_clientNoMemory = 0;
    g_useMockTime = false;
}
void clearEvents() { g_events.clear(); }
const std::vector<Event>& events() { return g_events; }
wl_resource* lastResource() { return g_lastResource; }
void failNextResourceCreate() { g_failResource = true; }
void failNextTimerCreate() { g_failTimer = true; }
int clientNoMemoryCount() { return g_clientNoMemory; }
void setTimeMillis(long long time) {
    g_timeMillis = time;
    g_useMockTime = true;
}
static wl_event_source* timerFor(wl_display *display) {
    auto loop = g_display_loops.find(display);
    if (loop != g_display_loops.end()) {
        auto sources = g_loop_sources.find(loop->second);
        if (sources != g_loop_sources.end() && !sources->second.empty())
            return sources->second.front();
    }
    throw std::logic_error("SimpleShell mock has no timer for display");
}
int fireTimer(wl_display *display) {
    auto *timer = timerFor(display);
    return g_timer_callbacks.at(timer)(g_timer_data.at(timer));
}
int timerDelay(wl_display *display) {
    return timerFor(display)->timer_data.ms_delay;
}
}

extern "C" int __real_gettimeofday(struct timeval *tv, void *tz);
extern "C" int __wrap_gettimeofday(struct timeval *tv, void *tz) {
    if (!g_useMockTime) return __real_gettimeofday(tv, tz);
    tv->tv_sec = g_timeMillis / 1000;
    tv->tv_usec = (g_timeMillis % 1000) * 1000;
    return 0;
}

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
        g_loop_sources.erase(loop);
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
    g_lastResource = nullptr;
    if (g_failResource) {
        g_failResource = false;
        return nullptr;
    }
    struct wl_resource* resource = (struct wl_resource*)malloc(sizeof(struct wl_resource));
    if (resource) {
        resource->interface = interface;
        resource->implementation = NULL;
        resource->data = NULL;
        resource->destroy = NULL;
        resource->version = version;
        resource->id = id;
        resource->client = client;
	g_liveResources.push_back(resource);
    }
    g_lastResource = resource;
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
    if (g_failTimer) {
        g_failTimer = false;
        return nullptr;
    }
    struct wl_event_source* source = (struct wl_event_source*)calloc(1, sizeof(struct wl_event_source));
    if (!source) return nullptr;
    g_timer_callbacks[source] = func;
    g_timer_data[source] = data;
    if (loop) {
        g_loop_sources[loop].push_back(source);
    }
    return source;
}

int wl_event_source_timer_update(struct wl_event_source *source, int ms_delay) {
    source->timer_data.ms_delay = ms_delay;
    return 0;
}

int wl_event_source_remove(struct wl_event_source *source) {
    if (source) {
        g_timer_callbacks.erase(source);
        g_timer_data.erase(source);
        for (auto &entry : g_loop_sources) {
            auto &sources = entry.second;
            sources.erase(std::remove(sources.begin(), sources.end(), source), sources.end());
        }
        free(source);
    }
    return 0;
}

// Note: Interface definitions already defined at top of file (lines 12-17)

// Note: Event functions are defined as static inline in protocol headers
// No need to redefine them here

// Simplebuffer protocol mock functions
void wl_resource_post_event(struct wl_resource *resource, uint32_t opcode, ...) {
    if (resource->interface != &wl_simple_shell_interface) return;
    simpleshell_mock::Event event{resource, opcode, 0, nullptr, {}, {}};
    va_list args;
    va_start(args, opcode);
    switch (opcode) {
        case WL_SIMPLE_SHELL_SURFACE_ID:
            event.surface = va_arg(args, wl_resource*);
            event.surfaceId = va_arg(args, uint32_t);
            break;
        case WL_SIMPLE_SHELL_SURFACE_CREATED:
        case WL_SIMPLE_SHELL_SURFACE_DESTROYED:
        case WL_SIMPLE_SHELL_SURFACE_STATUS: {
            event.surfaceId = va_arg(args, uint32_t);
            const char *name = va_arg(args, const char*);
            event.name = name ? name : "";
            if (opcode == WL_SIMPLE_SHELL_SURFACE_STATUS) {
                event.values.push_back(va_arg(args, uint32_t));
                for (int i = 0; i < 6; ++i)
                    event.values.push_back(va_arg(args, int32_t));
            }
            break;
        }
        case WL_SIMPLE_SHELL_POPUP_DETAILS:
            event.surfaceId = va_arg(args, uint32_t);
            event.values.push_back(va_arg(args, uint32_t));
            event.values.push_back(va_arg(args, int32_t));
            break;
        case WL_SIMPLE_SHELL_GET_SURFACES_DONE:
            break;
        default:
            va_end(args);
            return;
    }
    va_end(args);
    g_events.push_back(event);
}

void wl_resource_post_error(struct wl_resource *resource, uint32_t code, const char *msg, ...) {
    // Mock implementation
}

void wl_resource_post_no_memory(struct wl_resource *resource) {
    // Mock implementation - resource out of memory error
    (void)resource;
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
            g_lastResource = nullptr;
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
