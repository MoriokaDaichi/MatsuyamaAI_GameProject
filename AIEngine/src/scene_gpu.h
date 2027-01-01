#pragma once
#include <windows.h>
#include <wrl/client.h>
#include <d3d12.h>
#include <DirectXMath.h>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "game.h"
#include "gltf_loader.h"
#include "scene.h"

class HudGpu;
class FontAtlas;

// Sprint 25: texture usage determines how mip levels are filtered (base color in linear space,
// normal maps re-normalized after each downsample, ORM channels averaged as-is).
enum class TextureKind : uint32_t { BaseColor = 0, Normal = 1, Orm = 2 };

// GPU timing for one rendered frame (Sprint 21b; Sprint 26 adds separate HDR post passes; Sprint 29 adds depth + SSAO).
struct GpuPassTimes {
  float shadowMs = 0.0f;
  float depthMs = 0.0f;      // Sprint 29: single-sample depth prepass
  float aoMs = 0.0f;         // Sprint 29: SSAO fullscreen pass
  float opaqueMs = 0.0f;
  float transparentMs = 0.0f;
  float particleMs = 0.0f;
  float resolveMs = 0.0f;   // MSAA resolve to the HDR scene target
  float bloomMs = 0.0f;     // progressive downsample/upsample bloom chain
  float tonemapMs = 0.0f;   // HDR + bloom -> exposure/tonemap/gamma/grade (8-bit)
  float fxaaMs = 0.0f;      // FXAA on the tone-mapped LDR image
  float hudMs = 0.0f;
  float totalMs = 0.0f;
  bool valid = false;
};

struct FrameStats {
  GpuPassTimes gpu;
  unsigned int drawCalls = 0;
  unsigned int triangles = 0;
  unsigned int culledView = 0;    // Sprint 24: instances rejected by the camera frustum
  unsigned int culledShadow = 0;  // Sprint 24: instances rejected by the light frustum
};

// Sprint 27: quality/resolution options fixed for a SceneGpu instance (changed only by re-init, not by resize).
struct SceneGpuOptions {
  int internalResolution = 100;  // 50..100: 3D scene/HDR/bloom resolution relative to output; LDR/offscreen stay output-sized
  UINT requestedMsaa = 4;        // 4 or 1; the device may fall back to 1x when HDR+depth 4x MSAA is unsupported
  UINT shadowMapSize = 2048;     // per-cascade shadow map resolution (Sprint 28: 1..4 cascades, texture array)
  UINT shadowCascades = 4;       // Sprint 28: cascaded shadow map slice count (1..4; presets: low 2, medium 3, high/ultra 4)
  int bloomLevels = 6;           // active bloom mip levels (0..6; 0 = no bloom chain)
};

// Draws the scene's DrawItem list into an internal offscreen color target (Direct3D 12).
// Shared by the native runtime (AIEngine.exe) and the Studio editor (AIEngineStudio.exe).
//
// Sprint 1 additions: directional shadow map (PCF), PNG textures for procedural meshes,
// static glTF/GLB models (baseColor factor/texture), sky pass, filmic tone mapping.
class SceneGpu {
public:
  SceneGpu();
  ~SceneGpu();
  SceneGpu(const SceneGpu&) = delete;
  SceneGpu& operator=(const SceneGpu&) = delete;

  // srvCpu: optional CPU handle of an SRV descriptor (in a shader-visible heap) that receives
  // a view of the color target. Pass nullptr when sampling is not needed.
  // queue is used for synchronous texture / model uploads.
  void init(ID3D12Device* device, ID3D12CommandQueue* queue, int width, int height, const std::string& shaderPath,
            const D3D12_CPU_DESCRIPTOR_HANDLE* srvCpu, const SceneGpuOptions& options = SceneGpuOptions{});
  void shutdown();
  // Sprint 27: recreates only resolution-dependent GPU resources (HDR scene/MSAA, depth, LDR target, bloom mips,
  // offscreen, viewport SRV). Call only after the GPU has finished all frames using the old targets.
  // Shadow map, textures, models, meshes, HUD glyph atlas and pipelines/shaders are kept.
  void resize(int outputWidth, int outputHeight);
  int renderWidth() const { return renderWidth_; }
  int renderHeight() const { return renderHeight_; }
  int internalResolution() const { return internalResolutionPercent_; }
  UINT shadowMapSize() const { return shadowSize_; }
  UINT shadowCascades() const { return shadowCascades_; }  // Sprint 28: active cascades (1..4)
  int bloomLevels() const { return bloomLevels_; }
  UINT liveResolutionResources() const;
  unsigned long long resolutionCreates() const { return resolutionCreates_; }
  unsigned long long resolutionReleases() const { return resolutionReleases_; }
  unsigned long long resizeCount() const { return resizeCount_; }
  double lastResizeMs() const { return lastResizeMs_; }

