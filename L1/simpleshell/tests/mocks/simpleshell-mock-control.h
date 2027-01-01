#ifndef SIMPLESHELL_MOCK_CONTROL_H
#define SIMPLESHELL_MOCK_CONTROL_H

#include "wayland-server.h"
#include <string>
#include <vector>

namespace simpleshell_mock {

struct Event {
    wl_resource *resource;
    uint32_t opcode;
    uint32_t surfaceId;
    wl_resource *surface;
    std::string name;
    std::vector<int64_t> values;
};

void reset();
// Simulate client disconnect before destroying the shell; globals stay production-owned.
void destroyResources();
void clearEvents();
const std::vector<Event>& events();
wl_resource* lastResource();
void failNextResourceCreate();
void failNextTimerCreate();
int clientNoMemoryCount();
void setTimeMillis(long long time);
int fireTimer(wl_display *display);
int timerDelay(wl_display *display);

}

#endif
