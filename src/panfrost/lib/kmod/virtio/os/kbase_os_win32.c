/*
 * Windows ARM64 WDDM 2.2 D3DKMT backend for virtio-kbase OS abstraction layer.
 *
 * Talks directly to vkbase_kmd.sys via D3DKMT escapes, BAR4 linear memory
 * segment allocations (ExplicitResidencyNotification + Lock2), and NT-handle
 * cross-process DMA_HEAP sharing (D3DKMTShareObjects / OpenResourceFromNtHandle).
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef _WIN32

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>

#include "kbase_os.h"
#include "vkb_wddm_abi.h"

struct kbase_os_device {
   D3DKMT_HANDLE h_adapter;
   D3DKMT_HANDLE h_device;
   D3DKMT_HANDLE h_paging_queue;
   D3DKMT_HANDLE h_paging_sync;
   LUID luid;

   uint32_t ctx_id;
   uint32_t gpu_id;
   uint32_t caps;
   uint16_t uapi_major;
   uint16_t uapi_minor;
   uint64_t arena_gpu_va;
   uint64_t arena_size;
   uint64_t vram_size;
   uint32_t csf[6];
   uint32_t group;
   uint32_t props_size;
   uint8_t props_blob[4096];

   CRITICAL_SECTION io_lock;
   uint32_t context_status;
   uint32_t shmem_seq;
   uint64_t queue_seqno[64];
};

struct kbase_os_bo {
   D3DKMT_HANDLE h_resource;
   D3DKMT_HANDLE h_allocation;
   uint32_t kind;
   uint32_t res_id;
   uint32_t host_bo_id;
   uint64_t size;
   uint64_t gpu_va;
   uint64_t arena_offset;
   void *cpu_ptr;
   bool resident;
   bool locked;
};

struct kbase_os_fence {
   HANDLE event_handle;
   volatile uint64_t *monitored_va;
   uint64_t target_value;
};

static int
ntstatus_to_errno(NTSTATUS s)
{
   if (s >= 0)
      return 0;
   switch ((uint32_t)s) {
   case 0xC000000Du: /* STATUS_INVALID_PARAMETER */
      return -EINVAL;
   case 0xC0000017u: /* STATUS_NO_MEMORY */
   case 0xC000009Au: /* STATUS_INSUFFICIENT_RESOURCES */
      return -ENOMEM;
   case 0xC00000BBu: /* STATUS_NOT_SUPPORTED */
      return -ENOSYS;
   case 0xC0000022u: /* STATUS_ACCESS_DENIED */
      return -EACCES;
   case 0xC00000A3u: /* STATUS_DEVICE_NOT_READY */
      return -ENODEV;
   case 0xC00000B5u: /* STATUS_IO_TIMEOUT */
      return -ETIMEDOUT;
   default:
      return -EIO;
   }
}

static uint64_t
win32_monotonic_ns(void)
{
   LARGE_INTEGER freq, ctr;
   if (!QueryPerformanceFrequency(&freq) || !freq.QuadPart ||
       !QueryPerformanceCounter(&ctr))
      return 0;
   uint64_t sec = (uint64_t)(ctr.QuadPart / freq.QuadPart);
   uint64_t rem = (uint64_t)(ctr.QuadPart % freq.QuadPart);
   return sec * 1000000000ull + (rem * 1000000000ull) / (uint64_t)freq.QuadPart;
}

static NTSTATUS
win32_escape(const struct kbase_os_device *dev, uint32_t op, void *pkt, uint32_t pkt_size)
{
   struct vkb_header *h = (struct vkb_header *)pkt;
   h->size = pkt_size;
   h->major = 1;
   h->minor = 0;
   h->op = op;
   h->flags = 0;

   D3DKMT_ESCAPE esc = {0};
   esc.hAdapter = dev->h_adapter;
   esc.hDevice = dev->h_device;
   esc.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
   esc.pPrivateDriverData = pkt;
   esc.PrivateDriverDataSize = pkt_size;
   return D3DKMTEscape(&esc);
}

