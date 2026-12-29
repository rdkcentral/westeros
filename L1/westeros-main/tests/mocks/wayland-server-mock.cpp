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
/*
 * Wayland Server Mock Implementation
 * Copyright 2024 RDK Management
 */
#include "wayland-server.h"
#include "xdg-shell-server-protocol.h"
#include "wayland-server-mock-track.h"
#include <algorithm>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

namespace {
struct MockDisplayState {
    bool running;
    uint32_t serial;
    wl_event_loop *eventLoop;
    std::vector<wl_client *> clients;
};

struct MockEventLoopState {
    std::vector<wl_event_source *> sources;
};

std::map<wl_display *, MockDisplayState> g_displayState;
std::map<wl_event_loop *, MockEventLoopState> g_eventLoopState;
std::map<wl_client *, wl_display *> g_clientDisplays;
std::map<wl_global *, wl_display *> g_globalDisplays;

// Resource lifetime tracking. A resource is "live" from wl_resource_create
// until wl_resource_destroy. Destroying a resource that is not live (already
// destroyed, or never created here) is counted and otherwise ignored, so a
// stale-pointer destroy becomes a deterministic test failure rather than
// undefined behaviour.
std::map<wl_resource *, bool> g_liveResources;
std::map<const wl_interface *, int> g_destructorCallsByInterface;
int g_invalidResourceDestroyCount = 0;
int g_callbackSendDoneCount = 0;
std::map<wl_resource *, int> g_bufferReleaseCounts;
int g_invalidBufferReleaseCount = 0;
const wl_interface *g_failGlobalInterface = nullptr;
bool g_failEventSourceFd = false;
void (*g_displayRunHook)(wl_display *, void *) = nullptr;
void *g_displayRunData = nullptr;
std::vector<MockInputEvent> g_inputEvents;
std::vector<MockProtocolError> g_protocolErrors;
std::vector<MockXdgConfigure> g_xdgConfigures;
const wl_interface *g_failResourceInterface = nullptr;
int g_noMemoryCount = 0;
}

const std::vector<MockProtocolError>& mockProtocolErrors(void) {
    return g_protocolErrors;
}

const std::vector<MockXdgConfigure>& mockXdgConfigures(void) {
    return g_xdgConfigures;
}

wl_resource *mockResourceForId(wl_client *client, uint32_t id) {
    for (const auto &entry : g_liveResources) {
        if (entry.first->client == client && entry.first->id == id) return entry.first;
    }
    return nullptr;
}

void mockFailNextResourceCreate(const wl_interface *interface) {
    g_failResourceInterface = interface;
}

int mockNoMemoryCount(void) {
    return g_noMemoryCount;
}

const std::vector<MockInputEvent>& mockInputEvents(void) {
    return g_inputEvents;
}

void mockInputEventsReset(void) {
    g_inputEvents.clear();
}

void mockResourceTrackingReset(void) {
    g_destructorCallsByInterface.clear();
    g_invalidResourceDestroyCount = 0;
    g_callbackSendDoneCount = 0;
    g_bufferReleaseCounts.clear();
    g_invalidBufferReleaseCount = 0;
    g_failGlobalInterface = nullptr;
    g_failEventSourceFd = false;
    g_displayRunHook = nullptr;
    g_displayRunData = nullptr;
    mockInputEventsReset();
    g_protocolErrors.clear();
    g_xdgConfigures.clear();
    g_failResourceInterface = nullptr;
    g_noMemoryCount = 0;
}

int mockBufferReleaseCount(wl_resource *resource) {
    auto it = g_bufferReleaseCounts.find(resource);
    return it == g_bufferReleaseCounts.end() ? 0 : it->second;
}

int mockInvalidBufferReleaseCount(void) {
    return g_invalidBufferReleaseCount;
}

void mockFailNextGlobalCreate(const wl_interface *interface) {
    g_failGlobalInterface = interface;
}

void mockFailNextEventSourceFd(void) {
    g_failEventSourceFd = true;
}

