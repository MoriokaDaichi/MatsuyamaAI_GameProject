#include "bot.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

// ---------------------------------------------------------------- Bot

void Bot::init(const std::string& name, int seed) {
  if (name != "greedy" && name != "idle" && name != "wander") {
    throw std::runtime_error("unknown bot '" + name + "' (expected greedy, idle or wander)");
  }
  mode_ = name;
  rng_ = 0x9E3779B9u ^ ((uint32_t)seed * 2654435761u);
  stepCounter_ = 0;
  dirX_ = 0.0f;
  dirZ_ = 0.0f;
}

InputState Bot::decide(const Game& game) {
  InputState in;
  if (mode_ == "idle") return in;

  if (mode_ == "greedy") {
    const int idx = game.nearestOrbIndex();
    if (idx < 0) return in;
    const Vec3 p = game.playerPos();
    const Entity& e = game.entities[idx];
    const float dx = e.pos.x - p.x;
    const float dz = e.pos.z - p.z;
    const float d = std::sqrt(dx * dx + dz * dz);
    if (d < 1e-4f) return in;
    in.x = dx / d;
    in.z = dz / d;
    return in;
  }

  // "wander": deterministic pseudo-random steering, used as a smoke/fuzz player.
  if ((stepCounter_++ % 36) == 0) {
    static const float dirs[8][2] = {
        {1.0f, 0.0f}, {0.70710678f, 0.70710678f}, {0.0f, 1.0f}, {-0.70710678f, 0.70710678f},
        {-1.0f, 0.0f}, {-0.70710678f, -0.70710678f}, {0.0f, -1.0f}, {0.70710678f, -0.70710678f}};
    rng_ = rng_ * 1664525u + 1013904223u;
    const unsigned k = (rng_ >> 16) % 9u;
    if (k == 0) {
      dirX_ = 0.0f;
      dirZ_ = 0.0f;
    } else {
      dirX_ = dirs[k - 1][0];
      dirZ_ = dirs[k - 1][1];
    }
  }
  in.x = dirX_;
  in.z = dirZ_;
  return in;
}

// ----------------------------------------------------------- Playtest

namespace {

void hashBytes(uint64_t& h, const void* data, size_t n) {
  const uint8_t* p = (const uint8_t*)data;
  for (size_t i = 0; i < n; ++i) {
    h ^= (uint64_t)p[i];
    h *= 1099511628211ull;
  }
}

void hashFloat(uint64_t& h, float f) {
  hashBytes(h, &f, sizeof(f));
}

Json jVec3(const Vec3& v) {
  Json a = Json::makeArray();
  a.push(Json::makeNumber(v.x));
  a.push(Json::makeNumber(v.y));
  a.push(Json::makeNumber(v.z));
  return a;
}

Json makeCheck(const std::string& name, bool pass, const std::string& detail) {
  Json c = Json::makeObject();
  c.set("name", Json::makeString(name));
  c.set("passed", Json::makeBool(pass));
  c.set("detail", Json::makeString(detail));
  return c;
}

std::string fmt(const char* f, double a, double b = 0.0, double c = 0.0) {
  char buf[160];
  std::snprintf(buf, sizeof(buf), f, a, b, c);
  return std::string(buf);
}

constexpr float kStuckLimitSeconds = 2.5f;
constexpr float kBoundsEps = 0.02f;
constexpr float kGroundEps = 0.02f;

}  // namespace

void Playtest::begin(const Game& game, const std::string& bot) {
  *this = Playtest{};
  botName = bot;
  arenaHalf = game.scene.arenaHalf;
  playerRadius = game.scene.player.radius;
  totalOrbs = game.totalOrbs;
  prev = game.playerPos();
  hasPrev = true;
  minY = prev.y;
  maxY = prev.y;
  maxAbsX = std::fabs(prev.x);
  maxAbsZ = std::fabs(prev.z);
}