static int
win32_open_device(const void *native_handle, struct kbase_os_device **out_dev)
{
   if (!out_dev)
      return -EINVAL;

   LUID target_luid = {0};
   if (native_handle)
      memcpy(&target_luid, native_handle, sizeof(target_luid));
   D3DKMT_ENUMADAPTERS list = {0};
   NTSTATUS st = D3DKMTEnumAdapters(&list);
   if (st < 0)
      return ntstatus_to_errno(st);

   D3DKMT_HANDLE matched_adapter = 0;
   LUID matched_luid = {0};

   for (UINT i = 0; i < list.NumAdapters; i++) {
      D3DKMT_HANDLE h = list.Adapters[i].hAdapter;
      bool match = false;
      if (!matched_adapter) {
         if (!native_handle ||
             (list.Adapters[i].AdapterLuid.LowPart == target_luid.LowPart &&
              list.Adapters[i].AdapterLuid.HighPart == target_luid.HighPart)) {
            struct vkb_info_pkt info = {0};
            info.h.size = sizeof(info);
            info.h.major = 1;
            info.h.op = VKB_ESC_QUERY_INFO;
            D3DKMT_ESCAPE esc = {0};
            esc.hAdapter = h;
            esc.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
            esc.pPrivateDriverData = &info;
            esc.PrivateDriverDataSize = sizeof(info);
            if (D3DKMTEscape(&esc) >= 0 && info.capset == 6) {
               matched_adapter = h;
               matched_luid = list.Adapters[i].AdapterLuid;
               match = true;
            }
         }
      }
      if (!match) {
         D3DKMT_CLOSEADAPTER cl = { .hAdapter = h };
         D3DKMTCloseAdapter(&cl);
      }
   }

   if (!matched_adapter)
      return -ENODEV;

   struct kbase_os_device *dev = calloc(1, sizeof(*dev));
   if (!dev) {
      D3DKMT_CLOSEADAPTER cl = { .hAdapter = matched_adapter };
      D3DKMTCloseAdapter(&cl);
      return -ENOMEM;
   }
   dev->h_adapter = matched_adapter;
   dev->luid = matched_luid;
   InitializeCriticalSection(&dev->io_lock);

   D3DKMT_CREATEDEVICE cdev = {0};
   cdev.hAdapter = matched_adapter;
   st = D3DKMTCreateDevice(&cdev);
   if (st < 0)
      goto fail;
   dev->h_device = cdev.hDevice;

   D3DKMT_CREATEPAGINGQUEUE cpq = {0};
   cpq.hDevice = dev->h_device;
   st = D3DKMTCreatePagingQueue(&cpq);
   if (st < 0)
      goto fail;
   dev->h_paging_queue = cpq.hPagingQueue;
   dev->h_paging_sync = cpq.hSyncObject;

   struct vkb_ctx_init_pkt *init = calloc(1, sizeof(*init));
   if (!init) {
      st = (NTSTATUS)0xC0000017u;
      goto fail;
   }
   st = win32_escape(dev, VKB_ESC_CTX_INIT, init, sizeof(*init));
   if (st < 0 || init->ctx_id < 2 || !init->arena_gpu_va) {
      free(init);
      if (st >= 0)
         st = (NTSTATUS)0xC0000001u;
      goto fail;
   }

   dev->ctx_id = init->ctx_id;
   dev->gpu_id = init->gpu_id;
   dev->caps = init->caps;
   dev->uapi_major = init->uapi_major;
   dev->uapi_minor = init->uapi_minor;
   dev->arena_gpu_va = init->arena_gpu_va;
   dev->arena_size = init->arena_size;
   dev->vram_size = init->vram_size;
   memcpy(dev->csf, init->csf, sizeof(dev->csf));
   dev->group = init->group;
   dev->props_size = init->props_size <= sizeof(dev->props_blob)
                        ? init->props_size
                        : (uint32_t)sizeof(dev->props_blob);
   memcpy(dev->props_blob, init->props_blob, dev->props_size);
   free(init);

   *out_dev = dev;
   return 0;

fail:
   if (dev->h_paging_queue) {
      D3DDDI_DESTROYPAGINGQUEUE dpq = { .hPagingQueue = dev->h_paging_queue };
      D3DKMTDestroyPagingQueue(&dpq);
   }
   if (dev->h_device) {
      D3DKMT_DESTROYDEVICE ddev = { .hDevice = dev->h_device };
      D3DKMTDestroyDevice(&ddev);
   }
   if (dev->h_adapter) {
      D3DKMT_CLOSEADAPTER cl = { .hAdapter = dev->h_adapter };
      D3DKMTCloseAdapter(&cl);
   }
   DeleteCriticalSection(&dev->io_lock);
   free(dev);
   return ntstatus_to_errno(st);
}

