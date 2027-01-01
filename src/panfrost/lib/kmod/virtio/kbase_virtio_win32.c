/*
 * Windows ARM64 WDDM 2.2 implementation of kbase_virtio.h.
 *
 * Bridges Mesa PanVK & Gallium Panfrost (kbase_kmod.c / kbase_csf.c) directly
 * onto vkbase_kmd.sys via kbase_os_win32.c (D3DKMT escapes, BAR4 linear memory
 * segment, and cross-process NT-handle DMA_HEAP sharing).
 *
 * Zero libvdrm / libdrm dependencies.
 * SPDX-License-Identifier: MIT
 */

#ifdef _WIN32

#include <errno.h>
#include <stdio.h>
#include <inttypes.h>
#include <windows.h>
#include <stdlib.h>
#include <string.h>

#include "kbase_virtio.h"
#include "os/kbase_os.h"
#include "os/vkb_wddm_abi.h"

static int
vkb_response_errno(int32_t ret)
{
   if (!ret || ret == INT32_MIN)
      return EIO;
   return ret < 0 ? -ret : ret;
}

static inline uint64_t
vkb_align64(uint64_t v, uint64_t a)
{
   return (v + (a - 1ull)) & ~(a - 1ull);
}

static inline size_t
vkb_align_sz(size_t v, size_t a)
{
   return (v + (a - 1u)) & ~(a - 1u);
}

static inline uint64_t
vkb_min_u64(uint64_t a, uint64_t b)
{
   return a < b ? a : b;
}

int kbase_os_win32_get_ctx_details(struct kbase_os_device *dev,
                                   uint64_t *out_arena_gpu_va,
                                   uint32_t out_csf[6],
                                   uint32_t *out_group,
                                   const uint8_t **out_props_blob,
                                   uint32_t *out_props_size);
int kbase_os_win32_poll_queue(struct kbase_os_device *dev,
                              uint32_t slot, uint64_t target, uint32_t timeout_ms,
                              uint64_t *out_current_seqno);
uint64_t kbase_os_win32_cached_queue_seqno(struct kbase_os_device *dev, uint32_t slot);

static uint32_t
bo_table_insert(struct kbase_virtio_dev *vdev, struct kbase_os_bo *bo)
{
   mtx_lock(&vdev->bo_table_lock);
   for (uint32_t i = 1; i < vdev->bo_table_cap; i++) {
      if (!vdev->bo_table[i]) {
         vdev->bo_table[i] = bo;
         mtx_unlock(&vdev->bo_table_lock);
         return i;
      }
   }
   if (vdev->bo_table_cap > UINT32_MAX / 2) {
      mtx_unlock(&vdev->bo_table_lock);
      return 0;
   }
   uint32_t new_cap = vdev->bo_table_cap ? vdev->bo_table_cap * 2u : 256u;
   struct kbase_os_bo **grown =
      realloc(vdev->bo_table, (size_t)new_cap * sizeof(*grown));
   if (!grown) {
      mtx_unlock(&vdev->bo_table_lock);
      return 0;
   }
   memset(grown + vdev->bo_table_cap, 0,
          (size_t)(new_cap - vdev->bo_table_cap) * sizeof(*grown));
   uint32_t slot = vdev->bo_table_cap ? vdev->bo_table_cap : 1u;
   vdev->bo_table = grown;
   vdev->bo_table_cap = new_cap;
   vdev->bo_table[slot] = bo;
   mtx_unlock(&vdev->bo_table_lock);
   return slot;
}

static struct kbase_os_bo *
bo_table_take(struct kbase_virtio_dev *vdev, uint32_t handle)
{
   mtx_lock(&vdev->bo_table_lock);
   struct kbase_os_bo *bo = NULL;
   if (handle > 0 && handle < vdev->bo_table_cap) {
      bo = vdev->bo_table[handle];
      vdev->bo_table[handle] = NULL;
   }
   mtx_unlock(&vdev->bo_table_lock);
   return bo;
}

static int
win32_ccmd_call(struct kbase_virtio_dev *vdev,
                const void *req, size_t req_len,
                void *rsp, size_t rsp_len)
{
   int ret = vdev->os_ops->submit_ccmd(vdev->os_dev, req, req_len,
                                       rsp, rsp_len, false, NULL);
   if (ret < 0) {
      errno = -ret;
      return -1;
   }
   return 0;
}

