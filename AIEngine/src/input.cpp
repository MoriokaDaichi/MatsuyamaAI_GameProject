#include "input.h"

#include <windows.h>

#include "json.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>

InputState InputScript::at(int frameIndex) const {
  if (frameIndex < 0 || frameIndex >= static_cast<int>(frames.size())) return InputState{};
  return frames[static_cast<size_t>(frameIndex)];
}

void saveInputScript(const std::string& path, const std::string& sceneName, const std::vector<InputState>& frames) {
  // Json::dump formats numbers with %.9g, which round-trips every float exactly (needed for bit-identical replay).
  Json root = Json::makeObject();
  root.set("version", Json::makeNumber(1));
  root.set("scene", Json::makeString(sceneName));
  root.set("frameCount", Json::makeNumber(static_cast<double>(frames.size())));
  Json arr = Json::makeArray();
  for (const InputState& in : frames) {
    Json f = Json::makeArray();
    f.push(Json::makeNumber(static_cast<double>(in.x)));
    f.push(Json::makeNumber(static_cast<double>(in.z)));
    f.push(Json::makeNumber(in.jump ? 1.0 : 0.0));
    f.push(Json::makeNumber(static_cast<double>(in.lookX)));
    f.push(Json::makeNumber(static_cast<double>(in.lookY)));
    arr.push(f);
  }
  root.set("frames", arr);

  const std::filesystem::path p(path);
  if (p.has_parent_path()) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
  }
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  if (!out) throw std::runtime_error("cannot write input script: " + path);
  out << root.dump(-1) << "\n";
  out.flush();
  if (!out) throw std::runtime_error("failed while writing input script: " + path);
}

InputScript loadInputScript(const std::string& path) {
  const Json root = Json::parseFile(path);
  if (!root.isObject()) throw std::runtime_error("input script: top-level value must be an object");
  if (!root.has("frames") || !root.at("frames").isArray())
    throw std::runtime_error("input script: 'frames' must be an array");
  InputScript script;
  script.scene = root.has("scene") ? root.at("scene").string("") : std::string();
  for (const Json& f : root.at("frames").arrayValue) {
    if (!f.isArray() || f.size() < 2)
      throw std::runtime_error("input script: each frame must be an array [x, z, jump, lookX, lookY]");
    InputState in;
    in.x = f[0].f(0.0f);
    in.z = f[1].f(0.0f);
    in.jump = f.size() > 2 && f[2].f(0.0f) != 0.0f;
    in.lookX = f.size() > 3 ? f[3].f(0.0f) : 0.0f;
    in.lookY = f.size() > 4 ? f[4].f(0.0f) : 0.0f;
    script.frames.push_back(in);
  }
  return script;
}

namespace {

// Minimal XInput ABI (avoids pulling in xinput.h / xinput.lib).
struct XInputGamepad {
  WORD buttons;
  BYTE leftTrigger;
  BYTE rightTrigger;
  SHORT thumbLX;
  SHORT thumbLY;
  SHORT thumbRX;
  SHORT thumbRY;
};

struct XInputState {
  DWORD packetNumber;
  XInputGamepad gamepad;
};

using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XInputState*);

constexpr WORD kPadDpadUp = 0x0001;
constexpr WORD kPadDpadDown = 0x0002;
constexpr WORD kPadDpadLeft = 0x0004;
constexpr WORD kPadDpadRight = 0x0008;
constexpr WORD kPadStart = 0x0010;
constexpr WORD kPadBack = 0x0020;
constexpr WORD kPadA = 0x1000;

XInputGetStateFn resolveXInput() {
  static XInputGetStateFn fn = []() -> XInputGetStateFn {
    const wchar_t* dlls[] = {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"};
    for (const wchar_t* dll : dlls) {
      HMODULE mod = LoadLibraryW(dll);
      if (!mod) continue;
      auto f = reinterpret_cast<XInputGetStateFn>(GetProcAddress(mod, "XInputGetState"));
      if (f) return f;
    }
    return nullptr;
  }();
  return fn;
}

float applyDeadzone(SHORT raw, float deadzone) {
  float v = static_cast<float>(raw) / 32767.0f;
  v = std::clamp(v, -1.0f, 1.0f);
  const float a = std::fabs(v);
  if (a <= deadzone) return 0.0f;
  const float scaled = (a - deadzone) / (1.0f - deadzone);
  return std::copysign(std::min(scaled, 1.0f), v);
}

}  // namespace

GamepadState pollGamepad() {
  GamepadState out;
  const XInputGetStateFn getState = resolveXInput();
  if (!getState) return out;
  constexpr float kDeadzone = 0.22f;
  for (DWORD slot = 0; slot < 4; ++slot) {
    XInputState xs{};
    if (getState(slot, &xs) != 0) continue;  // ERROR_SUCCESS == 0
    out.connected = true;
    out.moveX = applyDeadzone(xs.gamepad.thumbLX, kDeadzone);
    out.moveZ = -applyDeadzone(xs.gamepad.thumbLY, kDeadzone);  // stick up = forward (W, -Z input)
    out.lookX = applyDeadzone(xs.gamepad.thumbRX, kDeadzone);
    out.lookY = applyDeadzone(xs.gamepad.thumbRY, kDeadzone);
    if (xs.gamepad.buttons & kPadDpadLeft) out.moveX = -1.0f;
    if (xs.gamepad.buttons & kPadDpadRight) out.moveX = 1.0f;
    if (xs.gamepad.buttons & kPadDpadUp) out.moveZ = -1.0f;
    if (xs.gamepad.buttons & kPadDpadDown) out.moveZ = 1.0f;
    out.jump = (xs.gamepad.buttons & kPadA) != 0;
    out.start = (xs.gamepad.buttons & kPadStart) != 0;
    out.back = (xs.gamepad.buttons & kPadBack) != 0;
    break;
  }
  return out;
}

void mergeGamepad(InputState& in, const GamepadState& pad) {
  if (!pad.connected) return;
  if (std::fabs(pad.moveX) > 0.001f) in.x = pad.moveX;
  if (std::fabs(pad.moveZ) > 0.001f) in.z = pad.moveZ;
  if (std::fabs(pad.lookX) > 0.001f) in.lookX = pad.lookX;
  if (std::fabs(pad.lookY) > 0.001f) in.lookY = pad.lookY;
  if (pad.jump) in.jump = true;
}
