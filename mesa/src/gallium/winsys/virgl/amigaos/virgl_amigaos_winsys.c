/*
 * Copyright 2014, 2015 Red Hat.
 * Copyright 2026 the vividus.library authors.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * on the rights to use, copy, modify, merge, publish, distribute, sub
 * license, and/or sell copies of the Software, and to permit persons to whom
 * the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHOR(S) AND/OR THEIR SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 */
/*
 * virgl winsys for AmigaOS 4 on QEMU's virtio-gpu, over vividus.library.
 *
 * Same structure as the Linux DRM winsys (../drm/virgl_drm_winsys.c); each ioctl there is a
 * library method here:
 *   GETPARAM -> GetParam, GET_CAPS -> GetCaps, CONTEXT_INIT -> CreateContext,
 *   RESOURCE_CREATE -> CreateResource (backing allocated, attached, mapped), MAP -> MapResource,
 *   EXECBUFFER -> Submit (with fence), TRANSFER_TO/FROM_HOST -> TransferToHost/FromHost,
 *   WAIT -> Wait / WaitFence.
 * Not available: blob resources (no host-visible memory yet), sharing handles between
 * processes (flink, dma-buf), fence file descriptors.
 *
 * Big-endian: the host reads command words, resource handles and capability sets as
 * little-endian. The words of the command buffer are stored little-endian by the encoder (see
 * the virgl driver patches); this file stores the handles it emits little-endian and swaps the
 * capability set after reading it.
 */
#include <stdio.h>
#include <stddef.h>
#include <string.h>

#include <proto/exec.h>
#include <proto/graphics.h>
#include <graphics/gfx.h>
#include <proto/vividus.h>

#include "util/u_math.h"
#include "util/os_time.h"
#include "util/u_memory.h"
#include "util/u_inlines.h"
#include "util/u_endian.h"
#include "util/format/u_format.h"
#include "virgl/virgl_screen.h"
#include "virgl/virgl_public.h"
#include "virtio-gpu/virgl_protocol.h"

#include "virgl_amigaos_winsys.h"
#include "virgl_amigaos_public.h"

/* Gets a pointer to the virgl_hw_res containing the pointed to cache entry. */
#define cache_entry_container_res(ptr) \
    (struct virgl_hw_res*)((char*)ptr - offsetof(struct virgl_hw_res, cache_entry))

static inline uint32_t le32(uint32_t v)
{
#if UTIL_ARCH_BIG_ENDIAN
   return __builtin_bswap32(v);
#else
   return v;
#endif
}

static inline bool can_cache_resource(uint32_t bind)
{
   return bind == VIRGL_BIND_CONSTANT_BUFFER ||
          bind == VIRGL_BIND_INDEX_BUFFER ||
          bind == VIRGL_BIND_VERTEX_BUFFER ||
          bind == VIRGL_BIND_CUSTOM ||
          bind == VIRGL_BIND_STAGING ||
          bind == VIRGL_BIND_DEPTH_STENCIL ||
          bind == VIRGL_BIND_RENDER_TARGET ||
          bind == 0;
}

static void virgl_hw_res_destroy(struct virgl_amigaos_winsys *aws,
                                 struct virgl_hw_res *res)
{
   /* the library waits until the resource is idle, then detaches and frees it */
   aws->iface->DestroyResource(aws->session, res->res_handle);
   FREE(res);
}

static bool virgl_amigaos_resource_is_busy(struct virgl_winsys *vws,
                                           struct virgl_hw_res *res)
{
   struct virgl_amigaos_winsys *aws = virgl_amigaos_winsys(vws);

   if (!p_atomic_read(&res->maybe_busy))
      return false;

   if (aws->iface->Wait(aws->session, res->res_handle, 0) == VGPU_ERR_BUSY)
      return true;

   p_atomic_set(&res->maybe_busy, false);
   return false;
}

static void virgl_amigaos_resource_wait(struct virgl_winsys *vws,
                                        struct virgl_hw_res *res)
{
   struct virgl_amigaos_winsys *aws = virgl_amigaos_winsys(vws);

   if (!p_atomic_read(&res->maybe_busy))
      return;

   if (aws->iface->Wait(aws->session, res->res_handle, -1) != VGPU_OK)
      _debug_printf("virgl: waiting got an error, slow gpu or hang?\n");

   p_atomic_set(&res->maybe_busy, false);
}

