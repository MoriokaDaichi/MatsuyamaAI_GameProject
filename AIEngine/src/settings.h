#pragma once
#include <string>

// User settings (Sprint 3): stored as human-readable text JSON (settings.json, git-ignored).
// Volumes feed AudioEngine multipliers, language selects locales/<lang>.json, key bindings map action ids to VK names.
struct Settings {
  float masterVolume = 1.0f;
  float bgmVolume = 1.0f;
  float sfxVolume = 1.0f;
  std::string language = "ja";
  bool vsync = true;    // play: Present sync interval 1 when true; ALLOW_TEARING when false (if supported)
  int fpsLimit = 0;     // play: FPS cap (0 = unlimited; minimized window is capped at 60)

  std::string keyForward = "W";
  std::string keyBack = "S";
  std::string keyLeft = "A";
  std::string keyRight = "D";
  std::string keyJump = "Space";
  std::string keyCamLeft = "Q";
  std::string keyCamRight = "E";
  std::string keyReset = "R";
  std::string keyPause = "P";
  std::string keySave = "F5";
  std::string keyLoad = "F9";
};

struct KeyActionDef {
  const char* id;
  const char* label;
};

// All rebindable actions (id is the key used in settings.json "keys", label is shown in Studio).
const KeyActionDef* keyActionDefs(int& count);
// Existing binding for an action id, or nullptr when the id is unknown.
std::string* findKeySlot(Settings& s, const std::string& id);
std::string findKeyName(const Settings& s, const std::string& id);
// Candidate key names offered by the Studio rebind combo box.
const char* const* keyNameChoices(int& count);

// Virtual-key helpers (Win32 VK codes). keyNameToVk returns 0 for unknown names.
int keyNameToVk(const std::string& name);
std::string vkToKeyName(int vk);

// Loads settings from path (falls back to <exeDir>/<filename> and finally defaults when missing/invalid).
Settings loadSettings(const std::string& path);
// Writes the settings JSON (creates parent directories). Returns false on failure.
bool saveSettings(const Settings& s, const std::string& path);
