#include "renderer.h"

#include <d3dcompiler.h>
#include <DirectXMath.h>
#include <wincodec.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

#include "png.h"

using Microsoft::WRL::ComPtr;
using namespace DirectX;

namespace {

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

D3D12_RESOURCE_BARRIER makeTransition(ID3D12Resource* res, D3D12_RESOURCE_STATES before,
                                      D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER b{};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition.pResource = res;
  b.Transition.StateBefore = before;
  b.Transition.StateAfter = after;
  b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  return b;
}

ComPtr<ID3DBlob> compileShader(const std::string& src, const std::string& path, const char* entry,
                               const char* target) {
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

// ------------------------------------------------------------- Mesh builders
// Every vertex is 6 floats: position xyz + normal xyz. Meshes are non-indexed triangle lists.

void pushVertex(std::vector<float>& out, const float* p, const float* n) {
  out.insert(out.end(), {p[0], p[1], p[2], n[0], n[1], n[2]});
}

void pushTri(std::vector<float>& out, const float* a, const float* b, const float* c) {
  const float ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
  const float vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
  float nx = uy * vz - uz * vy;
  float ny = uz * vx - ux * vz;
  float nz = ux * vy - uy * vx;
  const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
  if (len > 1e-12f) { nx /= len; ny /= len; nz /= len; }
  const float n[3] = {nx, ny, nz};
  pushVertex(out, a, n);
  pushVertex(out, b, n);
  pushVertex(out, c, n);
}

std::vector<float> makeCube() {
  const float p[8][3] = {{-0.5f, -0.5f, -0.5f}, {0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, -0.5f}, {-0.5f, 0.5f, -0.5f},
                         {-0.5f, -0.5f, 0.5f},  {0.5f, -0.5f, 0.5f},  {0.5f, 0.5f, 0.5f},  {-0.5f, 0.5f, 0.5f}};
  const int f[6][4] = {{0, 3, 2, 1}, {4, 5, 6, 7}, {4, 7, 3, 0}, {1, 2, 6, 5}, {3, 7, 6, 2}, {4, 0, 1, 5}};
  std::vector<float> out;
  out.reserve(36 * 6);
  for (const auto& q : f) {
    pushTri(out, p[q[0]], p[q[1]], p[q[2]]);
    pushTri(out, p[q[0]], p[q[2]], p[q[3]]);
  }
  return out;
}

std::vector<float> makeDiamond() {
  const float top[3] = {0.0f, 1.0f, 0.0f};
  const float bottom[3] = {0.0f, -1.0f, 0.0f};
  const float ring[4][3] = {{1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}};
  std::vector<float> out;
  out.reserve(8 * 3 * 6);
  for (int i = 0; i < 4; ++i) {
    const float* a = ring[i];
    const float* b = ring[(i + 1) % 4];
    pushTri(out, top, a, b);
    pushTri(out, bottom, b, a);
  }
  return out;
}

std::vector<float> makePlane() {
  const float n[3] = {0.0f, 1.0f, 0.0f};
  const float a[3] = {-0.5f, 0.0f, -0.5f};
  const float b[3] = {0.5f, 0.0f, -0.5f};
  const float c[3] = {0.5f, 0.0f, 0.5f};
  const float d[3] = {-0.5f, 0.0f, 0.5f};
  std::vector<float> out;
  pushTri(out, a, b, c);
  pushTri(out, a, c, d);
  (void)n;
  return out;
}

std::vector<float> makeSphere(int stacks, int slices) {
  const float kPi = 3.14159265358979323846f;
  auto pt = [&](float theta, float phi) {
    const float st = std::sin(theta);
    return std::array<float, 3>{st * std::cos(phi), std::cos(theta), st * std::sin(phi)};
  };
  std::vector<float> out;
  out.reserve((size_t)stacks * (size_t)slices * 6 * 6);
  auto emit = [&](const std::array<float, 3>& p) {
    const float a[3] = {p[0], p[1], p[2]};
    pushVertex(out, a, a);
  };
  for (int i = 0; i < stacks; ++i) {
    const float t0 = kPi * (float)i / (float)stacks;
    const float t1 = kPi * (float)(i + 1) / (float)stacks;
    for (int j = 0; j < slices; ++j) {
      const float p0 = 2.0f * kPi * (float)j / (float)slices;
      const float p1 = 2.0f * kPi * (float)(j + 1) / (float)slices;
      const auto a = pt(t0, p0);
      const auto b = pt(t1, p0);
      const auto c = pt(t1, p1);
      const auto d = pt(t0, p1);
      if (i != 0) { emit(a); emit(c); emit(d); }
      if (i != stacks - 1) { emit(a); emit(b); emit(c); }
    }
  }
  return out;
}

}  // namespace

// --------------------------------------------------------------- Renderer

Renderer::~Renderer() {
  try {
    shutdown();
  } catch (...) {
  }
}

void Renderer::waitForFence(UINT64 value) {
  if (fence_->GetCompletedValue() < value) {
    check(fence_->SetEventOnCompletion(value, fenceEvent_), "fence SetEventOnCompletion");
    const DWORD r = WaitForSingleObject(fenceEvent_, 15000);
    if (r != WAIT_OBJECT_0) throw std::runtime_error("GPU wait timed out (device removed or hung?)");
  }
}

void Renderer::createMesh(int slot, const std::vector<float>& verts) {
  const UINT64 bytes = verts.size() * sizeof(float);
  if (bytes == 0) throw std::runtime_error("mesh has no vertices");
  MeshGPU& m = meshes_[slot];
  D3D12_RESOURCE_DESC bd = bufferDesc(bytes);
  const D3D12_HEAP_PROPERTIES uploadHeap = heapProps(D3D12_HEAP_TYPE_UPLOAD);
  check(device_->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bd,
                                         D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(m.buf.GetAddressOf())),
        "create mesh vertex buffer");
  void* ptr = nullptr;
  D3D12_RANGE readRange{0, 0};
  check(m.buf->Map(0, &readRange, &ptr), "map mesh vertex buffer");
  std::memcpy(ptr, verts.data(), (size_t)bytes);
  m.buf->Unmap(0, nullptr);
  m.vbv.BufferLocation = m.buf->GetGPUVirtualAddress();
  m.vbv.SizeInBytes = (UINT)bytes;
  m.vbv.StrideInBytes = 6 * sizeof(float);
  m.count = (UINT)(verts.size() / 6);
}

