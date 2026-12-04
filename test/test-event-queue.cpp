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

// Standalone test for the bounded input event ring.
// Build and run from the test/ directory:
//   g++ -std=c++11 -I.. test-event-queue.cpp -o test-event-queue && ./test-event-queue

#include "westeros-compositor-event-queue.h"

#include <stdio.h>

static int failures= 0;

#define CHECK(cond) \
   do { \
      if ( !(cond) ) \
      { \
         printf( "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond ); \
         ++failures; \
      } \
   } while( 0 )

static void reset( WstEventRing *ring )
{
   ring->head= 0;
   ring->count= 0;
   ring->dropCount= 0;
}

static void testOverflowDropsNonMotionEvents()
{
   WstEventRing ring;
   WstEvent events[WST_EVENT_QUEUE_SIZE];
   reset( &ring );

   for( int i= 0; i < WST_EVENT_QUEUE_SIZE; ++i )
   {
      WstEvent *e= wstEventRingReserve( &ring, events, WstEventType_key, 0 );
      CHECK( e != 0 );
      e->v1= i;
   }
   CHECK( ring.count == WST_EVENT_QUEUE_SIZE );

   WstEvent *extra= wstEventRingReserve( &ring, events, WstEventType_key, 0 );
   CHECK( extra == 0 );
   CHECK( ring.count == WST_EVENT_QUEUE_SIZE );
   CHECK( ring.dropCount == 1 );
   CHECK( events[WST_EVENT_QUEUE_SIZE - 1].v1 == WST_EVENT_QUEUE_SIZE - 1 );
}

static void testFullQueueCoalescesPointerMotion()
{
   WstEventRing ring;
   WstEvent events[WST_EVENT_QUEUE_SIZE];
   reset( &ring );

   for( int i= 0; i < WST_EVENT_QUEUE_SIZE; ++i )
   {
      wstEventRingReserve( &ring, events, WstEventType_pointerMove, 0 )->v1= i;
   }

   WstEvent *merged= wstEventRingReserve( &ring, events, WstEventType_pointerMove, 0 );
   CHECK( merged == &events[(ring.head + ring.count - 1) % WST_EVENT_QUEUE_SIZE] );
   merged->v1= 1000;
   CHECK( ring.count == WST_EVENT_QUEUE_SIZE );
   CHECK( ring.dropCount == 0 );
}

static void testTouchMotionCoalescesOnlyForSameId()
{
   WstEventRing ring;
   WstEvent events[WST_EVENT_QUEUE_SIZE];
   reset( &ring );

   for( int i= 0; i < WST_EVENT_QUEUE_SIZE - 1; ++i )
   {
      wstEventRingReserve( &ring, events, WstEventType_touchMotion, 1 );
   }
   wstEventRingReserve( &ring, events, WstEventType_touchMotion, 2 );
   CHECK( ring.count == WST_EVENT_QUEUE_SIZE );

   // Newest entry belongs to touch 2, so touch 1 motion cannot merge into it.
   CHECK( wstEventRingReserve( &ring, events, WstEventType_touchMotion, 1 ) == 0 );
   CHECK( ring.dropCount == 1 );

   // Same id as the newest entry merges.
   CHECK( wstEventRingReserve( &ring, events, WstEventType_touchMotion, 2 ) != 0 );
   CHECK( ring.dropCount == 1 );
}

static void testWrapAroundKeepsOrder()
{
   WstEventRing ring;
   WstEvent events[WST_EVENT_QUEUE_SIZE];
   reset( &ring );

   for( int i= 0; i < 50; ++i )
   {
      wstEventRingReserve( &ring, events, WstEventType_key, 0 )->v1= i;
   }
   wstEventRingConsume( &ring );

   for( int i= 0; i < 40; ++i )
   {
      wstEventRingReserve( &ring, events, WstEventType_key, 0 )->v1= 100 + i;
   }
   CHECK( ring.head == 50 );
   CHECK( ring.count == 40 );

   wstEventRingLinearize( &ring, events );
   CHECK( ring.head == 0 );
   CHECK( ring.count == 40 );
   for( int i= 0; i < 40; ++i )
   {
      CHECK( events[i].v1 == 100 + (unsigned int)i );
   }
}

static void testLargeBurstNeverExceedsCapacity()
{
   WstEventRing ring;
   WstEvent events[WST_EVENT_QUEUE_SIZE];
   reset( &ring );

   for( int i= 0; i < 200; ++i )
   {
      wstEventRingReserve( &ring, events, WstEventType_key, 0 );
      CHECK( ring.count <= WST_EVENT_QUEUE_SIZE );
   }
   CHECK( ring.count == WST_EVENT_QUEUE_SIZE );
   CHECK( ring.dropCount == 200 - WST_EVENT_QUEUE_SIZE );
}

int main()
{
   testOverflowDropsNonMotionEvents();
   testFullQueueCoalescesPointerMotion();
   testTouchMotionCoalescesOnlyForSameId();
   testWrapAroundKeepsOrder();
   testLargeBurstNeverExceedsCapacity();

   if ( failures )
   {
      printf( "%d check(s) failed\n", failures );
      return 1;
   }
   printf( "all event ring tests passed\n" );
   return 0;
}
