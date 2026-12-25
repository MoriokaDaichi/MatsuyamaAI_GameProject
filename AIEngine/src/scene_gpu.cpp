#include "scene_gpu.h"

#include <d3dcompiler.h>
#include <wincodec.h>
#include <DirectXMath.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>

#include "asset_ids.h"
#include "gltf_loader.h"
#include "hud_gpu.h"
#include "font_atlas.h"

using Microsoft::WRL::ComPtr;
using namespace DirectX;

namespace {

constexpr DXGI_FORMAT kColorFormat = DXGI_FORMAT_B8G8R8A8_UNORM;
constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
constexpr UINT kShadowSize = 2048;
constexpr UINT kSrvHeapSize = 2048;
constexpr UINT kDsvCount = 2;
constexpr float kShadowExtent = 26.0f;
constexpr float kShadowDepthRange = 140.0f;
constexpr float kShadowBias = 0.0012f;
constexpr UINT kFrameSlots = 4;
constexpr UINT kFrameCbFloats = 256;  // 1024 bytes per slot (196 floats used); root CBV addresses must be 256-byte aligned
constexpr UINT kTextureSrvStart = 1; // SRV index 0 = shadow map, 1 = default white texture
constexpr UINT kDefaultWhiteSrv = 1;
constexpr UINT kMaxImageDim = 4096;
constexpr int kMaxLights = kMaxSceneLights;
constexpr float kOrmNoAo = 1.0f;    // gMaterial.w: ORM map supplies roughness / metallic only
constexpr float kOrmWithAo = 2.0f;  // gMaterial.w: ORM map also supplies AO in R

struct FrameConstants {
  XMFLOAT4X4 viewProj;
  XMFLOAT4X4 lightViewProj;
  float camPos[4];
  float sunDir[4];       // xyz: direction to sun, w: fog density
  float ambient[4];
  float fogColor[4];
  float shadowParams[4]; // x: texel size, y: depth bias, z: normal offset, w: enabled
  // Local scene lights (Sprint 7). Unused slots have lightPos[i].w == 0.
  float lightPos[8][4];   // xyz world position, w range
  float lightColor[8][4]; // rgb authored color, w intensity
  float lightDir[8][4];   // xyz spot direction, w type (0 point, 1 spot)
  float lightCone[8][4];  // x cos(outer), y cos(inner)
  float grade[4];         // x exposure, y saturation, z contrast, w unused (Sprint 13)
  float camRight[4];      // xyz camera right vector (billboard particles, Sprint 16)
  float camUp[4];         // xyz camera up vector
  float sunColor[4];      // rgb sun color multiplier, w sun intensity (Sprint 18)
};
static_assert(sizeof(FrameConstants) <= kFrameCbFloats * sizeof(float), "FrameConstants must fit in one CB slot");
static_assert(kFrameCbFloats * sizeof(float) % D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT == 0,
              "each CB slot must start on a 256-byte boundary");

std::string hrText(HRESULT hr) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "0x%08X", (unsigned)hr);
  return std::string(buf);
}

void check(HRESULT hr, const char* what) {
  if (FAILED(hr)) throw std::runtime_error(std::string(what) + " failed (HRESULT " + hrText(hr) + ")");
}

D3D12_HEAP_PROPERTIES heapProps(D3D12_HEAP_TYPE type) {
  D3D12_HEAP_PROPERTIES p{};
  p.Type = type;
  p.CreationNodeMask = 1;
  p.VisibleNodeMask = 1;
  return p;
}

D3D12_RESOURCE_DESC bufferDesc(UINT64 bytes) {
  D3D12_RESOURCE_DESC d{};
  d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  d.Width = bytes;
  d.Height = 1;
  d.DepthOrArraySize = 1;
  d.MipLevels = 1;
  d.Format = DXGI_FORMAT_UNKNOWN;
  d.SampleDesc.Count = 1;
  d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  return d;
}

D3D12_RESOURCE_DESC tex2dDesc(UINT64 w, UINT64 h, DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS flags) {
  D3D12_RESOURCE_DESC d{};
  d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  d.Width = w;
  d.Height = (UINT)h;
  d.DepthOrArraySize = 1;
  d.MipLevels = 1;
  d.Format = fmt;
  d.SampleDesc.Count = 1;
  d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  d.Flags = flags;
  return d;
}

D3D12_RESOURCE_BARRIER makeTransition(ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER b{};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition.pResource = res;
  b.Transition.StateBefore = before;
  b.Transition.StateAfter = after;
  b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  return b;
}

std::filesystem::path pathFromUtf8(const std::string& s) {
  if (s.empty()) return std::filesystem::path();
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w((size_t)n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
  return std::filesystem::path(w);
}

std::string exeDirectoryUtf8() {
  wchar_t buf[MAX_PATH];
  const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  if (n == 0) return std::string();
  const std::filesystem::path p(std::wstring(buf, n));
  const std::wstring w = p.parent_path().wstring();
  if (w.empty()) return std::string();
  const int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string out((size_t)len, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), out.data(), len, nullptr, nullptr);
  return out;
}

// Try the path as given (absolute or cwd-relative), then relative to the executable directory.
std::string resolveAssetFile(const std::string& rel) {
  if (rel.empty()) return std::string();
  std::error_code ec;
  const std::filesystem::path p = pathFromUtf8(rel);
  if (p.is_absolute()) return std::filesystem::exists(p, ec) ? p.string() : std::string();
  const std::filesystem::path cwd = std::filesystem::current_path(ec);
  if (std::filesystem::exists(cwd / p, ec)) return (cwd / p).lexically_normal().string();
  const std::string exeDir = exeDirectoryUtf8();
  if (!exeDir.empty()) {
    const std::filesystem::path exe = pathFromUtf8(exeDir);
    if (std::filesystem::exists(exe / p, ec)) return (exe / p).lexically_normal().string();
  }
  return std::string();
}

uint64_t fileMtimeOf(const std::string& path) {
  std::error_code ec;
  const auto t = std::filesystem::last_write_time(pathFromUtf8(path), ec);
  if (ec) return 0;
  return static_cast<uint64_t>(t.time_since_epoch().count());
}

// ---------------------------------------------------------------- WIC image decode

bool convertWicFrame(IWICImagingFactory* factory, IWICBitmapFrameDecode* frame, std::vector<uint8_t>& pixels, int& outW,
                     int& outH, std::string& err) {
  UINT w = 0, h = 0;
  frame->GetSize(&w, &h);
  if (w == 0 || h == 0 || w > kMaxImageDim || h > kMaxImageDim) {
    err = "unsupported image size";
    return false;
  }
  ComPtr<IWICFormatConverter> conv;
  HRESULT hr = factory->CreateFormatConverter(conv.GetAddressOf());
  if (FAILED(hr)) { err = "WIC converter"; return false; }
  hr = conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
  if (FAILED(hr)) { err = "WIC convert"; return false; }
  const UINT stride = w * 4u;
  pixels.resize(static_cast<size_t>(stride) * h);
  hr = conv->CopyPixels(nullptr, stride, static_cast<UINT>(pixels.size()), pixels.data());
  if (FAILED(hr)) { err = "WIC copy pixels"; return false; }
  outW = static_cast<int>(w);
  outH = static_cast<int>(h);
  return true;
}

bool decodeImageFile(const std::string& path, std::vector<uint8_t>& pixels, int& outW, int& outH, std::string& err) {
  ComPtr<IWICImagingFactory> factory;
  HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.GetAddressOf()));
  if (FAILED(hr)) { err = "WIC factory"; return false; }
  ComPtr<IWICBitmapDecoder> decoder;
  hr = factory->CreateDecoderFromFilename(pathFromUtf8(path).wstring().c_str(), nullptr, GENERIC_READ,
                                          WICDecodeMetadataCacheOnLoad, decoder.GetAddressOf());
  if (FAILED(hr)) { err = "image open"; return false; }
  ComPtr<IWICBitmapFrameDecode> frame;
  hr = decoder->GetFrame(0, frame.GetAddressOf());
  if (FAILED(hr)) { err = "image frame"; return false; }
  return convertWicFrame(factory.Get(), frame.Get(), pixels, outW, outH, err);
}

bool decodeImageMemory(const std::vector<uint8_t>& bytes, std::vector<uint8_t>& pixels, int& outW, int& outH, std::string& err) {
  if (bytes.empty()) { err = "empty image"; return false; }
  ComPtr<IWICImagingFactory> factory;
  HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.GetAddressOf()));
  if (FAILED(hr)) { err = "WIC factory"; return false; }
  ComPtr<IWICStream> stream;
  hr = factory->CreateStream(stream.GetAddressOf());
  if (FAILED(hr)) { err = "WIC stream"; return false; }
  hr = stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size()));
  if (FAILED(hr)) { err = "WIC memory stream"; return false; }
  ComPtr<IWICBitmapDecoder> decoder;
  hr = factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, decoder.GetAddressOf());
  if (FAILED(hr)) { err = "image decode"; return false; }
  ComPtr<IWICBitmapFrameDecode> frame;
  hr = decoder->GetFrame(0, frame.GetAddressOf());
  if (FAILED(hr)) { err = "image frame"; return false; }
  return convertWicFrame(factory.Get(), frame.Get(), pixels, outW, outH, err);
}

// ---------------------------------------------------------------- Shader compilation

ComPtr<ID3DBlob> compileShader(const std::string& src, const std::string& path, const char* entry, const char* target) {
  ComPtr<ID3DBlob> blob;
  ComPtr<ID3DBlob> errBlob;
  const UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_ENABLE_STRICTNESS;
  HRESULT hr = D3DCompile(src.data(), src.size(), path.c_str(), nullptr, nullptr, entry, target, flags, 0,
                          blob.GetAddressOf(), errBlob.GetAddressOf());
  if (FAILED(hr)) {
    std::string msg = std::string("shader compile failed for ") + entry + " (" + target + ") in " + path;
    if (errBlob && errBlob->GetBufferSize() > 0) {
      msg += ": ";
      msg.append((const char*)errBlob->GetBufferPointer(), errBlob->GetBufferSize());
    }
    throw std::runtime_error(msg);
  }
  return blob;
}

// ---------------------------------------------------------------- Mesh builders (Sprint 1 vertex: pos, normal, uv = 8 floats)

struct Vertex8 {
  float px, py, pz;
  float nx, ny, nz;
  float u, v;
};

void pushVertex8(std::vector<float>& out, const float* p, const float* n, float u, float v) {
  out.insert(out.end(), {p[0], p[1], p[2], n[0], n[1], n[2], u, v});
}

void pushTri(std::vector<float>& out, const float* a, const float* b, const float* c, const float* ua, const float* ub,
             const float* uc) {
  const float ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
  const float vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
  float nx = uy * vz - uz * vy;
  float ny = uz * vx - ux * vz;
  float nz = ux * vy - uy * vx;
  const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
  if (len > 1e-12f) { nx /= len; ny /= len; nz /= len; }
  const float n[3] = {nx, ny, nz};
  pushVertex8(out, a, n, ua[0], ua[1]);
  pushVertex8(out, b, n, ub[0], ub[1]);
  pushVertex8(out, c, n, uc[0], uc[1]);
}

std::vector<float> makeCube() {
  const float p[8][3] = {{-0.5f, -0.5f, -0.5f}, {0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, -0.5f}, {-0.5f, 0.5f, -0.5f},
                         {-0.5f, -0.5f, 0.5f},  {0.5f, -0.5f, 0.5f},  {0.5f, 0.5f, 0.5f},  {-0.5f, 0.5f, 0.5f}};
  const int f[6][4] = {{0, 3, 2, 1}, {4, 5, 6, 7}, {4, 7, 3, 0}, {1, 2, 6, 5}, {3, 7, 6, 2}, {4, 0, 1, 5}};
  const float uv[4][2] = {{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}};
  std::vector<float> out;
  out.reserve(36 * 8);
  for (const auto& q : f) {
    pushTri(out, p[q[0]], p[q[1]], p[q[2]], uv[0], uv[1], uv[2]);
    pushTri(out, p[q[0]], p[q[2]], p[q[3]], uv[0], uv[2], uv[3]);
  }
  return out;
}

