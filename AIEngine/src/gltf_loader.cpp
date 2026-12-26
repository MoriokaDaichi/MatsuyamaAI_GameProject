#include "gltf_loader.h"

#pragma warning(push)
#pragma warning(disable : 4996)  // vendored cgltf.h uses the CRT's fopen/strncpy
#define CGLTF_IMPLEMENTATION
#include "cgltf.h"
#pragma warning(pop)

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace {

std::string directoryOf(const std::string& path) {
  const std::filesystem::path p(path);
  return p.parent_path().string();
}

int base64Value(unsigned char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

std::vector<uint8_t> decodeBase64(const std::string& in) {
  std::vector<uint8_t> out;
  out.reserve(in.size() * 3 / 4);
  int val = 0;
  int valb = -8;
  for (unsigned char c : in) {
    if (c == '=') break;
    const int d = base64Value(c);
    if (d < 0) continue;
    val = (val << 6) + d;
    valb += 6;
    if (valb >= 0) {
      out.push_back(static_cast<uint8_t>((val >> valb) & 0xFF));
      valb -= 8;
    }
  }
  return out;
}

std::string resolveImageUri(const std::string& baseDir, const std::string& uri) {
  const std::filesystem::path u(uri);
  if (u.is_absolute()) return u.lexically_normal().string();
  return (std::filesystem::path(baseDir) / u).lexically_normal().string();
}

std::array<float, 16> identityMatrix() {
  return {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
          0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
}

// Quaternion (xyzw) from a row-vector rotation matrix (rows r0, r1, r2).
void quatFromRotationRows(const float r0[3], const float r1[3], const float r2[3], float q[4]) {
  const float m00 = r0[0], m01 = r0[1], m02 = r0[2];
  const float m10 = r1[0], m11 = r1[1], m12 = r1[2];
  const float m20 = r2[0], m21 = r2[1], m22 = r2[2];
  const float trace = m00 + m11 + m22;
  if (trace > 0.0f) {
    const float s = 2.0f * std::sqrt(trace + 1.0f);
    q[3] = 0.25f * s;
    q[0] = (m12 - m21) / s;
    q[1] = (m20 - m02) / s;
    q[2] = (m01 - m10) / s;
  } else if (m00 > m11 && m00 > m22) {
    const float s = 2.0f * std::sqrt(std::max(0.0f, 1.0f + m00 - m11 - m22));
    q[3] = (m12 - m21) / s;
    q[0] = 0.25f * s;
    q[1] = (m10 + m01) / s;
    q[2] = (m20 + m02) / s;
  } else if (m11 > m22) {
    const float s = 2.0f * std::sqrt(std::max(0.0f, 1.0f + m11 - m00 - m22));
    q[3] = (m20 - m02) / s;
    q[0] = (m10 + m01) / s;
    q[1] = 0.25f * s;
    q[2] = (m21 + m12) / s;
  } else {
    const float s = 2.0f * std::sqrt(std::max(0.0f, 1.0f + m22 - m00 - m11));
    q[3] = (m01 - m10) / s;
    q[0] = (m20 + m02) / s;
    q[1] = (m21 + m12) / s;
    q[2] = 0.25f * s;
  }
  const float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
  if (len > 1e-8f) {
    q[0] /= len;
    q[1] /= len;
    q[2] /= len;
    q[3] /= len;
  } else {
    q[0] = 0.0f;
    q[1] = 0.0f;
    q[2] = 0.0f;
    q[3] = 1.0f;
  }
}

// Decompose a row-vector TRS matrix (column-major glTF floats copied as-is into row-major order).
void decomposeNodeMatrix(const float* m, float translation[3], float rotation[4], float scale[3]) {
  translation[0] = m[12];
  translation[1] = m[13];
  translation[2] = m[14];
  const float rows[3][3] = {{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}};
  float len[3] = {1.0f, 1.0f, 1.0f};
  for (int r = 0; r < 3; ++r) {
    const float l = std::sqrt(rows[r][0] * rows[r][0] + rows[r][1] * rows[r][1] + rows[r][2] * rows[r][2]);
    len[r] = l > 1e-8f ? l : 1.0f;
    scale[r] = len[r];
  }
  float r0[3], r1[3], r2[3];
  for (int c = 0; c < 3; ++c) {
    r0[c] = rows[0][c] / len[0];
    r1[c] = rows[1][c] / len[1];
    r2[c] = rows[2][c] / len[2];
  }
  quatFromRotationRows(r0, r1, r2, rotation);
}


}  // namespace

GltfModel loadGltfModel(const std::string& path) {
  cgltf_options options{};
  cgltf_data* data = nullptr;
  cgltf_result res = cgltf_parse_file(&options, path.c_str(), &data);
  if (res != cgltf_result_success || !data) {
    throw std::runtime_error("glTF: cannot parse file: " + path);
  }
  if (cgltf_load_buffers(&options, data, path.c_str()) != cgltf_result_success) {
    cgltf_free(data);
    throw std::runtime_error("glTF: cannot load buffers (missing .bin?): " + path);
  }

  GltfModel out;
  const std::string baseDir = directoryOf(path);

  // ---- Images -> GltfTextureSource (deduplicated per glTF image index).
  std::vector<int> imageToSource(data->images_count, -1);
  auto textureSourceForImage = [&](int imageIndex) -> int {
    if (imageIndex < 0 || imageIndex >= static_cast<int>(data->images_count)) return -1;
    if (imageToSource[static_cast<size_t>(imageIndex)] >= 0) return imageToSource[static_cast<size_t>(imageIndex)];
    const cgltf_image& img = data->images[imageIndex];
    GltfTextureSource src;
    if (img.buffer_view != nullptr) {
      const cgltf_buffer_view* view = img.buffer_view;
      const uint8_t* bytes = cgltf_buffer_view_data(view);
      if (!bytes) {
        cgltf_free(data);
        throw std::runtime_error("glTF: embedded image has no data: " + path);
      }
      src.embedded = true;
      src.bytes.assign(bytes, bytes + view->size);
    } else if (img.uri != nullptr) {
      const std::string uri = img.uri;
      if (uri.rfind("data:", 0) == 0) {
        const size_t comma = uri.find(',');
        if (comma == std::string::npos) {
          cgltf_free(data);
          throw std::runtime_error("glTF: invalid data URI image: " + path);
        }
        src.embedded = true;
        src.bytes = decodeBase64(uri.substr(comma + 1));
      } else {
        src.path = resolveImageUri(baseDir, uri);
      }
    } else {
      cgltf_free(data);
      throw std::runtime_error("glTF: image without uri/bufferView: " + path);
    }
    out.textures.push_back(std::move(src));
    const int idx = static_cast<int>(out.textures.size() - 1);
    imageToSource[static_cast<size_t>(imageIndex)] = idx;
    return idx;
  };
  auto textureSourceForTexture = [&](const cgltf_texture* tex) -> int {
    if (!tex || !tex->image) return -1;
    const int imageIndex = static_cast<int>(tex->image - data->images);
    return textureSourceForImage(imageIndex);
  };

  // ---- Mesh primitives
  std::vector<std::vector<int>> meshPrimitiveIndices(data->meshes_count);
  for (cgltf_size m = 0; m < data->meshes_count; ++m) {
    const cgltf_mesh& mesh = data->meshes[m];
    meshPrimitiveIndices[m].reserve(mesh.primitives_count);
    for (cgltf_size p = 0; p < mesh.primitives_count; ++p) {
      const cgltf_primitive& prim = mesh.primitives[p];
      if (prim.type != cgltf_primitive_type_triangles) {
        meshPrimitiveIndices[m].push_back(-1);
        continue;
      }
      const cgltf_accessor* posAcc = nullptr;
      const cgltf_accessor* nrmAcc = nullptr;
      const cgltf_accessor* uvAcc = nullptr;
      const cgltf_accessor* jointsAcc = nullptr;
      const cgltf_accessor* weightsAcc = nullptr;
      for (cgltf_size a = 0; a < prim.attributes_count; ++a) {
        const cgltf_attribute& attr = prim.attributes[a];
        if (attr.type == cgltf_attribute_type_position) posAcc = attr.data;
        else if (attr.type == cgltf_attribute_type_normal) nrmAcc = attr.data;
        else if (attr.type == cgltf_attribute_type_texcoord && attr.index == 0) uvAcc = attr.data;
        else if (attr.type == cgltf_attribute_type_joints && attr.index == 0) jointsAcc = attr.data;
        else if (attr.type == cgltf_attribute_type_weights && attr.index == 0) weightsAcc = attr.data;
      }
      if (!posAcc) {
        meshPrimitiveIndices[m].push_back(-1);
        continue;
      }
      const cgltf_size vcount = posAcc->count;
      std::vector<float> pos(static_cast<size_t>(vcount) * 3, 0.0f);
      cgltf_accessor_unpack_floats(posAcc, pos.data(), pos.size());
      std::vector<float> nrm;
      if (nrmAcc && nrmAcc->count == vcount) {
        nrm.assign(static_cast<size_t>(vcount) * 3, 0.0f);
        cgltf_accessor_unpack_floats(nrmAcc, nrm.data(), nrm.size());
      }
      std::vector<float> uv;
      if (uvAcc && uvAcc->count == vcount) {
        uv.assign(static_cast<size_t>(vcount) * 2, 0.0f);
        cgltf_accessor_unpack_floats(uvAcc, uv.data(), uv.size());
      }

      GltfPrimitive gp;
      gp.vertices.resize(static_cast<size_t>(vcount));
      for (cgltf_size i = 0; i < vcount; ++i) {
        GltfVertex& v = gp.vertices[static_cast<size_t>(i)];
        v.px = pos[static_cast<size_t>(i) * 3 + 0];
        v.py = pos[static_cast<size_t>(i) * 3 + 1];
        v.pz = pos[static_cast<size_t>(i) * 3 + 2];
        v.nx = nrm.empty() ? 0.0f : nrm[static_cast<size_t>(i) * 3 + 0];
        v.ny = nrm.empty() ? 1.0f : nrm[static_cast<size_t>(i) * 3 + 1];
        v.nz = nrm.empty() ? 0.0f : nrm[static_cast<size_t>(i) * 3 + 2];
        v.u = uv.empty() ? 0.0f : uv[static_cast<size_t>(i) * 2 + 0];
        v.v = uv.empty() ? 0.0f : uv[static_cast<size_t>(i) * 2 + 1];
      }
      // Sprint 32: JOINTS_0 / WEIGHTS_0 -> per-vertex 4-influence skin. cgltf converts u8/u16/f32
      // accessors to floats; weights are clamped and normalized to sum to 1.
      if (jointsAcc && weightsAcc && jointsAcc->count == vcount && weightsAcc->count == vcount) {
        std::vector<float> jointVals(static_cast<size_t>(vcount) * 4, 0.0f);
        std::vector<float> weightVals(static_cast<size_t>(vcount) * 4, 0.0f);
        cgltf_accessor_unpack_floats(jointsAcc, jointVals.data(), jointVals.size());
        cgltf_accessor_unpack_floats(weightsAcc, weightVals.data(), weightVals.size());
        gp.skin.resize(static_cast<size_t>(vcount));
        for (cgltf_size i = 0; i < vcount; ++i) {
          GltfVertexSkin& sv = gp.skin[static_cast<size_t>(i)];
          float sum = 0.0f;
          for (int k = 0; k < 4; ++k) {
            const float jf = jointVals[static_cast<size_t>(i) * 4 + static_cast<size_t>(k)];
            const float w = std::max(0.0f, weightVals[static_cast<size_t>(i) * 4 + static_cast<size_t>(k)]);
            const long ji = std::lround(jf);
            sv.joints[k] = static_cast<uint16_t>(std::clamp(ji, 0L, 65535L));
            sv.weights[k] = w;
            sum += w;
          }
          if (sum > 1e-8f) {
            for (int k = 0; k < 4; ++k) sv.weights[k] /= sum;
          } else {
            // Degenerate weights: bind entirely to the first joint so the vertex still follows the skin.
            sv.joints[0] = 0;
            sv.weights[0] = 1.0f;
            for (int k = 1; k < 4; ++k) {
              sv.joints[k] = 0;
              sv.weights[k] = 0.0f;
            }
          }
        }
      }
      // Bounding sphere from the vertex AABB center (Sprint 24 culling).
      if (vcount > 0) {
        float mn[3] = {gp.vertices[0].px, gp.vertices[0].py, gp.vertices[0].pz};
        float mx[3] = {mn[0], mn[1], mn[2]};
        for (const GltfVertex& v : gp.vertices) {
          mn[0] = std::min(mn[0], v.px); mx[0] = std::max(mx[0], v.px);
          mn[1] = std::min(mn[1], v.py); mx[1] = std::max(mx[1], v.py);
          mn[2] = std::min(mn[2], v.pz); mx[2] = std::max(mx[2], v.pz);
        }
        for (int k = 0; k < 3; ++k) gp.boundCenter[k] = (mn[k] + mx[k]) * 0.5f;
        float r2 = 0.0f;
        for (const GltfVertex& v : gp.vertices) {
          const float dx = v.px - gp.boundCenter[0];
          const float dy = v.py - gp.boundCenter[1];
          const float dz = v.pz - gp.boundCenter[2];
          r2 = std::max(r2, dx * dx + dy * dy + dz * dz);
        }
        gp.boundRadius = std::sqrt(r2);
      }
      if (prim.indices != nullptr) {
        gp.indices.resize(static_cast<size_t>(prim.indices->count));
        for (cgltf_size i = 0; i < prim.indices->count; ++i) {
          gp.indices[static_cast<size_t>(i)] = static_cast<uint32_t>(cgltf_accessor_read_index(prim.indices, i));
        }
      } else {
        gp.indices.resize(static_cast<size_t>(vcount));
        for (cgltf_size i = 0; i < vcount; ++i) gp.indices[static_cast<size_t>(i)] = static_cast<uint32_t>(i);
      }
      if (prim.material != nullptr) {
        const cgltf_material& mat = *prim.material;
        for (int k = 0; k < 4; ++k) gp.baseColor[k] = mat.pbr_metallic_roughness.base_color_factor[k];
        gp.metallic = mat.pbr_metallic_roughness.metallic_factor;
        gp.roughness = mat.pbr_metallic_roughness.roughness_factor;
        gp.textureIndex = textureSourceForTexture(mat.pbr_metallic_roughness.base_color_texture.texture);
        gp.normalTextureIndex = textureSourceForTexture(mat.normal_texture.texture);
        gp.ormTextureIndex = textureSourceForTexture(mat.pbr_metallic_roughness.metallic_roughness_texture.texture);
        const cgltf_texture* occlusionTex = mat.occlusion_texture.texture;
        const cgltf_texture* ormTex = mat.pbr_metallic_roughness.metallic_roughness_texture.texture;
        gp.ormHasAo = occlusionTex && ormTex && ormTex->image && occlusionTex->image == ormTex->image;
      }
      out.primitives.push_back(std::move(gp));
      meshPrimitiveIndices[m].push_back(static_cast<int>(out.primitives.size() - 1));
    }
  }

  // ---- Sprint 32: nodes (hierarchy + base TRS), skins and animations
  out.nodes.resize(static_cast<size_t>(data->nodes_count));
  for (cgltf_size n = 0; n < data->nodes_count; ++n) {
    const cgltf_node& node = data->nodes[n];
    GltfNode& gn = out.nodes[static_cast<size_t>(n)];
    gn.name = node.name ? node.name : "";
    gn.parent = node.parent ? static_cast<int>(node.parent - data->nodes) : -1;
    if (node.has_matrix) {
      decomposeNodeMatrix(node.matrix, gn.translation, gn.rotation, gn.scale);
    } else {
      if (node.has_translation) {
        for (int k = 0; k < 3; ++k) gn.translation[k] = node.translation[k];
      }
      if (node.has_rotation) {
        float q[4] = {node.rotation[0], node.rotation[1], node.rotation[2], node.rotation[3]};
        const float ql = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
        if (ql > 1e-8f) {
          for (int k = 0; k < 4; ++k) gn.rotation[k] = q[k] / ql;
        }
      }
      if (node.has_scale) {
        for (int k = 0; k < 3; ++k) gn.scale[k] = node.scale[k];
      }
    }
  }

  out.skins.resize(static_cast<size_t>(data->skins_count));
  for (cgltf_size s = 0; s < data->skins_count; ++s) {
    const cgltf_skin& skin = data->skins[s];
    GltfSkin& gs = out.skins[static_cast<size_t>(s)];
    gs.name = skin.name ? skin.name : "";
    gs.joints.reserve(static_cast<size_t>(skin.joints_count));
    for (cgltf_size j = 0; j < skin.joints_count; ++j) {
      gs.joints.push_back(skin.joints[j] ? static_cast<int>(skin.joints[j] - data->nodes) : -1);
    }
    gs.inverseBindMatrices.assign(static_cast<size_t>(skin.joints_count), identityMatrix());
    if (skin.inverse_bind_matrices && skin.inverse_bind_matrices->count > 0) {
      const cgltf_size count = std::min(static_cast<cgltf_size>(gs.joints.size()), skin.inverse_bind_matrices->count);
      std::vector<float> mats(static_cast<size_t>(count) * 16, 0.0f);
      cgltf_accessor_unpack_floats(skin.inverse_bind_matrices, mats.data(), mats.size());
      for (cgltf_size j = 0; j < count; ++j) {
        for (int k = 0; k < 16; ++k) gs.inverseBindMatrices[static_cast<size_t>(j)][static_cast<size_t>(k)] = mats[static_cast<size_t>(j) * 16 + static_cast<size_t>(k)];
      }
    }
  }

  for (cgltf_size a = 0; a < data->animations_count; ++a) {
    const cgltf_animation& anim = data->animations[a];
    GltfAnimation ga;
    ga.name = anim.name ? anim.name : "";
    for (cgltf_size c = 0; c < anim.channels_count; ++c) {
      const cgltf_animation_channel& ch = anim.channels[c];
      if (!ch.sampler || !ch.sampler->input || !ch.sampler->output || !ch.target_node) continue;
      GltfAnimPath animPath;
      int comps = 0;
      if (ch.target_path == cgltf_animation_path_type_translation) {
        animPath = GltfAnimPath::Translation;
        comps = 3;
      } else if (ch.target_path == cgltf_animation_path_type_rotation) {
        animPath = GltfAnimPath::Rotation;
        comps = 4;
      } else if (ch.target_path == cgltf_animation_path_type_scale) {
        animPath = GltfAnimPath::Scale;
        comps = 3;
      } else {
        continue;  // morph weights are not supported
      }
      if (ch.sampler->interpolation == cgltf_interpolation_type_cubic_spline) continue;  // LINEAR / STEP only
      const cgltf_accessor* inAcc = ch.sampler->input;
      const cgltf_accessor* outAcc = ch.sampler->output;
      // input elements are scalar times; output elements are VEC3 / VEC4 keys (count, not float count).
      if (inAcc->count == 0 || outAcc->count < inAcc->count) continue;
      GltfAnimChannel gc;
      gc.node = static_cast<int>(ch.target_node - data->nodes);
      gc.path = animPath;
      gc.step = ch.sampler->interpolation == cgltf_interpolation_type_step;
      gc.times.resize(static_cast<size_t>(inAcc->count));
      cgltf_accessor_unpack_floats(inAcc, gc.times.data(), gc.times.size());
      gc.values.resize(static_cast<size_t>(inAcc->count) * static_cast<size_t>(comps));
      cgltf_accessor_unpack_floats(outAcc, gc.values.data(), gc.values.size());
      if (!gc.times.empty()) ga.duration = std::max(ga.duration, gc.times.back());
      ga.channels.push_back(std::move(gc));
    }
    if (!ga.channels.empty()) out.animations.push_back(std::move(ga));
  }

  // ---- Node instances (flatten hierarchy into world matrices; skinned nodes keep an identity matrix)
  for (cgltf_size n = 0; n < data->nodes_count; ++n) {
    const cgltf_node& node = data->nodes[n];
    if (!node.mesh) continue;
    const cgltf_mesh* mesh = node.mesh;
    const int meshIndex = static_cast<int>(mesh - data->meshes);
    const int skinIndex = node.skin ? static_cast<int>(node.skin - data->skins) : -1;
    const bool skinned = skinIndex >= 0 && static_cast<size_t>(skinIndex) < out.skins.size();
    float world[16] = {};
    if (skinned) {
      // glTF: a skinned mesh node's transform is ignored; joints deform vertices in model space.
      const std::array<float, 16> id = identityMatrix();
      for (int k = 0; k < 16; ++k) world[k] = id[static_cast<size_t>(k)];
    } else {
      cgltf_node_transform_world(&node, world);
    }
    for (int localPrim = 0; localPrim < static_cast<int>(meshPrimitiveIndices[static_cast<size_t>(meshIndex)].size()); ++localPrim) {
      const int primIndex = meshPrimitiveIndices[static_cast<size_t>(meshIndex)][static_cast<size_t>(localPrim)];
      if (primIndex < 0) continue;
      // Only use the skin when this mesh's primitive actually carries JOINTS_0 / WEIGHTS_0.
      if (skinned && out.primitives[static_cast<size_t>(primIndex)].skin.empty()) continue;
      GltfInstance inst;
      inst.primitive = primIndex;
      inst.node = static_cast<int>(n);
      inst.skin = skinned ? skinIndex : -1;
      // cgltf stores 16 floats in column-major order for column-vector math. DirectXMath uses row-vector math
      // with row-major memory: the same 16 floats in the same order already represent the transposed
      // (row-vector) matrix, so the values can be copied as-is.
      for (int k = 0; k < 16; ++k) inst.matrix[static_cast<size_t>(k)] = world[k];
      out.instances.push_back(inst);
    }
  }
  if (out.instances.empty()) {
    // No scene nodes reference a mesh: show all primitives with identity transforms.
    for (size_t i = 0; i < out.primitives.size(); ++i) {
      GltfInstance inst;
      inst.primitive = static_cast<int>(i);
      inst.matrix = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
      out.instances.push_back(inst);
    }
  }

  cgltf_free(data);
  if (out.primitives.empty()) throw std::runtime_error("glTF: no triangle meshes found: " + path);
  return out;
}
