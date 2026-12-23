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
 * Mock Implementations for Westeros Renderer Functions
 */

#include "westeros-render.h"
#include "dmabuf-mock-control.h"
#include <stdlib.h>
#include <string.h>
#include <map>
#include "drm_fourcc.h"

// The renderer the tests configure is a distinct object so that the arbitrary
// pointers the tests pass to WstLDBSetRenderer are never dereferenced.
struct _WstRenderer {
    int unused;
};

static struct _WstRenderer gMockRenderer;
static std::vector<int> gRendererFormats;
static std::map<int, std::vector<uint64_t> > gRendererModifiers;

// Results are malloc'd because the caller owns and frees them.
static void *dupArray(const void *src, size_t count, size_t elemSize)
{
    void *dst = NULL;
    if (count) {
        dst = malloc(count * elemSize);
        if (dst) {
            memcpy(dst, src, count * elemSize);
        }
    }
    return dst;
}

void WstRendererQueryDmabufFormats(WstRenderer *renderer, int **formats, int *numFormats)
{
    if (formats && numFormats) {
        *formats = NULL;
        *numFormats = 0;
        if (renderer == &gMockRenderer && !gRendererFormats.empty()) {
            *formats = (int*)dupArray(&gRendererFormats[0], gRendererFormats.size(), sizeof(int));
            *numFormats = *formats ? (int)gRendererFormats.size() : 0;
        }
    }
}

void WstRendererQueryDmabufModifiers(WstRenderer *renderer, int format,
                                     uint64_t **modifiers, int *numModifiers)
{
    if (modifiers && numModifiers) {
        *modifiers = NULL;
        *numModifiers = 0;
        if (renderer == &gMockRenderer) {
            std::map<int, std::vector<uint64_t> >::const_iterator it = gRendererModifiers.find(format);
            if (it != gRendererModifiers.end() && !it->second.empty()) {
                *modifiers = (uint64_t*)dupArray(&it->second[0], it->second.size(), sizeof(uint64_t));
                *numModifiers = *modifiers ? (int)it->second.size() : 0;
            }
        }
    }
}

namespace dmabuf_mock
{

WstRenderer* renderer()
{
    return &gMockRenderer;
}

void setRendererFormats(const std::vector<int>& formats)
{
    gRendererFormats = formats;
}

void setRendererModifiers(int format, const std::vector<uint64_t>& modifiers)
{
    gRendererModifiers[format] = modifiers;
}

void resetRenderer()
{
    gRendererFormats.clear();
    gRendererModifiers.clear();
}

} // namespace dmabuf_mock