  // Records the scene pass into cmd. When hud is non-null its widgets are drawn on top with the dedicated 2D HUD
  // pass (Japanese text via the GDI glyph atlas). On return the color target is in PIXEL_SHADER_RESOURCE state.
  void record(ID3D12GraphicsCommandList* cmd, const CameraState& cam, const RenderCfg& rc,
              const std::vector<DrawItem>& items, const HudFrameInput* hud = nullptr);

  // Auto-exposure adaptation step (seconds) for the following record() calls. The default is the fixed 1/60 s step
  // (watch / bench stay deterministic); interactive hosts (play, Studio) pass the real frame time every frame so
  // the adaptation speed does not depend on the display refresh rate. Kept across shader reloads.
  void setAutoExposureDt(float seconds);

  // Non-fatal asset warnings (missing texture/model, etc.) collected since the last call.
  std::vector<std::string> takeAssetMessages();

  ID3D12Resource* colorResource() const { return offscreen_.Get(); }
  int width() const { return width_; }
  int height() const { return height_; }
  bool initialized() const { return initialized_; }

  // Sprint 21b: GPU timestamp statistics. record() resolves timestamps into a readback buffer for its ring slot.
  // Call readSlotStats() only after the fence for that slot has completed (no GPU wait inside).
  UINT lastRecordedSlot() const { return lastSlot_; }
  bool readSlotStats(UINT slot, FrameStats& out) const;
  bool gpuTimingEnabled() const { return timingEnabled_; }
  UINT msaaSamples() const { return msaaSamples_; }  // Sprint 26: 4 when HDR + depth support 4x MSAA, else 1
  double lastFrameFileCheckMs() const { return frameFileCheckMs_; }
  // Sprint 35: clustered local-light stats from the last record() (bench report / verification).
  static constexpr UINT kLightTileColumns = 32;    // screen-space tiles across NDC width
  static constexpr UINT kLightTileRows = 18;       // screen-space tiles across NDC height
  static constexpr UINT kMaxLightsPerTile = 128;   // per-tile cap; overflow switches the frame to all-lights fallback
  static constexpr UINT kLightTileCount = kLightTileColumns * kLightTileRows;
  UINT lastActiveLightCount() const { return lastActiveLights_; }
  UINT lastLightTileReferences() const { return lastLightTileRefs_; }
  UINT lastLightTileMax() const { return lastLightTileMax_; }
  UINT lastLightTileOverflowTiles() const { return lastLightTileOverflowTiles_; }
  UINT lastLightTileOverflowCandidates() const { return lastLightTileOverflowCandidates_; }
  bool lastLightFallback() const { return lastLightFallback_; }
  // Sprint 36: GPU skeletal skinning (compute shader) vs CPU skinning (--cpu-skin for comparisons).
  void setGpuSkinningEnabled(bool enabled) { gpuSkinEnabled_ = enabled; }
  bool gpuSkinningEnabled() const { return gpuSkinEnabled_; }
  static constexpr UINT kMaxSkinnedVerticesPerSlot = 524288;  // deformed vertices per frame slot (16 MiB output)
  static constexpr UINT kMaxSkinnedBonesPerSlot = 8192;       // bone palette matrices per frame slot (512 KiB)
  UINT lastSkinnedCharacters() const { return lastSkinnedChars_; }
  UINT lastGpuSkinDispatches() const { return lastGpuSkinDispatches_; }
  UINT lastSkinVertexCapSkips() const { return lastSkinVertexCapSkips_; }
  UINT lastSkinBoneCapSkips() const { return lastSkinBoneCapSkips_; }
  double lastSkinPrepareCpuMs() const { return lastSkinPrepareCpuMs_; }
  double lastSkinDispatchRecordMs() const { return lastSkinDispatchRecordMs_; }
  // Sprint 24: culling toggle (--no-cull for ON/OFF image comparisons). Instancing stays active.
  void setCullingEnabled(bool enabled) { cullingEnabled_ = enabled; }
  bool cullingEnabled() const { return cullingEnabled_; }

