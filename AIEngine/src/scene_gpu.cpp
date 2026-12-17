#include "scene_gpu.h"

#include <d3dcompiler.h>
#include <DirectXMath.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>

using Microsoft::WRL::ComPtr;
using namespace DirectX;

namespace {

constexpr DXGI_FORMAT kColorFormat = DXGI_FORMAT_B8G8R8A8_UNORM;
constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;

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
  const float a[3] = {-0.5f, 0.0f, -0.5f};
  const float b[3] = {0.5f, 0.0f, -0.5f};
  const float c[3] = {0.5f, 0.0f, 0.5f};
  const float d[3] = {-0.5f, 0.0f, 0.5f};
  std::vector<float> out;
  pushTri(out, a, b, c);
  pushTri(out, a, c, d);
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

// ---------------------------------------------------------------- SceneGpu

SceneGpu::~SceneGpu() {
  try {
    shutdown();
  } catch (...) {
  }
}

void SceneGpu::shutdown() {
  initialized_ = false;
  for (MeshGPU& m : meshes_) {
    m.buf.Reset();
    m.count = 0;
  }
  pso_.Reset();
  skyPso_.Reset();
  rootSig_.Reset();
  depth_.Reset();
  offscreen_.Reset();
  dsvHeap_.Reset();
  rtvHeap_.Reset();
  device_.Reset();
}

void SceneGpu::createMesh(int slot, const std::vector<float>& verts) {
  const UINT64 bytes = verts.size() * sizeof(float);
  if (bytes == 0) throw std::runtime_error("mesh has no vertices");
  MeshGPU& m = meshes_[slot];
  D3D12_RESOURCE_DESC bd = bufferDesc(bytes);
  const D3D12_HEAP_PROPERTIES uploadHeap = heapProps(D3D12_HEAP_TYPE_UPLOAD);
  check(device_->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ,
                                         nullptr, IID_PPV_ARGS(m.buf.GetAddressOf())),
        "SceneGpu create mesh vertex buffer");
  void* ptr = nullptr;
  D3D12_RANGE readRange{0, 0};
  check(m.buf->Map(0, &readRange, &ptr), "SceneGpu map mesh vertex buffer");
  std::memcpy(ptr, verts.data(), (size_t)bytes);
  m.buf->Unmap(0, nullptr);
  m.vbv.BufferLocation = m.buf->GetGPUVirtualAddress();
  m.vbv.SizeInBytes = (UINT)bytes;
  m.vbv.StrideInBytes = 6 * sizeof(float);
  m.count = (UINT)(verts.size() / 6);
}

void SceneGpu::createMeshes() {
  createMesh((int)MeshKind::Sphere, makeSphere(14, 24));
  createMesh((int)MeshKind::Cube, makeCube());
  createMesh((int)MeshKind::Plane, makePlane());
  createMesh((int)MeshKind::Diamond, makeDiamond());
}

void SceneGpu::init(ID3D12Device* device, int width, int height, const std::string& shaderPath,
                    const D3D12_CPU_DESCRIPTOR_HANDLE* srvCpu) {
  shutdown();
  device_ = device;
  width_ = width;
  height_ = height;

  D3D12_DESCRIPTOR_HEAP_DESC rtvHd{};
  rtvHd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
  rtvHd.NumDescriptors = 1;
  check(device_->CreateDescriptorHeap(&rtvHd, IID_PPV_ARGS(rtvHeap_.GetAddressOf())), "SceneGpu create RTV heap");
  D3D12_DESCRIPTOR_HEAP_DESC dsvHd{};
  dsvHd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
  dsvHd.NumDescriptors = 1;
  check(device_->CreateDescriptorHeap(&dsvHd, IID_PPV_ARGS(dsvHeap_.GetAddressOf())), "SceneGpu create DSV heap");

  const D3D12_HEAP_PROPERTIES defaultHeap = heapProps(D3D12_HEAP_TYPE_DEFAULT);

  // Offscreen color target (+ optional SRV for sampling in the editor viewport).
  {
    D3D12_RESOURCE_DESC od = tex2dDesc((UINT64)width_, (UINT64)height_, kColorFormat, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &od, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                           nullptr, IID_PPV_ARGS(offscreen_.GetAddressOf())),
          "SceneGpu create color target");
    device_->CreateRenderTargetView(offscreen_.Get(), nullptr, rtvHeap_->GetCPUDescriptorHandleForHeapStart());
    if (srvCpu) {
      D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
      sd.Format = kColorFormat;
      sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
      sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      sd.Texture2D.MipLevels = 1;
      device_->CreateShaderResourceView(offscreen_.Get(), &sd, *srvCpu);
    }
  }

  // Depth target.
  {
    D3D12_RESOURCE_DESC dd = tex2dDesc((UINT64)width_, (UINT64)height_, kDepthFormat, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &dd, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                           nullptr, IID_PPV_ARGS(depth_.GetAddressOf())),
          "SceneGpu create depth target");
    device_->CreateDepthStencilView(depth_.Get(), nullptr, dsvHeap_->GetCPUDescriptorHandleForHeapStart());
  }

  // Root signature: 16 DWORDs (viewProj) + 4 (camPos) + 4 (sunDir + fogDensity) + 4 (ambient) + 4 (fogColor)
  // packed into two 16-DWORD blocks, plus (model | color+gridFlag | emissive) blocks (total 56 <= 64).
  // Layout kept compatible with previous phases: b0 has 32 DWORDs, b1 16, b2 4, b3 4.
  {
    D3D12_ROOT_PARAMETER params[4]{};
    // NOTE: parameter 0 (b0 frame constants) previously held all 32 DWORDs in one block. We keep the same
    // four root parameters but feed them from one contiguous constant array.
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
          "SceneGpu CreateRootSignature");
  }

  // Shaders (compiled at startup from shaders/basic.hlsl, so shader edits need no C++ rebuild).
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
    pd.InputLayout = {layout, static_cast<UINT>(std::size(layout))};
    pd.IBStripCutValue = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pd.NumRenderTargets = 1;
    pd.RTVFormats[0] = kColorFormat;
    pd.DSVFormat = kDepthFormat;
    pd.SampleDesc.Count = 1;
    pd.NodeMask = 0;
    check(device_->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(pso_.GetAddressOf())), "SceneGpu CreateGraphicsPipelineState");

    // Sky pass: fullscreen triangle generated from SV_VertexID, depth test/write disabled, no vertex input.
    ComPtr<ID3DBlob> skyVs = compileShader(src, shaderPath, "SkyVSMain", "vs_5_0");
    ComPtr<ID3DBlob> skyPs = compileShader(src, shaderPath, "SkyPSMain", "ps_5_0");
    D3D12_GRAPHICS_PIPELINE_STATE_DESC sd = pd;
    sd.VS = {skyVs->GetBufferPointer(), skyVs->GetBufferSize()};
    sd.PS = {skyPs->GetBufferPointer(), skyPs->GetBufferSize()};
    sd.InputLayout = {nullptr, 0};
    sd.DepthStencilState.DepthEnable = FALSE;
    sd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    sd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    check(device_->CreateGraphicsPipelineState(&sd, IID_PPV_ARGS(skyPso_.GetAddressOf())),
          "SceneGpu CreateGraphicsPipelineState (sky)");
  }

  createMeshes();
  state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  initialized_ = true;
}