static void
virgl_amigaos_winsys_destroy(struct virgl_winsys *vws)
{
   struct virgl_amigaos_winsys *aws = virgl_amigaos_winsys(vws);

   virgl_resource_cache_flush(&aws->cache);
   mtx_destroy(&aws->mutex);

   /* closing the session destroys the context and anything left */
   aws->iface->CloseSession(aws->session);
   IExec->DropInterface((struct Interface *)aws->iface);
   IExec->CloseLibrary(aws->lib);
   FREE(aws);
}

static void virgl_amigaos_resource_reference(struct virgl_winsys *vws,
                                             struct virgl_hw_res **dres,
                                             struct virgl_hw_res *sres)
{
   struct virgl_amigaos_winsys *aws = virgl_amigaos_winsys(vws);
   struct virgl_hw_res *old = *dres;

   if (pipe_reference(&(*dres)->reference, &sres->reference)) {
      if (!can_cache_resource(old->bind)) {
         virgl_hw_res_destroy(aws, old);
      } else {
         mtx_lock(&aws->mutex);
         virgl_resource_cache_add(&aws->cache, &old->cache_entry);
         mtx_unlock(&aws->mutex);
      }
   }
   *dres = sres;
}

static struct virgl_hw_res *
virgl_amigaos_winsys_resource_create(struct virgl_winsys *vws,
                                     enum pipe_texture_target target,
                                     uint32_t format,
                                     uint32_t bind,
                                     uint32_t width,
                                     uint32_t height,
                                     uint32_t depth,
                                     uint32_t array_size,
                                     uint32_t last_level,
                                     uint32_t nr_samples,
                                     uint32_t size,
                                     bool for_fencing)
{
   struct virgl_amigaos_winsys *aws = virgl_amigaos_winsys(vws);
   struct virgl_hw_res *res;
   struct VGPUResourceParams p;
   uint32 handle = 0; /* AmigaOS uint32 (unsigned long), not uint32_t */
   struct virgl_resource_params params = { .size = size,
                                           .bind = bind,
                                           .format = format,
                                           /* the host gets no resource flags: virgl passes only
                                            * PERSISTENT/COHERENT, which need blob resources this
                                            * winsys does not make; resource_cache_create sets
                                            * res->flags afterwards, and its cache entries are made
                                            * with 0 but looked up with the real flags (harmless while
                                            * supports_coherent is 0). So VIRGL_RESOURCE_Y_0_TOP never
                                            * reaches vividus.library from here. */
                                           .flags = 0,
                                           .nr_samples = nr_samples,
                                           .width = width,
                                           .height = height,
                                           .depth = depth,
                                           .array_size = array_size,
                                           .last_level = last_level,
                                           .target = target };

   res = CALLOC_STRUCT(virgl_hw_res);
   if (!res)
      return NULL;

   memset(&p, 0, sizeof(p));
   p.target = target;
   p.format = pipe_to_virgl_format(format);
   p.bind = bind;
   p.width = width;
   p.height = height;
   p.depth = depth;
   p.arraySize = array_size;
   p.lastLevel = last_level;
   p.nrSamples = nr_samples;
   p.size = size;

   if (aws->iface->CreateResource(aws->session, aws->ctx, &p, &handle) != VGPU_OK) {
      FREE(res);
      return NULL;
   }

   res->bind = bind;
   res->format = format;
   res->res_handle = handle;
   res->size = size;
   res->target = target;
   res->width = width;
   res->height = height;
   res->ptr = aws->iface->MapResource(aws->session, handle);
   pipe_reference_init(&res->reference, 1);
   p_atomic_set(&res->num_cs_references, 0);

   /* CreateResource has finished on the host when it returns, so the new resource is idle;
    * a resource for fencing is created after the commands it fences, which the host
    * processes in order. */
   p_atomic_set(&res->maybe_busy, for_fencing);

   virgl_resource_cache_entry_init(&res->cache_entry, params);
   return res;
}