  // Sprint 23 (J): deferred GPU resource reuse. Call setRetireFence(nextFenceValue) before record(),
  // then collectGarbage(completedFenceValue) once that fence has completed (no waitIdle).
  void setRetireFence(UINT64 fenceValue) { retireFenceHint_ = fenceValue; }
  void collectGarbage(UINT64 completedFenceValue);
  void preloadScene(const SceneDef& scene);  // Sprint 23 (I): preload all textures/models for a scene in one batch
  UINT srvSlotsInUse() const;
  UINT liveTextureResources() const;
  UINT liveModelResources() const;
  UINT textureReloadCount() const { return textureReloadCount_; }
  UINT modelReloadCount() const { return modelReloadCount_; }
  // Sprint 25: last preloadScene() duration and the portion spent generating CPU mip chains.
  double lastPreloadMs() const { return lastPreloadMs_; }
  double lastPreloadMipMs() const { return lastPreloadMipMs_; }
  double totalMipGenMs() const { return totalMipGenMs_; }
  UINT mipTextureCount() const { return mipTextureCount_; }
  // Sprint 29: CPU rebuilds of the procedural HDR environment map (only when sky/sun settings change).
  UINT environmentBuildCount() const { return environmentBuildCount_; }
  double lastEnvironmentBuildMs() const { return lastEnvironmentBuildMs_; }
  UINT environmentUploadCount() const { return environmentUploadCount_; }

private:
  struct MeshGPU {
    Microsoft::WRL::ComPtr<ID3D12Resource> buf;
    D3D12_VERTEX_BUFFER_VIEW vbv{};
    UINT count = 0;
  };

  struct TexEntry {
    std::string key;
    uint64_t mtime = 0;
    double nextCheck = 0.0;  // Sprint 23: next time (steady seconds) to poll disk for changes
    UINT srvIndex = 1;
    int width = 0;
    int height = 0;
    Microsoft::WRL::ComPtr<ID3D12Resource> res;
  };

  struct ModelPart {
    Microsoft::WRL::ComPtr<ID3D12Resource> vb;
    Microsoft::WRL::ComPtr<ID3D12Resource> ib;
    D3D12_VERTEX_BUFFER_VIEW vbv{};
    D3D12_INDEX_BUFFER_VIEW ibv{};
    UINT indexCount = 0;
    float baseColor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    float metallic = 0.0f;
    float roughness = 0.5f;
    UINT texSrvIndex = 1;
    UINT normalSrvIndex = 1;
    UINT ormSrvIndex = 1;
    bool hasNormal = false;
    bool hasOrm = false;
    bool ormHasAo = false;  // R channel of the ORM texture is ambient occlusion
    // Sprint 32: CPU skinning source data (kept only for primitives with JOINTS_0 / WEIGHTS_0).
    bool skinned = false;
    std::vector<GltfVertex> cpuVertices;
    std::vector<GltfVertexSkin> cpuSkin;
  };

  // Sprint 36: GPU skinning source vertex (64 bytes) and GPU-deformed vertex (32 bytes, matching GltfVertex).
  struct SkinSourceVertex {
    float px, py, pz;
    float nx, ny, nz;
    float u, v;
    uint32_t joints[4];
    float weights[4];
  };
  struct SkinVertexOut {
    float px, py, pz;
    float nx, ny, nz;
    float u, v;
  };
  static_assert(sizeof(SkinVertexOut) == sizeof(GltfVertex), "SkinVertexOut must match GltfVertex layout");
  // One skinned draw piece (one skinned primitive instance of a model). Vertices are packed contiguously
  // in the model's source/output region in this order.
  struct SkinPiece {
    int partIndex = -1;
    int skinIndex = -1;
    int instanceIndex = -1;
    UINT vertexCount = 0;
    UINT sourceOffset = 0;
    UINT outputOffset = 0;
  };

  struct ModelInstance {
    int part = 0;
    int primitive = -1;  // Sprint 36: source glTF primitive index (for static attached part bounds)
    DirectX::XMFLOAT4X4 matrix{};
    float boundCenter[3] = {0.0f, 0.0f, 0.0f};  // model-space bounding sphere (Sprint 24 culling)
    float boundRadius = 0.0f;
    int skin = -1;  // Sprint 32: skin index (>= 0 = skinned instance; matrix is identity)
    int node = -1;  // ModelEntry::nodes index; static parts of a skinned model follow this animated node
  };

  // Sprint 24: per-instance data for instanced draws (structured buffer t6, 112-byte stride;
  // Sprint 26 adds extra.x = emissiveIntensity).
  struct InstanceData {
    DirectX::XMFLOAT4X4 model;
    DirectX::XMFLOAT4 color;
    DirectX::XMFLOAT4 emissive;
    DirectX::XMFLOAT4 extra;
  };