std::vector<float> makeDiamond() {
  const float top[3] = {0.0f, 1.0f, 0.0f};
  const float bottom[3] = {0.0f, -1.0f, 0.0f};
  const float ring[4][3] = {{1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}};
  const float uvTop[2] = {0.5f, 0.0f};
  const float uvBottom[2] = {0.5f, 1.0f};
  const float uvRing[4][2] = {{1.0f, 0.5f}, {0.5f, 0.5f}, {0.0f, 0.5f}, {0.5f, 0.5f}};
  std::vector<float> out;
  out.reserve(8 * 3 * 8);
  for (int i = 0; i < 4; ++i) {
    const int j = (i + 1) % 4;
    pushTri(out, top, ring[i], ring[j], uvTop, uvRing[i], uvRing[j]);
    pushTri(out, bottom, ring[j], ring[i], uvBottom, uvRing[j], uvRing[i]);
  }
  return out;
}

std::vector<float> makePlane() {
  // Unit quad on XZ with an explicit +Y normal (the floor must face up to receive the sun and shadows).
  const float n[3] = {0.0f, 1.0f, 0.0f};
  const float a[3] = {-0.5f, 0.0f, -0.5f};
  const float b[3] = {0.5f, 0.0f, -0.5f};
  const float c[3] = {0.5f, 0.0f, 0.5f};
  const float d[3] = {-0.5f, 0.0f, 0.5f};
  std::vector<float> out;
  pushVertex8(out, a, n, 0.0f, 0.0f);
  pushVertex8(out, c, n, 1.0f, 1.0f);
  pushVertex8(out, b, n, 1.0f, 0.0f);
  pushVertex8(out, a, n, 0.0f, 0.0f);
  pushVertex8(out, d, n, 0.0f, 1.0f);
  pushVertex8(out, c, n, 1.0f, 1.0f);
  return out;
}

std::vector<float> makeSphere(int stacks, int slices) {
  const float kPi = 3.14159265358979323846f;
  struct P3 { float x, y, z, u, v; };
  auto pt = [&](float theta, float phi) {
    const float st = std::sin(theta);
    P3 p{st * std::cos(phi), std::cos(theta), st * std::sin(phi), phi / (2.0f * kPi), theta / kPi};
    return p;
  };
  std::vector<float> out;
  out.reserve((size_t)stacks * (size_t)slices * 6 * 8);
  auto emit = [&](const P3& p) {
    const float pos[3] = {p.x, p.y, p.z};
    pushVertex8(out, pos, pos, p.u, p.v);
  };
  for (int i = 0; i < stacks; ++i) {
    const float t0 = kPi * (float)i / (float)stacks;
    const float t1 = kPi * (float)(i + 1) / (float)stacks;
    for (int j = 0; j < slices; ++j) {
      const float p0 = 2.0f * kPi * (float)j / (float)slices;
      const float p1 = 2.0f * kPi * (float)(j + 1) / (float)slices;
      const P3 a = pt(t0, p0);
      const P3 b = pt(t1, p0);
      const P3 c = pt(t1, p1);
      const P3 d = pt(t0, p1);
      if (i != 0) { emit(a); emit(c); emit(d); }
      if (i != stacks - 1) { emit(a); emit(b); emit(c); }
    }
  }
  return out;
}

}  // namespace

// ============================================================================
// SceneGpu
// ============================================================================

SceneGpu::SceneGpu() = default;

SceneGpu::~SceneGpu() {
  try {
    shutdown();
  } catch (...) {
  }
}

D3D12_CPU_DESCRIPTOR_HANDLE SceneGpu::srvCpu(UINT index) const {
  D3D12_CPU_DESCRIPTOR_HANDLE h = srvHeap_->GetCPUDescriptorHandleForHeapStart();
  h.ptr += static_cast<SIZE_T>(index) * srvInc_;
  return h;
}

D3D12_GPU_DESCRIPTOR_HANDLE SceneGpu::srvGpu(UINT index) const {
  D3D12_GPU_DESCRIPTOR_HANDLE h = srvHeap_->GetGPUDescriptorHandleForHeapStart();
  h.ptr += static_cast<UINT64>(index) * srvInc_;
  return h;
}

void SceneGpu::addAssetMessage(const std::string& msg) {
  // Keep only the most recent messages so a broken asset does not grow memory forever.
  if (assetMessages_.size() >= 32) assetMessages_.erase(assetMessages_.begin());
  assetMessages_.push_back(msg);
  std::fprintf(stderr, "[SceneGpu] %s\n", msg.c_str());
}

std::vector<std::string> SceneGpu::takeAssetMessages() {
  std::vector<std::string> out;
  out.swap(assetMessages_);
  return out;
}

void SceneGpu::shutdown() {
  initialized_ = false;
  if (hudGpu_) {
    hudGpu_->shutdown();
    hudGpu_.reset();
  }
  if (fontAtlas_) {
    fontAtlas_->shutdown();
    fontAtlas_.reset();
  }
  if (frameCbMapped_ && frameCB_) {
    frameCB_->Unmap(0, nullptr);
    frameCbMapped_ = nullptr;
  }
  frameCB_.Reset();
  if (timestampMapped_ && timestampReadback_) {
    timestampReadback_->Unmap(0, nullptr);
    timestampMapped_ = nullptr;
  }
  timestampReadback_.Reset();
  timestampHeap_.Reset();
  timestampFreq_ = 0;
  timingEnabled_ = false;
  if (uploadEvent_) {
    CloseHandle(uploadEvent_);
    uploadEvent_ = nullptr;
  }
  uploadFence_.Reset();
  uploadCmd_.Reset();
  uploadAlloc_.Reset();
  for (MeshGPU& m : meshes_) {
    m.buf.Reset();
    m.count = 0;
  }
  textures_.clear();
  models_.clear();
  modelIndex_.clear();
  texIdCache_.clear();
  modelIdCache_.clear();
  freeSrvIndices_.clear();
  retiredTextures_.clear();
  retiredModels_.clear();
  retireFenceHint_ = 0;
  uploadBatch_ = false;
  batchHasCommands_ = false;
  batchStaging_.clear();
  textureReloadCount_ = 0;
  modelReloadCount_ = 0;
  pso_.Reset();
  skyPso_.Reset();
  postPso_.Reset();
  particlePso_.Reset();
  transparentPso_.Reset();
  shadowPso_.Reset();
  rootSig_.Reset();
  postRootSig_.Reset();
  shadowMap_.Reset();
  depth_.Reset();
  sceneColorMsaa_.Reset();
  sceneColor_.Reset();
  offscreen_.Reset();
  postSrvHeap_.Reset();
  srvHeap_.Reset();
  dsvHeap_.Reset();
  rtvHeap_.Reset();
  queue_.Reset();
  device_.Reset();
}

// Sprint 23 (G): upload CPU data to a DEFAULT-heap buffer through a staging buffer and the shared upload list.
void SceneGpu::uploadBufferToDefault(const void* data, UINT64 bytes, ComPtr<ID3D12Resource>& out,
                                     D3D12_RESOURCE_STATES finalState) {
  D3D12_RESOURCE_DESC bd = bufferDesc(bytes);
  const D3D12_HEAP_PROPERTIES uploadHeap = heapProps(D3D12_HEAP_TYPE_UPLOAD);
  const D3D12_HEAP_PROPERTIES defaultHeap = heapProps(D3D12_HEAP_TYPE_DEFAULT);
  ComPtr<ID3D12Resource> staging;
  check(device_->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                         IID_PPV_ARGS(staging.GetAddressOf())),
        "SceneGpu create staging buffer");
  void* ptr = nullptr;
  D3D12_RANGE readRange{0, 0};
  check(staging->Map(0, &readRange, &ptr), "SceneGpu map staging buffer");
  std::memcpy(ptr, data, static_cast<size_t>(bytes));
  staging->Unmap(0, nullptr);
  check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                         IID_PPV_ARGS(out.GetAddressOf())),
        "SceneGpu create default buffer");
  if (!uploadBatch_) {
    check(uploadAlloc_->Reset(), "SceneGpu upload allocator Reset");
    check(uploadCmd_->Reset(uploadAlloc_.Get(), nullptr), "SceneGpu upload cmd Reset");
  }
  uploadCmd_->CopyBufferRegion(out.Get(), 0, staging.Get(), 0, bytes);
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.pResource = out.Get();
  barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
  barrier.Transition.StateAfter = finalState;
  uploadCmd_->ResourceBarrier(1, &barrier);
  if (uploadBatch_) {
    batchStaging_.push_back(staging);
    batchHasCommands_ = true;
  } else {
    check(uploadCmd_->Close(), "SceneGpu upload cmd Close");
    runUploadCommands();
  }
}

void SceneGpu::beginUploadBatch() {
  if (uploadBatch_) return;
  uploadBatch_ = true;
  batchHasCommands_ = false;
  batchStaging_.clear();
  check(uploadAlloc_->Reset(), "SceneGpu batch upload allocator Reset");
  check(uploadCmd_->Reset(uploadAlloc_.Get(), nullptr), "SceneGpu batch upload cmd Reset");
}

void SceneGpu::endUploadBatch() {
  if (!uploadBatch_) return;
  check(uploadCmd_->Close(), "SceneGpu batch upload cmd Close");
  if (batchHasCommands_) runUploadCommands();
  batchStaging_.clear();
  uploadBatch_ = false;
  batchHasCommands_ = false;
}

void SceneGpu::preloadScene(const SceneDef& scene) {
  beginUploadBatch();
  try {
    for (const EntityDef& e : scene.entities) {
      if (e.textureId >= 0) ensureTextureId(e.textureId);
      if (e.normalTextureId >= 0) ensureTextureId(e.normalTextureId, flatNormalSrv_);
      if (e.ormTextureId >= 0) ensureTextureId(e.ormTextureId, defaultOrmSrv_);
      if (e.modelId >= 0) ensureModelId(e.modelId);
    }
  } catch (...) {
    // Close the partially recorded batch before propagating.
    try { endUploadBatch(); } catch (...) {}
    throw;
  }
  endUploadBatch();
}

