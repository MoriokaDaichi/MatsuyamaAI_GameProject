#include "hud_gpu.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <stdexcept>

#include "font_atlas.h"
#include "localization.h"

using Microsoft::WRL::ComPtr;

namespace {

constexpr DXGI_FORMAT kHudColorFormat = DXGI_FORMAT_B8G8R8A8_UNORM;
constexpr DXGI_FORMAT kAtlasFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr float kReferenceHeight = 720.0f;

void check(HRESULT hr, const char* what) {
  if (FAILED(hr)) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%s failed (HRESULT 0x%08X)", what, static_cast<unsigned>(hr));
    throw std::runtime_error(buf);
  }
}

ComPtr<ID3DBlob> compileEntry(const std::string& src, const std::string& path, const char* entry, const char* target) {
  ComPtr<ID3DBlob> blob;
  ComPtr<ID3DBlob> err;
  const HRESULT hr = D3DCompile(src.data(), src.size(), path.c_str(), nullptr, nullptr, entry, target,
                                D3DCOMPILE_ENABLE_STRICTNESS, 0, blob.GetAddressOf(), err.GetAddressOf());
  if (FAILED(hr)) {
    std::string msg = std::string("HUD shader compile failed (") + entry + "): ";
    if (err) msg.append(static_cast<const char*>(err->GetBufferPointer()), err->GetBufferSize());
    throw std::runtime_error(msg);
  }
  return blob;
}

std::vector<uint32_t> decodeUtf8(const std::string& s) {
  std::vector<uint32_t> out;
  out.reserve(s.size());
  size_t i = 0;
  while (i < s.size()) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    uint32_t cp = 0xFFFD;
    if (c < 0x80) {
      cp = c;
      i += 1;
    } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
      cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
      i += 2;
    } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
      cp = ((c & 0x0F) << 12) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
           (static_cast<unsigned char>(s[i + 2]) & 0x3F);
      i += 3;
    } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
      cp = ((c & 0x07) << 18) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
           ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) | (static_cast<unsigned char>(s[i + 3]) & 0x3F);
      i += 4;
    } else {
      i += 1;
    }
    out.push_back(cp);
  }
  return out;
}

std::string expandTokens(const std::string& tmpl, const HudContext& ctx) {
  auto tokenValue = [&](const std::string& name, bool& ok) -> std::string {
    ok = true;
    if (name == "collected") return std::to_string(ctx.collected);
    if (name == "remaining") return std::to_string(std::max(0, ctx.remaining));
    if (name == "total") return std::to_string(ctx.total);
    if (name == "frame") return std::to_string(ctx.frame);
    if (name == "time") {
      char buf[32];
      std::snprintf(buf, sizeof(buf), "%.1f", static_cast<double>(ctx.time));
      return std::string(buf);
    }
    ok = false;
    return std::string();
  };
  std::string out;
  out.reserve(tmpl.size() + 16);
  for (size_t i = 0; i < tmpl.size();) {
    if (tmpl[i] == '{') {
      const size_t close = tmpl.find('}', i + 1);
      if (close != std::string::npos) {
        const std::string name = tmpl.substr(i + 1, close - i - 1);
        bool ok = false;
        const std::string val = tokenValue(name, ok);
        if (ok) {
          out += val;
          i = close + 1;
          continue;
        }
      }
    }
    out += tmpl[i++];
  }
  return out;
}

float tokenNumber(const std::string& name, const HudContext& ctx) {
  if (name == "collected") return static_cast<float>(ctx.collected);
  if (name == "remaining") return static_cast<float>(std::max(0, ctx.remaining));
  if (name == "total") return static_cast<float>(ctx.total);
  if (name == "frame") return static_cast<float>(ctx.frame);
  if (name == "time") return ctx.time;
  return 0.0f;
}

