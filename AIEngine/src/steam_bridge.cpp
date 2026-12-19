#include "steam_bridge.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {

using SteamInitFn = bool (*)();
using SteamShutdownFn = void (*)();
using SteamRunCallbacksFn = void (*)();
using SteamUserStatsFn = void* (*)();
using SetAchievementFn = bool (*)(void*, const char*);
using StoreStatsFn = bool (*)(void*);
using GetAchievementFn = bool (*)(void*, const char*, bool*);

template <typename T>
T resolve(HMODULE mod, const char* name) {
  return reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(mod, name)));
}

}  // namespace

struct SteamBridge::Impl {
  HMODULE mod = nullptr;
  void* userStats = nullptr;
  SteamInitFn apiInit = nullptr;
  SteamShutdownFn apiShutdown = nullptr;
  SteamRunCallbacksFn runCallbacks = nullptr;
  SteamUserStatsFn getUserStats = nullptr;
  SetAchievementFn setAchievement = nullptr;
  StoreStatsFn storeStats = nullptr;
  GetAchievementFn getAchievement = nullptr;
  bool initialized = false;
  std::string status = "not initialized";
};

SteamBridge::SteamBridge() : impl_(std::make_unique<Impl>()) {}
SteamBridge::~SteamBridge() { shutdown(); }

bool SteamBridge::init() {
  if (impl_->initialized) return true;
  impl_->mod = LoadLibraryW(L"steam_api64.dll");
  if (!impl_->mod) {
    impl_->status = "steam_api64.dll not found (Steam disabled)";
    return false;
  }
  impl_->apiInit = resolve<SteamInitFn>(impl_->mod, "SteamAPI_Init");
  impl_->apiShutdown = resolve<SteamShutdownFn>(impl_->mod, "SteamAPI_Shutdown");
  impl_->runCallbacks = resolve<SteamRunCallbacksFn>(impl_->mod, "SteamAPI_RunCallbacks");
  impl_->getUserStats = resolve<SteamUserStatsFn>(impl_->mod, "SteamAPI_SteamUserStats");
  impl_->setAchievement = resolve<SetAchievementFn>(impl_->mod, "SteamAPI_ISteamUserStats_SetAchievement");
  impl_->storeStats = resolve<StoreStatsFn>(impl_->mod, "SteamAPI_ISteamUserStats_StoreStats");
  impl_->getAchievement = resolve<GetAchievementFn>(impl_->mod, "SteamAPI_ISteamUserStats_GetAchievement");
  if (!impl_->apiInit || !impl_->getUserStats || !impl_->setAchievement) {
    impl_->status = "steam_api64.dll is missing required flat API exports";
    FreeLibrary(impl_->mod);
    impl_->mod = nullptr;
    return false;
  }
  if (!impl_->apiInit()) {
    impl_->status = "SteamAPI_Init failed (Steam client not running?)";
    FreeLibrary(impl_->mod);
    impl_->mod = nullptr;
    return false;
  }
  impl_->initialized = true;
  impl_->userStats = impl_->getUserStats();
  impl_->status = "connected";
  return true;
}

void SteamBridge::shutdown() {
  if (impl_->initialized) {
    if (impl_->apiShutdown) impl_->apiShutdown();
    impl_->initialized = false;
  }
  if (impl_->mod) {
    FreeLibrary(impl_->mod);
    impl_->mod = nullptr;
  }
  impl_->userStats = nullptr;
  impl_->status = "shutdown";
}

bool SteamBridge::available() const { return impl_->initialized; }

bool SteamBridge::unlockAchievement(const std::string& id) {
  if (!impl_->initialized || !impl_->userStats || !impl_->setAchievement || id.empty()) return false;
  bool ok = impl_->setAchievement(impl_->userStats, id.c_str());
  if (impl_->storeStats) ok = impl_->storeStats(impl_->userStats) && ok;
  return ok;
}

void SteamBridge::runCallbacks() {
  if (impl_->initialized && impl_->runCallbacks) impl_->runCallbacks();
}

const std::string& SteamBridge::status() const { return impl_->status; }