struct kbase_virtio_dev *
kbase_virtio_connect_luid(uint64_t luid)
{
   const struct kbase_os_ops *ops = kbase_os_default_ops();
   if (!ops || !ops->open_device) {
      errno = ENOSYS;
      return NULL;
   }

   struct kbase_os_device *os_dev = NULL;
   int ret = ops->open_device(luid ? &luid : NULL, &os_dev);
   if (ret < 0 || !os_dev) {
      errno = ret < 0 ? -ret : ENODEV;
      return NULL;
   }

   struct kbase_virtio_dev *vdev = calloc(1, sizeof(*vdev));
   if (!vdev) {
      ops->close_device(os_dev);
      errno = ENOMEM;
      return NULL;
   }
   vdev->os_dev = os_dev;
   vdev->os_ops = ops;
   if (mtx_init(&vdev->bo_table_lock, mtx_plain) != thrd_success) {
      ops->close_device(os_dev);
      free(vdev);
      errno = ENOMEM;
      return NULL;
   }
   if (mtx_init(&vdev->cache_lock, mtx_plain) != thrd_success) {
      kbase_virtio_disconnect(vdev);
      errno = ENOMEM;
      return NULL;
   }
   vdev->cache_lock_init = true;

   struct kbase_os_adapter_info info = {0};
   ops->query_info(os_dev, &info);
   if (!info.luid || (info.caps & VKBASE_REQUIRED_CAPS) != VKBASE_REQUIRED_CAPS) {
      kbase_virtio_disconnect(vdev);
      errno = ENODEV;
      return NULL;
   }
   char trace[2];
   vdev->trace_queue = GetEnvironmentVariableA("VKB_TRACE_QUEUE", trace, sizeof(trace)) == 1 &&
                       trace[0] == '1';
   if (vdev->trace_queue)
      fprintf(stderr, "VKB ctx=%u luid=%016" PRIx64 " caps=%x ARENA_IO_COHERENT=1\n",
              kbase_os_win32_ctx_id(os_dev), info.luid, info.caps);
   vdev->luid = info.luid;
   vdev->caps = info.caps;
   vdev->uapi_major = info.uapi_major;
   vdev->uapi_minor = info.uapi_minor;
   vdev->arena_size = info.arena_size;
   vdev->vram_size = info.vram_size;

   uint32_t csf[6] = {0};
   const uint8_t *blob = NULL;
   uint32_t blob_size = 0;
   kbase_os_win32_get_ctx_details(os_dev, &vdev->arena_gpu_va, csf,
                                  &vdev->gpu_mem_group, &blob, &blob_size);
   vdev->csf_version = csf[0];
   vdev->csf_features = csf[1];
   vdev->csf_group_count = csf[2];
   vdev->csf_streams_per_group = csf[3];
   vdev->csf_stream_features = csf[4];
   vdev->csf_instr_features = csf[5];

   if (blob && blob_size) {
      vdev->gpuprops_blob = malloc(blob_size);
      if (!vdev->gpuprops_blob) {
         kbase_virtio_disconnect(vdev);
         errno = ENOMEM;
         return NULL;
      }
      memcpy(vdev->gpuprops_blob, blob, blob_size);
      vdev->gpuprops_size = blob_size;
   }
   return vdev;
}

int
kbase_virtio_context_status(struct kbase_virtio_dev *vdev)
{
   if (!vdev || !vdev->os_dev) {
      errno = EIO;
      return -1;
   }
   int st = vdev->os_ops->context_status(vdev->os_dev);
   if (st < 0) {
      errno = -st;
      return -1;
   }
   return 0;
}

void
kbase_virtio_disconnect(struct kbase_virtio_dev *vdev)
{
   if (!vdev)
      return;
   if (vdev->bo_table) {
      for (uint32_t i = 1; i < vdev->bo_table_cap; i++) {
         if (vdev->bo_table[i])
            vdev->os_ops->bo_free(vdev->os_dev, vdev->bo_table[i]);
      }
      free(vdev->bo_table);
   }
   if (vdev->os_dev)
      vdev->os_ops->close_device(vdev->os_dev);
   free(vdev->gpuprops_blob);
   if (vdev->cache_lock_init)
      mtx_destroy(&vdev->cache_lock);
   mtx_destroy(&vdev->bo_table_lock);
   free(vdev);
}