void Playtest::afterStep(const Game& game, float dt) {
  const Vec3 p = game.playerPos();
  frames = game.frame;

  const float dx = p.x - prev.x;
  const float dz = p.z - prev.z;
  if (hasPrev) distance += std::sqrt(dx * dx + dz * dz);
  prev = p;
  hasPrev = true;

  maxAbsX = std::max(maxAbsX, std::fabs(p.x));
  maxAbsZ = std::max(maxAbsZ, std::fabs(p.z));
  minY = std::min(minY, p.y);
  maxY = std::max(maxY, p.y);

  const Vec3 v = game.playerVel;
  if (!(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::isfinite(v.x) &&
        std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(game.playerYaw))) {
    nan = true;
  }

  const float nearest = game.nearestOrbDist();
  if (!game.cleared) {
    const float hSpeed = std::sqrt(v.x * v.x + v.z * v.z);
    if (nearest > 1.05f && hSpeed < 0.3f) {
      slowStreak += dt;
    } else {
      slowStreak = 0.0f;
    }
    maxSlowStreak = std::max(maxSlowStreak, slowStreak);
  } else {
    slowStreak = 0.0f;
    if (clearedFrame < 0) {
      clearedFrame = game.frame;
      clearedTime = game.time;
    }
  }

  // Rolling hash of the simulation trajectory (used to verify determinism).
  hashFloat(stateHash, p.x);
  hashFloat(stateHash, p.y);
  hashFloat(stateHash, p.z);
  hashFloat(stateHash, v.x);
  hashFloat(stateHash, v.y);
  hashFloat(stateHash, v.z);
  hashFloat(stateHash, game.playerYaw);
  hashBytes(stateHash, &game.collected, sizeof(game.collected));
  hashBytes(stateHash, &game.frame, sizeof(game.frame));
}

bool Playtest::passed(const Game& game) const {
  const bool allCollected = game.totalOrbs > 0 && game.collected == game.totalOrbs;
  const bool okClear = game.cleared && allCollected;
  const bool okBounds = maxAbsX <= (arenaHalf - playerRadius + kBoundsEps) &&
                        maxAbsZ <= (arenaHalf - playerRadius + kBoundsEps);
  const bool okGround = minY >= playerRadius - kGroundEps;
  const bool okFinite = !nan;
  const bool okStuck = maxSlowStreak <= kStuckLimitSeconds;
  return okClear && okBounds && okGround && okFinite && okStuck;
}