void SceneGpu::createMesh(int slot, const std::vector<float>& verts) {
  const UINT64 bytes = verts.size() * sizeof(float);
  if (bytes == 0) throw std::runtime_error("mesh has no vertices");
  MeshGPU& m = meshes_[slot];
  uploadBufferToDefault(verts.data(), bytes, m.buf, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
  m.vbv.BufferLocation = m.buf->GetGPUVirtualAddress();
  m.vbv.SizeInBytes = static_cast<UINT>(bytes);
  m.vbv.StrideInBytes = 8 * sizeof(float);
  m.count = static_cast<UINT>(verts.size() / 8);
}

void SceneGpu::createMeshes() {
  createMesh(static_cast<int>(MeshKind::Sphere), makeSphere(14, 24));
  createMesh(static_cast<int>(MeshKind::Cube), makeCube());
  createMesh(static_cast<int>(MeshKind::Plane), makePlane());
  createMesh(static_cast<int>(MeshKind::Diamond), makeDiamond());
}

// Runs the already-closed upload command list and waits for it to finish.
void SceneGpu::runUploadCommands() {
  ID3D12CommandList* lists[] = {uploadCmd_.Get()};
  queue_->ExecuteCommandLists(1, lists);
  const UINT64 sig = ++uploadFenceValue_;
  check(queue_->Signal(uploadFence_.Get(), sig), "SceneGpu upload Signal");
  if (uploadFence_->GetCompletedValue() < sig) {
    check(uploadFence_->SetEventOnCompletion(sig, uploadEvent_), "SceneGpu upload SetEventOnCompletion");
    const DWORD r = WaitForSingleObject(uploadEvent_, 15000);
    if (r != WAIT_OBJECT_0) throw std::runtime_error("SceneGpu upload wait timed out");
  }
}

UINT SceneGpu::allocSrvIndex() {
  if (!freeSrvIndices_.empty()) {
    const UINT idx = freeSrvIndices_.back();
    freeSrvIndices_.pop_back();
    return idx;
  }
  if (nextSrvIndex_ >= kSrvHeapSize) return 0;
  return nextSrvIndex_++;
}

void SceneGpu::retireTextureEntry(const TexEntry& entry) {
  if (!entry.res) return;  // failed/fallback entries own no GPU resource or SRV slot
  ++textureReloadCount_;
  RetiredTexture rt;
  rt.res = entry.res;
  rt.srvIndex = entry.srvIndex;
  rt.retireFence = retireFenceHint_;
  retiredTextures_.push_back(std::move(rt));
}

void SceneGpu::retireModelEntry(std::unique_ptr<ModelEntry>&& entry) {
  if (!entry) return;
  ++modelReloadCount_;
  RetiredModel rm;
  rm.entry = std::move(entry);
  rm.retireFence = retireFenceHint_;
  retiredModels_.push_back(std::move(rm));
}

void SceneGpu::collectGarbage(UINT64 completedFenceValue) {
  for (size_t i = 0; i < retiredTextures_.size();) {
    if (retiredTextures_[i].retireFence <= completedFenceValue) {
      freeSrvIndices_.push_back(retiredTextures_[i].srvIndex);
      retiredTextures_.erase(retiredTextures_.begin() + static_cast<std::ptrdiff_t>(i));
    } else {
      ++i;
    }
  }
  for (size_t i = 0; i < retiredModels_.size();) {
    if (retiredModels_[i].retireFence <= completedFenceValue) {
      retiredModels_.erase(retiredModels_.begin() + static_cast<std::ptrdiff_t>(i));
    } else {
      ++i;
    }
  }
}

UINT SceneGpu::srvSlotsInUse() const {
  const UINT high = nextSrvIndex_ > kTextureSrvStart ? nextSrvIndex_ - kTextureSrvStart : 0;
  return high - static_cast<UINT>(freeSrvIndices_.size());
}

UINT SceneGpu::liveTextureResources() const {
  UINT n = 0;
  for (const TexEntry& t : textures_) if (t.res) ++n;
  return n;
}

UINT SceneGpu::liveModelResources() const {
  UINT n = 0;
  for (const auto& m : models_) if (m) ++n;
  return n;
}

UINT SceneGpu::uploadTextureFromBgra(const std::vector<uint8_t>& pixels, int w, int h, bool* outCreated) {
  if (outCreated) *outCreated = false;
  if (w <= 0 || h <= 0) return kDefaultWhiteSrv;
  const UINT srvIndex = allocSrvIndex();
  if (srvIndex == 0) return kDefaultWhiteSrv;
  auto fail = [&]() -> UINT {
    freeSrvIndices_.push_back(srvIndex);
    return kDefaultWhiteSrv;
  };
  const UINT rowPitch = (static_cast<UINT>(w) * 4u + 255u) & ~255u;
  const UINT64 uploadSize = static_cast<UINT64>(rowPitch) * static_cast<UINT64>(h);

  D3D12_RESOURCE_DESC bufDesc = bufferDesc(uploadSize);
  const D3D12_HEAP_PROPERTIES uploadHeap = heapProps(D3D12_HEAP_TYPE_UPLOAD);
  ComPtr<ID3D12Resource> upload;
  if (FAILED(device_->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bufDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
                                              nullptr, IID_PPV_ARGS(upload.GetAddressOf())))) {
    return fail();
  }
  uint8_t* dst = nullptr;
  D3D12_RANGE noRead{0, 0};
  if (FAILED(upload->Map(0, &noRead, reinterpret_cast<void**>(&dst)))) return fail();
  for (int y = 0; y < h; ++y) {
    std::memcpy(dst + static_cast<size_t>(y) * rowPitch, pixels.data() + static_cast<size_t>(y) * w * 4,
                static_cast<size_t>(w) * 4);
  }
  upload->Unmap(0, nullptr);

  D3D12_RESOURCE_DESC texDesc = tex2dDesc(static_cast<UINT64>(w), static_cast<UINT64>(h), DXGI_FORMAT_B8G8R8A8_UNORM,
                                          D3D12_RESOURCE_FLAG_NONE);
  const D3D12_HEAP_PROPERTIES defaultHeap = heapProps(D3D12_HEAP_TYPE_DEFAULT);
  ComPtr<ID3D12Resource> tex;
  if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &texDesc, D3D12_RESOURCE_STATE_COPY_DEST,
                                              nullptr, IID_PPV_ARGS(tex.GetAddressOf())))) {
    return fail();
  }
  if (!uploadBatch_) {
    if (FAILED(uploadAlloc_->Reset()) || FAILED(uploadCmd_->Reset(uploadAlloc_.Get(), nullptr))) return fail();
  }
  D3D12_TEXTURE_COPY_LOCATION srcLoc{};
  srcLoc.pResource = upload.Get();
  srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  srcLoc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  srcLoc.PlacedFootprint.Footprint.Width = static_cast<UINT>(w);
  srcLoc.PlacedFootprint.Footprint.Height = static_cast<UINT>(h);
  srcLoc.PlacedFootprint.Footprint.Depth = 1;
  srcLoc.PlacedFootprint.Footprint.RowPitch = rowPitch;
  D3D12_TEXTURE_COPY_LOCATION dstLoc{};
  dstLoc.pResource = tex.Get();
  dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  dstLoc.SubresourceIndex = 0;
  uploadCmd_->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.pResource = tex.Get();
  barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
  barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  uploadCmd_->ResourceBarrier(1, &barrier);
  if (uploadBatch_) {
    batchStaging_.push_back(upload);
    batchHasCommands_ = true;
  } else {
    if (FAILED(uploadCmd_->Close())) return fail();
    runUploadCommands();
  }

  D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
  srv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  srv.Texture2D.MipLevels = 1;
  const D3D12_CPU_DESCRIPTOR_HANDLE srvHandle = srvCpu(srvIndex);
  device_->CreateShaderResourceView(tex.Get(), &srv, srvHandle);

  TexEntry entry;
  entry.srvIndex = srvIndex;
  entry.width = w;
  entry.height = h;
  entry.res = tex;
  textures_.push_back(std::move(entry));
  if (outCreated) *outCreated = true;
  return srvIndex;
}

UINT SceneGpu::createWhiteTexture() {
  const std::vector<uint8_t> white(4, 255);
  bool created = false;
  const UINT srv = uploadTextureFromBgra(white, 1, 1, &created);
  if (created) textures_.back().key = "<white>";
  return srv;
}

UINT SceneGpu::ensureTexture(const std::string& relPath, UINT fallbackSrv, bool* outOk, double* outNextCheck) {
  if (outOk) *outOk = false;
  if (relPath.empty()) return fallbackSrv;
  const double nowSec = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  const std::string failKey = relPath + "|fallback=" + std::to_string(fallbackSrv);
  // Sprint 23 (D): cached entries skip all disk checks until the 0.5s refresh deadline.
  for (const TexEntry& t : textures_) {
    if ((t.key == relPath || t.key == failKey) && t.nextCheck > nowSec) {
      if (outNextCheck) *outNextCheck = t.nextCheck;
      if (t.key == relPath) {
        if (outOk) *outOk = true;
        return t.srvIndex;
      }
      return fallbackSrv;
    }
  }
  const double nextCheck = nowSec + 0.5;
  struct NextCheckGuard {
    double* out;
    double value;
    ~NextCheckGuard() { if (out) *out = value; }
  } nextCheckGuard{outNextCheck, nextCheck};
  auto removeOldTextureEntries = [&](const std::string& path) {
    for (size_t i = 0; i < textures_.size();) {
      const bool match = textures_[i].key == path || textures_[i].key.rfind(path + "|fallback=", 0) == 0;
      if (match) {
        retireTextureEntry(textures_[i]);
        textures_.erase(textures_.begin() + static_cast<std::ptrdiff_t>(i));
      } else {
        ++i;
      }
    }
  };
  const auto fcStart = std::chrono::steady_clock::now();
  const std::string resolved = resolveAssetFile(relPath);
  if (resolved.empty()) {
    frameFileCheckMs_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - fcStart).count();
    for (TexEntry& t : textures_) {
      if (t.key == failKey && t.mtime == 0) {
        t.nextCheck = nextCheck;
        if (outNextCheck) *outNextCheck = nextCheck;
        return fallbackSrv;
      }
    }
    // File disappeared: retire any previously loaded real texture for this path.
    removeOldTextureEntries(relPath);
    addAssetMessage("texture not found: " + relPath);
    TexEntry failed;
    failed.key = failKey;
    failed.mtime = 0;
    failed.nextCheck = nextCheck;
    failed.srvIndex = fallbackSrv;
    textures_.push_back(std::move(failed));
    return fallbackSrv;
  }
  const uint64_t m = fileMtimeOf(resolved);
  frameFileCheckMs_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - fcStart).count();
  for (TexEntry& t : textures_) {
    if (t.key == relPath && t.mtime == m) {
      t.nextCheck = nextCheck;
      if (outOk) *outOk = true;
      if (outNextCheck) *outNextCheck = nextCheck;
      return t.srvIndex;
    }
    if (t.key == failKey && t.mtime == m) {
      t.nextCheck = nextCheck;
      if (outNextCheck) *outNextCheck = nextCheck;
      return fallbackSrv;
    }
  }
  std::vector<uint8_t> pixels;
  int w = 0, h = 0;
  std::string err;
  if (!decodeImageFile(resolved, pixels, w, h, err)) {
    removeOldTextureEntries(relPath);
    addAssetMessage("texture decode failed (" + err + "): " + relPath);
    TexEntry failed;
    failed.key = failKey;
    failed.mtime = m;
    failed.nextCheck = nextCheck;
    failed.srvIndex = fallbackSrv;
    textures_.push_back(std::move(failed));
    return fallbackSrv;
  }
  // Reload: retire the previous entry (SRV slot + resource) and reuse it after the fence completes.
  removeOldTextureEntries(relPath);
  bool created = false;
  const UINT srv = uploadTextureFromBgra(pixels, w, h, &created);
  if (created) {
    textures_.back().key = relPath;
    textures_.back().mtime = m;
    textures_.back().nextCheck = nextCheck;
    if (outOk) *outOk = true;
  } else {
    TexEntry failed;
    failed.key = failKey;
    failed.mtime = m;
    failed.nextCheck = nextCheck;
    failed.srvIndex = fallbackSrv;
    textures_.push_back(std::move(failed));
    return fallbackSrv;
  }
  return srv;
}

void SceneGpu::retireModelTextures(const std::string& modelPath) {
  const std::string prefix = "<model:" + modelPath + ":";
  for (size_t i = 0; i < textures_.size();) {
    if (textures_[i].key.rfind(prefix, 0) == 0) {
      retireTextureEntry(textures_[i]);
      textures_.erase(textures_.begin() + static_cast<std::ptrdiff_t>(i));
    } else {
      ++i;
    }
  }
}

UINT SceneGpu::ensureTextureId(int id, UINT fallbackSrv, bool* outOk) {
  if (outOk) *outOk = false;
  if (id < 0) return fallbackSrv;
  const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(id)) << 32) | static_cast<uint32_t>(fallbackSrv);
  const double nowSec = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  auto it = texIdCache_.find(key);
  if (it != texIdCache_.end() && it->second.valid && it->second.nextCheck > nowSec) {
    if (outOk) *outOk = it->second.ok;
    return it->second.srv;
  }
  bool ok = false;
  double nextCheck = nowSec + 0.5;
  const UINT srv = ensureTexture(textureAssetPath(id), fallbackSrv, &ok, &nextCheck);
  TexIdCache& c = texIdCache_[key];
  c.srv = srv;
  c.ok = ok;
  c.valid = true;
  c.nextCheck = nextCheck;
  if (outOk) *outOk = ok;
  return srv;
}

int SceneGpu::ensureModelId(int id) {
  if (id < 0) return -1;
  const double nowSec = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  auto it = modelIdCache_.find(id);
  if (it != modelIdCache_.end() && it->second.valid && it->second.nextCheck > nowSec) return it->second.index;
  double nextCheck = nowSec + 0.5;
  const int index = ensureModel(modelAssetPath(id), &nextCheck);
  ModelIdCache& c = modelIdCache_[id];
  c.index = index;
  c.valid = true;
  c.nextCheck = nextCheck;
  return index;
}