bool isVisible(const std::string& visible, const HudContext& ctx) {
  if (visible == "always") return true;
  if (visible == "playing") return !ctx.cleared && !ctx.paused && !ctx.title;
  if (visible == "cleared") return ctx.cleared;
  if (visible == "notCleared") return !ctx.cleared;
  if (visible == "paused") return ctx.paused;
  if (visible == "title") return ctx.title;
  return true;
}

void appendQuad(std::vector<HudVertex>& out, float x0, float y0, float x1, float y1, float u0, float v0, float u1,
                float v1, const Color4& c) {
  if (x1 <= x0 || y1 <= y0 || c.a <= 0.0f) return;
  const HudVertex a{x0, y0, u0, v0, c.r, c.g, c.b, c.a};
  const HudVertex b{x1, y0, u1, v0, c.r, c.g, c.b, c.a};
  const HudVertex d{x1, y1, u1, v1, c.r, c.g, c.b, c.a};
  const HudVertex e{x0, y1, u0, v1, c.r, c.g, c.b, c.a};
  out.push_back(a);
  out.push_back(b);
  out.push_back(d);
  out.push_back(a);
  out.push_back(d);
  out.push_back(e);
}

void anchorPoint(const std::string& anchor, float width, float height, float& ax, float& ay) {
  ax = 0.0f;
  ay = 0.0f;
  if (anchor == "topCenter") ax = width * 0.5f;
  else if (anchor == "topRight") ax = width;
  else if (anchor == "center") { ax = width * 0.5f; ay = height * 0.5f; }
  else if (anchor == "bottomLeft") ay = height;
  else if (anchor == "bottomCenter") { ax = width * 0.5f; ay = height; }
  else if (anchor == "bottomRight") { ax = width; ay = height; }
}

