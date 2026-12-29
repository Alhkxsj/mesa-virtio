/**************************************************************************
 *
 * Copyright 2012-2021 VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * DxgiFns.cpp --
 *    DXGI related functions.
 */

#include <stdio.h>

#include "DxgiFns.h"
#include "Format.h"
#include "State.h"

#include "Debug.h"

#include "util/format/u_format.h"
#include "util/box.h"
#include "util/u_framebuffer.h"


/*
 * ----------------------------------------------------------------------
 *
 * _Present --
 *
 *    This is turned into kernel callbacks rather than directly emitted
 *    as fifo packets.
 *
 * ----------------------------------------------------------------------
 */

static HRESULT
FlushForDxgi(struct pipe_context *pipe)
{
   struct pipe_fence_handle *fence = nullptr;
   pipe->flush(pipe, &fence, 0);
   if (!fence)
      return S_OK;
   auto screen = pipe->screen;
   bool done = screen->fence_finish(screen, pipe, fence, UINT64_MAX);
   screen->fence_reference(screen, &fence, nullptr);
   return done ? S_OK : DXGI_ERROR_DEVICE_REMOVED;
}

HRESULT APIENTRY
_ResolveSharedResource(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE *data)
{
   if (!data || !data->hDevice || !data->hResource)
      return E_INVALIDARG;
   return FlushForDxgi(CastDevice(data->hDevice)->pipe);
}

HRESULT APIENTRY
_Present(DXGI_DDI_ARG_PRESENT *pPresentData)
{

   LOG_ENTRYPOINT();

   if (!pPresentData || !pPresentData->hDevice || !pPresentData->hSurfaceToPresent)
      return E_INVALIDARG;

   struct Device *device = CastDevice(pPresentData->hDevice);
   Resource *pSrcResource = CastResource(pPresentData->hSurfaceToPresent);

   auto &cb = device->KTCallbacks;
   if (!device->pDXGIBaseCallbacks || !device->pDXGIBaseCallbacks->pfnPresentCb ||
       !cb.pfnCreateContextCb || !cb.pfnDestroyContextCb ||
       !pSrcResource || !pSrcResource->runtime_allocation || pPresentData->SrcSubResourceIndex ||
       pPresentData->DstSubResourceIndex)
      return DXGI_ERROR_UNSUPPORTED;

   DXGIDDICB_PRESENT args = {};
   args.hSrcAllocation = pSrcResource->runtime_allocation;
   if (pPresentData->hDstResource) {
      args.hDstAllocation = CastResource(pPresentData->hDstResource)->runtime_allocation;
      if (!args.hDstAllocation)
         return E_INVALIDARG;
   }
   if (!device->presentContext) {
      D3DDDICB_CREATECONTEXT create = {};
      create.EngineAffinity = 1;
      HRESULT hr = cb.pfnCreateContextCb(device->hDevice, &create);
      if (FAILED(hr))
         return hr;
      device->presentContext = create.hContext;
   }
   HRESULT result = FlushForDxgi(device->pipe);
   if (FAILED(result))
      return result;
   args.hContext = device->presentContext;
   args.pDXGIContext = pPresentData->pDXGIContext;
   return device->pDXGIBaseCallbacks->pfnPresentCb(device->hDevice, &args);
}


/*
 * ----------------------------------------------------------------------
 *
 * _GetGammaCaps --
 *
 *    Return gamma capabilities.
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
_GetGammaCaps( DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS *GetCaps )
{
   LOG_ENTRYPOINT();

   if (!GetCaps || !GetCaps->pGammaCapabilities)
      return E_INVALIDARG;

   DXGI_GAMMA_CONTROL_CAPABILITIES *pCaps = GetCaps->pGammaCapabilities;

   pCaps->ScaleAndOffsetSupported = false;
   pCaps->MinConvertedValue = 0.0;
   pCaps->MaxConvertedValue = 1.0;
   pCaps->NumGammaControlPoints = 17;

   for (UINT i = 0; i < pCaps->NumGammaControlPoints; i++) {
      pCaps->ControlPointPositions[i] = (float)i / (float)(pCaps->NumGammaControlPoints - 1);
   }

   return S_OK;
}


/*
 * ----------------------------------------------------------------------
 *
 * _SetDisplayMode --
 *
 *    Set the resource that is used to scan out to the display.
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
_SetDisplayMode( DXGI_DDI_ARG_SETDISPLAYMODE *SetDisplayMode )
{
   LOG_ENTRYPOINT();

   if (!SetDisplayMode)
      return E_INVALIDARG;

   Device *device = CastDevice(SetDisplayMode->hDevice);
   Resource *primary = CastResource(SetDisplayMode->hResource);
   if (!device || !primary || !primary->scanout_primary ||
       !primary->runtime_allocation || SetDisplayMode->SubResourceIndex ||
       !device->KTCallbacks.pfnSetDisplayModeCb)
      return DXGI_ERROR_UNSUPPORTED;

   D3DDDICB_SETDISPLAYMODE mode = {};
   mode.hPrimaryAllocation = primary->runtime_allocation;
   return device->KTCallbacks.pfnSetDisplayModeCb(device->hDevice, &mode);
}



/*
 * ----------------------------------------------------------------------
 *
 * _SetResourcePriority --
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
_SetResourcePriority( DXGI_DDI_ARG_SETRESOURCEPRIORITY *SetResourcePriority )
{
   LOG_ENTRYPOINT();

   /* ignore */

   return S_OK;
}


