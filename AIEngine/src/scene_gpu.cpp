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
constexpr DXGI_FORMAT kHdrColorFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;  // Sprint 26 HDR scene target
constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
constexpr UINT kSrvHeapSize = 2048;
constexpr UINT kPostBloomCount = 6;  // must match SceneGpu::kBloomMips
constexpr UINT kPostSrvScene = 0;    // postSrvHeap_ layout: sceneColor_, bloom mips, ldrTarget_, exposure ping-pong
constexpr UINT kPostSrvBloom0 = 1;
constexpr UINT kPostSrvLdr = 1 + kPostBloomCount;
constexpr UINT kPostSrvExposure0 = kPostSrvLdr + 1;  // Sprint 41: adapted exposure textures 0, 1 (R32_FLOAT 1x1)
constexpr UINT kPostSrvCount = kPostSrvExposure0 + 2;
constexpr UINT kRtvScene = 1;        // rtvHeap_ layout: offscreen_, scene target, ldrTarget_, bloom mips, AO target
constexpr UINT kRtvLdr = 2;
constexpr UINT kRtvBloom0 = 3;
constexpr UINT kRtvAo = 3 + kPostBloomCount;
constexpr UINT kRtvAoBlur = kRtvAo + 1;  // Sprint 34: horizontal AO blur scratch target
constexpr UINT kRtvExposure0 = kRtvAoBlur + 1;  // Sprint 41: auto-exposure ping-pong targets 0, 1
constexpr UINT kRtvCount = kRtvExposure0 + 2;
// Sprint 41: one adaptation step per recorded frame. The default dt is fixed (never wall-clock time), so watch/bench
// yield the same exposure curve for the same frame sequence; play/Studio override it with the real frame time.
constexpr float kAutoExposureFixedDt = 1.0f / 60.0f;
constexpr float kAutoExposureMaxDt = 0.25f;  // upper bound after a stall (loading, window drag)
// Sprint 28: cascaded shadow map constants. Practical split scheme (lambda), up to 4 cascades, fixed
// light view so texel snapping only depends on fixed light-space axes.
constexpr UINT kMaxShadowCascades = 4;
constexpr UINT kDsvDepthLinear = 1 + kMaxShadowCascades;  // Sprint 29: single-sample prepass depth
constexpr UINT kDsvCount = kDsvDepthLinear + 1;  // slot 0 = main depth, slots 1..4 = per-cascade shadow slices, slot 5 = linear depth
// Sprint 29: SSAO parameters and reserved SRV slots in srvHeap_ (4..23, after white/flat-normal/ORM defaults).
constexpr float kAoBiasWorld = 0.035f;
constexpr UINT kExtraSrvSlotCount = 10;  // t7 env cube, t8 irradiance, t9 BRDF LUT, t10 depth, t11 AO, t12 AO blur,
                                         // t13 lights, t14 tile metadata, t15 tile light indices, t18 skinned vertices
constexpr UINT kExtraSrvPerSlot = 10;
constexpr UINT kExtraSrvBase = 4;
constexpr float kShadowSplitLambda = 0.65f;
constexpr float kShadowBlendFraction = 0.15f;
constexpr float kShadowFarDistance = 250.0f;
constexpr float kShadowCastNear = 0.1f;
constexpr float kShadowLightEyeDistance = 300.0f;
constexpr float kShadowCasterDepthMargin = 150.0f;  // include casters toward the sun outside the camera slice
constexpr float kShadowFarMargin = 10.0f;
// Sprint 34: round the bounding-sphere ortho extent up to an exact binary fraction so tiny float differences
// cannot change the texel size between frames (the extent itself is orientation independent).
constexpr float kShadowExtentQuantum = 1.0f / 16.0f;
constexpr float kShadowWorldBias = 0.16f;  // world-space depth bias (comparable to Sprint 27: 0.0012 * 139)
constexpr float kShadowNormalOffset = 0.04f;
constexpr UINT kFrameSlots = 4;
constexpr UINT kDynamicSrvStart = kExtraSrvBase + kFrameSlots * kExtraSrvSlotCount;
// 192 floats = 768 bytes per slot (Sprint 35 removed the four 8-light arrays from the CB and moved lights
// to a StructuredBuffer; 160 floats used + 32 pad). Root CBV addresses must be 256-byte aligned.
constexpr UINT kFrameCbFloats = 192;  // 160 used + 32 padding = 3 x 256-byte aligned slots
constexpr UINT kTextureSrvStart = 1; // SRV index 0 = shadow map, 1 = default white texture
constexpr UINT kDefaultWhiteSrv = 1;
constexpr UINT kMaxImageDim = 4096;
constexpr int kMaxLights = kMaxSceneLights;
constexpr float kOrmNoAo = 1.0f;    // gMaterial.w: ORM map supplies roughness / metallic only
constexpr float kOrmWithAo = 2.0f;  // gMaterial.w: ORM map also supplies AO in R
// Sprint 24: local bounding-sphere radii for the unit procedural meshes (sphere/diamond radius 1,
// cube side 1 -> half-diagonal, plane side 1 on XZ -> half-diagonal).
constexpr float kMeshBoundRadius[4] = {1.0f, 0.86602540378f, 0.70710678118f, 1.0f};
constexpr float kViewCullMargin = 0.01f;
constexpr float kShadowCullMargin = 0.05f;  // covers the ShadowVSMain normal push (0.04 * 0.6 = 0.024)

struct FrustumPlane {
  float x, y, z, d;
};

FrustumPlane planeFromColumns(const XMFLOAT4X4& m, int colA, float signA, int colB, float signB) {
  auto col = [&](int c, int r) { return m.m[r][c]; };
  FrustumPlane p;
  p.x = signA * col(colA, 0) + signB * col(colB, 0);
  p.y = signA * col(colA, 1) + signB * col(colB, 1);
  p.z = signA * col(colA, 2) + signB * col(colB, 2);
  p.d = signA * col(colA, 3) + signB * col(colB, 3);
  const float len = std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
  if (len > 1e-12f) {
    const float inv = 1.0f / len;
    p.x *= inv; p.y *= inv; p.z *= inv; p.d *= inv;
  }
  return p;
}

// Row-vector convention (mul(float4(p,1), M)): clip components are columns of M.
void extractFrustumPlanes(const XMFLOAT4X4& m, FrustumPlane out[6]) {
  out[0] = planeFromColumns(m, 3, 1.0f, 0, 1.0f);   // left:   w + x >= 0
  out[1] = planeFromColumns(m, 3, 1.0f, 0, -1.0f);  // right:  w - x >= 0
  out[2] = planeFromColumns(m, 3, 1.0f, 1, 1.0f);   // bottom: w + y >= 0
  out[3] = planeFromColumns(m, 3, 1.0f, 1, -1.0f);  // top:    w - y >= 0
  out[4] = planeFromColumns(m, 2, 1.0f, 0, 0.0f);   // near:   z >= 0 (D3D depth range 0..1)
  out[5] = planeFromColumns(m, 3, 1.0f, 2, -1.0f);  // far:    w - z >= 0
}

bool sphereCulled(const FrustumPlane planes[6], const float cx, const float cy, const float cz, const float radius) {
  for (int i = 0; i < 6; ++i) {
    const FrustumPlane& p = planes[i];
    if (p.x * cx + p.y * cy + p.z * cz + p.d < -radius) return true;
  }
  return false;
}

// ------------------------------------------------------------------ Sprint 32: glTF animation sampling + CPU skinning

struct GltfPoseTrs {
  XMFLOAT3 translation{0.0f, 0.0f, 0.0f};
  XMFLOAT4 rotation{0.0f, 0.0f, 0.0f, 1.0f};  // xyzw
  XMFLOAT3 scale{1.0f, 1.0f, 1.0f};
};

void readChannelVec3(const GltfAnimChannel& ch, size_t key, XMFLOAT3& out) {
  out.x = ch.values[key * 3 + 0];
  out.y = ch.values[key * 3 + 1];
  out.z = ch.values[key * 3 + 2];
}

void readChannelQuat(const GltfAnimChannel& ch, size_t key, XMFLOAT4& out) {
  out.x = ch.values[key * 4 + 0];
  out.y = ch.values[key * 4 + 1];
  out.z = ch.values[key * 4 + 2];
  out.w = ch.values[key * 4 + 3];
}

// Linear / step sampling of a translation or scale channel; clamps to the first/last key outside its range.
void sampleGltfVec3(const GltfAnimChannel& ch, float t, XMFLOAT3& out) {
  const size_t n = ch.times.size();
  if (n == 0 || ch.values.size() < n * 3) return;
  if (t <= ch.times[0]) {
    readChannelVec3(ch, 0, out);
    return;
  }
  if (t >= ch.times[n - 1]) {
    readChannelVec3(ch, n - 1, out);
    return;
  }
  const size_t i1 = static_cast<size_t>(std::upper_bound(ch.times.begin(), ch.times.end(), t) - ch.times.begin());
  const size_t i0 = i1 - 1;
  if (i0 >= n - 1) {
    readChannelVec3(ch, n - 1, out);
    return;
  }
  XMFLOAT3 a{}, b{};
  readChannelVec3(ch, i0, a);
  readChannelVec3(ch, i1, b);
  float alpha = 0.0f;
  if (!ch.step) {
    const float dt = ch.times[i1] - ch.times[i0];
    alpha = dt > 1e-8f ? (t - ch.times[i0]) / dt : 0.0f;
  }
  out.x = a.x + (b.x - a.x) * alpha;
  out.y = a.y + (b.y - a.y) * alpha;
  out.z = a.z + (b.z - a.z) * alpha;
}

// Linear (slerp) / step sampling of a rotation channel (xyzw quaternions).
void sampleGltfQuat(const GltfAnimChannel& ch, float t, XMFLOAT4& out) {
  const size_t n = ch.times.size();
  if (n == 0 || ch.values.size() < n * 4) return;
  if (t <= ch.times[0]) {
    readChannelQuat(ch, 0, out);
    return;
  }
  if (t >= ch.times[n - 1]) {
    readChannelQuat(ch, n - 1, out);
    return;
  }
  const size_t i1 = static_cast<size_t>(std::upper_bound(ch.times.begin(), ch.times.end(), t) - ch.times.begin());
  const size_t i0 = i1 - 1;
  if (i0 >= n - 1) {
    readChannelQuat(ch, n - 1, out);
    return;
  }
  XMFLOAT4 a{}, b{};
  readChannelQuat(ch, i0, a);
  readChannelQuat(ch, i1, b);
  if (ch.step) {
    out = a;
    return;
  }
  const float dt = ch.times[i1] - ch.times[i0];
  const float alpha = dt > 1e-8f ? std::clamp((t - ch.times[i0]) / dt, 0.0f, 1.0f) : 0.0f;
  const XMVECTOR qa = XMQuaternionNormalize(XMLoadFloat4(&a));
  const XMVECTOR qb = XMQuaternionNormalize(XMLoadFloat4(&b));
  XMStoreFloat4(&out, XMQuaternionSlerp(qa, qb, alpha));
}

// Evaluates the node base pose + optional clip at clipTime into per-node local TRS (null anim = bind pose).
void evaluateGltfPose(const std::vector<GltfNode>& nodes, const GltfAnimation* anim, float clipTime,
                      std::vector<GltfPoseTrs>& pose) {
  const size_t nodeCount = nodes.size();
  pose.resize(nodeCount);
  for (size_t i = 0; i < nodeCount; ++i) {
    const GltfNode& n = nodes[i];
    pose[i].translation = XMFLOAT3(n.translation[0], n.translation[1], n.translation[2]);
    pose[i].rotation = XMFLOAT4(n.rotation[0], n.rotation[1], n.rotation[2], n.rotation[3]);
    pose[i].scale = XMFLOAT3(n.scale[0], n.scale[1], n.scale[2]);
  }
  if (anim) {
    for (const GltfAnimChannel& ch : anim->channels) {
      if (ch.node < 0 || static_cast<size_t>(ch.node) >= nodeCount) continue;
      GltfPoseTrs& p = pose[static_cast<size_t>(ch.node)];
      if (ch.path == GltfAnimPath::Translation) sampleGltfVec3(ch, clipTime, p.translation);
      else if (ch.path == GltfAnimPath::Rotation) sampleGltfQuat(ch, clipTime, p.rotation);
      else if (ch.path == GltfAnimPath::Scale) sampleGltfVec3(ch, clipTime, p.scale);
    }
  }
}

// Sprint 33: crossfade two local-TRS poses per node (translation/scale lerp, rotation slerp).
// blend = 0 returns `from`, blend = 1 returns `to`.
void blendGltfPoses(const std::vector<GltfPoseTrs>& from, const std::vector<GltfPoseTrs>& to, float blend,
                    std::vector<GltfPoseTrs>& out) {
  const float t = std::clamp(blend, 0.0f, 1.0f);
  const size_t n = std::min(from.size(), to.size());
  out.resize(n);
  for (size_t i = 0; i < n; ++i) {
    const GltfPoseTrs& a = from[i];
    const GltfPoseTrs& b = to[i];
    GltfPoseTrs o;
    o.translation.x = a.translation.x + (b.translation.x - a.translation.x) * t;
    o.translation.y = a.translation.y + (b.translation.y - a.translation.y) * t;
    o.translation.z = a.translation.z + (b.translation.z - a.translation.z) * t;
    o.scale.x = a.scale.x + (b.scale.x - a.scale.x) * t;
    o.scale.y = a.scale.y + (b.scale.y - a.scale.y) * t;
    o.scale.z = a.scale.z + (b.scale.z - a.scale.z) * t;
    const XMVECTOR qa = XMQuaternionNormalize(XMLoadFloat4(&a.rotation));
    const XMVECTOR qb = XMQuaternionNormalize(XMLoadFloat4(&b.rotation));
    XMStoreFloat4(&o.rotation, XMQuaternionSlerp(qa, qb, t));
    out[i] = o;
  }
}

// One clip of a pose stack; `blend` is its weight over the layers below (ignored for the first layer).
struct GltfClipLayer {
  const GltfAnimation* anim = nullptr;  // null = bind pose
  float time = 0.0f;
  float blend = 1.0f;
};

// Evaluates the clip layers bottom-up in local TRS space and returns the model-space matrix of every node.
std::vector<XMMATRIX> evaluateNodeWorlds(const std::vector<GltfNode>& nodes, const std::vector<GltfClipLayer>& layers) {
  const size_t nodeCount = nodes.size();
  std::vector<GltfPoseTrs> pose;
  evaluateGltfPose(nodes, layers.empty() ? nullptr : layers[0].anim, layers.empty() ? 0.0f : layers[0].time, pose);
  for (size_t i = 1; i < layers.size(); ++i) {
    std::vector<GltfPoseTrs> upperPose;
    evaluateGltfPose(nodes, layers[i].anim, layers[i].time, upperPose);
    if (layers[i].blend < 1.0f) {
      std::vector<GltfPoseTrs> mixedPose;
      blendGltfPoses(pose, upperPose, layers[i].blend, mixedPose);
      pose.swap(mixedPose);
    } else {
      pose.swap(upperPose);
    }
  }
  auto localOf = [&](size_t i) -> XMMATRIX {
    const GltfPoseTrs& p = pose[i];
    return XMMatrixScaling(p.scale.x, p.scale.y, p.scale.z) * XMMatrixRotationQuaternion(XMLoadFloat4(&p.rotation)) *
           XMMatrixTranslation(p.translation.x, p.translation.y, p.translation.z);
  };
  // Resolve world = local * parentWorld in topological order (iterative parent chains, cycle safe).
  std::vector<XMMATRIX> world(nodeCount);
  std::vector<uint8_t> state(nodeCount, 0);  // 0 = unknown, 1 = visiting, 2 = resolved
  std::vector<int> chain;
  chain.reserve(32);
  for (size_t i = 0; i < nodeCount; ++i) {
    if (state[i] == 2) continue;
    chain.clear();
    int cur = static_cast<int>(i);
    while (cur >= 0 && static_cast<size_t>(cur) < nodeCount && state[static_cast<size_t>(cur)] == 0) {
      state[static_cast<size_t>(cur)] = 1;
      chain.push_back(cur);
      cur = nodes[static_cast<size_t>(cur)].parent;
    }
    for (size_t k = chain.size(); k-- > 0;) {
      const size_t ni = static_cast<size_t>(chain[k]);
      XMMATRIX w = localOf(ni);
      const int parent = nodes[ni].parent;
      if (parent >= 0 && static_cast<size_t>(parent) < nodeCount && state[static_cast<size_t>(parent)] == 2)
        w = w * world[static_cast<size_t>(parent)];
      world[ni] = w;
      state[ni] = 2;
    }
  }
  return world;
}

// Returns the skinning matrices (inverseBind * jointWorld, row-vector convention). Empty when the skin index is invalid.
std::vector<XMFLOAT4X4> buildSkinPalette(const std::vector<GltfSkin>& skins, int skinIndex,
                                         const std::vector<XMMATRIX>& world) {
  std::vector<XMFLOAT4X4> palette;
  if (skinIndex < 0 || static_cast<size_t>(skinIndex) >= skins.size()) return palette;
  const GltfSkin& skin = skins[static_cast<size_t>(skinIndex)];
  palette.resize(skin.joints.size());
  for (size_t j = 0; j < skin.joints.size(); ++j) {
    XMMATRIX m = XMMatrixIdentity();
    const int jointNode = skin.joints[j];
    if (jointNode >= 0 && static_cast<size_t>(jointNode) < world.size()) {
      XMFLOAT4X4 ibmF{};
      std::memcpy(&ibmF, skin.inverseBindMatrices[j].data(), 16 * sizeof(float));
      m = XMLoadFloat4x4(&ibmF) * world[static_cast<size_t>(jointNode)];
    }
    XMStoreFloat4x4(&palette[j], m);
  }
  return palette;
}

void skinGltfVertices(const std::vector<GltfVertex>& src, const std::vector<GltfVertexSkin>& srcSkin,
                      const std::vector<XMFLOAT4X4>& palette, GltfVertex* dst) {
  const size_t n = src.size();
  for (size_t i = 0; i < n; ++i) {
    const GltfVertex& v = src[i];
    const GltfVertexSkin& sv = srcSkin[i];
    XMVECTOR pos = XMVectorZero();
    XMVECTOR nrm = XMVectorZero();
    float wsum = 0.0f;
    for (int k = 0; k < 4; ++k) {
      const float w = sv.weights[k];
      if (!(w > 0.0f)) continue;
      const uint16_t ji = sv.joints[k];
      if (static_cast<size_t>(ji) >= palette.size()) continue;
      const XMMATRIX m = XMLoadFloat4x4(&palette[ji]);
      pos += w * XMVector4Transform(XMVectorSet(v.px, v.py, v.pz, 1.0f), m);
      nrm += w * XMVector3TransformNormal(XMVectorSet(v.nx, v.ny, v.nz, 0.0f), m);
      wsum += w;
    }
    GltfVertex o = v;
    if (wsum > 1e-6f) {
      const float inv = 1.0f / wsum;
      const XMVECTOR p = pos * inv;
      const float px = XMVectorGetX(p), py = XMVectorGetY(p), pz = XMVectorGetZ(p);
      if (std::isfinite(px) && std::isfinite(py) && std::isfinite(pz)) {
        o.px = px;
        o.py = py;
        o.pz = pz;
      }
      const XMVECTOR nRaw = nrm * inv;
      const float nlen = XMVectorGetX(XMVector3Length(nRaw));
      if (std::isfinite(nlen) && nlen > 1e-8f) {
        const XMVECTOR nUnit = nRaw / nlen;
        o.nx = XMVectorGetX(nUnit);
        o.ny = XMVectorGetY(nUnit);
        o.nz = XMVectorGetZ(nUnit);
      }
    }
    dst[i] = o;
  }
}

}  // namespace

// Sprint 36: builds the GPU skinning source pack (uint32 joint indices already flattened into the model's
// palette layout), piece table and a conservative model-space bounding sphere for all clips and crossfades.
// The bound allows arbitrary local rotation and uses per-node max |translation| / |scale| across every key
// of every clip (plus bind pose), so any slerp/lerp blend of any clips stays inside it; fixed attached
// parts (instances without a skin) are included through the same node bounds.
void SceneGpu::buildSkinnedModelData(ModelEntry& entry, const GltfModel& gm) {
  entry.skinPieces.clear();
  entry.skinStaticInstances.clear();
  entry.skinJointBase.assign(entry.skins.size(), 0);
  entry.skinVertexCount = 0;
  entry.paletteSize = 0;
  entry.skinSourceBuf.Reset();
  entry.skinBoundCenter[0] = entry.skinBoundCenter[1] = entry.skinBoundCenter[2] = 0.0f;
  entry.skinBoundRadius = 0.0f;

  UINT paletteTotal = 0;
  for (size_t s = 0; s < entry.skins.size(); ++s) {
    entry.skinJointBase[s] = static_cast<int>(paletteTotal);
    paletteTotal += static_cast<UINT>(entry.skins[s].joints.size());
  }
  entry.paletteSize = paletteTotal;

  std::vector<SkinSourceVertex> source;
  UINT vertexCursor = 0;
  for (size_t ii = 0; ii < entry.instances.size(); ++ii) {
    const ModelInstance& inst = entry.instances[ii];
    if (inst.skin < 0) {
      entry.skinStaticInstances.push_back(static_cast<int>(ii));
      continue;
    }
    if (static_cast<size_t>(inst.skin) >= entry.skins.size()) continue;
    if (inst.part < 0 || inst.part >= static_cast<int>(entry.parts.size())) continue;
    const ModelPart& part = entry.parts[static_cast<size_t>(inst.part)];
    if (!part.skinned || part.cpuVertices.size() != part.cpuSkin.size() || part.cpuVertices.empty()) continue;
    const GltfSkin& skin = entry.skins[static_cast<size_t>(inst.skin)];
    const UINT jointBase = static_cast<UINT>(entry.skinJointBase[static_cast<size_t>(inst.skin)]);
    SkinPiece piece;
    piece.partIndex = inst.part;
    piece.skinIndex = inst.skin;
    piece.instanceIndex = static_cast<int>(ii);
    piece.vertexCount = static_cast<UINT>(part.cpuVertices.size());
    piece.sourceOffset = vertexCursor;
    piece.outputOffset = vertexCursor;
    for (size_t vi = 0; vi < part.cpuVertices.size(); ++vi) {
      const GltfVertex& v = part.cpuVertices[vi];
      const GltfVertexSkin& vs = part.cpuSkin[vi];
      SkinSourceVertex sv{};
      sv.px = v.px; sv.py = v.py; sv.pz = v.pz;
      sv.nx = v.nx; sv.ny = v.ny; sv.nz = v.nz;
      sv.u = v.u; sv.v = v.v;
      for (int k = 0; k < 4; ++k) {
        sv.joints[k] = 0xFFFFFFFFu;
        sv.weights[k] = vs.weights[k];
        const uint16_t lj = vs.joints[k];
        if (vs.weights[k] > 0.0f && lj < skin.joints.size()) {
          const int node = skin.joints[lj];
          if (node >= 0 && static_cast<size_t>(node) < entry.nodes.size())
            sv.joints[k] = jointBase + static_cast<UINT>(lj);
        }
      }
      source.push_back(sv);
    }
    vertexCursor += piece.vertexCount;
    entry.skinPieces.push_back(piece);
  }
  entry.skinVertexCount = vertexCursor;

  if (!source.empty()) {
    uploadBufferToDefault(source.data(), static_cast<UINT64>(source.size()) * sizeof(SkinSourceVertex), entry.skinSourceBuf,
                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  } else {
    entry.hasSkin = false;
  }

  // Conservative per-node translation / scale extents across the bind pose and every key of every clip.
  const size_t nodeCount = entry.nodes.size();
  std::vector<XMFLOAT3> tMaxAbs(nodeCount, XMFLOAT3(0.0f, 0.0f, 0.0f));
  std::vector<float> sMaxAbs(nodeCount, 0.0f);
  auto touchNode = [&](size_t n) {
    if (n >= nodeCount) return;
    const GltfNode& node = entry.nodes[n];
    tMaxAbs[n].x = std::max(tMaxAbs[n].x, std::fabs(node.translation[0]));
    tMaxAbs[n].y = std::max(tMaxAbs[n].y, std::fabs(node.translation[1]));
    tMaxAbs[n].z = std::max(tMaxAbs[n].z, std::fabs(node.translation[2]));
    sMaxAbs[n] = std::max(sMaxAbs[n], std::max(std::fabs(node.scale[0]), std::max(std::fabs(node.scale[1]), std::fabs(node.scale[2]))));
  };
  for (size_t n = 0; n < nodeCount; ++n) touchNode(n);
  for (const GltfAnimation& anim : entry.animations) {
    for (const GltfAnimChannel& ch : anim.channels) {
      if (ch.node < 0 || static_cast<size_t>(ch.node) >= nodeCount) continue;
      if (ch.path == GltfAnimPath::Translation) {
        const size_t keys = ch.values.size() / 3;
        for (size_t k = 0; k < keys; ++k) {
          tMaxAbs[static_cast<size_t>(ch.node)].x = std::max(tMaxAbs[static_cast<size_t>(ch.node)].x, std::fabs(ch.values[k * 3 + 0]));
          tMaxAbs[static_cast<size_t>(ch.node)].y = std::max(tMaxAbs[static_cast<size_t>(ch.node)].y, std::fabs(ch.values[k * 3 + 1]));
          tMaxAbs[static_cast<size_t>(ch.node)].z = std::max(tMaxAbs[static_cast<size_t>(ch.node)].z, std::fabs(ch.values[k * 3 + 2]));
        }
      } else if (ch.path == GltfAnimPath::Scale) {
        const size_t keys = ch.values.size() / 3;
        for (size_t k = 0; k < keys; ++k) {
          const float m = std::max(std::fabs(ch.values[k * 3 + 0]), std::max(std::fabs(ch.values[k * 3 + 1]), std::fabs(ch.values[k * 3 + 2])));
          sMaxAbs[static_cast<size_t>(ch.node)] = std::max(sMaxAbs[static_cast<size_t>(ch.node)], m);
        }
      }
    }
  }
  // Topological propagation: world = local * parentWorld; node origin = t_local * parentWorld.
  // scaleBound bounds the spectral norm of the node's world orientation/scale; transBound bounds |origin|.
  std::vector<float> scaleBound(nodeCount, 1.0f);
  std::vector<float> transBound(nodeCount, 0.0f);
  std::vector<uint8_t> state(nodeCount, 0);
  std::vector<int> chain;
  chain.reserve(32);
  for (size_t i = 0; i < nodeCount; ++i) {
    if (state[i] == 2) continue;
    chain.clear();
    int cur = static_cast<int>(i);
    while (cur >= 0 && static_cast<size_t>(cur) < nodeCount && state[static_cast<size_t>(cur)] == 0) {
      state[static_cast<size_t>(cur)] = 1;
      chain.push_back(cur);
      cur = entry.nodes[static_cast<size_t>(cur)].parent;
    }
    for (size_t k = chain.size(); k-- > 0;) {
      const size_t ni = static_cast<size_t>(chain[k]);
      const int parent = entry.nodes[ni].parent;
      const bool hasParent = parent >= 0 && static_cast<size_t>(parent) < nodeCount && state[static_cast<size_t>(parent)] == 2;
      const float parentScale = hasParent ? scaleBound[static_cast<size_t>(parent)] : 1.0f;
      const float parentTrans = hasParent ? transBound[static_cast<size_t>(parent)] : 0.0f;
      scaleBound[ni] = sMaxAbs[ni] * parentScale;
      const float tLen = std::sqrt(tMaxAbs[ni].x * tMaxAbs[ni].x + tMaxAbs[ni].y * tMaxAbs[ni].y + tMaxAbs[ni].z * tMaxAbs[ni].z);
      transBound[ni] = tLen * parentScale + parentTrans;
      state[ni] = 2;
    }
  }

  float maxRadius = 0.0f;
  auto grow = [&](const float bound) {
    if (std::isfinite(bound) && bound > maxRadius) maxRadius = bound;
  };
  // Skinned vertices: p' = normalize(sum w * (p * inverseBind) * jointWorld).
  // |q * jointWorld| <= |q| * scaleBound + transBound for any rotation inside the bounds.
  for (const SkinPiece& piece : entry.skinPieces) {
    const ModelPart& part = entry.parts[static_cast<size_t>(piece.partIndex)];
    const GltfSkin& skin = entry.skins[static_cast<size_t>(piece.skinIndex)];
    for (size_t vi = 0; vi < part.cpuVertices.size(); ++vi) {
      const GltfVertex& v = part.cpuVertices[vi];
      const GltfVertexSkin& vs = part.cpuSkin[vi];
      float acc = 0.0f;
      float wsum = 0.0f;
      for (int k = 0; k < 4; ++k) {
        const float w = vs.weights[k];
        if (!(w > 0.0f)) continue;
        const uint16_t lj = vs.joints[k];
        if (lj >= skin.joints.size()) continue;
        const int node = skin.joints[lj];
        if (node < 0 || static_cast<size_t>(node) >= nodeCount) continue;
        XMFLOAT4X4 ibm{};
        std::memcpy(&ibm, skin.inverseBindMatrices[lj].data(), 16 * sizeof(float));
        const XMVECTOR q = XMVector4Transform(XMVectorSet(v.px, v.py, v.pz, 1.0f), XMLoadFloat4x4(&ibm));
        const float qLen = std::sqrt(XMVectorGetX(q) * XMVectorGetX(q) + XMVectorGetY(q) * XMVectorGetY(q) +
                                     XMVectorGetZ(q) * XMVectorGetZ(q));
        const float bound = qLen * scaleBound[static_cast<size_t>(node)] + transBound[static_cast<size_t>(node)];
        acc += w * bound;
        wsum += w;
      }
      if (wsum > 1e-6f) grow(acc / wsum);
    }
  }
  // Fixed parts of the skinned model follow their animated node.
  for (const int ii : entry.skinStaticInstances) {
    const ModelInstance& inst = entry.instances[static_cast<size_t>(ii)];
    if (inst.part < 0 || inst.part >= static_cast<int>(entry.parts.size())) continue;
    const int prim = inst.primitive;
    if (prim < 0 || static_cast<size_t>(prim) >= gm.primitives.size()) continue;
    const GltfPrimitive& gp = gm.primitives[static_cast<size_t>(prim)];
    const float clen = std::sqrt(gp.boundCenter[0] * gp.boundCenter[0] + gp.boundCenter[1] * gp.boundCenter[1] +
                                 gp.boundCenter[2] * gp.boundCenter[2]);
    if (inst.node >= 0 && static_cast<size_t>(inst.node) < nodeCount) {
      const float sb = scaleBound[static_cast<size_t>(inst.node)];
      const float tb = transBound[static_cast<size_t>(inst.node)];
      grow(clen * sb + tb + gp.boundRadius * sb);
    } else {
      const XMMATRIX m = XMLoadFloat4x4(&inst.matrix);
      float frob2 = 0.0f;
      for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) frob2 += inst.matrix.m[r][c] * inst.matrix.m[r][c];
      const XMVECTOR cw = XMVector3Transform(XMVectorSet(gp.boundCenter[0], gp.boundCenter[1], gp.boundCenter[2], 1.0f), m);
      const float cwLen = std::sqrt(XMVectorGetX(cw) * XMVectorGetX(cw) + XMVectorGetY(cw) * XMVectorGetY(cw) +
                                   XMVectorGetZ(cw) * XMVectorGetZ(cw));
      grow(cwLen + gp.boundRadius * std::sqrt(frob2));
    }
  }
  entry.skinBoundRadius = maxRadius + 0.02f;  // float rounding safety; culling margins cover normal pushout
}