void mockDisplayRunHook(void (*hook)(wl_display *, void *), void *data) {
    g_displayRunHook = hook;
    g_displayRunData = data;
}

bool mockResourceIsLive(wl_resource *resource) {
    return g_liveResources.find(resource) != g_liveResources.end();
}

int mockResourceLiveCountForClient(wl_client *client) {
    int count = 0;
    for (const auto &entry : g_liveResources) {
        if (entry.first->client == client) {
            ++count;
        }
    }
    return count;
}

int mockResourceDestructorCalls(const wl_interface *interface) {
    auto it = g_destructorCallsByInterface.find(interface);
    return it != g_destructorCallsByInterface.end() ? it->second : 0;
}

int mockResourceInvalidDestroyCount(void) {
    return g_invalidResourceDestroyCount;
}

int mockCallbackSendDoneCount(void) {
    return g_callbackSendDoneCount;
}

void mockClientDestroyResourcesInIdOrder(wl_client *client) {
    // libwayland's wl_client_destroy destroys a client's objects in ascending
    // object-id order. Re-scan after every destroy since destructors may
    // destroy other resources of the same client.
    for (;;) {
        wl_resource *lowest = nullptr;
        for (const auto &entry : g_liveResources) {
            wl_resource *resource = entry.first;
            if (resource->client == client && (!lowest || resource->id < lowest->id)) {
                lowest = resource;
            }
        }
        if (!lowest) {
            break;
        }
        wl_resource_destroy(lowest);
    }
}

// Display functions
wl_display* wl_display_create(void) {
    wl_display *display = new wl_display{};
    wl_event_loop *eventLoop = new wl_event_loop{};
    g_displayState[display] = { false, 0, eventLoop, {} };
    g_eventLoopState[eventLoop] = {};
    return display;
}

void wl_display_destroy(wl_display *display) {
    if (!display) return;

    for (auto it = g_globalDisplays.begin(); it != g_globalDisplays.end();) {
        if (it->second == display) {
            delete it->first;
            it = g_globalDisplays.erase(it);
        } else {
            ++it;
        }
    }
    auto displayIt = g_displayState.find(display);
    if (displayIt != g_displayState.end()) {
        for (auto client : displayIt->second.clients) {
            g_clientDisplays.erase(client);
            delete client;
        }

        wl_event_loop *eventLoop = displayIt->second.eventLoop;
        auto loopIt = g_eventLoopState.find(eventLoop);
        if (loopIt != g_eventLoopState.end()) {
            for (auto source : loopIt->second.sources) {
                delete source;
            }
            g_eventLoopState.erase(loopIt);
        }
        delete eventLoop;
        g_displayState.erase(displayIt);
    }

    delete display;
}

int wl_display_add_socket(wl_display *display, const char *name) {
    if (!display) return -1;
    (void)name; // Unused in mock
    return 0;
}

void wl_display_run(wl_display *display) {
    auto state = g_displayState.find(display);
    if (state != g_displayState.end()) {
        state->second.running = true;
        if (g_displayRunHook) {
            g_displayRunHook(display, g_displayRunData);
        }
    }
}

void wl_display_terminate(wl_display *display) {
    auto state = g_displayState.find(display);
    if (state != g_displayState.end()) {
        state->second.running = false;
    }
}

wl_event_loop* wl_display_get_event_loop(wl_display *display) {
    auto state = g_displayState.find(display);
    return state != g_displayState.end() ? state->second.eventLoop : nullptr;
}

void wl_display_flush_clients(wl_display *display) {
    (void)display; // Mock does nothing
}

uint32_t wl_display_get_serial(wl_display *display) {
    auto state = g_displayState.find(display);
    return state != g_displayState.end() ? state->second.serial : 0;
}

uint32_t wl_display_next_serial(wl_display *display) {
    auto state = g_displayState.find(display);
    return state != g_displayState.end() ? ++state->second.serial : 0;
}