/*
 * ----------------------------------------------------------------------
 *
 * _QueryResourceResidency --
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
_QueryResourceResidency( DXGI_DDI_ARG_QUERYRESOURCERESIDENCY *QueryResourceResidency )
{
   LOG_ENTRYPOINT();

   if (!QueryResourceResidency ||
       (QueryResourceResidency->Resources > 0 && !QueryResourceResidency->pStatus))
      return E_INVALIDARG;

   for (UINT i = 0; i < QueryResourceResidency->Resources; ++i) {
      QueryResourceResidency->pStatus[i] = DXGI_DDI_RESIDENCY_FULLY_RESIDENT;
   }

   return S_OK;
}


/*
 * ----------------------------------------------------------------------
 *
 * _RotateResourceIdentities --
 *
 *    Rotate a list of resources by recreating their views with
 *    the updated rotations.
 *
 * ----------------------------------------------------------------------
 */

static bool
ResourceInRotationSet(const Resource *target,
                      const DXGI_DDI_HRESOURCE *resources,
                      UINT count)
{
   if (!target)
      return false;
   for (UINT i = 0; i < count; ++i) {
      if (CastResource(resources[i]) == target)
         return true;
   }
   return false;
}

HRESULT APIENTRY
_RotateResourceIdentities( DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *RotateResourceIdentities )
{
   LOG_ENTRYPOINT();

   if (!RotateResourceIdentities)
      return E_INVALIDARG;
   const UINT count = RotateResourceIdentities->Resources;
   if (count <= 1)
      return S_OK;
   if (!RotateResourceIdentities->pResources)
      return E_INVALIDARG;

   Device *device = CastDevice(RotateResourceIdentities->hDevice);
   if (!device || !device->pipe)
      return E_INVALIDARG;
   struct pipe_context *pipe = device->pipe;

   for (UINT i = 0; i < count; ++i) {
      Resource *r = CastResource(RotateResourceIdentities->pResources[i]);
      if (!r || !r->resource)
         return E_INVALIDARG;
   }

   /* Submit any pending draws against the pre-rotation backing buffers
    * before exchanging underlying allocations and views. */
   pipe->flush(pipe, NULL, 0);

   /* Rotate underlying backing allocations and pipe_resources left by 1
    * ([0..N-1] <- [1..N-1, 0]). Per WDDM RotateResourceIdentitiesDXGI,
    * runtime resource handles (shared_runtime_resource) are NOT swapped. */
   Resource *first = CastResource(RotateResourceIdentities->pResources[0]);
   struct pipe_resource *first_res = first->resource;
   D3DKMT_HANDLE first_alloc = first->runtime_allocation;
   bool first_primary = first->scanout_primary;

   for (UINT i = 0; i + 1 < count; ++i) {
      Resource *dst = CastResource(RotateResourceIdentities->pResources[i]);
      Resource *src = CastResource(RotateResourceIdentities->pResources[i + 1]);
      dst->resource = src->resource;
      dst->runtime_allocation = src->runtime_allocation;
      dst->scanout_primary = src->scanout_primary;
   }

   Resource *last = CastResource(RotateResourceIdentities->pResources[count - 1]);
   last->resource = first_res;
   last->runtime_allocation = first_alloc;
   last->scanout_primary = first_primary;

   bool stage_dirty[MESA_SHADER_STAGES] = {};
   for (UINT i = 0; i < count; ++i) {
      Resource *r = CastResource(RotateResourceIdentities->pResources[i]);
      r->rotated = true;
      if (r->rtv_list.next) {
         list_for_each_entry(RenderTargetView, rtv, &r->rtv_list, link) {
            pipe_resource_reference(&rtv->surface.texture, r->resource);
         }
      }
      if (r->dsv_list.next) {
         list_for_each_entry(DepthStencilView, dsv, &r->dsv_list, link) {
            pipe_resource_reference(&dsv->surface.texture, r->resource);
         }
      }
      if (r->srv_list.next) {
         list_for_each_entry(ShaderResourceView, srv, &r->srv_list, link) {
            struct pipe_sampler_view *old_view = srv->handle;
            struct pipe_sampler_view *new_view =
               r->resource ? pipe->create_sampler_view(pipe, r->resource, &srv->tmpl) : NULL;
            srv->handle = new_view;
            for (unsigned s = 0; s < MESA_SHADER_STAGES; ++s) {
               for (unsigned slot = 0; slot < PIPE_MAX_SHADER_SAMPLER_VIEWS; ++slot) {
                  if (device->bound_srvs[s][slot] == srv) {
                     device->sampler_views[s][slot] = new_view;
                     stage_dirty[s] = true;
                  }
               }
            }
            if (old_view)
               pipe->sampler_view_release(pipe, old_view);
         }
      }
   }

   bool fb_dirty = false;
   for (unsigned i = 0; i < PIPE_MAX_COLOR_BUFS; ++i) {
      RenderTargetView *rtv = device->bound_rtvs[i];
      if (rtv && ResourceInRotationSet(rtv->owner, RotateResourceIdentities->pResources, count)) {
         struct pipe_resource *old_tex = device->fb.cbufs[i].texture;
         if (rtv->surface.texture) {
            device->fb.cbufs[i] = rtv->surface;
            device->fb.cbufs[i].texture = old_tex;
            pipe_resource_reference(&device->fb.cbufs[i].texture, rtv->surface.texture);
         } else {
            pipe_resource_reference(&device->fb.cbufs[i].texture, NULL);
            memset(&device->fb.cbufs[i], 0, sizeof(device->fb.cbufs[i]));
         }
         fb_dirty = true;
      }
   }
   if (device->bound_dsv &&
       ResourceInRotationSet(device->bound_dsv->owner, RotateResourceIdentities->pResources, count)) {
      struct pipe_resource *old_tex = device->fb.zsbuf.texture;
      if (device->bound_dsv->surface.texture) {
         device->fb.zsbuf = device->bound_dsv->surface;
         device->fb.zsbuf.texture = old_tex;
         pipe_resource_reference(&device->fb.zsbuf.texture, device->bound_dsv->surface.texture);
      } else {
         pipe_resource_reference(&device->fb.zsbuf.texture, NULL);
         memset(&device->fb.zsbuf, 0, sizeof(device->fb.zsbuf));
      }
      fb_dirty = true;
   }
   if (fb_dirty) {
      unsigned nr_cbufs = 0;
      for (unsigned i = 0; i < PIPE_MAX_COLOR_BUFS; ++i) {
         if (device->fb.cbufs[i].texture)
            nr_cbufs = i + 1;
      }
      device->fb.nr_cbufs = nr_cbufs;
      unsigned width, height;
      util_framebuffer_min_size(&device->fb, &width, &height);
      device->fb.width = width;
      device->fb.height = height;
      pipe->set_framebuffer_state(pipe, &device->fb);
   }

   for (unsigned s = 0; s < MESA_SHADER_STAGES; ++s) {
      if (stage_dirty[s]) {
         pipe->set_sampler_views(pipe, (enum mesa_shader_stage)s, 0,
                                 PIPE_MAX_SHADER_SAMPLER_VIEWS, 0,
                                 device->sampler_views[s]);
      }
   }

   return S_OK;
}