void buildHudVertices(const HudFrameInput& hud, FontAtlas& atlas, float width, float height,
                      std::vector<HudVertex>& out) {
  const bool hasDebug = hud.debugLines && !hud.debugLines->empty();
  if (!hud.cfg && !hasDebug) return;
  const float s = height / kReferenceHeight;
  const float white0 = 1.0f / static_cast<float>(FontAtlas::kSize);
  const float white1 = 3.0f / static_cast<float>(FontAtlas::kSize);
  auto drawText = [&](float x, float y, const std::string& txt, float fontSize, const std::string& align,
                      const Color4& color, bool shadow) {
    if (txt.empty()) return;
    const int px = std::max(6, static_cast<int>(std::lround(static_cast<double>(fontSize) * s)));
    const std::vector<uint32_t> cps = decodeUtf8(txt);
    float totalW = 0.0f;
    for (uint32_t cp : cps) {
      const FontGlyph* g = atlas.glyph(cp, px);
      if (g) totalW += g->advance;
    }
    float penX = x;
    if (align == "center") penX -= totalW * 0.5f;
    else if (align == "right") penX -= totalW;
    auto drawRun = [&](float ox, float oy, const Color4& col) {
      float pen = penX + ox;
      for (uint32_t cp : cps) {
        const FontGlyph* g = atlas.glyph(cp, px);
        if (!g) continue;
        appendQuad(out, pen - 1.0f, y + oy, pen - 1.0f + static_cast<float>(g->w), y + oy + static_cast<float>(g->h),
                   g->u0, g->v0, g->u1, g->v1, col);
        pen += g->advance;
      }
    };
    if (shadow) {
      Color4 sh{0.0f, 0.0f, 0.0f, 0.55f * color.a};
      drawRun(2.0f * s, 2.0f * s, sh);
    }
    drawRun(0.0f, 0.0f, color);
  };
  if (hud.cfg) {
    for (size_t wi = 0; wi < hud.cfg->widgets.size(); ++wi) {
      const HudWidgetDef& w = hud.cfg->widgets[wi];
      if (!isVisible(w.visible, hud.ctx)) continue;
      float ax = 0.0f;
      float ay = 0.0f;
      anchorPoint(w.anchor, width, height, ax, ay);
      const float x = ax + w.posX * s;
      const float y = ay + w.posY * s;
      if (w.type == "rect") {
        appendQuad(out, x, y, x + w.width * s, y + w.height * s, white0, white0, white1, white1, w.color);
      } else if (w.type == "button") {
        Color4 fill = w.color;
        if (static_cast<int>(wi) == hud.hoveredWidget) fill = w.hoverColor;
        if (static_cast<int>(wi) == hud.pressedWidget) {
          fill.r *= 0.82f;
          fill.g *= 0.82f;
          fill.b *= 0.82f;
        }
        appendQuad(out, x, y, x + w.width * s, y + w.height * s, white0, white0, white1, white1, fill);
        const std::string base = (hud.loc && !w.textKey.empty()) ? hud.loc->tr(w.textKey, w.text) : w.text;
        const float labelY = y + (w.height * s - w.fontSize * s * 1.30f) * 0.5f;
        drawText(x + w.width * s * 0.5f, labelY, expandTokens(base, hud.ctx), w.fontSize, "center", w.textColor,
                 w.shadow);
      } else if (w.type == "bar") {
        appendQuad(out, x, y, x + w.width * s, y + w.height * s, white0, white0, white1, white1, w.background);
        const float mx = tokenNumber(w.max, hud.ctx);
        const float v = tokenNumber(w.value, hud.ctx);
        const float frac = mx > 0.0f ? std::clamp(v / mx, 0.0f, 1.0f) : 0.0f;
        appendQuad(out, x, y, x + w.width * s * frac, y + w.height * s, white0, white0, white1, white1, w.color);
      } else if (w.type == "text") {
        const std::string base = (hud.loc && !w.textKey.empty()) ? hud.loc->tr(w.textKey, w.text) : w.text;
        drawText(x, y, expandTokens(base, hud.ctx), w.fontSize, w.align, w.color, w.shadow);
      }
    }
  }
  if (hasDebug) {
    const float lineH = 19.0f * s;
    const float maxW = 560.0f * s;
    const float bx = 16.0f * s;
    const float by = 104.0f * s;
    const float bh = lineH * static_cast<float>(hud.debugLines->size()) + 16.0f * s;
    Color4 bg{0.015f, 0.025f, 0.05f, 0.74f};
    appendQuad(out, bx, by, bx + maxW, by + bh, white0, white0, white1, white1, bg);
    Color4 fg{0.72f, 0.95f, 0.80f, 1.0f};
    Color4 hdr{1.0f, 0.86f, 0.42f, 1.0f};
    for (size_t i = 0; i < hud.debugLines->size(); ++i) {
      drawText(bx + 10.0f * s, by + 8.0f * s + static_cast<float>(i) * lineH, (*hud.debugLines)[i], 14.0f, "left",
               i == 0 ? hdr : fg, false);
    }
  }
}

}  // namespace

int hudHitTest(const HudFrameInput& hud, float mouseX, float mouseY, float width, float height) {
  if (!hud.cfg || mouseX < 0.0f || mouseY < 0.0f || mouseX > width || mouseY > height) return -1;
  const float s = height / kReferenceHeight;
  for (size_t wi = 0; wi < hud.cfg->widgets.size(); ++wi) {
    const HudWidgetDef& w = hud.cfg->widgets[wi];
    if (w.type != "button" || !isVisible(w.visible, hud.ctx)) continue;
    float ax = 0.0f;
    float ay = 0.0f;
    anchorPoint(w.anchor, width, height, ax, ay);
    const float x = ax + w.posX * s;
    const float y = ay + w.posY * s;
    if (mouseX >= x && mouseX <= x + w.width * s && mouseY >= y && mouseY <= y + w.height * s)
      return static_cast<int>(wi);
  }
  return -1;
}

HudGpu::~HudGpu() { shutdown(); }

