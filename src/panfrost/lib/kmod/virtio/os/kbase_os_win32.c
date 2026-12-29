/*
 * Windows ARM64 D3DKMT backend for virtio-kbase OS abstraction layer.
 *
 * Uses opaque WDDM handles (D3DKMT_HANDLE / NT HANDLE) and QPC monotonic time.
 * Full D3DKMT submission / allocation / monitored-fence wiring lands in Phase 2b.
 * SPDX-License-Identifier: MIT
 */

#ifdef _WIN32

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "kbase_os.h"

struct kbase_os_fence {
   HANDLE event_handle;
   volatile uint64_t *monitored_va;
   uint64_t target_value;
};

static uint64_t
win32_monotonic_ns(void)
{
   static LARGE_INTEGER freq = {0};
   LARGE_INTEGER ctr;
   if (!freq.QuadPart)
      QueryPerformanceFrequency(&freq);
   if (!freq.QuadPart || !QueryPerformanceCounter(&ctr))
      return 0;
   uint64_t sec = (uint64_t)(ctr.QuadPart / freq.QuadPart);
   uint64_t rem = (uint64_t)(ctr.QuadPart % freq.QuadPart);
   return sec * 1000000000ull + (rem * 1000000000ull) / (uint64_t)freq.QuadPart;
}

static int
win32_open_device(const void *native_handle, struct kbase_os_device **out_dev)
{
   (void)native_handle;
   (void)out_dev;
   return -ENOSYS;
}

static void
win32_close_device(struct kbase_os_device *dev)
{
   free(dev);
}

static int
win32_fence_wait_abs(struct kbase_os_fence *fence, uint64_t abs_timeout_ns)
{
   if (!fence)
      return -EINVAL;
   if (fence->monitored_va && *fence->monitored_va >= fence->target_value)
      return 0;
   if (!fence->event_handle)
      return -EINVAL;

   uint64_t now = win32_monotonic_ns();
   DWORD ms = 0;
   if (abs_timeout_ns == UINT64_MAX) {
      ms = INFINITE;
   } else if (abs_timeout_ns > now) {
      uint64_t delta_ms = (abs_timeout_ns - now + 999999ull) / 1000000ull;
      ms = delta_ms > 0xfffffffeull ? 0xfffffffeul : (DWORD)delta_ms;
   }

   DWORD w = WaitForSingleObject(fence->event_handle, ms);
   if (w == WAIT_OBJECT_0)
      return 0;
   if (w == WAIT_TIMEOUT)
      return -ETIMEDOUT;
   return -EIO;
}

static void
win32_fence_destroy(struct kbase_os_fence *fence)
{
   if (!fence)
      return;
   if (fence->event_handle)
      CloseHandle(fence->event_handle);
   free(fence);
}

static const struct kbase_os_ops g_win32_ops = {
   .name = "win32-d3dkmt",
   .monotonic_ns = win32_monotonic_ns,
   .open_device = win32_open_device,
   .close_device = win32_close_device,
   .fence_wait_abs = win32_fence_wait_abs,
   .fence_destroy = win32_fence_destroy,
};

const struct kbase_os_ops *
kbase_os_default_ops(void)
{
   return &g_win32_ops;
}

#endif /* _WIN32 */
