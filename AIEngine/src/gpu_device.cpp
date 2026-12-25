#include "gpu_device.h"

#include <dxgi1_6.h>

#include <cstdio>
#include <utility>

using Microsoft::WRL::ComPtr;

namespace {

constexpr D3D_FEATURE_LEVEL kFeatureLevel = D3D_FEATURE_LEVEL_11_0;

std::string hrText(HRESULT hr) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "0x%08X", static_cast<unsigned>(hr));
  return std::string(buf);
}

std::string wideToUtf8(const wchar_t* text) {
  if (!text || !*text) return std::string();
  const int len = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (len <= 1) return std::string();
  std::string out(static_cast<std::size_t>(len - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), len - 1, nullptr, nullptr);
  return out;
}

bool isSoftwareAdapter(IDXGIAdapter1* adapter) {
  DXGI_ADAPTER_DESC1 desc{};
  if (FAILED(adapter->GetDesc1(&desc))) return false;
  return (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
}

std::string adapterNameOf(IDXGIAdapter1* adapter) {
  DXGI_ADAPTER_DESC1 desc{};
  if (FAILED(adapter->GetDesc1(&desc))) return std::string();
  return wideToUtf8(desc.Description);
}

bool tryCreateDevice(IDXGIAdapter1* adapter, ComPtr<ID3D12Device>& device) {
  ComPtr<ID3D12Device> created;
  const HRESULT hr = D3D12CreateDevice(adapter, kFeatureLevel, IID_PPV_ARGS(&created));
  if (FAILED(hr)) return false;
  device = std::move(created);
  return true;
}

// Picks the first hardware adapter in the requested preference order, then falls back to the legacy order.
bool selectHardwareAdapter(IDXGIFactory4* factory, ComPtr<ID3D12Device>& device, std::string& adapterName,
                           std::string& err) {
  ComPtr<IDXGIFactory6> factory6;
  if (SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(&factory6)))) {
    for (UINT i = 0;; ++i) {
      ComPtr<IDXGIAdapter1> adapter;
      const HRESULT hr =
          factory6->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
      if (hr == DXGI_ERROR_NOT_FOUND) break;
      if (FAILED(hr)) break;
      if (isSoftwareAdapter(adapter.Get())) continue;
      if (tryCreateDevice(adapter.Get(), device)) {
        adapterName = adapterNameOf(adapter.Get());
        return true;
      }
    }
  }
  for (UINT i = 0;; ++i) {
    ComPtr<IDXGIAdapter1> adapter;
    if (factory->EnumAdapters1(i, adapter.GetAddressOf()) == DXGI_ERROR_NOT_FOUND) break;
    if (isSoftwareAdapter(adapter.Get())) continue;
    if (tryCreateDevice(adapter.Get(), device)) {
      adapterName = adapterNameOf(adapter.Get());
      return true;
    }
  }
  err = "D3D12 対応 GPU が見つかりません（D3D12CreateDevice に失敗しました）";
  return false;
}

}  // namespace

bool createGpuDevice(const GpuDeviceOptions& options, GpuDevice& out, std::string& err) {
  out = GpuDevice{};

  if (options.debugLayer) {
    ComPtr<ID3D12Debug> debug;
    const HRESULT hr = D3D12GetDebugInterface(IID_PPV_ARGS(&debug));
    if (FAILED(hr) || !debug) {
      err = "D3D12 デバッグレイヤーを有効にできません（HRESULT " + hrText(hr) +
            "）。Windows の「設定 > システム > オプション機能」から「グラフィックス ツール」を追加してください。";
      return false;
    }
    debug->EnableDebugLayer();
  }

  ComPtr<IDXGIFactory4> factory;
  {
    const HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
      err = "CreateDXGIFactory1 failed (HRESULT " + hrText(hr) + ")";
      return false;
    }
  }

  ComPtr<ID3D12Device> device;
  std::string adapterName;
  if (options.warp) {
    ComPtr<IDXGIAdapter1> adapter;
    const HRESULT hr = factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter));
    if (FAILED(hr) || !adapter) {
      err = "WARP アダプタを取得できません (HRESULT " + hrText(hr) + ")";
      return false;
    }
    if (!tryCreateDevice(adapter.Get(), device)) {
      err = "D3D12CreateDevice (WARP) failed";
      return false;
    }
    adapterName = adapterNameOf(adapter.Get());
  } else if (!selectHardwareAdapter(factory.Get(), device, adapterName, err)) {
    return false;
  }

  ComPtr<ID3D12InfoQueue> infoQueue;
  if (options.debugLayer) {
    const HRESULT hr = device.As(&infoQueue);
    if (FAILED(hr) || !infoQueue) {
      err = "ID3D12InfoQueue を取得できません (HRESULT " + hrText(hr) + ")";
      return false;
    }
  }

  out.factory = std::move(factory);
  out.device = std::move(device);
  out.infoQueue = std::move(infoQueue);
  out.adapterName = std::move(adapterName);
  out.debugLayerActive = options.debugLayer;
  return true;
}

std::size_t drainGpuErrors(ID3D12InfoQueue* infoQueue, std::vector<std::string>& out) {
  if (!infoQueue) return 0;
  const UINT64 count = infoQueue->GetNumStoredMessages();
  std::size_t errors = 0;
  for (UINT64 i = 0; i < count; ++i) {
    SIZE_T bytes = 0;
    if (FAILED(infoQueue->GetMessage(i, nullptr, &bytes)) || bytes == 0) continue;
    std::vector<unsigned char> buffer(bytes);
    D3D12_MESSAGE* msg = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
    if (FAILED(infoQueue->GetMessage(i, msg, &bytes))) continue;
    if (msg->Severity != D3D12_MESSAGE_SEVERITY_ERROR && msg->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION) continue;
    const char* severity = msg->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION ? "CORRUPTION" : "ERROR";
    std::string line = std::string("[gpu-error] ") + severity + " (ID " + std::to_string(msg->ID) + "): " +
                       (msg->pDescription ? msg->pDescription : "");
    out.push_back(std::move(line));
    ++errors;
  }
  infoQueue->ClearStoredMessages();
  return errors;
}
