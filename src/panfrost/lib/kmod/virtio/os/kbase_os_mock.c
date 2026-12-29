/*
 * Deterministic cross-platform mock backend for kbase_os unit testing.
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "kbase_os.h"

struct kbase_os_device {
   uint32_t next_res_id;
   uint64_t next_va;
   uint32_t live_bos;
   bool faulted;
};

struct kbase_os_bo {
   uint32_t res_id;
   uint64_t gpu_va;
   uint64_t size;
   void *cpu_ptr;
   bool shared;
};

struct kbase_os_fence {
   bool signaled;
};

static uint64_t g_mock_clock_ns = 1000000ull;

static uint64_t
mock_monotonic_ns(void)
{
   g_mock_clock_ns += 1000ull;
   return g_mock_clock_ns;
}

static int
mock_open_device(const void *native_handle, struct kbase_os_device **out_dev)
{
   (void)native_handle;
   if (!out_dev)
      return -EINVAL;
   struct kbase_os_device *d = calloc(1, sizeof(*d));
   if (!d)
      return -ENOMEM;
   d->next_res_id = 10;
   d->next_va = 0x100000000ull;
   *out_dev = d;
   return 0;
}

static void
mock_close_device(struct kbase_os_device *dev)
{
   free(dev);
}

static int
mock_query_info(struct kbase_os_device *dev, struct kbase_os_adapter_info *out)
{
   if (!dev || !out)
      return -EINVAL;
   memset(out, 0, sizeof(*out));
   out->luid = 0x000000000009edb1ull;
   out->gpu_id = 0xd8301015u;
   out->caps = 0xfffu;
   out->arena_size = 256ull << 20;
   out->vram_size = 0;
   out->uapi_major = 1;
   out->uapi_minor = 30;
   return 0;
}

static int
mock_context_status(struct kbase_os_device *dev)
{
   if (!dev)
      return -EINVAL;
   return dev->faulted ? -EIO : 0;
}

static int
mock_submit_ccmd(struct kbase_os_device *dev,
                 const void *req_buf, size_t req_len,
                 void *rsp_buf, size_t rsp_len,
                 bool want_fence, struct kbase_os_fence **out_fence)
{
   if (!dev || !req_buf || req_len < 16 || (req_len & 7u) != 0)
      return -EINVAL;
   if (dev->faulted)
      return -EIO;
   if (rsp_buf && rsp_len)
      memset(rsp_buf, 0, rsp_len);
   if (want_fence) {
      if (!out_fence)
         return -EINVAL;
      struct kbase_os_fence *f = calloc(1, sizeof(*f));
      if (!f)
         return -ENOMEM;
      f->signaled = true;
      *out_fence = f;
   }
   return 0;
}

static int
mock_flush(struct kbase_os_device *dev)
{
   return (!dev || dev->faulted) ? -EIO : 0;
}

static int
mock_bo_alloc(struct kbase_os_device *dev, uint64_t size, bool shared,
              struct kbase_os_bo **out_bo, struct kbase_os_bo_desc *out_desc)
{
   if (!dev || !size || !out_bo || !out_desc)
      return -EINVAL;
   uint64_t aligned = (size + 4095ull) & ~4095ull;
   struct kbase_os_bo *bo = calloc(1, sizeof(*bo));
   if (!bo)
      return -ENOMEM;
   if (!shared) {
      bo->cpu_ptr = calloc(1, (size_t)aligned);
      if (!bo->cpu_ptr) {
         free(bo);
         return -ENOMEM;
      }
   }
   bo->res_id = ++dev->next_res_id;
   bo->gpu_va = dev->next_va;
   dev->next_va += aligned + 4096ull;
   bo->size = aligned;
   bo->shared = shared;
   dev->live_bos++;

   memset(out_desc, 0, sizeof(*out_desc));
   out_desc->size = bo->size;
   out_desc->res_id = bo->res_id;
   out_desc->host_bo_id = bo->res_id;
   out_desc->gpu_va = bo->gpu_va;
   out_desc->cpu_ptr = bo->cpu_ptr;
   *out_bo = bo;
   return 0;
}

static int
mock_bo_alloc_arena(struct kbase_os_device *dev, uint64_t size,
                    bool cacheable, bool want_wc,
                    struct kbase_os_bo **out_bo,
                    struct kbase_os_bo_desc *out_desc)
{
   (void)cacheable;
   (void)want_wc;
   return mock_bo_alloc(dev, size, false, out_bo, out_desc);
}

static int
mock_bo_alloc_shared(struct kbase_os_device *dev, uint64_t size,
                     struct kbase_os_bo **out_bo,
                     struct kbase_os_bo_desc *out_desc)
{
   return mock_bo_alloc(dev, size, true, out_bo, out_desc);
}

static int
mock_bo_export_native(struct kbase_os_device *dev, struct kbase_os_bo *bo,
                      void *out_native_handle, size_t handle_size)
{
   if (!dev || !bo || !out_native_handle || handle_size < sizeof(uint64_t))
      return -EINVAL;
   uint64_t token = 0x564b420000000000ull | bo->res_id;
   memcpy(out_native_handle, &token, sizeof(token));
   return 0;
}

static int
mock_bo_import_native(struct kbase_os_device *dev, const void *native_handle,
                      struct kbase_os_bo **out_bo,
                      struct kbase_os_bo_desc *out_desc)
{
   if (!dev || !native_handle || !out_bo || !out_desc)
      return -EINVAL;
   uint64_t token = 0;
   memcpy(&token, native_handle, sizeof(token));
   if ((token >> 32) != 0x564b4200u)
      return -EINVAL;
   return mock_bo_alloc(dev, 4096, true, out_bo, out_desc);
}

static void
mock_bo_free(struct kbase_os_device *dev, struct kbase_os_bo *bo)
{
   if (!bo)
      return;
   if (dev && dev->live_bos)
      dev->live_bos--;
   free(bo->cpu_ptr);
   free(bo);
}

static void
mock_bo_sync_cpu(struct kbase_os_device *dev, struct kbase_os_bo *bo,
                 uint64_t offset, uint64_t size, bool to_device)
{
   (void)dev;
   (void)bo;
   (void)offset;
   (void)size;
   (void)to_device;
}

static int
mock_fence_wait_abs(struct kbase_os_fence *fence, uint64_t abs_timeout_ns)
{
   (void)abs_timeout_ns;
   if (!fence)
      return -EINVAL;
   return fence->signaled ? 0 : -ETIMEDOUT;
}

static void
mock_fence_destroy(struct kbase_os_fence *fence)
{
   free(fence);
}

static const struct kbase_os_ops g_mock_ops = {
   .name = "mock",
   .monotonic_ns = mock_monotonic_ns,
   .open_device = mock_open_device,
   .close_device = mock_close_device,
   .query_info = mock_query_info,
   .context_status = mock_context_status,
   .submit_ccmd = mock_submit_ccmd,
   .flush = mock_flush,
   .bo_alloc_arena = mock_bo_alloc_arena,
   .bo_alloc_shared = mock_bo_alloc_shared,
   .bo_import_native = mock_bo_import_native,
   .bo_export_native = mock_bo_export_native,
   .bo_free = mock_bo_free,
   .bo_sync_cpu = mock_bo_sync_cpu,
   .fence_wait_abs = mock_fence_wait_abs,
   .fence_destroy = mock_fence_destroy,
};

const struct kbase_os_ops *
kbase_os_mock_ops(void)
{
   return &g_mock_ops;
}
