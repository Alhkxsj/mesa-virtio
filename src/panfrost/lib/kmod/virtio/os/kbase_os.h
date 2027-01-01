/*
 * Platform OS abstraction layer for virtio-kbase Guest client (Linux / Win32 / Mock)
 *
 * Design rules:
 *  - Opaque OS handles only; never stuff a Win32 HANDLE into an int fd.
 *  - Absolute monotonic nanoseconds for all timeouts and waits.
 *  - Explicit POSIX-errno return convention (<0 on failure) for kmod core.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef KBASE_OS_H_
#define KBASE_OS_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct kbase_os_device;
struct kbase_os_bo;
struct kbase_os_fence;

struct kbase_os_adapter_info {
   uint64_t luid;
   uint32_t gpu_id;
   uint32_t caps;
   uint64_t arena_size;
   uint64_t vram_size;
   uint16_t uapi_major;
   uint16_t uapi_minor;
};

struct kbase_os_bo_desc {
#ifdef _WIN32
   uint32_t allocation;
#endif
   uint64_t size;
   uint32_t flags;
   uint32_t res_id;
   uint32_t host_bo_id;
   uint64_t gpu_va;
   void *cpu_ptr;
};

struct kbase_os_ops {
   const char *name;

   /* Monotonic clock in nanoseconds */
   uint64_t (*monotonic_ns)(void);

   /* Device / context lifecycle */
   int (*open_device)(const void *native_handle, struct kbase_os_device **out_dev);
   void (*close_device)(struct kbase_os_device *dev);
   int (*query_info)(struct kbase_os_device *dev, struct kbase_os_adapter_info *out);
   int (*context_status)(struct kbase_os_device *dev);

   /* Control / ccmd transport */
   int (*submit_ccmd)(struct kbase_os_device *dev,
                      const void *req_buf, size_t req_len,
                      void *rsp_buf, size_t rsp_len,
                      bool want_fence, struct kbase_os_fence **out_fence);
   int (*flush)(struct kbase_os_device *dev);

   /* Shared memory / BO lifecycle */
   int (*bo_alloc_arena)(struct kbase_os_device *dev, uint64_t size,
                         bool cacheable, bool want_wc,
                         struct kbase_os_bo **out_bo,
                         struct kbase_os_bo_desc *out_desc);
   int (*bo_alloc_shared)(struct kbase_os_device *dev, uint64_t size,
                          struct kbase_os_bo **out_bo,
                          struct kbase_os_bo_desc *out_desc);
   int (*bo_import_native)(struct kbase_os_device *dev, const void *native_handle,
                           struct kbase_os_bo **out_bo,
                           struct kbase_os_bo_desc *out_desc);
   int (*bo_export_native)(struct kbase_os_device *dev, struct kbase_os_bo *bo,
                           void *out_native_handle, size_t handle_size);
   void (*bo_free)(struct kbase_os_device *dev, struct kbase_os_bo *bo);
   void (*bo_sync_cpu)(struct kbase_os_device *dev, struct kbase_os_bo *bo,
                       uint64_t offset, uint64_t size, bool to_device);

   /* Synchronization */
   int (*fence_wait_abs)(struct kbase_os_fence *fence, uint64_t abs_timeout_ns);
   void (*fence_destroy)(struct kbase_os_fence *fence);
};

#ifdef _WIN32
struct vkb_surface_pkt;
uint32_t kbase_os_win32_ctx_id(struct kbase_os_device *dev);
int kbase_os_win32_query_surface(struct kbase_os_device *dev,
                                 uint32_t allocation_handle, struct vkb_surface_pkt *out);
#endif

/* Active platform backend selector */
const struct kbase_os_ops *kbase_os_default_ops(void);
const struct kbase_os_ops *kbase_os_mock_ops(void);

#ifdef __cplusplus
}
#endif

#endif /* KBASE_OS_H_ */
