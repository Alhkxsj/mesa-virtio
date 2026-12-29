#include "vkb_dxgi.h"
#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>
#include <new>

using Microsoft::WRL::ComPtr;

struct vkb_display {
   HMODULE module;
   HMODULE dxgi;
   ComPtr<ID3D11Device> device;
   ComPtr<ID3D11DeviceContext> context;
   ComPtr<IDXGISwapChain1> chain;
   ComPtr<ID3D11Query> done;
   D3D11_TEXTURE2D_DESC texture;
   BOOL allow_tearing;
};

struct vkb_frame {
   ComPtr<ID3D11Texture2D> texture;
};

static HRESULT
init_display(vkb_display *d, HWND window, UINT width, UINT height, BOOL rgba, UINT64 luid)
{
   d->module = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
   if (!d->module)
      return E_FAIL;
   auto create = reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(
      GetProcAddress(d->module, "D3D11CreateDevice"));
   if (!create)
      return E_FAIL;
   HMODULE dxgi = d->dxgi = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
   if (!dxgi)
      return E_FAIL;
   auto make = reinterpret_cast<decltype(&CreateDXGIFactory1)>(
      GetProcAddress(dxgi, "CreateDXGIFactory1"));
   ComPtr<IDXGIFactory4> factory;
   HRESULT hr = make ? make(IID_PPV_ARGS(&factory)) : E_FAIL;
   if (FAILED(hr))
      return hr;
   LUID id = {static_cast<DWORD>(luid), static_cast<LONG>(luid >> 32)};
   ComPtr<IDXGIAdapter> adapter;
   hr = factory->EnumAdapterByLuid(id, IID_PPV_ARGS(&adapter));
   if (FAILED(hr))
      return hr;
   DXGI_ADAPTER_DESC info = {};
   hr = adapter->GetDesc(&info);
   if (FAILED(hr))
      return hr;
   if (info.VendorId != 0x1af4 || info.AdapterLuid.LowPart != id.LowPart ||
       info.AdapterLuid.HighPart != id.HighPart)
      return DXGI_ERROR_UNSUPPORTED;

   const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
   hr = create(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
               D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1,
               D3D11_SDK_VERSION, &d->device, nullptr, &d->context);
   if (FAILED(hr))
      return hr;

   D3D11_QUERY_DESC query = {D3D11_QUERY_EVENT, 0};
   hr = d->device->CreateQuery(&query, &d->done);
   if (FAILED(hr))
      return hr;

   auto &t = d->texture;
   t.Width = width;
   t.Height = height;
   t.MipLevels = t.ArraySize = t.SampleDesc.Count = 1;
   t.Format = rgba ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
   t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
   t.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

   ComPtr<IDXGIFactory5> factory5;
   if (SUCCEEDED(factory.As(&factory5))) {
      BOOL allow_tearing = FALSE;
      if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,
                                                  &allow_tearing,
                                                  static_cast<UINT>(sizeof(allow_tearing)))))
         d->allow_tearing = allow_tearing;
   }

   DXGI_SWAP_CHAIN_DESC1 desc = {};
   desc.Width = width;
   desc.Height = height;
   desc.Format = t.Format;
   desc.SampleDesc.Count = 1;
   desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
   desc.BufferCount = 2;
   desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
   desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
   if (d->allow_tearing)
      desc.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
   return factory->CreateSwapChainForHwnd(d->device.Get(), window, &desc,
                                          nullptr, nullptr, &d->chain);
}

vkb_display *
vkb_display_create(HWND window, UINT width, UINT height, BOOL rgba, UINT64 luid)
{
   static thread_local bool creating;
   if (creating || !window || !width || !height ||
       width > 16384u || height > 16384u || !luid)
      return nullptr;
   creating = true;
   auto d = new (std::nothrow) vkb_display{};
   if (d && FAILED(init_display(d, window, width, height, rgba, luid))) {
      vkb_display_destroy(d);
      d = nullptr;
   }
   creating = false;
   return d;
}

void
vkb_display_retire(vkb_display *d)
{
   if (d) {
      d->chain.Reset();
      if (d->context)
         d->context->Flush();
   }
}

void
vkb_display_destroy(vkb_display *d)
{
   if (d) {
      HMODULE module = d->module;
      HMODULE dxgi = d->dxgi;
      delete d;
      if (dxgi)
         FreeLibrary(dxgi);
      if (module)
         FreeLibrary(module);
   }
}

vkb_frame *
vkb_frame_create(vkb_display *d, HANDLE *handle)
{
   if (!d || !d->device || !handle)
      return nullptr;
   *handle = nullptr;
   auto f = new (std::nothrow) vkb_frame{};
   ComPtr<IDXGIResource1> resource;
   if (!f || FAILED(d->device->CreateTexture2D(&d->texture, nullptr, &f->texture)) ||
       FAILED(f->texture.As(&resource)) ||
       FAILED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ |
                                          DXGI_SHARED_RESOURCE_WRITE, nullptr, handle))) {
      delete f;
      return nullptr;
   }
   return f;
}

void
vkb_frame_destroy(vkb_frame *frame)
{
   delete frame;
}

HRESULT
vkb_flip(vkb_display *d, vkb_frame *frame, UINT interval)
{
   if (!d || !frame || !d->chain || !d->context || !d->done || !frame->texture)
      return DXGI_ERROR_INVALID_CALL;
   ComPtr<ID3D11Texture2D> back;
   HRESULT hr = d->chain->GetBuffer(0, IID_PPV_ARGS(&back));
   if (FAILED(hr))
      return hr;
   d->context->CopyResource(back.Get(), frame->texture.Get());
   d->context->End(d->done.Get());
   d->context->Flush();
   ULONGLONG start = GetTickCount64();
   unsigned spins = 0;
   while ((hr = d->context->GetData(d->done.Get(), nullptr, 0, 0)) == S_FALSE) {
      ULONGLONG elapsed = GetTickCount64() - start;
      if (elapsed > 5000ULL)
         return DXGI_ERROR_DEVICE_HUNG;
      if (elapsed > 100ULL && d->device) {
         HRESULT removed = d->device->GetDeviceRemovedReason();
         if (FAILED(removed))
            return removed;
      }
      if (spins < 32u) {
         ++spins;
         SwitchToThread();
      } else {
         Sleep(1);
      }
   }
   UINT flags = (interval == 0 && d->allow_tearing) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
   return FAILED(hr) ? hr : d->chain->Present(interval, flags);
}
