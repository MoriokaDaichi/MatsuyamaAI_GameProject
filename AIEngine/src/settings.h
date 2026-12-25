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
  // Sprint 27: graphics quality preset and 3D internal resolution scale (HUD always draws at output resolution).
  std::string quality = "high";  // low | medium | high | ultra (default high = Sprint 26 look)
  int internalResolution = 100;  // 50..100 percent; default = preset's value when the key is omitted
  bool fullscreen = false;       // borderless fullscreen on startup (play; watch uses --fullscreen)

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

// Sprint 27: quality presets. Each preset controls the 3D internal resolution default, MSAA request (device may
// fall back to 1x), FXAA (false = forced off, true = honor render.fxaa), bloom enable + active bloom mip count,
// anisotropy override, and shadow map size (not recreated on window resize).
struct QualityProfile {
  int internalResolution = 100;
  int msaa = 4;
  bool fxaa = true;
  bool bloom = true;
  int bloomLevels = 6;
  int anisotropy = 8;
  int shadowMapSize = 2048;
  int shadowCascades = 4;  // Sprint 28: shadow map array slices (low 2, medium 3, high/ultra 4)
  bool ao = true;             // Sprint 29: SSAO enabled (low has no AO)
  bool environmentMap = true; // Sprint 29: allow scene render.environmentMap HDR IBL (low disables)
};

bool isValidQuality(const std::string& quality);
int defaultInternalResolutionFor(const std::string& quality);  // 50 / 75 / 100 / 100
const char* const* qualityNames(int& count);                   // {"low","medium","high","ultra"}
QualityProfile qualityProfileFor(const std::string& quality, int internalResolutionOverride = 0);

// Loads settings from path (falls back to <exeDir>/<filename> and finally defaults when missing/invalid).
Settings loadSettings(const std::string& path);
// Writes the settings JSON (creates parent directories). Returns false on failure.
bool saveSettings(const Settings& s, const std::string& path);