int SceneGpu::ensureModel(const std::string& relPath, double* outNextCheck) {
  if (relPath.empty()) return -1;
  const double nowSec = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  const auto found = modelIndex_.find(relPath);
  if (found != modelIndex_.end()) {
    const ModelEntry& existing = *models_[found->second];
    if (existing.nextCheck > nowSec) {
      if (outNextCheck) *outNextCheck = existing.nextCheck;
      return existing.failed ? -1 : found->second;
    }
  }
  const double nextCheck = nowSec + 0.5;
  struct NextCheckGuard {
    double* out;
    double value;
    ~NextCheckGuard() { if (out) *out = value; }
  } nextCheckGuard{outNextCheck, nextCheck};
  const auto fcStart = std::chrono::steady_clock::now();
  const std::string resolved = resolveAssetFile(relPath);
  const uint64_t m = resolved.empty() ? 0 : fileMtimeOf(resolved);
  frameFileCheckMs_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - fcStart).count();
  if (found != modelIndex_.end()) {
    ModelEntry& existing = *models_[found->second];
    // Same mtime: reuse success or suppress repeated failures; a changed/created file is retried.
    if (existing.mtime == m) {
      existing.nextCheck = nextCheck;
      if (outNextCheck) *outNextCheck = nextCheck;
      return existing.failed ? -1 : found->second;
    }
    // Reload: retire the old model together with its embedded/texture entries before uploading replacements.
    retireModelEntry(std::move(models_[static_cast<size_t>(found->second)]));
    retireModelTextures(relPath);
  }
  auto markFailed = [&](const std::string& why) -> int {
    addAssetMessage("model failed (" + why + "): " + relPath);
    retireModelTextures(relPath);  // clean up textures uploaded by the failed attempt
    auto e = std::make_unique<ModelEntry>();
    e->path = relPath;
    e->mtime = m;
    e->nextCheck = nextCheck;
    e->failed = true;
    const int idx = static_cast<int>(models_.size());
    models_.push_back(std::move(e));
    modelIndex_[relPath] = idx;
    return -1;
  };
  if (resolved.empty()) return markFailed("not found");

  GltfModel gm;
  try {
    gm = loadGltfModel(resolved);
  } catch (const std::exception& e) {
    return markFailed(e.what());
  }

  auto entry = std::make_unique<ModelEntry>();
  entry->path = relPath;
  entry->mtime = m;
  entry->nextCheck = nextCheck;

  // Textures referenced by the glTF materials (embedded in GLB or external image files).
  std::vector<UINT> texSrv(gm.textures.size(), kDefaultWhiteSrv);
  std::vector<bool> texOk(gm.textures.size(), false);
  for (size_t i = 0; i < gm.textures.size(); ++i) {
    std::vector<uint8_t> pixels;
    int w = 0, h = 0;
    std::string err;
    bool ok = false;
    if (gm.textures[i].embedded) {
      ok = decodeImageMemory(gm.textures[i].bytes, pixels, w, h, err);
    } else {
      std::string tp = resolveAssetFile(gm.textures[i].path);
      if (tp.empty()) tp = gm.textures[i].path;
      ok = decodeImageFile(tp, pixels, w, h, err);
    }
    if (ok) {
      bool created = false;
      const UINT srv = uploadTextureFromBgra(pixels, w, h, &created);
      if (created) textures_.back().key = "<model:" + relPath + ":" + std::to_string(i) + ">";
      texSrv[i] = srv;
      texOk[i] = true;
    } else {
      addAssetMessage("model texture decode failed (" + err + "): " + relPath);
    }
  }

  std::vector<int> primitiveToPart(gm.primitives.size(), -1);
  for (size_t pi = 0; pi < gm.primitives.size(); ++pi) {
    const GltfPrimitive& gp = gm.primitives[pi];
    ModelPart part;
    const UINT64 vbBytes = static_cast<UINT64>(gp.vertices.size()) * sizeof(GltfVertex);
    const UINT64 ibBytes = static_cast<UINT64>(gp.indices.size()) * sizeof(uint32_t);
    if (vbBytes == 0 || ibBytes == 0) continue;
    try {
      uploadBufferToDefault(gp.vertices.data(), vbBytes, part.vb, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
      uploadBufferToDefault(gp.indices.data(), ibBytes, part.ib, D3D12_RESOURCE_STATE_INDEX_BUFFER);
    } catch (const std::exception&) {
      return markFailed("vertex/index buffer creation failed");
    }
    part.vbv.BufferLocation = part.vb->GetGPUVirtualAddress();
    part.vbv.SizeInBytes = static_cast<UINT>(vbBytes);
    part.vbv.StrideInBytes = sizeof(GltfVertex);
    part.ibv.BufferLocation = part.ib->GetGPUVirtualAddress();
    part.ibv.SizeInBytes = static_cast<UINT>(ibBytes);
    part.ibv.Format = DXGI_FORMAT_R32_UINT;
    part.indexCount = static_cast<UINT>(gp.indices.size());
    for (int k = 0; k < 4; ++k) part.baseColor[k] = gp.baseColor[k];
    part.metallic = std::clamp(gp.metallic, 0.0f, 1.0f);
    part.roughness = std::clamp(gp.roughness, 0.0f, 1.0f);
    part.texSrvIndex = (gp.textureIndex >= 0 && gp.textureIndex < static_cast<int>(texSrv.size())) ? texSrv[static_cast<size_t>(gp.textureIndex)]
                                                                                                   : kDefaultWhiteSrv;
    if (gp.normalTextureIndex >= 0 && gp.normalTextureIndex < static_cast<int>(texSrv.size()) &&
        texOk[static_cast<size_t>(gp.normalTextureIndex)]) {
      part.hasNormal = true;
      part.normalSrvIndex = texSrv[static_cast<size_t>(gp.normalTextureIndex)];
    }
    if (gp.ormTextureIndex >= 0 && gp.ormTextureIndex < static_cast<int>(texSrv.size()) &&
        texOk[static_cast<size_t>(gp.ormTextureIndex)]) {
      part.hasOrm = true;
      part.ormHasAo = gp.ormHasAo;
      part.ormSrvIndex = texSrv[static_cast<size_t>(gp.ormTextureIndex)];
    }
    primitiveToPart[pi] = static_cast<int>(entry->parts.size());
    entry->parts.push_back(std::move(part));
  }
  if (entry->parts.empty()) return markFailed("no usable primitives");

  for (const GltfInstance& gi : gm.instances) {
    if (gi.primitive < 0 || gi.primitive >= static_cast<int>(primitiveToPart.size())) continue;
    const int partIndex = primitiveToPart[static_cast<size_t>(gi.primitive)];
    if (partIndex < 0) continue;
    ModelInstance mi;
    mi.part = partIndex;
    std::memcpy(&mi.matrix, gi.matrix.data(), 16 * sizeof(float));
    entry->instances.push_back(mi);
  }
  const int idx = static_cast<int>(models_.size());
  models_.push_back(std::move(entry));
  modelIndex_[relPath] = idx;
  return idx;
}

void SceneGpu::swapWith(SceneGpu& other) noexcept {
  using std::swap;
  swap(batchStaging_, other.batchStaging_);
  swap(batchHasCommands_, other.batchHasCommands_);
  swap(uploadBatch_, other.uploadBatch_);
  swap(width_, other.width_);
  swap(height_, other.height_);
  swap(device_, other.device_);
  swap(queue_, other.queue_);
  swap(offscreen_, other.offscreen_);
  swap(sceneColor_, other.sceneColor_);
  swap(sceneColorMsaa_, other.sceneColorMsaa_);
  swap(depth_, other.depth_);
  swap(shadowMap_, other.shadowMap_);
  swap(rtvHeap_, other.rtvHeap_);
  swap(dsvHeap_, other.dsvHeap_);
  swap(srvHeap_, other.srvHeap_);
  swap(postSrvHeap_, other.postSrvHeap_);
  swap(srvInc_, other.srvInc_);
  swap(dsvInc_, other.dsvInc_);
  swap(rtvInc_, other.rtvInc_);
  swap(msaaSamples_, other.msaaSamples_);
  swap(rootSig_, other.rootSig_);
  swap(postRootSig_, other.postRootSig_);
  swap(pso_, other.pso_);
  swap(skyPso_, other.skyPso_);
  swap(postPso_, other.postPso_);
  swap(particlePso_, other.particlePso_);
  swap(transparentPso_, other.transparentPso_);
  swap(shadowPso_, other.shadowPso_);
  for (int i = 0; i < 4; ++i) swap(meshes_[i], other.meshes_[i]);
  swap(frameCB_, other.frameCB_);
  swap(frameCbMapped_, other.frameCbMapped_);
  swap(frameSlot_, other.frameSlot_);
  swap(timestampHeap_, other.timestampHeap_);
  swap(timestampReadback_, other.timestampReadback_);
  swap(timestampMapped_, other.timestampMapped_);
  swap(timestampFreq_, other.timestampFreq_);
  swap(timingEnabled_, other.timingEnabled_);
  swap(lastSlot_, other.lastSlot_);
  for (int i = 0; i < 4; ++i) {
    swap(slotDrawCalls_[i], other.slotDrawCalls_[i]);
    swap(slotTriangles_[i], other.slotTriangles_[i]);
  }
  swap(frameFileCheckMs_, other.frameFileCheckMs_);
  swap(textureReloadCount_, other.textureReloadCount_);
  swap(modelReloadCount_, other.modelReloadCount_);
  swap(uploadAlloc_, other.uploadAlloc_);
  swap(uploadCmd_, other.uploadCmd_);
  swap(uploadFence_, other.uploadFence_);
  swap(uploadEvent_, other.uploadEvent_);
  swap(uploadFenceValue_, other.uploadFenceValue_);
  swap(textures_, other.textures_);
  swap(texIdCache_, other.texIdCache_);
  swap(modelIdCache_, other.modelIdCache_);
  swap(nextSrvIndex_, other.nextSrvIndex_);
  swap(freeSrvIndices_, other.freeSrvIndices_);
  swap(retiredTextures_, other.retiredTextures_);
  swap(retiredModels_, other.retiredModels_);
  swap(retireFenceHint_, other.retireFenceHint_);
  swap(flatNormalSrv_, other.flatNormalSrv_);
  swap(defaultOrmSrv_, other.defaultOrmSrv_);
  swap(models_, other.models_);
  swap(modelIndex_, other.modelIndex_);
  swap(hudGpu_, other.hudGpu_);
  swap(fontAtlas_, other.fontAtlas_);
  swap(shaderPath_, other.shaderPath_);
  swap(state_, other.state_);
  swap(sceneState_, other.sceneState_);
  swap(msaaState_, other.msaaState_);
  swap(shadowState_, other.shadowState_);
  swap(initialized_, other.initialized_);
  swap(assetMessages_, other.assetMessages_);
}

void SceneGpu::init(ID3D12Device* device, ID3D12CommandQueue* queue, int width, int height, const std::string& shaderPath,
                    const D3D12_CPU_DESCRIPTOR_HANDLE* srvCpu) {
  // Transactional reload: build everything into a fresh instance and only swap it in on success.
  // On failure the candidate is destroyed and the current shaders/resources keep rendering.
  SceneGpu candidate;
  candidate.initFresh(device, queue, width, height, shaderPath, srvCpu);
  swapWith(candidate);
  candidate.shutdown();
}

