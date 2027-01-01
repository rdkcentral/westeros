/*
 * libFuzzer entry point for linux-dmabuf request validation.
 */
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "dmabuf-mock-control.h"
#include "linux-dmabuf-unstable-v1-server-protocol.h"
#include "westeros-linux-dmabuf.h"

extern void wstILDBParamsAdd(struct wl_client *, struct wl_resource *, int32_t,
                             uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
extern void wstLDBParamsCreate(struct wl_client *, struct wl_resource *, uint32_t,
                                int32_t, int32_t, uint32_t, uint32_t);
extern void wstLDBBufferDestroy(struct wl_ldb_buffer *);

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
   uint8_t input[28] = {};
   if (size > sizeof(input))
   {
      size = sizeof(input);
   }
   memcpy(input, data, size);

   struct wl_client client = {};
   struct wl_resource *params = NULL;
   struct wl_ldb_buffer *buffer = NULL;
   struct wl_resource *created = NULL;

   dmabuf_mock::reset();
   params = wl_resource_create(&client, &zwp_linux_buffer_params_v1_interface, 3, 1);
   if (!params)
   {
      return 0;
   }

   buffer = (struct wl_ldb_buffer *)calloc(1, sizeof(*buffer));
   if (!buffer)
   {
      wl_resource_destroy(params);
      return 0;
   }
   for (int plane = 0; plane < WST_LDB_MAX_PLANES; ++plane)
   {
      buffer->info.fd[plane] = -1;
   }
   buffer->paramsResource = params;
   wl_resource_set_implementation(params, NULL, buffer, NULL);

   int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
   uint32_t plane, offset, stride, modifierHi, modifierLo;
   memcpy(&plane, input, sizeof(plane));
   memcpy(&offset, input + 4, sizeof(offset));
   memcpy(&stride, input + 8, sizeof(stride));
   memcpy(&modifierHi, input + 12, sizeof(modifierHi));
   memcpy(&modifierLo, input + 16, sizeof(modifierLo));

   wstILDBParamsAdd(&client, params, fd, plane, offset, stride, modifierHi, modifierLo);

   int32_t width, height;
   uint32_t format;
   memcpy(&width, input + 20, sizeof(width));
   memcpy(&height, input + 24, sizeof(height));
   format = (size > 27) ? input[27] : 0;
   wstLDBParamsCreate(&client, params, 2, width, height, format, 0);

   created = dmabuf_mock::lastResource();
   if (created != params && created)
   {
      wl_resource_destroy(created);
   }
   if (wl_resource_get_user_data(params) == buffer)
   {
      wl_resource_set_user_data(params, NULL);
      wstLDBBufferDestroy(buffer);
   }
   wl_resource_destroy(params);
   return 0;
}
