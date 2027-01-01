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

struct CompletedFrameStats {
  unsigned long long frameIndex = 0;
  FrameStats stats;
};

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
            const GpuDeviceOptions& gpuOptions = GpuDeviceOptions{}, bool allowTearing = false,
            const SceneGpuOptions& sceneOptions = SceneGpuOptions{});
  void shutdown();
  // Sprint 27: waits for the GPU to finish the in-flight frames, then resizes the swapchain, readback buffer and
  // only the resolution-dependent SceneGpu targets (shadow map, textures, models, shaders are kept).
  void resize(int width, int height);
  int internalWidth() const { return scene_.renderWidth(); }
  int internalHeight() const { return scene_.renderHeight(); }
  int internalResolution() const { return scene_.internalResolution(); }
  UINT liveResolutionResources() const { return scene_.liveResolutionResources(); }
  unsigned long long resolutionCreates() const { return scene_.resolutionCreates(); }
  unsigned long long resolutionReleases() const { return scene_.resolutionReleases(); }
  unsigned long long resizeCount() const { return scene_.resizeCount(); }
  // Drains new D3D12 debug-layer ERROR/CORRUPTION messages to stderr and counts them (no-op without --gpu-debug).
  void pollGpuErrors();
  const std::string& adapterName() const { return adapterName_; }
  bool debugLayerActive() const { return debugLayerActive_; }
  std::size_t gpuErrorCount() const { return gpuErrorCount_; }
  // grabDownscaled: optional output for GIF recording (downscaled BGRA frame, box filtered from the color target).
  void render(const CameraState& cam, const RenderCfg& rc, const std::vector<DrawItem>& items,
              const wchar_t* shotPath, const HudFrameInput* hud = nullptr,
              std::vector<uint8_t>* grabDownscaled = nullptr, int grabW = 320, int grabH = 180);
  // Sprint 41: real frame time for auto exposure (play only; watch/bench keep the fixed 1/60 s default).
  void setAutoExposureDt(float seconds) { scene_.setAutoExposureDt(seconds); }
  int width() const { return width_; }
  int height() const { return height_; }

  // Sprint 21b: bench/F3 timing helpers. play/watch keep Present(1,0) (vsync enabled by default).
  void setVsyncEnabled(bool enabled) { vsyncEnabled_ = enabled; }
  bool vsyncEnabled() const { return vsyncEnabled_; }
  bool tearingSupported() const { return tearingSupported_; }
  bool tearingEnabled() const { return tearingEnabled_; }
  double lastGpuWaitMs() const { return lastGpuWaitMs_; }
  double lastPresentMs() const { return lastPresentMs_; }
  double lastCpuRecordMs() const { return lastCpuRecordMs_; }
  double lastFileCheckMs() const { return lastFileCheckMs_; }
  UINT srvSlotsInUse() const { return scene_.srvSlotsInUse(); }
  // Sprint 35: clustered local-light stats from the last recorded frame.
  UINT activeLightCount() const { return scene_.lastActiveLightCount(); }
  UINT lightTileColumns() const { return SceneGpu::kLightTileColumns; }
  UINT lightTileRows() const { return SceneGpu::kLightTileRows; }
  UINT maxLightsPerTile() const { return SceneGpu::kMaxLightsPerTile; }
  UINT lightTileReferences() const { return scene_.lastLightTileReferences(); }
  UINT maxTileLightCount() const { return scene_.lastLightTileMax(); }
  UINT lightTileOverflowTiles() const { return scene_.lastLightTileOverflowTiles(); }
  UINT lightTileOverflowCandidates() const { return scene_.lastLightTileOverflowCandidates(); }
  bool lightFallbackUsed() const { return scene_.lastLightFallback(); }
  UINT msaaSamples() const { return scene_.msaaSamples(); }  // Sprint 26: active MSAA sample count of the HDR scene target
  void preloadScene(const SceneDef& scene) { scene_.preloadScene(scene); }
  double lastPreloadMs() const { return scene_.lastPreloadMs(); }
  double lastPreloadMipMs() const { return scene_.lastPreloadMipMs(); }
  UINT mipTextureCount() const { return scene_.mipTextureCount(); }
  UINT liveTextureResources() const { return scene_.liveTextureResources(); }
  UINT liveModelResources() const { return scene_.liveModelResources(); }
  UINT textureReloadCount() const { return scene_.textureReloadCount(); }
  UINT modelReloadCount() const { return scene_.modelReloadCount(); }
  UINT shaderReloadCount() const { return shaderReloadCount_; }
  UINT environmentBuildCount() const { return scene_.environmentBuildCount(); }
  UINT environmentUploadCount() const { return scene_.environmentUploadCount(); }
  double lastEnvironmentBuildMs() const { return scene_.lastEnvironmentBuildMs(); }
  void setCullingEnabled(bool enabled) { scene_.setCullingEnabled(enabled); }
  // Sprint 36: GPU skeletal skinning (default) vs CPU skinning (--cpu-skin comparison path).
  void setGpuSkinningEnabled(bool enabled) { gpuSkinningEnabled_ = enabled; scene_.setGpuSkinningEnabled(enabled); }
  bool gpuSkinningEnabled() const { return gpuSkinningEnabled_; }
  UINT skinnedCharacters() const { return scene_.lastSkinnedCharacters(); }
  UINT gpuSkinDispatches() const { return scene_.lastGpuSkinDispatches(); }
  UINT skinVertexCapSkips() const { return scene_.lastSkinVertexCapSkips(); }
  UINT skinBoneCapSkips() const { return scene_.lastSkinBoneCapSkips(); }
  UINT skinVertexCap() const { return SceneGpu::kMaxSkinnedVerticesPerSlot; }
  UINT skinBoneCap() const { return SceneGpu::kMaxSkinnedBonesPerSlot; }
  double lastSkinPrepareCpuMs() const { return scene_.lastSkinPrepareCpuMs(); }
  double lastSkinDispatchRecordMs() const { return scene_.lastSkinDispatchRecordMs(); }
  bool hasCompletedStats() const { return hasCompletedStats_; }
  const FrameStats& lastCompletedStats() const { return lastCompletedStats_; }
  unsigned long long lastCompletedFrameIndex() const { return lastCompletedFrameIndex_; }
  // Waits for all recorded frames to finish (used at bench end / shutdown) and returns remaining timestamp stats.
  void waitIdle();
  std::vector<CompletedFrameStats> takePendingStats();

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
  SceneGpuOptions sceneOptions_;
  bool initialized_ = false;

  // Sprint 21b timing / stats state.
  bool vsyncEnabled_ = true;
  bool gpuSkinningEnabled_ = true;
  bool tearingSupported_ = false;
  bool tearingEnabled_ = false;
  double lastGpuWaitMs_ = 0.0;
  double lastPresentMs_ = 0.0;
  double lastCpuRecordMs_ = 0.0;
  double lastFileCheckMs_ = 0.0;
  bool hasCompletedStats_ = false;
  FrameStats lastCompletedStats_{};
  unsigned long long lastCompletedFrameIndex_ = 0;
  unsigned long long recordCounter_ = 0;
  bool pendingValid_[kFrames]{};
  UINT pendingSlot_[kFrames]{};
  unsigned long long pendingFrame_[kFrames]{};
  std::string shaderPath_;
  uint64_t shaderMtime_ = 0;
  double shaderCheckNext_ = 0.0;
  UINT shaderReloadCount_ = 0;
};