  // Sprint 35: local lights (StructuredBuffer t13) and per-tile light lists (t14 metadata, t15 indices).
  // The C++ and HLSL layouts are the same 4 x float4 sequence (64-byte stride).
  struct alignas(16) LightBufferEntry {
    float posRange[4];      // xyz world position, w range
    float colorIntensity[4];// rgb authored color, w intensity
    float dirType[4];       // xyz normalized spot direction, w type (0 point, 1 spot)
    float cone[4];          // x cos(outer), y cos(inner), zw padding
  };
  struct LightTileEntry {
    uint32_t offset = 0;
    uint32_t count = 0;
  };
  static_assert(sizeof(LightBufferEntry) == 64, "LightBufferEntry must match the HLSL LightData stride");
  static_assert(sizeof(LightTileEntry) == 8, "LightTileEntry must match the HLSL LightTile stride");

  struct ModelEntry {
    std::string path;
    uint64_t mtime = 0;
    double nextCheck = 0.0;  // Sprint 23: next time (steady seconds) to poll disk for changes
    std::vector<ModelPart> parts;
    std::vector<ModelInstance> instances;
    bool failed = false;
    // Sprint 32: skeleton / clip data for CPU/GPU skinning (empty for static models).
    bool hasSkin = false;
    std::vector<GltfNode> nodes;
    std::vector<GltfSkin> skins;
    std::vector<GltfAnimation> animations;
    // Sprint 36: GPU skinning data (source pack, per-skin flattened palette offsets, conservative bounds).
    std::vector<SkinPiece> skinPieces;
    std::vector<int> skinStaticInstances;       // ModelInstance indices with skin < 0 (fixed parts following nodes)
    std::vector<int> skinJointBase;             // per-skin base offset into the flattened palette
    UINT skinVertexCount = 0;
    UINT paletteSize = 0;
    Microsoft::WRL::ComPtr<ID3D12Resource> skinSourceBuf;
    float skinBoundCenter[3] = {0.0f, 0.0f, 0.0f};
    float skinBoundRadius = 0.0f;
  };

  // Builds all shaders/pipelines/resources into a fresh instance; init() only swaps them in after
  // everything succeeded, so a failed reload leaves the current pipeline untouched.
  void initFresh(ID3D12Device* device, ID3D12CommandQueue* queue, int width, int height, const std::string& shaderPath,
                 const D3D12_CPU_DESCRIPTOR_HANDLE* srvCpu, const SceneGpuOptions& options);
  void swapWith(SceneGpu& other) noexcept;
  // Sprint 27: resolution-dependent target management (shared by initFresh and resize).
  void pickMsaaSamples();
  void createResolutionTargets();
  void releaseResolutionTargets();
  void updateViewportSrv();
  void updateRenderSize();

  void createMesh(int slot, const std::vector<float>& verts);
  void createMeshes();
  void uploadBufferToDefault(const void* data, UINT64 bytes, Microsoft::WRL::ComPtr<ID3D12Resource>& out,
                             D3D12_RESOURCE_STATES finalState);
  // Sprint 23 (I): batch uploads at scene load (one Execute + one wait for all textures/models/VB/IB).
  void beginUploadBatch();
  void endUploadBatch();
  bool uploadBatch_ = false;
  bool batchHasCommands_ = false;
  std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> batchStaging_;

  // Descriptor / resource helpers
  D3D12_CPU_DESCRIPTOR_HANDLE srvCpu(UINT index) const;
  D3D12_GPU_DESCRIPTOR_HANDLE srvGpu(UINT index) const;
  D3D12_CPU_DESCRIPTOR_HANDLE extraSrvCpu(UINT index) const;
  D3D12_GPU_DESCRIPTOR_HANDLE extraSrvGpu(UINT index) const;

  // Sprint 29: procedural HDR environment map (IBL) generated from sky color / sun direction / sun color.
  static constexpr UINT kEnvCubeSize = 64;
  static constexpr UINT kEnvCubeLevels = 5;
  static constexpr UINT kIrrCubeSize = 16;
  static constexpr UINT kBrdfLutSize = 64;
  static constexpr UINT kExtraSrvPerSlot = 10;  // t7 env cube, t8 irradiance cube, t9 BRDF LUT, t10 depth, t11 AO,
                                                // t12 AO blur, t13 lights, t14 tile metadata, t15 tile light indices,
                                                // t18 GPU-skinned vertices (Sprint 36)
  void createEnvironmentDefaults();
  void updateEnvironmentDescriptors(UINT slot);
  void buildEnvironmentCpu(const RenderCfg& rc);
  bool uploadRgba16fTexture(UINT width, UINT height, UINT arraySize, UINT mipLevels,
                            const std::vector<uint16_t>& data, Microsoft::WRL::ComPtr<ID3D12Resource>& out);
  void ensureEnvironmentMap(UINT slot, const RenderCfg& rc);
  void createBrdfLutCpu(std::vector<uint16_t>& out) const;
  uint64_t environmentKey(const RenderCfg& rc) const;