static void
win32_close_device(struct kbase_os_device *dev)
{
   if (!dev)
      return;
   if (dev->h_paging_queue) {
      D3DDDI_DESTROYPAGINGQUEUE dpq = { .hPagingQueue = dev->h_paging_queue };
      D3DKMTDestroyPagingQueue(&dpq);
   }
   if (dev->h_device) {
      D3DKMT_DESTROYDEVICE ddev = { .hDevice = dev->h_device };
      D3DKMTDestroyDevice(&ddev);
   }
   if (dev->h_adapter) {
      D3DKMT_CLOSEADAPTER cl = { .hAdapter = dev->h_adapter };
      D3DKMTCloseAdapter(&cl);
   }
   DeleteCriticalSection(&dev->io_lock);
   free(dev);
}

static int
win32_query_info(struct kbase_os_device *dev, struct kbase_os_adapter_info *out)
{
   if (!dev || !out)
      return -EINVAL;
   memset(out, 0, sizeof(*out));
   out->luid = ((uint64_t)(uint32_t)dev->luid.HighPart << 32) |
               (uint32_t)dev->luid.LowPart;
   out->gpu_id = dev->gpu_id;
   out->caps = dev->caps;
   out->arena_size = dev->arena_size;
   out->vram_size = dev->vram_size;
   out->uapi_major = dev->uapi_major;
   out->uapi_minor = dev->uapi_minor;
   return 0;
}

static int
win32_context_status(struct kbase_os_device *dev)
{
   if (!dev)
      return -EINVAL;
   EnterCriticalSection(&dev->io_lock);
   uint32_t st = dev->context_status;
   LeaveCriticalSection(&dev->io_lock);
   if (st)
      return -(int)(st <= 4095u ? st : (uint32_t)EIO);
   return 0;
}

static int
win32_submit_ccmd(struct kbase_os_device *dev,
                  const void *req_buf, size_t req_len,
                  void *rsp_buf, size_t rsp_len,
                  bool want_fence, struct kbase_os_fence **out_fence)
{
   (void)want_fence;
   if (out_fence)
      *out_fence = NULL;
   if (!dev || !req_buf || !req_len || req_len > VKB_MAX_REQUEST ||
       rsp_len > VKB_MAX_RESPONSE)
      return -EINVAL;

   struct vkb_ccmd_submit_pkt *pkt = calloc(1, sizeof(*pkt));
   if (!pkt)
      return -ENOMEM;

   pkt->req_len = (uint32_t)req_len;
   pkt->rsp_off = 0;
   pkt->rsp_len = (uint32_t)rsp_len;
   pkt->flags = rsp_len ? VKB_SUBMIT_SYNC_RSP : 0;
   memcpy(pkt->req_data, req_buf, req_len);

   EnterCriticalSection(&dev->io_lock);
   NTSTATUS st = win32_escape(dev, VKB_ESC_CCMD_SUBMIT, pkt, sizeof(*pkt));
   if (st >= 0) {
      dev->context_status = pkt->status;
      dev->shmem_seq = pkt->shmem_seq;
      memcpy(dev->queue_seqno, pkt->queue_seqno, sizeof(dev->queue_seqno));
   }
   LeaveCriticalSection(&dev->io_lock);

   int ret = ntstatus_to_errno(st);
   if (ret == 0 && rsp_buf && rsp_len)
      memcpy(rsp_buf, pkt->rsp_data, rsp_len);
   if (ret == 0 && pkt->status)
      ret = -(int)(pkt->status <= 4095u ? pkt->status : (uint32_t)EIO);
   free(pkt);
   return ret;
}