// Resource functions
wl_resource* wl_resource_create(wl_client *client, const wl_interface *interface, int version, uint32_t id) {
    if (g_failResourceInterface && g_failResourceInterface == interface) {
        g_failResourceInterface = nullptr;
        return nullptr;
    }
    wl_resource *resource = new wl_resource{};
    g_bufferReleaseCounts.erase(resource);
    resource->client = client;
    resource->interface = interface;
    resource->version = version;
    resource->id = id;
    resource->data = nullptr;
    resource->destroy = nullptr;
    wl_list_init(&resource->destroy_signal);
    g_liveResources[resource] = true;
    return resource;
}

void wl_resource_destroy(wl_resource *resource) {
    if (!resource) return;
    auto live = g_liveResources.find(resource);
    if (live == g_liveResources.end()) {
        ++g_invalidResourceDestroyCount;
        return;
    }
    g_liveResources.erase(live);
    // As libwayland: notify destroy listeners before the destructor runs, each
    // listener unlinked and re-initialised first so it may remove itself again.
    while (resource->destroy_signal.next && !wl_list_empty(&resource->destroy_signal)) {
        wl_list *pos = resource->destroy_signal.next;
        wl_listener *listener;
        listener = wl_container_of(pos, listener, link);
        wl_list_remove(pos);
        wl_list_init(pos);
        if (listener->notify) {
            listener->notify(listener, resource);
        }
    }
    if (resource->destroy) {
        ++g_destructorCallsByInterface[resource->interface];
        resource->destroy(resource);
    }
    delete resource;
}

void wl_resource_set_implementation(wl_resource *resource, const void *implementation, void *data, void (*destroy)(wl_resource *resource)) {
    if (!resource) return;
    (void)implementation; // Not used in mock
    resource->data = data;
    resource->destroy = destroy;
}

void* wl_resource_get_user_data(wl_resource *resource) {
    return resource ? resource->data : nullptr;
}

void wl_resource_set_user_data(wl_resource *resource, void *data) {
    if (resource) {
        resource->data = data;
    }
}

wl_client* wl_resource_get_client(wl_resource *resource) {
    return resource ? resource->client : nullptr;
}

void wl_resource_post_event(wl_resource *resource, uint32_t opcode, ...) {
    if (mockResourceIsLive(resource) && resource->interface == &xdg_surface_interface && opcode == 0) {
        va_list args;
        va_start(args, opcode);
        uint32_t serial = va_arg(args, uint32_t);
        va_end(args);
        g_xdgConfigures.push_back({resource, serial});
    }
}

void wl_resource_post_error(wl_resource *resource, uint32_t code, const char *msg, ...) {
    (void)resource;
    (void)code;
    (void)msg;
    g_protocolErrors.push_back({resource, code});
}

// Client functions
void wl_client_flush(wl_client *client) {
    (void)client;
}

void wl_client_destroy(wl_client *client) {
    g_clientDisplays.erase(client);
    delete client;
}

wl_display* wl_client_get_display(wl_client *client) {
    auto state = g_clientDisplays.find(client);
    return state != g_clientDisplays.end() ? state->second : nullptr;
}

// Buffer server functions
void wl_buffer_send_release(wl_resource *resource) {
    if (!mockResourceIsLive(resource) || resource->interface != &wl_buffer_interface) {
        ++g_invalidBufferReleaseCount;
        return;
    }
    ++g_bufferReleaseCounts[resource];
}

// Signal functions
void wl_signal_init(wl_signal *signal) {
    if (!signal) return;
    wl_list_init(&signal->listener_list);
}

void wl_signal_add(wl_signal *signal, wl_listener *listener) {
    if (!signal || !listener) return;
    wl_list_insert(signal->listener_list.prev, &listener->link);
}

void wl_signal_emit(wl_signal *signal, void *data) {
    if (!signal) return;
    wl_listener *l, *next;
    wl_list_for_each_safe(l, next, &signal->listener_list, link) {
        if (l->notify) {
            l->notify(l, data);
        }
    }
}