  // Asset helpers (textures / models). Return SRV heap index (1 = default white) on success.
  // outCreated (optional) is set to true only when a new texture entry was appended.
  UINT uploadTextureFromBgra(const std::vector<uint8_t>& pixels, int w, int h, bool* outCreated = nullptr,
                             TextureKind kind = TextureKind::BaseColor);
  UINT createWhiteTexture();
  // RelPath empty/not found/undecodable -> fallbackSrv. outOk (optional) reports whether a real texture was bound.
  UINT ensureTexture(const std::string& relPath, UINT fallbackSrv = 1, bool* outOk = nullptr,
                     double* outNextCheck = nullptr, TextureKind kind = TextureKind::BaseColor);
  int ensureModel(const std::string& relPath, double* outNextCheck = nullptr);
  void buildSkinnedModelData(ModelEntry& entry, const GltfModel& gm);  // Sprint 36: GPU source + bounds
  // Sprint 23 (E): integer-handle fast paths (avoid per-draw string comparisons on cache hits).
  UINT ensureTextureId(int id, UINT fallbackSrv = 1, bool* outOk = nullptr, TextureKind kind = TextureKind::BaseColor);
  int ensureModelId(int id);
  // Sprint 24 fix: cache-only lookups used after record()'s once-per-frame asset refresh so no
  // texture/model reload can retire entries while gathering or drawing that frame.
  UINT cachedTextureId(int id, UINT fallbackSrv = 1, bool* outOk = nullptr, TextureKind kind = TextureKind::BaseColor) const;
  int cachedModelId(int id) const;
  struct TexIdCache { UINT srv = 1; bool ok = false; bool valid = false; double nextCheck = 0.0; };
  struct ModelIdCache { int index = -1; bool valid = false; double nextCheck = 0.0; };
  std::unordered_map<uint64_t, TexIdCache> texIdCache_;  // key = id | fallback | kind (see texCacheKey)
  std::unordered_map<int, ModelIdCache> modelIdCache_;
  void retireModelTextures(const std::string& modelPath);
  void runUploadCommands();
  void addAssetMessage(const std::string& msg);

