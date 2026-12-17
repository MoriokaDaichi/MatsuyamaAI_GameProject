#pragma once
#include "game.h"
#include "json.h"

#include <cstdint>
#include <string>

// Scripted auto-player. Uses only the same InputState as a human player,
// so a bot playtest exercises exactly the same game code as manual play.
class Bot {
public:
  void init(const std::string& name, int seed);
  InputState decide(const Game& game);
  const std::string& name() const { return mode_; }

private:
  std::string mode_ = "greedy";
  uint32_t rng_ = 12345u;
  int stepCounter_ = 0;
  float dirX_ = 0.0f;
  float dirZ_ = 0.0f;
};

// Metrics + pass/fail checks collected during an automated playtest.
struct Playtest {
  std::string botName;
  float arenaHalf = 0.0f;
  float playerRadius = 0.0f;
  int totalOrbs = 0;

  int frames = 0;
  float distance = 0.0f;
  Vec3 prev{};
  bool hasPrev = false;
  float maxAbsX = 0.0f;
  float maxAbsZ = 0.0f;
  float minY = 1e9f;
  float maxY = -1e9f;
  float slowStreak = 0.0f;
  float maxSlowStreak = 0.0f;
  bool nan = false;
  int clearedFrame = -1;
  float clearedTime = -1.0f;
  uint64_t stateHash = 1469598103934665603ull;

  void begin(const Game& game, const std::string& bot);
  void afterStep(const Game& game, float dt);
  bool passed(const Game& game) const;
  Json toJson(const Game& game, const std::string& scenePath, const std::string& mode) const;
  std::string summary(const Game& game) const;
};

// Runs a complete headless playtest in-process (no window, no GPU) and returns the end state,
// metrics and report JSON. Throws std::runtime_error if the bot name is unknown.
struct HeadlessResult {
  Playtest pt;
  Game game;
  Json report;
};

HeadlessResult runHeadlessPlaytest(const SceneDef& sceneDef, const std::string& botName, int maxFrames,
                                   const std::string& scenePath, const std::string& mode = "sim");