// List functions
void wl_list_init(wl_list *list) {
    if (!list) return;
    list->prev = list;
    list->next = list;
}

void wl_list_insert(wl_list *list, wl_list *elm) {
    if (!list || !elm) return;
    elm->prev = list;
    elm->next = list->next;
    list->next = elm;
    elm->next->prev = elm;
}

void wl_list_remove(wl_list *elm) {
    if (!elm) return;
    elm->prev->next = elm->next;
    elm->next->prev = elm->prev;
    elm->next = nullptr;
    elm->prev = nullptr;
}

int wl_list_length(const wl_list *list) {
    if (!list) return 0;
    int count = 0;
    wl_list *e;
    for (e = list->next; e != list; e = e->next) {
        count++;
    }
    return count;
}

int wl_list_empty(const wl_list *list) {
    return !list || (list->next == list);
}

// Array functions
void wl_array_init(wl_array *array) {
    if (!array) return;
    array->size = 0;
    array->alloc = 0;
    array->data = nullptr;
}

void wl_array_release(wl_array *array) {
    if (!array) return;
    free(array->data);
    array->data = nullptr;
    array->size = 0;
    array->alloc = 0;
}

void* wl_array_add(wl_array *array, size_t size) {
    if (!array || size == 0) return nullptr;
    
    size_t new_size = array->size + size;
    if (new_size > array->alloc) {
        size_t new_alloc = (new_size + 15) & ~15; // Align to 16 bytes
        void *new_data = realloc(array->data, new_alloc);
        if (!new_data) return nullptr;
        array->data = new_data;
        array->alloc = new_alloc;
    }
    
    void *ptr = (char*)array->data + array->size;
    array->size = new_size;
    return ptr;
}

int wl_array_copy(wl_array *dest, wl_array *source) {
    if (!dest || !source) return -1;
    
    wl_array_release(dest);
    if (source->size == 0) return 0;
    
    dest->data = malloc(source->size);
    if (!dest->data) return -1;
    
    memcpy(dest->data, source->data, source->size);
    dest->size = source->size;
    dest->alloc = source->size;
    return 0;
}

// Event loop functions
wl_event_source* wl_event_loop_add_fd(wl_event_loop *loop, int fd, uint32_t mask, int (*func)(int fd, uint32_t mask, void *data), void *data) {
    if (g_failEventSourceFd) {
        g_failEventSourceFd = false;
        return nullptr;
    }
    (void)mask;
    auto state = g_eventLoopState.find(loop);
    if (state == g_eventLoopState.end()) return nullptr;
    
    wl_event_source *source = new wl_event_source{};
    source->type = 0;
    source->fd_data.fd = fd;
    source->fd_data.func = func;
    source->data = data;
    state->second.sources.push_back(source);
    return source;
}

wl_event_source* wl_event_loop_add_timer(wl_event_loop *loop, int (*func)(void *data), void *data) {
    auto state = g_eventLoopState.find(loop);
    if (state == g_eventLoopState.end()) return nullptr;
    
    wl_event_source *source = new wl_event_source{};
    source->type = 1;
    source->timer_data.func = func;
    source->timer_data.ms_delay = 0;
    source->data = data;
    state->second.sources.push_back(source);
    return source;
}

int wl_event_source_remove(wl_event_source *source) {
    if (!source) return -1;
    for (auto &entry : g_eventLoopState) {
        auto &sources = entry.second.sources;
        sources.erase(std::remove(sources.begin(), sources.end(), source), sources.end());
    }
    delete source;
    return 0;
}

int wl_event_source_timer_update(wl_event_source *source, int ms_delay) {
    if (!source || source->type != 1) return -1;
    source->timer_data.ms_delay = ms_delay;
    return 0;
}

void wl_event_loop_dispatch(wl_event_loop *loop, int timeout) {
    (void)loop;
    (void)timeout;
    // Mock does nothing
}

// SHM buffer mock structure
struct wl_shm_buffer {
    void *data;
    int32_t width;
    int32_t height;
    int32_t stride;
    uint32_t format;
};