  int width_ = 0;         // output (screen/offscreen) width; also HDR targets when internalResolution == 100
  int height_ = 0;        // output height
  int renderWidth_ = 0;   // Sprint 27: 3D internal resolution (sceneColor_/MSAA/depth/bloom), <= width_
  int renderHeight_ = 0;
  int internalResolutionPercent_ = 100;
  UINT requestedMsaa_ = 4;
  UINT shadowSize_ = 2048;
  UINT shadowCascades_ = 4;  // Sprint 28: shadow Texture2DArray depth slices
  int bloomLevels_ = 6;
  bool hasViewportSrv_ = false;
  D3D12_CPU_DESCRIPTOR_HANDLE viewportSrvCpu_{};
  unsigned long long resolutionCreates_ = 0;
  unsigned long long resolutionReleases_ = 0;
  unsigned long long resizeCount_ = 0;
  double lastResizeMs_ = 0.0;
  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
  Microsoft::WRL::ComPtr<ID3D12Resource> offscreen_;
  Microsoft::WRL::ComPtr<ID3D12Resource> sceneColor_;      // HDR 3D scene target after MSAA resolve (post input, Sprint 26)
  Microsoft::WRL::ComPtr<ID3D12Resource> sceneColorMsaa_;  // optional 4x MSAA HDR render target
  Microsoft::WRL::ComPtr<ID3D12Resource> ldrTarget_;       // tone-mapped/grade LDR target (FXAA input)
  static constexpr UINT kBloomMips = 6;                    // half..1/64 resolution HDR bloom pyramid
  Microsoft::WRL::ComPtr<ID3D12Resource> bloomMips_[kBloomMips];
  D3D12_RESOURCE_STATES bloomState_[kBloomMips]{};  D3D12_RESOURCE_STATES ldrState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  // Sprint 41: auto-exposure ping-pong (1x1 R32_FLOAT, resolution-independent, kept across resize).
  // exposureIndex_ is the texture written by the latest adapted frame (read by the tone-map pass);
  // the other one is the previous frame's history input for the next adaptation step.
  static constexpr UINT kExposureTexCount = 2;
  Microsoft::WRL::ComPtr<ID3D12Resource> exposureTex_[kExposureTexCount];
  D3D12_RESOURCE_STATES exposureState_[kExposureTexCount]{};
  UINT exposureIndex_ = 0;
  bool exposureHistoryValid_ = false;
  float autoExposureDt_ = 1.0f / 60.0f;  // see setAutoExposureDt(); host setting, intentionally not swapped by swapWith()
  Microsoft::WRL::ComPtr<ID3D12Resource> depth_;
  Microsoft::WRL::ComPtr<ID3D12Resource> depthLinear_;  // Sprint 29: single-sample depth prepass (SSAO input)
  Microsoft::WRL::ComPtr<ID3D12Resource> aoTarget_;     // Sprint 29: half-resolution R8 SSAO visibility (final after blur)
  Microsoft::WRL::ComPtr<ID3D12Resource> aoBlurTarget_; // Sprint 34: half-resolution R8 SSAO horizontal blur scratch
  Microsoft::WRL::ComPtr<ID3D12Resource> shadowMap_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtvHeap_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> dsvHeap_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> srvHeap_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> postSrvHeap_;  // sceneColor_ + bloom mips + ldrTarget_ SRVs (post passes)
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> samplerHeap_;  // Sprint 25: anisotropy 1..16 samplers for s0
  UINT srvInc_ = 0;
  UINT postSrvInc_ = 0;
  UINT samplerInc_ = 0;
  UINT dsvInc_ = 0;
  UINT rtvInc_ = 0;
  D3D12_CPU_DESCRIPTOR_HANDLE samplerCpu(UINT index) const;
  D3D12_GPU_DESCRIPTOR_HANDLE samplerGpu(UINT index) const;
  D3D12_CPU_DESCRIPTOR_HANDLE rtvCpu(UINT index) const;
  D3D12_CPU_DESCRIPTOR_HANDLE postSrvCpu(UINT index) const;
  D3D12_GPU_DESCRIPTOR_HANDLE postSrvGpu(UINT index) const;
  Microsoft::WRL::ComPtr<ID3D12Resource> envCube_[4];  // per-frame-slot procedural HDR cubemap
  Microsoft::WRL::ComPtr<ID3D12Resource> irrCube_[4];  // per-frame-slot diffuse irradiance cubemap
  Microsoft::WRL::ComPtr<ID3D12Resource> brdfLut_;
  std::vector<uint16_t> envCpuData_;
  std::vector<uint16_t> irrCpuData_;
  uint64_t envCpuKey_ = 0;
  bool envCpuValid_ = false;
  uint64_t envSlotKey_[4] = {0, 0, 0, 0};
  bool envSlotValid_[4] = {false, false, false, false};
  UINT envSlotMips_[4] = {1, 1, 1, 1};
  struct RetiredEnv {
    Microsoft::WRL::ComPtr<ID3D12Resource> res;
    UINT64 retireFence = 0;
  };
  std::vector<RetiredEnv> retiredEnv_;
  UINT environmentBuildCount_ = 0;
  UINT environmentUploadCount_ = 0;
  double lastEnvironmentBuildMs_ = 0.0;
  UINT msaaSamples_ = 1;  // 4 when R16G16B16A16_FLOAT + D24_UNORM_S8_UINT support 4x MSAA, else 1
  Microsoft::WRL::ComPtr<ID3D12RootSignature> rootSig_;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> skinRootSig_;  // Sprint 36: compute-only (t16/u0/t17/b8)
  Microsoft::WRL::ComPtr<ID3D12RootSignature> postRootSig_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> skyPso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> bloomPrefilterPso_;  // Sprint 26 HDR post chain
  Microsoft::WRL::ComPtr<ID3D12PipelineState> bloomDownPso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> bloomUpPso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> tonemapPso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> fxaaPso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> autoExposurePso_;  // Sprint 41: luminance + adaptation -> 1x1 R32_FLOAT
  Microsoft::WRL::ComPtr<ID3D12PipelineState> particlePso_;      // additive billboard particles (Sprint 16)
  Microsoft::WRL::ComPtr<ID3D12PipelineState> transparentPso_;   // alpha-blended transparent meshes (Sprint 17)
  Microsoft::WRL::ComPtr<ID3D12PipelineState> shadowPso_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> depthPrepassPso_;  // Sprint 29: single-sample depth prepass
  Microsoft::WRL::ComPtr<ID3D12PipelineState> ssaoPso_;          // Sprint 29: SSAO fullscreen pass
  Microsoft::WRL::ComPtr<ID3D12PipelineState> aoBlurHPso_;       // Sprint 34: SSAO depth-aware horizontal blur
  Microsoft::WRL::ComPtr<ID3D12PipelineState> aoBlurVPso_;       // Sprint 34: SSAO depth-aware vertical blur
  MeshGPU meshes_[4];

  // Per-frame constant buffer ring (root CBV).
  Microsoft::WRL::ComPtr<ID3D12Resource> frameCB_;
  float* frameCbMapped_ = nullptr;
  UINT frameSlot_ = 0;