namespace {

uint32_t floatBits(float v) {
  uint32_t u = 0;
  std::memcpy(&u, &v, sizeof(u));
  return u;
}

uint64_t texCacheKey(int id, UINT fallbackSrv, TextureKind kind) {
  return (static_cast<uint64_t>(static_cast<uint32_t>(id)) << 32) |
         (static_cast<uint64_t>(fallbackSrv & 0xFFFFu) << 8) | static_cast<uint64_t>(static_cast<uint32_t>(kind) & 0xFFu);
}

// Sprint 24: grouping keys for instanced opaque draws.
struct ProcMatKey {
  uint32_t mesh = 0;
  uint32_t tex = 0;
  uint32_t normal = 0;
  uint32_t orm = 0;
  uint32_t flags = 0;  // bit0 = normal map active, bit1 = ORM active
  uint32_t metallicBits = 0;
  uint32_t roughnessBits = 0;
  bool operator==(const ProcMatKey& o) const {
    return mesh == o.mesh && tex == o.tex && normal == o.normal && orm == o.orm && flags == o.flags &&
           metallicBits == o.metallicBits && roughnessBits == o.roughnessBits;
  }
};
struct ProcMatKeyHash {
  std::size_t operator()(const ProcMatKey& k) const noexcept {
    std::size_t h = 1469598103934665603ull;
    auto mix = [&](const uint32_t v) {
      h ^= static_cast<std::size_t>(v);
      h *= 1099511628211ull;
    };
    mix(k.mesh); mix(k.tex); mix(k.normal); mix(k.orm); mix(k.flags); mix(k.metallicBits); mix(k.roughnessBits);
    return h;
  }
};
struct ModelPartKey {
  int modelIndex = -1;
  int partIndex = -1;
  bool operator==(const ModelPartKey& o) const { return modelIndex == o.modelIndex && partIndex == o.partIndex; }
};
struct ModelPartKeyHash {
  std::size_t operator()(const ModelPartKey& k) const noexcept {
    return (static_cast<std::size_t>(static_cast<uint32_t>(k.modelIndex)) << 16) ^
           static_cast<std::size_t>(static_cast<uint32_t>(k.partIndex));
  }
};

struct OpaqueGroup {
  bool isModel = false;
  bool gpuSkinned = false;  // Sprint 36: instanced GPU-skinned parts (gInstanceMode == 2)
  int skinPiece = -1;       // Sprint 36: entry->skinPieces index when gpuSkinned
  MeshKind mesh = MeshKind::Cube;
  int modelIndex = -1;
  int partIndex = -1;
  UINT texSrv = 1;
  UINT normalSrv = 1;
  UINT ormSrv = 1;
  float b2[12]{};
  UINT first = 0;
  UINT count = 0;
};

// Sprint 38: billboard particle sprite batches grouped by resolved texture SRV (t0).
struct SpriteGroup {
  UINT texSrv = 1;
  UINT first = 0;
  UINT count = 0;
};

struct ShadowGroup {
  bool isModel = false;
  bool gpuSkinned = false;  // Sprint 36: instanced GPU-skinned parts (gInstanceMode == 2)
  int skinPiece = -1;
  MeshKind mesh = MeshKind::Cube;
  int modelIndex = -1;
  int partIndex = -1;
  UINT first = 0;
  UINT count = 0;
};

struct FrameConstants {
  XMFLOAT4X4 viewProj;
  XMFLOAT4X4 lightViewProj[kMaxShadowCascades];  // Sprint 28: per-cascade light view-projection
  float camPos[4];
  float sunDir[4];       // xyz: direction to sun, w: fog density
  float ambient[4];
  float fogColor[4];
  float shadowParams[4]; // x: texel size, y: reserved, z: normal offset, w: enabled
  // Sprint 35: local lights moved to StructuredBuffer t13; gLightParams only carries culling metadata.
  float grade[4];         // x exposure, y saturation, z contrast, w unused (Sprint 13)
  float camRight[4];      // xyz camera right vector (billboard particles, Sprint 16)
  float camUp[4];         // xyz camera up vector
  float sunColor[4];      // rgb sun color multiplier, w sun intensity (Sprint 18)
  float cascadeSplits[4]; // Sprint 28: far view-depth of each cascade (unused slots = far)
  float cascadeParams[4]; // x: active cascade count, y: blend fraction, z/w reserved
  float cascadeBias[4];   // per-cascade depth bias in normalized shadow depth
  XMFLOAT4X4 invViewProj; // Sprint 29: inverse view-projection (SSAO)
  float screenParams[4];  // x/y: 1/internal W,H; z/w: internal W,H
  float aoParams[4];      // x: strength 0..1, y: radius, z: bias, w: reserved
  float envParams[4];     // x: environment map enabled, y: intensity, z/w reserved
  float lightParams[4];   // Sprint 35: x active lights, y tile columns, z tile rows, w max lights per tile
  float padding[32];      // pad to kFrameCbFloats (192)
};
static_assert(sizeof(FrameConstants) == kFrameCbFloats * sizeof(float), "FrameConstants must fill one CB slot exactly");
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

// ---------------------------------------------------------------- Sprint 25: CPU mip chain generation

constexpr float kSrgbGamma = 2.2f;
constexpr int kMaxMipLevels = 16;

struct MipLevelImage {
  int w = 0;
  int h = 0;
  std::vector<uint8_t> bgra;
};

// Builds the full box-filtered mip chain (down to 1x1). Base color is filtered in linear space
// (2.2 gamma, matching the shader's toLinear), normal maps re-normalize each level, ORM channels
// are averaged as plain data. Input/output pixels are BGRA bytes.
std::vector<MipLevelImage> buildMipChain(const std::vector<uint8_t>& pixels, const int w, const int h,
                                         const TextureKind kind) {
  std::vector<MipLevelImage> levels;
  if (w <= 0 || h <= 0 || pixels.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 4) return levels;
  MipLevelImage base;
  base.w = w;
  base.h = h;
  base.bgra = pixels;
  levels.push_back(std::move(base));
  std::array<float, 256> toLinear{};
  if (kind == TextureKind::BaseColor) {
    for (int i = 0; i < 256; ++i) toLinear[static_cast<size_t>(i)] = std::pow(static_cast<float>(i) / 255.0f, kSrgbGamma);
  }
  const float invGamma = 1.0f / kSrgbGamma;
  auto encodeByte = [](const float v) -> uint8_t {
    const float c = std::clamp(v, 0.0f, 1.0f) * 255.0f;
    return static_cast<uint8_t>(std::lround(c));
  };
  while (levels.back().w > 1 || levels.back().h > 1) {
    if (levels.size() >= static_cast<size_t>(kMaxMipLevels)) break;
    const MipLevelImage& src = levels.back();
    MipLevelImage dst;
    dst.w = std::max(1, src.w / 2);
    dst.h = std::max(1, src.h / 2);
    dst.bgra.resize(static_cast<size_t>(dst.w) * static_cast<size_t>(dst.h) * 4);
    for (int y = 0; y < dst.h; ++y) {
      const int sy0 = y * 2;
      const int sy1 = std::min(sy0 + 1, src.h - 1);
      for (int x = 0; x < dst.w; ++x) {
        const int sx0 = x * 2;
        const int sx1 = std::min(sx0 + 1, src.w - 1);
        const float sampleCount = static_cast<float>((sx1 - sx0 + 1) * (sy1 - sy0 + 1));
        uint8_t* out = dst.bgra.data() + (static_cast<size_t>(y) * static_cast<size_t>(dst.w) + static_cast<size_t>(x)) * 4;
        if (kind == TextureKind::BaseColor) {
          float acc[4] = {0.0f, 0.0f, 0.0f, 0.0f};
          for (int sy = sy0; sy <= sy1; ++sy) {
            for (int sx = sx0; sx <= sx1; ++sx) {
              const uint8_t* p = src.bgra.data() + (static_cast<size_t>(sy) * static_cast<size_t>(src.w) + static_cast<size_t>(sx)) * 4;
              acc[0] += toLinear[p[0]];
              acc[1] += toLinear[p[1]];
              acc[2] += toLinear[p[2]];
              acc[3] += static_cast<float>(p[3]) / 255.0f;
            }
          }
          for (int c = 0; c < 3; ++c) out[c] = encodeByte(std::pow(acc[c] / sampleCount, invGamma));
          out[3] = encodeByte(acc[3] / sampleCount);
        } else if (kind == TextureKind::Normal) {
          float acc[4] = {0.0f, 0.0f, 0.0f, 0.0f};
          for (int sy = sy0; sy <= sy1; ++sy) {
            for (int sx = sx0; sx <= sx1; ++sx) {
              const uint8_t* p = src.bgra.data() + (static_cast<size_t>(sy) * static_cast<size_t>(src.w) + static_cast<size_t>(sx)) * 4;
              acc[0] += static_cast<float>(p[0]);
              acc[1] += static_cast<float>(p[1]);
              acc[2] += static_cast<float>(p[2]);
              acc[3] += static_cast<float>(p[3]);
            }
          }
          const float avgR = acc[2] / sampleCount / 255.0f * 2.0f - 1.0f;
          const float avgG = acc[1] / sampleCount / 255.0f * 2.0f - 1.0f;
          const float avgB = acc[0] / sampleCount / 255.0f * 2.0f - 1.0f;
          float nx = avgR, ny = avgG, nz = avgB;
          const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
          if (len > 1e-6f) {
            nx /= len; ny /= len; nz /= len;
          } else {
            nx = 0.0f; ny = 0.0f; nz = 1.0f;
          }
          out[0] = encodeByte(nz * 0.5f + 0.5f);  // B
          out[1] = encodeByte(ny * 0.5f + 0.5f);  // G
          out[2] = encodeByte(nx * 0.5f + 0.5f);  // R
          out[3] = encodeByte(acc[3] / sampleCount / 255.0f);
        } else {
          float acc[4] = {0.0f, 0.0f, 0.0f, 0.0f};
          for (int sy = sy0; sy <= sy1; ++sy) {
            for (int sx = sx0; sx <= sx1; ++sx) {
              const uint8_t* p = src.bgra.data() + (static_cast<size_t>(sy) * static_cast<size_t>(src.w) + static_cast<size_t>(sx)) * 4;
              acc[0] += static_cast<float>(p[0]);
              acc[1] += static_cast<float>(p[1]);
              acc[2] += static_cast<float>(p[2]);
              acc[3] += static_cast<float>(p[3]);
            }
          }
          for (int c = 0; c < 4; ++c) out[c] = encodeByte(acc[c] / sampleCount / 255.0f);
        }
      }
    }
    levels.push_back(std::move(dst));
  }
  return levels;
}

// ---------------------------------------------------------------- Sprint 29: procedural HDR environment map (CPU)
struct V3 {
  float x = 0.0f, y = 0.0f, z = 0.0f;
};
V3 operator+(const V3& a, const V3& b) { return V3{a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(const V3& a, const V3& b) { return V3{a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(const V3& a, const float s) { return V3{a.x * s, a.y * s, a.z * s}; }
V3 operator*(const V3& a, const V3& b) { return V3{a.x * b.x, a.y * b.y, a.z * b.z}; }
float vdot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 vcross(const V3& a, const V3& b) {
  return V3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
V3 vnorm(const V3& a) {
  const float len = std::sqrt(vdot(a, a));
  return len > 1e-8f ? V3{a.x / len, a.y / len, a.z / len} : V3{0.0f, 1.0f, 0.0f};
}
float clamp01(const float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
V3 vlerp(const V3& a, const V3& b, const float t) {
  return V3{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}
V3 toLinearVec(const Vec3& c) {
  const float kGamma = 2.2f;
  return V3{std::pow(std::max(c.x, 0.0f), kGamma), std::pow(std::max(c.y, 0.0f), kGamma),
            std::pow(std::max(c.z, 0.0f), kGamma)};
}
float radicalInverseVdC(uint32_t bits) {
  uint32_t v = bits;
  v = (v << 16u) | (v >> 16u);
  v = ((v & 0x55555555u) << 1u) | ((v & 0xAAAAAAAAu) >> 1u);
  v = ((v & 0x33333333u) << 2u) | ((v & 0xCCCCCCCCu) >> 2u);
  v = ((v & 0x0F0F0F0Fu) << 4u) | ((v & 0xF0F0F0F0u) >> 4u);
  v = ((v & 0x00FF00FFu) << 8u) | ((v & 0xFF00FF00u) >> 8u);
  return static_cast<float>(v) * 2.3283064365386963e-10f;
}
uint16_t floatToHalf(float value) {
  uint32_t x = 0;
  std::memcpy(&x, &value, sizeof(x));
  const uint32_t sign = (x >> 16) & 0x8000u;
  const uint32_t expBits = (x >> 23) & 0xFFu;
  uint32_t mant = x & 0x007FFFFFu;
  if (expBits == 0xFFu) return static_cast<uint16_t>(sign | 0x7C00u | (mant ? 0x200u : 0u));
  const int32_t exp = static_cast<int32_t>(expBits) - 127 + 15;
  if (exp <= 0) {
    if (exp < -10) return static_cast<uint16_t>(sign);
    mant |= 0x00800000u;
    const uint32_t shift = static_cast<uint32_t>(14 - exp);
    uint32_t h = mant >> shift;
    if (mant & (1u << (shift - 1u))) ++h;
    return static_cast<uint16_t>(sign | h);
  }
  if (exp >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
  uint32_t h = (static_cast<uint32_t>(exp) << 10) | (mant >> 13);
  if (mant & 0x1000u) ++h;
  return static_cast<uint16_t>(sign | h);
}
void pushHalfRgb(std::vector<uint16_t>& out, const V3& c) {
  out.push_back(floatToHalf(std::max(c.x, 0.0f)));
  out.push_back(floatToHalf(std::max(c.y, 0.0f)));
  out.push_back(floatToHalf(std::max(c.z, 0.0f)));
  out.push_back(floatToHalf(1.0f));
}
struct EnvSkyParams {
  V3 horizon;
  V3 zenith;
  V3 ambient;
  V3 sunDir;
  V3 sunColor;
  float sunIntensity = 0.0f;
};
EnvSkyParams makeEnvSkyParams(const RenderCfg& rc) {
  EnvSkyParams p;
  p.horizon = toLinearVec(rc.fogColor);
  p.zenith = V3{p.horizon.x * 2.0f + 0.004f, p.horizon.y * 2.0f + 0.012f, p.horizon.z * 2.0f + 0.040f};
  p.ambient = toLinearVec(rc.ambient);
  const float sl = std::sqrt(rc.sunDir.x * rc.sunDir.x + rc.sunDir.y * rc.sunDir.y + rc.sunDir.z * rc.sunDir.z);
  const float inv = sl > 1e-6f ? 1.0f / sl : 0.0f;
  p.sunDir = V3{rc.sunDir.x * inv, rc.sunDir.y * inv, rc.sunDir.z * inv};
  p.sunColor = V3{std::max(rc.sunColor.x, 0.0f), std::max(rc.sunColor.y, 0.0f), std::max(rc.sunColor.z, 0.0f)};
  p.sunIntensity = std::max(rc.sunIntensity, 0.0f);
  return p;
}
// Matches SkyPSMain's visible sky gradient (used as the base radiance of the generated environment).
V3 evalVisibleSky(const EnvSkyParams& p, const V3& dir) {
  const float up = clamp01(dir.y);
  const float t = std::sqrt(up);
  V3 sky = vlerp(p.horizon, p.zenith, t);
  const float sunDot = std::max(vdot(dir, p.sunDir), 0.0f);
  const float glow = std::pow(sunDot, 220.0f) * 1.2f + std::pow(sunDot, 10.0f) * 0.10f;
  sky = sky + V3{1.0f, 0.50f, 0.20f} * glow;
  const float blend = clamp01(dir.y * 12.0f + 0.15f);
  return vlerp(p.horizon, sky, blend);
}
// HDR environment radiance: visible sky + ambient floor (so metals never go black) + sun color/direction glow.
V3 evalEnvRadiance(const EnvSkyParams& p, const V3& dir) {
  V3 rad = evalVisibleSky(p, dir) * 1.5f;
  const float upFactor = clamp01(dir.y * 0.5f + 0.5f);
  rad = rad + p.ambient * (0.80f + 0.80f * upFactor) + V3{0.02f, 0.025f, 0.035f};
  const float sunDot = std::max(vdot(dir, p.sunDir), 0.0f);
  const float sunTerm = std::pow(sunDot, 200.0f) * 0.12f + std::pow(sunDot, 16.0f) * 0.025f;
  rad = rad + p.sunColor * (p.sunIntensity * sunTerm);
  return rad;
}
void cubeFaceDirection(int face, float u, float v, V3& out) {
  switch (face) {
    case 0: out = V3{1.0f, -v, -u}; break;   // +X
    case 1: out = V3{-1.0f, -v, u}; break;   // -X
    case 2: out = V3{u, 1.0f, v}; break;     // +Y
    case 3: out = V3{u, -1.0f, -v}; break;   // -Y
    case 4: out = V3{u, -v, 1.0f}; break;    // +Z
    default: out = V3{-u, -v, -1.0f}; break; // -Z
  }
  out = vnorm(out);
}
void tangentBasis(const V3& n, V3& t, V3& b) {
  const V3 axis = std::fabs(n.y) < 0.99f ? V3{0.0f, 1.0f, 0.0f} : V3{1.0f, 0.0f, 0.0f};
  t = vnorm(vcross(axis, n));
  b = vcross(n, t);
}
float ggxGeometrySchlick(float ndotv, float roughness) {
  const float r = roughness + 1.0f;
  const float k = (r * r) / 8.0f;
  return ndotv / std::max(ndotv * (1.0f - k) + k, 1e-5f);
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

D3D12_CPU_DESCRIPTOR_HANDLE SceneGpu::samplerCpu(UINT index) const {
  D3D12_CPU_DESCRIPTOR_HANDLE h = samplerHeap_->GetCPUDescriptorHandleForHeapStart();
  h.ptr += static_cast<SIZE_T>(index) * samplerInc_;
  return h;
}

D3D12_GPU_DESCRIPTOR_HANDLE SceneGpu::samplerGpu(UINT index) const {
  D3D12_GPU_DESCRIPTOR_HANDLE h = samplerHeap_->GetGPUDescriptorHandleForHeapStart();
  h.ptr += static_cast<UINT64>(index) * samplerInc_;
  return h;
}

D3D12_CPU_DESCRIPTOR_HANDLE SceneGpu::rtvCpu(UINT index) const {
  D3D12_CPU_DESCRIPTOR_HANDLE h = rtvHeap_->GetCPUDescriptorHandleForHeapStart();
  h.ptr += static_cast<SIZE_T>(index) * rtvInc_;
  return h;
}

D3D12_CPU_DESCRIPTOR_HANDLE SceneGpu::postSrvCpu(UINT index) const {
  D3D12_CPU_DESCRIPTOR_HANDLE h = postSrvHeap_->GetCPUDescriptorHandleForHeapStart();
  h.ptr += static_cast<SIZE_T>(index) * postSrvInc_;
  return h;
}

D3D12_GPU_DESCRIPTOR_HANDLE SceneGpu::postSrvGpu(UINT index) const {
  D3D12_GPU_DESCRIPTOR_HANDLE h = postSrvHeap_->GetGPUDescriptorHandleForHeapStart();
  h.ptr += static_cast<UINT64>(index) * postSrvInc_;
  return h;
}

D3D12_CPU_DESCRIPTOR_HANDLE SceneGpu::extraSrvCpu(UINT index) const {
  return srvCpu(kExtraSrvBase + index);
}

D3D12_GPU_DESCRIPTOR_HANDLE SceneGpu::extraSrvGpu(UINT index) const {
  return srvGpu(kExtraSrvBase + index);
}

uint64_t SceneGpu::environmentKey(const RenderCfg& rc) const {
  uint64_t h = 1469598103934665603ull;
  auto mix = [&](const float v) {
    h ^= static_cast<uint64_t>(floatBits(v));
    h *= 1099511628211ull;
  };
  auto mixVec = [&](const Vec3& v) { mix(v.x); mix(v.y); mix(v.z); };
  mixVec(rc.fogColor);
  mixVec(rc.ambient);
  mixVec(rc.sunDir);
  mixVec(rc.sunColor);
  mix(rc.sunIntensity);
  return h;
}

void SceneGpu::createBrdfLutCpu(std::vector<uint16_t>& out) const {
  out.clear();
  out.reserve(static_cast<size_t>(kBrdfLutSize) * kBrdfLutSize * 4);
  constexpr UINT kSamples = 64;
  for (UINT y = 0; y < kBrdfLutSize; ++y) {
    const float roughness = (static_cast<float>(y) + 0.5f) / static_cast<float>(kBrdfLutSize);
    const float a = roughness * roughness;
    const float a2 = a * a;
    for (UINT x = 0; x < kBrdfLutSize; ++x) {
      const float ndotv = std::max((static_cast<float>(x) + 0.5f) / static_cast<float>(kBrdfLutSize), 0.001f);
      const V3 V{std::sqrt(std::max(0.0f, 1.0f - ndotv * ndotv)), 0.0f, ndotv};
      float A = 0.0f;
      float B = 0.0f;
      for (UINT i = 0; i < kSamples; ++i) {
        const float xi1 = (static_cast<float>(i) + 0.5f) / static_cast<float>(kSamples);
        const float xi2 = radicalInverseVdC(i);
        const float cosTheta = std::min(1.0f, std::sqrt((1.0f - xi2) / std::max(1.0f + (a2 - 1.0f) * xi2, 1e-6f)));
        const float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta));
        const float phi = 6.28318530718f * xi1;
        const V3 H{sinTheta * std::cos(phi), sinTheta * std::sin(phi), cosTheta};
        const V3 L = vnorm(H * (2.0f * std::max(vdot(V, H), 0.0f)) - V);
        const float ndotl = std::max(L.z, 0.0f);
        const float ndoth = std::max(H.z, 0.0f);
        const float vdoth = std::max(vdot(V, H), 0.0f);
        if (ndotl > 0.0f && ndoth > 0.0f) {
          const float G = ggxGeometrySchlick(ndotv, roughness) * ggxGeometrySchlick(ndotl, roughness);
          const float Gvis = G * vdoth / std::max(ndoth * ndotv, 1e-5f);
          const float Fc = std::pow(1.0f - vdoth, 5.0f);
          A += (1.0f - Fc) * Gvis;
          B += Fc * Gvis;
        }
      }
      out.push_back(floatToHalf(A / static_cast<float>(kSamples)));
      out.push_back(floatToHalf(B / static_cast<float>(kSamples)));
      out.push_back(floatToHalf(0.0f));
      out.push_back(floatToHalf(1.0f));
    }
  }
}

void SceneGpu::buildEnvironmentCpu(const RenderCfg& rc) {
  const auto t0 = std::chrono::steady_clock::now();
  const EnvSkyParams p = makeEnvSkyParams(rc);
  envCpuData_.clear();
  irrCpuData_.clear();
  envCpuData_.reserve(static_cast<size_t>(kEnvCubeSize) * kEnvCubeSize * 4 * 2);
  constexpr UINT kSpecSamples = 32;
  for (int face = 0; face < 6; ++face) {
    for (UINT mip = 0; mip < kEnvCubeLevels; ++mip) {
      const UINT size = kEnvCubeSize >> mip;
      const float roughness =
          mip == 0 ? 0.0f : static_cast<float>(mip) / static_cast<float>(kEnvCubeLevels - 1);
      for (UINT y = 0; y < size; ++y) {
        for (UINT x = 0; x < size; ++x) {
          const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(size) * 2.0f - 1.0f;
          const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(size) * 2.0f - 1.0f;
          V3 R;
          cubeFaceDirection(face, u, v, R);
          V3 color = evalEnvRadiance(p, R);
          if (mip > 0) {
            const V3 N = R;
            V3 T, B;
            tangentBasis(N, T, B);
            const float a = roughness * roughness;
            const float a2 = a * a;
            V3 acc{};
            float wsum = 0.0f;
            for (UINT i = 0; i < kSpecSamples; ++i) {
              const float xi1 = (static_cast<float>(i) + 0.5f) / static_cast<float>(kSpecSamples);
              const float xi2 = radicalInverseVdC(i);
              const float cosTheta =
                  std::min(1.0f, std::sqrt((1.0f - xi2) / std::max(1.0f + (a2 - 1.0f) * xi2, 1e-6f)));
              const float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta));
              const float phi = 6.28318530718f * xi1;
              const V3 Hlocal{sinTheta * std::cos(phi), sinTheta * std::sin(phi), cosTheta};
              const V3 H = vnorm(T * Hlocal.x + B * Hlocal.y + N * Hlocal.z);
              const float vdotH = std::max(vdot(N, H), 0.0f);
              const V3 L = vnorm(H * (2.0f * vdotH) - N);
              const float ndotl = std::max(vdot(N, L), 0.0f);
              if (ndotl > 0.0f) {
                acc = acc + evalEnvRadiance(p, L) * ndotl;
                wsum += ndotl;
              }
            }
            if (wsum > 1e-6f) color = acc * (1.0f / wsum);
          }
          pushHalfRgb(envCpuData_, color);
        }
      }
    }
  }
  constexpr UINT kIrrSamples = 64;
  for (int face = 0; face < 6; ++face) {
    for (UINT y = 0; y < kIrrCubeSize; ++y) {
      for (UINT x = 0; x < kIrrCubeSize; ++x) {
        const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(kIrrCubeSize) * 2.0f - 1.0f;
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(kIrrCubeSize) * 2.0f - 1.0f;
        V3 N;
        cubeFaceDirection(face, u, v, N);
        V3 T, B;
        tangentBasis(N, T, B);
        V3 acc{};
        for (UINT i = 0; i < kIrrSamples; ++i) {
          const float xi1 = (static_cast<float>(i) + 0.5f) / static_cast<float>(kIrrSamples);
          const float xi2 = radicalInverseVdC(i);
          const float r = std::sqrt(xi1);
          const float phi = 6.28318530718f * xi2;
          const float z = std::sqrt(std::max(0.0f, 1.0f - xi1));
          const V3 dir = vnorm(T * (r * std::cos(phi)) + B * (r * std::sin(phi)) + N * z);
          acc = acc + evalEnvRadiance(p, dir);
        }
        pushHalfRgb(irrCpuData_, acc * (1.0f / static_cast<float>(kIrrSamples)));
      }
    }
  }
  lastEnvironmentBuildMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

bool SceneGpu::uploadRgba16fTexture(UINT width, UINT height, UINT arraySize, UINT mipLevels,
                                    const std::vector<uint16_t>& data, ComPtr<ID3D12Resource>& out) {
  if (!device_ || !uploadAlloc_ || !uploadCmd_ || !queue_) return false;
  D3D12_RESOURCE_DESC td = tex2dDesc(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE);
  td.DepthOrArraySize = static_cast<UINT16>(std::max(1u, arraySize));
  td.MipLevels = static_cast<UINT16>(std::max(1u, mipLevels));
  const UINT subCount = static_cast<UINT>(td.DepthOrArraySize) * static_cast<UINT>(td.MipLevels);
  std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(subCount);
  std::vector<UINT> numRows(subCount, 0);
  std::vector<UINT64> rowSizes(subCount, 0);
  UINT64 uploadSize = 0;
  device_->GetCopyableFootprints(&td, 0, subCount, 0, footprints.data(), numRows.data(), rowSizes.data(), &uploadSize);
  if (uploadSize == 0) return false;
  size_t expectedHalves = 0;
  for (UINT s = 0; s < subCount; ++s) {
    expectedHalves += static_cast<size_t>(footprints[s].Footprint.Width) * footprints[s].Footprint.Height * 4;
  }
  if (data.size() < expectedHalves) return false;
  const D3D12_HEAP_PROPERTIES uploadHeap = heapProps(D3D12_HEAP_TYPE_UPLOAD);
  ComPtr<ID3D12Resource> staging;
  D3D12_RESOURCE_DESC bd = bufferDesc(uploadSize);
  if (FAILED(device_->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ,
                                              nullptr, IID_PPV_ARGS(staging.GetAddressOf())))) {
    return false;
  }
  uint8_t* dst = nullptr;
  D3D12_RANGE noRead{0, 0};
  if (FAILED(staging->Map(0, &noRead, reinterpret_cast<void**>(&dst)))) return false;
  size_t cursor = 0;
  const uint8_t* src = reinterpret_cast<const uint8_t*>(data.data());
  for (UINT s = 0; s < subCount; ++s) {
    const UINT wS = footprints[s].Footprint.Width;
    const UINT hS = footprints[s].Footprint.Height;
    const size_t srcRowBytes = static_cast<size_t>(wS) * 4 * sizeof(uint16_t);
    for (UINT y = 0; y < hS; ++y) {
      std::memcpy(dst + footprints[s].Offset + static_cast<size_t>(y) * footprints[s].Footprint.RowPitch,
                  src + (cursor + static_cast<size_t>(y) * wS * 4) * sizeof(uint16_t), srcRowBytes);
    }
    cursor += static_cast<size_t>(wS) * hS * 4;
  }
  staging->Unmap(0, nullptr);
  const D3D12_HEAP_PROPERTIES defaultHeap = heapProps(D3D12_HEAP_TYPE_DEFAULT);
  ComPtr<ID3D12Resource> tex;
  if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST,
                                              nullptr, IID_PPV_ARGS(tex.GetAddressOf())))) {
    return false;
  }
  if (FAILED(uploadAlloc_->Reset()) || FAILED(uploadCmd_->Reset(uploadAlloc_.Get(), nullptr))) return false;
  for (UINT s = 0; s < subCount; ++s) {
    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
    srcLoc.pResource = staging.Get();
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    srcLoc.PlacedFootprint = footprints[s];
    srcLoc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
    dstLoc.pResource = tex.Get();
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dstLoc.SubresourceIndex = s;
    uploadCmd_->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
  }
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.pResource = tex.Get();
  barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
  barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  uploadCmd_->ResourceBarrier(1, &barrier);
  if (FAILED(uploadCmd_->Close())) return false;
  runUploadCommands();
  out = tex;
  return true;
}

void SceneGpu::updateEnvironmentDescriptors(UINT slot) {
  const UINT base = slot * kExtraSrvPerSlot;
  D3D12_SHADER_RESOURCE_VIEW_DESC cube{};
  cube.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  cube.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
  cube.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  cube.TextureCube.MostDetailedMip = 0;
  cube.TextureCube.MipLevels = envSlotMips_[slot];
  cube.TextureCube.ResourceMinLODClamp = 0.0f;
  device_->CreateShaderResourceView(envCube_[slot].Get(), &cube, extraSrvCpu(base + 0));
  cube.TextureCube.MipLevels = 1;
  device_->CreateShaderResourceView(irrCube_[slot].Get(), &cube, extraSrvCpu(base + 1));
  D3D12_SHADER_RESOURCE_VIEW_DESC tex{};
  tex.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  tex.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  tex.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  tex.Texture2D.MipLevels = 1;
  device_->CreateShaderResourceView(brdfLut_.Get(), &tex, extraSrvCpu(base + 2));
}

void SceneGpu::createEnvironmentDefaults() {
  std::vector<uint16_t> brdf;
  createBrdfLutCpu(brdf);
  if (!uploadRgba16fTexture(kBrdfLutSize, kBrdfLutSize, 1, 1, brdf, brdfLut_)) {
    throw std::runtime_error("SceneGpu create BRDF LUT failed");
  }
  std::vector<uint16_t> tiny(static_cast<size_t>(6) * 4, 0);
  for (UINT slot = 0; slot < kFrameSlots; ++slot) {
    if (!uploadRgba16fTexture(1, 1, 6, 1, tiny, envCube_[slot])) {
      throw std::runtime_error("SceneGpu create placeholder env cube failed");
    }
    if (!uploadRgba16fTexture(1, 1, 6, 1, tiny, irrCube_[slot])) {
      throw std::runtime_error("SceneGpu create placeholder irradiance cube failed");
    }
    updateEnvironmentDescriptors(slot);
  }
}

void SceneGpu::ensureEnvironmentMap(UINT slot, const RenderCfg& rc) {
  if (!rc.environmentMap) return;
  const uint64_t key = environmentKey(rc);
  if (envSlotValid_[slot] && envSlotKey_[slot] == key) return;
  if (!envCpuValid_ || envCpuKey_ != key) {
    buildEnvironmentCpu(rc);
    envCpuKey_ = key;
    envCpuValid_ = true;
    ++environmentBuildCount_;
  }
  ComPtr<ID3D12Resource> newEnv;
  ComPtr<ID3D12Resource> newIrr;
  try {
    if (!uploadRgba16fTexture(kEnvCubeSize, kEnvCubeSize, 6, kEnvCubeLevels, envCpuData_, newEnv)) return;
    if (!uploadRgba16fTexture(kIrrCubeSize, kIrrCubeSize, 6, 1, irrCpuData_, newIrr)) return;
  } catch (const std::exception& e) {
    addAssetMessage(std::string("environment map upload failed: ") + e.what());
    return;
  }
  if (envCube_[slot]) retiredEnv_.push_back(RetiredEnv{envCube_[slot], retireFenceHint_});
  if (irrCube_[slot]) retiredEnv_.push_back(RetiredEnv{irrCube_[slot], retireFenceHint_});
  envCube_[slot] = newEnv;
  irrCube_[slot] = newIrr;
  envSlotMips_[slot] = kEnvCubeLevels;
  envSlotKey_[slot] = key;
  envSlotValid_[slot] = true;
  ++environmentUploadCount_;
  updateEnvironmentDescriptors(slot);
}

bool SceneGpu::createSkinnedVb(UINT64 bytes, SkinnedVb& out) {
  const D3D12_HEAP_PROPERTIES uploadHeap = heapProps(D3D12_HEAP_TYPE_UPLOAD);
  const D3D12_RESOURCE_DESC desc = bufferDesc(bytes);
  SkinnedVb vb;
  if (FAILED(device_->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ,
                                              nullptr, IID_PPV_ARGS(vb.buf.GetAddressOf()))))
    return false;
  void* ptr = nullptr;
  const D3D12_RANGE noRead{0, 0};
  if (FAILED(vb.buf->Map(0, &noRead, &ptr))) return false;
  vb.mapped = static_cast<uint8_t*>(ptr);
  vb.capacity = bytes;
  out = vb;
  return true;
}

// Grows the slot's vertex buffer so `bytes` fit. On failure the old buffer stays and record() skips what does not fit.
void SceneGpu::ensureSkinnedVbCapacity(UINT slot, UINT64 bytes) {
  SkinnedVb& vb = skinnedVb_[slot];
  if (bytes <= vb.capacity || vb.capacity >= kSkinnedVbMaxBytes) return;
  UINT64 newCapacity = vb.capacity;
  while (newCapacity < bytes && newCapacity < kSkinnedVbMaxBytes) newCapacity *= 2;
  SkinnedVb grown;
  if (!createSkinnedVb(newCapacity, grown)) return;
  retiredEnv_.push_back(RetiredEnv{vb.buf, retireFenceHint_});  // released after the GPU has finished with it
  vb = grown;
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
  if (instanceMapped_ && instanceBuffer_) {
    instanceBuffer_->Unmap(0, nullptr);
    instanceMapped_ = nullptr;
  }
  instanceBuffer_.Reset();
  if (lightMapped_ && lightBuffer_) {
    lightBuffer_->Unmap(0, nullptr);
    lightMapped_ = nullptr;
  }
  if (lightTileMapped_ && lightTileBuffer_) {
    lightTileBuffer_->Unmap(0, nullptr);
    lightTileMapped_ = nullptr;
  }
  if (lightIndexMapped_ && lightIndexBuffer_) {
    lightIndexBuffer_->Unmap(0, nullptr);
    lightIndexMapped_ = nullptr;
  }
  lightBuffer_.Reset();
  lightTileBuffer_.Reset();
  lightIndexBuffer_.Reset();
  lastActiveLights_ = 0;
  lastLightTileRefs_ = 0;
  lastLightTileMax_ = 0;
  lastLightTileOverflowTiles_ = 0;
  lastLightTileOverflowCandidates_ = 0;
  lastLightFallback_ = false;
  for (SkinnedVb& vb : skinnedVb_) {
    if (vb.mapped && vb.buf) vb.buf->Unmap(0, nullptr);
    vb = SkinnedVb{};
  }
  for (int i = 0; i < 4; ++i) {
    skinOutBuf_[i].Reset();
    skinOutState_[i] = D3D12_RESOURCE_STATE_COMMON;
  }
  if (skinPaletteMapped_ && skinPaletteBuf_) {
    skinPaletteBuf_->Unmap(0, nullptr);
    skinPaletteMapped_ = nullptr;
  }
  skinPaletteBuf_.Reset();
  skinComputePso_.Reset();
  psoSkin_.Reset();
  shadowSkinPso_.Reset();
  depthPrepassSkinPso_.Reset();
  skinRootSig_.Reset();
  lastSkinnedChars_ = 0;
  lastGpuSkinDispatches_ = 0;
  lastSkinVertexCapSkips_ = 0;
  lastSkinBoneCapSkips_ = 0;
  lastSkinPrepareCpuMs_ = 0.0;
  lastSkinDispatchRecordMs_ = 0.0;
  hasSkinnedModels_ = false;
  skinnedDraws_.clear();
  warnedClipKeys_.clear();
  mainInstanceScratch_.clear();
  shadowInstanceScratch_.clear();
  spriteInstanceScratch_.clear();
  instanceCompactScratch_.clear();
  instanceOwnerScratch_.clear();
  cullingEnabled_ = true;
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
  retiredEnv_.clear();
  for (int i = 0; i < 4; ++i) {
    envCube_[i].Reset();
    irrCube_[i].Reset();
    envSlotKey_[i] = 0;
    envSlotValid_[i] = false;
    envSlotMips_[i] = 1;
  }
  brdfLut_.Reset();
  envCpuData_.clear();
  irrCpuData_.clear();
  envCpuKey_ = 0;
  envCpuValid_ = false;
  environmentBuildCount_ = 0;
  environmentUploadCount_ = 0;
  lastEnvironmentBuildMs_ = 0.0;
  retireFenceHint_ = 0;
  uploadBatch_ = false;
  batchHasCommands_ = false;
  batchStaging_.clear();
  textureReloadCount_ = 0;
  modelReloadCount_ = 0;
  lastPreloadMs_ = 0.0;
  lastPreloadMipMs_ = 0.0;
  totalMipGenMs_ = 0.0;
  mipTextureCount_ = 0;
  pso_.Reset();
  skyPso_.Reset();
  bloomPrefilterPso_.Reset();
  bloomDownPso_.Reset();
  bloomUpPso_.Reset();
  tonemapPso_.Reset();
  fxaaPso_.Reset();
  autoExposurePso_.Reset();
  particlePso_.Reset();
  transparentPso_.Reset();
  shadowPso_.Reset();
  depthPrepassPso_.Reset();
  ssaoPso_.Reset();
  aoBlurHPso_.Reset();
  aoBlurVPso_.Reset();
  rootSig_.Reset();
  postRootSig_.Reset();
  shadowMap_.Reset();
  for (UINT i = 0; i < kExposureTexCount; ++i) {
    exposureTex_[i].Reset();
    exposureState_[i] = D3D12_RESOURCE_STATE_COMMON;
  }
  exposureIndex_ = 0;
  exposureHistoryValid_ = false;
  releaseResolutionTargets();
  hasViewportSrv_ = false;
  postSrvHeap_.Reset();
  samplerHeap_.Reset();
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
  const auto start = std::chrono::steady_clock::now();
  const double mipBefore = totalMipGenMs_;
  beginUploadBatch();
  try {
    for (const EntityDef& e : scene.entities) {
      if (e.textureId >= 0) ensureTextureId(e.textureId, kDefaultWhiteSrv, nullptr, TextureKind::BaseColor);
      if (e.normalTextureId >= 0) ensureTextureId(e.normalTextureId, flatNormalSrv_, nullptr, TextureKind::Normal);
      if (e.ormTextureId >= 0) ensureTextureId(e.ormTextureId, defaultOrmSrv_, nullptr, TextureKind::Orm);
      if (e.emitter && e.emitTextureId >= 0)
        ensureTextureId(e.emitTextureId, kDefaultWhiteSrv, nullptr, TextureKind::BaseColor);
      if (e.modelId >= 0) ensureModelId(e.modelId);
    }
  } catch (...) {
    // Close the partially recorded batch before propagating.
    try { endUploadBatch(); } catch (...) {}
    throw;
  }
  endUploadBatch();
  lastPreloadMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  lastPreloadMipMs_ = totalMipGenMs_ - mipBefore;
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
  for (size_t i = 0; i < retiredEnv_.size();) {
    if (retiredEnv_[i].retireFence <= completedFenceValue) {
      retiredEnv_.erase(retiredEnv_.begin() + static_cast<std::ptrdiff_t>(i));
    } else {
      ++i;
    }
  }
}

UINT SceneGpu::srvSlotsInUse() const {
  const UINT high = nextSrvIndex_ > kDynamicSrvStart ? nextSrvIndex_ - kDynamicSrvStart : 0;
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

UINT SceneGpu::uploadTextureFromBgra(const std::vector<uint8_t>& pixels, int w, int h, bool* outCreated, TextureKind kind) {
  if (outCreated) *outCreated = false;
  if (w <= 0 || h <= 0) return kDefaultWhiteSrv;
  const UINT srvIndex = allocSrvIndex();
  if (srvIndex == 0) return kDefaultWhiteSrv;
  auto fail = [&]() -> UINT {
    freeSrvIndices_.push_back(srvIndex);
    return kDefaultWhiteSrv;
  };

  // Sprint 25: generate every mip level on the CPU so base color can be filtered in linear space,
  // normal maps re-normalized and ORM channels averaged without GPU compute shaders.
  const auto mipStart = std::chrono::steady_clock::now();
  std::vector<MipLevelImage> mips = buildMipChain(pixels, w, h, kind);
  totalMipGenMs_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - mipStart).count();
  if (mips.empty()) return fail();
  // Count only textures that actually got extra mip levels (the 1x1 fallbacks have just a base level).
  if (mips.size() > 1) ++mipTextureCount_;
  const UINT mipCount = static_cast<UINT>(mips.size());

  D3D12_RESOURCE_DESC texDesc = tex2dDesc(static_cast<UINT64>(w), static_cast<UINT64>(h), DXGI_FORMAT_B8G8R8A8_UNORM,
                                          D3D12_RESOURCE_FLAG_NONE);
  texDesc.MipLevels = static_cast<UINT16>(mipCount);
  std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(mipCount);
  std::vector<UINT> numRows(mipCount, 0);
  std::vector<UINT64> rowSizes(mipCount, 0);
  UINT64 uploadSize = 0;
  device_->GetCopyableFootprints(&texDesc, 0, mipCount, 0, footprints.data(), numRows.data(), rowSizes.data(), &uploadSize);

  D3D12_HEAP_PROPERTIES uploadHeap = heapProps(D3D12_HEAP_TYPE_UPLOAD);
  ComPtr<ID3D12Resource> upload;
  if (uploadSize == 0) return fail();
  D3D12_RESOURCE_DESC bufDesc = bufferDesc(uploadSize);
  if (FAILED(device_->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bufDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
                                              nullptr, IID_PPV_ARGS(upload.GetAddressOf())))) {
    return fail();
  }
  uint8_t* dst = nullptr;
  D3D12_RANGE noRead{0, 0};
  if (FAILED(upload->Map(0, &noRead, reinterpret_cast<void**>(&dst)))) return fail();
  for (UINT level = 0; level < mipCount; ++level) {
    const MipLevelImage& mip = mips[level];
    const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& fp = footprints[level];
    const UINT srcRowBytes = static_cast<UINT>(mip.w) * 4u;
    for (int y = 0; y < mip.h; ++y) {
      std::memcpy(dst + fp.Offset + static_cast<size_t>(y) * fp.Footprint.RowPitch,
                  mip.bgra.data() + static_cast<size_t>(y) * srcRowBytes, srcRowBytes);
    }
  }
  upload->Unmap(0, nullptr);

  const D3D12_HEAP_PROPERTIES defaultHeap = heapProps(D3D12_HEAP_TYPE_DEFAULT);
  ComPtr<ID3D12Resource> tex;
  if (FAILED(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &texDesc, D3D12_RESOURCE_STATE_COPY_DEST,
                                              nullptr, IID_PPV_ARGS(tex.GetAddressOf())))) {
    return fail();
  }
  if (!uploadBatch_) {
    if (FAILED(uploadAlloc_->Reset()) || FAILED(uploadCmd_->Reset(uploadAlloc_.Get(), nullptr))) return fail();
  }
  for (UINT level = 0; level < mipCount; ++level) {
    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
    srcLoc.pResource = upload.Get();
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    srcLoc.PlacedFootprint = footprints[level];
    srcLoc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
    dstLoc.pResource = tex.Get();
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dstLoc.SubresourceIndex = level;
    uploadCmd_->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
  }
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
  srv.Texture2D.MipLevels = mipCount;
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

UINT SceneGpu::ensureTexture(const std::string& relPath, UINT fallbackSrv, bool* outOk, double* outNextCheck,
                             TextureKind kind) {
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
        const bool hadResource = textures_[i].res != nullptr;
        const UINT oldSrv = textures_[i].srvIndex;
        retireTextureEntry(textures_[i]);
        textures_.erase(textures_.begin() + static_cast<std::ptrdiff_t>(i));
        if (hadResource) {
          for (auto& kv : texIdCache_) {
            if (kv.second.srv == oldSrv) kv.second.valid = false;
          }
        }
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
  const UINT srv = uploadTextureFromBgra(pixels, w, h, &created, kind);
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

UINT SceneGpu::ensureTextureId(int id, UINT fallbackSrv, bool* outOk, TextureKind kind) {
  if (outOk) *outOk = false;
  if (id < 0) return fallbackSrv;
  const uint64_t key = texCacheKey(id, fallbackSrv, kind);
  const double nowSec = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  auto it = texIdCache_.find(key);
  if (it != texIdCache_.end() && it->second.valid && it->second.nextCheck > nowSec) {
    if (outOk) *outOk = it->second.ok;
    return it->second.srv;
  }
  bool ok = false;
  double nextCheck = nowSec + 0.5;
  const UINT srv = ensureTexture(textureAssetPath(id), fallbackSrv, &ok, &nextCheck, kind);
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
  if (it != modelIdCache_.end() && it->second.valid && it->second.nextCheck > nowSec) {
    const int idx = it->second.index;
    // A reload triggered by another route retires the old ModelEntry; never hand out an empty slot.
    if (idx < 0 || (static_cast<size_t>(idx) < models_.size() && models_[static_cast<size_t>(idx)])) return idx;
  }
  double nextCheck = nowSec + 0.5;
  const int index = ensureModel(modelAssetPath(id), &nextCheck);
  ModelIdCache& c = modelIdCache_[id];
  c.index = index;
  c.valid = true;
  c.nextCheck = nextCheck;
  return index;
}

UINT SceneGpu::cachedTextureId(int id, UINT fallbackSrv, bool* outOk, TextureKind kind) const {
  if (outOk) *outOk = false;
  if (id < 0) return fallbackSrv;
  const uint64_t key = texCacheKey(id, fallbackSrv, kind);
  const auto it = texIdCache_.find(key);
  if (it == texIdCache_.end() || !it->second.valid) return fallbackSrv;
  if (outOk) *outOk = it->second.ok;
  return it->second.srv;
}

int SceneGpu::cachedModelId(int id) const {
  if (id < 0) return -1;
  const auto it = modelIdCache_.find(id);
  if (it == modelIdCache_.end() || !it->second.valid) return -1;
  const int idx = it->second.index;
  if (idx < 0) return -1;
  if (static_cast<size_t>(idx) >= models_.size() || !models_[static_cast<size_t>(idx)]) return -1;
  return idx;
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
    const int oldIndex = found->second;
    retireModelEntry(std::move(models_[static_cast<size_t>(oldIndex)]));
    retireModelTextures(relPath);
    for (auto& kv : modelIdCache_) {
      if (kv.second.index == oldIndex) kv.second.valid = false;
    }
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
  // Sprint 32: keep skeleton / clip data for CPU skinning (static models leave them empty).
  entry->nodes = std::move(gm.nodes);
  entry->skins = std::move(gm.skins);
  entry->animations = std::move(gm.animations);

  // Textures referenced by the glTF materials (embedded in GLB or external image files).
  // Classify each image by how the primitives use it so mip generation picks the right filter.
  std::vector<TextureKind> texKinds(gm.textures.size(), TextureKind::BaseColor);
  {
    std::vector<bool> usedNormal(gm.textures.size(), false);
    std::vector<bool> usedOrm(gm.textures.size(), false);
    for (const GltfPrimitive& gp : gm.primitives) {
      if (gp.normalTextureIndex >= 0 && gp.normalTextureIndex < static_cast<int>(gm.textures.size()))
        usedNormal[static_cast<size_t>(gp.normalTextureIndex)] = true;
      if (gp.ormTextureIndex >= 0 && gp.ormTextureIndex < static_cast<int>(gm.textures.size()))
        usedOrm[static_cast<size_t>(gp.ormTextureIndex)] = true;
    }
    for (size_t i = 0; i < gm.textures.size(); ++i) {
      if (usedNormal[i]) texKinds[i] = TextureKind::Normal;
      else if (usedOrm[i]) texKinds[i] = TextureKind::Orm;
    }
  }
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
      const UINT srv = uploadTextureFromBgra(pixels, w, h, &created, texKinds[i]);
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
    if (!gp.skin.empty() && gp.skin.size() == gp.vertices.size()) {
      part.skinned = true;
      part.cpuVertices = gp.vertices;
      part.cpuSkin = gp.skin;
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
    mi.primitive = gi.primitive;
    mi.node = gi.node;
    // Sprint 32: skinned instances use the skin's joint palette in model space (identity matrix).
    if (gi.skin >= 0 && static_cast<size_t>(gi.skin) < entry->skins.size() &&
        entry->parts[static_cast<size_t>(partIndex)].skinned) {
      mi.skin = gi.skin;
      entry->hasSkin = true;
    }
    std::memcpy(&mi.matrix, gi.matrix.data(), 16 * sizeof(float));
    // Sprint 24: transform the primitive's local bounding sphere into model space.
    const GltfPrimitive& gp = gm.primitives[static_cast<size_t>(gi.primitive)];
    const XMMATRIX im = XMLoadFloat4x4(&mi.matrix);
    const XMVECTOR bc = XMVector3Transform(
        XMVectorSet(gp.boundCenter[0], gp.boundCenter[1], gp.boundCenter[2], 1.0f), im);
    mi.boundCenter[0] = XMVectorGetX(bc);
    mi.boundCenter[1] = XMVectorGetY(bc);
    mi.boundCenter[2] = XMVectorGetZ(bc);
    float frob2 = 0.0f;
    for (int r = 0; r < 3; ++r)
      for (int c = 0; c < 3; ++c) frob2 += mi.matrix.m[r][c] * mi.matrix.m[r][c];
    mi.boundRadius = gp.boundRadius * std::sqrt(frob2);
    entry->instances.push_back(mi);
  }
  if (entry->hasSkin) {
    try {
      buildSkinnedModelData(*entry, gm);
    } catch (const std::exception& e) {
      return markFailed(std::string("skinned data: ") + e.what());
    }
    if (!entry->hasSkin) {
      // No usable skinned pieces (e.g. empty/degenerate skin): drop skin flag so it draws as a static model.
      entry->hasSkin = false;
    } else {
      hasSkinnedModels_ = true;
    }
  }
  const int idx = static_cast<int>(models_.size());
  models_.push_back(std::move(entry));
  modelIndex_[relPath] = idx;
  return idx;
}

void SceneGpu::setAutoExposureDt(float seconds) {
  autoExposureDt_ = std::isfinite(seconds) ? std::clamp(seconds, 0.0f, kAutoExposureMaxDt) : kAutoExposureFixedDt;
}

void SceneGpu::swapWith(SceneGpu& other) noexcept {
  using std::swap;
  swap(batchStaging_, other.batchStaging_);
  swap(batchHasCommands_, other.batchHasCommands_);
  swap(uploadBatch_, other.uploadBatch_);
  swap(width_, other.width_);
  swap(height_, other.height_);
  swap(renderWidth_, other.renderWidth_);
  swap(renderHeight_, other.renderHeight_);
  swap(internalResolutionPercent_, other.internalResolutionPercent_);
  swap(requestedMsaa_, other.requestedMsaa_);
  swap(shadowSize_, other.shadowSize_);
  swap(shadowCascades_, other.shadowCascades_);
  swap(bloomLevels_, other.bloomLevels_);
  swap(hasViewportSrv_, other.hasViewportSrv_);
  swap(viewportSrvCpu_, other.viewportSrvCpu_);
  swap(resolutionCreates_, other.resolutionCreates_);
  swap(resolutionReleases_, other.resolutionReleases_);
  swap(resizeCount_, other.resizeCount_);
  swap(lastResizeMs_, other.lastResizeMs_);
  swap(device_, other.device_);
  swap(queue_, other.queue_);
  swap(offscreen_, other.offscreen_);
  swap(sceneColor_, other.sceneColor_);
  swap(sceneColorMsaa_, other.sceneColorMsaa_);
  swap(ldrTarget_, other.ldrTarget_);
  for (UINT i = 0; i < kBloomMips; ++i) {
    swap(bloomMips_[i], other.bloomMips_[i]);
    swap(bloomState_[i], other.bloomState_[i]);
  }
  swap(ldrState_, other.ldrState_);
  for (UINT i = 0; i < kExposureTexCount; ++i) {
    swap(exposureTex_[i], other.exposureTex_[i]);
    swap(exposureState_[i], other.exposureState_[i]);
  }
  swap(exposureIndex_, other.exposureIndex_);
  swap(exposureHistoryValid_, other.exposureHistoryValid_);
  swap(depth_, other.depth_);
  swap(depthLinear_, other.depthLinear_);
  swap(aoTarget_, other.aoTarget_);
  swap(aoBlurTarget_, other.aoBlurTarget_);
  swap(shadowMap_, other.shadowMap_);
  swap(rtvHeap_, other.rtvHeap_);
  swap(dsvHeap_, other.dsvHeap_);
  swap(srvHeap_, other.srvHeap_);
  swap(postSrvHeap_, other.postSrvHeap_);
  swap(samplerHeap_, other.samplerHeap_);
  swap(srvInc_, other.srvInc_);
  swap(postSrvInc_, other.postSrvInc_);
  swap(samplerInc_, other.samplerInc_);
  swap(dsvInc_, other.dsvInc_);
  swap(rtvInc_, other.rtvInc_);
  swap(msaaSamples_, other.msaaSamples_);
  swap(rootSig_, other.rootSig_);
  swap(postRootSig_, other.postRootSig_);
  swap(pso_, other.pso_);
  swap(skyPso_, other.skyPso_);
  swap(bloomPrefilterPso_, other.bloomPrefilterPso_);
  swap(bloomDownPso_, other.bloomDownPso_);
  swap(bloomUpPso_, other.bloomUpPso_);
  swap(tonemapPso_, other.tonemapPso_);
  swap(fxaaPso_, other.fxaaPso_);
  swap(autoExposurePso_, other.autoExposurePso_);
  swap(particlePso_, other.particlePso_);
  swap(transparentPso_, other.transparentPso_);
  swap(shadowPso_, other.shadowPso_);
  swap(depthPrepassPso_, other.depthPrepassPso_);
  swap(ssaoPso_, other.ssaoPso_);
  swap(aoBlurHPso_, other.aoBlurHPso_);
  swap(aoBlurVPso_, other.aoBlurVPso_);
  for (int i = 0; i < 4; ++i) {
    swap(meshes_[i], other.meshes_[i]);
    swap(envCube_[i], other.envCube_[i]);
    swap(irrCube_[i], other.irrCube_[i]);
    swap(envSlotKey_[i], other.envSlotKey_[i]);
    swap(envSlotValid_[i], other.envSlotValid_[i]);
    swap(envSlotMips_[i], other.envSlotMips_[i]);
  }
  swap(brdfLut_, other.brdfLut_);
  swap(envCpuData_, other.envCpuData_);
  swap(irrCpuData_, other.irrCpuData_);
  swap(envCpuKey_, other.envCpuKey_);
  swap(envCpuValid_, other.envCpuValid_);
  swap(retiredEnv_, other.retiredEnv_);
  swap(environmentBuildCount_, other.environmentBuildCount_);
  swap(environmentUploadCount_, other.environmentUploadCount_);
  swap(lastEnvironmentBuildMs_, other.lastEnvironmentBuildMs_);
  swap(frameCB_, other.frameCB_);
  swap(frameCbMapped_, other.frameCbMapped_);
  swap(frameSlot_, other.frameSlot_);
  swap(instanceBuffer_, other.instanceBuffer_);
  swap(instanceMapped_, other.instanceMapped_);
  swap(lightBuffer_, other.lightBuffer_);
  swap(lightTileBuffer_, other.lightTileBuffer_);
  swap(lightIndexBuffer_, other.lightIndexBuffer_);
  swap(lightMapped_, other.lightMapped_);
  swap(lightTileMapped_, other.lightTileMapped_);
  swap(lightIndexMapped_, other.lightIndexMapped_);
  swap(lastActiveLights_, other.lastActiveLights_);
  swap(lastLightTileRefs_, other.lastLightTileRefs_);
  swap(lastLightTileMax_, other.lastLightTileMax_);
  swap(lastLightTileOverflowTiles_, other.lastLightTileOverflowTiles_);
  swap(lastLightTileOverflowCandidates_, other.lastLightTileOverflowCandidates_);
  swap(lastLightFallback_, other.lastLightFallback_);
  for (int i = 0; i < 4; ++i) {
    swap(skinnedVb_[i], other.skinnedVb_[i]);
    swap(skinOutBuf_[i], other.skinOutBuf_[i]);
    swap(skinOutState_[i], other.skinOutState_[i]);
  }
  swap(skinPaletteBuf_, other.skinPaletteBuf_);
  swap(skinPaletteMapped_, other.skinPaletteMapped_);
  swap(skinComputePso_, other.skinComputePso_);
  swap(psoSkin_, other.psoSkin_);
  swap(shadowSkinPso_, other.shadowSkinPso_);
  swap(depthPrepassSkinPso_, other.depthPrepassSkinPso_);
  swap(skinRootSig_, other.skinRootSig_);
  swap(lastSkinnedChars_, other.lastSkinnedChars_);
  swap(lastGpuSkinDispatches_, other.lastGpuSkinDispatches_);
  swap(lastSkinVertexCapSkips_, other.lastSkinVertexCapSkips_);
  swap(lastSkinBoneCapSkips_, other.lastSkinBoneCapSkips_);
  swap(lastSkinPrepareCpuMs_, other.lastSkinPrepareCpuMs_);
  swap(lastSkinDispatchRecordMs_, other.lastSkinDispatchRecordMs_);
  swap(hasSkinnedModels_, other.hasSkinnedModels_);
  swap(skinnedDraws_, other.skinnedDraws_);
  swap(warnedClipKeys_, other.warnedClipKeys_);
  swap(mainInstanceScratch_, other.mainInstanceScratch_);
  swap(shadowInstanceScratch_, other.shadowInstanceScratch_);
  swap(spriteInstanceScratch_, other.spriteInstanceScratch_);
  swap(instanceCompactScratch_, other.instanceCompactScratch_);
  swap(instanceOwnerScratch_, other.instanceOwnerScratch_);
  swap(cullingEnabled_, other.cullingEnabled_);
  for (int i = 0; i < 4; ++i) {
    swap(slotCulledView_[i], other.slotCulledView_[i]);
    swap(slotCulledShadow_[i], other.slotCulledShadow_[i]);
  }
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
  swap(lastPreloadMs_, other.lastPreloadMs_);
  swap(lastPreloadMipMs_, other.lastPreloadMipMs_);
  swap(totalMipGenMs_, other.totalMipGenMs_);
  swap(mipTextureCount_, other.mipTextureCount_);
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
  swap(depthLinearState_, other.depthLinearState_);
  swap(aoState_, other.aoState_);
  swap(aoBlurState_, other.aoBlurState_);
  swap(initialized_, other.initialized_);
  swap(assetMessages_, other.assetMessages_);
}

void SceneGpu::init(ID3D12Device* device, ID3D12CommandQueue* queue, int width, int height, const std::string& shaderPath,
                    const D3D12_CPU_DESCRIPTOR_HANDLE* srvCpu, const SceneGpuOptions& options) {
  // Transactional reload: build everything into a fresh instance and only swap it in on success.
  // On failure the candidate is destroyed and the current shaders/resources keep rendering.
  // cullingEnabled_ is runtime state (set by Renderer::setCullingEnabled for --no-cull), so keep it across re-init.
  const bool keepCulling = cullingEnabled_;
  const bool keepGpuSkin = gpuSkinEnabled_;
  SceneGpu candidate;
  candidate.initFresh(device, queue, width, height, shaderPath, srvCpu, options);
  swapWith(candidate);
  cullingEnabled_ = keepCulling;
  gpuSkinEnabled_ = keepGpuSkin;
  candidate.shutdown();
}

UINT SceneGpu::liveResolutionResources() const {
  UINT n = 0;
  if (offscreen_) ++n;
  if (sceneColor_) ++n;
  if (sceneColorMsaa_) ++n;
  if (ldrTarget_) ++n;
  for (UINT i = 0; i < kBloomMips; ++i) {
    if (bloomMips_[i]) ++n;
  }
  if (depth_) ++n;
  if (depthLinear_) ++n;
  if (aoTarget_) ++n;
  if (aoBlurTarget_) ++n;
  return n;
}

void SceneGpu::updateRenderSize() {
  const int pct = std::clamp(internalResolutionPercent_, 50, 100);
  renderWidth_ = std::max(1, static_cast<int>(std::lround(static_cast<double>(width_) * pct / 100.0)));
  renderHeight_ = std::max(1, static_cast<int>(std::lround(static_cast<double>(height_) * pct / 100.0)));
}

void SceneGpu::pickMsaaSamples() {
  msaaSamples_ = 1;
  if (requestedMsaa_ < 4) return;
  // Pick 4x MSAA only when the device supports it for both the HDR color and depth formats.
  D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS q{};
  q.SampleCount = 4;
  q.Flags = D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE;
  q.Format = kHdrColorFormat;
  const bool color4x = SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &q, sizeof(q))) &&
                       q.NumQualityLevels > 0;
  q = {};
  q.SampleCount = 4;
  q.Flags = D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE;
  q.Format = kDepthFormat;
  const bool depth4x = SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &q, sizeof(q))) &&
                       q.NumQualityLevels > 0;
  if (color4x && depth4x) msaaSamples_ = 4;
}