wl_shm_buffer* wl_shm_buffer_get(wl_resource *resource) {
    (void)resource;
    return nullptr;
}

void wl_shm_buffer_begin_access(wl_shm_buffer *buffer) {
    (void)buffer;
}

void wl_shm_buffer_end_access(wl_shm_buffer *buffer) {
    (void)buffer;
}

void* wl_shm_buffer_get_data(wl_shm_buffer *buffer) {
    return buffer ? buffer->data : nullptr;
}

int32_t wl_shm_buffer_get_stride(wl_shm_buffer *buffer) {
    return buffer ? buffer->stride : 0;
}

uint32_t wl_shm_buffer_get_format(wl_shm_buffer *buffer) {
    return buffer ? buffer->format : 0;
}

int32_t wl_shm_buffer_get_width(wl_shm_buffer *buffer) {
    return buffer ? buffer->width : 0;
}

int32_t wl_shm_buffer_get_height(wl_shm_buffer *buffer) {
    return buffer ? buffer->height : 0;
}

// Global interface mocking
wl_global* wl_global_create(wl_display *display, const wl_interface *interface, int version, void *data, wl_global_bind_func_t bind) {
    if (g_failGlobalInterface == interface) {
        g_failGlobalInterface = nullptr;
        return nullptr;
    }
    (void)display;
    (void)version;
    wl_global *global = new wl_global{};
    global->interface = interface;
    global->data = data;
    global->bind = bind;
    g_globalDisplays[global] = display;
    return global;
}

void wl_global_destroy(wl_global *global) {
    g_globalDisplays.erase(global);
    if (global) delete global;
}

// Display functions
const char* wl_display_add_socket_auto(wl_display *display) {
    (void)display;
    return "wayland-0"; // Mock socket name
}

int wl_display_init_shm(wl_display *display) {
    (void)display;
    return 0; // Success
}

// Client functions
void wl_client_get_credentials(wl_client *client, pid_t *pid, uid_t *uid, gid_t *gid) {
    (void)client;
    if (pid) *pid = 1000;
    if (uid) *uid = 1000;
    if (gid) *gid = 1000;
}

void wl_client_add_destroy_listener(wl_client *client, wl_listener *listener) {
    (void)client;
    (void)listener;
}

// Resource functions
void wl_resource_add_destroy_listener(wl_resource *resource, wl_listener *listener) {
    if (!resource || !listener) return;
    if (!resource->destroy_signal.next) {
        wl_list_init(&resource->destroy_signal);
    }
    wl_list_insert(resource->destroy_signal.prev, &listener->link);
}

wl_list* wl_resource_get_link(wl_resource *resource) {
    return resource ? &resource->link : nullptr;
}

wl_resource* wl_resource_from_link(wl_list *link) {
    return link ? reinterpret_cast<wl_resource *>(
        reinterpret_cast<char *>(link) - offsetof(wl_resource, link)) : nullptr;
}

uint32_t wl_resource_get_id(wl_resource *resource) {
    return resource ? resource->id : 0;
}

uint32_t wl_resource_get_version(wl_resource *resource) {
    return resource ? resource->version : 0;
}

int wl_resource_instance_of(wl_resource *resource, const wl_interface *interface, const void *implementation) {
    (void)implementation;
    if (!resource || !interface) return 0;
    return resource->interface == interface;
}

void wl_resource_post_no_memory(wl_resource *resource) {
    (void)resource;
    ++g_noMemoryCount;
}

void wl_client_post_no_memory(wl_client *client) {
    (void)client;
    ++g_noMemoryCount;
}

// List manipulation functions
void wl_list_insert_list(wl_list *list, wl_list *other) {
    if (wl_list_empty(other)) return;
    other->next->prev = list;
    other->prev->next = list->next;
    list->next->prev = other->prev;
    list->next = other->next;
    // As in libwayland, the caller reinitializes the source head after splicing.
}

