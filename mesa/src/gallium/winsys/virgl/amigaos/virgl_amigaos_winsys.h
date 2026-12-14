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
 * Modelled on the Linux DRM winsys (../drm); the library methods take the place of the
 * virtio-gpu ioctls one for one.
 */
#ifndef VIRGL_AMIGAOS_WINSYS_H
#define VIRGL_AMIGAOS_WINSYS_H

#include <stdint.h>
#include "util/u_thread.h"
#include "pipe/p_state.h"
#include "virgl/virgl_winsys.h"
#include "virgl_resource_cache.h"

struct VividusIFace;
struct VGPUSession;
struct Library;

struct virgl_hw_res {
   struct pipe_reference reference;
   enum pipe_texture_target target;
   uint32_t res_handle;          /* library handle = host resource id */
   int num_cs_references;
   uint32_t size;
   void *ptr;                    /* the backing, always mapped */
   struct virgl_resource_cache_entry cache_entry;
   uint32_t bind;
   uint32_t format;              /* pipe format */
   uint32_t width, height;       /* level 0, for presenting the whole resource */
   uint32_t flags;
   int maybe_busy;               /* false when the resource is known to be idle */
};

struct virgl_amigaos_winsys {
   struct virgl_winsys base;
   struct Library *lib;
   struct VividusIFace *iface;
   struct VGPUSession *session;
   uint32_t ctx;
   bool async_present;           /* vividus.library 1.3: PresentToRastPortAsync */
   struct virgl_resource_cache cache;
   mtx_t mutex;
};

struct virgl_amigaos_fence {
   struct pipe_reference reference;
   uint64_t fence;               /* the library's fence id (0: nothing to wait for) */
};

struct virgl_amigaos_cmd_buf {
   struct virgl_cmd_buf base;
   uint32_t *buf;
   unsigned nres;
   unsigned cres;
   struct virgl_hw_res **res_bo;
   struct virgl_winsys *ws;
   uint32_t *res_hlist;
};

static inline struct virgl_amigaos_winsys *
virgl_amigaos_winsys(struct virgl_winsys *iws)
{
   return (struct virgl_amigaos_winsys *)iws;
}

static inline struct virgl_amigaos_fence *
virgl_amigaos_fence(struct pipe_fence_handle *f)
{
   return (struct virgl_amigaos_fence *)f;
}

static inline struct virgl_amigaos_cmd_buf *
virgl_amigaos_cmd_buf(struct virgl_cmd_buf *cbuf)
{
   return (struct virgl_amigaos_cmd_buf *)cbuf;
}

#endif
