#include "settings.h"

#include "json.h"
#include "platform_win32.h"

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace {

const KeyActionDef kActions[] = {
    {"forward", "前へ (W)"},     {"back", "後ろへ (S)"},   {"left", "左へ (A)"},       {"right", "右へ (D)"},
    {"jump", "ジャンプ"},        {"camLeft", "カメラ左"},  {"camRight", "カメラ右"},   {"reset", "リセット"},
    {"pause", "ポーズ"},         {"save", "セーブ (F5)"},  {"load", "ロード (F9)"},
};

const char* const kKeyChoices[] = {"W", "A", "S", "D", "E", "Q", "R", "T", "F", "G", "Space", "Up", "Down",
                                   "Left", "Right", "Tab", "Enter", "F5", "F9", "P", "F1", "F2"};
const char* const kQualityNames[] = {"low", "medium", "high", "ultra"};

std::string findExistingSettings(const std::string& path) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path p(path);
  if (fs::exists(p, ec)) return p.string();
  const fs::path ep = fs::path(exeDirWide()) / p;
  if (fs::exists(ep, ec)) return ep.string();
  return std::string();
}

float readVol(const Json& j, const char* key, float def) {
  if (!j.has(key) || !j.at(key).isNumber()) return def;
  const double v = j.at(key).number(def);
  return static_cast<float>(v < 0.0 ? 0.0 : (v > 1.5 ? 1.5 : v));
}

std::string readKey(const Json& keys, const char* id, const std::string& def) {
  if (!keys.has(id) || !keys.at(id).isString()) return def;
  const std::string v = keys.at(id).string(def);
  return keyNameToVk(v) != 0 ? v : def;
}

}  // namespace

const KeyActionDef* keyActionDefs(int& count) {
  count = static_cast<int>(sizeof(kActions) / sizeof(kActions[0]));
  return kActions;
}

bool isValidQuality(const std::string& quality) {
  for (const char* name : kQualityNames) {
    if (quality == name) return true;
  }
  return false;
}

int defaultInternalResolutionFor(const std::string& quality) {
  if (quality == "low") return 50;
  if (quality == "medium") return 75;
  return 100;
}

const char* const* qualityNames(int& count) {
  count = static_cast<int>(std::size(kQualityNames));
  return kQualityNames;
}

QualityProfile qualityProfileFor(const std::string& quality, int internalResolutionOverride) {
  QualityProfile q;
  if (quality == "low") {
    q = {50, 1, false, false, 0, 1, 1024, 2, false, false};
  } else if (quality == "medium") {
    q = {75, 1, true, true, 4, 4, 2048, 3, true, true};
  } else if (quality == "ultra") {
    q = {100, 4, true, true, 6, 16, 4096, 4, true, true};
  } else {
    q = {100, 4, true, true, 6, 8, 2048, 4, true, true};  // "high" (default): Sprint 26 HDR + Sprint 28 4 cascades + Sprint 29 AO/IBL
  }
  if (internalResolutionOverride > 0) {
    q.internalResolution = internalResolutionOverride < 50 ? 50 : (internalResolutionOverride > 100 ? 100 : internalResolutionOverride);
  }
  return q;
}

std::string* findKeySlot(Settings& s, const std::string& id) {
  if (id == "forward") return &s.keyForward;
  if (id == "back") return &s.keyBack;
  if (id == "left") return &s.keyLeft;
  if (id == "right") return &s.keyRight;
  if (id == "jump") return &s.keyJump;
  if (id == "camLeft") return &s.keyCamLeft;
  if (id == "camRight") return &s.keyCamRight;
  if (id == "reset") return &s.keyReset;
  if (id == "pause") return &s.keyPause;
  if (id == "save") return &s.keySave;
  if (id == "load") return &s.keyLoad;
  return nullptr;
}

std::string findKeyName(const Settings& s, const std::string& id) {
  Settings copy = s;
  const std::string* p = findKeySlot(copy, id);
  return p ? *p : std::string();
}

const char* const* keyNameChoices(int& count) {
  count = static_cast<int>(sizeof(kKeyChoices) / sizeof(kKeyChoices[0]));
  return kKeyChoices;
}

int keyNameToVk(const std::string& name) {
  if (name.size() == 1) {
    const char c = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return c;
    return 0;
  }
  if (name == "Space") return VK_SPACE;
  if (name == "Up") return VK_UP;
  if (name == "Down") return VK_DOWN;
  if (name == "Left") return VK_LEFT;
  if (name == "Right") return VK_RIGHT;
  if (name == "Tab") return VK_TAB;
  if (name == "Enter") return VK_RETURN;
  if (name == "Esc" || name == "Escape") return VK_ESCAPE;
  if (name == "Shift") return VK_SHIFT;
  if (name == "Ctrl" || name == "Control") return VK_CONTROL;
  if (name == "Alt") return VK_MENU;
  if (name == "Backspace") return VK_BACK;
  if (name.size() >= 2 && (name[0] == 'F' || name[0] == 'f')) {
    const int n = std::atoi(name.c_str() + 1);
    if (n >= 1 && n <= 12) return VK_F1 + (n - 1);
  }
  return 0;
}