static int
win32_flush(struct kbase_os_device *dev)
{
   if (!dev)
      return -EINVAL;
   struct vkb_shmem_poll_pkt poll = {0};
   poll.wait_slot = VKB_POLL_SNAPSHOT;

   EnterCriticalSection(&dev->io_lock);
   NTSTATUS st = win32_escape(dev, VKB_ESC_SHMEM_POLL, &poll, sizeof(poll));
   if (st >= 0) {
      dev->context_status = poll.status;
      dev->shmem_seq = poll.shmem_seq;
      memcpy(dev->queue_seqno, poll.queue_seqno, sizeof(dev->queue_seqno));
   }
   LeaveCriticalSection(&dev->io_lock);
   return ntstatus_to_errno(st);
}

uint32_t
kbase_os_win32_ctx_id(struct kbase_os_device *dev)
{
   return dev ? dev->ctx_id : 0;
}

int
kbase_os_win32_query_surface(struct kbase_os_device *dev,
                             uint32_t allocation_handle, struct vkb_surface_pkt *out)
{
   if (!dev || dev->ctx_id < 2 || !allocation_handle || !out)
      return -EINVAL;

   struct vkb_surface_pkt q = {0};
   q.allocation = allocation_handle;
   NTSTATUS st = win32_escape(dev, VKB_ESC_SURFACE_QUERY, &q, sizeof(q));
   if (st < 0)
      return ntstatus_to_errno(st);
   if (q.allocation != allocation_handle || !q.res_id || !q.gpu_va ||
       !q.size || q.gpu_va > UINT64_MAX - q.size)
      return -EIO;

   *out = q;
   return 0;
}

static int
win32_query_bo(struct kbase_os_device *dev, D3DKMT_HANDLE h_alloc,
               struct vkb_bo_query_pkt *out)
{
   memset(out, 0, sizeof(*out));
   out->h_allocation = h_alloc;
   NTSTATUS st = win32_escape(dev, VKB_ESC_BO_QUERY, out, sizeof(*out));
   return ntstatus_to_errno(st);
}

static int
win32_bo_alloc_arena(struct kbase_os_device *dev, uint64_t size,
                     bool cacheable, bool want_wc,
                     struct kbase_os_bo **out_bo,
                     struct kbase_os_bo_desc *out_desc)
{
   (void)want_wc;
   if (!dev || !size || size > UINT64_MAX - 4095 || !out_bo || !out_desc)
      return -EINVAL;

   int ret = 0;
   uint64_t aligned = (size + 4095ull) & ~4095ull;
   struct vkb_alloc_priv priv = {0};
   priv.magic = VKB_ALLOC_MAGIC;
   priv.kind = VKB_ALLOC_ARENA_BO;
   priv.ctx_id = dev->ctx_id;
   priv.bo_size = aligned;
   priv.bo_flags = VKB_BO_CPU_VISIBLE | (cacheable ? VKB_BO_CACHEABLE : 0u);

   D3DDDI_ALLOCATIONINFO2 info = {0};
   info.pPrivateDriverData = &priv;
   info.PrivateDriverDataSize = sizeof(priv);

   D3DKMT_CREATEALLOCATION ca = {0};
   ca.hDevice = dev->h_device;
   ca.NumAllocations = 1;
   ca.pAllocationInfo2 = &info;
   ca.Flags.CreateResource = 1;

   NTSTATUS st = D3DKMTCreateAllocation2(&ca);
   if (st < 0)
      return ntstatus_to_errno(st);