// Protocol interface declarations (these need to be defined somewhere)
extern "C" {
    // Wayland core interfaces
    const wl_interface wl_compositor_interface = { "wl_compositor", 4, 0, nullptr, 0, nullptr };
    const wl_interface wl_surface_interface = { "wl_surface", 4, 0, nullptr, 0, nullptr };
    const wl_interface wl_region_interface = { "wl_region", 1, 0, nullptr, 0, nullptr };
    const wl_interface wl_buffer_interface = { "wl_buffer", 1, 0, nullptr, 0, nullptr };
    const wl_interface wl_shm_interface = { "wl_shm", 1, 0, nullptr, 0, nullptr };
    const wl_interface wl_shm_pool_interface = { "wl_shm_pool", 1, 0, nullptr, 0, nullptr };
    const wl_interface wl_callback_interface = { "wl_callback", 1, 0, nullptr, 0, nullptr };
    const wl_interface wl_output_interface = { "wl_output", 3, 0, nullptr, 0, nullptr };
    const wl_interface wl_seat_interface = { "wl_seat", 7, 0, nullptr, 0, nullptr };
    const wl_interface wl_pointer_interface = { "wl_pointer", 7, 0, nullptr, 0, nullptr };
    const wl_interface wl_keyboard_interface = { "wl_keyboard", 7, 0, nullptr, 0, nullptr };
    const wl_interface wl_touch_interface = { "wl_touch", 7, 0, nullptr, 0, nullptr };
    const wl_interface wl_shell_interface = { "wl_shell", 1, 0, nullptr, 0, nullptr };
    const wl_interface wl_shell_surface_interface = { "wl_shell_surface", 1, 0, nullptr, 0, nullptr };
    const wl_interface xdg_wm_base_interface = { "xdg_wm_base", 3, 0, nullptr, 0, nullptr };
    const wl_interface xdg_surface_interface = { "xdg_surface", 3, 0, nullptr, 0, nullptr };
    const wl_interface xdg_toplevel_interface = { "xdg_toplevel", 3, 0, nullptr, 0, nullptr };
    const wl_interface xdg_popup_interface = { "xdg_popup", 3, 0, nullptr, 0, nullptr };
    const wl_interface xdg_positioner_interface = { "xdg_positioner", 3, 0, nullptr, 0, nullptr };
    const wl_interface wl_vpc_surface_interface = { "wl_vpc_surface", 1, 0, nullptr, 0, nullptr };
    const wl_interface wl_vpc_interface = { "wl_vpc", 1, 0, nullptr, 0, nullptr };
}

