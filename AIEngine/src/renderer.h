#pragma once
#include <windows.h>
#include <wrl/client.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <cstddef>
#include <string>
#include <vector>

#include "game.h"
#include "gpu_device.h"
#include "scene.h"
#include "scene_gpu.h"

// Native Windows runtime renderer: owns device/queue/swapchain and presents the scene drawn by SceneGpu.
// Renders the scene into SceneGpu's offscreen target, copies it to the swapchain, and can read it back
// to a PNG for automated visual checks.
class Renderer {
public:
  Renderer() = default;
  ~Renderer();
  Renderer(const Renderer&) = delete;
  Renderer& operator=(const Renderer&) = delete;

  void init(HWND hwnd, int width, int height, const std::string& shaderPath,
            const GpuDeviceOptions& gpuOptions = GpuDeviceOptions{});
  void shutdown();
  // Drains new D3D12 debug-layer ERROR/CORRUPTION messages to stderr and counts them (no-op without --gpu-debug).
  void pollGpuErrors();
  const std::string& adapterName() const { return adapterName_; }
  bool debugLayerActive() const { return debugLayerActive_; }
  std::size_t gpuErrorCount() const { return gpuErrorCount_; }
  // grabDownscaled: optional output for GIF recording (downscaled BGRA frame, box filtered from the color target).
  void render(const CameraState& cam, const RenderCfg& rc, const std::vector<DrawItem>& items,
              const wchar_t* shotPath, const HudFrameInput* hud = nullptr,
              std::vector<uint8_t>* grabDownscaled = nullptr, int grabW = 320, int grabH = 180);
  int width() const { return width_; }
  int height() const { return height_; }

private:
  static constexpr int kFrames = 2;
  static constexpr DXGI_FORMAT kColorFormat = DXGI_FORMAT_B8G8R8A8_UNORM;

  void waitForFence(UINT64 value);

  int width_ = 0;
  int height_ = 0;
  int rowPitch_ = 0;

  Microsoft::WRL::ComPtr<IDXGIFactory4> factory_;
  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  Microsoft::WRL::ComPtr<ID3D12InfoQueue> infoQueue_;
  std::string adapterName_;
  bool debugLayerActive_ = false;
  std::size_t gpuErrorCount_ = 0;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
  Microsoft::WRL::ComPtr<IDXGISwapChain3> swap_;
  Microsoft::WRL::ComPtr<ID3D12Resource> readback_;
  Microsoft::WRL::ComPtr<ID3D12Resource> backbuffers_[kFrames];
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocators_[kFrames];
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> cmd_;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
  HANDLE fenceEvent_ = nullptr;
  UINT64 fenceValue_ = 0;
  UINT64 frameFence_[kFrames]{};
  D3D12_RESOURCE_STATES bbState_[kFrames]{};
  SceneGpu scene_;
  bool initialized_ = false;
};