int
kbase_virtio_get_timeinfo(struct kbase_virtio_dev *vdev,
                          uint32_t request_flags,
                          uint64_t *sec, uint32_t *nsec,
                          uint64_t *timestamp, uint64_t *cycle_counter)
{
   struct vkbase_ccmd_get_timeinfo_req req = {
      .hdr = { .cmd = VKBASE_CCMD_GET_TIMEINFO, .len = sizeof(req) },
      .request_flags = request_flags,
   };
   struct vkbase_ccmd_get_timeinfo_rsp rsp = {0};
   if (win32_ccmd_call(vdev, &req, sizeof(req), &rsp, sizeof(rsp)) < 0)
      return -1;
   if (rsp.ret) {
      errno = vkb_response_errno(rsp.ret);
      return -1;
   }
   if (sec) *sec = rsp.sec;
   if (nsec) *nsec = rsp.nsec;
   if (timestamp) *timestamp = rsp.timestamp;
   if (cycle_counter) *cycle_counter = rsp.cycle_counter;
   return 0;
}

int
kbase_virtio_alloc_host_visible(struct kbase_virtio_dev *vdev,
                                uint64_t size,
                                bool cacheable,
                                bool want_wc,
                                uint32_t *out_gem_handle,
                                uint32_t *out_res_id,
                                void **out_cpu_ptr,
                                uint64_t *out_gpu_va)
{
   struct kbase_os_bo *bo = NULL;
   struct kbase_os_bo_desc desc = {0};
   int ret = vdev->os_ops->bo_alloc_arena(vdev->os_dev, size, cacheable,
                                          want_wc, &bo, &desc);
   if (ret < 0) {
      errno = -ret;
      return -1;
   }
   uint32_t handle = bo_table_insert(vdev, bo);
   if (!handle) {
      vdev->os_ops->bo_free(vdev->os_dev, bo);
      errno = ENOMEM;
      return -1;
   }
   *out_gem_handle = handle;
   *out_res_id = desc.res_id;
   *out_cpu_ptr = desc.cpu_ptr;
   *out_gpu_va = desc.gpu_va;
   return 0;
}

void
kbase_virtio_free_host_visible(struct kbase_virtio_dev *vdev,
                               uint32_t gem_handle,
                               uint32_t res_id,
                               void *cpu_ptr,
                               uint64_t gpu_va,
                               uint64_t size,
                               bool cacheable,
                               bool is_wc)
{
   (void)res_id;
   (void)cpu_ptr;
   (void)gpu_va;
   (void)size;
   (void)cacheable;
   (void)is_wc;
   struct kbase_os_bo *bo = bo_table_take(vdev, gem_handle);
   if (bo)
      vdev->os_ops->bo_free(vdev->os_dev, bo);
}

uint32_t
kbase_virtio_ctx_id(struct kbase_virtio_dev *vdev)
{
   return vdev ? kbase_os_win32_ctx_id(vdev->os_dev) : 0;
}

int
kbase_virtio_query_surface(struct kbase_virtio_dev *vdev,
                           uint32_t allocation_handle, struct vkb_surface_pkt *out)
{
   if (!vdev)
      return -EINVAL;
   return kbase_os_win32_query_surface(vdev->os_dev, allocation_handle, out);
}

uint32_t
kbase_virtio_open_nt(struct kbase_virtio_dev *vdev, void *handle,
                      struct vkb_surface_pkt *surface)
{
   struct kbase_os_bo *bo = NULL;
   struct kbase_os_bo_desc desc = {0};
   if (vdev->os_ops->bo_import_native(vdev->os_dev, &handle, &bo, &desc))
      return 0;
   uint32_t gem = bo_table_insert(vdev, bo);
   if (!gem) {
      vdev->os_ops->bo_free(vdev->os_dev, bo);
      return 0;
   }
   if (kbase_virtio_query_surface(vdev, desc.allocation, surface) ||
       surface->res_id != desc.res_id || surface->gpu_va != desc.gpu_va ||
       surface->size != desc.size) {
      kbase_virtio_free_dma_heap_shared(vdev, gem, 0);
      return 0;
   }
   if (vdev->trace_queue)
      fprintf(stderr, "VKB ctx=%u res=%u gpu_va=%" PRIx64 " format=%u %ux%u pitch=%u\n",
              kbase_virtio_ctx_id(vdev), surface->res_id, surface->gpu_va, surface->format,
              surface->width, surface->height, surface->stride);
   return gem;
}

