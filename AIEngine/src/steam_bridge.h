#pragma once
#include <memory>
#include <string>

// Optional Steamworks hook (Sprint 4). No Steamworks SDK headers or import library are required: at runtime the
// bridge tries to LoadLibrary("steam_api64.dll") next to the exe / in PATH and resolves the flat C API
// (SteamAPI_Init / SteamAPI_Shutdown / SteamAPI_RunCallbacks / SteamAPI_SteamUserStats /
// SteamAPI_ISteamUserStats_SetAchievement / SteamAPI_ISteamUserStats_StoreStats). When the DLL or Steam client is
// absent, init() returns false with a readable status() and the game runs normally.
class SteamBridge {
public:
  SteamBridge();
  ~SteamBridge();
  SteamBridge(const SteamBridge&) = delete;
  SteamBridge& operator=(const SteamBridge&) = delete;

  bool init();
  void shutdown();
  bool available() const;
  // Unlocks + stores an achievement (no-op when Steam is unavailable). Returns true when the call was issued.
  bool unlockAchievement(const std::string& id);
  void runCallbacks();
  const std::string& status() const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
