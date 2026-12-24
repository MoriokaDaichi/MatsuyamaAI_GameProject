#include "renderer.h"

#include <cstdio>
#include <stdexcept>

#include "gif.h"
#include "png.h"

using Microsoft::WRL::ComPtr;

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

}  // namespace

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

void Renderer::pollGpuErrors() {
  if (!infoQueue_) return;
  std::vector<std::string> messages;
  const std::size_t count = drainGpuErrors(infoQueue_.Get(), messages);
  for (const std::string& line : messages) std::fprintf(stderr, "%s\n", line.c_str());
  if (count > 0) {
    std::fflush(stderr);
    gpuErrorCount_ += count;
  }
}

void Renderer::init(HWND hwnd, int width, int height, const std::string& shaderPath,
                    const GpuDeviceOptions& gpuOptions) {
  shutdown();
  width_ = width;
  height_ = height;

  // --- Factory + device + queue (shared helper: debug layer, high-performance GPU, WARP)
  GpuDevice gpu;
  std::string gpuErr;
  if (!createGpuDevice(gpuOptions, gpu, gpuErr)) throw std::runtime_error("gpu: " + gpuErr);
  factory_ = gpu.factory;
  device_ = gpu.device;
  infoQueue_ = gpu.infoQueue;
  adapterName_ = gpu.adapterName;
  debugLayerActive_ = gpu.debugLayerActive;
  gpuErrorCount_ = 0;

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

  // --- Readback buffer for screenshots.
  rowPitch_ = (width_ * 4 + 255) & ~255;
  D3D12_RESOURCE_DESC rd = bufferDesc((UINT64)rowPitch_ * (UINT64)height_);
  const D3D12_HEAP_PROPERTIES readbackHeap = heapProps(D3D12_HEAP_TYPE_READBACK);
  check(device_->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST,
                                         nullptr, IID_PPV_ARGS(readback_.GetAddressOf())),
        "create readback buffer");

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

  // --- Scene pass (shaders, pipeline state, meshes, offscreen color/depth targets)
  scene_.init(device_.Get(), queue_.Get(), width_, height_, shaderPath, nullptr);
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
  pollGpuErrors();
  initialized_ = false;
  scene_.shutdown();
  cmd_.Reset();
  for (int i = 0; i < kFrames; ++i) {
    allocators_[i].Reset();
    backbuffers_[i].Reset();
  }
  readback_.Reset();
  if (fenceEvent_) {
    CloseHandle(fenceEvent_);
    fenceEvent_ = nullptr;
  }
  fence_.Reset();
  swap_.Reset();
  queue_.Reset();
  // Resource releases above can emit debug-layer messages; drain them before dropping the info queue.
  pollGpuErrors();
  infoQueue_.Reset();
  device_.Reset();
  factory_.Reset();
  fenceValue_ = 0;
}

void Renderer::render(const CameraState& cam, const RenderCfg& rc, const std::vector<DrawItem>& items,
                      const wchar_t* shotPath, const HudFrameInput* hud, std::vector<uint8_t>* grabDownscaled,
                      int grabW, int grabH) {
  if (!initialized_) throw std::runtime_error("renderer not initialized");

  const int idx = (int)swap_->GetCurrentBackBufferIndex();
  waitForFence(frameFence_[idx]);
  check(allocators_[idx]->Reset(), "command allocator Reset");
  check(cmd_->Reset(allocators_[idx].Get(), nullptr), "command list Reset");

  // Scene pass (+ optional HUD 2D pass) into offscreen target (ends in PIXEL_SHADER_RESOURCE state).
  scene_.record(cmd_.Get(), cam, rc, items, hud);
  ID3D12Resource* color = scene_.colorResource();

  // Offscreen -> COPY_SOURCE, blit to backbuffer, optional readback.
  {
    D3D12_RESOURCE_BARRIER b = makeTransition(color, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                              D3D12_RESOURCE_STATE_COPY_SOURCE);
    cmd_->ResourceBarrier(1, &b);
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
    src.pResource = color;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.SubresourceIndex = 0;
    cmd_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    D3D12_RESOURCE_BARRIER b2 = makeTransition(bb, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
    cmd_->ResourceBarrier(1, &b2);
    bbState_[idx] = D3D12_RESOURCE_STATE_PRESENT;
  }
  if (shotPath || grabDownscaled) {
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = color;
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
  {
    // SceneGpu::record leaves the color target in PIXEL_SHADER_RESOURCE and tracks that state across frames.
    D3D12_RESOURCE_BARRIER back = makeTransition(color, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    cmd_->ResourceBarrier(1, &back);
  }

  check(cmd_->Close(), "command list Close");
  ID3D12CommandList* lists[] = {cmd_.Get()};
  queue_->ExecuteCommandLists(1, lists);

  if (shotPath || grabDownscaled) {
    const UINT64 waitVal = ++fenceValue_;
    check(queue_->Signal(fence_.Get(), waitVal), "fence Signal (shot)");
    waitForFence(waitVal);
    void* ptr = nullptr;
    D3D12_RANGE range{0, (SIZE_T)rowPitch_ * (SIZE_T)height_};
    check(readback_->Map(0, &range, &ptr), "readback Map");
    if (shotPath) {
      std::string err;
      const bool ok = writePngBgra(shotPath, (const uint8_t*)ptr, width_, height_, rowPitch_, err);
      if (!ok) {
        readback_->Unmap(0, &range);
        throw std::runtime_error("screenshot write failed: " + err);
      }
    }
    if (grabDownscaled) {
      downscaleBgra(static_cast<const uint8_t*>(ptr), width_, height_, rowPitch_, grabW, grabH, *grabDownscaled);
    }
    readback_->Unmap(0, &range);
  }

  const HRESULT hrp = swap_->Present(1, 0);
  if (FAILED(hrp)) throw std::runtime_error("Present failed (HRESULT " + hrText(hrp) + ")");
  const UINT64 sig = ++fenceValue_;
  check(queue_->Signal(fence_.Get(), sig), "fence Signal");
  frameFence_[idx] = sig;
}