static int
virgl_bo_transfer_put(struct virgl_winsys *vws,
                      struct virgl_hw_res *res,
                      const struct pipe_box *box,
                      uint32_t stride, uint32_t layer_stride,
                      uint32_t buf_offset, uint32_t level)
{
   struct virgl_amigaos_winsys *aws = virgl_amigaos_winsys(vws);
   struct VGPUBox b = { box->x, box->y, box->z, box->width, box->height, box->depth };

   p_atomic_set(&res->maybe_busy, true);
   /* as the Linux winsys: no explicit stride without blob resources (the host derives it) */
   return aws->iface->TransferToHost(aws->session, aws->ctx, res->res_handle, &b, level, 0, 0,
                                     buf_offset) == VGPU_OK ? 0 : -1;
}

static int
virgl_bo_transfer_get(struct virgl_winsys *vws,
                      struct virgl_hw_res *res,
                      const struct pipe_box *box,
                      uint32_t stride, uint32_t layer_stride,
                      uint32_t buf_offset, uint32_t level)
{
   struct virgl_amigaos_winsys *aws = virgl_amigaos_winsys(vws);
   struct VGPUBox b = { box->x, box->y, box->z, box->width, box->height, box->depth };

   p_atomic_set(&res->maybe_busy, true);
   return aws->iface->TransferFromHost(aws->session, aws->ctx, res->res_handle, &b, level, 0, 0,
                                       buf_offset) == VGPU_OK ? 0 : -1;
}

static struct virgl_hw_res *
virgl_amigaos_winsys_resource_cache_create(struct virgl_winsys *vws,
                                           enum pipe_texture_target target,
                                           const void *map_front_private,
                                           uint32_t format,
                                           uint32_t bind,
                                           uint32_t width,
                                           uint32_t height,
                                           uint32_t depth,
                                           uint32_t array_size,
                                           uint32_t last_level,
                                           uint32_t nr_samples,
                                           uint32_t flags,
                                           uint32_t size)
{
   bool need_sync = false;
   struct virgl_amigaos_winsys *aws = virgl_amigaos_winsys(vws);
   struct virgl_hw_res *res;
   struct virgl_resource_cache_entry *entry;
   struct virgl_resource_params params = { .size = size,
                                           .bind = bind,
                                           .format = format,
                                           .flags = flags,
                                           .nr_samples = nr_samples,
                                           .width = width,
                                           .height = height,
                                           .depth = depth,
                                           .array_size = array_size,
                                           .last_level = last_level,
                                           .target = target };

   if (!can_cache_resource(bind))
      goto alloc;

   mtx_lock(&aws->mutex);
   entry = virgl_resource_cache_remove_compatible(&aws->cache, params);
   if (entry) {
      res = cache_entry_container_res(entry);
      mtx_unlock(&aws->mutex);
      pipe_reference_init(&res->reference, 1);
      return res;
   }
   mtx_unlock(&aws->mutex);

alloc:
   /* PIPE_BUFFER with VIRGL_BIND_CUSTOM accesses data when attaching */
   if (target == PIPE_BUFFER && (bind & VIRGL_BIND_CUSTOM))
      need_sync = true;

   /* no blob resources: MAP_PERSISTENT/COHERENT requests get an ordinary resource
    * (supports_coherent is 0, so the driver does not ask for them) */
   res = virgl_amigaos_winsys_resource_create(vws, target, format, bind, width, height, depth,
                                              array_size, last_level, nr_samples, size,
                                              need_sync);
   if (res)
      res->flags = flags;
   return res;
}

static uint32_t
virgl_amigaos_winsys_resource_get_storage_size(struct virgl_winsys *vws,
                                               struct virgl_hw_res *res)
{
   return res->size;
}

static struct virgl_hw_res *
virgl_amigaos_winsys_resource_create_handle(struct virgl_winsys *vws,
                                            struct winsys_handle *whandle,
                                            struct pipe_resource *templ,
                                            uint32_t *plane,
                                            uint32_t *stride,
                                            uint32_t *plane_offset,
                                            uint64_t *modifier,
                                            uint32_t *blob_mem)
{
   return NULL; /* no sharing between processes */
}

static void
virgl_amigaos_winsys_resource_set_type(struct virgl_winsys *vws,
                                       struct virgl_hw_res *res,
                                       uint32_t format, uint32_t bind,
                                       uint32_t width, uint32_t height,
                                       uint32_t usage, uint64_t modifier,
                                       uint32_t plane_count,
                                       const uint32_t *plane_strides,
                                       const uint32_t *plane_offsets)
{
   /* only for untyped (blob) resources, which this winsys does not create */
}