void HudGpu::shutdown() {
  if (upEvent_) {
    CloseHandle(upEvent_);
    upEvent_ = nullptr;
  }
  if (vbufMapped_ && vbuf_) {
    vbuf_->Unmap(0, nullptr);
    vbufMapped_ = nullptr;
  }
  if (atlasUploadMapped_ && atlasUpload_) {
    atlasUpload_->Unmap(0, nullptr);
    atlasUploadMapped_ = nullptr;
  }
  vbuf_.Reset();
  atlasUpload_.Reset();
  atlasTex_.Reset();
  srvHeap_.Reset();
  pso_.Reset();
  rootSig_.Reset();
  upCmd_.Reset();
  upAlloc_.Reset();
  upFence_.Reset();
  queue_.Reset();
  device_.Reset();
  initialized_ = false;
}

void HudGpu::init(ID3D12Device* device, ID3D12CommandQueue* queue, const std::string& shaderPath) {
  shutdown();
  device_ = device;
  queue_ = queue;

  std::ifstream f(shaderPath, std::ios::binary);
  if (!f) throw std::runtime_error("HudGpu: cannot open shader file: " + shaderPath);
  std::ostringstream ss;
  ss << f.rdbuf();
  const std::string src = ss.str();
  ComPtr<ID3DBlob> vs = compileEntry(src, shaderPath, "HudVSMain", "vs_5_0");
  ComPtr<ID3DBlob> ps = compileEntry(src, shaderPath, "HudPSMain", "ps_5_0");

  // Root signature: param0 = root constants b0 (screen width/height), param1 = SRV table t0 (glyph atlas),
  // static sampler s0 (linear clamp).
  {
    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = 1;
    range.BaseShaderRegister = 2;
    range.RegisterSpace = 0;
    range.OffsetInDescriptorsFromTableStart = 0;
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.ShaderRegister = 4;
    params[0].Constants.RegisterSpace = 0;
    params[0].Constants.Num32BitValues = 4;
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
    sampler.ShaderRegister = 2;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC rsd{};
    rsd.NumParameters = 2;
    rsd.pParameters = params;
    rsd.NumStaticSamplers = 1;
    rsd.pStaticSamplers = &sampler;
    rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ComPtr<ID3DBlob> sig, err;
    const HRESULT hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, sig.GetAddressOf(), err.GetAddressOf());
    if (FAILED(hr)) {
      std::string msg = "HudGpu SerializeRootSignature failed";
      if (err) msg.append(static_cast<const char*>(err->GetBufferPointer()), err->GetBufferSize());
      throw std::runtime_error(msg);
    }
    check(device_->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(),
                                       IID_PPV_ARGS(rootSig_.GetAddressOf())),
          "HudGpu CreateRootSignature");
  }

  // PSO: position + uv + color, alpha blend, no depth test, no culling.
  {
    const D3D12_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = rootSig_.Get();
    pd.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    pd.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    pd.BlendState.AlphaToCoverageEnable = FALSE;
    pd.BlendState.IndependentBlendEnable = FALSE;
    D3D12_RENDER_TARGET_BLEND_DESC& b = pd.BlendState.RenderTarget[0];
    b.BlendEnable = TRUE;
    b.SrcBlend = D3D12_BLEND_SRC_ALPHA;
    b.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    b.BlendOp = D3D12_BLEND_OP_ADD;
    b.SrcBlendAlpha = D3D12_BLEND_ONE;
    b.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pd.SampleMask = UINT_MAX;
    pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pd.RasterizerState.DepthClipEnable = TRUE;
    pd.DepthStencilState.DepthEnable = FALSE;
    pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    pd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    pd.InputLayout = {layout, static_cast<UINT>(std::size(layout))};
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pd.NumRenderTargets = 1;
    pd.RTVFormats[0] = kHudColorFormat;
    pd.DSVFormat = DXGI_FORMAT_UNKNOWN;
    pd.SampleDesc.Count = 1;
    check(device_->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(pso_.GetAddressOf())), "HudGpu CreateGraphicsPipelineState");
  }

  // Descriptor heap (1 SRV: the glyph atlas).
  {
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 1;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    check(device_->CreateDescriptorHeap(&hd, IID_PPV_ARGS(srvHeap_.GetAddressOf())), "HudGpu create SRV heap");
  }

  // Upload command objects + persistent staging buffer for the atlas.
  {
    check(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(upAlloc_.GetAddressOf())),
          "HudGpu create upload allocator");
    check(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, upAlloc_.Get(), nullptr,
                                     IID_PPV_ARGS(upCmd_.GetAddressOf())),
          "HudGpu create upload cmd list");
    check(upCmd_->Close(), "HudGpu close upload cmd list");
    check(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(upFence_.GetAddressOf())), "HudGpu create fence");
    upEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!upEvent_) throw std::runtime_error("HudGpu CreateEventW failed");
    const UINT64 bytes = static_cast<UINT64>(FontAtlas::kSize) * FontAtlas::kSize * 4;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    hp.CreationNodeMask = 1;
    hp.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = bytes;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.Format = DXGI_FORMAT_UNKNOWN;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    check(device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ,
                                           nullptr, IID_PPV_ARGS(atlasUpload_.GetAddressOf())),
          "HudGpu create atlas upload buffer");
    void* ptr = nullptr;
    D3D12_RANGE rr{0, 0};
    check(atlasUpload_->Map(0, &rr, &ptr), "HudGpu map atlas upload buffer");
    atlasUploadMapped_ = static_cast<uint8_t*>(ptr);
  }

  // Dynamic vertex ring (kRingSlots x kSlotVerts vertices).
  {
    const UINT64 bytes = static_cast<UINT64>(kRingSlots) * kSlotVerts * sizeof(HudVertex);
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    hp.CreationNodeMask = 1;
    hp.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = bytes;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.Format = DXGI_FORMAT_UNKNOWN;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    check(device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ,
                                           nullptr, IID_PPV_ARGS(vbuf_.GetAddressOf())),
          "HudGpu create vertex buffer");
    void* ptr = nullptr;
    D3D12_RANGE rr{0, 0};
    check(vbuf_->Map(0, &rr, &ptr), "HudGpu map vertex buffer");
    vbufMapped_ = static_cast<uint8_t*>(ptr);
  }

  initialized_ = true;
}