   struct kbase_os_bo *bo = calloc(1, sizeof(*bo));
   if (!bo) {
      D3DKMT_DESTROYALLOCATION2 da = {0};
      da.hDevice = dev->h_device;
      da.hResource = ca.hResource;
      if (!da.hResource) {
         da.phAllocationList = &info.hAllocation;
         da.AllocationCount = 1;
      }
      D3DKMTDestroyAllocation2(&da);
      return -ENOMEM;
   }
   bo->h_resource = ca.hResource;
   bo->h_allocation = info.hAllocation;
   bo->kind = VKB_ALLOC_ARENA_BO;
   bo->size = aligned;

   D3DDDI_MAKERESIDENT mr = {0};
   mr.hPagingQueue = dev->h_paging_queue;
   mr.NumAllocations = 1;
   mr.AllocationList = &bo->h_allocation;
   st = D3DKMTMakeResident(&mr);
   if (st < 0)
      goto fail;
   if (st == (NTSTATUS)0x00000103u) { /* STATUS_PENDING */
      D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {0};
      w.hDevice = dev->h_device;
      w.ObjectCount = 1;
      w.ObjectHandleArray = &dev->h_paging_sync;
      w.FenceValueArray = &mr.PagingFenceValue;
      st = D3DKMTWaitForSynchronizationObjectFromCpu(&w);
      if (st < 0)
         goto fail;
   }
   bo->resident = true;

   D3DKMT_LOCK2 lk = {0};
   lk.hDevice = dev->h_device;
   lk.hAllocation = bo->h_allocation;
   st = D3DKMTLock2(&lk);
   if (st < 0 || !lk.pData) {
      if (st >= 0)
         st = (NTSTATUS)0xC0000001u;
      goto fail;
   }
   bo->locked = true;
   bo->cpu_ptr = lk.pData;

   struct vkb_bo_query_pkt q = {0};
   ret = win32_query_bo(dev, bo->h_allocation, &q);
   if (ret < 0 || !q.gpu_va || !q.res_id) {
      if (ret == 0)
         ret = -EIO;
      goto fail_errno;
   }

   bo->res_id = q.res_id;
   bo->host_bo_id = q.host_bo_id;
   bo->gpu_va = q.gpu_va;
   bo->arena_offset = q.arena_offset;

   memset(out_desc, 0, sizeof(*out_desc));
   out_desc->size = bo->size;
   out_desc->flags = priv.bo_flags;
   out_desc->res_id = bo->res_id;
   out_desc->host_bo_id = bo->host_bo_id;
   out_desc->gpu_va = bo->gpu_va;
   out_desc->cpu_ptr = bo->cpu_ptr;
   *out_bo = bo;
   return 0;

fail:
   ret = ntstatus_to_errno(st);
fail_errno:
   if (bo->locked) {
      D3DKMT_UNLOCK2 ul = { .hDevice = dev->h_device, .hAllocation = bo->h_allocation };
      D3DKMTUnlock2(&ul);
   }
   if (bo->resident) {
      D3DKMT_EVICT ev = {0};
      ev.hDevice = dev->h_device;
      ev.NumAllocations = 1;
      ev.AllocationList = &bo->h_allocation;
      D3DKMTEvict(&ev);
   }
   {
      D3DKMT_DESTROYALLOCATION2 da = {0};
      da.hDevice = dev->h_device;
      da.hResource = bo->h_resource;
      if (!da.hResource) {
         da.phAllocationList = &bo->h_allocation;
         da.AllocationCount = 1;
      }
      D3DKMTDestroyAllocation2(&da);
   }
   free(bo);
   return ret;
}

static int
win32_bo_alloc_shared(struct kbase_os_device *dev, uint64_t size,
                      struct kbase_os_bo **out_bo,
                      struct kbase_os_bo_desc *out_desc)
{
   if (!dev || !size || size > UINT64_MAX - 4095 || !out_bo || !out_desc)
      return -EINVAL;