static bool
virgl_amigaos_winsys_resource_get_handle(struct virgl_winsys *vws,
                                         struct virgl_hw_res *res,
                                         uint32_t stride,
                                         struct winsys_handle *whandle)
{
   return false;
}

static void *virgl_amigaos_resource_map(struct virgl_winsys *vws,
                                        struct virgl_hw_res *res)
{
   return res->ptr;
}

static bool virgl_amigaos_alloc_res_list(struct virgl_amigaos_cmd_buf *cbuf,
                                         int initial_size)
{
   cbuf->nres = initial_size;
   cbuf->cres = 0;

   cbuf->res_bo = CALLOC(cbuf->nres, sizeof(struct virgl_hw_buf*));
   if (!cbuf->res_bo)
      return false;

   cbuf->res_hlist = MALLOC(cbuf->nres * sizeof(uint32_t));
   if (!cbuf->res_hlist) {
      FREE(cbuf->res_bo);
      return false;
   }

   return true;
}

static void virgl_amigaos_free_res_list(struct virgl_amigaos_cmd_buf *cbuf)
{
   for (unsigned i = 0; i < cbuf->cres; i++) {
      p_atomic_dec(&cbuf->res_bo[i]->num_cs_references);
      virgl_amigaos_resource_reference(cbuf->ws, &cbuf->res_bo[i], NULL);
   }
   FREE(cbuf->res_hlist);
   FREE(cbuf->res_bo);
}

static bool virgl_amigaos_res_is_added(struct virgl_amigaos_cmd_buf *cbuf,
                                       struct virgl_hw_res *res)
{
   for (unsigned i = 0; i < cbuf->cres; i++) {
      if (cbuf->res_bo[i] == res)
         return true;
   }
   return false;
}

static void virgl_amigaos_add_res(struct virgl_amigaos_winsys *aws,
                                  struct virgl_amigaos_cmd_buf *cbuf,
                                  struct virgl_hw_res *res)
{
   if (unlikely(virgl_amigaos_res_is_added(cbuf, res)))
      return;

   if (cbuf->cres >= cbuf->nres) {
      unsigned new_nres = cbuf->nres + 256;
      void *new_ptr = REALLOC(cbuf->res_bo,
                              cbuf->nres * sizeof(struct virgl_hw_buf*),
                              new_nres * sizeof(struct virgl_hw_buf*));
      if (!new_ptr) {
          _debug_printf("failure to add relocation %d, %d\n", cbuf->cres, new_nres);
          return;
      }
      cbuf->res_bo = new_ptr;

      new_ptr = REALLOC(cbuf->res_hlist,
                        cbuf->nres * sizeof(uint32_t),
                        new_nres * sizeof(uint32_t));
      if (!new_ptr) {
          _debug_printf("failure to add hlist relocation %d, %d\n", cbuf->cres, cbuf->nres);
          return;
      }
      cbuf->res_hlist = new_ptr;
      cbuf->nres = new_nres;
   }

   cbuf->res_bo[cbuf->cres] = NULL;
   virgl_amigaos_resource_reference(&aws->base, &cbuf->res_bo[cbuf->cres], res);
   cbuf->res_hlist[cbuf->cres] = res->res_handle; /* for the library: native order */
   p_atomic_inc(&res->num_cs_references);
   cbuf->cres++;
}

/* This is called after the cbuf is submitted. */
static void virgl_amigaos_clear_res_list(struct virgl_amigaos_cmd_buf *cbuf)
{
   for (unsigned i = 0; i < cbuf->cres; i++) {
      /* mark all BOs busy after submission */
      p_atomic_set(&cbuf->res_bo[i]->maybe_busy, true);

      p_atomic_dec(&cbuf->res_bo[i]->num_cs_references);
      virgl_amigaos_resource_reference(cbuf->ws, &cbuf->res_bo[i], NULL);
   }
   cbuf->cres = 0;
}

static void virgl_amigaos_emit_res(struct virgl_winsys *vws,
                                   struct virgl_cmd_buf *_cbuf,
                                   struct virgl_hw_res *res, bool write_buf)
{
   struct virgl_amigaos_winsys *aws = virgl_amigaos_winsys(vws);
   struct virgl_amigaos_cmd_buf *cbuf = virgl_amigaos_cmd_buf(_cbuf);

   /* a word of the command stream: little-endian, like everything the encoder writes */
   if (write_buf)
      cbuf->base.buf[cbuf->base.cdw++] = le32(res->res_handle);