int
kbase_virtio_alloc_dma_heap_shared(struct kbase_virtio_dev *vdev,
                                   uint64_t size,
                                   uint32_t *out_gem_handle,
                                   uint32_t *out_res_id,
                                   uint32_t *out_host_bo_id,
                                   uint64_t *out_gpu_va)
{
   struct kbase_os_bo *bo = NULL;
   struct kbase_os_bo_desc desc = {0};
   int ret = vdev->os_ops->bo_alloc_shared(vdev->os_dev, size, &bo, &desc);
   if (ret < 0) {
      errno = -ret;
      return -1;
   }
   uint32_t handle = bo_table_insert(vdev, bo);
   if (!handle) {
      vdev->os_ops->bo_free(vdev->os_dev, bo);
      errno = ENOMEM;
      return -1;
   }
   *out_gem_handle = handle;
   *out_res_id = desc.res_id;
   *out_host_bo_id = desc.host_bo_id;
   *out_gpu_va = desc.gpu_va;
   return 0;
}

void
kbase_virtio_free_dma_heap_shared(struct kbase_virtio_dev *vdev,
                                  uint32_t gem_handle,
                                  uint32_t host_bo_id)
{
   (void)host_bo_id;
   struct kbase_os_bo *bo = bo_table_take(vdev, gem_handle);
   if (bo)
      vdev->os_ops->bo_free(vdev->os_dev, bo);
}

int
kbase_virtio_export_dmabuf(struct kbase_virtio_dev *vdev, uint32_t gem_handle)
{
   (void)vdev;
   (void)gem_handle;
   errno = ENOTSUP;
   return -1;
}

int
kbase_virtio_map_dmabuf(struct kbase_virtio_dev *vdev, int fd, uint32_t handle,
                        uint32_t *out_res_id, void **out_cpu_ptr,
                        uint64_t *out_gpu_va, uint64_t *out_size)
{
   (void)vdev; (void)fd; (void)handle;
   (void)out_res_id; (void)out_cpu_ptr; (void)out_gpu_va; (void)out_size;
   errno = ENOTSUP;
   return -1;
}

int
kbase_virtio_alloc_gpu_only(struct kbase_virtio_dev *vdev,
                            uint64_t size, uint32_t flags, uint32_t mem_group,
                            uint32_t *out_host_bo_id, uint64_t *out_gpu_va)
{
   if (size > UINT64_MAX - 4095) {
      errno = EINVAL;
      return -1;
   }
   struct vkbase_ccmd_bo_alloc_req req = {
      .hdr = { .cmd = VKBASE_CCMD_BO_ALLOC, .len = sizeof(req) },
      .size = vkb_align64(size ? size : 4096ull, 4096ull),
      .flags = flags,
      .mem_group = mem_group,
   };
   struct vkbase_ccmd_bo_alloc_rsp rsp = {0};
   if (win32_ccmd_call(vdev, &req, sizeof(req), &rsp, sizeof(rsp)) < 0)
      return -1;
   if (rsp.ret || !rsp.bo_id) {
      errno = vkb_response_errno(rsp.ret);
      return -1;
   }
   *out_host_bo_id = rsp.bo_id;
   *out_gpu_va = rsp.gpu_va;
   return 0;
}

void
kbase_virtio_free_gpu_only(struct kbase_virtio_dev *vdev,
                           uint32_t host_bo_id, uint64_t gpu_va,
                           uint64_t size, uint32_t flags, uint32_t mem_group)
{
   (void)gpu_va; (void)size; (void)flags; (void)mem_group;
   kbase_virtio_bo_free_id(vdev, host_bo_id);
}

void
kbase_virtio_sync_cpu_range(struct kbase_virtio_dev *vdev,
                            const void *cpu_ptr, uint64_t offset,
                            uint64_t size, bool to_device)
{
   vdev->os_ops->bo_sync_cpu(vdev->os_dev, NULL, offset, size, to_device);
   (void)cpu_ptr;
}

int
kbase_virtio_event_io(struct kbase_virtio_dev *vdev, uint32_t id,
                      uint64_t offset, void *data, uint64_t size, bool write)
{
   if (!data || !size || size > 64 || (size & 7u)) {
      errno = EINVAL;
      return -1;
   }
   struct vkbase_ccmd_event_io_req req = {
      .hdr = { .cmd = VKBASE_CCMD_EVENT_IO, .len = sizeof(req) },
      .bo_id = id,
      .write = write ? 1u : 0u,
      .offset = offset,
      .size = size,
   };
   if (write)
      memcpy(req.words, data, (size_t)size);
   struct vkbase_ccmd_event_io_rsp rsp = {0};
   if (win32_ccmd_call(vdev, &req, sizeof(req), &rsp, sizeof(rsp)) < 0)
      return -1;
   if (rsp.ret) {
      errno = vkb_response_errno(rsp.ret);
      return -1;
   }
   if (!write)
      memcpy(data, rsp.words, (size_t)size);
   return 0;
}