   uint64_t aligned = (size + 4095ull) & ~4095ull;
   struct vkb_alloc_priv priv = {0};
   priv.magic = VKB_ALLOC_MAGIC;
   priv.kind = VKB_ALLOC_SHARED_DMAHEAP;
   priv.ctx_id = dev->ctx_id;
   priv.bo_size = aligned;
   priv.bo_flags = VKB_BO_SCANOUT;

   D3DDDI_ALLOCATIONINFO2 info = {0};
   info.pPrivateDriverData = &priv;
   info.PrivateDriverDataSize = sizeof(priv);

   D3DKMT_CREATEALLOCATION ca = {0};
   ca.hDevice = dev->h_device;
   ca.NumAllocations = 1;
   ca.pAllocationInfo2 = &info;
   ca.Flags.CreateResource = 1;
   ca.Flags.CreateShared = 1;
   ca.Flags.NtSecuritySharing = 1;

   NTSTATUS st = D3DKMTCreateAllocation2(&ca);
   if (st < 0)
      return ntstatus_to_errno(st);

   struct kbase_os_bo *bo = calloc(1, sizeof(*bo));
   if (!bo) {
      D3DKMT_DESTROYALLOCATION2 da = { .hDevice = dev->h_device, .hResource = ca.hResource };
      D3DKMTDestroyAllocation2(&da);
      return -ENOMEM;
   }
   bo->h_resource = ca.hResource;
   bo->h_allocation = info.hAllocation;
   bo->kind = VKB_ALLOC_SHARED_DMAHEAP;
   bo->size = aligned;

   struct vkb_bo_query_pkt q = {0};
   int ret = win32_query_bo(dev, bo->h_allocation, &q);
   if (ret < 0 || !q.gpu_va || !q.res_id) {
      D3DKMT_DESTROYALLOCATION2 da = { .hDevice = dev->h_device, .hResource = bo->h_resource };
      D3DKMTDestroyAllocation2(&da);
      free(bo);
      return ret < 0 ? ret : -EIO;
   }

   bo->res_id = q.res_id;
   bo->host_bo_id = q.host_bo_id;
   bo->gpu_va = q.gpu_va;

   memset(out_desc, 0, sizeof(*out_desc));
   out_desc->size = bo->size;
   out_desc->flags = priv.bo_flags;
   out_desc->res_id = bo->res_id;
   out_desc->host_bo_id = bo->host_bo_id;
   out_desc->gpu_va = bo->gpu_va;
   *out_bo = bo;
   return 0;
}

static int
win32_bo_export_native(struct kbase_os_device *dev, struct kbase_os_bo *bo,
                       void *out_native_handle, size_t handle_size)
{
   (void)dev;
   if (!bo || !bo->h_resource || !out_native_handle || handle_size < sizeof(HANDLE))
      return -EINVAL;
   OBJECT_ATTRIBUTES oa = {0};
   oa.Length = sizeof(oa);
   HANDLE nt = NULL;
   NTSTATUS st = D3DKMTShareObjects(1, &bo->h_resource, &oa, GENERIC_ALL, &nt);
   if (st < 0 || !nt)
      return st < 0 ? ntstatus_to_errno(st) : -EIO;
   memcpy(out_native_handle, &nt, sizeof(HANDLE));
   return 0;
}

static int
win32_bo_import_native(struct kbase_os_device *dev, const void *native_handle,
                       struct kbase_os_bo **out_bo,
                       struct kbase_os_bo_desc *out_desc)
{
   if (!dev || !native_handle || !out_bo || !out_desc)
      return -EINVAL;
   HANDLE nt = NULL;
   memcpy(&nt, native_handle, sizeof(HANDLE));
   if (!nt)
      return -EINVAL;

   D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE qi = {0};
   qi.hDevice = dev->h_device;
   qi.hNtHandle = nt;
   NTSTATUS st = D3DKMTQueryResourceInfoFromNtHandle(&qi);
   if (st < 0 || qi.NumAllocations != 1)
      return st < 0 ? ntstatus_to_errno(st) : -EINVAL;