void HudGpu::uploadAtlas(const uint8_t* rgba, int size) {
  if (!initialized_ || !rgba) return;
  const UINT texSize = static_cast<UINT>(size);
  const UINT64 rowBytes = static_cast<UINT64>(texSize) * 4;
  const UINT64 totalBytes = rowBytes * texSize;
  std::memcpy(atlasUploadMapped_, rgba, static_cast<size_t>(totalBytes));

  bool created = false;
  if (!atlasTex_) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    hp.CreationNodeMask = 1;
    hp.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC td{};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = texSize;
    td.Height = texSize;
    td.DepthOrArraySize = 1;
    td.MipLevels = 1;
    td.Format = kAtlasFormat;
    td.SampleDesc.Count = 1;
    td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    check(device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                           IID_PPV_ARGS(atlasTex_.GetAddressOf())),
          "HudGpu create atlas texture");
    D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = kAtlasFormat;
    sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sd.Texture2D.MipLevels = 1;
    device_->CreateShaderResourceView(atlasTex_.Get(), &sd, srvHeap_->GetCPUDescriptorHandleForHeapStart());
    created = true;
  }

  check(upAlloc_->Reset(), "HudGpu upload alloc Reset");
  check(upCmd_->Reset(upAlloc_.Get(), nullptr), "HudGpu upload cmd Reset");
  if (!created) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = atlasTex_.Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
    upCmd_->ResourceBarrier(1, &b);
  }
  D3D12_TEXTURE_COPY_LOCATION dst{};
  dst.pResource = atlasTex_.Get();
  dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  dst.SubresourceIndex = 0;
  D3D12_TEXTURE_COPY_LOCATION src{};
  src.pResource = atlasUpload_.Get();
  src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  src.PlacedFootprint.Footprint.Format = kAtlasFormat;
  src.PlacedFootprint.Footprint.Width = texSize;
  src.PlacedFootprint.Footprint.Height = texSize;
  src.PlacedFootprint.Footprint.Depth = 1;
  src.PlacedFootprint.Footprint.RowPitch = static_cast<UINT>(rowBytes);
  upCmd_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
  {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = atlasTex_.Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    upCmd_->ResourceBarrier(1, &b);
  }
  check(upCmd_->Close(), "HudGpu upload cmd Close");
  ID3D12CommandList* lists[] = {upCmd_.Get()};
  queue_->ExecuteCommandLists(1, lists);
  const UINT64 val = ++upFenceValue_;
  check(queue_->Signal(upFence_.Get(), val), "HudGpu upload fence Signal");
  if (upFence_->GetCompletedValue() < val) {
    check(upFence_->SetEventOnCompletion(val, upEvent_), "HudGpu upload fence SetEventOnCompletion");
    WaitForSingleObject(upEvent_, 10000);
  }
}