// Protocol send functions
extern "C" {

void wl_keyboard_send_keymap(wl_resource *resource, uint32_t format, int32_t fd, uint32_t size) {
    (void)resource; (void)format; (void)fd; (void)size;
}

void wl_keyboard_send_enter(wl_resource *resource, uint32_t serial, wl_resource *surface, wl_array *keys) {
    (void)resource; (void)serial; (void)surface; (void)keys;
    g_inputEvents.push_back({MockInputEventType::KeyboardEnter, resource, surface, {}});
}

void wl_keyboard_send_leave(wl_resource *resource, uint32_t serial, wl_resource *surface) {
    (void)resource; (void)serial; (void)surface;
    g_inputEvents.push_back({MockInputEventType::KeyboardLeave, resource, surface, {}});
}

void wl_keyboard_send_key(wl_resource *resource, uint32_t serial, uint32_t time, uint32_t key, uint32_t state) {
    (void)resource; (void)serial; (void)time; (void)key; (void)state;
    g_inputEvents.push_back({MockInputEventType::Key, resource, nullptr, {time, key, state}});
}

void wl_keyboard_send_modifiers(wl_resource *resource, uint32_t serial, uint32_t mods_depressed, uint32_t mods_latched, uint32_t mods_locked, uint32_t group) {
    (void)resource; (void)serial; (void)mods_depressed; (void)mods_latched; (void)mods_locked; (void)group;
    g_inputEvents.push_back({MockInputEventType::Modifiers, resource, nullptr,
                            {mods_depressed, mods_latched, mods_locked, group}});
}

void wl_keyboard_send_repeat_info(wl_resource *resource, int32_t rate, int32_t delay) {
    (void)resource; (void)rate; (void)delay;
}

void wl_pointer_send_enter(wl_resource *resource, uint32_t serial, wl_resource *surface, wl_fixed_t surface_x, wl_fixed_t surface_y) {
    (void)resource; (void)serial; (void)surface; (void)surface_x; (void)surface_y;
    g_inputEvents.push_back({MockInputEventType::PointerEnter, resource, surface, {surface_x, surface_y}});
}

void wl_pointer_send_leave(wl_resource *resource, uint32_t serial, wl_resource *surface) {
    (void)resource; (void)serial; (void)surface;
    g_inputEvents.push_back({MockInputEventType::PointerLeave, resource, surface, {}});
}

void wl_pointer_send_motion(wl_resource *resource, uint32_t time, wl_fixed_t surface_x, wl_fixed_t surface_y) {
    (void)resource; (void)time; (void)surface_x; (void)surface_y;
    g_inputEvents.push_back({MockInputEventType::PointerMotion, resource, nullptr, {time, surface_x, surface_y}});
}

void wl_pointer_send_button(wl_resource *resource, uint32_t serial, uint32_t time, uint32_t button, uint32_t state) {
    (void)resource; (void)serial; (void)time; (void)button; (void)state;
    g_inputEvents.push_back({MockInputEventType::PointerButton, resource, nullptr, {time, button, state}});
}

void wl_touch_send_down(wl_resource *resource, uint32_t serial, uint32_t time, wl_resource *surface, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)resource; (void)serial; (void)time; (void)surface; (void)id; (void)x; (void)y;
    g_inputEvents.push_back({MockInputEventType::TouchDown, resource, surface, {time, id, x, y}});
}

void wl_touch_send_up(wl_resource *resource, uint32_t serial, uint32_t time, int32_t id) {
    (void)resource; (void)serial; (void)time; (void)id;
    g_inputEvents.push_back({MockInputEventType::TouchUp, resource, nullptr, {time, id}});
}

void wl_touch_send_motion(wl_resource *resource, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)resource; (void)time; (void)id; (void)x; (void)y;
    g_inputEvents.push_back({MockInputEventType::TouchMotion, resource, nullptr, {time, id, x, y}});
}

void wl_touch_send_frame(wl_resource *resource) {
    (void)resource;
    g_inputEvents.push_back({MockInputEventType::TouchFrame, resource, nullptr, {}});
}

void wl_output_send_geometry(wl_resource *resource, int32_t x, int32_t y, int32_t physical_width, int32_t physical_height, int32_t subpixel, const char *make, const char *model, int32_t transform) {
    (void)resource; (void)x; (void)y; (void)physical_width; (void)physical_height; (void)subpixel; (void)make; (void)model; (void)transform;
}

void wl_output_send_mode(wl_resource *resource, uint32_t flags, int32_t width, int32_t height, int32_t refresh) {
    (void)resource; (void)flags; (void)width; (void)height; (void)refresh;
}

void wl_output_send_done(wl_resource *resource) {
    (void)resource;
}

void wl_output_send_scale(wl_resource *resource, int32_t factor) {
    (void)resource; (void)factor;
}

void wl_seat_send_capabilities(wl_resource *resource, uint32_t capabilities) {
    (void)resource; (void)capabilities;
}

void wl_seat_send_name(wl_resource *resource, const char *name) {
    (void)resource; (void)name;
}

void wl_shm_send_format(wl_resource *resource, uint32_t format) {
    (void)resource; (void)format;
}

void wl_callback_send_done(wl_resource *resource, uint32_t callback_data) {
    (void)callback_data;
    if (resource && mockResourceIsLive(resource)) {
        ++g_callbackSendDoneCount;
    }
}

}
