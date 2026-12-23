#include "linux-explicit-synchronization-unstable-v1-server-protocol.h"

/* buffer_release events recorded by the send functions in the protocol header */
static int mock_fenced_release_count = 0;
static int mock_immediate_release_count = 0;
static int mock_last_fence = -1;
static struct wl_resource *mock_last_event_resource = NULL;

void mock_expsync_record_fenced_release(struct wl_resource *resource, int32_t fence)
{
    ++mock_fenced_release_count;
    mock_last_fence = fence;
    mock_last_event_resource = resource;
}

void mock_expsync_record_immediate_release(struct wl_resource *resource)
{
    ++mock_immediate_release_count;
    mock_last_event_resource = resource;
}

void mock_expsync_events_reset(void)
{
    mock_fenced_release_count = 0;
    mock_immediate_release_count = 0;
    mock_last_fence = -1;
    mock_last_event_resource = NULL;
}

int mock_expsync_fenced_count(void)
{
    return mock_fenced_release_count;
}

int mock_expsync_immediate_count(void)
{
    return mock_immediate_release_count;
}

int mock_expsync_last_fence(void)
{
    return mock_last_fence;
}

struct wl_resource* mock_expsync_last_event_resource(void)
{
    return mock_last_event_resource;
}

/* Mock interface implementations */
const struct wl_interface zwp_linux_explicit_synchronization_v1_interface = {
    "zwp_linux_explicit_synchronization_v1", 2,
    0, NULL,
    0, NULL,
};

const struct wl_interface zwp_linux_surface_synchronization_v1_interface = {
    "zwp_linux_surface_synchronization_v1", 2,
    0, NULL,
    0, NULL,
};

const struct wl_interface zwp_linux_buffer_release_v1_interface = {
    "zwp_linux_buffer_release_v1", 1,
    0, NULL,
    0, NULL,
};