void SceneGpu::record(ID3D12GraphicsCommandList* cmd, const CameraState& cam, const RenderCfg& rc,
                      const std::vector<DrawItem>& items) {
  if (!initialized_) throw std::runtime_error("SceneGpu not initialized");

  // Offscreen target -> RENDER_TARGET
  if (state_ != D3D12_RESOURCE_STATE_RENDER_TARGET) {
    D3D12_RESOURCE_BARRIER b = makeTransition(offscreen_.Get(), state_, D3D12_RESOURCE_STATE_RENDER_TARGET);
    cmd->ResourceBarrier(1, &b);
    state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  }

  const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvHeap_->GetCPUDescriptorHandleForHeapStart();
  const D3D12_CPU_DESCRIPTOR_HANDLE dsv = dsvHeap_->GetCPUDescriptorHandleForHeapStart();
  cmd->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
  const float clear[4] = {rc.clearColor.x, rc.clearColor.y, rc.clearColor.z, 1.0f};
  cmd->ClearRenderTargetView(rtv, clear, 0, nullptr);
  cmd->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

  D3D12_VIEWPORT vp{0.0f, 0.0f, (float)width_, (float)height_, 0.0f, 1.0f};
  D3D12_RECT sc{0, 0, width_, height_};
  cmd->RSSetViewports(1, &vp);
  cmd->RSSetScissorRects(1, &sc);
  cmd->SetGraphicsRootSignature(rootSig_.Get());
  cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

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
  cmd->SetGraphicsRoot32BitConstants(0, 32, fc, 0);

  // Sky pass first (depth disabled). The inverse view-projection reuses the model-matrix root slot (b1).
  {
    const XMMATRIX invVp = XMMatrixInverse(nullptr, vpM);
    XMFLOAT4X4 invVpF;
    XMStoreFloat4x4(&invVpF, invVp);
    cmd->SetPipelineState(skyPso_.Get());
    cmd->SetGraphicsRoot32BitConstants(1, 16, &invVpF.m[0][0], 0);
    cmd->DrawInstanced(3, 1, 0, 0);
  }

  cmd->SetPipelineState(pso_.Get());
  for (const DrawItem& it : items) {
    if ((int)it.mesh < 0 || (int)it.mesh >= 4) continue;
    const XMMATRIX model = XMMatrixScaling(it.scale.x, it.scale.y, it.scale.z) * XMMatrixRotationY(it.yaw) *
                           XMMatrixTranslation(it.pos.x, it.pos.y, it.pos.z);
    XMFLOAT4X4 mf;
    XMStoreFloat4x4(&mf, model);
    cmd->SetGraphicsRoot32BitConstants(1, 16, &mf.m[0][0], 0);
    const float col[4] = {it.color.x, it.color.y, it.color.z, it.grid ? 1.0f : 0.0f};
    cmd->SetGraphicsRoot32BitConstants(2, 4, col, 0);
    const float em[4] = {it.emissive.x, it.emissive.y, it.emissive.z, 0.0f};
    cmd->SetGraphicsRoot32BitConstants(3, 4, em, 0);
    const MeshGPU& m = meshes_[(int)it.mesh];
    cmd->IASetVertexBuffers(0, 1, &m.vbv);
    cmd->DrawInstanced(m.count, 1, 0, 0);
  }

  // Leave the color target sampleable.
  {
    D3D12_RESOURCE_BARRIER b = makeTransition(offscreen_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                                              D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    cmd->ResourceBarrier(1, &b);
    state_ = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  }
}
