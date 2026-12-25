#pragma once
#include <windows.h>
#include <wrl/client.h>
#include <d3d12.h>

#include <cstdint>
#include <string>
#include <vector>

#include "hud.h"

class FontAtlas;

struct HudVertex {
  float x = 0.0f;
  float y = 0.0f;
  float u = 0.0f;
  float v = 0.0f;
  float r = 1.0f;
  float g = 1.0f;
  float b = 1.0f;
  float a = 1.0f;
};

// Dedicated 2D pass (HudVSMain / HudPSMain in shaders/basic.hlsl): alpha-blended text, rectangles and bars
// drawn straight into the SceneGpu offscreen color target, so runtime screenshots and the Studio viewport share
// the exact same HUD rendering.
class HudGpu {
public:
  HudGpu() = default;
  ~HudGpu();
  HudGpu(const HudGpu&) = delete;
  HudGpu& operator=(const HudGpu&) = delete;

  void init(ID3D12Device* device, ID3D12CommandQueue* queue, const std::string& shaderPath);
  void shutdown();
  bool initialized() const { return initialized_; }

  // Builds vertices from the HUD definition + context, uploads the atlas if new glyphs were rasterized, and draws.
  // The caller must have the offscreen color target transitioned to RENDER_TARGET.
  void draw(ID3D12GraphicsCommandList* cmd, int width, int height, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
            const HudFrameInput& hud, FontAtlas& atlas, UINT* outDrawCalls = nullptr, UINT* outTriangles = nullptr);

private:
  static constexpr UINT kRingSlots = 4;
  static constexpr UINT kSlotVerts = 32768;

  void uploadAtlas(const uint8_t* rgba, int size);

  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> rootSig_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> srvHeap_;
  Microsoft::WRL::ComPtr<ID3D12Resource> atlasTex_;
  Microsoft::WRL::ComPtr<ID3D12Resource> atlasUpload_;
  uint8_t* atlasUploadMapped_ = nullptr;

  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> upAlloc_;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> upCmd_;
  Microsoft::WRL::ComPtr<ID3D12Fence> upFence_;
  HANDLE upEvent_ = nullptr;
  UINT64 upFenceValue_ = 0;

  Microsoft::WRL::ComPtr<ID3D12Resource> vbuf_;
  uint8_t* vbufMapped_ = nullptr;
  UINT vbufSlot_ = 0;
  bool initialized_ = false;
};
