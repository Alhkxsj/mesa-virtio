#pragma once

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

struct vkb_display;
struct vkb_frame;

struct vkb_display *vkb_display_create(HWND window, UINT width, UINT height, BOOL rgba, UINT64 luid);
void vkb_display_retire(struct vkb_display *display);
void vkb_display_destroy(struct vkb_display *display);
struct vkb_frame *vkb_frame_create(struct vkb_display *display, HANDLE *handle);
void vkb_frame_destroy(struct vkb_frame *frame);
HRESULT vkb_flip(struct vkb_display *display, struct vkb_frame *frame, UINT interval);

#ifdef __cplusplus
}
#endif