  // Sprint 21b: GPU timestamps (11 passes x 2 timestamps per frame slot, 4-slot ring, 256-byte aligned slots).
  static constexpr UINT kTimestampCount = 22;
  static constexpr UINT kTimestampSlotBytes = 256;
  Microsoft::WRL::ComPtr<ID3D12QueryHeap> timestampHeap_;
  Microsoft::WRL::ComPtr<ID3D12Resource> timestampReadback_;
  UINT8* timestampMapped_ = nullptr;
  UINT64 timestampFreq_ = 0;
  bool timingEnabled_ = false;
  UINT lastSlot_ = 0;
  UINT slotDrawCalls_[4]{};
  UINT slotTriangles_[4]{};
  UINT slotCulledView_[4]{};
  UINT slotCulledShadow_[4]{};
  // Sprint 35: per-frame-slot upload buffers for local lights (t13) and per-tile light lists (t14 metadata, t15 indices).
  // Each buffer holds kFrameSlots contiguous slots; per-slot SRVs select the slot with Buffer.FirstElement.
  static constexpr UINT64 kLightDataSlotBytes = static_cast<UINT64>(kMaxSceneLights) * sizeof(LightBufferEntry);
  static constexpr UINT64 kLightTileMetaSlotBytes = static_cast<UINT64>(kLightTileCount) * sizeof(LightTileEntry);
  static constexpr UINT64 kLightTileIndexSlotBytes =
      static_cast<UINT64>(kLightTileCount) * kMaxLightsPerTile * sizeof(uint32_t);
  static_assert(kLightDataSlotBytes % 16 == 0 && kLightTileMetaSlotBytes % 16 == 0 &&
                    kLightTileIndexSlotBytes % 16 == 0,
                "light buffer slots must be aligned for GPU addresses");
  Microsoft::WRL::ComPtr<ID3D12Resource> lightBuffer_;
  Microsoft::WRL::ComPtr<ID3D12Resource> lightTileBuffer_;
  Microsoft::WRL::ComPtr<ID3D12Resource> lightIndexBuffer_;
  uint8_t* lightMapped_ = nullptr;
  uint8_t* lightTileMapped_ = nullptr;
  uint8_t* lightIndexMapped_ = nullptr;
  UINT lastActiveLights_ = 0;
  UINT lastLightTileRefs_ = 0;
  UINT lastLightTileMax_ = 0;
  UINT lastLightTileOverflowTiles_ = 0;
  UINT lastLightTileOverflowCandidates_ = 0;
  bool lastLightFallback_ = false;

