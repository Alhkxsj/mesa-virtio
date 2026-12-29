#pragma once

#ifdef _WIN32
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct pan_kmod_dev;
struct vkb_surface_pkt;
uint32_t kbase_kmod_virtio_ctx_id(struct pan_kmod_dev *dev);
int kbase_kmod_query_surface(struct pan_kmod_dev *dev,
                             uint32_t allocation_handle, struct vkb_surface_pkt *out);

#ifdef __cplusplus
}
#endif
#endif
