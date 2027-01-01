/*
 * libFuzzer entry point for malformed wl_shm_pool requests.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "westeros-compositor.cpp"
#include "wayland-server-mock-track.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
   uint8_t input[28] = {};
   if (size > sizeof(input))
   {
      size = sizeof(input);
   }
   memcpy(input, data, size);

   struct wl_client client = {};
   WstContext ctx = {};
   WstShm shm = {};
   WstShmPool *pool = (WstShmPool *)calloc(1, sizeof(WstShmPool));
   struct wl_resource resource = {};

   if (!pool)
   {
      return 0;
   }
   shm.ctx = &ctx;
   pool->shm = &shm;
   pool->refCount = 1;
   resource.client = &client;
   resource.data = pool;

   uint32_t id, format;
   int32_t offset, width, height, stride, resize;
   memcpy(&id, input, sizeof(id));
   memcpy(&offset, input + 4, sizeof(offset));
   memcpy(&width, input + 8, sizeof(width));
   memcpy(&height, input + 12, sizeof(height));
   memcpy(&stride, input + 16, sizeof(stride));
   memcpy(&format, input + 20, sizeof(format));
   memcpy(&resize, input + 24, sizeof(resize));

   wstIShmPoolCreateBuffer(&client, &resource, id, offset, width, height, stride, format);
   wstIShmPoolResize(&client, &resource, resize);
   mockClientDestroyResourcesInIdOrder(&client);
   mockResourceTrackingReset();
   wstShmPoolUnRef(pool);
   return 0;
}
