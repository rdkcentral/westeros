/*
 * If not stated otherwise in this file or this component's LICENSE file the
 * following copyright and licenses apply:
 *
 * Copyright 2016 RDK Management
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

#ifndef WESTEROS_COMPOSITOR_EVENT_QUEUE_H
#define WESTEROS_COMPOSITOR_EVENT_QUEUE_H

#include <string.h>

#define WST_EVENT_QUEUE_SIZE (64)

typedef enum _WstEventType
{
   WstEventType_key,
   WstEventType_keyCode,
   WstEventType_keyModifiers,
   WstEventType_pointerEnter,
   WstEventType_pointerLeave,
   WstEventType_pointerMove,
   WstEventType_pointerButton,
   WstEventType_touchDown,
   WstEventType_touchUp,
   WstEventType_touchMotion,
   WstEventType_touchFrame,
   WstEventType_resolutionChangeBegin,
   WstEventType_resolutionChangeEnd
} WstEventType;

typedef struct _WstEvent
{
   WstEventType type;
   void *p1;
   unsigned int v1;
   unsigned int v2;
   unsigned int v3;
   unsigned int v4;
} WstEvent;

// Indices of a bounded ring of WstEvent slots owned by the caller.
// Producers and the consumer must hold the same lock around every call.
typedef struct _WstEventRing
{
   int head;
   int count;
   unsigned int dropCount;
} WstEventRing;

// Reserves the next slot and returns it, or NULL when the event was not queued.
// When full, a pointerMove or a touchMotion for the same touch id is merged into the newest entry.
// Any other event is dropped and counted in dropCount.
static inline WstEvent* wstEventRingReserve( WstEventRing *ring, WstEvent *events, WstEventType type, unsigned int id )
{
   WstEvent *event= 0;

   if ( ring->count < WST_EVENT_QUEUE_SIZE )
   {
      event= &events[(ring->head + ring->count) % WST_EVENT_QUEUE_SIZE];
      event->type= type;
      ++ring->count;
   }
   else if ( (type == WstEventType_pointerMove) || (type == WstEventType_touchMotion) )
   {
      WstEvent *last= &events[(ring->head + ring->count - 1) % WST_EVENT_QUEUE_SIZE];
      if ( (last->type == type) && ((type != WstEventType_touchMotion) || (last->v2 == id)) )
      {
         event= last;
      }
   }

   if ( !event )
   {
      ++ring->dropCount;
   }
   return event;
}

// Rotates pending events so the oldest one sits at index 0.
static inline void wstEventRingLinearize( WstEventRing *ring, WstEvent *events )
{
   if ( ring->head )
   {
      WstEvent pending[WST_EVENT_QUEUE_SIZE];
      int i;

      for( i= 0; i < ring->count; ++i )
      {
         pending[i]= events[(ring->head + i) % WST_EVENT_QUEUE_SIZE];
      }
      memcpy( events, pending, ring->count * sizeof(WstEvent) );
      ring->head= 0;
   }
}

// Releases all pending events after they have been processed.
static inline void wstEventRingConsume( WstEventRing *ring )
{
   ring->head= (ring->head + ring->count) % WST_EVENT_QUEUE_SIZE;
   ring->count= 0;
}

#endif