int
kbase_virtio_bo_write(struct kbase_virtio_dev *vdev, uint32_t host_bo_id,
                      uint64_t offset, const void *data, uint64_t size)
{
   if (size && (!data || offset > UINT64_MAX - size)) {
      errno = EINVAL;
      return -1;
   }
   const uint8_t *src = (const uint8_t *)data;
   const size_t max_chunk = (VKB_MAX_REQUEST - sizeof(struct vkbase_ccmd_bo_write_req)) & ~7u;
   _Alignas(8) uint8_t buf[VKB_MAX_REQUEST];
   uint64_t pos = 0;

   while (pos < size) {
      size_t chunk = (size_t)vkb_min_u64(size - pos, (uint64_t)max_chunk);
      size_t total = vkb_align_sz(sizeof(struct vkbase_ccmd_bo_write_req) + chunk, 8);
      memset(buf, 0, total);
      struct vkbase_ccmd_bo_write_req *req = (struct vkbase_ccmd_bo_write_req *)buf;
      req->hdr.cmd = VKBASE_CCMD_BO_WRITE;
      req->hdr.len = (uint32_t)total;
      req->bo_id = host_bo_id;
      req->data_size = (uint32_t)chunk;
      req->offset = offset + pos;
      memcpy(req->data, src + pos, chunk);

      struct vkbase_ccmd_bo_write_rsp rsp = {0};
      if (win32_ccmd_call(vdev, req, total, &rsp, sizeof(rsp)) < 0)
         return -1;
      if (rsp.ret) {
         errno = vkb_response_errno(rsp.ret);
         return -1;
      }
      pos += chunk;
   }
   return 0;
}

int
kbase_virtio_bo_alias_create(struct kbase_virtio_dev *vdev,
                             uint64_t stride_size, uint32_t count,
                             uint32_t mem_group,
                             uint32_t *out_host_bo_id, uint64_t *out_gpu_va)
{
   struct vkbase_ccmd_bo_alias_create_req req = {
      .hdr = { .cmd = VKBASE_CCMD_BO_ALIAS_CREATE, .len = sizeof(req) },
      .stride_size = stride_size,
      .count = count,
      .mem_group = mem_group,
   };
   struct vkbase_ccmd_bo_alias_create_rsp rsp = {0};
   if (win32_ccmd_call(vdev, &req, sizeof(req), &rsp, sizeof(rsp)) < 0)
      return -1;
   if (rsp.ret || !rsp.bo_id) {
      errno = vkb_response_errno(rsp.ret);
      return -1;
   }
   *out_host_bo_id = rsp.bo_id;
   *out_gpu_va = rsp.gpu_va;
   return 0;
}

void
kbase_virtio_bo_free_id(struct kbase_virtio_dev *vdev, uint32_t host_bo_id)
{
   if (!host_bo_id)
      return;
   struct vkbase_ccmd_bo_free_req req = {
      .hdr = { .cmd = VKBASE_CCMD_BO_FREE, .len = sizeof(req) },
      .bo_id = host_bo_id,
   };
   (void)win32_ccmd_call(vdev, &req, sizeof(req), NULL, 0);
}

int
kbase_virtio_heap_create(struct kbase_virtio_dev *vdev,
                         uint32_t chunk_size, uint32_t initial_chunks,
                         uint32_t max_chunks, uint16_t target_in_flight,
                         uint8_t group_id, bool with_buf_desc,
                         uint64_t buf_desc_va,
                         uint32_t *out_heap_id, uint64_t *out_gpu_heap_va,
                         uint64_t *out_first_chunk_va)
{
   struct vkbase_ccmd_heap_create_req req = {
      .hdr = { .cmd = VKBASE_CCMD_HEAP_CREATE, .len = sizeof(req) },
      .chunk_size = chunk_size,
      .initial_chunks = initial_chunks,
      .max_chunks = max_chunks,
      .target_in_flight = target_in_flight,
      .group_id = group_id,
      .flags = with_buf_desc ? 1u : 0u,
      .buf_desc_va = buf_desc_va,
   };
   struct vkbase_ccmd_heap_create_rsp rsp = {0};
   if (win32_ccmd_call(vdev, &req, sizeof(req), &rsp, sizeof(rsp)) < 0)
      return -1;
   if (rsp.ret || !rsp.heap_id) {
      errno = vkb_response_errno(rsp.ret);
      return -1;
   }
   *out_heap_id = rsp.heap_id;
   *out_gpu_heap_va = rsp.gpu_heap_va;
   *out_first_chunk_va = rsp.first_chunk_va;
   return 0;
}

