#include "savegame.h"

#include "json.h"

#include <ctime>
#include <filesystem>
#include <fstream>

namespace {

std::string nowString() {
  const std::time_t t = std::time(nullptr);
  std::tm tm{};
  localtime_s(&tm, &t);
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
  return std::string(buf);
}

}  // namespace

bool writeSaveFile(const std::string& path, const Game& game) {
  try {
    Json root = Json::makeObject();
    root.set("version", Json::makeNumber(1));
    root.set("scene", Json::makeString(game.scene.name));
    root.set("savedAt", Json::makeString(nowString()));
    root.set("state", game.saveStateJson());
    const std::filesystem::path p(path);
    if (p.has_parent_path()) {
      std::error_code ec;
      std::filesystem::create_directories(p.parent_path(), ec);
    }
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f << root.dump(2) << "\n";
    f.flush();
    return static_cast<bool>(f);
  } catch (...) {
    return false;
  }
}

bool readSaveFile(const std::string& path, Game& game, std::string& errOut) {
  try {
    const Json root = Json::parseFile(path);
    if (!root.isObject() || !root.has("state") || !root.at("state").isObject()) {
      errOut = "save file has no 'state' object";
      return false;
    }
    if (root.has("scene") && root.at("scene").isString() && root.at("scene").string("") != game.scene.name) {
      errOut = "save is for scene '" + root.at("scene").string("") + "' but current scene is '" + game.scene.name + "'";
      return false;
    }
    std::string stateErr;
    if (!game.loadStateJson(root.at("state"), &stateErr)) {
      errOut = stateErr.empty() ? "invalid state in save file" : stateErr;
      return false;
    }
    return true;
  } catch (const std::exception& e) {
    errOut = e.what();
    return false;
  }
}