   virgl_amigaos_add_res(aws, cbuf, res);
}

static bool virgl_amigaos_res_is_ref(struct virgl_winsys *vws,
                                     struct virgl_cmd_buf *_cbuf,
                                     struct virgl_hw_res *res)
{
   return p_atomic_read(&res->num_cs_references) != 0;
}

static struct virgl_cmd_buf *virgl_amigaos_cmd_buf_create(struct virgl_winsys *vws,
                                                          uint32_t size)
{
   struct virgl_amigaos_cmd_buf *cbuf;

   cbuf = CALLOC_STRUCT(virgl_amigaos_cmd_buf);
   if (!cbuf)
      return NULL;

   cbuf->ws = vws;

   if (!virgl_amigaos_alloc_res_list(cbuf, 512)) {
      FREE(cbuf);
      return NULL;
   }

   cbuf->buf = CALLOC(size, sizeof(uint32_t));
   if (!cbuf->buf) {
      FREE(cbuf->res_hlist);
      FREE(cbuf->res_bo);
      FREE(cbuf);
      return NULL;
   }

   cbuf->base.buf = cbuf->buf;
   return &cbuf->base;
}

static void virgl_amigaos_cmd_buf_destroy(struct virgl_cmd_buf *_cbuf)
{
   struct virgl_amigaos_cmd_buf *cbuf = virgl_amigaos_cmd_buf(_cbuf);

   virgl_amigaos_free_res_list(cbuf);
   FREE(cbuf->buf);
   FREE(cbuf);
}

static struct pipe_fence_handle *
virgl_amigaos_fence_create(uint64_t fence_id)
{
   struct virgl_amigaos_fence *fence = CALLOC_STRUCT(virgl_amigaos_fence);
   if (!fence)
      return NULL;
   fence->fence = fence_id;
   pipe_reference_init(&fence->reference, 1);
   return (struct pipe_fence_handle *)fence;
}

static int virgl_amigaos_winsys_submit_cmd(struct virgl_winsys *vws,
                                           struct virgl_cmd_buf *_cbuf,
                                           struct pipe_fence_handle **fence)
{
   struct virgl_amigaos_winsys *aws = virgl_amigaos_winsys(vws);
   struct virgl_amigaos_cmd_buf *cbuf = virgl_amigaos_cmd_buf(_cbuf);
   uint64_t fence_id = 0;
   int ret = 0;

   if (cbuf->base.cdw == 0)
      return 0;

   uint64 fence64 = 0;
   if (aws->iface->Submit(aws->session, aws->ctx, (const uint32 *)cbuf->buf, cbuf->base.cdw,
                          (const uint32 *)cbuf->res_hlist, cbuf->cres, &fence64) != VGPU_OK) {
      _debug_printf("virgl: submit failed - expect bad rendering\n");
      ret = -1;
   }
   cbuf->base.cdw = 0;
   fence_id = fence64;

   if (fence != NULL && ret == 0)
      *fence = virgl_amigaos_fence_create(fence_id);

   virgl_amigaos_clear_res_list(cbuf);
   return ret;
}

static int virgl_amigaos_get_caps(struct virgl_winsys *vws,
                                  struct virgl_drm_caps *caps)
{
   struct virgl_amigaos_winsys *aws = virgl_amigaos_winsys(vws);
   uint32 got = 0, size;
   int32_t rc;

   virgl_ws_fill_new_caps_defaults(caps);