int
kbase_virtio_heap_destroy(struct kbase_virtio_dev *vdev, uint32_t heap_id)
{
   struct vkbase_ccmd_heap_destroy_req req = {
      .hdr = { .cmd = VKBASE_CCMD_HEAP_DESTROY, .len = sizeof(req) },
      .heap_id = heap_id,
   };
   return win32_ccmd_call(vdev, &req, sizeof(req), NULL, 0);
}

int
kbase_virtio_csg_create(struct kbase_virtio_dev *vdev,
                        uint64_t tiler_mask, uint64_t fragment_mask,
                        uint64_t compute_mask, uint8_t cs_min, uint8_t priority,
                        uint8_t tiler_max, uint8_t fragment_max,
                        uint8_t compute_max, uint8_t csi_handlers,
                        uint64_t dvs_buf, uint32_t *out_csg_id,
                        uint32_t *out_group_uid)
{
   struct vkbase_ccmd_csg_create_req req = {
      .hdr = { .cmd = VKBASE_CCMD_CSG_CREATE, .len = sizeof(req) },
      .tiler_mask = tiler_mask,
      .fragment_mask = fragment_mask,
      .compute_mask = compute_mask,
      .dvs_buf = dvs_buf,
      .cs_min = cs_min,
      .priority = priority,
      .tiler_max = tiler_max,
      .fragment_max = fragment_max,
      .compute_max = compute_max,
      .csi_handlers = csi_handlers,
   };
   struct vkbase_ccmd_csg_create_rsp rsp = {0};
   if (win32_ccmd_call(vdev, &req, sizeof(req), &rsp, sizeof(rsp)) < 0)
      return -1;
   if (rsp.ret || !rsp.csg_id) {
      errno = vkb_response_errno(rsp.ret);
      return -1;
   }
   *out_csg_id = rsp.csg_id;
   if (out_group_uid)
      *out_group_uid = rsp.group_uid;
   return 0;
}

int
kbase_virtio_csg_destroy(struct kbase_virtio_dev *vdev, uint32_t csg_id)
{
   struct vkbase_ccmd_csg_destroy_req req = {
      .hdr = { .cmd = VKBASE_CCMD_CSG_DESTROY, .len = sizeof(req) },
      .csg_id = csg_id,
   };
   return win32_ccmd_call(vdev, &req, sizeof(req), NULL, 0);
}

int
kbase_virtio_queue_create(struct kbase_virtio_dev *vdev,
                          uint32_t csg_id, uint32_t csi_index,
                          uint32_t ring_size, uint8_t priority,
                          uint32_t *out_queue_id, uint64_t *out_ring_gpu_va,
                          uint64_t *out_seqno_gpu_va)
{
   struct vkbase_ccmd_queue_create_req req = {
      .hdr = { .cmd = VKBASE_CCMD_QUEUE_CREATE, .len = sizeof(req) },
      .csg_id = csg_id,
      .csi_index = csi_index,
      .ring_size = ring_size,
      .priority = priority,
   };
   struct vkbase_ccmd_queue_create_rsp rsp = {0};
   if (win32_ccmd_call(vdev, &req, sizeof(req), &rsp, sizeof(rsp)) < 0)
      return -1;
   if (rsp.ret || !rsp.queue_id) {
      errno = vkb_response_errno(rsp.ret);
      return -1;
   }
   *out_queue_id = rsp.queue_id;
   if (out_ring_gpu_va)
      *out_ring_gpu_va = rsp.ring_gpu_va;
   if (out_seqno_gpu_va)
      *out_seqno_gpu_va = rsp.seqno_gpu_va;
   if (rsp.queue_id <= VKBASE_SHMEM_MAX_QUEUES) {
      uint32_t idx = rsp.queue_id - 1u;
      vdev->queue_seqno_va[idx] = rsp.seqno_gpu_va;
      vdev->queue_ring_size[idx] = ring_size;
      vdev->queue_generation[idx]++;
   }
   return 0;
}