   uint8_t *priv_buf = qi.TotalPrivateDriverDataSize ? calloc(1, qi.TotalPrivateDriverDataSize) : NULL;
   uint8_t *res_buf = qi.ResourcePrivateDriverDataSize ? calloc(1, qi.ResourcePrivateDriverDataSize) : NULL;
   uint8_t *rt_buf = qi.PrivateRuntimeDataSize ? calloc(1, qi.PrivateRuntimeDataSize) : NULL;
   if ((qi.TotalPrivateDriverDataSize && !priv_buf) ||
       (qi.ResourcePrivateDriverDataSize && !res_buf) ||
       (qi.PrivateRuntimeDataSize && !rt_buf)) {
      free(priv_buf);
      free(res_buf);
      free(rt_buf);
      return -ENOMEM;
   }
   D3DDDI_OPENALLOCATIONINFO2 open_info = {0};
   D3DKMT_OPENRESOURCEFROMNTHANDLE o = {0};
   o.hDevice = dev->h_device;
   o.hNtHandle = nt;
   o.NumAllocations = 1;
   o.pOpenAllocationInfo2 = &open_info;
   o.pTotalPrivateDriverDataBuffer = priv_buf;
   o.TotalPrivateDriverDataBufferSize = qi.TotalPrivateDriverDataSize;
   o.pResourcePrivateDriverData = res_buf;
   o.ResourcePrivateDriverDataSize = qi.ResourcePrivateDriverDataSize;
   o.pPrivateRuntimeData = rt_buf;
   o.PrivateRuntimeDataSize = qi.PrivateRuntimeDataSize;

   st = D3DKMTOpenResourceFromNtHandle(&o);
   free(priv_buf);
   free(res_buf);
   free(rt_buf);
   if (st < 0)
      return ntstatus_to_errno(st);

   struct kbase_os_bo *bo = calloc(1, sizeof(*bo));
   if (!bo) {
      D3DKMT_DESTROYALLOCATION2 da = { .hDevice = dev->h_device, .hResource = o.hResource };
      D3DKMTDestroyAllocation2(&da);
      return -ENOMEM;
   }
   bo->h_resource = o.hResource;
   bo->h_allocation = open_info.hAllocation;
   bo->kind = VKB_ALLOC_SHARED_DMAHEAP;

   struct vkb_bo_query_pkt q = {0};
   int ret = win32_query_bo(dev, bo->h_allocation, &q);
   if (ret < 0 || !q.gpu_va || !q.res_id) {
      D3DKMT_DESTROYALLOCATION2 da = { .hDevice = dev->h_device, .hResource = bo->h_resource };
      D3DKMTDestroyAllocation2(&da);
      free(bo);
      return ret < 0 ? ret : -EIO;
   }

   bo->res_id = q.res_id;
   bo->host_bo_id = q.host_bo_id;
   bo->gpu_va = q.gpu_va;
   bo->size = q.size;

   memset(out_desc, 0, sizeof(*out_desc));
   out_desc->allocation = bo->h_allocation;
   out_desc->size = bo->size;
   out_desc->flags = VKB_BO_SCANOUT;
   out_desc->res_id = bo->res_id;
   out_desc->host_bo_id = bo->host_bo_id;
   out_desc->gpu_va = bo->gpu_va;
   *out_bo = bo;
   return 0;
}

static void
win32_bo_free(struct kbase_os_device *dev, struct kbase_os_bo *bo)
{
   if (!dev || !bo)
      return;
   if (bo->locked) {
      D3DKMT_UNLOCK2 ul = { .hDevice = dev->h_device, .hAllocation = bo->h_allocation };
      D3DKMTUnlock2(&ul);
   }
   if (bo->resident) {
      D3DKMT_EVICT ev = {0};
      ev.hDevice = dev->h_device;
      ev.NumAllocations = 1;
      ev.AllocationList = &bo->h_allocation;
      D3DKMTEvict(&ev);
   }
   D3DKMT_DESTROYALLOCATION2 da = {0};
   da.hDevice = dev->h_device;
   da.hResource = bo->h_resource;
   if (!da.hResource) {
      da.phAllocationList = &bo->h_allocation;
      da.AllocationCount = 1;
   }
   D3DKMTDestroyAllocation2(&da);
   free(bo);
}