void HudGpu::draw(ID3D12GraphicsCommandList* cmd, int width, int height, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
                  const HudFrameInput& hud, FontAtlas& atlas, UINT* outDrawCalls, UINT* outTriangles) {
  if (outDrawCalls) *outDrawCalls = 0;
  if (outTriangles) *outTriangles = 0;
  if (!initialized_) return;
  std::vector<HudVertex> verts;
  verts.reserve(512);
  buildHudVertices(hud, atlas, static_cast<float>(width), static_cast<float>(height), verts);
  if (verts.empty()) return;
  if (!atlasTex_ || atlas.dirty()) {
    uploadAtlas(atlas.rgba(), atlas.size());
    atlas.clearDirty();
  }
  if (verts.size() > kSlotVerts) verts.resize(kSlotVerts);
  const UINT slot = vbufSlot_ % kRingSlots;
  vbufSlot_++;
  const UINT64 slotBytes = static_cast<UINT64>(kSlotVerts) * sizeof(HudVertex);
  std::memcpy(vbufMapped_ + slot * slotBytes, verts.data(), verts.size() * sizeof(HudVertex));

  cmd->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
  const D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
  const D3D12_RECT sc{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
  cmd->RSSetViewports(1, &vp);
  cmd->RSSetScissorRects(1, &sc);
  cmd->SetGraphicsRootSignature(rootSig_.Get());
  cmd->SetPipelineState(pso_.Get());
  ID3D12DescriptorHeap* heaps[] = {srvHeap_.Get()};
  cmd->SetDescriptorHeaps(1, heaps);
  const float constants[4] = {static_cast<float>(width), static_cast<float>(height), 0.0f, 0.0f};
  cmd->SetGraphicsRoot32BitConstants(0, 4, constants, 0);
  cmd->SetGraphicsRootDescriptorTable(1, srvHeap_->GetGPUDescriptorHandleForHeapStart());
  D3D12_VERTEX_BUFFER_VIEW vbv{};
  vbv.BufferLocation = vbuf_->GetGPUVirtualAddress() + slot * slotBytes;
  vbv.SizeInBytes = static_cast<UINT>(verts.size() * sizeof(HudVertex));
  vbv.StrideInBytes = sizeof(HudVertex);
  cmd->IASetVertexBuffers(0, 1, &vbv);
  cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  cmd->DrawInstanced(static_cast<UINT>(verts.size()), 1, 0, 0);
  if (outDrawCalls) *outDrawCalls = 1;
  if (outTriangles) *outTriangles = static_cast<UINT>(verts.size() / 3);
}
