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
      for (cgltf_size a = 0; a < prim.attributes_count; ++a) {
        const cgltf_attribute& attr = prim.attributes[a];
        if (attr.type == cgltf_attribute_type_position) posAcc = attr.data;
        else if (attr.type == cgltf_attribute_type_normal) nrmAcc = attr.data;
        else if (attr.type == cgltf_attribute_type_texcoord && attr.index == 0) uvAcc = attr.data;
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

  // ---- Node instances (flatten hierarchy into world matrices; skinning/morph targets ignored)
  for (cgltf_size n = 0; n < data->nodes_count; ++n) {
    const cgltf_node& node = data->nodes[n];
    if (!node.mesh) continue;
    const cgltf_mesh* mesh = node.mesh;
    const int meshIndex = static_cast<int>(mesh - data->meshes);
    float world[16] = {};
    cgltf_node_transform_world(&node, world);
    for (int localPrim = 0; localPrim < static_cast<int>(meshPrimitiveIndices[static_cast<size_t>(meshIndex)].size()); ++localPrim) {
      const int primIndex = meshPrimitiveIndices[static_cast<size_t>(meshIndex)][static_cast<size_t>(localPrim)];
      if (primIndex < 0) continue;
      GltfInstance inst;
      inst.primitive = primIndex;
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