void SceneGpu::updateViewportSrv() {
  if (!hasViewportSrv_ || !offscreen_) return;
  D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
  sd.Format = kColorFormat;
  sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  sd.Texture2D.MipLevels = 1;
  device_->CreateShaderResourceView(offscreen_.Get(), &sd, viewportSrvCpu_);
}

void SceneGpu::releaseResolutionTargets() {
  auto rel = [&](ComPtr<ID3D12Resource>& r) {
    if (r) {
      r.Reset();
      ++resolutionReleases_;
    }
  };
  rel(offscreen_);
  rel(sceneColor_);
  rel(sceneColorMsaa_);
  rel(ldrTarget_);
  for (UINT i = 0; i < kBloomMips; ++i) rel(bloomMips_[i]);
  rel(depth_);
  rel(depthLinear_);
  rel(aoTarget_);
  rel(aoBlurTarget_);
  state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  sceneState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  msaaState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  ldrState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  for (UINT i = 0; i < kBloomMips; ++i) bloomState_[i] = D3D12_RESOURCE_STATE_RENDER_TARGET;
  depthLinearState_ = D3D12_RESOURCE_STATE_DEPTH_WRITE;
  aoState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  aoBlurState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
}

// Creates every resolution-dependent target for the current width_/height_ (output) and renderWidth_/renderHeight_
// (3D internal). Heaps stay allocated; only RTV/DSV/post-SRV descriptors are rewritten on resize.
void SceneGpu::createResolutionTargets() {
  const D3D12_HEAP_PROPERTIES defaultHeap = heapProps(D3D12_HEAP_TYPE_DEFAULT);
  auto makePostSrv = [&](ID3D12Resource* res, DXGI_FORMAT fmt, UINT index) {
    D3D12_SHADER_RESOURCE_VIEW_DESC ssd{};
    ssd.Format = fmt;
    ssd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    ssd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    ssd.Texture2D.MipLevels = 1;
    device_->CreateShaderResourceView(res, &ssd, postSrvCpu(index));
  };

  // Final output target (FXAA + HUD) at output resolution.
  {
    D3D12_RESOURCE_DESC od = tex2dDesc(static_cast<UINT64>(width_), static_cast<UINT64>(height_), kColorFormat,
                                       D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &od, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                           nullptr, IID_PPV_ARGS(offscreen_.GetAddressOf())),
          "SceneGpu create color target");
    ++resolutionCreates_;
    device_->CreateRenderTargetView(offscreen_.Get(), nullptr, rtvCpu(0));
  }

  // HDR 3D scene target at internal render resolution (+ optional 4x MSAA target).
  {
    D3D12_RESOURCE_DESC sd = tex2dDesc(static_cast<UINT64>(renderWidth_), static_cast<UINT64>(renderHeight_),
                                       kHdrColorFormat, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &sd, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                           nullptr, IID_PPV_ARGS(sceneColor_.GetAddressOf())),
          "SceneGpu create scene color target");
    ++resolutionCreates_;
    if (msaaSamples_ > 1) {
      D3D12_RESOURCE_DESC mdesc = sd;
      mdesc.SampleDesc.Count = msaaSamples_;
      mdesc.SampleDesc.Quality = 0;
      check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &mdesc,
                                             D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                             IID_PPV_ARGS(sceneColorMsaa_.GetAddressOf())),
            "SceneGpu create MSAA scene color target");
      ++resolutionCreates_;
      device_->CreateRenderTargetView(sceneColorMsaa_.Get(), nullptr, rtvCpu(kRtvScene));
    } else {
      device_->CreateRenderTargetView(sceneColor_.Get(), nullptr, rtvCpu(kRtvScene));
    }
    sceneState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
    msaaState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
    makePostSrv(sceneColor_.Get(), kHdrColorFormat, kPostSrvScene);

    // Tone-mapped / graded LDR target (FXAA input) at output resolution; FXAA then applies at screen resolution.
    D3D12_RESOURCE_DESC ld = tex2dDesc(static_cast<UINT64>(width_), static_cast<UINT64>(height_), kColorFormat,
                                       D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &ld, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                           nullptr, IID_PPV_ARGS(ldrTarget_.GetAddressOf())),
          "SceneGpu create LDR tone-map target");
    ++resolutionCreates_;
    device_->CreateRenderTargetView(ldrTarget_.Get(), nullptr, rtvCpu(kRtvLdr));
    makePostSrv(ldrTarget_.Get(), kColorFormat, kPostSrvLdr);
    ldrState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;

    // HDR bloom pyramid (half .. 1/64 of the internal render size).
    for (UINT i = 0; i < kBloomMips; ++i) {
      const UINT64 bw = static_cast<UINT64>(std::max(1, renderWidth_ >> static_cast<int>(i + 1)));
      const UINT64 bh = static_cast<UINT64>(std::max(1, renderHeight_ >> static_cast<int>(i + 1)));
      D3D12_RESOURCE_DESC bd = tex2dDesc(bw, bh, kHdrColorFormat, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
      check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                             nullptr, IID_PPV_ARGS(bloomMips_[i].GetAddressOf())),
            "SceneGpu create bloom mip target");
      ++resolutionCreates_;
      device_->CreateRenderTargetView(bloomMips_[i].Get(), nullptr, rtvCpu(kRtvBloom0 + i));
      makePostSrv(bloomMips_[i].Get(), kHdrColorFormat, kPostSrvBloom0 + i);
      bloomState_[i] = D3D12_RESOURCE_STATE_RENDER_TARGET;
    }
  }

  // Main depth target at internal render resolution (+ MSAA samples matching the scene target).
  {
    D3D12_RESOURCE_DESC dd = tex2dDesc(static_cast<UINT64>(renderWidth_), static_cast<UINT64>(renderHeight_),
                                       kDepthFormat, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    dd.SampleDesc.Count = msaaSamples_;
    dd.SampleDesc.Quality = 0;
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &dd,
                                           D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr,
                                           IID_PPV_ARGS(depth_.GetAddressOf())),
          "SceneGpu create depth target");
    ++resolutionCreates_;
    D3D12_CPU_DESCRIPTOR_HANDLE d0 = dsvHeap_->GetCPUDescriptorHandleForHeapStart();
    D3D12_DEPTH_STENCIL_VIEW_DESC mainDsv{};
    mainDsv.Format = kDepthFormat;
    mainDsv.ViewDimension = msaaSamples_ > 1 ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
    device_->CreateDepthStencilView(depth_.Get(), &mainDsv, d0);
  }

  // Sprint 29: single-sample depth prepass target (readable as SRV for SSAO even with MSAA main depth).
  {
    D3D12_RESOURCE_DESC dd = tex2dDesc(static_cast<UINT64>(renderWidth_), static_cast<UINT64>(renderHeight_),
                                       DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &dd,
                                           D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr,
                                           IID_PPV_ARGS(depthLinear_.GetAddressOf())),
          "SceneGpu create linear depth target");
    ++resolutionCreates_;
    D3D12_CPU_DESCRIPTOR_HANDLE dsvHandle = dsvHeap_->GetCPUDescriptorHandleForHeapStart();
    dsvHandle.ptr += static_cast<SIZE_T>(kDsvDepthLinear) * dsvInc_;
    D3D12_DEPTH_STENCIL_VIEW_DESC ldsv{};
    ldsv.Format = DXGI_FORMAT_D32_FLOAT;
    ldsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    device_->CreateDepthStencilView(depthLinear_.Get(), &ldsv, dsvHandle);
    D3D12_SHADER_RESOURCE_VIEW_DESC lsrv{};
    lsrv.Format = DXGI_FORMAT_R32_FLOAT;
    lsrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    lsrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    lsrv.Texture2D.MipLevels = 1;
    for (UINT slot = 0; slot < kFrameSlots; ++slot) {
      device_->CreateShaderResourceView(depthLinear_.Get(), &lsrv, extraSrvCpu(slot * kExtraSrvPerSlot + 3));
    }
    depthLinearState_ = D3D12_RESOURCE_STATE_DEPTH_WRITE;
  }

  // Sprint 29: half-resolution SSAO visibility target (R8_UNORM); Sprint 34 adds the horizontal-blur scratch target.
  {
    const UINT64 aw = static_cast<UINT64>(std::max(1, renderWidth_ / 2));
    const UINT64 ah = static_cast<UINT64>(std::max(1, renderHeight_ / 2));
    D3D12_RESOURCE_DESC ad = tex2dDesc(aw, ah, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &ad, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                           nullptr, IID_PPV_ARGS(aoTarget_.GetAddressOf())),
          "SceneGpu create AO target");
    ++resolutionCreates_;
    device_->CreateRenderTargetView(aoTarget_.Get(), nullptr, rtvCpu(kRtvAo));
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &ad, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                           nullptr, IID_PPV_ARGS(aoBlurTarget_.GetAddressOf())),
          "SceneGpu create AO blur target");
    ++resolutionCreates_;
    device_->CreateRenderTargetView(aoBlurTarget_.Get(), nullptr, rtvCpu(kRtvAoBlur));
    D3D12_SHADER_RESOURCE_VIEW_DESC asrv{};
    asrv.Format = DXGI_FORMAT_R8_UNORM;
    asrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    asrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    asrv.Texture2D.MipLevels = 1;
    for (UINT slot = 0; slot < kFrameSlots; ++slot) {
      device_->CreateShaderResourceView(aoTarget_.Get(), &asrv, extraSrvCpu(slot * kExtraSrvPerSlot + 4));
      device_->CreateShaderResourceView(aoBlurTarget_.Get(), &asrv, extraSrvCpu(slot * kExtraSrvPerSlot + 5));
    }
    aoState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
    aoBlurState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  }
}

