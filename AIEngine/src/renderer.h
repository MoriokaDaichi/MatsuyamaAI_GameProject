#pragma once
#include <windows.h>
#include <wrl/client.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <string>
#include <vector>

#include "game.h"
#include "scene.h"

// Minimal native Windows 3D renderer: Direct3D 12 + HLSL (D3DCompile at startup).
// Renders the scene into an offscreen target, copies it to the swapchain, and can
// read the same target back to a PNG for automated visual checks.
class Renderer {
public:
  Renderer() = default;
  ~Renderer();
  Renderer(const Renderer&) = delete;
  Renderer& operator=(const Renderer&) = delete;

  void init(HWND hwnd, int width, int height, const std::string& shaderPath);
  void shutdown();
  void render(const CameraState& cam, const RenderCfg& rc, const std::vector<DrawItem>& items,
              const wchar_t* shotPath);
  int width() const { return width_; }
  int height() const { return height_; }

private:
  static constexpr int kFrames = 2;
  static constexpr DXGI_FORMAT kColorFormat = DXGI_FORMAT_B8G8R8A8_UNORM;

  struct MeshGPU {
    Microsoft::WRL::ComPtr<ID3D12Resource> buf;
    D3D12_VERTEX_BUFFER_VIEW vbv{};
    UINT count = 0;
  };

  void waitForFence(UINT64 value);
  void createMesh(int slot, const std::vector<float>& verts);
  void createMeshes();

  int width_ = 0;
  int height_ = 0;
  int rowPitch_ = 0;

  Microsoft::WRL::ComPtr<IDXGIFactory4> factory_;
  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
  Microsoft::WRL::ComPtr<IDXGISwapChain3> swap_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtvHeap_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> dsvHeap_;
  Microsoft::WRL::ComPtr<ID3D12Resource> offscreen_;
  Microsoft::WRL::ComPtr<ID3D12Resource> depth_;
  Microsoft::WRL::ComPtr<ID3D12Resource> readback_;
  Microsoft::WRL::ComPtr<ID3D12Resource> backbuffers_[kFrames];
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocators_[kFrames];
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> cmd_;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> rootSig_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
  HANDLE fenceEvent_ = nullptr;
  UINT64 fenceValue_ = 0;
  UINT64 frameFence_[kFrames]{};
  D3D12_RESOURCE_STATES bbState_[kFrames]{};
  D3D12_RESOURCE_STATES offscreenState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  MeshGPU meshes_[4];
  bool initialized_ = false;
};