int
kbase_virtio_queue_destroy(struct kbase_virtio_dev *vdev, uint32_t queue_id)
{
   struct vkbase_ccmd_queue_destroy_req req = {
      .hdr = { .cmd = VKBASE_CCMD_QUEUE_DESTROY, .len = sizeof(req) },
      .queue_id = queue_id,
   };
   if (queue_id >= 1 && queue_id <= VKBASE_SHMEM_MAX_QUEUES)
      vdev->queue_seqno_va[queue_id - 1u] = 0;
   return win32_ccmd_call(vdev, &req, sizeof(req), NULL, 0);
}

int
kbase_virtio_csf_submit(struct kbase_virtio_dev *vdev,
                        const struct vkbase_csf_submit_entry *entries,
                        uint32_t nr_entries,
                        const void *const *commands,
                        size_t payload_size,
                        bool needs_out_fence,
                        int *out_fence_fd)
{
   (void)needs_out_fence;
   if (out_fence_fd)
      *out_fence_fd = -1;
   size_t hdr_bytes = sizeof(struct vkbase_ccmd_csf_submit_req) +
                      (size_t)nr_entries * sizeof(struct vkbase_csf_submit_entry);
   if (!entries || !nr_entries) {
      errno = EINVAL;
      return -1;
   }
   if (hdr_bytes > VKB_MAX_REQUEST || payload_size > VKB_MAX_REQUEST - hdr_bytes) {
      errno = EMSGSIZE;
      return -1;
   }

   size_t total = vkb_align_sz(hdr_bytes + payload_size, 8);
   _Alignas(8) uint8_t buf[VKB_MAX_REQUEST];
   memset(buf, 0, total);
   struct vkbase_ccmd_csf_submit_req *req = (struct vkbase_ccmd_csf_submit_req *)buf;
   req->hdr.cmd = VKBASE_CCMD_CSF_SUBMIT;
   req->hdr.len = (uint32_t)total;
   req->flags = VKBASE_SUBMIT_FLAG_ACK;
   req->nr_entries = nr_entries;
   memcpy(buf + sizeof(*req), entries,
          (size_t)nr_entries * sizeof(struct vkbase_csf_submit_entry));
   uint8_t *dst = buf + hdr_bytes;
   for (uint32_t i = 0; i < nr_entries; i++) {
      const struct vkbase_csf_submit_entry *entry = &entries[i];
      if (!entry->cmd_size)
         continue;
      if (!commands || !commands[i] || entry->cmd_offset > payload_size ||
          entry->cmd_size > payload_size - entry->cmd_offset) {
         errno = EINVAL;
         return -1;
      }
      memcpy(dst + entry->cmd_offset, commands[i], entry->cmd_size);
   }

   struct vkbase_ccmd_csf_submit_rsp rsp = {0};
   if (win32_ccmd_call(vdev, req, total, &rsp, sizeof(rsp)) < 0)
      return -1;
   if (rsp.ret) {
      errno = vkb_response_errno(rsp.ret);
      return -1;
   }
   return 0;
}

int
kbase_virtio_queue_wait(struct kbase_virtio_dev *vdev,
                        uint32_t queue_id, uint64_t target_seqno,
                        uint64_t timeout_ns, uint64_t *out_current_seqno,
                        mtx_t *lock)
{
   if (queue_id < 1 || queue_id > VKBASE_SHMEM_MAX_QUEUES) {
      errno = EINVAL;
      return -1;
   }
   uint32_t slot = queue_id - 1u;
   const bool trace = vdev->trace_queue;
   if (kbase_virtio_context_status(vdev))
      return -1;
   uint64_t cur = kbase_os_win32_cached_queue_seqno(vdev->os_dev, slot);
   if (!trace && cur >= target_seqno) {
      if (out_current_seqno)
         *out_current_seqno = cur;
      return 0;
   }

   const bool infinite = (timeout_ns == UINT64_MAX);
   uint64_t deadline_ns = 0;
   if (!infinite && timeout_ns > 0) {
      uint64_t now = vdev->os_ops->monotonic_ns();
      deadline_ns = (UINT64_MAX - now < timeout_ns) ? UINT64_MAX : (now + timeout_ns);
   }

   for (;;) {
      uint32_t slice_ms = 0;
      if (infinite) {
         slice_ms = 5000u;
      } else if (timeout_ns > 0) {
         uint64_t now = vdev->os_ops->monotonic_ns();
         if (now >= deadline_ns) {
            if (out_current_seqno)
               *out_current_seqno = cur;
            errno = ETIMEDOUT;
            return -1;
         }
         uint64_t rem_ms = 1 + (deadline_ns - now - 1) / 1000000ull;
         slice_ms = rem_ms > 5000u ? 5000u : (uint32_t)rem_ms;
      }

      if (lock)
         mtx_unlock(lock);
      int ret = kbase_os_win32_poll_queue(vdev->os_dev, slot, target_seqno,
                                          slice_ms, &cur);
      if (lock)
         mtx_lock(lock);

      if (ret == 0) {
         if (trace)
            fprintf(stderr, "VKB ctx=%u queue=%u target=%" PRIu64 " completed=%" PRIu64 "\n",
                    kbase_virtio_ctx_id(vdev), queue_id, target_seqno, cur);
         if (out_current_seqno)
            *out_current_seqno = cur;
         if (cur >= target_seqno)
            return 0;
         errno = ETIMEDOUT;
         return -1;
      }

      if (ret != -ETIMEDOUT || timeout_ns == 0) {
         errno = -ret;
         return -1;
      }
      if (!infinite && vdev->os_ops->monotonic_ns() >= deadline_ns) {
         errno = ETIMEDOUT;
         return -1;
      }
   }
}