  // Sprint 24: per-slot structured upload buffer for instanced draws (4 frame slots x 2 regions:
  // Sprint 28: shadow region has kMaxShadowCascades * kInstanceCapacity entries (one sub-range per cascade),
  // main region has kInstanceCapacity entries).
  static constexpr UINT kInstanceCapacity = 16384;
  Microsoft::WRL::ComPtr<ID3D12Resource> instanceBuffer_;
  uint8_t* instanceMapped_ = nullptr;
  std::vector<InstanceData> mainInstanceScratch_;
  std::vector<InstanceData> shadowInstanceScratch_;
  std::vector<InstanceData> spriteInstanceScratch_;
  std::vector<InstanceData> instanceCompactScratch_;
  std::vector<UINT> instanceOwnerScratch_;
  // Sprint 22/36: per-slot CPU-skinned vertex upload buffers (grows on demand) and GPU skinning buffers.
  static constexpr UINT64 kSkinnedVbInitialBytes = 1024 * 1024;
  static constexpr UINT64 kSkinnedVbMaxBytes = 64 * 1024 * 1024;  // per frame slot
  static constexpr UINT64 kSkinOutSlotBytes = static_cast<UINT64>(kMaxSkinnedVerticesPerSlot) * sizeof(SkinVertexOut);
  static constexpr UINT64 kSkinPaletteSlotBytes = static_cast<UINT64>(kMaxSkinnedBonesPerSlot) * 16 * sizeof(float);
  struct SkinnedVb {
    Microsoft::WRL::ComPtr<ID3D12Resource> buf;
    uint8_t* mapped = nullptr;
    UINT64 capacity = 0;
  };
  SkinnedVb skinnedVb_[4];
  bool createSkinnedVb(UINT64 bytes, SkinnedVb& out);
  void ensureSkinnedVbCapacity(UINT slot, UINT64 bytes);
  // Sprint 36: per-frame-slot GPU skinning output (UAV write -> SRV read) and uploaded bone palette ring.
  Microsoft::WRL::ComPtr<ID3D12Resource> skinOutBuf_[4];
  D3D12_RESOURCE_STATES skinOutState_[4]{};
  Microsoft::WRL::ComPtr<ID3D12Resource> skinPaletteBuf_;
  uint8_t* skinPaletteMapped_ = nullptr;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> skinComputePso_;   // Sprint 36: GPU skinning compute pipeline
  Microsoft::WRL::ComPtr<ID3D12PipelineState> psoSkin_;          // Sprint 36: GPU-skinned main pass (SkinVSMain)
  Microsoft::WRL::ComPtr<ID3D12PipelineState> shadowSkinPso_;    // Sprint 36: GPU-skinned shadow pass
  Microsoft::WRL::ComPtr<ID3D12PipelineState> depthPrepassSkinPso_;  // Sprint 36: GPU-skinned depth prepass
  bool gpuSkinEnabled_ = true;
  bool hasSkinnedModels_ = false;  // Sprint 36: skip per-frame skinning prepare entirely in scenes without skinned models
  UINT lastSkinnedChars_ = 0;
  UINT lastGpuSkinDispatches_ = 0;
  UINT lastSkinVertexCapSkips_ = 0;
  UINT lastSkinBoneCapSkips_ = 0;
  double lastSkinPrepareCpuMs_ = 0.0;    // per-frame CPU time: culling + clip resolve/pose + palette + gather lists
  double lastSkinDispatchRecordMs_ = 0.0; // per-frame CPU time recording compute dispatches
  struct SkinnedPartDraw {
    const DrawItem* item = nullptr;
    int modelIndex = -1;
    int partIndex = -1;
    D3D12_VERTEX_BUFFER_VIEW vbv{};
    DirectX::XMFLOAT4X4 world{};  // entity matrix, preceded by the animated node matrix for static parts
    UINT cascadeMask = 0;         // Sprint 36: per-cascade shadow visibility bits
    bool cameraVisible = false;   // Sprint 36: main/depth visibility
  };
  std::vector<SkinnedPartDraw> skinnedDraws_;
  std::unordered_set<std::string> warnedClipKeys_;  // avoid per-frame spam for missing clips
  bool cullingEnabled_ = true;
  double frameFileCheckMs_ = 0.0;  // Sprint 23: time spent in asset file existence/mtime checks during record()
  UINT textureReloadCount_ = 0;
  UINT modelReloadCount_ = 0;
  double lastPreloadMs_ = 0.0;
  double lastPreloadMipMs_ = 0.0;
  double totalMipGenMs_ = 0.0;
  UINT mipTextureCount_ = 0;

  // Synchronous upload command objects (textures / models).
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> uploadAlloc_;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> uploadCmd_;
  Microsoft::WRL::ComPtr<ID3D12Fence> uploadFence_;
  HANDLE uploadEvent_ = nullptr;
  UINT64 uploadFenceValue_ = 0;

  std::vector<TexEntry> textures_;
  UINT nextSrvIndex_ = 2;  // 0 = shadow map, 1 = default white
  std::vector<UINT> freeSrvIndices_;
  struct RetiredTexture {
    Microsoft::WRL::ComPtr<ID3D12Resource> res;
    UINT srvIndex = 0;
    UINT64 retireFence = 0;
  };
  std::vector<RetiredTexture> retiredTextures_;
  struct RetiredModel {
    std::unique_ptr<ModelEntry> entry;
    UINT64 retireFence = 0;
  };
  std::vector<RetiredModel> retiredModels_;
  UINT64 retireFenceHint_ = 0;
  UINT allocSrvIndex();
  void retireTextureEntry(const TexEntry& entry);
  void retireModelEntry(std::unique_ptr<ModelEntry>&& entry);
  UINT flatNormalSrv_ = 1;  // default flat normal map (128,128,255)
  UINT defaultOrmSrv_ = 1;  // default ORM (AO 1, roughness 1, metallic 0)
  std::vector<std::unique_ptr<ModelEntry>> models_;
  std::unordered_map<std::string, int> modelIndex_;

  // HUD / 2D UI pass (Sprint 3): own pipeline + GDI glyph atlas rendering into the same offscreen target.
  std::unique_ptr<HudGpu> hudGpu_;
  std::unique_ptr<FontAtlas> fontAtlas_;
  std::string shaderPath_;

  D3D12_RESOURCE_STATES state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  D3D12_RESOURCE_STATES sceneState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  D3D12_RESOURCE_STATES msaaState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  D3D12_RESOURCE_STATES shadowState_ = D3D12_RESOURCE_STATE_DEPTH_WRITE;
  D3D12_RESOURCE_STATES depthLinearState_ = D3D12_RESOURCE_STATE_DEPTH_WRITE;
  D3D12_RESOURCE_STATES aoState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  D3D12_RESOURCE_STATES aoBlurState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  bool initialized_ = false;
  std::vector<std::string> assetMessages_;
};