   /* capability set 2 first (the query fix is always there), then 1 */
   size = sizeof(union virgl_caps);
   rc = aws->iface->GetCaps(aws->session, 2, 2, &caps->caps, size, &got);
   if (rc != VGPU_OK) {
      size = sizeof(struct virgl_caps_v1);
      rc = aws->iface->GetCaps(aws->session, 1, 1, &caps->caps, size, &got);
      if (rc != VGPU_OK)
         return -1;
   }

#if UTIL_ARCH_BIG_ENDIAN
   /* The host sends little-endian 32-bit fields (uint32, int32 and float, nothing smaller);
    * swap what it sent, keep the native defaults behind it. */
   {
      uint32_t *w = (uint32_t *)&caps->caps;
      uint32_t n = MIN2(got, size) / 4;
      for (uint32_t i = 0; i < n; i++)
         w[i] = __builtin_bswap32(w[i]);
      /* bset is a struct of 1-bit bitfields: the little-endian host fills them from bit 0,
       * GCC on big-endian PowerPC reads them from bit 31, so the word's bits are reversed too
       * (without this every feature flag reads its mirror: e.g. timer_query read 0, which
       * kept desktop GL below 3.3) */
      if (got >= offsetof(struct virgl_caps_v1, bset) + sizeof(caps->caps.v1.bset)) {
         uint32_t *b = (uint32_t *)&caps->caps.v1.bset;
         *b = util_bitreverse(*b);
      }
      /* except the renderer name, which is bytes */
      if (got >= offsetof(union virgl_caps, v2.renderer) + sizeof(caps->caps.v2.renderer)) {
         uint32_t *r = (uint32_t *)caps->caps.v2.renderer;
         for (uint32_t i = 0; i < sizeof(caps->caps.v2.renderer) / 4; i++)
            r[i] = __builtin_bswap32(r[i]);
      }
   }
#endif
   return 0;
}

static struct pipe_fence_handle *
virgl_cs_create_fence(struct virgl_winsys *vws, int fd)
{
   return NULL; /* no fence file descriptors */
}

static bool virgl_fence_wait(struct virgl_winsys *vws,
                             struct pipe_fence_handle *_fence,
                             uint64_t timeout)
{
   struct virgl_amigaos_winsys *aws = virgl_amigaos_winsys(vws);
   struct virgl_amigaos_fence *fence = virgl_amigaos_fence(_fence);
   int32_t timeout_ms;

   if (timeout == 0)
      timeout_ms = 0;
   else if (timeout == OS_TIMEOUT_INFINITE)
      timeout_ms = -1;
   else {
      uint64_t ms = (timeout + 999999) / 1000000; /* round up */
      timeout_ms = ms > INT32_MAX ? -1 : (int32_t)ms;
   }

   return aws->iface->WaitFence(aws->session, fence->fence, timeout_ms) == VGPU_OK;
}

static void virgl_fence_reference(struct virgl_winsys *vws,
                                  struct pipe_fence_handle **dst,
                                  struct pipe_fence_handle *src)
{
   struct virgl_amigaos_fence *dfence = virgl_amigaos_fence(*dst);
   struct virgl_amigaos_fence *sfence = virgl_amigaos_fence(src);

   if (pipe_reference(&dfence->reference, &sfence->reference))
      FREE(dfence);

   *dst = src;
}

static void virgl_fence_server_sync(struct virgl_winsys *vws,
                                    struct virgl_cmd_buf *cbuf,
                                    struct pipe_fence_handle *fence)
{
   /* one context, commands run in order: nothing to do */
}

static int virgl_fence_get_fd(struct virgl_winsys *vws,
                              struct pipe_fence_handle *fence)
{
   return -1;
}

static int virgl_amigaos_winsys_get_fd(struct virgl_winsys *vws)
{
   return -1;
}

/* pipe format -> AmigaOS pixel format with the same bytes, for the CPU fallback */
static uint32_t pixf_for_format(uint32_t format)
{
   switch (format) {
   case PIPE_FORMAT_B8G8R8A8_UNORM:
   case PIPE_FORMAT_B8G8R8X8_UNORM: return PIXF_B8G8R8A8;
   case PIPE_FORMAT_A8R8G8B8_UNORM:
   case PIPE_FORMAT_X8R8G8B8_UNORM: return PIXF_A8R8G8B8;
   case PIPE_FORMAT_R8G8B8A8_UNORM:
   case PIPE_FORMAT_R8G8B8X8_UNORM: return PIXF_R8G8B8A8;
   case PIPE_FORMAT_A8B8G8R8_UNORM:
   case PIPE_FORMAT_X8B8G8R8_UNORM: return PIXF_A8B8G8R8;
   case PIPE_FORMAT_B5G6R5_UNORM:   return PIXF_R5G6B5PC;
   default:                         return PIXF_NONE;
   }
}

