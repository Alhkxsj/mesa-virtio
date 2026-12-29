/*
 * Pure C11 wire ABI shared with Alhkxsj/virtio-kbase-wddm (vkbase_kmd.sys).
 * Every size and offset is statically asserted to match include/vkb_abi.h.
 * SPDX-License-Identifier: MIT
 */

#ifndef VKB_WDDM_ABI_H_
#define VKB_WDDM_ABI_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VKB_ESC_QUERY_INFO      1u
#define VKB_ESC_RUN_NOP_BENCH   2u
#define VKB_ESC_PROBE_ARENA     3u
#define VKB_ESC_SCANOUT_TEST    4u
#define VKB_ESC_CURSOR_TEST     5u

#define VKB_ESC_CTX_INIT        10u
#define VKB_ESC_CCMD_SUBMIT     11u
#define VKB_ESC_SHMEM_POLL      12u
#define VKB_ESC_BO_QUERY        13u

#define VKB_SUBMIT_SYNC_RSP     1u
#define VKB_POLL_SNAPSHOT       0xffffffffu

#define VKB_ALLOC_MAGIC         0x31424B56u
#define VKB_ALLOC_STANDARD      0u
#define VKB_ALLOC_ARENA_BO      1u
#define VKB_ALLOC_SHARED_DMAHEAP 2u

#define VKB_BO_CPU_VISIBLE      1u
#define VKB_BO_CACHEABLE        2u
#define VKB_BO_SCANOUT          4u

#define VKB_MAX_REQUEST         3840u
#define VKB_MAX_RESPONSE        4096u

struct vkb_header {
   uint32_t size;
   uint16_t major;
   uint16_t minor;
   uint32_t op;
   uint32_t flags;
   uint64_t epoch;
   uint64_t cookie;
};

struct vkb_info_pkt {
   struct vkb_header h;
   uint64_t bar[3];
   uint32_t count;
   uint32_t completed;
   uint32_t gpu;
   uint32_t caps;
   uint32_t queues[2];
   uint32_t capset;
   uint32_t props;
   uint16_t sub_vendor;
   uint16_t sub_system;
   uint32_t width;
   uint32_t height;
   uint32_t scanout_res_id;
   uint32_t active_primary_res_id;
   uint32_t diag_flags;
   uint64_t scanout_va;
};

#define VKB_ESC_SURFACE_QUERY 14u

struct vkb_surface_pkt {
   struct vkb_header h;
   uint32_t allocation, res_id, width, height, stride, format, primary, reserved;
   uint64_t gpu_va, size;
};

#ifdef __cplusplus
static_assert(sizeof(vkb_surface_pkt) == 80);
#else
_Static_assert(sizeof(struct vkb_surface_pkt) == 80, "surface ABI");
#endif

struct vkb_alloc_priv {
   uint32_t magic;
   uint32_t primary;
   uint32_t width;
   uint32_t height;
   uint32_t stride;
   uint32_t format;
   uint32_t fourcc;
   uint32_t vidpn_source_id;
   uint32_t kind;
   uint32_t ctx_id;
   uint64_t bo_size;
   uint32_t bo_flags;
   uint32_t reserved;
};

struct vkb_ctx_init_pkt {
   struct vkb_header h;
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
};

struct vkb_ccmd_submit_pkt {
   struct vkb_header h;
   uint32_t req_len;
   uint32_t rsp_off;
   uint32_t rsp_len;
   uint32_t flags;
   uint8_t req_data[VKB_MAX_REQUEST];
   uint32_t status;
   uint32_t shmem_seq;
   uint64_t queue_seqno[64];
   uint8_t rsp_data[VKB_MAX_RESPONSE];
};

struct vkb_shmem_poll_pkt {
   struct vkb_header h;
   uint32_t wait_slot;
   uint32_t timeout_ms;
   uint64_t wait_target;
   uint32_t status;
   uint32_t shmem_seq;
   uint64_t queue_seqno[64];
};

struct vkb_bo_query_pkt {
   struct vkb_header h;
   uint32_t h_allocation;
   uint32_t res_id;
   uint32_t host_bo_id;
   uint32_t kind;
   uint64_t gpu_va;
   uint64_t size;
   uint64_t arena_offset;
};

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(struct vkb_header) == 32 &&
               offsetof(struct vkb_header, epoch) == 16,
               "vkb_header ABI mismatch");
_Static_assert(sizeof(struct vkb_info_pkt) == 120 &&
               offsetof(struct vkb_info_pkt, sub_vendor) == 88 &&
               offsetof(struct vkb_info_pkt, scanout_va) == 112,
               "vkb_info_pkt ABI mismatch");
_Static_assert(sizeof(struct vkb_alloc_priv) == 56 &&
               offsetof(struct vkb_alloc_priv, kind) == 32 &&
               offsetof(struct vkb_alloc_priv, bo_size) == 40,
               "vkb_alloc_priv ABI mismatch");
_Static_assert(sizeof(struct vkb_ctx_init_pkt) == 4200 &&
               offsetof(struct vkb_ctx_init_pkt, arena_gpu_va) == 48 &&
               offsetof(struct vkb_ctx_init_pkt, props_blob) == 104,
               "vkb_ctx_init_pkt ABI mismatch");
_Static_assert(sizeof(struct vkb_ccmd_submit_pkt) == 8504 &&
               offsetof(struct vkb_ccmd_submit_pkt, req_data) == 48 &&
               offsetof(struct vkb_ccmd_submit_pkt, queue_seqno) == 3896 &&
               offsetof(struct vkb_ccmd_submit_pkt, rsp_data) == 4408,
               "vkb_ccmd_submit_pkt ABI mismatch");
_Static_assert(sizeof(struct vkb_shmem_poll_pkt) == 568 &&
               offsetof(struct vkb_shmem_poll_pkt, wait_target) == 40 &&
               offsetof(struct vkb_shmem_poll_pkt, queue_seqno) == 56,
               "vkb_shmem_poll_pkt ABI mismatch");
_Static_assert(sizeof(struct vkb_bo_query_pkt) == 72 &&
               offsetof(struct vkb_bo_query_pkt, h_allocation) == 32 &&
               offsetof(struct vkb_bo_query_pkt, gpu_va) == 48,
               "vkb_bo_query_pkt ABI mismatch");
#endif

#ifdef __cplusplus
}
#endif

#endif /* VKB_WDDM_ABI_H_ */
