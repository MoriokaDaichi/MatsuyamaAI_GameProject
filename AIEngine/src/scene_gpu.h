#pragma once
#include <windows.h>
#include <wrl/client.h>
#include <d3d12.h>
#include <string>
#include <vector>

#include "game.h"
#include "scene.h"

// Draws the scene's DrawItem list into an internal offscreen color target (Direct3D 12).
// Shared by the native runtime (AIEngine.exe) and the Studio editor (AIEngineStudio.exe).
class SceneGpu {
public:
  SceneGpu() = default;
  ~SceneGpu();
  SceneGpu(const SceneGpu&) = delete;
  SceneGpu& operator=(const SceneGpu&) = delete;

  // srvCpu: optional CPU handle of an SRV descriptor (in a shader-visible heap) that receives
  // a view of the color target. Pass nullptr when sampling is not needed.
  void init(ID3D12Device* device, int width, int height, const std::string& shaderPath,
            const D3D12_CPU_DESCRIPTOR_HANDLE* srvCpu);
  void shutdown();

  // Records the scene pass into cmd. On return the color target is in PIXEL_SHADER_RESOURCE state.
  void record(ID3D12GraphicsCommandList* cmd, const CameraState& cam, const RenderCfg& rc,
              const std::vector<DrawItem>& items);

  ID3D12Resource* colorResource() const { return offscreen_.Get(); }
  int width() const { return width_; }
  int height() const { return height_; }
  bool initialized() const { return initialized_; }

private:
  struct MeshGPU {
    Microsoft::WRL::ComPtr<ID3D12Resource> buf;
    D3D12_VERTEX_BUFFER_VIEW vbv{};
    UINT count = 0;
  };

  void createMesh(int slot, const std::vector<float>& verts);
  void createMeshes();

  int width_ = 0;
  int height_ = 0;
  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  Microsoft::WRL::ComPtr<ID3D12Resource> offscreen_;
  Microsoft::WRL::ComPtr<ID3D12Resource> depth_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtvHeap_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> dsvHeap_;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> rootSig_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> skyPso_;
  MeshGPU meshes_[4];
  D3D12_RESOURCE_STATES state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  bool initialized_ = false;
};
