#pragma once
#include <windows.h>
#include <wrl/client.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>

#include <cstddef>
#include <string>
#include <vector>

// Shared D3D12 device creation for the runtime (Renderer) and Studio (Dx12Host).
// Handles the debug layer (enabled before device creation), GPU selection by performance preference,
// and the WARP software adapter. The selected adapter name is returned for logging/reports.
struct GpuDeviceOptions {
  bool debugLayer = false;
  bool warp = false;
};

struct GpuDevice {
  Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  Microsoft::WRL::ComPtr<ID3D12InfoQueue> infoQueue;  // set only when the debug layer is active
  std::string adapterName;
  bool debugLayerActive = false;
};

// Creates the DXGI factory and D3D12 device. Returns false with a Japanese error message on failure.
bool createGpuDevice(const GpuDeviceOptions& options, GpuDevice& out, std::string& err);

// Drains every stored message from the info queue, appends formatted ERROR/CORRUPTION lines to out,
// and clears the queue. Returns the number of appended error lines. Safe to call with nullptr.
std::size_t drainGpuErrors(ID3D12InfoQueue* infoQueue, std::vector<std::string>& out);
