/*
 * Host contract tests for virtio-kbase OS abstraction layer.
 * SPDX-License-Identifier: MIT
 */

#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kbase_os.h"
#include "vkb_wddm_abi.h"

int
main(void)
{
   const struct kbase_os_ops *ops = kbase_os_mock_ops();
   assert(ops && ops->name && strcmp(ops->name, "mock") == 0);

   uint64_t t0 = ops->monotonic_ns();
   uint64_t t1 = ops->monotonic_ns();
   assert(t1 > t0);

   struct kbase_os_device *dev = NULL;
   assert(ops->open_device(NULL, &dev) == 0 && dev != NULL);

   struct kbase_os_adapter_info info;
   assert(ops->query_info(dev, &info) == 0);
   assert(info.gpu_id == 0xd8301015u);
   assert(info.arena_size == (256ull << 20));
   assert(ops->context_status(dev) == 0);

   struct kbase_os_bo *arena_bo = NULL;
   struct kbase_os_bo_desc arena_desc;
   assert(ops->bo_alloc_arena(dev, 8192, true, false, &arena_bo, &arena_desc) == 0);
   assert(arena_bo != NULL && arena_desc.cpu_ptr != NULL && arena_desc.gpu_va != 0);

   struct kbase_os_bo *shared_bo = NULL;
   struct kbase_os_bo_desc shared_desc;
   assert(ops->bo_alloc_shared(dev, 4096, &shared_bo, &shared_desc) == 0);
   assert(shared_bo != NULL && shared_desc.cpu_ptr == NULL && shared_desc.gpu_va != 0);

   uint64_t exported = 0;
   assert(ops->bo_export_native(dev, shared_bo, &exported, sizeof(exported)) == 0);
   assert(exported != 0);

   struct kbase_os_bo *imported_bo = NULL;
   struct kbase_os_bo_desc imported_desc;
   assert(ops->bo_import_native(dev, &exported, &imported_bo, &imported_desc) == 0);
   assert(imported_bo != NULL && imported_desc.gpu_va != shared_desc.gpu_va);

   uint64_t bad_token = 0xdeadbeefULL;
   assert(ops->bo_import_native(dev, &bad_token, &imported_bo, &imported_desc) == -EINVAL);

   uint64_t req[2] = { 0, 16 };
   struct kbase_os_fence *fence = NULL;
   assert(ops->submit_ccmd(dev, req, sizeof(req), NULL, 0, true, &fence) == 0);
   assert(fence != NULL);
   assert(ops->fence_wait_abs(fence, ops->monotonic_ns() + 1000000ull) == 0);
   ops->fence_destroy(fence);

   assert(ops->submit_ccmd(dev, req, 12, NULL, 0, false, NULL) == -EINVAL);
   assert(ops->flush(dev) == 0);

   ops->bo_free(dev, imported_bo);
   ops->bo_free(dev, shared_bo);
   ops->bo_free(dev, arena_bo);
   ops->close_device(dev);

   puts("kbase_os_test: PASS");
   return 0;
}
