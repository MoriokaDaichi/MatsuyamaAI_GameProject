#pragma once
#include "game.h"

#include <string>
#include <vector>

// Recorded / scripted player input (Sprint 2). The simulation is deterministic, so replaying the same
// InputState sequence frame by frame reproduces exactly the same state hash.
// Text JSON format:
//   { "version": 1, "scene": "...", "frameCount": N, "frames": [ [x, z, jump(0|1), lookX, lookY], ... ] }
struct InputScript {
  std::string scene;
  std::vector<InputState> frames;

  bool empty() const { return frames.empty(); }
  // Zero input once the recording has ended.
  InputState at(int frameIndex) const;
};

// Throws std::runtime_error on write failure.
void saveInputScript(const std::string& path, const std::string& sceneName, const std::vector<InputState>& frames);
// Throws std::runtime_error on read / parse failure.
InputScript loadInputScript(const std::string& path);

// XInput gamepad snapshot (dynamically loaded, no link dependency on xinput.lib).
struct GamepadState {
  bool connected = false;
  float moveX = 0.0f;  // left stick X  (-1 left .. +1 right)
  float moveZ = 0.0f;  // left stick Y converted to game input (+1 = back / S, -1 = forward / W)
  float lookX = 0.0f;  // right stick X (-1 left .. +1 right)
  float lookY = 0.0f;  // right stick Y (-1 down .. +1 up)
  bool jump = false;   // A
  bool start = false;  // Start
  bool back = false;   // Back / Select
};

// Polls the first connected controller (XInput slot 0..3). Returns connected=false when none is present.
GamepadState pollGamepad();

// Merges non-zero gamepad axes/buttons into an InputState (sticks override keyboard axes when outside deadzone).
void mergeGamepad(InputState& in, const GamepadState& pad);