void Renderer::createMeshes() {
  createMesh((int)MeshKind::Sphere, makeSphere(14, 24));
  createMesh((int)MeshKind::Cube, makeCube());
  createMesh((int)MeshKind::Plane, makePlane());
  createMesh((int)MeshKind::Diamond, makeDiamond());
}

void Renderer::init(HWND hwnd, int width, int height, const std::string& shaderPath) {
  shutdown();
  width_ = width;
  height_ = height;

  // --- Factory + device + queue
  check(CreateDXGIFactory1(IID_PPV_ARGS(factory_.GetAddressOf())), "CreateDXGIFactory1");
  check(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(device_.GetAddressOf())), "D3D12CreateDevice");

  D3D12_COMMAND_QUEUE_DESC qd{};
  qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
  qd.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
  qd.NodeMask = 0;
  check(device_->CreateCommandQueue(&qd, IID_PPV_ARGS(queue_.GetAddressOf())), "CreateCommandQueue");

  // --- Swapchain (flip model, no MSAA)
  DXGI_SWAP_CHAIN_DESC1 scd{};
  scd.Width = (UINT)width_;
  scd.Height = (UINT)height_;
  scd.Format = kColorFormat;
  scd.Stereo = FALSE;
  scd.SampleDesc.Count = 1;
  scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  scd.BufferCount = kFrames;
  scd.Scaling = DXGI_SCALING_STRETCH;
  scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  scd.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
  scd.Flags = 0;
  ComPtr<IDXGISwapChain1> sc1;
  check(factory_->CreateSwapChainForHwnd(queue_.Get(), hwnd, &scd, nullptr, nullptr, sc1.GetAddressOf()),
        "CreateSwapChainForHwnd");
  check(sc1.As(&swap_), "QueryInterface IDXGISwapChain3");
  check(factory_->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER), "MakeWindowAssociation");

  // --- Descriptor heaps (1 RTV for the offscreen target, 1 DSV)
  D3D12_DESCRIPTOR_HEAP_DESC rtvHd{};
  rtvHd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
  rtvHd.NumDescriptors = 1;
  check(device_->CreateDescriptorHeap(&rtvHd, IID_PPV_ARGS(rtvHeap_.GetAddressOf())), "Create RTV heap");
  D3D12_DESCRIPTOR_HEAP_DESC dsvHd{};
  dsvHd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
  dsvHd.NumDescriptors = 1;
  check(device_->CreateDescriptorHeap(&dsvHd, IID_PPV_ARGS(dsvHeap_.GetAddressOf())), "Create DSV heap");

  // --- Offscreen color target, depth target, readback buffer
  {
    const D3D12_HEAP_PROPERTIES defaultHeap = heapProps(D3D12_HEAP_TYPE_DEFAULT);
    D3D12_RESOURCE_DESC od = tex2dDesc((UINT64)width_, (UINT64)height_, kColorFormat, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &od,
                                           D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                           IID_PPV_ARGS(offscreen_.GetAddressOf())),
          "create offscreen color target");
    offscreenState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
    device_->CreateRenderTargetView(offscreen_.Get(), nullptr, rtvHeap_->GetCPUDescriptorHandleForHeapStart());

    D3D12_RESOURCE_DESC dd = tex2dDesc((UINT64)width_, (UINT64)height_, DXGI_FORMAT_D24_UNORM_S8_UINT,
                                       D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &dd,
                                           D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr,
                                           IID_PPV_ARGS(depth_.GetAddressOf())),
          "create depth target");
    device_->CreateDepthStencilView(depth_.Get(), nullptr, dsvHeap_->GetCPUDescriptorHandleForHeapStart());

    rowPitch_ = (width_ * 4 + 255) & ~255;
    D3D12_RESOURCE_DESC rd = bufferDesc((UINT64)rowPitch_ * (UINT64)height_);
    const D3D12_HEAP_PROPERTIES readbackHeap = heapProps(D3D12_HEAP_TYPE_READBACK);
    check(device_->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE, &rd,
                                           D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                           IID_PPV_ARGS(readback_.GetAddressOf())),
          "create readback buffer");
  }

  // --- Backbuffers
  for (int i = 0; i < kFrames; ++i) {
    check(swap_->GetBuffer((UINT)i, IID_PPV_ARGS(backbuffers_[i].GetAddressOf())), "swapchain GetBuffer");
    bbState_[i] = D3D12_RESOURCE_STATE_COMMON;
    frameFence_[i] = 0;
  }

  // --- Command allocators + list, fence
  for (int i = 0; i < kFrames; ++i) {
    check(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(allocators_[i].GetAddressOf())),
          "CreateCommandAllocator");
  }
  check(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators_[0].Get(), nullptr,
                                   IID_PPV_ARGS(cmd_.GetAddressOf())),
        "CreateCommandList");
  check(cmd_->Close(), "initial cmd Close");
  check(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence_.GetAddressOf())), "CreateFence");
  fenceEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!fenceEvent_) throw std::runtime_error("CreateEventW failed");

  // --- Root signature: 4 root-constant blocks (b0..b3) = 32 + 16 + 4 + 4 DWORDs = 56 (<= 64 limit)
  {
    D3D12_ROOT_PARAMETER params[4]{};
    const UINT counts[4] = {32, 16, 4, 4};
    for (int i = 0; i < 4; ++i) {
      params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
      params[i].Constants.ShaderRegister = (UINT)i;
      params[i].Constants.RegisterSpace = 0;
      params[i].Constants.Num32BitValues = counts[i];
      params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }
    D3D12_ROOT_SIGNATURE_DESC rsd{};
    rsd.NumParameters = 4;
    rsd.pParameters = params;
    rsd.NumStaticSamplers = 0;
    rsd.pStaticSamplers = nullptr;
    rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ComPtr<ID3DBlob> sigBlob, errBlob;
    HRESULT hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, sigBlob.GetAddressOf(),
                                             errBlob.GetAddressOf());
    if (FAILED(hr)) {
      std::string msg = "D3D12SerializeRootSignature failed (" + hrText(hr) + ")";
      if (errBlob) msg.append((const char*)errBlob->GetBufferPointer(), errBlob->GetBufferSize());
      throw std::runtime_error(msg);
    }
    check(device_->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(),
                                       IID_PPV_ARGS(rootSig_.GetAddressOf())),
          "CreateRootSignature");
  }

  // --- Shaders (compiled at startup from shaders/basic.hlsl, so shader edits need no rebuild)
  {
    std::ifstream f(std::filesystem::path(shaderPath), std::ios::binary);
    if (!f) throw std::runtime_error("cannot open shader file: " + shaderPath +
                                     " (expected shaders/basic.hlsl next to the exe)");
    std::ostringstream ss;
    ss << f.rdbuf();
    const std::string src = ss.str();
    ComPtr<ID3DBlob> vs = compileShader(src, shaderPath, "VSMain", "vs_5_0");
    ComPtr<ID3DBlob> ps = compileShader(src, shaderPath, "PSMain", "ps_5_0");

    const D3D12_INPUT_ELEMENT_DESC layout[] = {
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
    pd.RasterizerState.MultisampleEnable = FALSE;
    pd.RasterizerState.AntialiasedLineEnable = FALSE;
    pd.DepthStencilState.DepthEnable = TRUE;
    pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    pd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    pd.DepthStencilState.StencilEnable = FALSE;
    pd.InputLayout = {layout, _countof(layout)};
    pd.IBStripCutValue = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pd.NumRenderTargets = 1;
    pd.RTVFormats[0] = kColorFormat;
    pd.DSVFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
    pd.SampleDesc.Count = 1;
    pd.NodeMask = 0;
    check(device_->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(pso_.GetAddressOf())), "CreateGraphicsPipelineState");
  }

  createMeshes();
  initialized_ = true;
}

