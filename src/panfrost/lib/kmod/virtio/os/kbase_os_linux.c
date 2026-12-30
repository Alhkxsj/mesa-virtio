/*
 * Linux/DRM backend for virtio-kbase OS abstraction layer.
 * SPDX-License-Identifier: MIT
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "kbase_os.h"

struct kbase_os_fence {
   int sync_fd;
};

static uint64_t
linux_monotonic_ns(void)
{
   struct timespec ts;
   if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
      return 0;
   return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int
linux_fence_wait_abs(struct kbase_os_fence *fence, uint64_t abs_timeout_ns)
{
   if (!fence)
      return -EINVAL;
   if (fence->sync_fd < 0)
      return 0;

   for (;;) {
      uint64_t now = linux_monotonic_ns();
      uint64_t rem = abs_timeout_ns > now ? (abs_timeout_ns - now) : 0;
      struct timespec ts = {
         .tv_sec = (time_t)(rem / 1000000000ull),
         .tv_nsec = (long)(rem % 1000000000ull),
      };
      struct pollfd pfd = { .fd = fence->sync_fd, .events = POLLIN };
      int rc = ppoll(&pfd, 1, &ts, NULL);
      if (rc > 0)
         return (pfd.revents & (POLLERR | POLLNVAL)) ? -EIO : 0;
      if (rc == 0)
         return -ETIMEDOUT;
      if (errno != EINTR)
         return -errno;
   }
}

static void
linux_fence_destroy(struct kbase_os_fence *fence)
{
   if (!fence)
      return;
   if (fence->sync_fd >= 0)
      close(fence->sync_fd);
   free(fence);
}

static const struct kbase_os_ops g_linux_ops = {
   .name = "linux-vdrm",
   .monotonic_ns = linux_monotonic_ns,
   .fence_wait_abs = linux_fence_wait_abs,
   .fence_destroy = linux_fence_destroy,
};

const struct kbase_os_ops *
kbase_os_default_ops(void)
{
   return &g_linux_ops;
}