void SceneGpu::resize(int outputWidth, int outputHeight) {
  if (!initialized_ || !device_) return;
  if (outputWidth <= 0 || outputHeight <= 0) return;
  if (outputWidth == width_ && outputHeight == height_) return;
  const auto t0 = std::chrono::steady_clock::now();
  releaseResolutionTargets();
  width_ = outputWidth;
  height_ = outputHeight;
  updateRenderSize();
  createResolutionTargets();
  updateViewportSrv();
  ++resizeCount_;
  lastResizeMs_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void SceneGpu::initFresh(ID3D12Device* device, ID3D12CommandQueue* queue, int width, int height, const std::string& shaderPath,
                         const D3D12_CPU_DESCRIPTOR_HANDLE* srvCpu, const SceneGpuOptions& options) {
  device_ = device;
  queue_ = queue;
  width_ = width;
  height_ = height;
  internalResolutionPercent_ = std::clamp(options.internalResolution, 50, 100);
  requestedMsaa_ = options.requestedMsaa >= 4 ? 4u : 1u;
  shadowSize_ = std::clamp(options.shadowMapSize, 256u, 4096u);
  shadowCascades_ = std::clamp(options.shadowCascades, 1u, kMaxShadowCascades);
  bloomLevels_ = std::clamp(options.bloomLevels, 0, static_cast<int>(kBloomMips));
  hasViewportSrv_ = false;
  resolutionCreates_ = 0;
  resolutionReleases_ = 0;
  resizeCount_ = 0;
  lastResizeMs_ = 0.0;
  updateRenderSize();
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
  lastPreloadMs_ = 0.0;
  lastPreloadMipMs_ = 0.0;
  totalMipGenMs_ = 0.0;
  mipTextureCount_ = 0;

  // ----- Descriptor heaps
  {
    D3D12_DESCRIPTOR_HEAP_DESC rtvHd{};
    rtvHd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvHd.NumDescriptors = kRtvCount;  // 0 offscreen, 1 HDR scene, 2 LDR tone-map, 3..8 bloom mips, 9 SSAO, 10 AO blur,
                                       // 11..12 Sprint 41 auto-exposure ping-pong (1x1 R32_FLOAT)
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

    // Post-process source SRVs (sceneColor_, bloom mips, ldrTarget_, Sprint 41 exposure ping-pong) live in their own
    // heap so srvHeap_ indices stay unchanged.
    D3D12_DESCRIPTOR_HEAP_DESC postHd{};
    postHd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    postHd.NumDescriptors = kPostSrvCount;
    postHd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    check(device_->CreateDescriptorHeap(&postHd, IID_PPV_ARGS(postSrvHeap_.GetAddressOf())), "SceneGpu create post SRV heap");
    postSrvInc_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    // Sprint 29/34/35/36: t7..t15 + t18 descriptors are reserved at srvHeap_ indices 4..43
    // (kExtraSrvBase + slot*kExtraSrvPerSlot, 10 per slot); the single
    // CBV_SRV_UAV heap limit means they must live in srvHeap_, not a second heap. Dynamic textures start at
    // kDynamicSrvStart (40) so they never collide with the reserved table.

    // Sprint 25: sampler heap holds one sampler per anisotropy level 1..16 (slot 0 = trilinear).
    D3D12_DESCRIPTOR_HEAP_DESC smpHd{};
    smpHd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    smpHd.NumDescriptors = 16;
    smpHd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    check(device_->CreateDescriptorHeap(&smpHd, IID_PPV_ARGS(samplerHeap_.GetAddressOf())), "SceneGpu create sampler heap");
    samplerInc_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    for (UINT a = 1; a <= 16; ++a) {
      D3D12_SAMPLER_DESC sDesc{};
      sDesc.Filter = (a == 1) ? D3D12_FILTER_MIN_MAG_MIP_LINEAR : D3D12_FILTER_ANISOTROPIC;
      sDesc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
      sDesc.AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
      sDesc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
      sDesc.MipLODBias = 0.0f;
      sDesc.MaxAnisotropy = a;
      sDesc.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
      sDesc.BorderColor[0] = 0.0f;
      sDesc.BorderColor[1] = 0.0f;
      sDesc.BorderColor[2] = 0.0f;
      sDesc.BorderColor[3] = 0.0f;
      sDesc.MinLOD = 0.0f;
      sDesc.MaxLOD = D3D12_FLOAT32_MAX;
      device_->CreateSampler(&sDesc, samplerCpu(a - 1));
    }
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

  // Sprint 29: default BRDF LUT, placeholder environment cubemaps, and t7..t9 descriptors.
  createEnvironmentDefaults();

  const D3D12_HEAP_PROPERTIES defaultHeap = heapProps(D3D12_HEAP_TYPE_DEFAULT);
  const D3D12_HEAP_PROPERTIES uploadHeap = heapProps(D3D12_HEAP_TYPE_UPLOAD);

  // ----- Resolution-dependent targets (Sprint 27: shared with SceneGpu::resize; Sprint 29 adds linear depth + AO).
  //       Offscreen, HDR scene + optional MSAA, LDR target, bloom mips, main depth, linear depth and AO target are
  //       recreated on resize; the shadow map below is resolution-independent and is rebuilt only by full init.
  static_assert(kBloomMips == kPostBloomCount, "bloom level count mismatch");
  pickMsaaSamples();
  createResolutionTargets();

  // ----- Sprint 41: auto-exposure ping-pong targets (1x1 R32_FLOAT, owned by init; kept across resize).
  //       RTV slots kRtvExposure0/1, postSrv SRV slots kPostSrvExposure0/1. Both start in RENDER_TARGET state;
  //       the first enabled frame seeds history from the manual exposure (exposureHistoryValid_ == false).
  {
    D3D12_RESOURCE_DESC ed = tex2dDesc(1, 1, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    D3D12_SHADER_RESOURCE_VIEW_DESC esrv{};
    esrv.Format = DXGI_FORMAT_R32_FLOAT;
    esrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    esrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    esrv.Texture2D.MipLevels = 1;
    for (UINT i = 0; i < kExposureTexCount; ++i) {
      check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &ed, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                             nullptr, IID_PPV_ARGS(exposureTex_[i].GetAddressOf())),
            "SceneGpu create auto-exposure target");
      device_->CreateRenderTargetView(exposureTex_[i].Get(), nullptr, rtvCpu(kRtvExposure0 + i));
      device_->CreateShaderResourceView(exposureTex_[i].Get(), &esrv, postSrvCpu(kPostSrvExposure0 + i));
      exposureState_[i] = D3D12_RESOURCE_STATE_RENDER_TARGET;
    }
    exposureIndex_ = 0;
    exposureHistoryValid_ = false;
  }

  // ----- Shadow map array (DSV 1 / SRV 0), owned by init (not recreated on resize)
  // Sprint 28: Texture2DArray with one slice per cascade (R32_TYPELESS depth, SRV R32_FLOAT array).
  {
    D3D12_RESOURCE_DESC sdd = tex2dDesc(shadowSize_, shadowSize_, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    sdd.DepthOrArraySize = static_cast<UINT16>(shadowCascades_);
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &sdd, D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr,
                                           IID_PPV_ARGS(shadowMap_.GetAddressOf())),
          "SceneGpu create shadow map");
    // One DSV per cascade slice: D3D12 selects the array slice through a single-slice DSV at draw/clear time.
    for (UINT c = 0; c < shadowCascades_; ++c) {
      D3D12_DEPTH_STENCIL_VIEW_DESC sdv{};
      sdv.Format = DXGI_FORMAT_D32_FLOAT;
      sdv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
      sdv.Texture2DArray.MipSlice = 0;
      sdv.Texture2DArray.FirstArraySlice = c;
      sdv.Texture2DArray.ArraySize = 1;
      D3D12_CPU_DESCRIPTOR_HANDLE dc = dsvHeap_->GetCPUDescriptorHandleForHeapStart();
      dc.ptr += static_cast<SIZE_T>(1 + c) * dsvInc_;
      device_->CreateDepthStencilView(shadowMap_.Get(), &sdv, dc);
    }

    D3D12_SHADER_RESOURCE_VIEW_DESC ssrv{};
    ssrv.Format = DXGI_FORMAT_R32_FLOAT;
    ssrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    ssrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    ssrv.Texture2DArray.MipLevels = 1;
    ssrv.Texture2DArray.FirstArraySlice = 0;
    ssrv.Texture2DArray.ArraySize = shadowCascades_;
    const D3D12_CPU_DESCRIPTOR_HANDLE shadowSrvHandle = srvHeap_->GetCPUDescriptorHandleForHeapStart();  // index 0
    device_->CreateShaderResourceView(shadowMap_.Get(), &ssrv, shadowSrvHandle);
    shadowState_ = D3D12_RESOURCE_STATE_DEPTH_WRITE;
  }

  // ----- Frame constant buffer ring (root CBV, 4 x 1024 bytes)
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

  // ----- Sprint 24: per-frame-slot structured buffer for instanced draws (shadow + main regions).
  {
    cullingEnabled_ = true;
    mainInstanceScratch_.clear();
    shadowInstanceScratch_.clear();
    spriteInstanceScratch_.clear();
    instanceCompactScratch_.clear();
    instanceOwnerScratch_.clear();
    const UINT64 perSlotInstances = static_cast<UINT64>(kInstanceCapacity) * (kMaxShadowCascades + 1);
    const UINT64 slotBytes = perSlotInstances * sizeof(InstanceData);
    const UINT64 bytes = static_cast<UINT64>(kFrameSlots) * slotBytes;
    D3D12_RESOURCE_DESC ibd = bufferDesc(bytes);
    check(device_->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &ibd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                           IID_PPV_ARGS(instanceBuffer_.GetAddressOf())),
          "SceneGpu create instance buffer");
    void* ptr = nullptr;
    D3D12_RANGE rr{0, 0};
    check(instanceBuffer_->Map(0, &rr, &ptr), "SceneGpu map instance buffer");
    instanceMapped_ = static_cast<uint8_t*>(ptr);
  }

  // ----- Sprint 35: per-frame-slot local-light buffer (t13), tile metadata (t14) and tile light indices (t15).
  // Three contiguous upload rings; per-slot SRVs pick their slice with Buffer.FirstElement.
  {
    auto createRing = [&](UINT64 slotBytes, ComPtr<ID3D12Resource>& out, uint8_t*& mapped, const char* what) {
      D3D12_RESOURCE_DESC lbd = bufferDesc(slotBytes * kFrameSlots);
      check(device_->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &lbd, D3D12_RESOURCE_STATE_GENERIC_READ,
                                             nullptr, IID_PPV_ARGS(out.GetAddressOf())),
            what);
      void* ptr = nullptr;
      D3D12_RANGE rr{0, 0};
      check(out->Map(0, &rr, &ptr), "SceneGpu map light buffer");
      mapped = static_cast<uint8_t*>(ptr);
      std::memset(mapped, 0, static_cast<size_t>(slotBytes * kFrameSlots));
    };
    createRing(SceneGpu::kLightDataSlotBytes, lightBuffer_, lightMapped_, "SceneGpu create light buffer");
    createRing(SceneGpu::kLightTileMetaSlotBytes, lightTileBuffer_, lightTileMapped_, "SceneGpu create light tile buffer");
    createRing(SceneGpu::kLightTileIndexSlotBytes, lightIndexBuffer_, lightIndexMapped_, "SceneGpu create light index buffer");
    lastActiveLights_ = 0;
    lastLightTileRefs_ = 0;
    lastLightTileMax_ = 0;
    lastLightTileOverflowTiles_ = 0;
    lastLightTileOverflowCandidates_ = 0;
    lastLightFallback_ = false;
    for (UINT slot = 0; slot < kFrameSlots; ++slot) {
      D3D12_SHADER_RESOURCE_VIEW_DESC lightsSrv{};
      lightsSrv.Format = DXGI_FORMAT_UNKNOWN;
      lightsSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
      lightsSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      lightsSrv.Buffer.FirstElement = slot * static_cast<UINT>(kMaxLights);
      lightsSrv.Buffer.NumElements = static_cast<UINT>(kMaxLights);
      lightsSrv.Buffer.StructureByteStride = static_cast<UINT>(sizeof(LightBufferEntry));
      lightsSrv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;
      device_->CreateShaderResourceView(lightBuffer_.Get(), &lightsSrv, extraSrvCpu(slot * kExtraSrvPerSlot + 6));

      D3D12_SHADER_RESOURCE_VIEW_DESC tilesSrv{};
      tilesSrv.Format = DXGI_FORMAT_UNKNOWN;
      tilesSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
      tilesSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      tilesSrv.Buffer.FirstElement = slot * SceneGpu::kLightTileCount;
      tilesSrv.Buffer.NumElements = SceneGpu::kLightTileCount;
      tilesSrv.Buffer.StructureByteStride = static_cast<UINT>(sizeof(LightTileEntry));
      tilesSrv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;
      device_->CreateShaderResourceView(lightTileBuffer_.Get(), &tilesSrv, extraSrvCpu(slot * kExtraSrvPerSlot + 7));

      D3D12_SHADER_RESOURCE_VIEW_DESC indicesSrv{};
      indicesSrv.Format = DXGI_FORMAT_UNKNOWN;
      indicesSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
      indicesSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      indicesSrv.Buffer.FirstElement = slot * SceneGpu::kLightTileCount * SceneGpu::kMaxLightsPerTile;
      indicesSrv.Buffer.NumElements = SceneGpu::kLightTileCount * SceneGpu::kMaxLightsPerTile;
      indicesSrv.Buffer.StructureByteStride = static_cast<UINT>(sizeof(uint32_t));
      indicesSrv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;
      device_->CreateShaderResourceView(lightIndexBuffer_.Get(), &indicesSrv, extraSrvCpu(slot * kExtraSrvPerSlot + 8));
    }
  }

  // ----- Sprint 32: CPU-skinned vertex upload buffers (one per frame slot; grown on demand in record()).
  static_assert(kFrameSlots == 4, "skinnedVb_ holds one buffer per frame slot");
  skinnedDraws_.clear();
  warnedClipKeys_.clear();
  for (SkinnedVb& vb : skinnedVb_) {
    if (!createSkinnedVb(kSkinnedVbInitialBytes, vb)) throw std::runtime_error("SceneGpu create skinned vertex buffer failed");
  }

  // ----- Sprint 36: GPU skinning resources (per-frame-slot deformed output buffers + bone palette upload ring).
  gpuSkinEnabled_ = true;
  hasSkinnedModels_ = false;
  lastSkinnedChars_ = 0;
  lastGpuSkinDispatches_ = 0;
  lastSkinVertexCapSkips_ = 0;
  lastSkinBoneCapSkips_ = 0;
  lastSkinPrepareCpuMs_ = 0.0;
  lastSkinDispatchRecordMs_ = 0.0;
  hasSkinnedModels_ = false;
  for (UINT slot = 0; slot < kFrameSlots; ++slot) {
    D3D12_RESOURCE_DESC sdo = bufferDesc(static_cast<UINT64>(kMaxSkinnedVerticesPerSlot) * sizeof(SkinVertexOut));
    sdo.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    check(device_->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &sdo, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                           IID_PPV_ARGS(skinOutBuf_[slot].GetAddressOf())),
          "SceneGpu create skinned vertex output buffer");
    skinOutState_[slot] = D3D12_RESOURCE_STATE_COMMON;
    // The deformed vertex buffer is read by VS through the per-slot t18 descriptor (param12 table offset +9).
    D3D12_SHADER_RESOURCE_VIEW_DESC skinSrv{};
    skinSrv.Format = DXGI_FORMAT_UNKNOWN;
    skinSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    skinSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    skinSrv.Buffer.FirstElement = 0;
    skinSrv.Buffer.NumElements = kMaxSkinnedVerticesPerSlot;
    skinSrv.Buffer.StructureByteStride = sizeof(SkinVertexOut);
    skinSrv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;
    device_->CreateShaderResourceView(skinOutBuf_[slot].Get(), &skinSrv,
                                      extraSrvCpu(slot * kExtraSrvPerSlot + 9));
  }
  {
    const UINT64 palBytes = static_cast<UINT64>(kFrameSlots) * kSkinPaletteSlotBytes;
    D3D12_RESOURCE_DESC pbd = bufferDesc(palBytes);
    check(device_->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &pbd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                           IID_PPV_ARGS(skinPaletteBuf_.GetAddressOf())),
          "SceneGpu create skinned bone palette buffer");
    void* ptr = nullptr;
    D3D12_RANGE rr{0, 0};
    check(skinPaletteBuf_->Map(0, &rr, &ptr), "SceneGpu map skinned bone palette buffer");
    skinPaletteMapped_ = static_cast<uint8_t*>(ptr);
    std::memset(skinPaletteMapped_, 0, static_cast<size_t>(palBytes));
  }

  // ----- GPU timestamp query ring (Sprint 21b): 18 timestamps x 4 slots, 256-byte aligned readback slots.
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
    flatNormalSrv_ = uploadTextureFromBgra(flatNormal, 1, 1, &created, TextureKind::Normal);
    if (created) textures_.back().key = "<flat_normal>";
    created = false;
    std::vector<uint8_t> neutralOrm = {0, 255, 255, 255};
    defaultOrmSrv_ = uploadTextureFromBgra(neutralOrm, 1, 1, &created, TextureKind::Orm);
    if (created) textures_.back().key = "<neutral_orm>";
  }
  // Sprint 29/34/35/36: indices 4..43 are reserved for the per-slot t7..t15 + t18 descriptors (see kExtraSrvBase).
  nextSrvIndex_ = kDynamicSrvStart;

  // ----- Root signature (v8 = Sprint 35/36: t13..t15 lights/tiles and t18 GPU-skinned vertices join the param12
  //       table; total still 50 DWORDs):
  //   param0: root CBV b0 (Frame constants, 192 floats)
  //   param1..3: root constants b1 (16) / b2 (12: color + material + opacity/emissiveIntensity) / b3 (4: emissive + flags)
  //   param4..7: descriptor tables t0 (base texture), t1 (shadow map), t3 (normal map), t4 (ORM map)
  //   param8: root SRV t6 (instance data structured buffer; 112-byte stride)
  //   param9: root constants b6 (4 dwords: instance start index, instance mode 0/1, padding)
  //   param10: descriptor table sampler s0 (selected from samplerHeap_ by render.anisotropy)
  //   param11: root constants b7 (4 dwords: Sprint 28 active shadow cascade slice index, padding)
  //   param12: descriptor table (2 ranges, 10 descriptors/slot in extraSrvHeap): t7..t15 (env cube, irradiance cube,
  //            BRDF LUT, single-sample depth, SSAO visibility, SSAO blur scratch, lights, tile metadata,
  //            tile light indices) then t18 (Sprint 36 GPU-skinned vertex StructuredBuffer for VS/shadow/depth;
  //            Sprint 29/34/35/36)
  //   static sampler s1 (shadow comparison, border white) + static sampler s2 (IBL/SSAO linear clamp; Sprint 29)
  //   Root DWORD cost: 2 (CBV) + 16+12+4+4+4 (root constants) + 4+1+1 (tables) + 2 (root SRV t6) = 50 <= 64.
  //   (Changing NumDescriptors/ranges of the param12 table does not add root DWORDs.)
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
    D3D12_DESCRIPTOR_RANGE samplerRange{};
    samplerRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
    samplerRange.NumDescriptors = 1;
    samplerRange.BaseShaderRegister = 0;
    samplerRange.RegisterSpace = 0;
    samplerRange.OffsetInDescriptorsFromTableStart = 0;
    D3D12_DESCRIPTOR_RANGE extraRanges[2]{};
    extraRanges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    extraRanges[0].NumDescriptors = kExtraSrvSlotCount - 1;  // t7..t15
    extraRanges[0].BaseShaderRegister = 7;
    extraRanges[0].RegisterSpace = 0;
    extraRanges[0].OffsetInDescriptorsFromTableStart = 0;
    extraRanges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    extraRanges[1].NumDescriptors = 1;  // t18 skinned vertices
    extraRanges[1].BaseShaderRegister = 18;
    extraRanges[1].RegisterSpace = 0;
    extraRanges[1].OffsetInDescriptorsFromTableStart = kExtraSrvSlotCount - 1;

    D3D12_ROOT_PARAMETER params[13]{};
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
    params[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[8].Descriptor.ShaderRegister = 6;
    params[8].Descriptor.RegisterSpace = 0;
    params[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[9].Constants.ShaderRegister = 6;
    params[9].Constants.RegisterSpace = 0;
    params[9].Constants.Num32BitValues = 4;
    params[9].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[10].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[10].DescriptorTable.NumDescriptorRanges = 1;
    params[10].DescriptorTable.pDescriptorRanges = &samplerRange;
    params[10].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[11].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[11].Constants.ShaderRegister = 7;
    params[11].Constants.RegisterSpace = 0;
    params[11].Constants.Num32BitValues = 4;
    params[11].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[12].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[12].DescriptorTable.NumDescriptorRanges = 2;
    params[12].DescriptorTable.pDescriptorRanges = extraRanges;
    params[12].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_STATIC_SAMPLER_DESC staticSamplers[2]{};
    D3D12_STATIC_SAMPLER_DESC& shadowSampler = staticSamplers[0];
    shadowSampler.Filter = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
    shadowSampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
    shadowSampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
    shadowSampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
    shadowSampler.ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    shadowSampler.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE;
    shadowSampler.MaxLOD = D3D12_FLOAT32_MAX;
    shadowSampler.ShaderRegister = 1;
    shadowSampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_STATIC_SAMPLER_DESC& iblSampler = staticSamplers[1];
    iblSampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    iblSampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    iblSampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    iblSampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    iblSampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    iblSampler.MaxLOD = D3D12_FLOAT32_MAX;
    iblSampler.ShaderRegister = 2;
    iblSampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rsd{};
    rsd.NumParameters = 13;
    rsd.pParameters = params;
    rsd.NumStaticSamplers = 2;
    rsd.pStaticSamplers = staticSamplers;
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

  // ----- Sprint 36: compute-only root signature for GPU skinning (t16 source, u0 output, t17 palette, b8 params).
  // Keeping it separate lets the graphics root signature stay at 13 params / 50 DWORDs (no-op cost for no-skin scenes).
  {
    D3D12_ROOT_PARAMETER cparams[4]{};
    cparams[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    cparams[0].Descriptor.ShaderRegister = 16;
    cparams[0].Descriptor.RegisterSpace = 0;
    cparams[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    cparams[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    cparams[1].Descriptor.ShaderRegister = 0;
    cparams[1].Descriptor.RegisterSpace = 0;
    cparams[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    cparams[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    cparams[2].Descriptor.ShaderRegister = 17;
    cparams[2].Descriptor.RegisterSpace = 0;
    cparams[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    cparams[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    cparams[3].Constants.ShaderRegister = 8;
    cparams[3].Constants.RegisterSpace = 0;
    cparams[3].Constants.Num32BitValues = 4;
    cparams[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC crsd{};
    crsd.NumParameters = 4;
    crsd.pParameters = cparams;
    crsd.NumStaticSamplers = 0;
    crsd.pStaticSamplers = nullptr;
    crsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
    ComPtr<ID3DBlob> sigBlob, errBlob;
    HRESULT hr = D3D12SerializeRootSignature(&crsd, D3D_ROOT_SIGNATURE_VERSION_1, sigBlob.GetAddressOf(), errBlob.GetAddressOf());
    if (FAILED(hr)) {
      std::string msg = "D3D12SerializeRootSignature (skin) failed (" + hrText(hr) + ")";
      if (errBlob) msg.append((const char*)errBlob->GetBufferPointer(), errBlob->GetBufferSize());
      throw std::runtime_error(msg);
    }
    check(device_->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(),
                                       IID_PPV_ARGS(skinRootSig_.GetAddressOf())),
          "SceneGpu CreateRootSignature (skin)");
  }

  // ----- Post-process root signature (Sprint 26, Sprint 41 adds the exposure table:
  //   param0: root constants b5 (16 dwords: texelX, texelY, bloomStrength, bloomThreshold, fxaa, exposure,
  //           saturation, contrast, bloomUpsampleWeight; Sprint 41 fills the remaining 7: autoSpeed, autoKey,
  //           autoDt, autoEnable, autoInit, autoMin, autoMax)
  //   param1: descriptor table t5 (source SRV: HDR scene / bloom source / LDR image)
  //   param2: descriptor table t6 (bloom accumulation SRV for the tone-map pass)
  //   param3: descriptor table t7 (Sprint 41: previous / current adapted exposure SRV, 1x1 R32_FLOAT)
  //   static sampler s5 (linear clamp)
  {
    D3D12_DESCRIPTOR_RANGE ranges[3]{};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 1;
    ranges[0].BaseShaderRegister = 5;
    ranges[0].RegisterSpace = 0;
    ranges[0].OffsetInDescriptorsFromTableStart = 0;
    ranges[1] = ranges[0];
    ranges[1].BaseShaderRegister = 6;
    ranges[2] = ranges[0];
    ranges[2].BaseShaderRegister = 7;  // Sprint 41: adapted exposure (t7)

    D3D12_ROOT_PARAMETER params[4]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.ShaderRegister = 5;
    params[0].Constants.RegisterSpace = 0;
    params[0].Constants.Num32BitValues = 16;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    for (int i = 0; i < 3; ++i) {
      params[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
      params[1 + i].DescriptorTable.NumDescriptorRanges = 1;
      params[1 + i].DescriptorTable.pDescriptorRanges = &ranges[i];
      params[1 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }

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
    rsd.NumParameters = 4;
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
    ComPtr<ID3DBlob> depthVs = compileShader(src, shaderPath, "DepthVSMain", "vs_5_0");
    // Sprint 36: GPU-skinned VS variants (same input layouts; read deformed vertices from t18).
    ComPtr<ID3DBlob> skinVs = compileShader(src, shaderPath, "SkinVSMain", "vs_5_0");
    ComPtr<ID3DBlob> skinShadowVs = compileShader(src, shaderPath, "SkinShadowVSMain", "vs_5_0");
    ComPtr<ID3DBlob> skinDepthVs = compileShader(src, shaderPath, "SkinDepthVSMain", "vs_5_0");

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
    pd.RTVFormats[0] = kHdrColorFormat;  // Sprint 26: mesh/sky/particle/transparent passes draw HDR linear radiance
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

    // Sprint 29: single-sample depth prepass PSO (same depth-only state as shadow, main view-projection).
    D3D12_GRAPHICS_PIPELINE_STATE_DESC dpp = shd;
    dpp.VS = {depthVs->GetBufferPointer(), depthVs->GetBufferSize()};
    dpp.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    check(device_->CreateGraphicsPipelineState(&dpp, IID_PPV_ARGS(depthPrepassPso_.GetAddressOf())),
          "SceneGpu CreateGraphicsPipelineState (depth prepass)");

    // Sprint 36: GPU-skinned pipeline variants (same states/layouts as pd/shd/dpp, only the VS changes).
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pds = pd;
    pds.VS = {skinVs->GetBufferPointer(), skinVs->GetBufferSize()};
    check(device_->CreateGraphicsPipelineState(&pds, IID_PPV_ARGS(psoSkin_.GetAddressOf())),
          "SceneGpu CreateGraphicsPipelineState (skin main)");
    D3D12_GRAPHICS_PIPELINE_STATE_DESC shds = shd;
    shds.VS = {skinShadowVs->GetBufferPointer(), skinShadowVs->GetBufferSize()};
    check(device_->CreateGraphicsPipelineState(&shds, IID_PPV_ARGS(shadowSkinPso_.GetAddressOf())),
          "SceneGpu CreateGraphicsPipelineState (skin shadow)");
    D3D12_GRAPHICS_PIPELINE_STATE_DESC dpps = dpp;
    dpps.VS = {skinDepthVs->GetBufferPointer(), skinDepthVs->GetBufferSize()};
    check(device_->CreateGraphicsPipelineState(&dpps, IID_PPV_ARGS(depthPrepassSkinPso_.GetAddressOf())),
          "SceneGpu CreateGraphicsPipelineState (skin depth prepass)");

    // Post FX (Sprint 26): separate fullscreen passes for the HDR bloom chain, tone map, and FXAA.
    ComPtr<ID3DBlob> postVs = compileShader(src, shaderPath, "PostVSMain", "vs_5_0");
    ComPtr<ID3DBlob> bloomPrePs = compileShader(src, shaderPath, "BloomPrefilterPSMain", "ps_5_0");
    ComPtr<ID3DBlob> bloomDownPs = compileShader(src, shaderPath, "BloomDownPSMain", "ps_5_0");
    ComPtr<ID3DBlob> bloomUpPs = compileShader(src, shaderPath, "BloomUpPSMain", "ps_5_0");
    ComPtr<ID3DBlob> tonemapPs = compileShader(src, shaderPath, "TonemapPSMain", "ps_5_0");
    ComPtr<ID3DBlob> fxaaPs = compileShader(src, shaderPath, "FxaaPSMain", "ps_5_0");
    ComPtr<ID3DBlob> autoExposurePs = compileShader(src, shaderPath, "AutoExposurePSMain", "ps_5_0");
    auto makePostPso = [&](const ComPtr<ID3DBlob>& ps, DXGI_FORMAT rtFormat, bool additiveBlend,
                           ComPtr<ID3D12PipelineState>& out, const char* what) {
      D3D12_GRAPHICS_PIPELINE_STATE_DESC ppd{};
      ppd.pRootSignature = postRootSig_.Get();
      ppd.VS = {postVs->GetBufferPointer(), postVs->GetBufferSize()};
      ppd.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
      ppd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
      if (additiveBlend) {
        ppd.BlendState.RenderTarget[0].BlendEnable = TRUE;
        ppd.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_ONE;
        ppd.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_ONE;
        ppd.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
        ppd.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
        ppd.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ONE;
        ppd.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
      }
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
      ppd.RTVFormats[0] = rtFormat;
      ppd.SampleDesc.Count = 1;
      check(device_->CreateGraphicsPipelineState(&ppd, IID_PPV_ARGS(out.GetAddressOf())), what);
    };
    makePostPso(bloomPrePs, kHdrColorFormat, false, bloomPrefilterPso_, "SceneGpu CreateGraphicsPipelineState (bloom prefilter)");
    makePostPso(bloomDownPs, kHdrColorFormat, false, bloomDownPso_, "SceneGpu CreateGraphicsPipelineState (bloom down)");
    makePostPso(bloomUpPs, kHdrColorFormat, true, bloomUpPso_, "SceneGpu CreateGraphicsPipelineState (bloom up)");
    makePostPso(tonemapPs, kColorFormat, false, tonemapPso_, "SceneGpu CreateGraphicsPipelineState (tonemap)");
    makePostPso(fxaaPs, kColorFormat, false, fxaaPso_, "SceneGpu CreateGraphicsPipelineState (fxaa)");
    // Sprint 41: 1x1 luminance + adaptation pass writing R32_FLOAT (only drawn when render.autoExposure is true).
    makePostPso(autoExposurePs, DXGI_FORMAT_R32_FLOAT, false, autoExposurePso_,
                "SceneGpu CreateGraphicsPipelineState (auto exposure)");

    // Sprint 29: SSAO fullscreen pass using the main root signature (b0 Frame + t7..t15 table), R8_UNORM output.
    // Sprint 34 adds depth-aware horizontal / vertical blur passes using the same signature and target format.
    ComPtr<ID3DBlob> ssaoPs = compileShader(src, shaderPath, "SsaoPSMain", "ps_5_0");
    ComPtr<ID3DBlob> aoBlurHPs = compileShader(src, shaderPath, "AoBlurHPSMain", "ps_5_0");
    ComPtr<ID3DBlob> aoBlurVPs = compileShader(src, shaderPath, "AoBlurVPSMain", "ps_5_0");
    auto makeAoPso = [&](const ComPtr<ID3DBlob>& ps, ComPtr<ID3D12PipelineState>& out, const char* what) {
      D3D12_GRAPHICS_PIPELINE_STATE_DESC spd{};
      spd.pRootSignature = rootSig_.Get();
      spd.VS = {postVs->GetBufferPointer(), postVs->GetBufferSize()};
      spd.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
      spd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
      spd.SampleMask = UINT_MAX;
      spd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
      spd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
      spd.RasterizerState.DepthClipEnable = TRUE;
      spd.DepthStencilState.DepthEnable = FALSE;
      spd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
      spd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
      spd.InputLayout = {nullptr, 0};
      spd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
      spd.NumRenderTargets = 1;
      spd.RTVFormats[0] = DXGI_FORMAT_R8_UNORM;
      spd.SampleDesc.Count = 1;
      check(device_->CreateGraphicsPipelineState(&spd, IID_PPV_ARGS(out.GetAddressOf())), what);
    };
    makeAoPso(ssaoPs, ssaoPso_, "SceneGpu CreateGraphicsPipelineState (ssao)");
    makeAoPso(aoBlurHPs, aoBlurHPso_, "SceneGpu CreateGraphicsPipelineState (ao blur H)");
    makeAoPso(aoBlurVPs, aoBlurVPso_, "SceneGpu CreateGraphicsPipelineState (ao blur V)");

    // Sprint 36: GPU skinning compute pipeline (uses the main root signature; root SRV t16, root UAV u0,
    // root SRV t17 and root constants b8 are bound with SetComputeRoot*).
    ComPtr<ID3DBlob> skinCs = compileShader(src, shaderPath, "SkinCS", "cs_5_0");
    D3D12_COMPUTE_PIPELINE_STATE_DESC cpso{};
    cpso.pRootSignature = skinRootSig_.Get();
    cpso.CS = {skinCs->GetBufferPointer(), skinCs->GetBufferSize()};
    check(device_->CreateComputePipelineState(&cpso, IID_PPV_ARGS(skinComputePso_.GetAddressOf())),
          "SceneGpu CreateComputePipelineState (skin)");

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
    hasViewportSrv_ = true;
    viewportSrvCpu_ = *srvCpu;
    updateViewportSrv();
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
  // Sprint 29: rebuild/upload the procedural HDR environment map only when sky/sun settings changed.
  ensureEnvironmentMap(slot, rc);
  const bool envMapEnabled = rc.environmentMap && envSlotValid_[slot];
  const float aoStrength = std::clamp(rc.ao, 0.0f, 1.0f);
  const float aoRadius = std::clamp(rc.aoRadius, 0.05f, 4.0f);
  const float envIntensity = std::clamp(rc.environmentIntensity, 0.0f, 4.0f);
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

  // Sprint 24 fix: check and reload every texture/model used by this frame once, before gathering or drawing.
  // The gathering and drawing code below only reads cached handles, so a reload reached from this frame can
  // never retire a model/texture entry that is still referenced by groups or SRVs later in record().
  for (const DrawItem& it : items) {
    if (it.sprite) {
      // Sprint 38: particle sprite texture (t0); empty/-1 stays on the white fallback (round glow).
      ensureTextureId(it.textureId, kDefaultWhiteSrv, nullptr, TextureKind::BaseColor);
      continue;
    }
    if (it.modelId >= 0) {
      const int mi = ensureModelId(it.modelId);
      if (mi >= 0) continue;
    }
    ensureTextureId(it.textureId, kDefaultWhiteSrv, nullptr, TextureKind::BaseColor);
    ensureTextureId(it.normalTextureId, flatNormalSrv_, nullptr, TextureKind::Normal);
    ensureTextureId(it.ormTextureId, defaultOrmSrv_, nullptr, TextureKind::Orm);
  }

  // ------------------------------------------------------------ Camera + sun matrices
  const XMMATRIX view = XMMatrixLookAtRH(XMVectorSet(cam.eye.x, cam.eye.y, cam.eye.z, 1.0f),
                                          XMVectorSet(cam.target.x, cam.target.y, cam.target.z, 1.0f),
                                          XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
  const float aspect = static_cast<float>(width_) / static_cast<float>(height_);
  const float fovRad = XMConvertToRadians(cam.fovDeg);
  const XMMATRIX proj = XMMatrixPerspectiveFovRH(fovRad, aspect, kShadowCastNear, kShadowFarDistance);
  const XMMATRIX vpM = view * proj;
  const XMMATRIX invVpM = XMMatrixInverse(nullptr, vpM);

  const float sunLen = std::sqrt(rc.sunDir.x * rc.sunDir.x + rc.sunDir.y * rc.sunDir.y + rc.sunDir.z * rc.sunDir.z);
  const float sl = sunLen > 1e-6f ? sunLen : 1.0f;
  const XMVECTOR sunDir = XMVectorSet(rc.sunDir.x / sl, rc.sunDir.y / sl, rc.sunDir.z / sl, 0.0f);
  const XMVECTOR lightUp = std::fabs(rc.sunDir.y / sl) > 0.98f ? XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f) : XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
  // Sprint 28: fixed light view (eye sits toward the sun at a constant distance) so the light-space axes
  // stay fixed across frames and only the cascade bounds/center move; bounds are texel-snapped below.
  const XMMATRIX lightView = XMMatrixLookAtRH(XMVectorScale(sunDir, kShadowLightEyeDistance), XMVectorZero(), lightUp);

  const int cascadeCount = static_cast<int>(shadowCascades_);
  float cascadeSplitFar[kMaxShadowCascades];
  for (int i = 0; i < static_cast<int>(kMaxShadowCascades); ++i) cascadeSplitFar[i] = kShadowFarDistance;
  // Practical split scheme (lambda blend of logarithmic and uniform splits), same near/far as the camera.
  for (int i = 1; i <= cascadeCount; ++i) {
    const float p = static_cast<float>(i) / static_cast<float>(cascadeCount);
    const float logSplit = kShadowCastNear * std::pow(kShadowFarDistance / kShadowCastNear, p);
    const float uniSplit = kShadowCastNear + (kShadowFarDistance - kShadowCastNear) * p;
    cascadeSplitFar[i - 1] = kShadowSplitLambda * logSplit + (1.0f - kShadowSplitLambda) * uniSplit;
  }
  cascadeSplitFar[cascadeCount - 1] = kShadowFarDistance;

  XMFLOAT4X4 cascadeVP[kMaxShadowCascades]{};
  float cascadeBias[kMaxShadowCascades]{};
  FrustumPlane cascadePlanes[kMaxShadowCascades][6]{};
  // Sprint 34: derive each cascade's ortho extent from the frustum slice's enclosing sphere instead of the
  // light-space AABB of its 8 corners. The AABB grows/shrinks with camera orientation (up to ~1.39x texel),
  // which breaks texel snapping; the sphere radius depends only on fov/aspect/slice depth, so texel size is
  // exactly constant for a given quality preset and resolution.
  const float tanHalfFov = std::tan(fovRad * 0.5f);
  const float tanHalfFovX = tanHalfFov * aspect;
  const float frustumCornerScaleSq = tanHalfFov * tanHalfFov + tanHalfFovX * tanHalfFovX;
  const XMVECTOR camFwd = XMVector3Normalize(XMVectorSet(cam.target.x - cam.eye.x, cam.target.y - cam.eye.y,
                                                         cam.target.z - cam.eye.z, 0.0f));
  const XMVECTOR camEye = XMVectorSet(cam.eye.x, cam.eye.y, cam.eye.z, 1.0f);
  for (int c = 0; c < cascadeCount; ++c) {
    const float prevFar = c > 0 ? cascadeSplitFar[c - 1] : kShadowCastNear;
    const float prevWidth = c > 0 ? (cascadeSplitFar[c - 1] - (c > 1 ? cascadeSplitFar[c - 2] : kShadowCastNear)) : 0.0f;
    // Overlap the next cascade slightly before the split so blending can sample both cascades.
    const float sliceNear = c == 0 ? kShadowCastNear : std::max(kShadowCastNear, prevFar - prevWidth * kShadowBlendFraction);
    const float sliceFar = cascadeSplitFar[c];

    // Enclosing sphere of the truncated frustum slice: centre on the camera forward axis, clamped to
    // sliceFar so wide fov / shallow slices do not push it beyond the slice and inflate far cascades.
    // Radius is the larger of the near-ring and far-ring corner distances from that centre.
    const float rawCenterDist = 0.5f * (sliceNear + sliceFar) * (1.0f + frustumCornerScaleSq);
    const float sphereCenterDist = std::min(rawCenterDist, sliceFar);
    const float centerOffsetNear = sliceNear - sphereCenterDist;
    const float centerOffsetFar = sliceFar - sphereCenterDist;
    const float nearCornerDistSq =
        sliceNear * sliceNear * frustumCornerScaleSq + centerOffsetNear * centerOffsetNear;
    const float farCornerDistSq =
        sliceFar * sliceFar * frustumCornerScaleSq + centerOffsetFar * centerOffsetFar;
    const float sphereRadius = std::sqrt(std::max(nearCornerDistSq, farCornerDistSq));
    const float rawExtent = 2.0f * sphereRadius;
    const float extent = std::max(1.0f, std::ceil(rawExtent / kShadowExtentQuantum)) * kShadowExtentQuantum;
    const float texel = extent / static_cast<float>(shadowSize_);
    const XMVECTOR sphereCenterWorld = camEye + XMVectorScale(camFwd, sphereCenterDist);
    const XMVECTOR sphereCenterLight = XMVector4Transform(sphereCenterWorld, lightView);
    const float centerX = XMVectorGetX(sphereCenterLight);
    const float centerY = XMVectorGetY(sphereCenterLight);
    const float centerZ = XMVectorGetZ(sphereCenterLight);
    const float snappedX = std::floor(centerX / texel + 0.5f) * texel;
    const float snappedY = std::floor(centerY / texel + 0.5f) * texel;
    const float left = snappedX - extent * 0.5f;
    const float right = snappedX + extent * 0.5f;
    const float bottom = snappedY - extent * 0.5f;
    const float top = snappedY + extent * 0.5f;
    // Light view z is negative in front of the fixed eye; extend toward the sun so off-screen casters stay in.
    const float nearDist = std::max(0.5f, -(centerZ + sphereRadius) - kShadowCasterDepthMargin);
    const float farDist = std::max(nearDist + 1.0f, -(centerZ - sphereRadius) + kShadowFarMargin);
    const XMMATRIX lightProj = XMMatrixOrthographicOffCenterRH(left, right, bottom, top, nearDist, farDist);
    const XMMATRIX lightVP = lightView * lightProj;
    XMStoreFloat4x4(&cascadeVP[c], lightVP);
    cascadeBias[c] = std::max(kShadowWorldBias / (farDist - nearDist), 0.00002f);
    extractFrustumPlanes(cascadeVP[c], cascadePlanes[c]);
  }

  // ------------------------------------------------------------ Sprint 35: local lights -> StructuredBuffer + tile culling
  // Lights are compacted (zero-intensity/range skipped) into this frame slot's upload ring, then each
  // screen tile receives the conservative list of lights whose sphere intersects its view frustum.
  const XMVECTOR lightFwdRaw = XMVectorSet(cam.target.x - cam.eye.x, cam.target.y - cam.eye.y,
                                           cam.target.z - cam.eye.z, 0.0f);
  const float lightFwdLen = XMVectorGetX(XMVector3Length(lightFwdRaw));
  const XMVECTOR lightFwdVec = lightFwdLen > 1e-6f ? XMVectorScale(lightFwdRaw, 1.0f / lightFwdLen)
                                                   : XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f);
  XMVECTOR lightRightVec = XMVector3Cross(lightFwdVec, XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
  const float lightRightLen = XMVectorGetX(XMVector3Length(lightRightVec));
  lightRightVec = lightRightLen > 1e-4f ? XMVectorScale(lightRightVec, 1.0f / lightRightLen)
                                        : XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
  const XMVECTOR lightUpVec = XMVector3Cross(lightRightVec, lightFwdVec);
  XMFLOAT4 camRightF{}, camUpF{};
  XMStoreFloat4(&camRightF, XMVectorSetW(lightRightVec, 0.0f));
  XMStoreFloat4(&camUpF, XMVectorSetW(lightUpVec, 0.0f));
  const float camRightArr[3] = {camRightF.x, camRightF.y, camRightF.z};
  const float camUpArr[3] = {camUpF.x, camUpF.y, camUpF.z};
  const float camFwdArr[3] = {XMVectorGetX(lightFwdVec), XMVectorGetY(lightFwdVec), XMVectorGetZ(lightFwdVec)};

  constexpr UINT tileCols = SceneGpu::kLightTileColumns;
  constexpr UINT tileRows = SceneGpu::kLightTileRows;
  constexpr UINT tileCap = SceneGpu::kMaxLightsPerTile;
  LightBufferEntry* const gpuLights =
      reinterpret_cast<LightBufferEntry*>(lightMapped_ + static_cast<size_t>(slot) * SceneGpu::kLightDataSlotBytes);
  LightTileEntry* const gpuTiles =
      reinterpret_cast<LightTileEntry*>(lightTileMapped_ + static_cast<size_t>(slot) * SceneGpu::kLightTileMetaSlotBytes);
  uint32_t* const gpuIndices =
      reinterpret_cast<uint32_t*>(lightIndexMapped_ + static_cast<size_t>(slot) * SceneGpu::kLightTileIndexSlotBytes);

  UINT activeLights = 0;
  const int sceneLightCount = std::min(static_cast<int>(rc.lights.size()), static_cast<int>(kMaxLights));
  std::array<float, kMaxSceneLights> lightViewX{};
  std::array<float, kMaxSceneLights> lightViewY{};
  std::array<float, kMaxSceneLights> lightViewZ{};
  std::array<float, kMaxSceneLights> lightCullRadius{};
  {
    constexpr float kConeDegToRad = 3.14159265358979323846f / 180.0f;
    for (int i = 0; i < sceneLightCount; ++i) {
      const LightDef& l = rc.lights[static_cast<size_t>(i)];
      if (!(l.intensity > 0.0f) || !(l.range > 0.0f)) continue;
      LightBufferEntry& e = gpuLights[activeLights];
      e.posRange[0] = l.pos.x;
      e.posRange[1] = l.pos.y;
      e.posRange[2] = l.pos.z;
      e.posRange[3] = l.range;
      e.colorIntensity[0] = l.color.x;
      e.colorIntensity[1] = l.color.y;
      e.colorIntensity[2] = l.color.z;
      e.colorIntensity[3] = l.intensity;
      const bool spot = l.type == "spot";
      const float dl = std::sqrt(l.dir.x * l.dir.x + l.dir.y * l.dir.y + l.dir.z * l.dir.z);
      const float inv = dl > 1e-6f ? 1.0f / dl : 0.0f;
      e.dirType[0] = l.dir.x * inv;
      e.dirType[1] = l.dir.y * inv;
      e.dirType[2] = l.dir.z * inv;
      e.dirType[3] = spot ? 1.0f : 0.0f;
      e.cone[0] = std::cos(l.outerConeDeg * kConeDegToRad);
      e.cone[1] = std::cos(l.innerConeDeg * kConeDegToRad);
      e.cone[2] = 0.0f;
      e.cone[3] = 0.0f;
      const float relX = l.pos.x - cam.eye.x;
      const float relY = l.pos.y - cam.eye.y;
      const float relZ = l.pos.z - cam.eye.z;
      lightViewX[activeLights] = relX * camRightArr[0] + relY * camRightArr[1] + relZ * camRightArr[2];
      lightViewY[activeLights] = relX * camUpArr[0] + relY * camUpArr[1] + relZ * camUpArr[2];
      lightViewZ[activeLights] = relX * camFwdArr[0] + relY * camFwdArr[1] + relZ * camFwdArr[2];
      // Conservative sphere radius so lights crossing a tile boundary are never missed by culling.
      lightCullRadius[activeLights] = l.range * 1.001f + 0.01f;
      ++activeLights;
    }
  }

  UINT tileRefs = 0;
  UINT tileMax = 0;
  UINT overflowTiles = 0;
  UINT overCapCandidates = 0;
  bool tileFallback = false;
  UINT indexCursor = 0;
  {
    const float invCols = 1.0f / static_cast<float>(tileCols);
    const float invRows = 1.0f / static_cast<float>(tileRows);
    std::array<uint32_t, kMaxSceneLights> candidates{};
    for (UINT ty = 0; ty < tileRows; ++ty) {
      const float nyTop = 1.0f - 2.0f * static_cast<float>(ty) * invRows;
      const float nyBottom = nyTop - 2.0f * invRows;
      const float planeTop = tanHalfFov * nyTop;
      const float planeBottom = tanHalfFov * nyBottom;
      const float lenTop = std::sqrt(1.0f + planeTop * planeTop);
      const float lenBottom = std::sqrt(1.0f + planeBottom * planeBottom);
      for (UINT tx = 0; tx < tileCols; ++tx) {
        const UINT tileIndex = ty * tileCols + tx;
        const float nxLeft = -1.0f + 2.0f * static_cast<float>(tx) * invCols;
        const float nxRight = nxLeft + 2.0f * invCols;
        const float planeLeft = tanHalfFovX * nxLeft;
        const float planeRight = tanHalfFovX * nxRight;
        const float lenLeft = std::sqrt(1.0f + planeLeft * planeLeft);
        const float lenRight = std::sqrt(1.0f + planeRight * planeRight);
        UINT candidateCount = 0;
        for (UINT i = 0; i < activeLights; ++i) {
          const float x = lightViewX[i];
          const float y = lightViewY[i];
          const float z = lightViewZ[i];
          const float r = lightCullRadius[i];
          // Tile frustum: 4 side planes through the camera eye (view basis: x right, y up, z forward).
          if (x - planeLeft * z < -r * lenLeft) continue;
          if (-x + planeRight * z < -r * lenRight) continue;
          if (y - planeBottom * z < -r * lenBottom) continue;
          if (-y + planeTop * z < -r * lenTop) continue;
          candidates[candidateCount++] = i;
        }
        UINT storeCount = candidateCount;
        if (candidateCount > tileCap) {
          // Deterministic overflow policy: mark the frame for the shader's all-lights fallback (brute force over
          // up to kMaxSceneLights). Tile lists stay in bounds and the rendered result stays identical to no culling.
          ++overflowTiles;
          overCapCandidates += candidateCount - tileCap;
          tileFallback = true;
          storeCount = tileCap;
        }
        gpuTiles[tileIndex].offset = indexCursor;
        gpuTiles[tileIndex].count = storeCount;
        for (UINT ci = 0; ci < storeCount; ++ci) gpuIndices[indexCursor + ci] = candidates[ci];
        indexCursor += storeCount;
        tileRefs += storeCount;
        if (storeCount > tileMax) tileMax = storeCount;
      }
    }
  }
  lastActiveLights_ = activeLights;
  lastLightTileRefs_ = tileRefs;
  lastLightTileMax_ = tileMax;
  lastLightTileOverflowTiles_ = overflowTiles;
  lastLightTileOverflowCandidates_ = overCapCandidates;
  lastLightFallback_ = tileFallback;

  // ------------------------------------------------------------ Frame constants -> ring slot
  {
    frameSlot_++;
    FrameConstants fc{};
    XMStoreFloat4x4(&fc.viewProj, vpM);
    for (int c = 0; c < static_cast<int>(kMaxShadowCascades); ++c) {
      const int src = std::min(c, cascadeCount - 1);
      fc.lightViewProj[c] = cascadeVP[src];
      fc.cascadeSplits[c] = cascadeSplitFar[c];
      fc.cascadeBias[c] = cascadeBias[src];
    }
    fc.cascadeParams[0] = static_cast<float>(cascadeCount);
    fc.cascadeParams[1] = kShadowBlendFraction;
    fc.cascadeParams[2] = 0.0f;
    fc.cascadeParams[3] = 0.0f;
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
    fc.shadowParams[0] = 1.0f / static_cast<float>(shadowSize_);
    fc.shadowParams[1] = 0.0f;
    fc.shadowParams[2] = kShadowNormalOffset;
    fc.shadowParams[3] = 1.0f;
    fc.lightParams[0] = static_cast<float>(activeLights);
    fc.lightParams[1] = static_cast<float>(tileCols);
    fc.lightParams[2] = static_cast<float>(tileRows);
    // w == 0 signals the shader's all-lights fallback (some tile exceeded kMaxLightsPerTile).
    fc.lightParams[3] = tileFallback ? 0.0f : static_cast<float>(tileCap);
    fc.grade[0] = std::clamp(rc.exposure, 0.1f, 4.0f);
    fc.grade[1] = std::clamp(rc.saturation, 0.0f, 2.0f);
    fc.grade[2] = std::clamp(rc.contrast, 0.5f, 2.0f);
    fc.grade[3] = 1.0f;
    // Sprint 29: SSAO / environment-map parameters.
    XMStoreFloat4x4(&fc.invViewProj, invVpM);
    fc.screenParams[0] = 1.0f / static_cast<float>(renderWidth_);
    fc.screenParams[1] = 1.0f / static_cast<float>(renderHeight_);
    fc.screenParams[2] = static_cast<float>(renderWidth_);
    fc.screenParams[3] = static_cast<float>(renderHeight_);
    fc.aoParams[0] = aoStrength;
    fc.aoParams[1] = aoRadius;
    fc.aoParams[2] = kAoBiasWorld;
    fc.aoParams[3] = 0.0f;
    fc.envParams[0] = envMapEnabled ? 1.0f : 0.0f;
    fc.envParams[1] = envIntensity;
    fc.envParams[2] = 0.0f;
    fc.envParams[3] = 0.0f;
    // Camera right/up for billboard particles and light tile basis (computed once above).
    fc.camRight[0] = camRightF.x;
    fc.camRight[1] = camRightF.y;
    fc.camRight[2] = camRightF.z;
    fc.camRight[3] = 0.0f;
    fc.camUp[0] = camUpF.x;
    fc.camUp[1] = camUpF.y;
    fc.camUp[2] = camUpF.z;
    fc.camUp[3] = 0.0f;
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
  auto entityMaxScale = [](const DrawItem& it) {
    return std::max(std::fabs(it.scale.x), std::max(std::fabs(it.scale.y), std::fabs(it.scale.z)));
  };
  auto setInstanceArgs = [&](const UINT start, const UINT mode, const UINT pad0 = 0u, const UINT pad1 = 0u) {
    const UINT args[4] = {start, mode, pad0, pad1};
    cmd->SetGraphicsRoot32BitConstants(9, 4, args, 0);
  };

  // ------------------------------------------------------------ Sprint 24: culling + instancing setup
  XMFLOAT4X4 vpMf{};
  XMStoreFloat4x4(&vpMf, vpM);
  FrustumPlane viewPlanes[6]{};
  extractFrustumPlanes(vpMf, viewPlanes);
  auto sphereVisible = [&](const FrustumPlane planes[6], const float cx, const float cy, const float cz,
                           const float radius, const float margin) {
    if (!cullingEnabled_) return true;
    return !sphereCulled(planes, cx, cy, cz, radius + margin);
  };

  // Sprint 28: shadow region holds one capacity-sized sub-range per cascade; main/sprite region follows.
  const UINT shadowRegionCapacity = kInstanceCapacity * kMaxShadowCascades;
  const UINT perSlotInstances = shadowRegionCapacity + kInstanceCapacity;
  const UINT64 slotInstanceBytes = static_cast<UINT64>(perSlotInstances) * sizeof(InstanceData);
  InstanceData* slotInstances =
      reinterpret_cast<InstanceData*>(instanceMapped_ + static_cast<size_t>(slot) * slotInstanceBytes);
  const D3D12_GPU_VIRTUAL_ADDRESS instanceAddr =
      instanceBuffer_->GetGPUVirtualAddress() + static_cast<UINT64>(slot) * slotInstanceBytes;
  const D3D12_GPU_VIRTUAL_ADDRESS skinOutBaseVA = skinOutBuf_[slot]->GetGPUVirtualAddress();

  UINT frameCulledView = 0;
  UINT frameCulledShadow = 0;

  // Compact gathered instances into contiguous per-group ranges inside instanceCompactScratch_.
  auto compactGroups = [&](const std::vector<InstanceData>& staging, const std::vector<UINT>& owners, auto& groups) {
    UINT cursor = 0;
    for (auto& g : groups) {
      g.first = cursor;
      cursor += g.count;
    }
    std::vector<UINT> writePos(groups.size(), 0);
    for (size_t i = 0; i < groups.size(); ++i) writePos[i] = groups[i].first;
    instanceCompactScratch_.resize(staging.size());
    for (size_t i = 0; i < staging.size(); ++i) {
      const UINT g = owners[i];
      instanceCompactScratch_[writePos[g]++] = staging[i];
    }
  };

  // ------------------------------------------------------------ Sprint 36: skeletal animation prepare
  // One character = one DrawItem with a skinned model. Characters outside the camera AND every shadow
  // cascade are skipped before pose evaluation/deformation. Accepted characters are posed once and either
  // dispatched to the compute skinning shader (GPU path) or deformed into the CPU vertex ring (--cpu-skin).
  struct GpuSkinInstance {
    int modelIndex = -1;
    int pieceIndex = -1;
    int partIndex = -1;
    XMFLOAT4X4 model{};
    XMFLOAT4 color{};
    XMFLOAT4 emissive{};
    XMFLOAT4 extra{};
    bool cameraVisible = false;
    UINT cascadeMask = 0;
    UINT outputBase = 0;
  };
  struct GpuSkinChar {
    int modelIndex = -1;
    UINT outputBase = 0;
    UINT paletteBase = 0;
    UINT vertexCount = 0;
    UINT paletteSize = 0;
  };
  skinnedDraws_.clear();
  lastSkinnedChars_ = 0;
  lastGpuSkinDispatches_ = 0;
  lastSkinVertexCapSkips_ = 0;
  lastSkinBoneCapSkips_ = 0;
  lastSkinPrepareCpuMs_ = 0.0;
  lastSkinDispatchRecordMs_ = 0.0;
  std::vector<GpuSkinInstance> gpuSkinInstances;
  std::vector<GpuSkinChar> gpuSkinChars;
  if (hasSkinnedModels_) {
  const auto skinPrepStart = std::chrono::steady_clock::now();

  if (!gpuSkinEnabled_) {
    UINT64 requiredBytes = 0;
    for (const DrawItem& it : items) {
      if (it.modelId < 0) continue;
      const int mi = cachedModelId(it.modelId);
      if (mi < 0) continue;
      const ModelEntry& me = *models_[mi];
      if (!me.hasSkin) continue;
      for (const SkinPiece& piece : me.skinPieces) {
        const UINT64 bytes = static_cast<UINT64>(piece.vertexCount) * sizeof(GltfVertex);
        requiredBytes += (bytes + 15u) & ~static_cast<UINT64>(15u);
      }
    }
    ensureSkinnedVbCapacity(slot, requiredBytes);
  }
  const SkinnedVb& skVb = skinnedVb_[slot];
  const D3D12_GPU_VIRTUAL_ADDRESS skGpuBase = skVb.buf ? skVb.buf->GetGPUVirtualAddress() : 0;
  UINT64 skCursor = 0;
  UINT gpuVertexCursor = 0;
  UINT gpuPaletteCursor = 0;
  XMFLOAT4X4* const paletteSlotBase =
      skinPaletteMapped_ ? reinterpret_cast<XMFLOAT4X4*>(skinPaletteMapped_ + static_cast<size_t>(slot) * kSkinPaletteSlotBytes)
                         : nullptr;

  for (const DrawItem& it : items) {
    if (it.modelId < 0) continue;
    const int mi = cachedModelId(it.modelId);
    if (mi < 0) continue;
    const ModelEntry& me = *models_[mi];
    if (!me.hasSkin) continue;
    const XMMATRIX entMX = entityMatrix(it);
    XMFLOAT4X4 entM{};
    XMStoreFloat4x4(&entM, entMX);
    const float ms = entityMaxScale(it);
    const XMVECTOR cw = XMVector3Transform(
        XMVectorSet(me.skinBoundCenter[0], me.skinBoundCenter[1], me.skinBoundCenter[2], 1.0f), entMX);
    const float cx = XMVectorGetX(cw), cy = XMVectorGetY(cw), cz = XMVectorGetZ(cw);
    const float radius = me.skinBoundRadius * ms;
    const bool cameraVisible = sphereVisible(viewPlanes, cx, cy, cz, radius, kViewCullMargin);
    if (!cameraVisible) ++frameCulledView;
    UINT cascadeMask = 0;
    for (int c = 0; c < cascadeCount; ++c) {
      if (sphereVisible(cascadePlanes[c], cx, cy, cz, radius, kShadowCullMargin))
        cascadeMask |= (1u << static_cast<UINT>(c));
      else
        ++frameCulledShadow;
    }
    if (!cameraVisible && cascadeMask == 0) continue;

    // Resolve the requested clip once per entity; unknown clips fall back to the bind pose (warn once).
    auto resolveClip = [&](const std::string& name, float clock, bool loop, float& outTime) -> const GltfAnimation* {
      for (const GltfAnimation& a : me.animations) {
        if (a.name != name) continue;
        outTime = clock;
        if (a.duration > 1e-6f) {
          if (loop) {
            outTime = std::fmod(clock, a.duration);
            if (outTime < 0.0f) outTime += a.duration;
          } else {
            outTime = std::clamp(clock, 0.0f, a.duration);
          }
        } else {
          outTime = 0.0f;
        }
        return &a;
      }
      const std::string key = me.path + "|" + name;
      if (warnedClipKeys_.insert(key).second)
        addAssetMessage("model animation clip not found ('" + name + "'): " + me.path);
      return nullptr;
    };
    std::vector<GltfClipLayer> layers;
    if (it.anim && !it.animClip.empty()) {
      // Sprint 33: outgoing clips of running crossfades first, then the current clip on top.
      for (const AnimPoseLayer& l : it.animOutgoing) {
        GltfClipLayer layer;
        layer.anim = resolveClip(l.clip, l.clock, it.animLoop, layer.time);
        layer.blend = l.blend;
        layers.push_back(layer);
      }
      GltfClipLayer current;
      current.anim = resolveClip(it.animClip, it.animClock, it.animLoop, current.time);
      current.blend = it.animBlend;
      layers.push_back(current);
    }
    const std::vector<XMMATRIX> nodeWorlds = evaluateNodeWorlds(me.nodes, layers);

    auto pushStaticParts = [&]() {
      for (const int ii : me.skinStaticInstances) {
        const ModelInstance& inst = me.instances[static_cast<size_t>(ii)];
        if (inst.part < 0 || inst.part >= static_cast<int>(me.parts.size())) continue;
        const ModelPart& part = me.parts[static_cast<size_t>(inst.part)];
        const bool animated = !layers.empty() && inst.node >= 0 && static_cast<size_t>(inst.node) < nodeWorlds.size();
        const XMMATRIX partM = animated ? nodeWorlds[static_cast<size_t>(inst.node)] : XMLoadFloat4x4(&inst.matrix);
        SkinnedPartDraw sd;
        sd.item = &it;
        sd.modelIndex = mi;
        sd.partIndex = inst.part;
        sd.vbv = part.vbv;
        XMStoreFloat4x4(&sd.world, partM * entMX);
        sd.cascadeMask = cascadeMask;
        sd.cameraVisible = cameraVisible;
        skinnedDraws_.push_back(sd);
      }
    };

    if (gpuSkinEnabled_) {
      bool skip = false;
      if (me.paletteSize == 0 || gpuPaletteCursor + me.paletteSize > kMaxSkinnedBonesPerSlot) {
        ++lastSkinBoneCapSkips_;
        skip = true;
        const std::string key = me.path + "|<skin-bones-full>";
        if (warnedClipKeys_.insert(key).second)
          addAssetMessage("skinned bone palette full (cap " + std::to_string(kMaxSkinnedBonesPerSlot) +
                          " bones per frame slot); character skipped: " + me.path);
      }
      const UINT alignedVertexBase = (gpuVertexCursor + 15u) & ~15u;
      if (me.skinVertexCount == 0 || alignedVertexBase + me.skinVertexCount > kMaxSkinnedVerticesPerSlot) {
        ++lastSkinVertexCapSkips_;
        skip = true;
        const std::string key = me.path + "|<skin-vertices-full>";
        if (warnedClipKeys_.insert(key).second)
          addAssetMessage("skinned vertex buffer full (cap " + std::to_string(kMaxSkinnedVerticesPerSlot) +
                          " vertices per frame slot); character skipped: " + me.path);
      }
      if (skip) continue;
      const UINT outputBase = alignedVertexBase;
      const UINT paletteBase = gpuPaletteCursor;
      gpuVertexCursor = outputBase + me.skinVertexCount;
      gpuPaletteCursor = paletteBase + me.paletteSize;
      // Upload the character's palette matrices (inverseBind * jointWorld) into the frame slot's ring.
      for (size_t s = 0; s < me.skins.size(); ++s) {
        const GltfSkin& skin = me.skins[s];
        const UINT base = paletteBase + static_cast<UINT>(me.skinJointBase[s]);
        for (size_t j = 0; j < skin.joints.size(); ++j) {
          XMMATRIX m = XMMatrixIdentity();
          const int jointNode = skin.joints[j];
          if (jointNode >= 0 && static_cast<size_t>(jointNode) < nodeWorlds.size()) {
            XMFLOAT4X4 ibmF{};
            std::memcpy(&ibmF, skin.inverseBindMatrices[j].data(), 16 * sizeof(float));
            m = XMLoadFloat4x4(&ibmF) * nodeWorlds[static_cast<size_t>(jointNode)];
          }
          XMStoreFloat4x4(&paletteSlotBase[base + j], m);
        }
      }
      ++lastSkinnedChars_;
      GpuSkinChar gc;
      gc.modelIndex = mi;
      gc.outputBase = outputBase;
      gc.paletteBase = paletteBase;
      gc.vertexCount = me.skinVertexCount;
      gc.paletteSize = me.paletteSize;
      gpuSkinChars.push_back(gc);
      pushStaticParts();
      for (size_t pi = 0; pi < me.skinPieces.size(); ++pi) {
        const SkinPiece& piece = me.skinPieces[pi];
        if (piece.partIndex < 0 || piece.partIndex >= static_cast<int>(me.parts.size())) continue;
        const ModelPart& part = me.parts[static_cast<size_t>(piece.partIndex)];
        GpuSkinInstance gi;
        gi.modelIndex = mi;
        gi.pieceIndex = static_cast<int>(pi);
        gi.partIndex = piece.partIndex;
        gi.model = entM;
        gi.color = XMFLOAT4(part.baseColor[0] * it.color.x, part.baseColor[1] * it.color.y,
                            part.baseColor[2] * it.color.z, part.hasNormal ? 1.0f : 0.0f);
        gi.emissive = XMFLOAT4(it.emissive.x, it.emissive.y, it.emissive.z, 0.0f);
        gi.extra = XMFLOAT4(it.emissiveIntensity, 1.0f, static_cast<float>(outputBase), 0.0f);
        gi.cameraVisible = cameraVisible;
        gi.cascadeMask = cascadeMask;
        gi.outputBase = outputBase;
        gpuSkinInstances.push_back(gi);
      }
    } else {
      ++lastSkinnedChars_;
      pushStaticParts();
      int cachedSkin = -2;
      std::vector<XMFLOAT4X4> palette;
      for (const SkinPiece& piece : me.skinPieces) {
        if (piece.partIndex < 0 || piece.partIndex >= static_cast<int>(me.parts.size())) continue;
        const ModelPart& part = me.parts[static_cast<size_t>(piece.partIndex)];
        if (!part.skinned || part.cpuVertices.size() != part.cpuSkin.size()) continue;
        if (piece.skinIndex != cachedSkin) {
          palette = buildSkinPalette(me.skins, piece.skinIndex, nodeWorlds);
          cachedSkin = piece.skinIndex;
        }
        if (palette.empty()) continue;
        const UINT vertexCount = static_cast<UINT>(part.cpuVertices.size());
        const UINT64 bytes = static_cast<UINT64>(vertexCount) * sizeof(GltfVertex);
        skCursor = (skCursor + 15u) & ~static_cast<UINT64>(15u);
        if (skCursor + bytes > skVb.capacity) {
          const std::string key = me.path + "|<skinned-buffer-full>";
          if (warnedClipKeys_.insert(key).second)
            addAssetMessage("skinned vertex buffer full; extra skinned parts skipped: " + me.path);
          continue;
        }
        skinGltfVertices(part.cpuVertices, part.cpuSkin, palette, reinterpret_cast<GltfVertex*>(skVb.mapped + skCursor));
        SkinnedPartDraw sd;
        sd.item = &it;
        sd.modelIndex = mi;
        sd.partIndex = piece.partIndex;
        sd.world = entM;
        sd.vbv.BufferLocation = skGpuBase + skCursor;
        sd.vbv.SizeInBytes = static_cast<UINT>(bytes);
        sd.vbv.StrideInBytes = sizeof(GltfVertex);
        sd.cascadeMask = cascadeMask;
        sd.cameraVisible = cameraVisible;
        skinnedDraws_.push_back(sd);
        skCursor += bytes;
      }
    }
  }

  lastSkinPrepareCpuMs_ =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - skinPrepStart).count();
  const auto skinDispatchStart = std::chrono::steady_clock::now();
  // Record one compute dispatch per accepted character (deform once, reuse in shadow/depth/main).
  if (!gpuSkinChars.empty()) {
    if (skinOutState_[slot] != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
      D3D12_RESOURCE_BARRIER b = makeTransition(skinOutBuf_[slot].Get(), skinOutState_[slot],
                                                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      cmd->ResourceBarrier(1, &b);
      skinOutState_[slot] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }
    cmd->SetComputeRootSignature(skinRootSig_.Get());
    cmd->SetPipelineState(skinComputePso_.Get());
    const D3D12_GPU_VIRTUAL_ADDRESS palSlotBaseVA =
        skinPaletteBuf_->GetGPUVirtualAddress() + static_cast<UINT64>(slot) * kSkinPaletteSlotBytes;
    for (const GpuSkinChar& gc : gpuSkinChars) {
      const ModelEntry& me = *models_[gc.modelIndex];
      const D3D12_GPU_VIRTUAL_ADDRESS srcVA = me.skinSourceBuf->GetGPUVirtualAddress();
      const D3D12_GPU_VIRTUAL_ADDRESS palVA = palSlotBaseVA + static_cast<UINT64>(gc.paletteBase) * 16u * sizeof(float);
      const D3D12_GPU_VIRTUAL_ADDRESS outVA = skinOutBaseVA + static_cast<UINT64>(gc.outputBase) * sizeof(SkinVertexOut);
      cmd->SetComputeRootShaderResourceView(0, srcVA);
      cmd->SetComputeRootUnorderedAccessView(1, outVA);
      cmd->SetComputeRootShaderResourceView(2, palVA);
      const UINT params[4] = {gc.vertexCount, gc.paletteSize, 0u, 0u};
      cmd->SetComputeRoot32BitConstants(3, 4, params, 0);
      cmd->Dispatch((gc.vertexCount + 63u) / 64u, 1, 1);
      ++lastGpuSkinDispatches_;
    }
    D3D12_RESOURCE_BARRIER b = makeTransition(skinOutBuf_[slot].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    cmd->ResourceBarrier(1, &b);
    skinOutState_[slot] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  }
  lastSkinDispatchRecordMs_ =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - skinDispatchStart).count();
  }  // hasSkinnedModels_

  // ------------------------------------------------------------ Gather shadow casters per cascade (light-space culling)
  struct ShadowCaster {
    XMFLOAT4X4 model{};
    float cx = 0.0f, cy = 0.0f, cz = 0.0f, radius = 0.0f;
    bool isModel = false;
    bool gpuSkinned = false;  // Sprint 36: per-cascade mask already culled during skin prep
    int skinPiece = -1;
    UINT cascadeMask = 0;
    UINT skinOutputBase = 0;
    MeshKind mesh = MeshKind::Cube;
    int modelIndex = -1;
    int partIndex = -1;
  };
  struct ShadowCascadeDraw {
    std::vector<ShadowGroup> groups;
    UINT instanceBase = 0;
    UINT instanceCount = 0;
  };
  std::vector<ShadowCaster> shadowCasters;
  shadowCasters.reserve(items.size());
  for (const DrawItem& it : items) {
    if (it.grid || it.sprite || it.opacity < 0.999f) continue;  // floor/particles/transparent objects do not cast shadows
    if (it.modelId >= 0) {
      const int mi = cachedModelId(it.modelId);
      if (mi < 0) continue;  // failed models do not cast shadows (same as Sprint 23 / the overflow path)
      const ModelEntry& me = *models_[mi];
      if (me.hasSkin) continue;  // Sprint 32: skinned models are drawn by the dedicated CPU-skinned block
      const XMMATRIX entM = entityMatrix(it);
      const float ms = entityMaxScale(it);
      for (const ModelInstance& inst : me.instances) {
        if (inst.part < 0 || inst.part >= static_cast<int>(me.parts.size())) continue;
        const XMVECTOR c = XMVector3Transform(
            XMVectorSet(inst.boundCenter[0], inst.boundCenter[1], inst.boundCenter[2], 1.0f), entM);
        ShadowCaster sc;
        sc.cx = XMVectorGetX(c); sc.cy = XMVectorGetY(c); sc.cz = XMVectorGetZ(c);
        sc.radius = inst.boundRadius * ms;
        sc.isModel = true;
        sc.modelIndex = mi;
        sc.partIndex = inst.part;
        XMStoreFloat4x4(&sc.model, XMLoadFloat4x4(&inst.matrix) * entM);
        shadowCasters.push_back(sc);
      }
      continue;
    }
    const MeshKind kind = it.mesh;
    ShadowCaster sc;
    sc.cx = it.pos.x; sc.cy = it.pos.y; sc.cz = it.pos.z;
    sc.radius = kMeshBoundRadius[static_cast<int>(kind)] * entityMaxScale(it);
    sc.isModel = false;
    sc.mesh = kind;
    XMStoreFloat4x4(&sc.model, entityMatrix(it));
    shadowCasters.push_back(sc);
  }
  // Sprint 36: GPU-skinned character pieces are casters per cascade from the precomputed cascade mask.
  if (!gpuSkinInstances.empty()) {
    for (const GpuSkinInstance& si : gpuSkinInstances) {
      ShadowCaster sc;
      sc.isModel = true;
      sc.gpuSkinned = true;
      sc.skinPiece = si.pieceIndex;
      sc.modelIndex = si.modelIndex;
      sc.partIndex = si.partIndex;
      sc.model = si.model;
      sc.cascadeMask = si.cascadeMask;
      sc.skinOutputBase = si.outputBase;
      shadowCasters.push_back(sc);
    }
  }

  std::vector<ShadowCascadeDraw> shadowCascadeDraws(static_cast<size_t>(cascadeCount));
  std::unordered_map<ModelPartKey, int, ModelPartKeyHash> shadowModelMap;
  shadowModelMap.reserve(64);
  bool shadowInstanced = true;
  UINT shadowInstanceTotal = 0;
  for (int c = 0; c < cascadeCount; ++c) {
    ShadowCascadeDraw& cd = shadowCascadeDraws[static_cast<size_t>(c)];
    cd.instanceBase = shadowInstanceTotal;
    shadowInstanceScratch_.clear();
    instanceOwnerScratch_.clear();
    shadowModelMap.clear();
    int shadowProcSlot[4] = {-1, -1, -1, -1};
    for (const ShadowCaster& sc : shadowCasters) {
      if (sc.gpuSkinned) {
        if ((sc.cascadeMask & (1u << static_cast<UINT>(c))) == 0) continue;  // already counted per cascade
      } else if (!sphereVisible(cascadePlanes[c], sc.cx, sc.cy, sc.cz, sc.radius, kShadowCullMargin)) {
        ++frameCulledShadow;
        continue;
      }
      int gi = -1;
      if (sc.isModel) {
        const int keyPart = sc.gpuSkinned ? (-1 - sc.skinPiece) : sc.partIndex;
        const ModelPartKey key{sc.modelIndex, keyPart};
        const auto fit = shadowModelMap.find(key);
        if (fit == shadowModelMap.end()) {
          gi = static_cast<int>(cd.groups.size());
          ShadowGroup g;
          g.isModel = true;
          g.gpuSkinned = sc.gpuSkinned;
          g.skinPiece = sc.skinPiece;
          g.modelIndex = sc.modelIndex;
          g.partIndex = sc.partIndex;
          cd.groups.push_back(g);
          shadowModelMap.emplace(key, gi);
        } else {
          gi = fit->second;
        }
      } else {
        const int meshIdx = static_cast<int>(sc.mesh);
        gi = shadowProcSlot[meshIdx];
        if (gi < 0) {
          gi = static_cast<int>(cd.groups.size());
          ShadowGroup g;
          g.isModel = false;
          g.mesh = sc.mesh;
          cd.groups.push_back(g);
          shadowProcSlot[meshIdx] = gi;
        }
      }
      cd.groups[static_cast<size_t>(gi)].count++;
      InstanceData data{};
      data.model = sc.model;
      if (sc.gpuSkinned) data.extra.z = static_cast<float>(sc.skinOutputBase);
      shadowInstanceScratch_.push_back(data);
      instanceOwnerScratch_.push_back(static_cast<UINT>(gi));
    }
    cd.instanceCount = static_cast<UINT>(shadowInstanceScratch_.size());
    if (!shadowInstanceScratch_.empty()) {
      if (!shadowInstanced || shadowInstanceTotal + cd.instanceCount > shadowRegionCapacity) {
        shadowInstanced = false;
      } else {
        compactGroups(shadowInstanceScratch_, instanceOwnerScratch_, cd.groups);
        std::memcpy(slotInstances + shadowInstanceTotal, instanceCompactScratch_.data(),
                    shadowInstanceScratch_.size() * sizeof(InstanceData));
        shadowInstanceTotal += cd.instanceCount;
      }
    }
  }

  // ------------------------------------------------------------ Gather opaque main-pass instances (camera frustum)
  mainInstanceScratch_.clear();
  instanceOwnerScratch_.clear();
  std::vector<OpaqueGroup> mainGroups;
  mainGroups.reserve(128);
  std::unordered_map<ProcMatKey, int, ProcMatKeyHash> procGroupMap;
  procGroupMap.reserve(256);
  std::unordered_map<ModelPartKey, int, ModelPartKeyHash> modelGroupMap;
  modelGroupMap.reserve(256);
  for (const DrawItem& it : items) {
    if (it.sprite) continue;  // additive billboards are drawn in the particle pass below
    if (it.modelId < 0 && it.opacity < 0.999f) continue;  // alpha-blended transparent meshes use the transparent pass
    if (it.modelId >= 0) {
      const int mi = cachedModelId(it.modelId);
      if (mi >= 0) {
        const ModelEntry& me = *models_[mi];
        if (me.hasSkin) continue;  // Sprint 32: drawn by the dedicated CPU-skinned block
        const XMMATRIX entM = entityMatrix(it);
        const float ms = entityMaxScale(it);
        for (const ModelInstance& inst : me.instances) {
          if (inst.part < 0 || inst.part >= static_cast<int>(me.parts.size())) continue;
          const XMVECTOR c = XMVector3Transform(
              XMVectorSet(inst.boundCenter[0], inst.boundCenter[1], inst.boundCenter[2], 1.0f), entM);
          if (!sphereVisible(viewPlanes, XMVectorGetX(c), XMVectorGetY(c), XMVectorGetZ(c), inst.boundRadius * ms,
                             kViewCullMargin)) {
            ++frameCulledView;
            continue;
          }
          const ModelPart& part = me.parts[inst.part];
          const ModelPartKey key{mi, inst.part};
          int gi = -1;
          const auto fit = modelGroupMap.find(key);
          if (fit == modelGroupMap.end()) {
            gi = static_cast<int>(mainGroups.size());
            OpaqueGroup g;
            g.isModel = true;
            g.modelIndex = mi;
            g.partIndex = inst.part;
            g.b2[0] = 0.0f; g.b2[1] = 0.0f; g.b2[2] = 0.0f; g.b2[3] = part.hasNormal ? 1.0f : 0.0f;
            g.b2[4] = part.metallic; g.b2[5] = part.roughness;
            g.b2[6] = part.hasNormal ? 1.0f : 0.0f;
            g.b2[7] = part.hasOrm ? (part.ormHasAo ? kOrmWithAo : kOrmNoAo) : 0.0f;
            g.b2[8] = 1.0f;
            g.b2[9] = 1.0f;
            g.b2[10] = 1.0f;  // Sprint 29: AO enabled for opaque geometry
            g.b2[11] = 0.0f;
            mainGroups.push_back(g);
            modelGroupMap.emplace(key, gi);
          } else {
            gi = fit->second;
          }
          mainGroups[gi].count++;
          InstanceData data{};
          XMStoreFloat4x4(&data.model, XMLoadFloat4x4(&inst.matrix) * entM);
          data.color = XMFLOAT4(part.baseColor[0] * it.color.x, part.baseColor[1] * it.color.y,
                                part.baseColor[2] * it.color.z, part.hasNormal ? 1.0f : 0.0f);
          data.emissive = XMFLOAT4(it.emissive.x, it.emissive.y, it.emissive.z, 0.0f);
          data.extra = XMFLOAT4(it.emissiveIntensity, 1.0f, 0.0f, 0.0f);  // extra.y = AO enabled
          mainInstanceScratch_.push_back(data);
          instanceOwnerScratch_.push_back(static_cast<UINT>(gi));
        }
        continue;
      }
      // Failed model -> magenta cube fallback (same as before).
    }
    const MeshKind kind = it.modelId < 0 ? it.mesh : MeshKind::Cube;
    const float r = kMeshBoundRadius[static_cast<int>(kind)] * entityMaxScale(it);
    if (!sphereVisible(viewPlanes, it.pos.x, it.pos.y, it.pos.z, r, kViewCullMargin)) {
      ++frameCulledView;
      continue;
    }
    Vec3 color = it.color;
    if (it.modelId >= 0) color = Vec3(1.0f, 0.1f, 0.8f);
    bool normalOk = false;
    bool ormOk = false;
    const UINT texSrv = cachedTextureId(it.textureId);
    const UINT normalSrv = cachedTextureId(it.normalTextureId, flatNormalSrv_, &normalOk, TextureKind::Normal);
    const UINT ormSrv = cachedTextureId(it.ormTextureId, defaultOrmSrv_, &ormOk, TextureKind::Orm);
    ProcMatKey key;
    key.mesh = static_cast<uint32_t>(kind);
    key.tex = texSrv;
    key.normal = normalSrv;
    key.orm = ormSrv;
    key.flags = (normalOk ? 1u : 0u) | (ormOk ? 2u : 0u);
    key.metallicBits = floatBits(it.metallic);
    key.roughnessBits = floatBits(it.roughness);
    int gi = -1;
    const auto fit = procGroupMap.find(key);
    if (fit == procGroupMap.end()) {
      gi = static_cast<int>(mainGroups.size());
      OpaqueGroup g;
      g.isModel = false;
      g.mesh = kind;
      g.texSrv = texSrv;
      g.normalSrv = normalSrv;
      g.ormSrv = ormSrv;
      g.b2[4] = it.metallic;
      g.b2[5] = it.roughness;
      g.b2[6] = normalOk ? 1.0f : 0.0f;
      g.b2[7] = ormOk ? kOrmWithAo : 0.0f;
      g.b2[8] = 1.0f;
      g.b2[9] = 1.0f;
      g.b2[10] = 1.0f;  // Sprint 29: AO enabled for opaque geometry
      g.b2[11] = 0.0f;
      mainGroups.push_back(g);
      procGroupMap.emplace(key, gi);
    } else {
      gi = fit->second;
    }
    mainGroups[gi].count++;
    InstanceData data{};
    XMStoreFloat4x4(&data.model, entityMatrix(it));
    data.color = XMFLOAT4(color.x, color.y, color.z, 0.0f);
    data.emissive = XMFLOAT4(it.emissive.x, it.emissive.y, it.emissive.z, it.grid ? 1.0f : 0.0f);
    data.extra = XMFLOAT4(it.emissiveIntensity, 1.0f, 0.0f, 0.0f);  // extra.y = AO enabled
    mainInstanceScratch_.push_back(data);
    instanceOwnerScratch_.push_back(static_cast<UINT>(gi));
  }

  // Sprint 36: GPU-skinned character parts (camera-visible) join the opaque instance groups.
  if (!gpuSkinInstances.empty()) {
    std::unordered_map<ModelPartKey, int, ModelPartKeyHash> skinGroupMap;
    skinGroupMap.reserve(64);
    for (const GpuSkinInstance& si : gpuSkinInstances) {
      if (!si.cameraVisible) continue;
      const ModelEntry& me = *models_[si.modelIndex];
      const SkinPiece& piece = me.skinPieces[static_cast<size_t>(si.pieceIndex)];
      const ModelPart& part = me.parts[static_cast<size_t>(piece.partIndex)];
      const ModelPartKey key{si.modelIndex, -1 - si.pieceIndex};
      int gi = -1;
      const auto fit = skinGroupMap.find(key);
      if (fit == skinGroupMap.end()) {
        gi = static_cast<int>(mainGroups.size());
        OpaqueGroup g;
        g.isModel = true;
        g.gpuSkinned = true;
        g.skinPiece = si.pieceIndex;
        g.modelIndex = si.modelIndex;
        g.partIndex = si.partIndex;
        g.b2[0] = 0.0f; g.b2[1] = 0.0f; g.b2[2] = 0.0f; g.b2[3] = part.hasNormal ? 1.0f : 0.0f;
        g.b2[4] = part.metallic; g.b2[5] = part.roughness;
        g.b2[6] = part.hasNormal ? 1.0f : 0.0f;
        g.b2[7] = part.hasOrm ? (part.ormHasAo ? kOrmWithAo : kOrmNoAo) : 0.0f;
        g.b2[8] = 1.0f;
        g.b2[9] = 1.0f;
        g.b2[10] = 1.0f;
        g.b2[11] = 0.0f;
        mainGroups.push_back(g);
        skinGroupMap.emplace(key, gi);
      } else {
        gi = fit->second;
      }
      mainGroups[static_cast<size_t>(gi)].count++;
      InstanceData data{};
      data.model = si.model;
      data.color = si.color;
      data.emissive = si.emissive;
      data.extra = si.extra;
      mainInstanceScratch_.push_back(data);
      instanceOwnerScratch_.push_back(static_cast<UINT>(gi));
    }
  }

  // Additive billboard particles share the same per-slot instance buffer.
  // Sprint 38: particles are grouped by sprite texture SRV so t0 is rebound per batch in the particle pass.
  spriteInstanceScratch_.clear();
  std::vector<SpriteGroup> spriteGroups;
  spriteGroups.reserve(16);
  std::unordered_map<UINT, int> spriteGroupMap;
  std::vector<UINT> spriteOwners;
  for (const DrawItem& it : items) {
    if (!it.sprite) continue;
    const float r = kMeshBoundRadius[static_cast<int>(MeshKind::Plane)] * entityMaxScale(it);
    if (!sphereVisible(viewPlanes, it.pos.x, it.pos.y, it.pos.z, r, kViewCullMargin)) {
      ++frameCulledView;
      continue;
    }
    const UINT texSrv = cachedTextureId(it.textureId, kDefaultWhiteSrv);
    int gi = -1;
    const auto sit = spriteGroupMap.find(texSrv);
    if (sit == spriteGroupMap.end()) {
      gi = static_cast<int>(spriteGroups.size());
      SpriteGroup sg;
      sg.texSrv = texSrv;
      spriteGroups.push_back(sg);
      spriteGroupMap.emplace(texSrv, gi);
    } else {
      gi = sit->second;
    }
    spriteGroups[static_cast<size_t>(gi)].count++;
    InstanceData data{};
    XMStoreFloat4x4(&data.model, entityMatrix(it));
    data.color = XMFLOAT4(it.color.x, it.color.y, it.color.z, 0.0f);
    data.emissive = XMFLOAT4(it.emissive.x, it.emissive.y, it.emissive.z, 0.0f);
    // Sprint 39: extra.x = emissiveIntensity, extra.y = soft particle depth fade distance in meters (0 = off).
    data.extra = XMFLOAT4(it.emissiveIntensity, std::clamp(it.softDistance, 0.0f, kEmitSoftDistanceMax), 0.0f, 0.0f);
    spriteInstanceScratch_.push_back(data);
    spriteOwners.push_back(static_cast<UINT>(gi));
  }

  const bool mainInstanced = (mainInstanceScratch_.size() + spriteInstanceScratch_.size()) <= kInstanceCapacity;
  UINT spriteInstanceBase = shadowRegionCapacity + static_cast<UINT>(mainInstanceScratch_.size());
  if (mainInstanced) {
    if (!mainInstanceScratch_.empty()) {
      compactGroups(mainInstanceScratch_, instanceOwnerScratch_, mainGroups);
      std::memcpy(slotInstances + shadowRegionCapacity, instanceCompactScratch_.data(),
                  mainInstanceScratch_.size() * sizeof(InstanceData));
    }
    if (!spriteInstanceScratch_.empty()) {
      // Compact sprites into contiguous per-texture ranges (same layout as compactGroups, written directly).
      UINT cursor = 0;
      for (SpriteGroup& g : spriteGroups) {
        g.first = cursor;
        cursor += g.count;
      }
      std::vector<UINT> writePos(spriteGroups.size(), 0);
      for (size_t i = 0; i < spriteGroups.size(); ++i) writePos[i] = spriteGroups[i].first;
      for (size_t i = 0; i < spriteInstanceScratch_.size(); ++i) {
        const UINT g = spriteOwners[i];
        slotInstances[spriteInstanceBase + writePos[g]++] = spriteInstanceScratch_[i];
      }
    }
  }

  // ------------------------------------------------------------ Shadow pass (depth only, cascaded array)
  {
    if (shadowState_ != D3D12_RESOURCE_STATE_DEPTH_WRITE) {
      D3D12_RESOURCE_BARRIER b = makeTransition(shadowMap_.Get(), shadowState_, D3D12_RESOURCE_STATE_DEPTH_WRITE);
      cmd->ResourceBarrier(1, &b);
      shadowState_ = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    }
    const D3D12_VIEWPORT svp{0.0f, 0.0f, static_cast<float>(shadowSize_), static_cast<float>(shadowSize_), 0.0f, 1.0f};
    const D3D12_RECT ssc{0, 0, static_cast<LONG>(shadowSize_), static_cast<LONG>(shadowSize_)};
    cmd->RSSetViewports(1, &svp);
    cmd->RSSetScissorRects(1, &ssc);
    cmd->SetGraphicsRootSignature(rootSig_.Get());
    cmd->SetGraphicsRootConstantBufferView(0, cbAddr);
    cmd->SetGraphicsRootShaderResourceView(8, instanceAddr);
    {
      // Sprint 36: ShadowSkinVSMain reads the GPU-skinned vertices (t18) from the per-slot param12 table.
      if (!gpuSkinInstances.empty()) {
        ID3D12DescriptorHeap* shadowHeaps[] = {srvHeap_.Get()};
        cmd->SetDescriptorHeaps(1, shadowHeaps);
        cmd->SetGraphicsRootDescriptorTable(12, extraSrvGpu(slot * kExtraSrvPerSlot));
      }
    }
    cmd->SetPipelineState(shadowPso_.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    bool curSkinPso = false;
    auto useSkinPso = [&](const bool skin) {
      if (skin != curSkinPso) {
        cmd->SetPipelineState(skin ? shadowSkinPso_.Get() : shadowPso_.Get());
        curSkinPso = skin;
      }
    };
    auto setShadowCascade = [&](int cascade) {
      D3D12_CPU_DESCRIPTOR_HANDLE dsv = dsvHeap_->GetCPUDescriptorHandleForHeapStart();
      dsv.ptr += static_cast<SIZE_T>(1 + cascade) * dsvInc_;
      cmd->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
      cmd->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
      const UINT args[4] = {static_cast<UINT>(cascade), 0u, 0u, 0u};
      cmd->SetGraphicsRoot32BitConstants(11, 4, args, 0);  // b7: active cascade slice index
    };
    // Sprint 32/36: CPU-skinned parts and fixed attached parts per cascade (legacy b1 model matrix path, mode 0).
    auto drawSkinnedShadow = [&](int cascade) {
      useSkinPso(false);
      for (const SkinnedPartDraw& sd : skinnedDraws_) {
        if ((sd.cascadeMask & (1u << static_cast<UINT>(cascade))) == 0) continue;
        setInstanceArgs(0, 0);
        cmd->SetGraphicsRoot32BitConstants(1, 16, &sd.world.m[0][0], 0);
        const ModelPart& part =
            models_[static_cast<size_t>(sd.modelIndex)]->parts[static_cast<size_t>(sd.partIndex)];
        cmd->IASetVertexBuffers(0, 1, &sd.vbv);
        cmd->IASetIndexBuffer(&part.ibv);
        cmd->DrawIndexedInstanced(part.indexCount, 1, 0, 0, 0);
        countDraw(part.indexCount / 3);
      }
    };
    // Sprint 36: overflow fallback for GPU-skinned parts (mode 3: b1 model + output base in b6 pads).
    auto drawGpuSkinnedShadow = [&](int cascade) {
      useSkinPso(true);
      for (const GpuSkinInstance& si : gpuSkinInstances) {
        if ((si.cascadeMask & (1u << static_cast<UINT>(cascade))) == 0) continue;
        const ModelEntry& me = *models_[si.modelIndex];
        const SkinPiece& piece = me.skinPieces[static_cast<size_t>(si.pieceIndex)];
        const ModelPart& part = me.parts[static_cast<size_t>(piece.partIndex)];
        setInstanceArgs(0, 3, piece.outputOffset, si.outputBase);
        cmd->SetGraphicsRoot32BitConstants(1, 16, &si.model.m[0][0], 0);
        cmd->IASetVertexBuffers(0, 1, &part.vbv);
        cmd->IASetIndexBuffer(&part.ibv);
        cmd->DrawIndexedInstanced(part.indexCount, 1, 0, 0, 0);
        countDraw(part.indexCount / 3);
      }
    };

    if (shadowInstanced) {
      for (int c = 0; c < cascadeCount; ++c) {
        const ShadowCascadeDraw& cd = shadowCascadeDraws[static_cast<size_t>(c)];
        setShadowCascade(c);
        for (const ShadowGroup& g : cd.groups) {
          if (g.count == 0) continue;
          if (g.gpuSkinned) {
            const ModelEntry& me = *models_[static_cast<size_t>(g.modelIndex)];
            const SkinPiece& piece = me.skinPieces[static_cast<size_t>(g.skinPiece)];
            const ModelPart& part = me.parts[static_cast<size_t>(piece.partIndex)];
            useSkinPso(true);
            setInstanceArgs(cd.instanceBase + g.first, 2, piece.outputOffset);
            cmd->IASetVertexBuffers(0, 1, &part.vbv);
            cmd->IASetIndexBuffer(&part.ibv);
            cmd->DrawIndexedInstanced(part.indexCount, g.count, 0, 0, 0);
            countDraw((part.indexCount / 3) * g.count);
            continue;
          }
          useSkinPso(false);
          setInstanceArgs(cd.instanceBase + g.first, 1);
          if (g.isModel) {
            const ModelPart& part = models_[static_cast<size_t>(g.modelIndex)]->parts[static_cast<size_t>(g.partIndex)];
            cmd->IASetVertexBuffers(0, 1, &part.vbv);
            cmd->IASetIndexBuffer(&part.ibv);
            cmd->DrawIndexedInstanced(part.indexCount, g.count, 0, 0, 0);
            countDraw((part.indexCount / 3) * g.count);
          } else {
            const MeshGPU& mesh = meshes_[static_cast<int>(g.mesh)];
            cmd->IASetVertexBuffers(0, 1, &mesh.vbv);
            cmd->DrawInstanced(mesh.count, g.count, 0, 0);
            countDraw((mesh.count / 3) * g.count);
          }
        }
        drawSkinnedShadow(c);
      }
    } else {
      // Instance pool overflow: legacy per-item path for every cascade.
      for (int c = 0; c < cascadeCount; ++c) {
        setShadowCascade(c);
        useSkinPso(false);
        for (const DrawItem& it : items) {
          if (it.grid || it.sprite || it.opacity < 0.999f) continue;
          setInstanceArgs(0, 0);
          if (it.modelId >= 0) {
            const int mi = cachedModelId(it.modelId);
            if (mi < 0) continue;
            const ModelEntry& me = *models_[mi];
            if (me.hasSkin) continue;  // Sprint 32: drawn by the dedicated skinning block
            const XMMATRIX entM = entityMatrix(it);
            for (const ModelInstance& inst : me.instances) {
              if (inst.part < 0 || inst.part >= static_cast<int>(me.parts.size())) continue;
              const ModelPart& part = me.parts[inst.part];
              XMFLOAT4X4 mf;
              XMStoreFloat4x4(&mf, XMLoadFloat4x4(&inst.matrix) * entM);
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
        drawSkinnedShadow(c);
        drawGpuSkinnedShadow(c);
      }
    }
    D3D12_RESOURCE_BARRIER b = makeTransition(shadowMap_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                              D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    cmd->ResourceBarrier(1, &b);
    shadowState_ = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  }
  markTimestamp(1);
  markTimestamp(2);

  // ------------------------------------------------------------ Sprint 29: depth prepass (single-sample, MSAA-independent)
  // Draws the same camera-culled opaque geometry as the main pass into depthLinear_ so SSAO can read it as an SRV.
  {
    if (depthLinearState_ != D3D12_RESOURCE_STATE_DEPTH_WRITE) {
      D3D12_RESOURCE_BARRIER b = makeTransition(depthLinear_.Get(), depthLinearState_, D3D12_RESOURCE_STATE_DEPTH_WRITE);
      cmd->ResourceBarrier(1, &b);
      depthLinearState_ = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE dsvDepth = dsvHeap_->GetCPUDescriptorHandleForHeapStart();
    dsvDepth.ptr += static_cast<SIZE_T>(kDsvDepthLinear) * dsvInc_;
    cmd->OMSetRenderTargets(0, nullptr, FALSE, &dsvDepth);
    cmd->ClearDepthStencilView(dsvDepth, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    const D3D12_VIEWPORT dvp{0.0f, 0.0f, static_cast<float>(renderWidth_), static_cast<float>(renderHeight_), 0.0f, 1.0f};
    const D3D12_RECT dsc{0, 0, static_cast<LONG>(renderWidth_), static_cast<LONG>(renderHeight_)};
    cmd->RSSetViewports(1, &dvp);
    cmd->RSSetScissorRects(1, &dsc);
    cmd->SetGraphicsRootSignature(rootSig_.Get());
    cmd->SetGraphicsRootConstantBufferView(0, cbAddr);
    cmd->SetGraphicsRootShaderResourceView(8, instanceAddr);
    {
      // Sprint 36: SkinDepthVSMain reads the GPU-skinned vertices (t18) from the per-slot param12 table.
      if (!gpuSkinInstances.empty()) {
        ID3D12DescriptorHeap* depthHeaps[] = {srvHeap_.Get()};
        cmd->SetDescriptorHeaps(1, depthHeaps);
        cmd->SetGraphicsRootDescriptorTable(12, extraSrvGpu(slot * kExtraSrvPerSlot));
      }
    }
    cmd->SetPipelineState(depthPrepassPso_.Get());
    bool curSkinPso = false;
    auto useSkinPso = [&](const bool skin) {
      if (skin != curSkinPso) {
        cmd->SetPipelineState(skin ? depthPrepassSkinPso_.Get() : depthPrepassPso_.Get());
        curSkinPso = skin;
      }
    };
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    if (mainInstanced) {
      for (const OpaqueGroup& g : mainGroups) {
        if (g.count == 0) continue;
        if (g.gpuSkinned) {
          const ModelEntry& me = *models_[static_cast<size_t>(g.modelIndex)];
          const SkinPiece& piece = me.skinPieces[static_cast<size_t>(g.skinPiece)];
          const ModelPart& part = me.parts[static_cast<size_t>(piece.partIndex)];
          useSkinPso(true);
          setInstanceArgs(shadowRegionCapacity + g.first, 2, piece.outputOffset);
          cmd->IASetVertexBuffers(0, 1, &part.vbv);
          cmd->IASetIndexBuffer(&part.ibv);
          cmd->DrawIndexedInstanced(part.indexCount, g.count, 0, 0, 0);
          countDraw((part.indexCount / 3) * g.count);
          continue;
        }
        useSkinPso(false);
        setInstanceArgs(shadowRegionCapacity + g.first, 1);
        if (g.isModel) {
          const ModelPart& part = models_[static_cast<size_t>(g.modelIndex)]->parts[static_cast<size_t>(g.partIndex)];
          cmd->IASetVertexBuffers(0, 1, &part.vbv);
          cmd->IASetIndexBuffer(&part.ibv);
          cmd->DrawIndexedInstanced(part.indexCount, g.count, 0, 0, 0);
          countDraw((part.indexCount / 3) * g.count);
        } else {
          const MeshGPU& mesh = meshes_[static_cast<int>(g.mesh)];
          cmd->IASetVertexBuffers(0, 1, &mesh.vbv);
          cmd->DrawInstanced(mesh.count, g.count, 0, 0);
          countDraw((mesh.count / 3) * g.count);
        }
      }
    } else {
      for (const DrawItem& it : items) {
        if (it.sprite) continue;
        if (it.modelId < 0 && it.opacity < 0.999f) continue;
        setInstanceArgs(0, 0);
        if (it.modelId >= 0) {
          const int mi = cachedModelId(it.modelId);
          if (mi >= 0) {
            const ModelEntry& me = *models_[mi];
            if (me.hasSkin) continue;  // Sprint 32: drawn by the dedicated skinning block
            const XMMATRIX entM = entityMatrix(it);
            for (const ModelInstance& inst : me.instances) {
              if (inst.part < 0 || inst.part >= static_cast<int>(me.parts.size())) continue;
              const ModelPart& part = me.parts[inst.part];
              XMFLOAT4X4 mf;
              XMStoreFloat4x4(&mf, XMLoadFloat4x4(&inst.matrix) * entM);
              cmd->SetGraphicsRoot32BitConstants(1, 16, &mf.m[0][0], 0);
              cmd->IASetVertexBuffers(0, 1, &part.vbv);
              cmd->IASetIndexBuffer(&part.ibv);
              cmd->DrawIndexedInstanced(part.indexCount, 1, 0, 0, 0);
              countDraw(part.indexCount / 3);
            }
            continue;
          }
        }
        const MeshKind kind = it.modelId < 0 ? it.mesh : MeshKind::Cube;
        XMFLOAT4X4 mf;
        XMStoreFloat4x4(&mf, entityMatrix(it));
        cmd->SetGraphicsRoot32BitConstants(1, 16, &mf.m[0][0], 0);
        const MeshGPU& mesh = meshes_[static_cast<int>(kind)];
        cmd->IASetVertexBuffers(0, 1, &mesh.vbv);
        cmd->DrawInstanced(mesh.count, 1, 0, 0);
        countDraw(mesh.count / 3);
      }
      // Sprint 36: overflow fallback for GPU-skinned parts (mode 3).
      useSkinPso(true);
      for (const GpuSkinInstance& si : gpuSkinInstances) {
        if (!si.cameraVisible) continue;
        const ModelEntry& me = *models_[si.modelIndex];
        const SkinPiece& piece = me.skinPieces[static_cast<size_t>(si.pieceIndex)];
        const ModelPart& part = me.parts[static_cast<size_t>(piece.partIndex)];
        setInstanceArgs(0, 3, piece.outputOffset, si.outputBase);
        cmd->SetGraphicsRoot32BitConstants(1, 16, &si.model.m[0][0], 0);
        cmd->IASetVertexBuffers(0, 1, &part.vbv);
        cmd->IASetIndexBuffer(&part.ibv);
        cmd->DrawIndexedInstanced(part.indexCount, 1, 0, 0, 0);
        countDraw(part.indexCount / 3);
      }
    }
    // Sprint 32/36: CPU-skinned parts + fixed attached parts (single-sample depth prepass, mode 0).
    useSkinPso(false);
    for (const SkinnedPartDraw& sd : skinnedDraws_) {
      if (!sd.cameraVisible) continue;
      setInstanceArgs(0, 0);
      cmd->SetGraphicsRoot32BitConstants(1, 16, &sd.world.m[0][0], 0);
      const ModelPart& part = models_[static_cast<size_t>(sd.modelIndex)]->parts[static_cast<size_t>(sd.partIndex)];
      cmd->IASetVertexBuffers(0, 1, &sd.vbv);
      cmd->IASetIndexBuffer(&part.ibv);
      cmd->DrawIndexedInstanced(part.indexCount, 1, 0, 0, 0);
      countDraw(part.indexCount / 3);
    }
    D3D12_RESOURCE_BARRIER b = makeTransition(depthLinear_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                              D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    cmd->ResourceBarrier(1, &b);
    depthLinearState_ = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  }
  markTimestamp(3);
  markTimestamp(4);

  // ------------------------------------------------------------ Sprint 29/34: SSAO + depth-aware blur
  // Half internal resolution R8 visibility: SSAO -> horizontal depth-aware blur (aoBlurTarget_) -> vertical
  // depth-aware blur (aoTarget_). Both blur passes reject taps whose view depth differs from the centre so AO
  // never bleeds across object boundaries. PSMain then performs the depth-aware upscale.
  if (aoStrength > 0.0001f) {
    const UINT aoW = static_cast<UINT>(std::max(1, renderWidth_ / 2));
    const UINT aoH = static_cast<UINT>(std::max(1, renderHeight_ / 2));
    const D3D12_VIEWPORT avp{0.0f, 0.0f, static_cast<float>(aoW), static_cast<float>(aoH), 0.0f, 1.0f};
    const D3D12_RECT asc{0, 0, static_cast<LONG>(aoW), static_cast<LONG>(aoH)};
    auto beginAoPass = [&](const D3D12_CPU_DESCRIPTOR_HANDLE rtv) {
      cmd->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
      cmd->RSSetViewports(1, &avp);
      cmd->RSSetScissorRects(1, &asc);
      cmd->SetGraphicsRootSignature(rootSig_.Get());
      ID3D12DescriptorHeap* aoHeaps[] = {srvHeap_.Get()};
      cmd->SetDescriptorHeaps(1, aoHeaps);
      cmd->SetGraphicsRootConstantBufferView(0, cbAddr);
      cmd->SetGraphicsRootShaderResourceView(8, instanceAddr);
      cmd->SetGraphicsRootDescriptorTable(12, extraSrvGpu(slot * kExtraSrvPerSlot));
      cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    };
    auto transitionAo = [&](ID3D12Resource* res, D3D12_RESOURCE_STATES& state, D3D12_RESOURCE_STATES target) {
      if (state == target) return;
      D3D12_RESOURCE_BARRIER b = makeTransition(res, state, target);
      cmd->ResourceBarrier(1, &b);
      state = target;
    };

    if (aoState_ != D3D12_RESOURCE_STATE_RENDER_TARGET) {
      D3D12_RESOURCE_BARRIER b = makeTransition(aoTarget_.Get(), aoState_, D3D12_RESOURCE_STATE_RENDER_TARGET);
      cmd->ResourceBarrier(1, &b);
      aoState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
    }
    const D3D12_CPU_DESCRIPTOR_HANDLE aoRtv = rtvCpu(kRtvAo);
    beginAoPass(aoRtv);
    cmd->SetPipelineState(ssaoPso_.Get());
    cmd->DrawInstanced(3, 1, 0, 0);
    countDraw(1);
    transitionAo(aoTarget_.Get(), aoState_, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    // Horizontal depth-aware blur: read t11 (aoTarget_) -> write aoBlurTarget_.
    if (aoBlurState_ != D3D12_RESOURCE_STATE_RENDER_TARGET) {
      D3D12_RESOURCE_BARRIER b = makeTransition(aoBlurTarget_.Get(), aoBlurState_, D3D12_RESOURCE_STATE_RENDER_TARGET);
      cmd->ResourceBarrier(1, &b);
      aoBlurState_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
    }
    const D3D12_CPU_DESCRIPTOR_HANDLE aoBlurRtv = rtvCpu(kRtvAoBlur);
    beginAoPass(aoBlurRtv);
    cmd->SetPipelineState(aoBlurHPso_.Get());
    cmd->DrawInstanced(3, 1, 0, 0);
    countDraw(1);
    transitionAo(aoBlurTarget_.Get(), aoBlurState_, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    // Vertical depth-aware blur: read t12 (aoBlurTarget_) -> write aoTarget_ (final AO sampled by PSMain).
    transitionAo(aoTarget_.Get(), aoState_, D3D12_RESOURCE_STATE_RENDER_TARGET);
    beginAoPass(aoRtv);
    cmd->SetPipelineState(aoBlurVPso_.Get());
    cmd->DrawInstanced(3, 1, 0, 0);
    countDraw(1);
    transitionAo(aoTarget_.Get(), aoState_, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  }
  markTimestamp(5);
  markTimestamp(6);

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
  // Sprint 27: 3D passes render at the internal resolution (renderWidth_ x renderHeight_).
  const D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(renderWidth_), static_cast<float>(renderHeight_), 0.0f, 1.0f};
  const D3D12_RECT sc{0, 0, static_cast<LONG>(renderWidth_), static_cast<LONG>(renderHeight_)};
  cmd->RSSetViewports(1, &vp);
  cmd->RSSetScissorRects(1, &sc);
  cmd->SetGraphicsRootSignature(rootSig_.Get());
  ID3D12DescriptorHeap* heaps[] = {srvHeap_.Get(), samplerHeap_.Get()};
  cmd->SetDescriptorHeaps(2, heaps);
  cmd->SetGraphicsRootConstantBufferView(0, cbAddr);
  cmd->SetGraphicsRootShaderResourceView(8, instanceAddr);  // Sprint 24: per-slot instance buffer (t6)
  cmd->SetGraphicsRootDescriptorTable(5, srvGpu(0));  // shadow map SRV (heap index 0)
  cmd->SetGraphicsRootDescriptorTable(12, extraSrvGpu(slot * kExtraSrvPerSlot));  // Sprint 35: t7..t15 (IBL/SSAO/lights)
  const UINT anisoIdx = static_cast<UINT>(std::clamp(rc.anisotropy, 1, 16) - 1);
  cmd->SetGraphicsRootDescriptorTable(10, samplerGpu(anisoIdx));  // Sprint 25: s0 sampler by anisotropy
  cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

  // Sky pass first (depth disabled). Inverse view-projection rides in the model-matrix root slot (b1).
  {
    XMFLOAT4X4 invF;
    XMStoreFloat4x4(&invF, invVpM);
    cmd->SetPipelineState(skyPso_.Get());
    cmd->SetGraphicsRoot32BitConstants(1, 16, &invF.m[0][0], 0);
    cmd->DrawInstanced(3, 1, 0, 0);
    countDraw(1);
  }

  cmd->SetPipelineState(pso_.Get());
  bool curSkinPso = false;
  auto useSkinPso = [&](const bool skin) {
    if (skin != curSkinPso) {
      cmd->SetPipelineState(skin ? psoSkin_.Get() : pso_.Get());
      curSkinPso = skin;
    }
  };
  if (mainInstanced) {
    for (const OpaqueGroup& g : mainGroups) {
      if (g.count == 0) continue;
      if (g.gpuSkinned) {
        const ModelEntry& me = *models_[static_cast<size_t>(g.modelIndex)];
        const SkinPiece& piece = me.skinPieces[static_cast<size_t>(g.skinPiece)];
        const ModelPart& part = me.parts[static_cast<size_t>(piece.partIndex)];
        useSkinPso(true);
        setInstanceArgs(shadowRegionCapacity + g.first, 2, piece.outputOffset);
        cmd->SetGraphicsRoot32BitConstants(2, 12, g.b2, 0);
        cmd->SetGraphicsRootDescriptorTable(4, srvGpu(part.texSrvIndex));
        cmd->SetGraphicsRootDescriptorTable(6, srvGpu(part.hasNormal ? part.normalSrvIndex : flatNormalSrv_));
        cmd->SetGraphicsRootDescriptorTable(7, srvGpu(part.hasOrm ? part.ormSrvIndex : defaultOrmSrv_));
        cmd->IASetVertexBuffers(0, 1, &part.vbv);
        cmd->IASetIndexBuffer(&part.ibv);
        cmd->DrawIndexedInstanced(part.indexCount, g.count, 0, 0, 0);
        countDraw((part.indexCount / 3) * g.count);
        continue;
      }
      useSkinPso(false);
      setInstanceArgs(shadowRegionCapacity + g.first, 1);
      cmd->SetGraphicsRoot32BitConstants(2, 12, g.b2, 0);
      if (g.isModel) {
        const ModelPart& part =
            models_[static_cast<size_t>(g.modelIndex)]->parts[static_cast<size_t>(g.partIndex)];
        cmd->SetGraphicsRootDescriptorTable(4, srvGpu(part.texSrvIndex));
        cmd->SetGraphicsRootDescriptorTable(6, srvGpu(part.hasNormal ? part.normalSrvIndex : flatNormalSrv_));
        cmd->SetGraphicsRootDescriptorTable(7, srvGpu(part.hasOrm ? part.ormSrvIndex : defaultOrmSrv_));
        cmd->IASetVertexBuffers(0, 1, &part.vbv);
        cmd->IASetIndexBuffer(&part.ibv);
        cmd->DrawIndexedInstanced(part.indexCount, g.count, 0, 0, 0);
        countDraw((part.indexCount / 3) * g.count);
      } else {
        cmd->SetGraphicsRootDescriptorTable(4, srvGpu(g.texSrv));
        cmd->SetGraphicsRootDescriptorTable(6, srvGpu(g.normalSrv));
        cmd->SetGraphicsRootDescriptorTable(7, srvGpu(g.ormSrv));
        const MeshGPU& mesh = meshes_[static_cast<int>(g.mesh)];
        cmd->IASetVertexBuffers(0, 1, &mesh.vbv);
        cmd->DrawInstanced(mesh.count, g.count, 0, 0);
        countDraw((mesh.count / 3) * g.count);
      }
    }
  } else {
    // Instance pool overflow: legacy per-item path.
    for (const DrawItem& it : items) {
      if (it.sprite) continue;
      if (it.modelId < 0 && it.opacity < 0.999f) continue;
      setInstanceArgs(0, 0);
      if (it.modelId >= 0) {
        const int mi = cachedModelId(it.modelId);
        if (mi >= 0) {
          const ModelEntry& me = *models_[mi];
          if (me.hasSkin) continue;  // Sprint 32: drawn by the dedicated skinning block
          const XMMATRIX entM = entityMatrix(it);
          for (const ModelInstance& inst : me.instances) {
            if (inst.part < 0 || inst.part >= static_cast<int>(me.parts.size())) continue;
            const ModelPart& part = me.parts[inst.part];
            XMFLOAT4X4 mf;
            XMStoreFloat4x4(&mf, XMLoadFloat4x4(&inst.matrix) * entM);
            cmd->SetGraphicsRoot32BitConstants(1, 16, &mf.m[0][0], 0);
            const float col[12] = {part.baseColor[0] * it.color.x, part.baseColor[1] * it.color.y,
                                   part.baseColor[2] * it.color.z, part.hasNormal ? 1.0f : 0.0f,
                                   part.metallic, part.roughness, part.hasNormal ? 1.0f : 0.0f,
                                   part.hasOrm ? (part.ormHasAo ? kOrmWithAo : kOrmNoAo) : 0.0f,
                                   1.0f, it.emissiveIntensity, 1.0f, 0.0f};  // gExtra.z = AO enabled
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
      }
      Vec3 color = it.color;
      if (it.modelId >= 0) color = Vec3(1.0f, 0.1f, 0.8f);
      XMFLOAT4X4 mf;
      XMStoreFloat4x4(&mf, entityMatrix(it));
      cmd->SetGraphicsRoot32BitConstants(1, 16, &mf.m[0][0], 0);
      bool normalOk = false;
      bool ormOk = false;
      const UINT texSrv = cachedTextureId(it.textureId);
      const UINT normalSrv = cachedTextureId(it.normalTextureId, flatNormalSrv_, &normalOk, TextureKind::Normal);
      const UINT ormSrv = cachedTextureId(it.ormTextureId, defaultOrmSrv_, &ormOk, TextureKind::Orm);
      const float col[12] = {color.x, color.y, color.z, 0.0f, it.metallic, it.roughness,
                             normalOk ? 1.0f : 0.0f, ormOk ? kOrmWithAo : 0.0f,
                             1.0f, it.emissiveIntensity, 1.0f, 0.0f};  // gExtra.z = AO enabled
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
    // Sprint 36: overflow fallback for GPU-skinned parts (legacy constants, mode 3).
    useSkinPso(true);
    for (const GpuSkinInstance& si : gpuSkinInstances) {
      if (!si.cameraVisible) continue;
      const ModelEntry& me = *models_[si.modelIndex];
      const SkinPiece& piece = me.skinPieces[static_cast<size_t>(si.pieceIndex)];
      const ModelPart& part = me.parts[static_cast<size_t>(piece.partIndex)];
      setInstanceArgs(0, 3, piece.outputOffset, si.outputBase);
      cmd->SetGraphicsRoot32BitConstants(1, 16, &si.model.m[0][0], 0);
      const float col[12] = {si.color.x, si.color.y, si.color.z, si.color.w,
                             part.metallic, part.roughness, part.hasNormal ? 1.0f : 0.0f,
                             part.hasOrm ? (part.ormHasAo ? kOrmWithAo : kOrmNoAo) : 0.0f,
                             1.0f, si.extra.x, 1.0f, 0.0f};
      cmd->SetGraphicsRoot32BitConstants(2, 12, col, 0);
      const float em[4] = {si.emissive.x, si.emissive.y, si.emissive.z, 0.0f};
      cmd->SetGraphicsRoot32BitConstants(3, 4, em, 0);
      cmd->SetGraphicsRootDescriptorTable(4, srvGpu(part.texSrvIndex));
      cmd->SetGraphicsRootDescriptorTable(6, srvGpu(part.hasNormal ? part.normalSrvIndex : flatNormalSrv_));
      cmd->SetGraphicsRootDescriptorTable(7, srvGpu(part.hasOrm ? part.ormSrvIndex : defaultOrmSrv_));
      cmd->IASetVertexBuffers(0, 1, &part.vbv);
      cmd->IASetIndexBuffer(&part.ibv);
      cmd->DrawIndexedInstanced(part.indexCount, 1, 0, 0, 0);
      countDraw(part.indexCount / 3);
    }
  }
  // Sprint 32/36: CPU-skinned model parts + fixed parts (main pass, legacy constants: b1 model, b2 material, b3 emissive).
  useSkinPso(false);
  for (const SkinnedPartDraw& sd : skinnedDraws_) {
    if (!sd.cameraVisible) continue;
    const DrawItem& it = *sd.item;
    const ModelPart& part = models_[static_cast<size_t>(sd.modelIndex)]->parts[static_cast<size_t>(sd.partIndex)];
    setInstanceArgs(0, 0);
    cmd->SetGraphicsRoot32BitConstants(1, 16, &sd.world.m[0][0], 0);
    const float col[12] = {part.baseColor[0] * it.color.x, part.baseColor[1] * it.color.y,
                           part.baseColor[2] * it.color.z, part.hasNormal ? 1.0f : 0.0f,
                           part.metallic, part.roughness, part.hasNormal ? 1.0f : 0.0f,
                           part.hasOrm ? (part.ormHasAo ? kOrmWithAo : kOrmNoAo) : 0.0f,
                           1.0f, it.emissiveIntensity, 1.0f, 0.0f};  // gExtra.z = AO enabled
    cmd->SetGraphicsRoot32BitConstants(2, 12, col, 0);
    const float em[4] = {it.emissive.x, it.emissive.y, it.emissive.z, 0.0f};
    cmd->SetGraphicsRoot32BitConstants(3, 4, em, 0);
    cmd->SetGraphicsRootDescriptorTable(4, srvGpu(part.texSrvIndex));
    cmd->SetGraphicsRootDescriptorTable(6, srvGpu(part.hasNormal ? part.normalSrvIndex : flatNormalSrv_));
    cmd->SetGraphicsRootDescriptorTable(7, srvGpu(part.hasOrm ? part.ormSrvIndex : defaultOrmSrv_));
    cmd->IASetVertexBuffers(0, 1, &sd.vbv);
    cmd->IASetIndexBuffer(&part.ibv);
    cmd->DrawIndexedInstanced(part.indexCount, 1, 0, 0, 0);
    countDraw(part.indexCount / 3);
  }
  markTimestamp(7);

  // ------------------------------------------------------------ Alpha-blended transparent pass (Sprint 17)
  // Procedural meshes with opacity < 1 are blended back-to-front over the opaque scene (depth test on, write off).
  {
    markTimestamp(8);
    struct TransItem {
      size_t index;
      float dist2;
    };
    std::vector<TransItem> trans;
    for (size_t i = 0; i < items.size(); ++i) {
      const DrawItem& it = items[i];
      if (it.sprite || it.modelId >= 0 || it.opacity >= 0.999f) continue;
      const float r = kMeshBoundRadius[static_cast<int>(it.mesh)] * entityMaxScale(it);
      if (!sphereVisible(viewPlanes, it.pos.x, it.pos.y, it.pos.z, r, kViewCullMargin)) {
        ++frameCulledView;
        continue;
      }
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
        setInstanceArgs(0, 0);
        XMFLOAT4X4 mf;
        XMStoreFloat4x4(&mf, entityMatrix(it));
        cmd->SetGraphicsRoot32BitConstants(1, 16, &mf.m[0][0], 0);
        bool normalOk = false;
        bool ormOk = false;
        const UINT texSrv = cachedTextureId(it.textureId);
        const UINT normalSrv = cachedTextureId(it.normalTextureId, flatNormalSrv_, &normalOk, TextureKind::Normal);
        const UINT ormSrv = cachedTextureId(it.ormTextureId, defaultOrmSrv_, &ormOk, TextureKind::Orm);
        const float col[12] = {it.color.x, it.color.y, it.color.z, 0.0f, it.metallic, it.roughness,
                               normalOk ? 1.0f : 0.0f, ormOk ? kOrmWithAo : 0.0f,
                               std::clamp(it.opacity, 0.0f, 1.0f), it.emissiveIntensity, 0.0f, 0.0f};  // transparent: no AO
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
    markTimestamp(9);
  }

  // ------------------------------------------------------------ Additive billboard particles (Sprint 16, instanced Sprint 24)
  {
    markTimestamp(10);
    if (!spriteInstanceScratch_.empty()) {
      cmd->SetPipelineState(particlePso_.Get());  // same main root signature / srvHeap as the opaque pass
      // Sprint 39: rebind the extra table so ParticlePSMain samples gDepthMap (t10 = single-sample opaque depth
      // prepass, already in PIXEL_SHADER_RESOURCE state) for the soft particle depth fade. No MSAA resolve is
      // needed: the 1x depth prepass matches the internal resolution for both 4x MSAA and 1x fallback.
      cmd->SetGraphicsRootDescriptorTable(12, extraSrvGpu(slot * kExtraSrvPerSlot));
      cmd->SetGraphicsRootDescriptorTable(6, srvGpu(flatNormalSrv_));
      cmd->SetGraphicsRootDescriptorTable(7, srvGpu(defaultOrmSrv_));
      const MeshGPU& mesh = meshes_[static_cast<int>(MeshKind::Plane)];
      cmd->IASetVertexBuffers(0, 1, &mesh.vbv);
      if (mainInstanced) {
        // Sprint 38: one instanced draw per sprite texture (t0 = white fallback when the emitter has no texture).
        for (const SpriteGroup& g : spriteGroups) {
          if (g.count == 0) continue;
          cmd->SetGraphicsRootDescriptorTable(4, srvGpu(g.texSrv));
          setInstanceArgs(spriteInstanceBase + g.first, 1);
          cmd->DrawInstanced(mesh.count, g.count, 0, 0);
          countDraw((mesh.count / 3) * g.count);
        }
      } else {
        // Instance pool overflow: legacy per-sprite path.
        for (const DrawItem& it : items) {
          if (!it.sprite) continue;
          cmd->SetGraphicsRootDescriptorTable(4, srvGpu(cachedTextureId(it.textureId, kDefaultWhiteSrv)));
          setInstanceArgs(0, 0);
          XMFLOAT4X4 mf;
          XMStoreFloat4x4(&mf, entityMatrix(it));
          cmd->SetGraphicsRoot32BitConstants(1, 16, &mf.m[0][0], 0);
          // b2 gExtra = (opacity, emissiveIntensity, aoEnable, softDistance): particles skip AO (Sprint 39 adds w).
          const float col[12] = {it.color.x, it.color.y, it.color.z, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                 1.0f, it.emissiveIntensity, 0.0f,
                                 std::clamp(it.softDistance, 0.0f, kEmitSoftDistanceMax)};
          cmd->SetGraphicsRoot32BitConstants(2, 12, col, 0);
          const float em[4] = {it.emissive.x, it.emissive.y, it.emissive.z, 0.0f};
          cmd->SetGraphicsRoot32BitConstants(3, 4, em, 0);
          cmd->DrawInstanced(mesh.count, 1, 0, 0);
          countDraw(mesh.count / 3);
        }
      }
    }
    markTimestamp(11);
  }

  // ------------------------------------------------------------ Resolve HDR scene -> bloom -> tone map -> FXAA (Sprint 26)
  // Final order: HDR scene -> HDR bloom pyramid -> exposure/ACES/gamma/saturation/contrast (only 8-bit conversion,
  // into ldrTarget_) -> FXAA (offscreen_) -> HUD (appended below).
  markTimestamp(12);
  if (msaaSamples_ > 1) {
    if (msaaState_ != D3D12_RESOURCE_STATE_RESOLVE_SOURCE) {
      D3D12_RESOURCE_BARRIER msb = makeTransition(sceneColorMsaa_.Get(), msaaState_, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
      cmd->ResourceBarrier(1, &msb);
      msaaState_ = D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
    }
    if (sceneState_ != D3D12_RESOURCE_STATE_RESOLVE_DEST) {
      D3D12_RESOURCE_BARRIER rdb = makeTransition(sceneColor_.Get(), sceneState_, D3D12_RESOURCE_STATE_RESOLVE_DEST);
      cmd->ResourceBarrier(1, &rdb);
      sceneState_ = D3D12_RESOURCE_STATE_RESOLVE_DEST;
    }
    cmd->ResolveSubresource(sceneColor_.Get(), 0, sceneColorMsaa_.Get(), 0, kHdrColorFormat);
    D3D12_RESOURCE_BARRIER rrb = makeTransition(sceneColor_.Get(), D3D12_RESOURCE_STATE_RESOLVE_DEST,
                                                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    cmd->ResourceBarrier(1, &rrb);
    sceneState_ = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  } else if (sceneState_ != D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) {
    D3D12_RESOURCE_BARRIER sb = makeTransition(sceneColor_.Get(), sceneState_, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    cmd->ResourceBarrier(1, &sb);
    sceneState_ = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  }

  // Sprint 27: 3D passes/bloom sample the internal-resolution HDR targets; tonemap/FXAA output to width_/height_.
  const float postTexelX = 1.0f / static_cast<float>(renderWidth_);
  const float postTexelY = 1.0f / static_cast<float>(renderHeight_);
  const float outTexelX = 1.0f / static_cast<float>(width_);
  const float outTexelY = 1.0f / static_cast<float>(height_);
  const float bloomStrength = std::clamp(rc.bloom, 0.0f, 3.0f);
  const float bloomThreshold = std::clamp(rc.bloomThreshold, 0.0f, 1.5f);
  const float fxaaFlag = rc.fxaa ? 1.0f : 0.0f;
  const float exposure = std::clamp(rc.exposure, 0.1f, 4.0f);
  const float saturation = std::clamp(rc.saturation, 0.0f, 2.0f);
  const float contrast = std::clamp(rc.contrast, 0.5f, 2.0f);
  // Sprint 41: auto-exposure constants fill the 7 reserved dwords of b5. With autoEnable == 0 the shader keeps
  // using gPost2.y (manual exposure) and the exposure table is never read, so the manual path is unchanged.
  const bool autoExposureOn = rc.autoExposure;
  const float autoSpeed = std::clamp(rc.autoExposureSpeed, 0.0f, kAutoExposureSpeedMax);
  const float autoMin = std::clamp(rc.autoExposureMin, kAutoExposureMinLo, kAutoExposureMinHi);
  const float autoMax = std::clamp(rc.autoExposureMax, kAutoExposureMaxLo, kAutoExposureMaxHi);
  const float autoLo = std::min(autoMin, autoMax);
  const float autoHi = std::max(autoMin, autoMax);
  const float autoKey = std::clamp(rc.autoExposureKey, kAutoExposureKeyLo, kAutoExposureKeyHi);
  const float autoEnable = autoExposureOn ? 1.0f : 0.0f;
  // autoInit is latched before the pass below updates exposureHistoryValid_: 1 = seed from manual exposure.
  const float autoInit = exposureHistoryValid_ ? 0.0f : 1.0f;
  auto setPostConstants = [&](const float texelX, const float texelY, const float upWeight) {
    const float c[16] = {texelX, texelY, bloomStrength, bloomThreshold, fxaaFlag, exposure, saturation, contrast,
                         upWeight, autoSpeed, autoKey, autoExposureDt_,
                         autoEnable, autoInit, autoLo, autoHi};
    cmd->SetGraphicsRoot32BitConstants(0, 16, c, 0);
  };
  auto setPostTarget = [&](UINT rtvIndex, UINT w, UINT h) {
    const D3D12_CPU_DESCRIPTOR_HANDLE r = rtvCpu(rtvIndex);
    cmd->OMSetRenderTargets(1, &r, FALSE, nullptr);
    const D3D12_VIEWPORT pvp{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
    const D3D12_RECT psc{0, 0, static_cast<LONG>(w), static_cast<LONG>(h)};
    cmd->RSSetViewports(1, &pvp);
    cmd->RSSetScissorRects(1, &psc);
  };
  auto transitionBloom = [&](UINT i, D3D12_RESOURCE_STATES next) {
    if (bloomState_[i] != next) {
      D3D12_RESOURCE_BARRIER b = makeTransition(bloomMips_[i].Get(), bloomState_[i], next);
      cmd->ResourceBarrier(1, &b);
      bloomState_[i] = next;
    }
  };
  auto transitionLdr = [&](D3D12_RESOURCE_STATES next) {
    if (ldrState_ != next) {
      D3D12_RESOURCE_BARRIER b = makeTransition(ldrTarget_.Get(), ldrState_, next);
      cmd->ResourceBarrier(1, &b);
      ldrState_ = next;
    }
  };

  // Sprint 41: automatic eye adaptation. One 1x1 pass per frame when enabled: samples the resolved HDR sceneColor_
  // (pre-bloom, pre-tone-map, exposure-independent linear radiance) on a fixed 32x18 grid, takes the log-average
  // luminance, and writes exposureTex_[writeIdx] = clamp(lerp(prev, clamp(key / logAvgLum, min, max),
  // 1 - exp(-speed * dt)), min, max) with dt = autoExposureDt_ (fixed 1/60 unless the host sets it). prev is the previous frame's exposureTex_
  // [exposureIndex_] (ping-pong, same command list = ordered, no hazard); when history is invalid (init, shader
  // reload, or autoExposure toggled back on) the manual render.exposure seeds it, so there is no first-frame
  // flash. The manual path records no extra draw or barrier at all.
  if (autoExposureOn) {
    const UINT readIdx = exposureIndex_;
    const UINT writeIdx = 1 - readIdx;
    cmd->SetGraphicsRootSignature(postRootSig_.Get());
    ID3D12DescriptorHeap* autoHeaps[] = {postSrvHeap_.Get()};
    cmd->SetDescriptorHeaps(1, autoHeaps);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    if (exposureState_[writeIdx] != D3D12_RESOURCE_STATE_RENDER_TARGET) {
      D3D12_RESOURCE_BARRIER ebToRt = makeTransition(exposureTex_[writeIdx].Get(), exposureState_[writeIdx],
                                                     D3D12_RESOURCE_STATE_RENDER_TARGET);
      cmd->ResourceBarrier(1, &ebToRt);
      exposureState_[writeIdx] = D3D12_RESOURCE_STATE_RENDER_TARGET;
    }
    setPostTarget(kRtvExposure0 + writeIdx, 1, 1);
    cmd->SetPipelineState(autoExposurePso_.Get());
    setPostConstants(postTexelX, postTexelY, 1.0f);
    cmd->SetGraphicsRootDescriptorTable(1, postSrvGpu(kPostSrvScene));  // t5: resolved HDR sceneColor_
    cmd->SetGraphicsRootDescriptorTable(2, postSrvGpu(kPostSrvScene));  // t6: unused (table kept valid)
    cmd->SetGraphicsRootDescriptorTable(3, postSrvGpu(kPostSrvExposure0 + readIdx));  // t7: previous exposure
    cmd->DrawInstanced(3, 1, 0, 0);
    countDraw(1);
    D3D12_RESOURCE_BARRIER ebToPsr = makeTransition(exposureTex_[writeIdx].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    cmd->ResourceBarrier(1, &ebToPsr);
    exposureState_[writeIdx] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    exposureIndex_ = writeIdx;
    exposureHistoryValid_ = true;
  } else {
    // Re-enabling auto exposure later restarts deterministically from the manual exposure.
    exposureHistoryValid_ = false;
  }
  markTimestamp(13);

  // HDR bloom: prefilter to half res, progressive 13-tap downsample, additive tent upsample.
  markTimestamp(14);
  if (bloomStrength > 0.0f && bloomLevels_ > 0) {
    const int levels = std::clamp(bloomLevels_, 1, static_cast<int>(kBloomMips));
    cmd->SetGraphicsRootSignature(postRootSig_.Get());
    ID3D12DescriptorHeap* bloomHeaps[] = {postSrvHeap_.Get()};
    cmd->SetDescriptorHeaps(1, bloomHeaps);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    transitionBloom(0, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const UINT w0 = static_cast<UINT>(std::max(1, renderWidth_ / 2));
    const UINT h0 = static_cast<UINT>(std::max(1, renderHeight_ / 2));
    setPostTarget(kRtvBloom0, w0, h0);
    cmd->SetPipelineState(bloomPrefilterPso_.Get());
    setPostConstants(postTexelX, postTexelY, 1.0f);
    cmd->SetGraphicsRootDescriptorTable(1, postSrvGpu(kPostSrvScene));
    cmd->SetGraphicsRootDescriptorTable(2, postSrvGpu(kPostSrvScene));
    cmd->SetGraphicsRootDescriptorTable(3, postSrvGpu(kPostSrvExposure0 + exposureIndex_));  // t7 (not read here)
    cmd->DrawInstanced(3, 1, 0, 0);
    countDraw(1);
    for (int i = 1; i < levels; ++i) {
      const UINT ui = static_cast<UINT>(i);
      transitionBloom(ui - 1, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      transitionBloom(ui, D3D12_RESOURCE_STATE_RENDER_TARGET);
      const UINT dw = static_cast<UINT>(std::max(1, renderWidth_ >> (i + 1)));
      const UINT dh = static_cast<UINT>(std::max(1, renderHeight_ >> (i + 1)));
      const UINT sw = static_cast<UINT>(std::max(1, renderWidth_ >> i));
      const UINT sh = static_cast<UINT>(std::max(1, renderHeight_ >> i));
      setPostTarget(kRtvBloom0 + ui, dw, dh);
      cmd->SetPipelineState(bloomDownPso_.Get());
      setPostConstants(1.0f / static_cast<float>(sw), 1.0f / static_cast<float>(sh), 1.0f);
      cmd->SetGraphicsRootDescriptorTable(1, postSrvGpu(kPostSrvBloom0 + (ui - 1)));
      cmd->DrawInstanced(3, 1, 0, 0);
      countDraw(1);
    }
    for (int i = levels - 2; i >= 0; --i) {
      const UINT ui = static_cast<UINT>(i);
      transitionBloom(ui + 1, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      transitionBloom(ui, D3D12_RESOURCE_STATE_RENDER_TARGET);
      const UINT dw = static_cast<UINT>(std::max(1, renderWidth_ >> (i + 1)));
      const UINT dh = static_cast<UINT>(std::max(1, renderHeight_ >> (i + 1)));
      const UINT sw = static_cast<UINT>(std::max(1, renderWidth_ >> (i + 2)));
      const UINT sh = static_cast<UINT>(std::max(1, renderHeight_ >> (i + 2)));
      setPostTarget(kRtvBloom0 + ui, dw, dh);
      cmd->SetPipelineState(bloomUpPso_.Get());
      setPostConstants(1.0f / static_cast<float>(sw), 1.0f / static_cast<float>(sh), 1.0f);
      cmd->SetGraphicsRootDescriptorTable(1, postSrvGpu(kPostSrvBloom0 + ui + 1));
      cmd->DrawInstanced(3, 1, 0, 0);
      countDraw(1);
    }
    transitionBloom(0, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  }
  markTimestamp(15);

  // Tone map / grade: HDR scene + HDR bloom -> 8-bit ldrTarget_ (the only HDR -> 8-bit conversion).
  markTimestamp(16);
  transitionLdr(D3D12_RESOURCE_STATE_RENDER_TARGET);
  setPostTarget(kRtvLdr, static_cast<UINT>(width_), static_cast<UINT>(height_));
  cmd->SetGraphicsRootSignature(postRootSig_.Get());
  {
    ID3D12DescriptorHeap* postHeaps[] = {postSrvHeap_.Get()};
    cmd->SetDescriptorHeaps(1, postHeaps);
  }
  cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  cmd->SetPipelineState(tonemapPso_.Get());
  setPostConstants(postTexelX, postTexelY, 1.0f);
  cmd->SetGraphicsRootDescriptorTable(1, postSrvGpu(kPostSrvScene));
  cmd->SetGraphicsRootDescriptorTable(2, postSrvGpu(kPostSrvBloom0));
  // Sprint 41: adapted exposure (1x1 R32_FLOAT); TonemapPSMain reads it only when auto-exposure is enabled.
  cmd->SetGraphicsRootDescriptorTable(3, postSrvGpu(kPostSrvExposure0 + exposureIndex_));
  cmd->DrawInstanced(3, 1, 0, 0);
  countDraw(1);
  markTimestamp(17);

  // FXAA on the tone-mapped LDR image -> final offscreen_ target (HUD is blended on top afterwards).
  markTimestamp(18);
  transitionLdr(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  if (state_ != D3D12_RESOURCE_STATE_RENDER_TARGET) {
    D3D12_RESOURCE_BARRIER b = makeTransition(offscreen_.Get(), state_, D3D12_RESOURCE_STATE_RENDER_TARGET);
    cmd->ResourceBarrier(1, &b);
    state_ = D3D12_RESOURCE_STATE_RENDER_TARGET;
  }
  setPostTarget(0, static_cast<UINT>(width_), static_cast<UINT>(height_));
  cmd->SetPipelineState(fxaaPso_.Get());
  setPostConstants(outTexelX, outTexelY, 1.0f);
  cmd->SetGraphicsRootDescriptorTable(1, postSrvGpu(kPostSrvLdr));
  cmd->SetGraphicsRootDescriptorTable(3, postSrvGpu(kPostSrvExposure0 + exposureIndex_));  // t7 (not read here)
  cmd->DrawInstanced(3, 1, 0, 0);
  countDraw(1);
  markTimestamp(19);

  // ------------------------------------------------------------ HUD / 2D UI pass (alpha blended on top)
  markTimestamp(20);
  const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvCpu(0);
  const bool hudHasWidgets = hud && ((hud->cfg && !hud->cfg->widgets.empty()) || (hud->debugLines && !hud->debugLines->empty()));
  if (hudHasWidgets && hudGpu_ && hudGpu_->initialized() && fontAtlas_) {
    UINT hudDraws = 0;
    UINT hudTris = 0;
    hudGpu_->draw(cmd, width_, height_, rtv, *hud, *fontAtlas_, &hudDraws, &hudTris);
    frameDrawCalls += hudDraws;
    frameTriangles += hudTris;
  }
  markTimestamp(21);
  slotDrawCalls_[slot] = frameDrawCalls;
  slotTriangles_[slot] = frameTriangles;
  slotCulledView_[slot] = frameCulledView;
  slotCulledShadow_[slot] = frameCulledShadow;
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
  out.gpu.depthMs = ms(2, 3);
  out.gpu.aoMs = ms(4, 5);
  out.gpu.opaqueMs = ms(6, 7);
  out.gpu.transparentMs = ms(8, 9);
  out.gpu.particleMs = ms(10, 11);
  out.gpu.resolveMs = ms(12, 13);
  out.gpu.bloomMs = ms(14, 15);
  out.gpu.tonemapMs = ms(16, 17);
  out.gpu.fxaaMs = ms(18, 19);
  out.gpu.hudMs = ms(20, 21);
  out.gpu.totalMs = out.gpu.shadowMs + out.gpu.depthMs + out.gpu.aoMs + out.gpu.opaqueMs + out.gpu.transparentMs +
                    out.gpu.particleMs + out.gpu.resolveMs + out.gpu.bloomMs + out.gpu.tonemapMs + out.gpu.fxaaMs +
                    out.gpu.hudMs;
  out.gpu.valid = true;
  out.drawCalls = slotDrawCalls_[slot];
  out.triangles = slotTriangles_[slot];
  out.culledView = slotCulledView_[slot];
  out.culledShadow = slotCulledShadow_[slot];
  return true;
}