static void
win32_bo_sync_cpu(struct kbase_os_device *dev, struct kbase_os_bo *bo,
                  uint64_t offset, uint64_t size, bool to_device)
{
   (void)dev;
   (void)bo;
   (void)offset;
   (void)size;
   (void)to_device;
   MemoryBarrier();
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
      uint64_t delta_ms = 1 + (abs_timeout_ns - now - 1) / 1000000ull;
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

/* Extended Win32 helpers used by kbase_virtio_win32.c */
int
kbase_os_win32_get_ctx_details(struct kbase_os_device *dev,
                               uint64_t *out_arena_gpu_va,
                               uint32_t out_csf[6],
                               uint32_t *out_group,
                               const uint8_t **out_props_blob,
                               uint32_t *out_props_size)
{
   if (!dev)
      return -EINVAL;
   if (out_arena_gpu_va)
      *out_arena_gpu_va = dev->arena_gpu_va;
   if (out_csf)
      memcpy(out_csf, dev->csf, sizeof(dev->csf));
   if (out_group)
      *out_group = dev->group;
   if (out_props_blob)
      *out_props_blob = dev->props_blob;
   if (out_props_size)
      *out_props_size = dev->props_size;
   return 0;
}

int
kbase_os_win32_poll_queue(struct kbase_os_device *dev,
                          uint32_t slot, uint64_t target, uint32_t timeout_ms,
                          uint64_t *out_current_seqno)
{
   if (!dev)
      return -EINVAL;
   struct vkb_shmem_poll_pkt poll = {0};
   poll.wait_slot = slot;
   poll.wait_target = target;
   poll.timeout_ms = timeout_ms;

   EnterCriticalSection(&dev->io_lock);
   NTSTATUS st = win32_escape(dev, VKB_ESC_SHMEM_POLL, &poll, sizeof(poll));
   if (st >= 0) {
      dev->context_status = poll.status;
      dev->shmem_seq = poll.shmem_seq;
      memcpy(dev->queue_seqno, poll.queue_seqno, sizeof(dev->queue_seqno));
   }
   LeaveCriticalSection(&dev->io_lock);

   int ret = ntstatus_to_errno(st);
   if (ret < 0)
      return ret;
   if (poll.status)
      return -(int)(poll.status <= 4095u ? poll.status : (uint32_t)EIO);
   if (out_current_seqno && slot < 64u)
      *out_current_seqno = poll.queue_seqno[slot];
   return 0;
}

uint64_t
kbase_os_win32_cached_queue_seqno(struct kbase_os_device *dev, uint32_t slot)
{
   if (!dev || slot >= 64u)
      return 0;
   EnterCriticalSection(&dev->io_lock);
   uint64_t seqno = dev->queue_seqno[slot];
   LeaveCriticalSection(&dev->io_lock);
   return seqno;
}

static const struct kbase_os_ops g_win32_ops = {
   .name = "win32-d3dkmt",
   .monotonic_ns = win32_monotonic_ns,
   .open_device = win32_open_device,
   .close_device = win32_close_device,
   .query_info = win32_query_info,
   .context_status = win32_context_status,
   .submit_ccmd = win32_submit_ccmd,
   .flush = win32_flush,
   .bo_alloc_arena = win32_bo_alloc_arena,
   .bo_alloc_shared = win32_bo_alloc_shared,
   .bo_import_native = win32_bo_import_native,
   .bo_export_native = win32_bo_export_native,
   .bo_free = win32_bo_free,
   .bo_sync_cpu = win32_bo_sync_cpu,
   .fence_wait_abs = win32_fence_wait_abs,
   .fence_destroy = win32_fence_destroy,
};

const struct kbase_os_ops *
kbase_os_default_ops(void)
{
   return &g_win32_ops;
}

#endif /* _WIN32 */