void SceneGpu::initFresh(ID3D12Device* device, ID3D12CommandQueue* queue, int width, int height, const std::string& shaderPath,
                         const D3D12_CPU_DESCRIPTOR_HANDLE* srvCpu) {
  device_ = device;
  queue_ = queue;
  width_ = width;
  height_ = height;
  shaderPath_ = shaderPath;
  textures_.clear();
  models_.clear();
  modelIndex_.clear();
  texIdCache_.clear();
  modelIdCache_.clear();
  freeSrvIndices_.clear();
  retiredTextures_.clear();
  retiredModels_.clear();
  retireFenceHint_ = 0;
  uploadBatch_ = false;
  batchHasCommands_ = false;
  batchStaging_.clear();
  textureReloadCount_ = 0;
  modelReloadCount_ = 0;

  // ----- Descriptor heaps
  {
    D3D12_DESCRIPTOR_HEAP_DESC rtvHd{};
    rtvHd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvHd.NumDescriptors = 2;  // 0 = final offscreen (post+HUD), 1 = sceneColor (3D scene before post)
    check(device_->CreateDescriptorHeap(&rtvHd, IID_PPV_ARGS(rtvHeap_.GetAddressOf())), "SceneGpu create RTV heap");
    rtvInc_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_DESCRIPTOR_HEAP_DESC dsvHd{};
    dsvHd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    dsvHd.NumDescriptors = kDsvCount;
    check(device_->CreateDescriptorHeap(&dsvHd, IID_PPV_ARGS(dsvHeap_.GetAddressOf())), "SceneGpu create DSV heap");
    dsvInc_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    D3D12_DESCRIPTOR_HEAP_DESC srvHd{};
    srvHd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvHd.NumDescriptors = kSrvHeapSize;
    srvHd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    check(device_->CreateDescriptorHeap(&srvHd, IID_PPV_ARGS(srvHeap_.GetAddressOf())), "SceneGpu create SRV heap");
    srvInc_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    // Post-process source (sceneColor_) lives in its own 1-descriptor heap so srvHeap_ indices stay unchanged.
    D3D12_DESCRIPTOR_HEAP_DESC postHd{};
    postHd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    postHd.NumDescriptors = 1;
    postHd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    check(device_->CreateDescriptorHeap(&postHd, IID_PPV_ARGS(postSrvHeap_.GetAddressOf())), "SceneGpu create post SRV heap");
  }

  // ----- Upload command objects (textures / models)
  {
    check(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(uploadAlloc_.GetAddressOf())),
          "SceneGpu create upload allocator");
    check(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, uploadAlloc_.Get(), nullptr,
                                     IID_PPV_ARGS(uploadCmd_.GetAddressOf())),
          "SceneGpu create upload cmd list");
    check(uploadCmd_->Close(), "SceneGpu close upload cmd list");
    check(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(uploadFence_.GetAddressOf())), "SceneGpu create upload fence");
    uploadEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!uploadEvent_) throw std::runtime_error("SceneGpu CreateEventW failed");
  }

  const D3D12_HEAP_PROPERTIES defaultHeap = heapProps(D3D12_HEAP_TYPE_DEFAULT);
  const D3D12_HEAP_PROPERTIES uploadHeap = heapProps(D3D12_HEAP_TYPE_UPLOAD);

  // ----- Offscreen color target (+ optional SRV for the editor viewport)
  {
    D3D12_RESOURCE_DESC od = tex2dDesc(static_cast<UINT64>(width_), static_cast<UINT64>(height_), kColorFormat,
                                       D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &od, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                           IID_PPV_ARGS(offscreen_.GetAddressOf())),
          "SceneGpu create color target");
    device_->CreateRenderTargetView(offscreen_.Get(), nullptr, rtvHeap_->GetCPUDescriptorHandleForHeapStart());
  }

  // ----- 3D scene target (Sprint 9/10): render into 4x MSAA sceneColorMsaa_ when supported, resolve to sceneColor_,
  //       then the post pass samples sceneColor_ and writes the final offscreen target.
  {
    // Pick 4x MSAA only when the device supports it for both the color and depth formats.
    msaaSamples_ = 1;
    D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS q{};
    q.SampleCount = 4;
    q.Flags = D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE;
    q.Format = kColorFormat;
    const bool color4x = SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &q, sizeof(q))) &&
                         q.NumQualityLevels > 0;
    q = {};
    q.SampleCount = 4;
    q.Flags = D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE;
    q.Format = kDepthFormat;
    const bool depth4x = SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &q, sizeof(q))) &&
                         q.NumQualityLevels > 0;
    if (color4x && depth4x) msaaSamples_ = 4;

    D3D12_RESOURCE_DESC sd = tex2dDesc(static_cast<UINT64>(width_), static_cast<UINT64>(height_), kColorFormat,
                                       D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &sd, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                           nullptr, IID_PPV_ARGS(sceneColor_.GetAddressOf())),
          "SceneGpu create scene color target");
    D3D12_CPU_DESCRIPTOR_HANDLE h1 = rtvHeap_->GetCPUDescriptorHandleForHeapStart();
    h1.ptr += rtvInc_;  // RTV slot 1 = 3D scene (MSAA target or direct sceneColor_)
    if (msaaSamples_ > 1) {
      D3D12_RESOURCE_DESC mdesc = sd;
      mdesc.SampleDesc.Count = msaaSamples_;
      mdesc.SampleDesc.Quality = 0;
      check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &mdesc, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                             nullptr, IID_PPV_ARGS(sceneColorMsaa_.GetAddressOf())),
            "SceneGpu create MSAA scene color target");
      device_->CreateRenderTargetView(sceneColorMsaa_.Get(), nullptr, h1);
      msaaState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
    } else {
      device_->CreateRenderTargetView(sceneColor_.Get(), nullptr, h1);
    }

    D3D12_SHADER_RESOURCE_VIEW_DESC ssd{};
    ssd.Format = kColorFormat;
    ssd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    ssd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    ssd.Texture2D.MipLevels = 1;
    device_->CreateShaderResourceView(sceneColor_.Get(), &ssd, postSrvHeap_->GetCPUDescriptorHandleForHeapStart());
    sceneState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  }

  // ----- Depth targets: main depth (DSV 0) + shadow map (DSV 1 / SRV 0)
  {
    D3D12_RESOURCE_DESC dd = tex2dDesc(static_cast<UINT64>(width_), static_cast<UINT64>(height_), kDepthFormat,
                                       D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    dd.SampleDesc.Count = msaaSamples_;
    dd.SampleDesc.Quality = 0;
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &dd, D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr,
                                           IID_PPV_ARGS(depth_.GetAddressOf())),
          "SceneGpu create depth target");
    D3D12_CPU_DESCRIPTOR_HANDLE d0 = dsvHeap_->GetCPUDescriptorHandleForHeapStart();
    D3D12_DEPTH_STENCIL_VIEW_DESC mainDsv{};
    mainDsv.Format = kDepthFormat;
    mainDsv.ViewDimension = msaaSamples_ > 1 ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
    device_->CreateDepthStencilView(depth_.Get(), &mainDsv, d0);

    D3D12_RESOURCE_DESC sdd = tex2dDesc(kShadowSize, kShadowSize, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &sdd, D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr,
                                           IID_PPV_ARGS(shadowMap_.GetAddressOf())),
          "SceneGpu create shadow map");
    D3D12_DEPTH_STENCIL_VIEW_DESC sdv{};
    sdv.Format = DXGI_FORMAT_D32_FLOAT;
    sdv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    D3D12_CPU_DESCRIPTOR_HANDLE d1 = d0;
    d1.ptr += dsvInc_;
    device_->CreateDepthStencilView(shadowMap_.Get(), &sdv, d1);

    D3D12_SHADER_RESOURCE_VIEW_DESC ssrv{};
    ssrv.Format = DXGI_FORMAT_R32_FLOAT;
    ssrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    ssrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    ssrv.Texture2D.MipLevels = 1;
    const D3D12_CPU_DESCRIPTOR_HANDLE shadowSrvHandle = srvHeap_->GetCPUDescriptorHandleForHeapStart();  // index 0
    device_->CreateShaderResourceView(shadowMap_.Get(), &ssrv, shadowSrvHandle);
    shadowState_ = D3D12_RESOURCE_STATE_DEPTH_WRITE;
  }

  // ----- Frame constant buffer ring (root CBV, 4 x 768 bytes)
  {
    const UINT64 cbBytes = static_cast<UINT64>(kFrameSlots) * kFrameCbFloats * sizeof(float);
    D3D12_RESOURCE_DESC cbd = bufferDesc(cbBytes);
    check(device_->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &cbd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                           IID_PPV_ARGS(frameCB_.GetAddressOf())),
          "SceneGpu create frame constant buffer");
    void* ptr = nullptr;
    D3D12_RANGE rr{0, 0};
    check(frameCB_->Map(0, &rr, &ptr), "SceneGpu map frame constant buffer");
    frameCbMapped_ = static_cast<float*>(ptr);
    frameSlot_ = 0;
  }

  // ----- GPU timestamp query ring (Sprint 21b): 12 timestamps x 4 slots, 256-byte aligned readback slots.
  timingEnabled_ = false;
  timestampFreq_ = 0;
  lastSlot_ = 0;
  if (SUCCEEDED(queue_->GetTimestampFrequency(&timestampFreq_)) && timestampFreq_ > 0) {
    D3D12_QUERY_HEAP_DESC qhd{};
    qhd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qhd.Count = kFrameSlots * kTimestampCount;
    qhd.NodeMask = 0;
    const D3D12_HEAP_PROPERTIES readbackHeap = heapProps(D3D12_HEAP_TYPE_READBACK);
    D3D12_RESOURCE_DESC rbd = bufferDesc(static_cast<UINT64>(kFrameSlots) * kTimestampSlotBytes);
    if (SUCCEEDED(device_->CreateQueryHeap(&qhd, IID_PPV_ARGS(timestampHeap_.GetAddressOf()))) &&
        SUCCEEDED(device_->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE, &rbd,
                                                   D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                   IID_PPV_ARGS(timestampReadback_.GetAddressOf())))) {
      D3D12_RANGE readRange{0, static_cast<SIZE_T>(kFrameSlots) * kTimestampSlotBytes};
      void* ptr = nullptr;
      if (SUCCEEDED(timestampReadback_->Map(0, &readRange, &ptr))) {
        timestampMapped_ = static_cast<UINT8*>(ptr);
        timingEnabled_ = true;
      }
    }
  }

  // ----- Default white texture at SRV 1
  nextSrvIndex_ = kTextureSrvStart;
  createWhiteTexture();

  // ----- Material-map fallbacks (Sprint 8): flat tangent-space normal map + neutral ORM (AO 1, roughness 1, metallic 0).
  // Bytes are BGRA; the shader only samples these when the corresponding material flag is set (always valid bindings).
  {
    bool created = false;
    std::vector<uint8_t> flatNormal = {255, 128, 128, 255};
    flatNormalSrv_ = uploadTextureFromBgra(flatNormal, 1, 1, &created);
    if (created) textures_.back().key = "<flat_normal>";
    created = false;
    std::vector<uint8_t> neutralOrm = {0, 255, 255, 255};
    defaultOrmSrv_ = uploadTextureFromBgra(neutralOrm, 1, 1, &created);
    if (created) textures_.back().key = "<neutral_orm>";
  }

  // ----- Root signature (v3):
  //   param0: root CBV b0 (Frame constants)
  //   param1..3: root constants b1 (16) / b2 (12: color + material + opacity) / b3 (4: emissive + flags)
  //   param4..7: descriptor tables t0 (base texture), t1 (shadow map), t3 (normal map), t4 (ORM map)
  //   static samplers s0 (linear wrap) / s1 (comparison, border white)
  {
    D3D12_DESCRIPTOR_RANGE ranges[4]{};
    const UINT tableRegs[4] = {0, 1, 3, 4};
    for (int i = 0; i < 4; ++i) {
      ranges[i].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
      ranges[i].NumDescriptors = 1;
      ranges[i].BaseShaderRegister = tableRegs[i];
      ranges[i].RegisterSpace = 0;
      ranges[i].OffsetInDescriptorsFromTableStart = 0;
    }

    D3D12_ROOT_PARAMETER params[8]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].Descriptor.ShaderRegister = 0;
    params[0].Descriptor.RegisterSpace = 0;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    const UINT counts[3] = {16, 12, 4};
    for (int i = 0; i < 3; ++i) {
      params[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
      params[1 + i].Constants.ShaderRegister = static_cast<UINT>(1 + i);
      params[1 + i].Constants.RegisterSpace = 0;
      params[1 + i].Constants.Num32BitValues = counts[i];
      params[1 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }
    for (int i = 0; i < 4; ++i) {
      params[4 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
      params[4 + i].DescriptorTable.NumDescriptorRanges = 1;
      params[4 + i].DescriptorTable.pDescriptorRanges = &ranges[i];
      params[4 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }

    D3D12_STATIC_SAMPLER_DESC samplers[2]{};
    samplers[0].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samplers[0].AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    samplers[0].AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    samplers[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    samplers[0].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    samplers[0].MaxLOD = D3D12_FLOAT32_MAX;
    samplers[0].ShaderRegister = 0;
    samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    samplers[1].Filter = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
    samplers[1].AddressU = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
    samplers[1].AddressV = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
    samplers[1].AddressW = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
    samplers[1].ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    samplers[1].BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE;
    samplers[1].MaxLOD = D3D12_FLOAT32_MAX;
    samplers[1].ShaderRegister = 1;
    samplers[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rsd{};
    rsd.NumParameters = 8;
    rsd.pParameters = params;
    rsd.NumStaticSamplers = 2;
    rsd.pStaticSamplers = samplers;
    rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ComPtr<ID3DBlob> sigBlob, errBlob;
    HRESULT hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, sigBlob.GetAddressOf(), errBlob.GetAddressOf());
    if (FAILED(hr)) {
      std::string msg = "D3D12SerializeRootSignature failed (" + hrText(hr) + ")";
      if (errBlob) msg.append((const char*)errBlob->GetBufferPointer(), errBlob->GetBufferSize());
      throw std::runtime_error(msg);
    }
    check(device_->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(rootSig_.GetAddressOf())),
          "SceneGpu CreateRootSignature");
  }

  // ----- Post-process root signature (Sprint 9):
  //   param0: root constants b5 (8 dwords: texelX, texelY, bloomStrength, bloomThreshold, fxaaEnabled, 0, 0, 0)
  //   param1: descriptor table t5 (sceneColor_ SRV)
  //   static sampler s5 (linear clamp)
  {
    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = 1;
    range.BaseShaderRegister = 5;
    range.RegisterSpace = 0;
    range.OffsetInDescriptorsFromTableStart = 0;

    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.ShaderRegister = 5;
    params[0].Constants.RegisterSpace = 0;
    params[0].Constants.Num32BitValues = 8;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable.NumDescriptorRanges = 1;
    params[1].DescriptorTable.pDescriptorRanges = &range;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderRegister = 5;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rsd{};
    rsd.NumParameters = 2;
    rsd.pParameters = params;
    rsd.NumStaticSamplers = 1;
    rsd.pStaticSamplers = &sampler;
    rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
    ComPtr<ID3DBlob> sigBlob, errBlob;
    HRESULT hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, sigBlob.GetAddressOf(), errBlob.GetAddressOf());
    if (FAILED(hr)) {
      std::string msg = "D3D12SerializeRootSignature (post) failed (" + hrText(hr) + ")";
      if (errBlob) msg.append((const char*)errBlob->GetBufferPointer(), errBlob->GetBufferSize());
      throw std::runtime_error(msg);
    }
    check(device_->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(postRootSig_.GetAddressOf())),
          "SceneGpu CreateRootSignature (post)");
  }

  // ----- Shaders + pipeline states (main mesh, sky, shadow depth-only, post FX)
  {
    std::ifstream f(pathFromUtf8(shaderPath), std::ios::binary);
    if (!f) throw std::runtime_error("cannot open shader file: " + shaderPath + " (expected shaders/basic.hlsl next to the exe)");
    std::ostringstream ss;
    ss << f.rdbuf();
    const std::string src = ss.str();

    ComPtr<ID3DBlob> vs = compileShader(src, shaderPath, "VSMain", "vs_5_0");
    ComPtr<ID3DBlob> ps = compileShader(src, shaderPath, "PSMain", "ps_5_0");
    ComPtr<ID3DBlob> skyVs = compileShader(src, shaderPath, "SkyVSMain", "vs_5_0");
    ComPtr<ID3DBlob> skyPs = compileShader(src, shaderPath, "SkyPSMain", "ps_5_0");
    ComPtr<ID3DBlob> shadowVs = compileShader(src, shaderPath, "ShadowVSMain", "vs_5_0");

    const D3D12_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    };
    const D3D12_INPUT_ELEMENT_DESC shadowLayout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    };

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = rootSig_.Get();
    pd.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    pd.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    pd.BlendState.AlphaToCoverageEnable = FALSE;
    pd.BlendState.IndependentBlendEnable = FALSE;
    pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pd.SampleMask = UINT_MAX;
    pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pd.RasterizerState.FrontCounterClockwise = FALSE;
    pd.RasterizerState.DepthClipEnable = TRUE;
    pd.DepthStencilState.DepthEnable = TRUE;
    pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    pd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    pd.InputLayout = {layout, static_cast<UINT>(std::size(layout))};
    pd.IBStripCutValue = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pd.NumRenderTargets = 1;
    pd.RTVFormats[0] = kColorFormat;
    pd.DSVFormat = kDepthFormat;
    pd.SampleDesc.Count = msaaSamples_;
    check(device_->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(pso_.GetAddressOf())), "SceneGpu CreateGraphicsPipelineState");

    D3D12_GRAPHICS_PIPELINE_STATE_DESC sd = pd;
    sd.VS = {skyVs->GetBufferPointer(), skyVs->GetBufferSize()};
    sd.PS = {skyPs->GetBufferPointer(), skyPs->GetBufferSize()};
    sd.InputLayout = {nullptr, 0};
    sd.DepthStencilState.DepthEnable = FALSE;
    sd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    sd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    check(device_->CreateGraphicsPipelineState(&sd, IID_PPV_ARGS(skyPso_.GetAddressOf())), "SceneGpu CreateGraphicsPipelineState (sky)");

    D3D12_GRAPHICS_PIPELINE_STATE_DESC shd{};
    shd.pRootSignature = rootSig_.Get();
    shd.VS = {shadowVs->GetBufferPointer(), shadowVs->GetBufferSize()};
    shd.PS = {};
    shd.BlendState.RenderTarget[0].RenderTargetWriteMask = 0;
    shd.SampleMask = UINT_MAX;
    shd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    shd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    shd.RasterizerState.DepthClipEnable = TRUE;
    shd.RasterizerState.DepthBias = 0;
    shd.RasterizerState.SlopeScaledDepthBias = 0.0f;
    shd.DepthStencilState.DepthEnable = TRUE;
    shd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    shd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    shd.InputLayout = {shadowLayout, static_cast<UINT>(std::size(shadowLayout))};
    shd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    shd.NumRenderTargets = 0;
    shd.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    shd.SampleDesc.Count = 1;
    check(device_->CreateGraphicsPipelineState(&shd, IID_PPV_ARGS(shadowPso_.GetAddressOf())), "SceneGpu CreateGraphicsPipelineState (shadow)");

    // Post FX (Sprint 9): full-screen triangle, no depth, FXAA + lightweight bloom.
    ComPtr<ID3DBlob> postVs = compileShader(src, shaderPath, "PostVSMain", "vs_5_0");
    ComPtr<ID3DBlob> postPs = compileShader(src, shaderPath, "PostPSMain", "ps_5_0");
    D3D12_GRAPHICS_PIPELINE_STATE_DESC ppd{};
    ppd.pRootSignature = postRootSig_.Get();
    ppd.VS = {postVs->GetBufferPointer(), postVs->GetBufferSize()};
    ppd.PS = {postPs->GetBufferPointer(), postPs->GetBufferSize()};
    ppd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    ppd.SampleMask = UINT_MAX;
    ppd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    ppd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    ppd.RasterizerState.DepthClipEnable = TRUE;
    ppd.DepthStencilState.DepthEnable = FALSE;
    ppd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    ppd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    ppd.InputLayout = {nullptr, 0};
    ppd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    ppd.NumRenderTargets = 1;
    ppd.RTVFormats[0] = kColorFormat;
    ppd.SampleDesc.Count = 1;
    check(device_->CreateGraphicsPipelineState(&ppd, IID_PPV_ARGS(postPso_.GetAddressOf())), "SceneGpu CreateGraphicsPipelineState (post)");

    // Additive billboard particles (Sprint 16): main root signature + additive blend, depth test on, depth write off.
    ComPtr<ID3DBlob> particleVs = compileShader(src, shaderPath, "ParticleVSMain", "vs_5_0");
    ComPtr<ID3DBlob> particlePs = compileShader(src, shaderPath, "ParticlePSMain", "ps_5_0");
    D3D12_GRAPHICS_PIPELINE_STATE_DESC partd = pd;
    partd.VS = {particleVs->GetBufferPointer(), particleVs->GetBufferSize()};
    partd.PS = {particlePs->GetBufferPointer(), particlePs->GetBufferSize()};
    partd.BlendState.AlphaToCoverageEnable = FALSE;
    partd.BlendState.IndependentBlendEnable = FALSE;
    partd.BlendState.RenderTarget[0].BlendEnable = TRUE;
    partd.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_ONE;
    partd.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_ONE;
    partd.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
    partd.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
    partd.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ONE;
    partd.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
    partd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    partd.DepthStencilState.DepthEnable = TRUE;
    partd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    partd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    partd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    check(device_->CreateGraphicsPipelineState(&partd, IID_PPV_ARGS(particlePso_.GetAddressOf())),
          "SceneGpu CreateGraphicsPipelineState (particles)");

    // Alpha-blended transparent meshes (Sprint 17): main VS/PS, standard SRC_ALPHA/INV_SRC_ALPHA blend,
    // depth test on, depth write off (drawn back-to-front after opaque geometry).
    D3D12_GRAPHICS_PIPELINE_STATE_DESC trd = pd;
    trd.BlendState.AlphaToCoverageEnable = FALSE;
    trd.BlendState.IndependentBlendEnable = FALSE;
    trd.BlendState.RenderTarget[0].BlendEnable = TRUE;
    trd.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_SRC_ALPHA;
    trd.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    trd.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
    trd.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
    trd.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    trd.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
    trd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    trd.DepthStencilState.DepthEnable = TRUE;
    trd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    trd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    check(device_->CreateGraphicsPipelineState(&trd, IID_PPV_ARGS(transparentPso_.GetAddressOf())),
          "SceneGpu CreateGraphicsPipelineState (transparent)");
  }

  createMeshes();

  // HUD / 2D UI pass (own pipeline + CPU glyph atlas) sharing the same offscreen target.
  hudGpu_ = std::make_unique<HudGpu>();
  hudGpu_->init(device_.Get(), queue_.Get(), shaderPath);
  fontAtlas_ = std::make_unique<FontAtlas>();
  fontAtlas_->init();

  // Publish the viewport SRV only after every fallible step succeeded, so a failed reload leaves the old view intact.
  if (srvCpu) {
    D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sd.Texture2D.MipLevels = 1;
    device_->CreateShaderResourceView(offscreen_.Get(), &sd, *srvCpu);
  }

  state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  initialized_ = true;
}

