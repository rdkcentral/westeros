/*
 * If not stated otherwise in this file or this component's LICENSE file the
 * following copyright and licenses apply:
 *
 * Copyright 2018 RDK Management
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
 */
#ifndef _WESTEROS_VERSION_H
#define _WESTEROS_VERSION_H

#define WESTEROS_VERSION_MAJOR 2
#define WESTEROS_VERSION_MINOR 1
#define WESTEROS_VERSION_PATCH 5
#define WESTEROS_VERSION_HOTFIX 1
#define WESTEROS_VERSION WESTEROS_VERSION_MAJOR, WESTEROS_VERSION_MINOR, WESTEROS_VERSION_PATCH
#define WESTEROS_VERSION_FMT "%d.%d.%d"
#define WESTEROS_STRINGIFY_IMPL(x) #x
#define WESTEROS_STRINGIFY(x) WESTEROS_STRINGIFY_IMPL(x)
#if WESTEROS_VERSION_HOTFIX != 0
#define WESTEROS_VERSION_HOTFIX_SUFFIX "." WESTEROS_STRINGIFY(WESTEROS_VERSION_HOTFIX)
#else
#define WESTEROS_VERSION_HOTFIX_SUFFIX ""
#endif

#define WESTEROS_VERSION_STRING \
    WESTEROS_STRINGIFY(WESTEROS_VERSION_MAJOR) "." \
    WESTEROS_STRINGIFY(WESTEROS_VERSION_MINOR) "." \
    WESTEROS_STRINGIFY(WESTEROS_VERSION_PATCH) WESTEROS_VERSION_HOTFIX_SUFFIX


#endif

