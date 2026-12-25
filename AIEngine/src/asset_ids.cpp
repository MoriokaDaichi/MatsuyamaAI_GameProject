#include "asset_ids.h"

#include <unordered_map>
#include <vector>

namespace {

// Rule exception: Game (headless) assigns integer asset handles in Game::load() and SceneGpu (GPU layer)
// resolves them later from DrawItem by id without strings. A single process-wide path<->id registry is
// kept here because the existing Game/DrawItem/SceneGpu APIs have no registry parameter; adding one
// would thread Win32-free plumbing through every headless caller just to avoid this static table.

struct AssetTable {
  std::vector<std::string> paths;
  std::unordered_map<std::string, int> ids;
};

AssetTable& textureTable() {
  static AssetTable table;
  return table;
}

AssetTable& modelTable() {
  static AssetTable table;
  return table;
}

int intern(AssetTable& table, const std::string& path) {
  if (path.empty()) return -1;
  const auto it = table.ids.find(path);
  if (it != table.ids.end()) return it->second;
  const int id = static_cast<int>(table.paths.size());
  table.paths.push_back(path);
  table.ids.emplace(path, id);
  return id;
}

}  // namespace

int internTextureAsset(const std::string& path) { return intern(textureTable(), path); }
int internModelAsset(const std::string& path) { return intern(modelTable(), path); }

const std::string& textureAssetPath(int id) {
  static const std::string kEmpty;
  const AssetTable& table = textureTable();
  if (id < 0 || id >= static_cast<int>(table.paths.size())) return kEmpty;
  return table.paths[static_cast<size_t>(id)];
}

const std::string& modelAssetPath(int id) {
  static const std::string kEmpty;
  const AssetTable& table = modelTable();
  if (id < 0 || id >= static_cast<int>(table.paths.size())) return kEmpty;
  return table.paths[static_cast<size_t>(id)];
}

int textureAssetCount() { return static_cast<int>(textureTable().paths.size()); }
int modelAssetCount() { return static_cast<int>(modelTable().paths.size()); }