void SceneGpu::record(ID3D12GraphicsCommandList* cmd, const CameraState& cam, const RenderCfg& rc,
                      const std::vector<DrawItem>& items, const HudFrameInput* hud) {
  if (!initialized_) throw std::runtime_error("SceneGpu not initialized");

  const UINT slot = frameSlot_ % kFrameSlots;
  lastSlot_ = slot;
  frameFileCheckMs_ = 0.0;
  UINT frameDrawCalls = 0;
  UINT frameTriangles = 0;
  auto markTimestamp = [&](UINT index) {
    if (timingEnabled_ && timestampHeap_)
      cmd->EndQuery(timestampHeap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * kTimestampCount + index);
  };
  auto countDraw = [&](UINT triCount) {
    ++frameDrawCalls;
    frameTriangles += triCount;
  };
  markTimestamp(0);

  // ------------------------------------------------------------ Camera + sun matrices
  const XMMATRIX view = XMMatrixLookAtRH(XMVectorSet(cam.eye.x, cam.eye.y, cam.eye.z, 1.0f),
                                          XMVectorSet(cam.target.x, cam.target.y, cam.target.z, 1.0f),
                                          XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
  const float aspect = static_cast<float>(width_) / static_cast<float>(height_);
  const XMMATRIX proj = XMMatrixPerspectiveFovRH(XMConvertToRadians(cam.fovDeg), aspect, 0.1f, 250.0f);
  const XMMATRIX vpM = view * proj;

  const float sunLen = std::sqrt(rc.sunDir.x * rc.sunDir.x + rc.sunDir.y * rc.sunDir.y + rc.sunDir.z * rc.sunDir.z);
  const float sl = sunLen > 1e-6f ? sunLen : 1.0f;
  const XMVECTOR sunDir = XMVectorSet(rc.sunDir.x / sl, rc.sunDir.y / sl, rc.sunDir.z / sl, 0.0f);
  const XMVECTOR shadowCenter = XMVectorSet(0.0f, 1.5f, 0.0f, 1.0f);
  const XMVECTOR up = std::fabs(rc.sunDir.y / sl) > 0.98f ? XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f) : XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
  const XMVECTOR lightEye = XMVectorMultiplyAdd(sunDir, XMVectorReplicate(60.0f), shadowCenter);
  const XMMATRIX lightView = XMMatrixLookAtRH(lightEye, shadowCenter, up);
  const XMMATRIX lightProj = XMMatrixOrthographicRH(kShadowExtent * 2.0f, kShadowExtent * 2.0f, 1.0f, kShadowDepthRange);
  const XMMATRIX lightVP = lightView * lightProj;

  // ------------------------------------------------------------ Frame constants -> ring slot
  {
    frameSlot_++;
    FrameConstants fc{};
    XMStoreFloat4x4(&fc.viewProj, vpM);
    XMStoreFloat4x4(&fc.lightViewProj, lightVP);
    fc.camPos[0] = cam.eye.x;
    fc.camPos[1] = cam.eye.y;
    fc.camPos[2] = cam.eye.z;
    fc.camPos[3] = 1.0f;
    fc.sunDir[0] = rc.sunDir.x / sl;
    fc.sunDir[1] = rc.sunDir.y / sl;
    fc.sunDir[2] = rc.sunDir.z / sl;
    fc.sunDir[3] = rc.fogDensity;
    fc.ambient[0] = rc.ambient.x;
    fc.ambient[1] = rc.ambient.y;
    fc.ambient[2] = rc.ambient.z;
    fc.ambient[3] = 1.0f;
    fc.fogColor[0] = rc.fogColor.x;
    fc.fogColor[1] = rc.fogColor.y;
    fc.fogColor[2] = rc.fogColor.z;
    fc.fogColor[3] = 1.0f;
    fc.shadowParams[0] = 1.0f / static_cast<float>(kShadowSize);
    fc.shadowParams[1] = kShadowBias;
    fc.shadowParams[2] = 0.04f;
    fc.shadowParams[3] = 1.0f;
    const float degToRad = 3.14159265358979323846f / 180.0f;
    const int lightCount = std::min(static_cast<int>(rc.lights.size()), kMaxLights);
    for (int i = 0; i < lightCount; ++i) {
      const LightDef& l = rc.lights[static_cast<size_t>(i)];
      if (l.intensity <= 0.0f || l.range <= 0.0f) continue;
      fc.lightPos[i][0] = l.pos.x;
      fc.lightPos[i][1] = l.pos.y;
      fc.lightPos[i][2] = l.pos.z;
      fc.lightPos[i][3] = l.range;
      fc.lightColor[i][0] = l.color.x;
      fc.lightColor[i][1] = l.color.y;
      fc.lightColor[i][2] = l.color.z;
      fc.lightColor[i][3] = l.intensity;
      const bool spot = l.type == "spot";
      const float dl = std::sqrt(l.dir.x * l.dir.x + l.dir.y * l.dir.y + l.dir.z * l.dir.z);
      const float inv = dl > 1e-6f ? 1.0f / dl : 0.0f;
      fc.lightDir[i][0] = l.dir.x * inv;
      fc.lightDir[i][1] = l.dir.y * inv;
      fc.lightDir[i][2] = l.dir.z * inv;
      fc.lightDir[i][3] = spot ? 1.0f : 0.0f;
      fc.lightCone[i][0] = std::cos(l.outerConeDeg * degToRad);
      fc.lightCone[i][1] = std::cos(l.innerConeDeg * degToRad);
    }
    fc.grade[0] = std::clamp(rc.exposure, 0.1f, 4.0f);
    fc.grade[1] = std::clamp(rc.saturation, 0.0f, 2.0f);
    fc.grade[2] = std::clamp(rc.contrast, 0.5f, 2.0f);
    fc.grade[3] = 1.0f;
    // Camera right/up for billboard particles (horizontal right from forward x worldUp).
    {
      const XMVECTOR fwdRaw = XMVectorSet(cam.target.x - cam.eye.x, cam.target.y - cam.eye.y, cam.target.z - cam.eye.z, 0.0f);
      const float fl = XMVectorGetX(XMVector3Length(fwdRaw));
      const XMVECTOR fwd = fl > 1e-6f ? XMVectorScale(fwdRaw, 1.0f / fl) : XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f);
      XMVECTOR right = XMVector3Cross(fwd, XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
      const float rl = XMVectorGetX(XMVector3Length(right));
      right = rl > 1e-4f ? XMVectorScale(right, 1.0f / rl) : XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
      XMVECTOR upv = XMVector3Cross(right, fwd);
      XMStoreFloat4(reinterpret_cast<XMFLOAT4*>(fc.camRight), XMVectorSetW(right, 0.0f));
      XMStoreFloat4(reinterpret_cast<XMFLOAT4*>(fc.camUp), XMVectorSetW(upv, 0.0f));
    }
    fc.sunColor[0] = rc.sunColor.x;
    fc.sunColor[1] = rc.sunColor.y;
    fc.sunColor[2] = rc.sunColor.z;
    fc.sunColor[3] = std::clamp(rc.sunIntensity, 0.0f, 20.0f);
    std::memcpy(frameCbMapped_ + static_cast<size_t>(slot) * kFrameCbFloats, &fc, sizeof(FrameConstants));
  }
  const UINT usedSlot = (frameSlot_ - 1) % kFrameSlots;
  const D3D12_GPU_VIRTUAL_ADDRESS cbAddr =
      frameCB_->GetGPUVirtualAddress() + static_cast<UINT64>(usedSlot) * kFrameCbFloats * sizeof(float);

  auto entityMatrix = [](const DrawItem& it) {
    return XMMatrixScaling(it.scale.x, it.scale.y, it.scale.z) * XMMatrixRotationY(it.yaw) *
           XMMatrixTranslation(it.pos.x, it.pos.y, it.pos.z);
  };

  // ------------------------------------------------------------ Shadow pass (depth only, 2048x2048)
  {
    if (shadowState_ != D3D12_RESOURCE_STATE_DEPTH_WRITE) {
      D3D12_RESOURCE_BARRIER b = makeTransition(shadowMap_.Get(), shadowState_, D3D12_RESOURCE_STATE_DEPTH_WRITE);
      cmd->ResourceBarrier(1, &b);
      shadowState_ = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE shadowDsv = dsvHeap_->GetCPUDescriptorHandleForHeapStart();
    shadowDsv.ptr += dsvInc_;
    cmd->OMSetRenderTargets(0, nullptr, FALSE, &shadowDsv);
    cmd->ClearDepthStencilView(shadowDsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    const D3D12_VIEWPORT svp{0.0f, 0.0f, static_cast<float>(kShadowSize), static_cast<float>(kShadowSize), 0.0f, 1.0f};
    const D3D12_RECT ssc{0, 0, static_cast<LONG>(kShadowSize), static_cast<LONG>(kShadowSize)};
    cmd->RSSetViewports(1, &svp);
    cmd->RSSetScissorRects(1, &ssc);
    cmd->SetGraphicsRootSignature(rootSig_.Get());
    cmd->SetGraphicsRootConstantBufferView(0, cbAddr);
    cmd->SetPipelineState(shadowPso_.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    for (const DrawItem& it : items) {
      if (it.grid || it.sprite || it.opacity < 0.999f) continue;  // floor/particles/transparent objects do not cast shadows
      if (it.modelId >= 0) {
        const int mi = ensureModelId(it.modelId);
        if (mi < 0) continue;
        const ModelEntry& me = *models_[mi];
        const XMMATRIX entM = entityMatrix(it);
        for (const ModelInstance& inst : me.instances) {
          if (inst.part < 0 || inst.part >= static_cast<int>(me.parts.size())) continue;
          const ModelPart& part = me.parts[inst.part];
          const XMMATRIX m = XMLoadFloat4x4(&inst.matrix) * entM;
          XMFLOAT4X4 mf;
          XMStoreFloat4x4(&mf, m);
          cmd->SetGraphicsRoot32BitConstants(1, 16, &mf.m[0][0], 0);
          cmd->IASetVertexBuffers(0, 1, &part.vbv);
          cmd->IASetIndexBuffer(&part.ibv);
          cmd->DrawIndexedInstanced(part.indexCount, 1, 0, 0, 0);
          countDraw(part.indexCount / 3);
        }
      } else {
        XMFLOAT4X4 mf;
        XMStoreFloat4x4(&mf, entityMatrix(it));
        cmd->SetGraphicsRoot32BitConstants(1, 16, &mf.m[0][0], 0);
        const MeshGPU& mesh = meshes_[static_cast<int>(it.mesh)];
        cmd->IASetVertexBuffers(0, 1, &mesh.vbv);
        cmd->DrawInstanced(mesh.count, 1, 0, 0);
        countDraw(mesh.count / 3);
      }
    }
    D3D12_RESOURCE_BARRIER b = makeTransition(shadowMap_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                              D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    cmd->ResourceBarrier(1, &b);
    shadowState_ = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  }
  markTimestamp(1);
  markTimestamp(2);

  // ------------------------------------------------------------ Main color pass (3D scene -> MSAA target or sceneColor_)
  if (msaaSamples_ > 1) {
    if (msaaState_ != D3D12_RESOURCE_STATE_RENDER_TARGET) {
      D3D12_RESOURCE_BARRIER b = makeTransition(sceneColorMsaa_.Get(), msaaState_, D3D12_RESOURCE_STATE_RENDER_TARGET);
      cmd->ResourceBarrier(1, &b);
      msaaState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
    }
  } else if (sceneState_ != D3D12_RESOURCE_STATE_RENDER_TARGET) {
    D3D12_RESOURCE_BARRIER b = makeTransition(sceneColor_.Get(), sceneState_, D3D12_RESOURCE_STATE_RENDER_TARGET);
    cmd->ResourceBarrier(1, &b);
    sceneState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  }
  D3D12_CPU_DESCRIPTOR_HANDLE sceneRtv = rtvHeap_->GetCPUDescriptorHandleForHeapStart();
  sceneRtv.ptr += rtvInc_;  // RTV slot 1 = sceneColorMsaa_ (4x) or sceneColor_ (1x)
  const D3D12_CPU_DESCRIPTOR_HANDLE dsv0 = dsvHeap_->GetCPUDescriptorHandleForHeapStart();
  cmd->OMSetRenderTargets(1, &sceneRtv, FALSE, &dsv0);
  const float clear[4] = {rc.clearColor.x, rc.clearColor.y, rc.clearColor.z, 1.0f};
  cmd->ClearRenderTargetView(sceneRtv, clear, 0, nullptr);
  cmd->ClearDepthStencilView(dsv0, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
  const D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(width_), static_cast<float>(height_), 0.0f, 1.0f};
  const D3D12_RECT sc{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
  cmd->RSSetViewports(1, &vp);
  cmd->RSSetScissorRects(1, &sc);
  cmd->SetGraphicsRootSignature(rootSig_.Get());
  ID3D12DescriptorHeap* heaps[] = {srvHeap_.Get()};
  cmd->SetDescriptorHeaps(1, heaps);
  cmd->SetGraphicsRootConstantBufferView(0, cbAddr);
  cmd->SetGraphicsRootDescriptorTable(5, srvGpu(0));  // shadow map SRV (heap index 0)
  cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

  // Sky pass first (depth disabled). Inverse view-projection rides in the model-matrix root slot (b1).
  {
    const XMMATRIX invVp = XMMatrixInverse(nullptr, vpM);
    XMFLOAT4X4 invF;
    XMStoreFloat4x4(&invF, invVp);
    cmd->SetPipelineState(skyPso_.Get());
    cmd->SetGraphicsRoot32BitConstants(1, 16, &invF.m[0][0], 0);
    cmd->DrawInstanced(3, 1, 0, 0);
    countDraw(1);
  }

  cmd->SetPipelineState(pso_.Get());
  for (const DrawItem& it : items) {
    if (it.sprite) continue;  // additive billboards are drawn in the particle pass below
    if (it.modelId < 0 && it.opacity < 0.999f) continue;  // alpha-blended transparent meshes use the transparent pass
    if (it.modelId >= 0) {
      const int mi = ensureModelId(it.modelId);
      if (mi >= 0) {
        const ModelEntry& me = *models_[mi];
        const XMMATRIX entM = entityMatrix(it);
        for (const ModelInstance& inst : me.instances) {
          if (inst.part < 0 || inst.part >= static_cast<int>(me.parts.size())) continue;
          const ModelPart& part = me.parts[inst.part];
          const XMMATRIX m = XMLoadFloat4x4(&inst.matrix) * entM;
          XMFLOAT4X4 mf;
          XMStoreFloat4x4(&mf, m);
          cmd->SetGraphicsRoot32BitConstants(1, 16, &mf.m[0][0], 0);
          // gColor.a carries the normal-map green-channel flip flag for glTF (OpenGL +Y normal maps).
          const float col[12] = {part.baseColor[0] * it.color.x, part.baseColor[1] * it.color.y,
                                 part.baseColor[2] * it.color.z, part.hasNormal ? 1.0f : 0.0f,
                                 part.metallic, part.roughness, part.hasNormal ? 1.0f : 0.0f,
                                 part.hasOrm ? (part.ormHasAo ? kOrmWithAo : kOrmNoAo) : 0.0f,
                                 1.0f, 0.0f, 0.0f, 0.0f};  // gExtra.x = opacity (opaque)
          cmd->SetGraphicsRoot32BitConstants(2, 12, col, 0);
          const float em[4] = {it.emissive.x, it.emissive.y, it.emissive.z, 0.0f};
          cmd->SetGraphicsRoot32BitConstants(3, 4, em, 0);
          cmd->SetGraphicsRootDescriptorTable(4, srvGpu(part.texSrvIndex));
          cmd->SetGraphicsRootDescriptorTable(6, srvGpu(part.hasNormal ? part.normalSrvIndex : flatNormalSrv_));
          cmd->SetGraphicsRootDescriptorTable(7, srvGpu(part.hasOrm ? part.ormSrvIndex : defaultOrmSrv_));
          cmd->IASetVertexBuffers(0, 1, &part.vbv);
          cmd->IASetIndexBuffer(&part.ibv);
          cmd->DrawIndexedInstanced(part.indexCount, 1, 0, 0, 0);
          countDraw(part.indexCount / 3);
        }
        continue;
      }
      // Failed model -> fall through and draw a magenta cube so the error is visible in the viewport.
    }

    Vec3 color = it.color;
    if (it.modelId >= 0) color = Vec3(1.0f, 0.1f, 0.8f);
    XMFLOAT4X4 mf;
    XMStoreFloat4x4(&mf, entityMatrix(it));
    cmd->SetGraphicsRoot32BitConstants(1, 16, &mf.m[0][0], 0);
    bool normalOk = false;
    bool ormOk = false;
    const UINT texSrv = ensureTextureId(it.textureId);
    const UINT normalSrv = ensureTextureId(it.normalTextureId, flatNormalSrv_, &normalOk);
    const UINT ormSrv = ensureTextureId(it.ormTextureId, defaultOrmSrv_, &ormOk);
    const float col[12] = {color.x, color.y, color.z, 0.0f, it.metallic, it.roughness,
                           normalOk ? 1.0f : 0.0f, ormOk ? kOrmWithAo : 0.0f,
                           1.0f, 0.0f, 0.0f, 0.0f};
    cmd->SetGraphicsRoot32BitConstants(2, 12, col, 0);
    const float flags = it.grid ? 1.0f : 0.0f;
    const float em[4] = {it.emissive.x, it.emissive.y, it.emissive.z, flags};
    cmd->SetGraphicsRoot32BitConstants(3, 4, em, 0);
    cmd->SetGraphicsRootDescriptorTable(4, srvGpu(texSrv));
    cmd->SetGraphicsRootDescriptorTable(6, srvGpu(normalSrv));
    cmd->SetGraphicsRootDescriptorTable(7, srvGpu(ormSrv));
    const MeshKind kind = it.modelId < 0 ? it.mesh : MeshKind::Cube;
    const MeshGPU& mesh = meshes_[static_cast<int>(kind)];
    cmd->IASetVertexBuffers(0, 1, &mesh.vbv);
    cmd->DrawInstanced(mesh.count, 1, 0, 0);
    countDraw(mesh.count / 3);
  }
  markTimestamp(3);

  // ------------------------------------------------------------ Alpha-blended transparent pass (Sprint 17)
  // Procedural meshes with opacity < 1 are blended back-to-front over the opaque scene (depth test on, write off).
  {
    markTimestamp(4);
    struct TransItem {
      size_t index;
      float dist2;
    };
    std::vector<TransItem> trans;
    for (size_t i = 0; i < items.size(); ++i) {
      const DrawItem& it = items[i];
      if (it.sprite || it.modelId >= 0 || it.opacity >= 0.999f) continue;
      const float dx = it.pos.x - cam.eye.x;
      const float dy = it.pos.y - cam.eye.y;
      const float dz = it.pos.z - cam.eye.z;
      trans.push_back(TransItem{i, dx * dx + dy * dy + dz * dz});
    }
    if (!trans.empty()) {
      std::sort(trans.begin(), trans.end(), [](const TransItem& a, const TransItem& b) { return a.dist2 > b.dist2; });
      cmd->SetPipelineState(transparentPso_.Get());
      for (const TransItem& ti : trans) {
        const DrawItem& it = items[ti.index];
        XMFLOAT4X4 mf;
        XMStoreFloat4x4(&mf, entityMatrix(it));
        cmd->SetGraphicsRoot32BitConstants(1, 16, &mf.m[0][0], 0);
        bool normalOk = false;
        bool ormOk = false;
        const UINT texSrv = ensureTextureId(it.textureId);
        const UINT normalSrv = ensureTextureId(it.normalTextureId, flatNormalSrv_, &normalOk);
        const UINT ormSrv = ensureTextureId(it.ormTextureId, defaultOrmSrv_, &ormOk);
        const float col[12] = {it.color.x, it.color.y, it.color.z, 0.0f, it.metallic, it.roughness,
                               normalOk ? 1.0f : 0.0f, ormOk ? kOrmWithAo : 0.0f,
                               std::clamp(it.opacity, 0.0f, 1.0f), 0.0f, 0.0f, 0.0f};
        cmd->SetGraphicsRoot32BitConstants(2, 12, col, 0);
        const float flags = it.grid ? 1.0f : 0.0f;
        const float em[4] = {it.emissive.x, it.emissive.y, it.emissive.z, flags};
        cmd->SetGraphicsRoot32BitConstants(3, 4, em, 0);
        cmd->SetGraphicsRootDescriptorTable(4, srvGpu(texSrv));
        cmd->SetGraphicsRootDescriptorTable(6, srvGpu(normalSrv));
        cmd->SetGraphicsRootDescriptorTable(7, srvGpu(ormSrv));
        const MeshGPU& mesh = meshes_[static_cast<int>(it.mesh)];
        cmd->IASetVertexBuffers(0, 1, &mesh.vbv);
        cmd->DrawInstanced(mesh.count, 1, 0, 0);
        countDraw(mesh.count / 3);
      }
    }
    markTimestamp(5);
  }

  // ------------------------------------------------------------ Additive billboard particles (Sprint 16)
  {
    markTimestamp(6);
    bool anySprite = false;
    for (const DrawItem& it : items) {
      if (it.sprite) {
        anySprite = true;
        break;
      }
    }
    if (anySprite) {
      cmd->SetPipelineState(particlePso_.Get());  // same main root signature / srvHeap as the opaque pass
      for (const DrawItem& it : items) {
        if (!it.sprite) continue;
        XMFLOAT4X4 mf;
        XMStoreFloat4x4(&mf, entityMatrix(it));
        cmd->SetGraphicsRoot32BitConstants(1, 16, &mf.m[0][0], 0);
        const float col[12] = {it.color.x, it.color.y, it.color.z, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f};
        cmd->SetGraphicsRoot32BitConstants(2, 12, col, 0);
        const float em[4] = {it.emissive.x, it.emissive.y, it.emissive.z, 0.0f};
        cmd->SetGraphicsRoot32BitConstants(3, 4, em, 0);
        cmd->SetGraphicsRootDescriptorTable(4, srvGpu(kDefaultWhiteSrv));
        cmd->SetGraphicsRootDescriptorTable(6, srvGpu(flatNormalSrv_));
        cmd->SetGraphicsRootDescriptorTable(7, srvGpu(defaultOrmSrv_));
        const MeshGPU& mesh = meshes_[static_cast<int>(MeshKind::Plane)];
        cmd->IASetVertexBuffers(0, 1, &mesh.vbv);
        cmd->DrawInstanced(mesh.count, 1, 0, 0);
        countDraw(mesh.count / 3);
      }
    }
    markTimestamp(7);
  }

  // ------------------------------------------------------------ Resolve MSAA + Post pass (FXAA + lightweight bloom)
  // 3D target -> sceneColor_ (via ResolveSubresource when 4x MSAA is active) -> offscreen_ (HUD is blended on top after).
  markTimestamp(8);
  if (msaaSamples_ > 1) {
    D3D12_RESOURCE_BARRIER msb = makeTransition(sceneColorMsaa_.Get(), msaaState_, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
    cmd->ResourceBarrier(1, &msb);
    msaaState_ = D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
    D3D12_RESOURCE_BARRIER rdb = makeTransition(sceneColor_.Get(), sceneState_, D3D12_RESOURCE_STATE_RESOLVE_DEST);
    cmd->ResourceBarrier(1, &rdb);
    sceneState_ = D3D12_RESOURCE_STATE_RESOLVE_DEST;
    cmd->ResolveSubresource(sceneColor_.Get(), 0, sceneColorMsaa_.Get(), 0, kColorFormat);
    D3D12_RESOURCE_BARRIER rrb = makeTransition(sceneColor_.Get(), D3D12_RESOURCE_STATE_RESOLVE_DEST,
                                                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    cmd->ResourceBarrier(1, &rrb);
    sceneState_ = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  } else {
    D3D12_RESOURCE_BARRIER sb = makeTransition(sceneColor_.Get(), sceneState_, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    cmd->ResourceBarrier(1, &sb);
    sceneState_ = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  }
  if (state_ != D3D12_RESOURCE_STATE_RENDER_TARGET) {
    D3D12_RESOURCE_BARRIER b = makeTransition(offscreen_.Get(), state_, D3D12_RESOURCE_STATE_RENDER_TARGET);
    cmd->ResourceBarrier(1, &b);
    state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  }
  const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvHeap_->GetCPUDescriptorHandleForHeapStart();  // slot 0 = final offscreen_
  cmd->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
  cmd->RSSetViewports(1, &vp);
  cmd->RSSetScissorRects(1, &sc);
  cmd->SetGraphicsRootSignature(postRootSig_.Get());
  cmd->SetPipelineState(postPso_.Get());
  ID3D12DescriptorHeap* postHeaps[] = {postSrvHeap_.Get()};
  cmd->SetDescriptorHeaps(1, postHeaps);
  const float postConst[8] = {1.0f / static_cast<float>(width_), 1.0f / static_cast<float>(height_),
                              rc.bloom, rc.bloomThreshold, rc.fxaa ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f};
  cmd->SetGraphicsRoot32BitConstants(0, 8, postConst, 0);
  cmd->SetGraphicsRootDescriptorTable(1, postSrvHeap_->GetGPUDescriptorHandleForHeapStart());
  cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  cmd->DrawInstanced(3, 1, 0, 0);
  countDraw(1);
  markTimestamp(9);

  // ------------------------------------------------------------ HUD / 2D UI pass (alpha blended on top)
  markTimestamp(10);
  const bool hudHasWidgets = hud && ((hud->cfg && !hud->cfg->widgets.empty()) || (hud->debugLines && !hud->debugLines->empty()));
  if (hudHasWidgets && hudGpu_ && hudGpu_->initialized() && fontAtlas_) {
    UINT hudDraws = 0;
    UINT hudTris = 0;
    hudGpu_->draw(cmd, width_, height_, rtv, *hud, *fontAtlas_, &hudDraws, &hudTris);
    frameDrawCalls += hudDraws;
    frameTriangles += hudTris;
  }
  markTimestamp(11);
  slotDrawCalls_[slot] = frameDrawCalls;
  slotTriangles_[slot] = frameTriangles;
  if (timingEnabled_ && timestampHeap_ && timestampReadback_) {
    cmd->ResolveQueryData(timestampHeap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * kTimestampCount, kTimestampCount,
                          timestampReadback_.Get(), static_cast<UINT64>(slot) * kTimestampSlotBytes);
  }

  D3D12_RESOURCE_BARRIER b = makeTransition(offscreen_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                                            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  cmd->ResourceBarrier(1, &b);
  state_ = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
}

bool SceneGpu::readSlotStats(UINT slot, FrameStats& out) const {
  out = FrameStats{};
  if (!timingEnabled_ || !timestampMapped_ || timestampFreq_ == 0 || slot >= kFrameSlots) return false;
  const UINT64* ts = reinterpret_cast<const UINT64*>(timestampMapped_ + static_cast<size_t>(slot) * kTimestampSlotBytes);
  auto ms = [&](UINT a, UINT b) -> float {
    const UINT64 ta = ts[a];
    const UINT64 tb = ts[b];
    if (tb <= ta) return 0.0f;
    return static_cast<float>(static_cast<double>(tb - ta) * 1000.0 / static_cast<double>(timestampFreq_));
  };
  out.gpu.shadowMs = ms(0, 1);
  out.gpu.opaqueMs = ms(2, 3);
  out.gpu.transparentMs = ms(4, 5);
  out.gpu.particleMs = ms(6, 7);
  out.gpu.postMs = ms(8, 9);
  out.gpu.hudMs = ms(10, 11);
  out.gpu.totalMs = out.gpu.shadowMs + out.gpu.opaqueMs + out.gpu.transparentMs + out.gpu.particleMs +
                    out.gpu.postMs + out.gpu.hudMs;
  out.gpu.valid = true;
  out.drawCalls = slotDrawCalls_[slot];
  out.triangles = slotTriangles_[slot];
  return true;
}