uint32_t
virgl_amigaos_format_for_pixf(uint32_t pixf)
{
   switch (pixf) {
   case PIXF_B8G8R8A8: return PIPE_FORMAT_B8G8R8A8_UNORM;
   case PIXF_A8R8G8B8: return PIPE_FORMAT_A8R8G8B8_UNORM;
   case PIXF_R8G8B8A8: return PIPE_FORMAT_R8G8B8A8_UNORM;
   /* no PIXF_A8B8G8R8: virglrenderer keeps A8B8G8R8 with GL_ABGR_EXT, which its core profile
    * context does not have, so drawing into it gives nothing (black) although the host lists
    * it; such screens get a B8G8R8A8 colour buffer, presented by the CPU path */
   case PIXF_R5G6B5PC: return PIPE_FORMAT_B5G6R5_UNORM;
   default:            return PIPE_FORMAT_NONE;
   }
}

/*
 * MesaSwapBuffers ends here (pipe_screen::flush_frontbuffer). The commands were flushed by
 * the screen; the library reads the colour buffer from the host straight into video memory
 * (no fence wait: the host handles commands in order) and blits it to the RastPort. If the colour buffer is not in the RastPort's
 * format, it is read into its backing and written with WritePixelArray (CPU).
 */
static void virgl_amigaos_flush_frontbuffer(struct virgl_winsys *vws,
                                            struct virgl_cmd_buf *cbuf,
                                            struct virgl_hw_res *res,
                                            unsigned level, unsigned layer,
                                            void *winsys_drawable_handle,
                                            struct pipe_box *sub_box)
{
   struct virgl_amigaos_winsys *aws = virgl_amigaos_winsys(vws);
   struct virgl_amigaos_drawable *d = winsys_drawable_handle;
   struct VGPUBox b;
   int32_t rc;

   if (!d || !d->rp)
      return;

   if (sub_box)
      b = (struct VGPUBox){ sub_box->x, sub_box->y, 0, sub_box->width, sub_box->height, 1 };
   else
      b = (struct VGPUBox){ 0, 0, 0, res->width, res->height, 1 };

   /* vividus.library 1.3: returns once the copy is queued; the library blits the picture
    * when the host has made it, so the next frame is built meanwhile */
   if (aws->async_present)
      rc = aws->iface->PresentToRastPortAsync(aws->session, aws->ctx, res->res_handle, &b, d->rp,
                                              d->x + b.x, d->y + b.y);
   else
      rc = aws->iface->PresentToRastPort(aws->session, aws->ctx, res->res_handle, &b, d->rp,
                                         d->x + b.x, d->y + b.y);
   if (rc != VGPU_ERR_FORMAT)
      return;
   /* the previous picture must be on screen before this one is written over it */
   if (aws->async_present)
      aws->iface->PresentFinish(aws->session);

   /* CPU path: read into the backing, then let graphics.library convert */
   uint32_t pixf = pixf_for_format(res->format);
   if (pixf == PIXF_NONE || !res->ptr)
      return;
   uint32_t stride = util_format_get_stride(res->format, res->width);
   struct pipe_box box = { .x = b.x, .y = b.y, .z = layer, .width = b.w, .height = b.h,
                           .depth = 1 };
   uint32_t offset = b.y * stride + b.x * util_format_get_blocksize(res->format);
   virgl_bo_transfer_get(vws, res, &box, stride, 0, offset, level);
   virgl_amigaos_resource_wait(vws, res);
   IGraphics->WritePixelArray((uint8 *)res->ptr + offset, 0, 0, stride, pixf, d->rp,
                              d->x + b.x, d->y + b.y, b.w, b.h);
}

static bool
virgl_amigaos_resource_cache_entry_is_busy(struct virgl_resource_cache_entry *entry,
                                           void *user_data)
{
   struct virgl_amigaos_winsys *aws = user_data;
   struct virgl_hw_res *res = cache_entry_container_res(entry);

   return virgl_amigaos_resource_is_busy(&aws->base, res);
}

static void
virgl_amigaos_resource_cache_entry_release(struct virgl_resource_cache_entry *entry,
                                           void *user_data)
{
   struct virgl_amigaos_winsys *aws = user_data;
   struct virgl_hw_res *res = cache_entry_container_res(entry);

   virgl_hw_res_destroy(aws, res);
}