Json Playtest::toJson(const Game& game, const std::string& scenePath, const std::string& mode) const {
  const bool allCollected = game.totalOrbs > 0 && game.collected == game.totalOrbs;
  const bool okClear = game.cleared && allCollected;
  const bool okBounds = maxAbsX <= (arenaHalf - playerRadius + kBoundsEps) &&
                        maxAbsZ <= (arenaHalf - playerRadius + kBoundsEps);
  const bool okGround = minY >= playerRadius - kGroundEps;
  const bool okFinite = !nan;
  const bool okStuck = maxSlowStreak <= kStuckLimitSeconds;
  const bool allPass = okClear && okBounds && okGround && okFinite && okStuck;

  Json r = Json::makeObject();
  r.set("scene", Json::makeString(scenePath));
  r.set("sceneName", Json::makeString(game.scene.name));
  r.set("mode", Json::makeString(mode));
  r.set("bot", Json::makeString(botName));
  r.set("seed", Json::makeNumber(game.scene.seed));
  r.set("result", Json::makeString(allPass ? "passed" : "failed"));
  r.set("passed", Json::makeBool(allPass));
  r.set("frames", Json::makeNumber(frames));
  r.set("simSeconds", Json::makeNumber(frames * (double)kFixedDt));
  r.set("cleared", Json::makeBool(game.cleared));
  r.set("clearedFrame", Json::makeNumber(clearedFrame));
  r.set("clearedTime", Json::makeNumber(clearedTime));

  Json col = Json::makeObject();
  col.set("collected", Json::makeNumber(game.collected));
  col.set("total", Json::makeNumber(game.totalOrbs));
  r.set("collectibles", col);

  Json ev = Json::makeArray();
  for (const CollectEvent& e : game.events) {
    Json eo = Json::makeObject();
    eo.set("orb", Json::makeString(e.orbId));
    eo.set("frame", Json::makeNumber(e.frame));
    eo.set("time", Json::makeNumber(e.time));
    ev.push(eo);
  }
  r.set("events", ev);

  // Sprint 2: trigger volume enter/exit events and rigid body contact begin/end events.
  Json tev = Json::makeArray();
  for (const TriggerEvent& e : game.triggerEvents) {
    Json eo = Json::makeObject();
    eo.set("entity", Json::makeString(e.entityId));
    eo.set("phase", Json::makeString(e.phase));
    eo.set("frame", Json::makeNumber(e.frame));
    eo.set("time", Json::makeNumber(e.time));
    tev.push(eo);
  }
  r.set("triggerEvents", tev);
  Json cev = Json::makeArray();
  for (const ContactEvent& e : game.contactEvents) {
    Json eo = Json::makeObject();
    eo.set("entityA", Json::makeString(e.entityAId));
    eo.set("entityB", Json::makeString(e.entityBId));
    eo.set("phase", Json::makeString(e.phase));
    eo.set("frame", Json::makeNumber(e.frame));
    eo.set("time", Json::makeNumber(e.time));
    cev.push(eo);
  }
  r.set("contactEvents", cev);

  // Sprint 3: deterministic audio cues emitted by the simulation (name / position / volume).
  Json sev = Json::makeArray();
  for (const SoundEvent& e : game.soundEvents) {
    Json eo = Json::makeObject();
    eo.set("name", Json::makeString(e.name));
    eo.set("pos", jVec3(e.pos));
    eo.set("volume", Json::makeNumber(e.volume));
    sev.push(eo);
  }
  r.set("soundEvents", sev);
  r.set("distanceTraveled", Json::makeNumber(distance));

  char hashBuf[32];
  std::snprintf(hashBuf, sizeof(hashBuf), "%016llx", (unsigned long long)stateHash);

  Json m = Json::makeObject();
  m.set("maxAbsX", Json::makeNumber(maxAbsX));
  m.set("maxAbsZ", Json::makeNumber(maxAbsZ));
  m.set("minPlayerY", Json::makeNumber(minY));
  m.set("maxPlayerY", Json::makeNumber(maxY));
  m.set("longestSlowStreakSeconds", Json::makeNumber(maxSlowStreak));
  m.set("finalPlayerPos", jVec3(game.playerPos()));
  m.set("stateHash", Json::makeString(hashBuf));
  r.set("metrics", m);

  Json th = Json::makeObject();
  th.set("stuckAfterSeconds", Json::makeNumber(kStuckLimitSeconds));
  th.set("boundsEpsilon", Json::makeNumber(kBoundsEps));
  th.set("groundEpsilon", Json::makeNumber(kGroundEps));
  r.set("thresholds", th);

  Json checks = Json::makeArray();
  checks.push(makeCheck("all_collectibles_collected", okClear,
                        std::to_string(game.collected) + "/" + std::to_string(game.totalOrbs) +
                            " collected, cleared=" + (game.cleared ? "true" : "false")));
  checks.push(makeCheck(
      "player_in_bounds", okBounds,
      "max|x|=" + fmt("%.3f", maxAbsX) + " max|z|=" + fmt("%.3f", maxAbsZ) + " limit=" +
          fmt("%.3f", arenaHalf - playerRadius + kBoundsEps)));
  checks.push(makeCheck("player_above_ground", okGround,
                        "minY=" + fmt("%.3f", minY) + " required>=" + fmt("%.3f", playerRadius - kGroundEps)));
  checks.push(makeCheck("no_nan_or_inf", okFinite, okFinite ? "all values finite" : "non-finite value detected"));
  checks.push(makeCheck("not_stuck", okStuck,
                        "longest slow streak " + fmt("%.2f", maxSlowStreak) + "s (limit " +
                            fmt("%.2f", kStuckLimitSeconds) + "s)"));
  r.set("checks", checks);
  return r;
}

std::string Playtest::summary(const Game& game) const {
  const bool ok = passed(game);
  char buf[256];
  std::snprintf(buf, sizeof(buf),
                "[playtest] bot=%s scene=\"%s\" result=%s orbs=%d/%d frames=%d (%.2fs) distance=%.1f hash=%016llx",
                botName.c_str(), game.scene.name.c_str(), ok ? "PASS" : "FAIL", game.collected, game.totalOrbs,
                frames, frames * (double)kFixedDt, distance, (unsigned long long)stateHash);
  return std::string(buf);
}

HeadlessResult runHeadlessPlaytest(const SceneDef& sceneDef, const std::string& botName, int maxFrames,
                                   const std::string& scenePath, const std::string& mode) {
  if (maxFrames < 1) maxFrames = 1;
  HeadlessResult res;
  res.game.load(sceneDef);
  Bot bot;
  bot.init(botName, res.game.scene.seed);
  res.pt.begin(res.game, botName);
  while (true) {
    InputState in = bot.decide(res.game);
    if (res.game.cleared) in = InputState{};
    res.game.step(in, kFixedDt);
    res.pt.afterStep(res.game, kFixedDt);
    if ((res.game.cleared && res.game.framesSinceClear >= 45) || res.game.frame >= maxFrames) break;
  }
  res.report = res.pt.toJson(res.game, scenePath, mode);
  return res;
}