std::string vkToKeyName(int vk) {
  if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, static_cast<char>(vk));
  if (vk == VK_SPACE) return "Space";
  if (vk == VK_UP) return "Up";
  if (vk == VK_DOWN) return "Down";
  if (vk == VK_LEFT) return "Left";
  if (vk == VK_RIGHT) return "Right";
  if (vk == VK_TAB) return "Tab";
  if (vk == VK_RETURN) return "Enter";
  if (vk == VK_ESCAPE) return "Esc";
  if (vk == VK_SHIFT) return "Shift";
  if (vk == VK_CONTROL) return "Ctrl";
  if (vk == VK_MENU) return "Alt";
  if (vk >= VK_F1 && vk <= VK_F12) return "F" + std::to_string(vk - VK_F1 + 1);
  return std::string();
}

Settings loadSettings(const std::string& path) {
  Settings s;
  const std::string found = findExistingSettings(path);
  if (found.empty()) return s;
  try {
    const Json j = Json::parseFile(found);
    if (!j.isObject()) return s;
    s.masterVolume = readVol(j, "masterVolume", s.masterVolume);
    s.bgmVolume = readVol(j, "bgmVolume", s.bgmVolume);
    s.sfxVolume = readVol(j, "sfxVolume", s.sfxVolume);
    if (j.has("language") && j.at("language").isString()) s.language = j.at("language").string("ja");
    if (j.has("vsync") && j.at("vsync").isBool()) s.vsync = j.at("vsync").boolean(true);
    if (j.has("fpsLimit") && j.at("fpsLimit").isNumber()) {
      s.fpsLimit = static_cast<int>(j.at("fpsLimit").number(0.0));
      if (s.fpsLimit < 0) s.fpsLimit = 0;
      if (s.fpsLimit > 1000) s.fpsLimit = 1000;
    }
    if (j.has("quality") && j.at("quality").isString()) {
      const std::string q = j.at("quality").string("high");
      if (isValidQuality(q)) s.quality = q;
    }
    s.internalResolution = defaultInternalResolutionFor(s.quality);
    if (j.has("internalResolution") && j.at("internalResolution").isNumber()) {
      s.internalResolution = static_cast<int>(j.at("internalResolution").number(100.0));
      if (s.internalResolution < 50) s.internalResolution = 50;
      if (s.internalResolution > 100) s.internalResolution = 100;
    }
    if (j.has("fullscreen") && j.at("fullscreen").isBool()) s.fullscreen = j.at("fullscreen").boolean(false);
    if (j.has("keys") && j.at("keys").isObject()) {
      const Json& k = j.at("keys");
      s.keyForward = readKey(k, "forward", s.keyForward);
      s.keyBack = readKey(k, "back", s.keyBack);
      s.keyLeft = readKey(k, "left", s.keyLeft);
      s.keyRight = readKey(k, "right", s.keyRight);
      s.keyJump = readKey(k, "jump", s.keyJump);
      s.keyCamLeft = readKey(k, "camLeft", s.keyCamLeft);
      s.keyCamRight = readKey(k, "camRight", s.keyCamRight);
      s.keyReset = readKey(k, "reset", s.keyReset);
      s.keyPause = readKey(k, "pause", s.keyPause);
      s.keySave = readKey(k, "save", s.keySave);
      s.keyLoad = readKey(k, "load", s.keyLoad);
    }
  } catch (...) {
    return Settings{};
  }
  return s;
}

bool saveSettings(const Settings& s, const std::string& path) {
  try {
    Json j = Json::makeObject();
    j.set("masterVolume", Json::makeNumber(s.masterVolume));
    j.set("bgmVolume", Json::makeNumber(s.bgmVolume));
    j.set("sfxVolume", Json::makeNumber(s.sfxVolume));
    j.set("language", Json::makeString(s.language));
    j.set("vsync", Json::makeBool(s.vsync));
    j.set("fpsLimit", Json::makeNumber(s.fpsLimit));
    j.set("quality", Json::makeString(s.quality));
    j.set("internalResolution", Json::makeNumber(s.internalResolution));
    j.set("fullscreen", Json::makeBool(s.fullscreen));
    Json k = Json::makeObject();
    k.set("forward", Json::makeString(s.keyForward));
    k.set("back", Json::makeString(s.keyBack));
    k.set("left", Json::makeString(s.keyLeft));
    k.set("right", Json::makeString(s.keyRight));
    k.set("jump", Json::makeString(s.keyJump));
    k.set("camLeft", Json::makeString(s.keyCamLeft));
    k.set("camRight", Json::makeString(s.keyCamRight));
    k.set("reset", Json::makeString(s.keyReset));
    k.set("pause", Json::makeString(s.keyPause));
    k.set("save", Json::makeString(s.keySave));
    k.set("load", Json::makeString(s.keyLoad));
    j.set("keys", k);
    const std::filesystem::path p(path);
    if (p.has_parent_path()) {
      std::error_code ec;
      std::filesystem::create_directories(p.parent_path(), ec);
    }
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f << j.dump(2) << "\n";
    f.flush();
    return static_cast<bool>(f);
  } catch (...) {
    return false;
  }
}