/*
 * ----------------------------------------------------------------------
 *
 * _Blt --
 *
 *    Do a blt between two subresources. Apply MSAA resolve, format
 *    conversion and stretching.
 *
 * ----------------------------------------------------------------------
 */

static bool
DxgiBltColorFormat(enum pipe_format format)
{
   switch (util_format_linear(format)) {
   case PIPE_FORMAT_B8G8R8A8_UNORM:
   case PIPE_FORMAT_B8G8R8X8_UNORM:
   case PIPE_FORMAT_R8G8B8A8_UNORM:
      return true;
   default:
      return false;
   }
}

HRESULT APIENTRY
_Blt(DXGI_DDI_ARG_BLT *Blt)
{
   LOG_ENTRYPOINT();

   if (!Blt)
      return E_INVALIDARG;

   Device *device = CastDevice(Blt->hDevice);
   Resource *source = CastResource(Blt->hSrcResource);
   Resource *destination = CastResource(Blt->hDstResource);
   const auto flags = Blt->Flags;
   if (!device || !device->pipe || !source || !destination || flags.Reserved ||
       Blt->Rotate < DXGI_DDI_MODE_ROTATION_IDENTITY ||
       Blt->Rotate > DXGI_DDI_MODE_ROTATION_ROTATE270 ||
       Blt->SrcSubresource || Blt->DstSubresource ||
       !destination->runtime_allocation ||
       (!flags.Present && !destination->scanout_primary)) {
      return DXGI_ERROR_UNSUPPORTED;
   }

   struct pipe_resource *src = source->resource;
   struct pipe_resource *dst = destination->resource;
   if (!src || !dst || src == dst || src->target != PIPE_TEXTURE_2D || dst->target != PIPE_TEXTURE_2D ||
       !DxgiBltColorFormat(src->format) || !DxgiBltColorFormat(dst->format) ||
       (!flags.Convert && util_format_linear(src->format) != util_format_linear(dst->format)) ||
       (src->nr_samples > 1) != bool(flags.Resolve) || dst->nr_samples > 1 ||
       src->last_level || dst->last_level) {
      return DXGI_ERROR_UNSUPPORTED;
   }

   /* Clamp transient live-resize/minimize destination rects cleanly instead of
    * failing with DXGI_ERROR_UNSUPPORTED and tearing down the SwapChain. */
   INT dstLeft = Blt->DstLeft;
   INT dstTop = Blt->DstTop;
   INT dstRight = Blt->DstRight;
   INT dstBottom = Blt->DstBottom;
   if (dstLeft < 0) dstLeft = 0;
   if (dstTop < 0) dstTop = 0;
   if (dstRight > (INT)dst->width0) dstRight = (INT)dst->width0;
   if (dstBottom > (INT)dst->height0) dstBottom = (INT)dst->height0;
   if (dstRight <= dstLeft || dstBottom <= dstTop) {
      device->pipe->flush(device->pipe, NULL, 0);
      return S_OK;
   }

   const unsigned width = (unsigned)(dstRight - dstLeft);
   const unsigned height = (unsigned)(dstBottom - dstTop);
   const unsigned quarterTurns = Blt->Rotate - DXGI_DDI_MODE_ROTATION_IDENTITY;
   const unsigned rotatedWidth = quarterTurns & 1 ? src->height0 : src->width0;
   const unsigned rotatedHeight = quarterTurns & 1 ? src->width0 : src->height0;
   const bool clamped = (dstLeft != Blt->DstLeft || dstTop != Blt->DstTop ||
                         dstRight != Blt->DstRight || dstBottom != Blt->DstBottom);
   if (!flags.Stretch && !clamped && (width != rotatedWidth || height != rotatedHeight)) {
      return DXGI_ERROR_UNSUPPORTED;
   }

   struct pipe_context *pipe = device->pipe;
   struct pipe_screen *screen = pipe->screen;
   if (flags.Resolve && !screen->caps.texture_multisample)
      return DXGI_ERROR_UNSUPPORTED;

   /* DXGI preserves encoded sRGB values when the destination is linear UNORM. */
   const enum pipe_format srcFormat = util_format_is_srgb(dst->format) ? src->format :
                                                                        util_format_linear(src->format);
   if (!screen->is_format_supported(screen, srcFormat, src->target, src->nr_samples,
                                    src->nr_storage_samples, PIPE_BIND_SAMPLER_VIEW) ||
       !screen->is_format_supported(screen, dst->format, dst->target, dst->nr_samples,
                                    dst->nr_storage_samples, PIPE_BIND_RENDER_TARGET))
      return DXGI_ERROR_UNSUPPORTED;

   struct pipe_blit_info info = {};
   info.src.resource = src;
   info.src.format = srcFormat;
   if (!flags.Stretch && clamped && !quarterTurns) {
      const unsigned copyW = MIN2(width, src->width0);
      const unsigned copyH = MIN2(height, src->height0);
      u_box_origin_2d(copyW, copyH, &info.src.box);
      u_box_2d(dstLeft, dstTop, copyW, copyH, &info.dst.box);
   } else {
      u_box_origin_2d(src->width0, src->height0, &info.src.box);
      u_box_2d(dstLeft, dstTop, width, height, &info.dst.box);
   }
   info.dst.resource = dst;
   info.dst.format = dst->format;
   info.mask = PIPE_MASK_RGBA;
   info.filter = (flags.Stretch || (clamped && quarterTurns)) ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
   /* Gallium resolves the samples in the same draw that writes the
    * destination, including scaling or a format conversion if requested. */
   if (quarterTurns) {
      return DXGI_ERROR_UNSUPPORTED;
   } else {
      pipe->blit(pipe, &info);
   }
   return FlushForDxgi(pipe);
}