int
kbase_virtio_queue_status(struct kbase_virtio_dev *vdev, uint32_t queue_id,
                          struct vkbase_ccmd_queue_status_rsp *out)
{
   struct vkbase_ccmd_queue_status_req req = {
      .hdr = { .cmd = VKBASE_CCMD_QUEUE_STATUS, .len = sizeof(req) },
      .queue_id = queue_id,
   };
   if (win32_ccmd_call(vdev, &req, sizeof(req), out, sizeof(*out)) < 0)
      return -1;
   if (out->ret) {
      errno = out->ret < 0 ? -out->ret : out->ret;
      return -1;
   }
   return 0;
}

int
kbase_virtio_event_signal(struct kbase_virtio_dev *vdev)
{
   struct vkbase_ccmd_event_signal_req req = {
      .hdr = { .cmd = VKBASE_CCMD_EVENT_SIGNAL, .len = sizeof(req) },
   };
   return win32_ccmd_call(vdev, &req, sizeof(req), NULL, 0);
}

int
kbase_virtio_export_sync_file(struct kbase_virtio_dev *vdev,
                              const uint64_t *seqno_vas,
                              const uint64_t *targets,
                              uint32_t count, int *out_fence_fd)
{
   (void)vdev; (void)seqno_vas; (void)targets; (void)count;
   if (out_fence_fd)
      *out_fence_fd = -1;
   errno = ENOTSUP;
   return -1;
}

int
kbase_virtio_scanout_bind(struct kbase_virtio_dev *vdev,
                          uint32_t host_bo_id, uint32_t res_id,
                          uint32_t width, uint32_t height, uint32_t stride,
                          uint32_t fourcc, uint64_t modifier)
{
   struct vkbase_ccmd_scanout_bind_req req = {
      .hdr = { .cmd = VKBASE_CCMD_SCANOUT_BIND, .len = sizeof(req) },
      .bo_id = host_bo_id,
      .res_id = res_id,
      .width = width,
      .height = height,
      .stride = stride,
      .fourcc = fourcc,
      .modifier = modifier,
   };
   struct vkbase_ccmd_scanout_bind_rsp rsp = {0};
   if (win32_ccmd_call(vdev, &req, sizeof(req), &rsp, sizeof(rsp)) < 0)
      return -1;
   if (rsp.ret) {
      errno = vkb_response_errno(rsp.ret);
      return -1;
   }
   return 0;
}

uint64_t
kbase_virtio_queue_completed(struct kbase_virtio_dev *vdev, uint32_t queue_id)
{
   if (!vdev || queue_id < 1 || queue_id > VKBASE_SHMEM_MAX_QUEUES)
      return 0;
   return kbase_os_win32_cached_queue_seqno(vdev->os_dev, queue_id - 1u);
}

uint32_t
kbase_virtio_queue_generation(struct kbase_virtio_dev *vdev, uint32_t queue_id)
{
   if (!vdev || queue_id < 1 || queue_id > VKBASE_SHMEM_MAX_QUEUES)
      return 0;
   return (uint32_t)vdev->queue_generation[queue_id - 1u];
}

bool
kbase_virtio_host_awake(struct kbase_virtio_dev *vdev)
{
   (void)vdev;
   return false;
}

#endif /* _WIN32 */