void Renderer::shutdown() {
  if (!initialized_ && !device_) return;
  try {
    if (queue_ && fence_) {
      const UINT64 last = ++fenceValue_;
      if (SUCCEEDED(queue_->Signal(fence_.Get(), last))) waitForFence(last);
    }
  } catch (...) {
  }
  initialized_ = false;
  for (MeshGPU& m : meshes_) { m.buf.Reset(); m.count = 0; }
  pso_.Reset();
  rootSig_.Reset();
  cmd_.Reset();
  for (int i = 0; i < kFrames; ++i) {
    allocators_[i].Reset();
    backbuffers_[i].Reset();
  }
  readback_.Reset();
  depth_.Reset();
  offscreen_.Reset();
  dsvHeap_.Reset();
  rtvHeap_.Reset();
  if (fenceEvent_) { CloseHandle(fenceEvent_); fenceEvent_ = nullptr; }
  fence_.Reset();
  swap_.Reset();
  queue_.Reset();
  device_.Reset();
  factory_.Reset();
  fenceValue_ = 0;
}

void Renderer::render(const CameraState& cam, const RenderCfg& rc, const std::vector<DrawItem>& items,
                      const wchar_t* shotPath) {
  if (!initialized_) throw std::runtime_error("renderer not initialized");

  const int idx = (int)swap_->GetCurrentBackBufferIndex();
  waitForFence(frameFence_[idx]);
  check(allocators_[idx]->Reset(), "command allocator Reset");
  check(cmd_->Reset(allocators_[idx].Get(), pso_.Get()), "command list Reset");

  // Offscreen target -> RENDER_TARGET
  if (offscreenState_ != D3D12_RESOURCE_STATE_RENDER_TARGET) {
    D3D12_RESOURCE_BARRIER b = makeTransition(offscreen_.Get(), offscreenState_, D3D12_RESOURCE_STATE_RENDER_TARGET);
    cmd_->ResourceBarrier(1, &b);
    offscreenState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  }

  const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvHeap_->GetCPUDescriptorHandleForHeapStart();
  const D3D12_CPU_DESCRIPTOR_HANDLE dsv = dsvHeap_->GetCPUDescriptorHandleForHeapStart();
  cmd_->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
  const float clear[4] = {rc.clearColor.x, rc.clearColor.y, rc.clearColor.z, 1.0f};
  cmd_->ClearRenderTargetView(rtv, clear, 0, nullptr);
  cmd_->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

  D3D12_VIEWPORT vp{0.0f, 0.0f, (float)width_, (float)height_, 0.0f, 1.0f};
  D3D12_RECT sc{0, 0, width_, height_};
  cmd_->RSSetViewports(1, &vp);
  cmd_->RSSetScissorRects(1, &sc);
  cmd_->SetGraphicsRootSignature(rootSig_.Get());
  cmd_->SetPipelineState(pso_.Get());
  cmd_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

  // Frame constants (b0): viewProj (16), camPos (4), sunDir + fogDensity (4), ambient (4), fogColor (4)
  const XMMATRIX view = XMMatrixLookAtRH(XMVectorSet(cam.eye.x, cam.eye.y, cam.eye.z, 1.0f),
                                          XMVectorSet(cam.target.x, cam.target.y, cam.target.z, 1.0f),
                                          XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
  const float aspect = (float)width_ / (float)height_;
  const XMMATRIX proj = XMMatrixPerspectiveFovRH(XMConvertToRadians(cam.fovDeg), aspect, 0.1f, 250.0f);
  const XMMATRIX vpM = XMMatrixMultiply(view, proj);
  XMFLOAT4X4 vpF;
  XMStoreFloat4x4(&vpF, vpM);

  float fc[32] = {};
  std::memcpy(fc, &vpF.m[0][0], 16 * sizeof(float));
  fc[16] = cam.eye.x;
  fc[17] = cam.eye.y;
  fc[18] = cam.eye.z;
  fc[19] = 1.0f;
  const float sunLen = std::sqrt(rc.sunDir.x * rc.sunDir.x + rc.sunDir.y * rc.sunDir.y + rc.sunDir.z * rc.sunDir.z);
  const float sl = sunLen > 1e-6f ? sunLen : 1.0f;
  fc[20] = rc.sunDir.x / sl;
  fc[21] = rc.sunDir.y / sl;
  fc[22] = rc.sunDir.z / sl;
  fc[23] = rc.fogDensity;
  fc[24] = rc.ambient.x;
  fc[25] = rc.ambient.y;
  fc[26] = rc.ambient.z;
  fc[27] = 1.0f;
  fc[28] = rc.fogColor.x;
  fc[29] = rc.fogColor.y;
  fc[30] = rc.fogColor.z;
  fc[31] = 1.0f;
  cmd_->SetGraphicsRoot32BitConstants(0, 32, fc, 0);

  for (const DrawItem& it : items) {
    if ((int)it.mesh < 0 || (int)it.mesh >= 4) continue;
    const XMMATRIX model = XMMatrixScaling(it.scale.x, it.scale.y, it.scale.z) * XMMatrixRotationY(it.yaw) *
                           XMMatrixTranslation(it.pos.x, it.pos.y, it.pos.z);
    XMFLOAT4X4 mf;
    XMStoreFloat4x4(&mf, model);
    cmd_->SetGraphicsRoot32BitConstants(1, 16, &mf.m[0][0], 0);
    const float col[4] = {it.color.x, it.color.y, it.color.z, it.grid ? 1.0f : 0.0f};
    cmd_->SetGraphicsRoot32BitConstants(2, 4, col, 0);
    const float em[4] = {it.emissive.x, it.emissive.y, it.emissive.z, 0.0f};
    cmd_->SetGraphicsRoot32BitConstants(3, 4, em, 0);
    const MeshGPU& m = meshes_[(int)it.mesh];
    cmd_->IASetVertexBuffers(0, 1, &m.vbv);
    cmd_->DrawInstanced(m.count, 1, 0, 0);
  }

  // Offscreen -> COPY_SOURCE, blit to backbuffer, optional readback.
  {
    D3D12_RESOURCE_BARRIER b = makeTransition(offscreen_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                                              D3D12_RESOURCE_STATE_COPY_SOURCE);
    cmd_->ResourceBarrier(1, &b);
    offscreenState_ = D3D12_RESOURCE_STATE_COPY_SOURCE;
  }
  ID3D12Resource* bb = backbuffers_[idx].Get();
  {
    D3D12_RESOURCE_BARRIER b = makeTransition(bb, bbState_[idx], D3D12_RESOURCE_STATE_COPY_DEST);
    cmd_->ResourceBarrier(1, &b);
    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource = bb;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = offscreen_.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.SubresourceIndex = 0;
    cmd_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    D3D12_RESOURCE_BARRIER b2 = makeTransition(bb, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
    cmd_->ResourceBarrier(1, &b2);
    bbState_[idx] = D3D12_RESOURCE_STATE_PRESENT;
  }
  if (shotPath) {
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = offscreen_.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION rd{};
    rd.pResource = readback_.Get();
    rd.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    rd.PlacedFootprint.Offset = 0;
    rd.PlacedFootprint.Footprint.Format = kColorFormat;
    rd.PlacedFootprint.Footprint.Width = (UINT)width_;
    rd.PlacedFootprint.Footprint.Height = (UINT)height_;
    rd.PlacedFootprint.Footprint.Depth = 1;
    rd.PlacedFootprint.Footprint.RowPitch = (UINT)rowPitch_;
    cmd_->CopyTextureRegion(&rd, 0, 0, 0, &src, nullptr);
  }

  check(cmd_->Close(), "command list Close");
  ID3D12CommandList* lists[] = {cmd_.Get()};
  queue_->ExecuteCommandLists(1, lists);

  if (shotPath) {
    const UINT64 waitVal = ++fenceValue_;
    check(queue_->Signal(fence_.Get(), waitVal), "fence Signal (shot)");
    waitForFence(waitVal);
    void* ptr = nullptr;
    D3D12_RANGE range{0, (SIZE_T)rowPitch_ * (SIZE_T)height_};
    check(readback_->Map(0, &range, &ptr), "readback Map");
    std::string err;
    const bool ok = writePngBgra(shotPath, (const uint8_t*)ptr, width_, height_, rowPitch_, err);
    readback_->Unmap(0, &range);
    if (!ok) throw std::runtime_error("screenshot write failed: " + err);
  }

  const HRESULT hrp = swap_->Present(1, 0);
  if (FAILED(hrp)) throw std::runtime_error("Present failed (HRESULT " + hrText(hrp) + ")");
  const UINT64 sig = ++fenceValue_;
  check(queue_->Signal(fence_.Get(), sig), "fence Signal");
  frameFence_[idx] = sig;
}