static struct virgl_winsys *
virgl_amigaos_winsys_create(void)
{
   static const unsigned CACHE_TIMEOUT_USEC = 1000000;
   struct virgl_amigaos_winsys *aws;
   uint64 value = 0;
   uint32 ctx = 0;

   aws = CALLOC_STRUCT(virgl_amigaos_winsys);
   if (!aws)
      return NULL;

   aws->lib = IExec->OpenLibrary(VIVIDUS_NAME, VIVIDUS_VERSION);
   if (!aws->lib)
      goto fail;
   aws->iface = (struct VividusIFace *)IExec->GetInterface(aws->lib, "main", 1, NULL);
   if (!aws->iface)
      goto fail;
   /* fails when QEMU has no virtio-gpu-gl device: the caller tries its other backends */
   if (aws->iface->OpenSession(&aws->session) != VGPU_OK)
      goto fail;
   aws->async_present = aws->lib->lib_Version > 1 ||
                        (aws->lib->lib_Version == 1 && aws->lib->lib_Revision >= 3);
   /* vividus.library 1.29: the session is this library's, for every program that uses it: never
    * closed as an ended program's (the library reclaims those when its contexts run out) */
   if (aws->lib->lib_Version > 1 || (aws->lib->lib_Version == 1 && aws->lib->lib_Revision >= 29))
      aws->iface->SetSessionOwner(aws->session, NULL);
   if (aws->iface->GetParam(aws->session, VGPU_PARAM_3D_FEATURES, &value) != VGPU_OK || !value)
      goto fail;
   if (aws->iface->CreateContext(aws->session, "mesa", &ctx) != VGPU_OK)
      goto fail;
   aws->ctx = ctx;

   virgl_resource_cache_init(&aws->cache, CACHE_TIMEOUT_USEC,
                             virgl_amigaos_resource_cache_entry_is_busy,
                             virgl_amigaos_resource_cache_entry_release,
                             aws);
   (void) mtx_init(&aws->mutex, mtx_plain);

   aws->base.destroy = virgl_amigaos_winsys_destroy;
   aws->base.transfer_put = virgl_bo_transfer_put;
   aws->base.transfer_get = virgl_bo_transfer_get;
   aws->base.resource_create = virgl_amigaos_winsys_resource_cache_create;
   aws->base.resource_reference = virgl_amigaos_resource_reference;
   aws->base.resource_create_from_handle = virgl_amigaos_winsys_resource_create_handle;
   aws->base.resource_set_type = virgl_amigaos_winsys_resource_set_type;
   aws->base.resource_get_handle = virgl_amigaos_winsys_resource_get_handle;
   aws->base.resource_get_storage_size = virgl_amigaos_winsys_resource_get_storage_size;
   aws->base.resource_map = virgl_amigaos_resource_map;
   aws->base.resource_wait = virgl_amigaos_resource_wait;
   aws->base.resource_is_busy = virgl_amigaos_resource_is_busy;
   aws->base.cmd_buf_create = virgl_amigaos_cmd_buf_create;
   aws->base.cmd_buf_destroy = virgl_amigaos_cmd_buf_destroy;
   aws->base.submit_cmd = virgl_amigaos_winsys_submit_cmd;
   aws->base.emit_res = virgl_amigaos_emit_res;
   aws->base.res_is_referenced = virgl_amigaos_res_is_ref;

   aws->base.cs_create_fence = virgl_cs_create_fence;
   aws->base.fence_wait = virgl_fence_wait;
   aws->base.fence_reference = virgl_fence_reference;
   aws->base.fence_server_sync = virgl_fence_server_sync;
   aws->base.fence_get_fd = virgl_fence_get_fd;
   aws->base.flush_frontbuffer = virgl_amigaos_flush_frontbuffer;
   aws->base.get_caps = virgl_amigaos_get_caps;
   aws->base.get_fd = virgl_amigaos_winsys_get_fd;
   aws->base.supports_fences = 0;            /* no fence file descriptors */
   aws->base.supports_encoded_transfers = 1;
   aws->base.supports_coherent = 0;          /* no blob resources yet */
   return &aws->base;

fail:
   if (aws->session)
      aws->iface->CloseSession(aws->session);
   if (aws->iface)
      IExec->DropInterface((struct Interface *)aws->iface);
   if (aws->lib)
      IExec->CloseLibrary(aws->lib);
   FREE(aws);
   return NULL;
}

struct pipe_screen *
virgl_amigaos_screen_create(const struct pipe_screen_config *config)
{
   struct virgl_winsys *vws = virgl_amigaos_winsys_create();
   if (!vws)
      return NULL;

   struct pipe_screen *pscreen = virgl_create_screen(vws, config);
   if (!pscreen)
      vws->destroy(vws);
   return pscreen;
}
