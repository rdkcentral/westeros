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
 * Test-only controls and observers for the linux-explicit-sync L1 mocks.
 */
#ifndef EXPSYNC_MOCK_CONTROL_H
#define EXPSYNC_MOCK_CONTROL_H

#include "wayland-stubs.h"

#ifdef __cplusplus
extern "C" {
#endif

/* wayland-stubs.c: protocol errors and out-of-memory reports */
void mock_reset_protocol_error(void);
int mock_get_protocol_error_code(void);
int mock_get_protocol_error_count(void);
int mock_get_no_memory_count(void);
void mock_reset_no_memory(void);
/* The nth following wl_resource_create call (1 = the next one) returns NULL. */
void mock_fail_resource_create(int nth);
/* Most recent resource returned by wl_resource_create, NULL if it was destroyed. */
struct wl_resource* mock_get_last_resource(void);

/* sync-file-stubs.c: descriptors closed by the code under test */
void mock_close_reset(void);
int mock_close_total(void);
int mock_close_count(int fd);
void mock_set_ioctl_failure(int should_fail);
void mock_set_num_fences(int num_fences);
int mock_create_fence_fd(void);

/* linux-explicit-synchronization-protocol.c: buffer_release events */
void mock_expsync_events_reset(void);
int mock_expsync_fenced_count(void);
int mock_expsync_immediate_count(void);
int mock_expsync_last_fence(void);
struct wl_resource* mock_expsync_last_event_resource(void);

#ifdef __cplusplus
}
#endif

#endif /* EXPSYNC_MOCK_CONTROL_H */
