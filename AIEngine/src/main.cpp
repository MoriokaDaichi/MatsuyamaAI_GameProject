#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <thread>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "audio.h"
#include "bot.h"
#include "crashlog.h"
#include "game.h"
#include "gif.h"
#include "image_diff.h"
#include "input.h"
#include "json.h"
#include "localization.h"
#include "mcp_server.h"
#include "platform_win32.h"
#include "png.h"
#include "renderer.h"
#include "savegame.h"
#include "scene.h"
#include "settings.h"
#include "steam_bridge.h"
#include "validate.h"

namespace fs = std::filesystem;

struct Options {
  std::string cmd = "play";
  bool help = false;
  std::string scene = "scenes/collector.json";
  std::string bot = "greedy";
  int frames = -1;
  std::string shots;
  int shotEvery = 60;
  std::string report;
  std::string log;
  int logEvery = 30;
  std::string input;        // replay a recorded input script instead of a bot policy
  std::string recordInput;  // save every applied InputState frame to a JSON input script
  std::string lang;         // override settings.json language ("ja" / "en")
  std::string loadSave;     // load a saves/*.json save file before running
  std::string saveState;    // write the final Game state as a save file after the run
  // validate / image-diff / developer options
  bool strict = false;           // validate: treat warnings as failure
  std::vector<std::string> positional;  // image-diff: <a.png> <b.png>
  std::string diffOut;           // image-diff: write amplified diff PNG
  double threshold = 2.5;        // image-diff: max allowed meanAbsDiff (0..255)
  bool crashTest = false;        // developer: trigger a deliberate crash (verifies crash handler)
  // debug overlay / GIF recording (play & watch)
  bool overlay = false;          // start with the F3 debug overlay visible
  std::string gif;               // record an animated GIF to this file
  int gifFps = 20;               // GIF capture rate (1..60)
  // GPU options (play, watch, bench)
  bool gpuDebug = false;         // enable the D3D12 debug layer and fail on ERROR/CORRUPTION messages
  bool warp = false;             // use the WARP software adapter
  bool noCull = false;           // Sprint 24: disable camera/shadow frustum culling (ON/OFF image checks)
  bool cpuSkin = false;          // Sprint 36: force CPU skeletal skinning (comparison path; default = GPU compute)
  // bench options (Sprint 21b)
  int warmup = 120;              // warmup frames excluded from bench stats
  int width = 0;                 // output/render width (0 = default 1280; play/watch: client size, bench: render size)
  int height = 0;                // output/render height (0 = default 720)
  // Sprint 27: resolution / quality / fullscreen (play, watch, bench)
  int internalRes = 0;           // 3D internal resolution percent 50..100 (0 = settings.json / preset default)
  std::string quality;           // low | medium | high | ultra (empty = settings.json; bench defaults to high)
  bool fullscreen = false;       // start in borderless fullscreen (play/watch)
  int windowStress = 0;          // watch developer test: scripted window resizes/minimize/fullscreen cycles
};

static const char* usageText() {
  return
      "AIEngine - AI-first native Windows 3D engine (Phase 0 demo)\n"
      "\n"
      "USAGE\n"
      "  AIEngine.exe [play] [--scene <file>] [--lang <ja|en>]\n"
      "      Opens a window for manual play.\n"
      "      WASD / Arrow keys: move   Space: jump   Q / E: turn camera (thirdPerson / firstPerson)\n"
      "      P: pause   R: reset   F5: save   F9: load   F3: debug overlay   F11: fullscreen   Esc: quit\n"
      "      HUD buttons (type \"button\": start/resume/restart/quit/save/load) are clickable with the mouse.\n"
      "      --overlay                    start with the debug overlay visible\n"
      "      --width <w> --height <h>     window client size (default: 1280x720; up to 4K)\n"
      "      --fullscreen                 start in borderless fullscreen (F11 toggles at runtime)\n"
      "      --quality <low|medium|high|ultra>  quality preset override (default: settings.json or high)\n"
      "      --internal-res <50..100>     3D internal resolution percent (HUD always at output resolution)\n"
      "      --gif <file> [--gif-fps <n>] record the session as an animated GIF (320x180, default 20 fps)\n"
      "      --gpu-debug                  enable the D3D12 debug layer (needs Windows Graphics Tools)\n"
      "      --warp                       use the WARP software GPU\n"
      "      --no-cull                    disable frustum culling (camera + shadow) for image comparisons\n"
      "      --cpu-skin                   use the CPU skeletal skinning path instead of GPU compute (comparison)\n"
      "      Gamepad: left stick move, right stick camera, A jump, Start reset\n"
      "      Key bindings and volumes are read from settings.json (cwd / exe folder), editable in Studio.\n"
      "\n"
      "  AIEngine.exe watch [options]\n"
      "      Opens a window and lets an AI bot play visibly. Exits when the run is over.\n"
      "      --bot <greedy|idle|wander>   bot policy (default: greedy)\n"
      "      --frames <n>                 frame limit (default: 3600 = 60s)\n"
      "      --shots <dir>                save PNG screenshots into <dir>\n"
      "      --shot-every <n>             periodic screenshot interval in frames (default: 60, 0 = off)\n"
      "      --report <file>              write JSON playtest report\n"
      "      --log <file>                 write JSONL state log\n"
      "      --log-every <n>              log interval in frames (default: 30)\n"
      "      --input <file>               replay a recorded input script instead of a bot policy\n"
      "      --record-input <file>        save every applied input frame as a JSON input script\n"
      "      --lang <ja|en>               UI / HUD language (default: settings.json or ja)\n"
      "      --load-save <file>           resume from a save file (saves/slot1.json) before running\n"
      "      --save-state <file>          write the final game state as a save file after the run\n"
      "      --overlay                    start with the debug overlay visible (F3 toggles)\n"
      "      --width <w> --height <h>     window client size (default: 1280x720)\n"
      "      --fullscreen                 start in borderless fullscreen (F11 toggles at runtime)\n"
      "      --quality <low|medium|high|ultra>  quality preset override (watch default: high, independent of settings.json)\n"
      "      --internal-res <50..100>     3D internal resolution percent (HUD always at output resolution)\n"
      "      --window-stress <n>          developer test: scripted n window resizes + minimize/fullscreen cycles\n"
      "      --gif <file> [--gif-fps <n>] record an animated GIF (320x180, default 20 fps)\n"
      "      --gpu-debug                  enable the D3D12 debug layer and exit 1 on GPU ERROR/CORRUPTION messages\n"
      "      --warp                       use the WARP software GPU\n"
      "      --no-cull                    disable frustum culling (camera + shadow) for image comparisons\n"
      "      --cpu-skin                   use the CPU skeletal skinning path instead of GPU compute (comparison)\n"
      "\n"
      "  AIEngine.exe sim [options]\n"
      "      Headless deterministic playtest (no window, no GPU). Same options as watch,\n"
      "      except --shots. Exit code 0 = passed, 1 = failed.\n"
      "\n"
      "  AIEngine.exe validate [--scene <file>] [--strict] [--report <file>]\n"
      "      Validates a scene JSON: entity rules, HUD tokens / localization keys, audio WAV clips,\n"
      "      texture/model asset references, reachability warnings. Exit 0 = valid, 1 = errors\n"
      "      (--strict also fails on warnings).\n"
      "\n"
      "  AIEngine.exe image-diff <a.png> <b.png> [--threshold <mean>] [--report <file>] [--diff <out.png>]\n"
      "      Compares two screenshots pixel by pixel (meanAbsDiff, rmse, changed ratio, changed bbox).\n"
      "      Exit 0 when meanAbsDiff <= threshold (default 2.5 on a 0..255 scale), 1 otherwise.\n"
      "\n"
      "  AIEngine.exe mcp\n"
      "      Runs a Model Context Protocol server over stdin/stdout (JSON-RPC 2.0, newline-delimited).\n"
      "      Tools: validate_scene, run_playtest, capture_screenshot, image_diff, read_scene.\n"
      "\n"
      "  AIEngine.exe bench [options]\n"
      "      Fixed-frame performance benchmark (vsync off, ALLOW_TEARING when supported, no frame pacing).\n"
      "      --scene <file>   scene JSON (default: scenes/collector.json)\n"
      "      --bot <name>     greedy | idle | wander (default: greedy; use idle for static-camera bench scenes)\n"
      "      --frames <n>     measured frames (default: 600)\n"
      "      --warmup <n>     warmup frames excluded from stats (default: 120)\n"
      "      --width <w> --height <h>  render resolution (default: 1280x720; window stays 1280x720)\n"
      "      --quality <low|medium|high|ultra>  quality preset (default: high; independent of settings.json)\n"
      "      --internal-res <50..100>  3D internal resolution percent (default: preset value, 100 for high)\n"
      "      --report <file>  write JSON bench report\n"
      "      --gpu-debug / --warp / --no-cull / --cpu-skin  same as play/watch\n"
      "      Exit code: 0 = measured normally, 1 = GPU debug error or exception (clear result does not affect it).\n"
      "\n"
      "  AIEngine.exe --help\n"
      "\n"
      "COMMON OPTIONS\n"
      "  --scene <file>   scene JSON (default: scenes/collector.json next to the exe)\n"
      "\n"
      "EXAMPLES\n"
      "  AIEngine.exe\n"
      "  AIEngine.exe watch --bot greedy --shots shots --shot-every 60 --report reports/watch_report.json\n"
      "  AIEngine.exe sim --bot greedy --report reports/sim_greedy.json --log reports/sim_greedy.jsonl\n"
      "  AIEngine.exe sim --bot idle --frames 300 --report reports/sim_idle.json\n"
      "  AIEngine.exe validate --scene scenes/collector.json --report reports/validate.json\n"
      "  AIEngine.exe image-diff shots/a/final.png shots/b/final.png --diff reports/diff.png\n";
}

static bool parseIntArg(const std::string& s, int& out) {
  try {
    size_t pos = 0;
    const int v = std::stoi(s, &pos);
    if (pos != s.size()) return false;
    out = v;
    return true;
  } catch (...) {
    return false;
  }
}

static Options parseArgs(int argc, char** argv, std::string& err, bool& hasErr) {
  Options o;
  hasErr = false;
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) args.push_back(argv[i]);
  size_t i = 0;
  if (!args.empty() && !args[0].empty() && args[0][0] != '-') {
    o.cmd = args[0];
    i = 1;
  }
  if (o.cmd == "help" || o.cmd == "--help" || o.cmd == "-h") {
    o.help = true;
    return o;
  }
  if (o.cmd == "autoplay") o.cmd = "watch";
  if (o.cmd != "play" && o.cmd != "watch" && o.cmd != "sim" && o.cmd != "validate" && o.cmd != "image-diff" &&
      o.cmd != "mcp" && o.cmd != "bench") {
    err = "unknown command '" + o.cmd + "' (expected play, watch, sim, validate, image-diff, mcp or bench)";
    hasErr = true;
    return o;
  }
  for (; i < args.size(); ++i) {
    const std::string& a = args[i];
    try {
      auto need = [&](const char* name) -> std::string {
        if (i + 1 >= args.size()) throw std::runtime_error(std::string("missing value for ") + name);
        return args[++i];
      };
      if (a == "--help" || a == "-h") {
        o.help = true;
        return o;
      } else if (a == "--scene") {
        o.scene = need("--scene");
      } else if (a == "--bot") {
        o.bot = need("--bot");
      } else if (a == "--frames") {
        if (!parseIntArg(need("--frames"), o.frames) || o.frames < 1)
          throw std::runtime_error("--frames must be a positive integer");
      } else if (a == "--shots") {
        o.shots = need("--shots");
      } else if (a == "--shot-every") {
        if (!parseIntArg(need("--shot-every"), o.shotEvery) || o.shotEvery < 0)
          throw std::runtime_error("--shot-every must be >= 0");
      } else if (a == "--report") {
        o.report = need("--report");
      } else if (a == "--log") {
        o.log = need("--log");
      } else if (a == "--log-every") {
        if (!parseIntArg(need("--log-every"), o.logEvery) || o.logEvery < 1)
          throw std::runtime_error("--log-every must be a positive integer");
      } else if (a == "--input") {
        o.input = need("--input");
      } else if (a == "--record-input") {
        o.recordInput = need("--record-input");
      } else if (a == "--lang") {
        o.lang = need("--lang");
      } else if (a == "--load-save") {
        o.loadSave = need("--load-save");
      } else if (a == "--save-state") {
        o.saveState = need("--save-state");
      } else if (a == "--strict") {
        o.strict = true;
      } else if (a == "--diff") {
        o.diffOut = need("--diff");
      } else if (a == "--threshold") {
        const std::string v = need("--threshold");
        try {
          size_t pos = 0;
          o.threshold = std::stod(v, &pos);
          if (pos != v.size() || o.threshold < 0.0) throw std::runtime_error("bad threshold");
        } catch (...) {
          throw std::runtime_error("--threshold must be a non-negative number");
        }
      } else if (a == "--crash-test") {
        o.crashTest = true;
      } else if (a == "--overlay") {
        o.overlay = true;
      } else if (a == "--gif") {
        o.gif = need("--gif");
      } else if (a == "--gif-fps") {
        if (!parseIntArg(need("--gif-fps"), o.gifFps) || o.gifFps < 1 || o.gifFps > 60)
          throw std::runtime_error("--gif-fps must be an integer in 1..60");
      } else if (a == "--gpu-debug") {
        o.gpuDebug = true;
      } else if (a == "--warp") {
        o.warp = true;
      } else if (a == "--no-cull") {
        o.noCull = true;
      } else if (a == "--cpu-skin") {
        o.cpuSkin = true;
      } else if (a == "--warmup") {
        if (o.cmd != "bench") throw std::runtime_error("--warmup is only valid for bench");
        if (!parseIntArg(need("--warmup"), o.warmup) || o.warmup < 0)
          throw std::runtime_error("--warmup must be a non-negative integer");
      } else if (a == "--width") {
        if (o.cmd != "bench" && o.cmd != "play" && o.cmd != "watch")
          throw std::runtime_error("--width is only valid for play, watch or bench");
        if (!parseIntArg(need("--width"), o.width) || o.width < 16 || o.width > 7680)
          throw std::runtime_error("--width must be an integer in 16..7680");
      } else if (a == "--height") {
        if (o.cmd != "bench" && o.cmd != "play" && o.cmd != "watch")
          throw std::runtime_error("--height is only valid for play, watch or bench");
        if (!parseIntArg(need("--height"), o.height) || o.height < 16 || o.height > 4320)
          throw std::runtime_error("--height must be an integer in 16..4320");
      } else if (a == "--internal-res") {
        if (o.cmd != "bench" && o.cmd != "play" && o.cmd != "watch")
          throw std::runtime_error("--internal-res is only valid for play, watch or bench");
        if (!parseIntArg(need("--internal-res"), o.internalRes) || o.internalRes < 50 || o.internalRes > 100)
          throw std::runtime_error("--internal-res must be an integer in 50..100");
      } else if (a == "--quality") {
        if (o.cmd != "bench" && o.cmd != "play" && o.cmd != "watch")
          throw std::runtime_error("--quality is only valid for play, watch or bench");
        o.quality = need("--quality");
        if (!isValidQuality(o.quality))
          throw std::runtime_error("--quality must be low, medium, high or ultra");
      } else if (a == "--fullscreen") {
        if (o.cmd != "play" && o.cmd != "watch") throw std::runtime_error("--fullscreen is only valid for play or watch");
        o.fullscreen = true;
      } else if (a == "--window-stress") {
        if (o.cmd != "watch") throw std::runtime_error("--window-stress is only valid for watch");
        if (!parseIntArg(need("--window-stress"), o.windowStress) || o.windowStress < 1 || o.windowStress > 1000)
          throw std::runtime_error("--window-stress must be an integer in 1..1000");
      } else if (!a.empty() && a[0] != '-' && o.cmd == "image-diff" && o.positional.size() < 2) {
        o.positional.push_back(a);
      } else {
        throw std::runtime_error("unknown option '" + a + "'");
      }
    } catch (const std::runtime_error& e) {
      err = e.what();
      hasErr = true;
      return o;
    }
  }
  if (o.cmd == "sim" && !o.shots.empty()) {
    err = "--shots requires rendering; run 'watch' mode for screenshots";
    hasErr = true;
  }
  if ((o.gpuDebug || o.warp) && o.cmd != "play" && o.cmd != "watch" && o.cmd != "bench") {
    err = "--gpu-debug and --warp require a GPU command (play, watch or bench)";
    hasErr = true;
  }
  if (o.noCull && o.cmd != "play" && o.cmd != "watch" && o.cmd != "bench") {
    err = "--no-cull requires a GPU command (play, watch or bench)";
    hasErr = true;
  }
  if (o.cpuSkin && o.cmd != "play" && o.cmd != "watch" && o.cmd != "bench") {
    err = "--cpu-skin requires a GPU command (play, watch or bench)";
    hasErr = true;
  }
  if (o.cmd == "bench" || o.cmd == "play" || o.cmd == "watch") {
    if ((o.width == 0) != (o.height == 0)) {
      err = "--width and --height must be specified together";
      hasErr = true;
    } else if (o.cmd == "bench" && o.width == 0) {
      o.width = 1280;
      o.height = 720;
    }
  }
  return o;
}

// Sprint 27: effective render config after applying the active quality preset (3D internal resolution is handled
// by SceneGpuOptions; FXAA/bloom/anisotropy are per-frame RenderCfg overrides). An explicit scene anisotropy
// (Sprint 25 render.anisotropy other than the default 8) is kept so existing scene JSON keeps its effect.
static RenderCfg applyQualityProfile(const RenderCfg& src, const QualityProfile& q) {
  RenderCfg rc = src;
  rc.fxaa = q.fxaa && src.fxaa;
  if (!q.bloom) rc.bloom = 0.0f;
  if (!q.ao) rc.ao = 0.0f;  // Sprint 29: low preset has no SSAO
  if (!q.environmentMap) rc.environmentMap = false;  // Sprint 29: low preset disables HDR environment IBL
  const RenderCfg defaults;
  if (rc.anisotropy == defaults.anisotropy) rc.anisotropy = q.anisotropy;
  return rc;
}

static SceneGpuOptions sceneGpuOptionsFor(const QualityProfile& q) {
  SceneGpuOptions o;
  o.internalResolution = q.internalResolution;
  o.requestedMsaa = static_cast<UINT>(q.msaa);
  o.shadowMapSize = static_cast<UINT>(q.shadowMapSize);
  o.shadowCascades = static_cast<UINT>(q.shadowCascades);
  o.bloomLevels = q.bloomLevels;
  return o;
}

static std::string qualitySummary(const QualityProfile& q, int effectiveAnisotropy) {
  char buf[224];
  std::snprintf(buf, sizeof(buf),
                "internalRes=%d%% msaa=%d shadow=%dx%d cascades=%d bloomLevels=%d anisotropy=%d fxaa=%s bloom=%s ao=%s env=%s",
                q.internalResolution, q.msaa, q.shadowMapSize, q.shadowMapSize, q.shadowCascades, q.bloomLevels, effectiveAnisotropy,
                q.fxaa ? "scene" : "off", q.bloom ? "scene" : "off", q.ao ? "scene" : "off", q.environmentMap ? "scene" : "off");
  return std::string(buf);
}

static std::string resolveAsset(const std::string& rel) {
  std::error_code ec;
  fs::path p = fs::path(exeDirWide()) / fs::path(rel);
  if (fs::exists(p, ec)) return p.string();
  p = fs::current_path(ec) / fs::path(rel);
  if (fs::exists(p, ec)) return p.string();
  return rel;
}

static std::wstring utf8ToWide(const std::string& s);

// Project root used to resolve flow.nextScene fallbacks: parent of a "scenes" directory, otherwise the cwd.
// Keep this in sync with validate.cpp / runValidate / mcp_server rootDirForScene.
static std::string sceneProjectRoot(const std::string& scenePath) {
  std::error_code ec;
  const fs::path sp(scenePath);
  if (sp.has_parent_path() && sp.parent_path().filename() == "scenes" && sp.parent_path().has_parent_path())
    return sp.parent_path().parent_path().string();
  return fs::current_path(ec).string();
}

// Resolves flow.nextScene: absolute paths as-is; relative paths try the current scene's directory first,
// then the project root. Returns an existing file path, or an empty string when nothing was found.
// nextScene comes from the scene JSON (UTF-8), while currentScenePath / projectRoot and the returned path use the
// native narrow encoding expected by loadScene. May throw when a path has no native narrow representation.
static std::string resolveNextScenePath(const std::string& currentScenePath, const std::string& nextScene,
                                        const std::string& projectRoot) {
  if (nextScene.empty()) return std::string();
  std::error_code ec;
  auto isFile = [&ec](const fs::path& p) { return fs::is_regular_file(p, ec); };
  const fs::path np(utf8ToWide(nextScene));
  if (np.is_absolute()) return isFile(np) ? np.string() : std::string();
  const fs::path cur(currentScenePath);
  if (cur.has_parent_path()) {
    const fs::path p = cur.parent_path() / np;
    if (isFile(p)) return p.string();
  }
  if (!projectRoot.empty()) {
    const fs::path p = fs::path(projectRoot) / np;
    if (isFile(p)) return p.string();
  }
  return std::string();
}

static void ensureParentDir(const std::string& path) {
  const fs::path p(path);
  if (p.has_parent_path()) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
  }
}

static std::string pad5(int v) {
  char b[16];
  std::snprintf(b, sizeof(b), "%05d", v);
  return std::string(b);
}

// High-resolution FPS limiter for play (Sprint 22). fpsLimit <= 0 = unlimited.
static void waitForFpsLimit(HANDLE timer, std::chrono::steady_clock::time_point& next, int fpsLimit) {
  if (fpsLimit <= 0) return;
  using clock = std::chrono::steady_clock;
  const auto interval = std::chrono::nanoseconds(1000000000LL / fpsLimit);
  next += interval;
  const clock::time_point now = clock::now();
  if (next > now) {
    const auto remain = next - now;
    if (timer) {
      LARGE_INTEGER due{};
      due.QuadPart = -static_cast<LONGLONG>(std::max<long long>(1, std::chrono::duration_cast<std::chrono::nanoseconds>(remain).count() / 100));
      SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
      WaitForSingleObject(timer, 100);
    } else {
      std::this_thread::sleep_for(remain);
    }
  } else {
    next = now;
  }
}

// Caps manual play and watch to real-time 60 Hz. Present(1, 0) does not always block in windowed flip mode
// (occluded / DWM composition), which previously made the simulation run several times faster than real time.
static void paceFrame(std::chrono::steady_clock::time_point& nextFrame) {
  using clock = std::chrono::steady_clock;
  nextFrame += std::chrono::microseconds(16667);
  const clock::time_point now = clock::now();
  if (nextFrame > now) std::this_thread::sleep_for(nextFrame - now);
  else nextFrame = now;
}

static void appendLog(std::ofstream& f, const Game& game, const InputState& in) {
  Json j = Json::makeObject();
  j.set("frame", Json::makeNumber(game.frame));
  j.set("time", Json::makeNumber(game.time));

  const Vec3 p = game.playerPos();
  Json pj = Json::makeArray();
  pj.push(Json::makeNumber(p.x));
  pj.push(Json::makeNumber(p.y));
  pj.push(Json::makeNumber(p.z));
  j.set("player", pj);

  Json vj = Json::makeArray();
  vj.push(Json::makeNumber(game.playerVel.x));
  vj.push(Json::makeNumber(game.playerVel.y));
  vj.push(Json::makeNumber(game.playerVel.z));
  j.set("vel", vj);

  j.set("collected", Json::makeNumber(game.collected));
  j.set("total", Json::makeNumber(game.totalOrbs));
  j.set("cleared", Json::makeBool(game.cleared));
  const int ni = game.nearestOrbIndex();
  j.set("nearestOrb", Json::makeString(ni >= 0 ? game.entities[ni].def.id : std::string()));
  j.set("nearestDist", Json::makeNumber(ni >= 0 ? game.nearestOrbDist() : -1.0));
  j.set("speed", Json::makeNumber(std::sqrt(game.playerVel.x * game.playerVel.x + game.playerVel.z * game.playerVel.z)));

  Json ij = Json::makeArray();
  ij.push(Json::makeNumber(in.x));
  ij.push(Json::makeNumber(in.z));
  j.set("input", ij);

  f << j.dump(-1) << "\n";
  f.flush();
}

static bool finishPlaytest(const Options& opt, const Game& game, const Playtest& pt,
                           const std::string& scenePath, const std::vector<std::string>& shots) {
  const bool ok = pt.passed(game);
  Json rep = pt.toJson(game, scenePath, opt.cmd);
  if (!shots.empty()) {
    Json sa = Json::makeArray();
    for (const std::string& s : shots) sa.push(Json::makeString(s));
    rep.set("screenshots", sa);
  }
  if (!opt.report.empty()) {
    ensureParentDir(opt.report);
    std::ofstream f(fs::path(opt.report), std::ios::binary);
    if (!f) throw std::runtime_error("cannot write report: " + opt.report);
    f << rep.dump(2) << "\n";
  }
  std::cout << pt.summary(game) << "\n";
  for (const Json& c : rep.at("checks").arrayValue) {
    std::cout << "  [check] " << (c.at("passed").boolean(false) ? "PASS" : "FAIL") << "  " << c.at("name").string("")
              << ": " << c.at("detail").string("") << "\n";
  }
  if (!opt.report.empty()) std::cout << "[report] " << opt.report << "\n";
  return ok;
}

// ------------------------------------------------------------------- play

static void buildDebugLines(std::vector<std::string>& lines, const Game& game, double fps, bool paused, bool title,
                            const std::string& extra) {
  lines.clear();
  char buf[224];
  const Vec3 p = game.playerPos();
  std::snprintf(buf, sizeof(buf), "DEBUG  FPS %5.1f  frame %d  t=%.2fs%s%s", fps, game.frame, game.time,
                paused ? "  [PAUSED]" : "", title ? "  [TITLE]" : "");
  lines.push_back(buf);
  std::snprintf(buf, sizeof(buf), "player pos (%.2f, %.2f, %.2f)", static_cast<double>(p.x), static_cast<double>(p.y),
                static_cast<double>(p.z));
  lines.push_back(buf);
  std::snprintf(buf, sizeof(buf), "vel (%.2f, %.2f, %.2f)  grounded %s", static_cast<double>(game.playerVel.x),
                static_cast<double>(game.playerVel.y), static_cast<double>(game.playerVel.z),
                game.playerGrounded ? "true" : "false");
  lines.push_back(buf);
  std::snprintf(buf, sizeof(buf), "orbs %d/%d  cleared %s  triggers %d  contacts %d  sounds %d", game.collected,
                game.totalOrbs, game.cleared ? "true" : "false", static_cast<int>(game.triggerEvents.size()),
                static_cast<int>(game.contactEvents.size()), static_cast<int>(game.soundEvents.size()));
  lines.push_back(buf);
  std::snprintf(buf, sizeof(buf), "camera %s  yaw %.0f  pitch %.0f  fov %.0f", game.scene.camera.mode.c_str(),
                static_cast<double>(game.cameraYaw() * 57.29578f), static_cast<double>(game.cameraPitch() * 57.29578f),
                static_cast<double>(game.camera.fovDeg));
  lines.push_back(buf);
  lines.push_back(extra);
}

static std::string gpuStatsLine(const Renderer& rend) {
  const FrameStats& st = rend.lastCompletedStats();
  char buf[160];
  const double cpuMs = rend.lastCpuRecordMs() + rend.lastGpuWaitMs() + rend.lastPresentMs();
  std::snprintf(buf, sizeof(buf), "cpu %.2fms  gpu %.2fms  draws %u  tris %u", cpuMs,
                st.gpu.valid ? static_cast<double>(st.gpu.totalMs) : 0.0, st.drawCalls, st.triangles);
  return std::string(buf);
}

static int runPlay(const Options& opt, const SceneDef& def, const std::string& scenePath) {
  Settings settings = loadSettings("settings.json");
  if (!opt.quality.empty()) {
    settings.quality = opt.quality;
    settings.internalResolution = defaultInternalResolutionFor(settings.quality);
  }
  if (opt.internalRes > 0) settings.internalResolution = opt.internalRes;
  settings.fullscreen = settings.fullscreen || opt.fullscreen;
  const QualityProfile qp = qualityProfileFor(settings.quality, settings.internalResolution);
  RenderCfg drawRc = applyQualityProfile(def.render, qp);
  const std::string lang = opt.lang.empty() ? settings.language : opt.lang;
  const int winW = opt.width > 0 ? opt.width : 1280;
  const int winH = opt.height > 0 ? opt.height : 720;
  std::string err;
  Window win;
  if (!win.create(L"AIEngine - 手動プレイ  [WASD/矢印:移動  Space:ジャンプ  P:ポーズ  R:リセット  F5:セーブ  F9:ロード  F11:フルスクリーン  Esc:終了]",
                  winW, winH, err))
    throw std::runtime_error("window: " + err);
  if (settings.fullscreen) win.setFullscreen(true);
  Renderer rend;
  GpuDeviceOptions gpuOpts;
  gpuOpts.debugLayer = opt.gpuDebug;
  gpuOpts.warp = opt.warp;
  const SceneGpuOptions sgOpts = sceneGpuOptionsFor(qp);
  rend.init(win.hwnd(), win.width(), win.height(), resolveAsset("shaders/basic.hlsl"), gpuOpts, true, sgOpts);
  rend.setVsyncEnabled(settings.vsync);
  rend.setCullingEnabled(!opt.noCull);
  rend.setGpuSkinningEnabled(!opt.cpuSkin);
  std::cout << "[gpu] " << rend.adapterName() << (opt.warp ? " (WARP)" : "")
            << "  debugLayer=" << (rend.debugLayerActive() ? "on" : "off") << "  vsync=" << (settings.vsync ? "on" : "off")
            << "  fpsLimit=" << settings.fpsLimit << "\n";
  std::cout << "[quality] preset=" << settings.quality << " " << qualitySummary(qp, drawRc.anisotropy) << " msaa=" << rend.msaaSamples()
            << "  output=" << rend.width() << "x" << rend.height() << "  internal=" << rend.internalWidth() << "x"
            << rend.internalHeight() << "\n";
  rend.pollGpuErrors();
  Game game;
  game.load(def);
  rend.preloadScene(game.scene);
  std::cout << "[assets] preload " << rend.lastPreloadMs() << " ms (mip generation " << rend.lastPreloadMipMs()
            << " ms, " << rend.mipTextureCount() << " textures)\n";
  Localization loc;
  loc.load(lang, "");
  AudioEngine audio;
  const bool audioOn = audio.init();
  if (audioOn) {
    audio.setConfig(def.audio);
    audio.setVolumes(settings.masterVolume, settings.bgmVolume, settings.sfxVolume);
    audio.startBgm();
  } else {
    std::cout << "[play] audio device unavailable - running silent\n";
  }
  size_t soundCursor = 0;
  SteamBridge steam;
  const bool steamOn = steam.init();
  std::cout << "[steam] " << steam.status() << "\n";
  GifRecorder gifRec;
  if (!opt.gif.empty()) {
    if (gifRec.begin(opt.gif, 320, 180, opt.gifFps))
      std::cout << "[gif] recording " << opt.gif << " (320x180 @ " << gifRec.fps() << " fps)\n";
    else
      std::cerr << "[gif] " << gifRec.lastError() << "\n";
  }
  std::cout << "[play] " << def.name << " - WASD/Arrows: move  Space: jump  P: pause  R: reset  F5: save  F9: load  F3: debug  Esc: quit\n";
  std::cout << "[play] window opened (" << win.width() << "x" << win.height() << ")  lang=" << lang
            << "  settings: " << settings.masterVolume << "/" << settings.bgmVolume << "/" << settings.sfxVolume << "\n";

  // Key bindings come from settings.json (editable in Studio's 設定 tab).
  const int vkFwd = keyNameToVk(settings.keyForward);
  const int vkBack = keyNameToVk(settings.keyBack);
  const int vkLeft = keyNameToVk(settings.keyLeft);
  const int vkRight = keyNameToVk(settings.keyRight);
  const int vkJump = keyNameToVk(settings.keyJump);
  const int vkCamL = keyNameToVk(settings.keyCamLeft);
  const int vkCamR = keyNameToVk(settings.keyCamRight);
  const int vkReset = keyNameToVk(settings.keyReset);
  const int vkPause = keyNameToVk(settings.keyPause);
  const int vkSave = keyNameToVk(settings.keySave);
  const int vkLoad = keyNameToVk(settings.keyLoad);

  std::vector<DrawItem> items;
  items.reserve(64);
  bool prevR = false;
  bool prevPause = false;
  bool prevSave = false;
  bool prevLoad = false;
  bool prevStartHeld = false;
  bool prevF3 = false;
  bool prevF11 = false;
  bool overlayOn = opt.overlay;
  bool paused = false;
  bool title = def.titleScreen;
  bool quitRequested = false;
  bool steamFirstOrb = false;
  bool steamCleared = false;
  // Current scene file and project root for resolving flow.nextScene while transitioning A -> B -> C.
  std::string currentScenePath = scenePath;
  std::string projectRoot = sceneProjectRoot(scenePath);
  auto lastFrameT = std::chrono::steady_clock::now();
  double fpsSmooth = 60.0;
  int playFrame = 0;
  std::vector<std::string> debugLines;
  std::vector<uint8_t> grabBuf;
  if (!opt.loadSave.empty()) {
    std::string loadErr;
    if (!readSaveFile(opt.loadSave, game, loadErr)) throw std::runtime_error("load-save failed: " + loadErr);
    title = false;
    std::cout << "[play] loaded save: " << opt.loadSave << "\n";
  }
  auto kd = [&](int vk) { return vk != 0 && win.keyDown(vk); };
  auto nextFrame = std::chrono::steady_clock::now();
  HANDLE fpsTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  double simAccum = 0.0;
  float pausedAlpha = 1.0f;
  double gifAccum = 0.0;
  bool jumpQueued = false;
  bool prevJumpHeld = false;
  double frameDt = 0.0;
  while (win.pump() && !quitRequested) {
    if (win.keyDown(VK_ESCAPE)) break;
    const GamepadState pad = pollGamepad();
    const float mouseX = static_cast<float>(win.mouseX());
    const float mouseY = static_cast<float>(win.mouseY());
    {
      const auto frameNow = std::chrono::steady_clock::now();
      frameDt = std::chrono::duration<double>(frameNow - lastFrameT).count();
      lastFrameT = frameNow;
      if (frameDt > 0.0001) fpsSmooth += (1.0 / frameDt - fpsSmooth) * 0.06;
      playFrame++;
      const bool f3 = win.keyDown(VK_F3);
      if (f3 && !prevF3) overlayOn = !overlayOn;
      prevF3 = f3;
      const bool f11 = win.keyDown(VK_F11);
      if (f11 && !prevF11) {
        win.setFullscreen(!win.fullscreen());
        std::cout << "[window] fullscreen " << (win.fullscreen() ? "on" : "off") << " (" << win.width() << "x"
                  << win.height() << ")\n";
      }
      prevF11 = f11;
    }

    // HUD buttons (type "button"): hit-test in target pixels (window client == output resolution; HUD scale = height/720).
    if (win.mouseClicked()) {
      win.clearMouseClick();
      HudFrameInput clickHud;
      clickHud.cfg = &game.scene.hud;
      clickHud.ctx = game.hudContext();
      clickHud.ctx.paused = paused;
      clickHud.ctx.title = title;
      clickHud.loc = &loc;
      // Use the position captured at WM_LBUTTONDOWN (mouseX/Y may already have moved to a later cursor position).
      const int hit = hudHitTest(clickHud, static_cast<float>(win.clickX()), static_cast<float>(win.clickY()),
                                 static_cast<float>(win.width()), static_cast<float>(win.height()));
      if (hit >= 0 && hit < static_cast<int>(game.scene.hud.widgets.size())) {
        const std::string& action = game.scene.hud.widgets[static_cast<size_t>(hit)].action;
        if (action == "start") {
          if (title) {
            title = false;
            paused = false;
            std::cout << "[play] start (click)\n";
          }
        } else if (action == "resume") {
          if (paused) {
            paused = false;
            std::cout << "[play] resumed (click)\n";
          }
        } else if (action == "pause") {
          if (!title && !paused) {
            paused = true;
            pausedAlpha = clampf(static_cast<float>(simAccum / kFixedDt), 0.0f, 1.0f);
            std::cout << "[play] paused (click)\n";
          }
        } else if (action == "restart") {
          game.reset();
          soundCursor = 0;
          paused = false;
          title = false;
          simAccum = 0.0;
          pausedAlpha = 1.0f;
          jumpQueued = false;
          std::cout << "[play] reset (click)\n";
        } else if (action == "save") {
          if (!title) {
            if (writeSaveFile("saves/slot1.json", game))
              std::cout << "[play] saved saves/slot1.json (frame " << game.frame << ")\n";
            else
              std::cout << "[play] save failed\n";
          }
        } else if (action == "load") {
          if (!title) {
            std::string loadErr;
            if (readSaveFile("saves/slot1.json", game, loadErr)) {
              soundCursor = 0;
              paused = false;
              simAccum = 0.0;
              pausedAlpha = 1.0f;
              jumpQueued = false;
              std::cout << "[play] loaded saves/slot1.json (frame " << game.frame << ")\n";
            } else {
              std::cout << "[play] load failed: " << loadErr << "\n";
            }
          }
        } else if (action == "quit") {
          quitRequested = true;
          std::cout << "[play] quit (click)\n";
        }
      }
    }
    if (quitRequested) break;

    // Title screen: any confirm input (Space / Enter / gamepad A / Start) starts the run.
    const bool startHeld = win.keyDown(VK_SPACE) || win.keyDown(VK_RETURN) || pad.jump || pad.start;
    if (title && startHeld && !prevStartHeld) {
      title = false;
      paused = false;
      prevStartHeld = true;
      std::cout << "[play] start\n";
    } else {
      prevStartHeld = startHeld;
    }

    const bool r = kd(vkReset) || pad.start;
    if (!title && (r && !prevR)) {
      game.reset();
      soundCursor = 0;
      paused = false;
      title = false;
      simAccum = 0.0;
      pausedAlpha = 1.0f;
      jumpQueued = false;
      std::cout << "[play] reset\n";
    }
    prevR = r;

    const bool p = kd(vkPause);
    if (!title && p && !prevPause) {
      paused = !paused;
      if (paused) pausedAlpha = clampf(static_cast<float>(simAccum / kFixedDt), 0.0f, 1.0f);
      std::cout << (paused ? "[play] paused\n" : "[play] resumed\n");
    }
    prevPause = p;

    const bool saveNow = kd(vkSave);
    if (!title && saveNow && !prevSave) {
      if (writeSaveFile("saves/slot1.json", game)) std::cout << "[play] saved saves/slot1.json (frame " << game.frame << ")\n";
      else std::cout << "[play] save failed\n";
    }
    prevSave = saveNow;
    const bool loadNow = kd(vkLoad);
    if (!title && loadNow && !prevLoad) {
      std::string loadErr;
      if (readSaveFile("saves/slot1.json", game, loadErr)) {
        soundCursor = 0;
        paused = false;
        simAccum = 0.0;
        pausedAlpha = 1.0f;
        jumpQueued = false;
        std::cout << "[play] loaded saves/slot1.json (frame " << game.frame << ")\n";
      } else {
        std::cout << "[play] load failed: " << loadErr << "\n";
      }
    }
    prevLoad = loadNow;

    if (!title && !paused) {
      simAccum += std::min(frameDt, 0.25);
      int steps = 0;
      const bool jumpHeld = kd(vkJump) || pad.jump;
      if (jumpHeld && !prevJumpHeld) jumpQueued = true;
      prevJumpHeld = jumpHeld;
      while (simAccum >= kFixedDt && steps < 4) {
        simAccum -= kFixedDt;
        ++steps;
        InputState in;
        in.x = (kd(vkRight) ? 1.0f : 0.0f) - (kd(vkLeft) ? 1.0f : 0.0f);
        in.z = (kd(vkBack) ? 1.0f : 0.0f) - (kd(vkFwd) ? 1.0f : 0.0f);
        in.jump = jumpHeld || jumpQueued;
        jumpQueued = false;
        in.lookX = (kd(vkCamR) ? 1.0f : 0.0f) - (kd(vkCamL) ? 1.0f : 0.0f);
        mergeGamepad(in, pad);
        game.step(in, kFixedDt);
        for (; soundCursor < game.soundEvents.size(); ++soundCursor)
          audio.playEvent(game.soundEvents[soundCursor], game.camera.eye, audioListenerRight(game.camera.eye, game.camera.target));
        if (steamOn) {
          if (!steamFirstOrb && game.collected > 0) {
            steamFirstOrb = true;
            if (steam.unlockAchievement("ACH_FIRST_ORB")) std::cout << "[steam] achievement ACH_FIRST_ORB\n";
          }
          if (!steamCleared && game.cleared) {
            steamCleared = true;
            if (steam.unlockAchievement("ACH_COLLECTOR_CLEAR")) std::cout << "[steam] achievement ACH_COLLECTOR_CLEAR\n";
          }
        }
        // Post-clear scene transition (flow.nextScene): load the next scene and keep playing in the same window.
        if (game.takeSceneTransitionRequest()) {
          const std::string oldName = game.scene.name;
          const std::string nextRef = game.scene.nextScene;
          std::string resolved;
          try {
            resolved = resolveNextScenePath(currentScenePath, nextRef, projectRoot);
            if (resolved.empty()) {
              std::cout << "[transition] next scene not found: '" << nextRef << "' (from '" << currentScenePath
                        << "'; tried the scene directory and project root '" << projectRoot
                        << "') - staying in the current scene\n";
            } else {
              // Build the next run separately first so a broken next scene never leaves the current run half-replaced.
              const SceneDef nextDef = loadScene(resolved);
              Game nextGame;
              nextGame.load(nextDef);
              std::string nextRoot = sceneProjectRoot(resolved);
              game = std::move(nextGame);
              currentScenePath = resolved;
              projectRoot = std::move(nextRoot);
              drawRc = applyQualityProfile(game.scene.render, qp);
              rend.preloadScene(game.scene);
              if (audioOn) {
                audio.setConfig(game.scene.audio);
                audio.stopBgm(game.scene.audio.bgm.fade);
                audio.startBgm();
              }
              soundCursor = 0;
              simAccum = 0.0;
              pausedAlpha = 1.0f;
              jumpQueued = false;
              title = game.scene.titleScreen;
              std::cout << "[transition] " << oldName << " -> " << game.scene.name << " (" << resolved << ")\n";
            }
          } catch (const std::exception& ex) {
            std::cout << "[transition] failed to load next scene '" << (resolved.empty() ? nextRef : resolved)
                      << "': " << ex.what() << " - staying in the current scene\n";
          }
          break;
        }
      }
      // Keep only the sub-step remainder; discard time beyond the 4-step catch-up cap (Sprint 22).
      if (simAccum >= kFixedDt) simAccum = std::fmod(simAccum, static_cast<double>(kFixedDt));
    } else {
      if (title) simAccum = 0.0;  // paused keeps simAccum/alpha so resuming continues from the same interpolation
      prevJumpHeld = kd(vkJump) || pad.jump;
    }
    if (steamOn) steam.runCallbacks();
    audio.update(static_cast<float>(frameDt > 0.0 ? frameDt : kFixedDt));
    const float alpha = title ? 1.0f
                              : (paused ? pausedAlpha : clampf(static_cast<float>(simAccum / kFixedDt), 0.0f, 1.0f));
    game.buildDrawList(items, alpha);
    const CameraState drawCam = game.interpolatedCamera(alpha);
    HudFrameInput hud;
    hud.cfg = &game.scene.hud;
    hud.ctx = game.hudContext();
    hud.ctx.paused = paused;
    hud.ctx.title = title;
    hud.loc = &loc;
    hud.hoveredWidget = hudHitTest(hud, mouseX, mouseY, static_cast<float>(win.width()), static_cast<float>(win.height()));
    hud.pressedWidget = win.mouseDown() ? hud.hoveredWidget : -1;
    SetCursor(LoadCursorW(nullptr, hud.hoveredWidget >= 0 ? IDC_HAND : IDC_ARROW));
    if (overlayOn) {
      const std::string extra = "mode play  audio voices " + std::to_string(audio.activeVoiceCount()) +
                                (steamOn ? "  steam on" : "  steam off") + (gifRec.active() ? "  gif REC" : "") + "  " +
                                gpuStatsLine(rend);
      buildDebugLines(debugLines, game, fpsSmooth, paused, title, extra);
      hud.debugLines = &debugLines;
    }
    bool grab = false;
    if (gifRec.active()) {
      gifAccum += std::max(0.0, frameDt);
      const double gifInterval = 1.0 / static_cast<double>(std::max(1, opt.gifFps));
      if (gifAccum >= gifInterval) {
        gifAccum = std::fmod(gifAccum, gifInterval);
        grab = true;
      }
    }
    const bool minimized = win.minimized();
    if (!minimized && (win.width() != rend.width() || win.height() != rend.height())) {
      rend.resize(win.width(), win.height());
      std::cout << "[resize] window " << win.width() << "x" << win.height() << " -> 3D " << rend.internalWidth() << "x"
                << rend.internalHeight() << " (" << rend.internalResolution() << "%)  resolutionResources="
                << rend.liveResolutionResources() << " creates=" << rend.resolutionCreates()
                << " releases=" << rend.resolutionReleases() << "\n";
    }
    if (!minimized) rend.render(drawCam, drawRc, items, nullptr, &hud, grab ? &grabBuf : nullptr, 320, 180);
    rend.pollGpuErrors();
    if (grab && !minimized) gifRec.addFrameBgra(grabBuf.data(), 320, 180);
    int effectiveFps = settings.fpsLimit;
    if (IsIconic(win.hwnd())) effectiveFps = (effectiveFps <= 0) ? 60 : std::min(effectiveFps, 60);
    waitForFpsLimit(fpsTimer, nextFrame, effectiveFps);
  }
  if (fpsTimer) CloseHandle(fpsTimer);
  if (gifRec.active()) {
    if (gifRec.finish())
      std::cout << "[gif] wrote " << opt.gif << " (" << gifRec.frameCount() << " frames, " << gifRec.width() << "x"
                << gifRec.height() << " @ " << gifRec.fps() << " fps" << (gifRec.capped() ? ", capped" : "") << ")\n";
    else
      std::cerr << "[gif] " << gifRec.lastError() << "\n";
  }
  steam.shutdown();
  audio.shutdown();
  rend.pollGpuErrors();
  rend.shutdown();
  win.destroy();
  const std::size_t gpuErrors = rend.gpuErrorCount();
  if (gpuErrors > 0) {
    std::cerr << "[gpu-error] GPUエラーが " << gpuErrors
              << " 件検出されたため終了します（終了コード1: GPUエラーによる終了。プレイテスト不合格ではありません）\n";
    std::cout << "[play] exit (gpu-error)\n";
    return 1;
  }
  std::cout << "[play] exit\n";
  return 0;
}

// ------------------------------------------------------------------ watch

// Sprint 27 developer verification: scripted window resize / minimize / borderless-fullscreen sequence.
struct WindowStressStep {
  enum class Op { Resize, Minimize, Restore, FullscreenOn, FullscreenOff, Wait };
  Op op = Op::Wait;
  int w = 0;
  int h = 0;
};

static std::vector<WindowStressStep> buildWindowStressSteps(int resizes) {
  static const int kClients[][2] = {{320, 180}, {640, 360}, {800, 600},  {1024, 576}, {1280, 720},
                                    {1366, 768}, {1600, 900}, {1920, 1080}, {960, 540},  {720, 405}};
  std::vector<WindowStressStep> steps;
  auto add = [&](WindowStressStep::Op op, int w = 0, int h = 0) { steps.push_back(WindowStressStep{op, w, h}); };
  auto addWaits = [&](int n) {
    for (int i = 0; i < n; ++i) add(WindowStressStep::Op::Wait);
  };
  const int sizeCount = static_cast<int>(sizeof(kClients) / sizeof(kClients[0]));
  for (int i = 0; i < resizes; ++i) {
    if (resizes >= 5 && i == resizes / 5) {
      add(WindowStressStep::Op::Minimize);
      addWaits(3);
      add(WindowStressStep::Op::Restore);
      addWaits(1);
    }
    if (resizes >= 5 && i == (resizes * 2) / 5) {
      add(WindowStressStep::Op::FullscreenOn);
      addWaits(3);
      add(WindowStressStep::Op::FullscreenOff);
      addWaits(2);
    }
    if (resizes >= 5 && i == (resizes * 3) / 5) {
      add(WindowStressStep::Op::Minimize);
      addWaits(3);
      add(WindowStressStep::Op::Restore);
      addWaits(1);
    }
    if (resizes >= 5 && i == (resizes * 4) / 5) {
      add(WindowStressStep::Op::FullscreenOn);
      addWaits(3);
      add(WindowStressStep::Op::FullscreenOff);
      addWaits(2);
    }
    const int* sz = kClients[i % sizeCount];
    add(WindowStressStep::Op::Resize, sz[0], sz[1]);
  }
  return steps;
}

static int runWatch(const Options& opt, const SceneDef& def, const std::string& scenePath) {
  Game game;
  game.load(def);
  Settings settings = loadSettings("settings.json");
  // Sprint 27: watch fixes quality/internal resolution to high/100% like bench (ignoring settings.json)
  // so AI screenshots are reproducible regardless of Studio edits; --quality/--internal-res override.
  // play keeps reading settings.json.
  const std::string watchQuality = opt.quality.empty() ? "high" : opt.quality;
  const int watchInternalRes =
      opt.internalRes > 0 ? opt.internalRes : (opt.quality.empty() ? 100 : defaultInternalResolutionFor(watchQuality));
  const QualityProfile qp = qualityProfileFor(watchQuality, watchInternalRes);
  const RenderCfg drawRc = applyQualityProfile(def.render, qp);
  const std::string lang = opt.lang.empty() ? settings.language : opt.lang;
  if (!opt.loadSave.empty()) {
    std::string loadErr;
    if (!readSaveFile(opt.loadSave, game, loadErr)) throw std::runtime_error("load-save failed: " + loadErr);
  }
  Localization loc;
  loc.load(lang, "");
  AudioEngine audio;
  if (audio.init()) {
    audio.setConfig(game.scene.audio);
    audio.setVolumes(settings.masterVolume, settings.bgmVolume, settings.sfxVolume);
    audio.startBgm();
  }
  size_t soundCursor = 0;
  SteamBridge steam;
  const bool steamOn = steam.init();
  std::cout << "[steam] " << steam.status() << "\n";
  GifRecorder gifRec;
  if (!opt.gif.empty()) {
    if (gifRec.begin(opt.gif, 320, 180, opt.gifFps))
      std::cout << "[gif] recording " << opt.gif << " (320x180 @ " << gifRec.fps() << " fps)\n";
    else
      std::cerr << "[gif] " << gifRec.lastError() << "\n";
  }
  const bool useScript = !opt.input.empty();
  InputScript script;
  if (useScript) script = loadInputScript(opt.input);
  const bool record = !opt.recordInput.empty();
  std::vector<InputState> recorded;
  Bot bot;
  bot.init(opt.bot, game.scene.seed);
  Playtest pt;
  pt.begin(game, useScript ? std::string("replay") : opt.bot);

  const int maxFrames = opt.frames > 0 ? opt.frames : 3600;
  const bool shotsEnabled = !opt.shots.empty();
  std::vector<std::string> shots;
  std::ofstream logFile;
  if (!opt.log.empty()) {
    ensureParentDir(opt.log);
    logFile.open(fs::path(opt.log), std::ios::binary);
    if (!logFile) throw std::runtime_error("cannot open log file: " + opt.log);
  }

  std::string err;
  Window win;
  const int winW = opt.width > 0 ? opt.width : 1280;
  const int winH = opt.height > 0 ? opt.height : 720;
  if (!win.create(L"AIEngine - AI 自動テストプレイ  [Esc:終了]", winW, winH, err))
    throw std::runtime_error("window: " + err);
  if (opt.fullscreen) win.setFullscreen(true);
  Renderer rend;
  GpuDeviceOptions gpuOpts;
  gpuOpts.debugLayer = opt.gpuDebug;
  gpuOpts.warp = opt.warp;
  const SceneGpuOptions sgOpts = sceneGpuOptionsFor(qp);
  rend.init(win.hwnd(), win.width(), win.height(), resolveAsset("shaders/basic.hlsl"), gpuOpts, false, sgOpts);
  std::cout << "[gpu] " << rend.adapterName() << (opt.warp ? " (WARP)" : "")
            << "  debugLayer=" << (rend.debugLayerActive() ? "on" : "off") << "\n";
  std::cout << "[quality] preset=" << watchQuality << " " << qualitySummary(qp, drawRc.anisotropy) << " msaa=" << rend.msaaSamples()
            << "  output=" << rend.width() << "x" << rend.height() << "  internal=" << rend.internalWidth() << "x"
            << rend.internalHeight() << "\n";
  rend.setCullingEnabled(!opt.noCull);
  rend.setGpuSkinningEnabled(!opt.cpuSkin);
  rend.pollGpuErrors();
  rend.preloadScene(game.scene);
  std::cout << "[assets] preload " << rend.lastPreloadMs() << " ms (mip generation " << rend.lastPreloadMipMs()
            << " ms, " << rend.mipTextureCount() << " textures)\n";
  std::cout << "[watch] scene=\"" << game.scene.name << "\" bot=" << bot.name() << " maxFrames=" << maxFrames;
  if (shotsEnabled) std::cout << " shots=" << opt.shots;
  std::cout << "\n";

  std::vector<DrawItem> items;
  items.reserve(64);
  bool aborted = false;
  auto nextFrame = std::chrono::steady_clock::now();
  auto lastFrameT = std::chrono::steady_clock::now();
  double fpsSmooth = 60.0;
  bool overlayOn = opt.overlay;
  bool prevF3 = false;
  bool prevF11 = false;
  bool steamFirstOrb = false;
  bool steamCleared = false;
  std::vector<std::string> debugLines;
  std::vector<uint8_t> grabBuf;
  const std::vector<WindowStressStep> stressSteps = buildWindowStressSteps(opt.windowStress);
  std::size_t stressIdx = 0;
  int stressResizes = 0;
  int stressMinimizeCycles = 0;
  int stressFullscreenToggles = 0;
  const int gifEvery = std::max(1, 60 / std::max(1, opt.gifFps));
  while (true) {
    if (!win.pump()) { aborted = true; break; }
    if (win.keyDown(VK_ESCAPE)) { aborted = true; break; }
    // Sprint 27 developer test driver: one scripted window operation per frame.
    if (opt.windowStress > 0 && stressIdx < stressSteps.size()) {
      const WindowStressStep& stp = stressSteps[stressIdx++];
      switch (stp.op) {
        case WindowStressStep::Op::Resize:
          if (!win.fullscreen() && win.setClientSize(stp.w, stp.h)) {
            ++stressResizes;
            std::cout << "[stress] resize " << stressResizes << ": " << stp.w << "x" << stp.h << "\n";
          }
          break;
        case WindowStressStep::Op::Minimize:
          ++stressMinimizeCycles;
          std::cout << "[stress] minimize " << stressMinimizeCycles << "\n";
          ShowWindow(win.hwnd(), SW_MINIMIZE);
          win.syncClientSize();
          break;
        case WindowStressStep::Op::Restore:
          std::cout << "[stress] restore (minimized=" << (win.minimized() ? "true" : "false") << ")\n";
          ShowWindow(win.hwnd(), SW_RESTORE);
          win.syncClientSize();
          break;
        case WindowStressStep::Op::FullscreenOn:
          ++stressFullscreenToggles;
          win.setFullscreen(true);
          std::cout << "[stress] fullscreen on (" << win.width() << "x" << win.height() << ")\n";
          break;
        case WindowStressStep::Op::FullscreenOff:
          ++stressFullscreenToggles;
          win.setFullscreen(false);
          std::cout << "[stress] fullscreen off (" << win.width() << "x" << win.height() << ")\n";
          break;
        case WindowStressStep::Op::Wait:
          break;
      }
    }
    {
      const auto frameNow = std::chrono::steady_clock::now();
      const double frameDt = std::chrono::duration<double>(frameNow - lastFrameT).count();
      lastFrameT = frameNow;
      if (frameDt > 0.0001) fpsSmooth += (1.0 / frameDt - fpsSmooth) * 0.06;
      const bool f3 = win.keyDown(VK_F3);
      if (f3 && !prevF3) overlayOn = !overlayOn;
      prevF3 = f3;
      const bool f11 = win.keyDown(VK_F11);
      if (f11 && !prevF11) {
        win.setFullscreen(!win.fullscreen());
        std::cout << "[window] fullscreen " << (win.fullscreen() ? "on" : "off") << " (" << win.width() << "x"
                  << win.height() << ")\n";
      }
      prevF11 = f11;
    }

    InputState in;
    if (useScript) {
      in = script.at(game.frame);  // game.frame is 0-based before step -> recording frame index game.frame
    } else {
      in = bot.decide(game);
      if (game.cleared) in = InputState{};
    }
    if (record) recorded.push_back(in);
    game.step(in, kFixedDt);
    for (; soundCursor < game.soundEvents.size(); ++soundCursor)
      audio.playEvent(game.soundEvents[soundCursor], game.camera.eye, audioListenerRight(game.camera.eye, game.camera.target));
    if (steamOn) {
      if (!steamFirstOrb && game.collected > 0) {
        steamFirstOrb = true;
        if (steam.unlockAchievement("ACH_FIRST_ORB")) std::cout << "[steam] achievement ACH_FIRST_ORB\n";
      }
      if (!steamCleared && game.cleared) {
        steamCleared = true;
        if (steam.unlockAchievement("ACH_COLLECTOR_CLEAR")) std::cout << "[steam] achievement ACH_COLLECTOR_CLEAR\n";
      }
      steam.runCallbacks();
    }
    audio.update(kFixedDt);
    pt.afterStep(game, kFixedDt);
    if (logFile.is_open() &&
        (game.frame % opt.logEvery == 0 || (game.cleared && game.framesSinceClear == 1))) {
      appendLog(logFile, game, in);
    }

    const bool finishing = (game.cleared && game.framesSinceClear >= 45) || game.frame >= maxFrames;
    const bool takeShot = shotsEnabled &&
                          (game.frame == 1 || finishing || (game.cleared && game.framesSinceClear == 1) ||
                           (opt.shotEvery > 0 && game.frame % opt.shotEvery == 0));
    std::wstring shotW;
    if (takeShot) {
      const fs::path dir = fs::path(opt.shots);
      std::error_code ec;
      fs::create_directories(dir, ec);
      const std::string name = finishing ? "final.png" : ("frame_" + pad5(game.frame) + ".png");
      const fs::path p = dir / name;
      shotW = p.wstring();
      const std::string rec = p.string();
      if (std::find(shots.begin(), shots.end(), rec) == shots.end()) shots.push_back(rec);
    }
    game.buildDrawList(items);
    HudFrameInput hud;
    hud.cfg = &game.scene.hud;
    hud.ctx = game.hudContext();
    hud.loc = &loc;
    if (overlayOn) {
      const std::string extra = "mode watch  bot " + bot.name() + "  audio voices " +
                                std::to_string(audio.activeVoiceCount()) + (steamOn ? "  steam on" : "  steam off") +
                                (gifRec.active() ? "  gif REC" : "") + "  " + gpuStatsLine(rend);
      buildDebugLines(debugLines, game, fpsSmooth, false, false, extra);
      hud.debugLines = &debugLines;
    }
    const bool grab = gifRec.active() && ((game.frame % gifEvery) == 0 || finishing);
    const bool minimized = win.minimized();
    if (!minimized && (win.width() != rend.width() || win.height() != rend.height())) {
      rend.resize(win.width(), win.height());
      std::cout << "[resize] window " << win.width() << "x" << win.height() << " -> 3D " << rend.internalWidth() << "x"
                << rend.internalHeight() << " (" << rend.internalResolution() << "%)  resolutionResources="
                << rend.liveResolutionResources() << " creates=" << rend.resolutionCreates()
                << " releases=" << rend.resolutionReleases() << "\n";
    }
    if (!minimized) rend.render(game.camera, drawRc, items, takeShot ? shotW.c_str() : nullptr, &hud,
                                grab ? &grabBuf : nullptr, 320, 180);
    rend.pollGpuErrors();
    if (grab && !minimized) gifRec.addFrameBgra(grabBuf.data(), 320, 180);
    if (finishing) break;
    paceFrame(nextFrame);
  }
  if (opt.windowStress > 0) {
    std::cout << "[stress] complete resizes=" << stressResizes << "/" << opt.windowStress
              << " minimizeCycles=" << stressMinimizeCycles << " fullscreenToggles=" << stressFullscreenToggles
              << " steps=" << stressIdx << "/" << stressSteps.size() << "\n";
  }
  if (gifRec.active()) {
    if (gifRec.finish())
      std::cout << "[gif] wrote " << opt.gif << " (" << gifRec.frameCount() << " frames, " << gifRec.width() << "x"
                << gifRec.height() << " @ " << gifRec.fps() << " fps" << (gifRec.capped() ? ", capped" : "") << ")\n";
    else
      std::cerr << "[gif] " << gifRec.lastError() << "\n";
  }
  steam.shutdown();
  audio.shutdown();
  rend.pollGpuErrors();
  rend.shutdown();
  win.destroy();
  const std::size_t gpuErrors = rend.gpuErrorCount();
  if (aborted) std::cout << "[watch] closed before finishing at frame " << game.frame << "\n";
  if (record) {
    saveInputScript(opt.recordInput, def.name, recorded);
    std::cout << "[record] " << opt.recordInput << " (" << recorded.size() << " frames)\n";
  }
  if (!opt.saveState.empty()) {
    if (!writeSaveFile(opt.saveState, game)) throw std::runtime_error("cannot write save file: " + opt.saveState);
    std::cout << "[save] " << opt.saveState << " (frame " << game.frame << ")\n";
  }
  const bool ok = finishPlaytest(opt, game, pt, scenePath, shots);
  if (gpuErrors > 0) {
    std::cerr << "[gpu-error] GPUエラーが " << gpuErrors
              << " 件検出されたため終了します（終了コード1: GPUエラーによる終了。プレイテスト不合格とは異なります）\n";
    return 1;
  }
  if (aborted) return 1;
  if (!ok) {
    std::cout << "[playtest] 不合格により終了します（終了コード1: プレイテスト不合格。GPUエラーではありません）\n";
    return 1;
  }
  return 0;
}

// -------------------------------------------------------------------- sim

static int runSim(const Options& opt, const SceneDef& def, const std::string& scenePath) {
  Game game;
  game.load(def);
  if (!opt.loadSave.empty()) {
    std::string loadErr;
    if (!readSaveFile(opt.loadSave, game, loadErr)) throw std::runtime_error("load-save failed: " + loadErr);
  }
  const bool useScript = !opt.input.empty();
  InputScript script;
  if (useScript) script = loadInputScript(opt.input);
  const bool record = !opt.recordInput.empty();
  std::vector<InputState> recorded;
  Bot bot;
  bot.init(opt.bot, game.scene.seed);
  Playtest pt;
  pt.begin(game, useScript ? std::string("replay") : opt.bot);

  const int maxFrames = opt.frames > 0 ? opt.frames : 3600;
  std::ofstream logFile;
  if (!opt.log.empty()) {
    ensureParentDir(opt.log);
    logFile.open(fs::path(opt.log), std::ios::binary);
    if (!logFile) throw std::runtime_error("cannot open log file: " + opt.log);
  }
  std::cout << "[sim] scene=\"" << game.scene.name << "\" bot=" << bot.name() << " maxFrames=" << maxFrames
            << " (headless, deterministic 60Hz)\n";
  while (true) {
    InputState in;
    if (useScript) {
      in = script.at(game.frame);  // game.frame is 0-based before step -> recording frame index game.frame
    } else {
      in = bot.decide(game);
      if (game.cleared) in = InputState{};
    }
    if (record) recorded.push_back(in);
    game.step(in, kFixedDt);
    pt.afterStep(game, kFixedDt);
    if (logFile.is_open() &&
        (game.frame % opt.logEvery == 0 || (game.cleared && game.framesSinceClear == 1))) {
      appendLog(logFile, game, in);
    }
    if ((game.cleared && game.framesSinceClear >= 45) || game.frame >= maxFrames) break;
  }
  if (record) {
    saveInputScript(opt.recordInput, def.name, recorded);
    std::cout << "[record] " << opt.recordInput << " (" << recorded.size() << " frames)\n";
  }
  if (!opt.saveState.empty()) {
    if (!writeSaveFile(opt.saveState, game)) throw std::runtime_error("cannot write save file: " + opt.saveState);
    std::cout << "[save] " << opt.saveState << " (frame " << game.frame << ")\n";
  }
  finishPlaytest(opt, game, pt, scenePath, {});
  return pt.passed(game) ? 0 : 1;
}

// -------------------------------------------------------------------- bench (Sprint 21b)

namespace {

using BenchClock = std::chrono::steady_clock;

double benchMs(BenchClock::time_point a, BenchClock::time_point b) {
  return std::chrono::duration<double, std::milli>(b - a).count();
}

struct TimingSummary {
  double mean = 0.0;
  double p50 = 0.0;
  double p95 = 0.0;
  double p99 = 0.0;
  double max = 0.0;
};

TimingSummary summarizeTimings(std::vector<double> values) {
  TimingSummary s;
  if (values.empty()) return s;
  std::sort(values.begin(), values.end());
  double sum = 0.0;
  for (const double v : values) sum += v;
  s.mean = sum / static_cast<double>(values.size());
  auto pct = [&](double p) -> double {
    const double idx = p * static_cast<double>(values.size() - 1);
    const size_t lo = static_cast<size_t>(std::floor(idx));
    const size_t hi = static_cast<size_t>(std::ceil(idx));
    if (hi >= values.size()) return values.back();
    const double frac = idx - static_cast<double>(lo);
    return values[lo] + (values[hi] - values[lo]) * frac;
  };
  s.p50 = pct(0.50);
  s.p95 = pct(0.95);
  s.p99 = pct(0.99);
  s.max = values.back();
  return s;
}

Json timingSummaryJson(const TimingSummary& s) {
  Json j = Json::makeObject();
  j.set("mean", Json::makeNumber(s.mean));
  j.set("p50", Json::makeNumber(s.p50));
  j.set("p95", Json::makeNumber(s.p95));
  j.set("p99", Json::makeNumber(s.p99));
  j.set("max", Json::makeNumber(s.max));
  return j;
}

Json countSummaryJson(const std::vector<unsigned int>& values) {
  double sum = 0.0;
  unsigned int maxV = 0;
  for (const unsigned int v : values) {
    sum += static_cast<double>(v);
    if (v > maxV) maxV = v;
  }
  Json j = Json::makeObject();
  j.set("mean", Json::makeNumber(values.empty() ? 0.0 : sum / static_cast<double>(values.size())));
  j.set("max", Json::makeNumber(maxV));
  return j;
}

std::string buildConfigName() {
#ifdef NDEBUG
  return "Release";
#else
  return "Debug";
#endif
}

}  // namespace

static int runBench(const Options& opt, const SceneDef& def, const std::string& scenePath) {
  const int frames = opt.frames > 0 ? opt.frames : 600;
  const int warmup = opt.warmup;
  const int renderW = opt.width > 0 ? opt.width : 1280;
  const int renderH = opt.height > 0 ? opt.height : 720;
  // Bench ignores settings.json quality so benchmarks are explicit/reproducible: default high + 100% internal.
  const std::string quality = opt.quality.empty() ? "high" : opt.quality;
  const int internalRes =
      opt.internalRes > 0 ? opt.internalRes : (opt.quality.empty() ? 100 : defaultInternalResolutionFor(quality));
  const QualityProfile qp = qualityProfileFor(quality, internalRes);
  const RenderCfg benchRc = applyQualityProfile(def.render, qp);
  const SceneGpuOptions sgOpts = sceneGpuOptionsFor(qp);

  std::string err;
  Window win;
  if (!win.create(L"AIEngine - bench", 1280, 720, err)) throw std::runtime_error("window: " + err);
  const int windowW = win.width();
  const int windowH = win.height();

  Renderer rend;
  GpuDeviceOptions gpuOpts;
  gpuOpts.debugLayer = opt.gpuDebug;
  gpuOpts.warp = opt.warp;
  rend.init(win.hwnd(), renderW, renderH, resolveAsset("shaders/basic.hlsl"), gpuOpts, true, sgOpts);
  rend.setVsyncEnabled(false);
  rend.setCullingEnabled(!opt.noCull);
  rend.setGpuSkinningEnabled(!opt.cpuSkin);
  const std::string gpuName = rend.adapterName();
  const bool debugActive = rend.debugLayerActive();
  const bool tearingSupported = rend.tearingSupported();
  const bool tearingUsed = rend.tearingEnabled();
  const int internalW = rend.internalWidth();
  const int internalH = rend.internalHeight();
  std::cout << "[gpu] " << gpuName << (opt.warp ? " (WARP)" : "") << "  debugLayer=" << (debugActive ? "on" : "off")
            << "\n";
  std::cout << "[quality] preset=" << quality << " " << qualitySummary(qp, benchRc.anisotropy) << " msaa=" << rend.msaaSamples()
            << "  output=" << renderW << "x" << renderH << "  internal=" << internalW << "x" << internalH << "\n";
  rend.pollGpuErrors();

  Game game;
  game.load(def);
  rend.preloadScene(game.scene);
  const double preloadMs = rend.lastPreloadMs();
  const double preloadMipMs = rend.lastPreloadMipMs();
  const UINT mipTextureCount = rend.mipTextureCount();
  std::cout << "[assets] preload " << preloadMs << " ms (mip generation " << preloadMipMs << " ms, "
            << mipTextureCount << " textures)\n";
  Bot bot;
  bot.init(opt.bot, game.scene.seed);
  const Settings settings = loadSettings("settings.json");
  Localization loc;
  loc.load(settings.language, "");

  std::cout << "[bench] scene=\"" << def.name << "\" bot=" << bot.name() << " frames=" << frames
            << " warmup=" << warmup << " render=" << renderW << "x" << renderH << " window=" << windowW << "x"
            << windowH << " vsync=off tearing=" << (tearingUsed ? "on" : "off") << "\n";

  std::vector<DrawItem> items;
  items.reserve(def.entities.size() + 64);
  std::vector<double> frameMs;
  std::vector<double> cpuWorkMs;
  std::vector<double> simMsVec;
  std::vector<double> buildDrawListMsVec;
  std::vector<double> fileCheckMsVec;
  std::vector<double> otherRecordMsVec;
  std::vector<double> gpuWaitMs;
  std::vector<double> presentMs;
  std::vector<double> gpuTotalMs;
  std::vector<double> shadowMs;
  std::vector<double> depthMs;
  std::vector<double> aoMs;
  std::vector<double> opaqueMs;
  std::vector<double> transparentMs;
  std::vector<double> particleMs;
  std::vector<double> resolveMs;
  std::vector<double> bloomMs;
  std::vector<double> tonemapMs;
  std::vector<double> fxaaMs;
  std::vector<double> hudMs;
  std::vector<double> skinPrepareMs;
  std::vector<double> skinDispatchMs;
  std::vector<unsigned int> drawCalls;
  std::vector<unsigned int> triangles;
  std::vector<unsigned int> culledView;
  std::vector<unsigned int> culledShadow;
  std::map<unsigned long long, FrameStats> statsByIndex;

  bool aborted = false;
  const int total = warmup + frames;
  int measuredCount = 0;
  BenchClock::time_point prevStart{};
  int prevIndex = -1;
  for (int f = 0; f < total; ++f) {
    if (!win.pump()) {
      aborted = true;
      break;
    }
    const BenchClock::time_point frameStart = BenchClock::now();
    // frameMs = previous frame start -> this frame start (includes window pumping and all per-frame work).
    if (prevIndex >= warmup) frameMs.push_back(benchMs(prevStart, frameStart));
    prevStart = frameStart;
    prevIndex = f;
    const InputState in = bot.decide(game);
    game.step(in, kFixedDt);
    const BenchClock::time_point simEnd = BenchClock::now();
    const double simMs = benchMs(frameStart, simEnd);
    game.buildDrawList(items);
    const BenchClock::time_point buildEnd = BenchClock::now();
    const double buildMs = benchMs(simEnd, buildEnd);

    HudFrameInput hud;
    hud.cfg = &game.scene.hud;
    hud.ctx = game.hudContext();
    hud.loc = &loc;
    rend.render(game.camera, benchRc, items, nullptr, &hud, nullptr, 320, 180);
    rend.pollGpuErrors();
    if (rend.hasCompletedStats()) statsByIndex[rend.lastCompletedFrameIndex()] = rend.lastCompletedStats();

    if (f >= warmup) {
      ++measuredCount;
      const double fileCheckMs = rend.lastFileCheckMs();
      const double otherRecordMs = std::max(0.0, rend.lastCpuRecordMs() - fileCheckMs);
      cpuWorkMs.push_back(simMs + buildMs + rend.lastCpuRecordMs());
      simMsVec.push_back(simMs);
      buildDrawListMsVec.push_back(buildMs);
      fileCheckMsVec.push_back(fileCheckMs);
      otherRecordMsVec.push_back(otherRecordMs);
      gpuWaitMs.push_back(rend.lastGpuWaitMs());
      presentMs.push_back(rend.lastPresentMs());
      skinPrepareMs.push_back(rend.lastSkinPrepareCpuMs());
      skinDispatchMs.push_back(rend.lastSkinDispatchRecordMs());
    }
  }
  if (!aborted && prevIndex >= warmup) {
    win.pump();  // close the last frame interval at the next frame start (includes window processing)
    frameMs.push_back(benchMs(prevStart, BenchClock::now()));
  }

  rend.waitIdle();
  for (const CompletedFrameStats& cs : rend.takePendingStats()) statsByIndex[cs.frameIndex] = cs.stats;
  for (int f = warmup; f < warmup + measuredCount; ++f) {
    const auto it = statsByIndex.find(static_cast<unsigned long long>(f));
    if (it == statsByIndex.end() || !it->second.gpu.valid) continue;
    const FrameStats& st = it->second;
    gpuTotalMs.push_back(st.gpu.totalMs);
    shadowMs.push_back(st.gpu.shadowMs);
    depthMs.push_back(st.gpu.depthMs);
    aoMs.push_back(st.gpu.aoMs);
    opaqueMs.push_back(st.gpu.opaqueMs);
    transparentMs.push_back(st.gpu.transparentMs);
    particleMs.push_back(st.gpu.particleMs);
    resolveMs.push_back(st.gpu.resolveMs);
    bloomMs.push_back(st.gpu.bloomMs);
    tonemapMs.push_back(st.gpu.tonemapMs);
    fxaaMs.push_back(st.gpu.fxaaMs);
    hudMs.push_back(st.gpu.hudMs);
    drawCalls.push_back(st.drawCalls);
    triangles.push_back(st.triangles);
    culledView.push_back(st.culledView);
    culledShadow.push_back(st.culledShadow);
  }

  const UINT srvInUse = rend.srvSlotsInUse();
  const UINT texResources = rend.liveTextureResources();
  const UINT modelResources = rend.liveModelResources();
  const UINT texReloads = rend.textureReloadCount();
  const UINT modelReloads = rend.modelReloadCount();
  const UINT shaderReloads = rend.shaderReloadCount();
  const UINT environmentBuilds = rend.environmentBuildCount();
  const UINT environmentUploads = rend.environmentUploadCount();
  const double environmentBuildMs = rend.lastEnvironmentBuildMs();
  const UINT resolutionResources = rend.liveResolutionResources();
  const unsigned long long resolutionCreates = rend.resolutionCreates();
  const unsigned long long resolutionReleases = rend.resolutionReleases();
  const unsigned long long resizeCount = rend.resizeCount();
  const UINT activeLights = rend.activeLightCount();
  const UINT lightTileCols = rend.lightTileColumns();
  const UINT lightTileRows = rend.lightTileRows();
  const UINT maxLightsPerTile = rend.maxLightsPerTile();
  const UINT lightTileRefs = rend.lightTileReferences();
  const UINT maxTileLights = rend.maxTileLightCount();
  const UINT lightOverflowTiles = rend.lightTileOverflowTiles();
  const UINT lightOverflowCandidates = rend.lightTileOverflowCandidates();
  const bool lightFallback = rend.lightFallbackUsed();
  const bool gpuSkin = rend.gpuSkinningEnabled();
  const UINT skinnedCharacters = rend.skinnedCharacters();
  const UINT gpuSkinDispatches = rend.gpuSkinDispatches();
  const UINT skinVertexSkips = rend.skinVertexCapSkips();
  const UINT skinBoneSkips = rend.skinBoneCapSkips();
  const UINT skinVertexCap = rend.skinVertexCap();
  const UINT skinBoneCap = rend.skinBoneCap();
  rend.pollGpuErrors();
  rend.shutdown();
  win.destroy();
  const std::size_t gpuErrors = rend.gpuErrorCount();

  if (aborted) {
    std::cerr << "[bench] aborted (window closed) at frame " << measuredCount << "\n";
    return 1;
  }

  const TimingSummary frameSummary = summarizeTimings(frameMs);
  const TimingSummary cpuSummary = summarizeTimings(cpuWorkMs);
  const TimingSummary waitSummary = summarizeTimings(gpuWaitMs);
  const TimingSummary presentSummary = summarizeTimings(presentMs);
  const TimingSummary gpuSummary = summarizeTimings(gpuTotalMs);

  Json rep = Json::makeObject();
  rep.set("scene", Json::makeString(scenePath));
  rep.set("sceneName", Json::makeString(def.name));
  rep.set("mode", Json::makeString("bench"));
  rep.set("bot", Json::makeString(bot.name()));
  rep.set("gpu", Json::makeString(gpuName));
  rep.set("warp", Json::makeBool(opt.warp));
  rep.set("debugLayer", Json::makeBool(debugActive));
  rep.set("buildConfig", Json::makeString(buildConfigName()));
  rep.set("msaaSamples", Json::makeNumber(static_cast<double>(rend.msaaSamples())));
  rep.set("renderWidth", Json::makeNumber(renderW));
  rep.set("renderHeight", Json::makeNumber(renderH));
  rep.set("quality", Json::makeString(quality));
  rep.set("internalResolution", Json::makeNumber(qp.internalResolution));
  rep.set("internalWidth", Json::makeNumber(internalW));
  rep.set("internalHeight", Json::makeNumber(internalH));
  rep.set("shadowMapSize", Json::makeNumber(qp.shadowMapSize));
  rep.set("shadowCascades", Json::makeNumber(qp.shadowCascades));
  rep.set("anisotropy", Json::makeNumber(benchRc.anisotropy));
  rep.set("bloomLevels", Json::makeNumber(qp.bloomLevels));
  rep.set("aoStrength", Json::makeNumber(benchRc.ao));
  rep.set("aoRadius", Json::makeNumber(benchRc.aoRadius));
  rep.set("environmentMap", Json::makeBool(benchRc.environmentMap));
  rep.set("environmentIntensity", Json::makeNumber(benchRc.environmentIntensity));
  rep.set("environmentBuilds", Json::makeNumber(environmentBuilds));
  rep.set("environmentUploads", Json::makeNumber(environmentUploads));
  rep.set("environmentBuildMs", Json::makeNumber(environmentBuildMs));
  {
    Json lighting = Json::makeObject();
    lighting.set("maxSceneLights", Json::makeNumber(static_cast<double>(kMaxSceneLights)));
    lighting.set("activeLights", Json::makeNumber(static_cast<double>(activeLights)));
    lighting.set("tileColumns", Json::makeNumber(static_cast<double>(lightTileCols)));
    lighting.set("tileRows", Json::makeNumber(static_cast<double>(lightTileRows)));
    lighting.set("maxLightsPerTile", Json::makeNumber(static_cast<double>(maxLightsPerTile)));
    lighting.set("tileReferences", Json::makeNumber(static_cast<double>(lightTileRefs)));
    lighting.set("maxLightsInTile", Json::makeNumber(static_cast<double>(maxTileLights)));
    lighting.set("overflowTiles", Json::makeNumber(static_cast<double>(lightOverflowTiles)));
    lighting.set("overflowCandidates", Json::makeNumber(static_cast<double>(lightOverflowCandidates)));
    lighting.set("fallbackUsed", Json::makeBool(lightFallback));
    rep.set("lighting", lighting);
  }
  {
    Json skin = Json::makeObject();
    skin.set("mode", Json::makeString(gpuSkin ? "gpu" : "cpu"));
    skin.set("skinnedCharacters", Json::makeNumber(static_cast<double>(skinnedCharacters)));
    skin.set("gpuDispatches", Json::makeNumber(static_cast<double>(gpuSkinDispatches)));
    skin.set("vertexCap", Json::makeNumber(static_cast<double>(skinVertexCap)));
    skin.set("boneCap", Json::makeNumber(static_cast<double>(skinBoneCap)));
    skin.set("skippedVertexCap", Json::makeNumber(static_cast<double>(skinVertexSkips)));
    skin.set("skippedBoneCap", Json::makeNumber(static_cast<double>(skinBoneSkips)));
    skin.set("cpuPrepareMs", timingSummaryJson(summarizeTimings(skinPrepareMs)));
    skin.set("dispatchRecordMs", timingSummaryJson(summarizeTimings(skinDispatchMs)));
    rep.set("skinning", skin);
  }
  rep.set("windowWidth", Json::makeNumber(windowW));
  rep.set("windowHeight", Json::makeNumber(windowH));
  rep.set("vsync", Json::makeBool(false));
  rep.set("tearingSupported", Json::makeBool(tearingSupported));
  rep.set("tearingUsed", Json::makeBool(tearingUsed));
  rep.set("warmupFrames", Json::makeNumber(warmup));
  rep.set("frames", Json::makeNumber(measuredCount));
  rep.set("sceneLoadMs", Json::makeNumber(preloadMs));
  rep.set("mipGenMs", Json::makeNumber(preloadMipMs));
  rep.set("mipTextures", Json::makeNumber(static_cast<double>(mipTextureCount)));
  rep.set("frameMs", timingSummaryJson(frameSummary));
  rep.set("cpuWorkMs", timingSummaryJson(cpuSummary));
  {
    Json br = Json::makeObject();
    br.set("simMs", timingSummaryJson(summarizeTimings(simMsVec)));
    br.set("buildDrawListMs", timingSummaryJson(summarizeTimings(buildDrawListMsVec)));
    br.set("fileCheckMs", timingSummaryJson(summarizeTimings(fileCheckMsVec)));
    br.set("otherRecordMs", timingSummaryJson(summarizeTimings(otherRecordMsVec)));
    rep.set("cpuWorkBreakdown", br);
  }
  rep.set("gpuWaitMs", timingSummaryJson(waitSummary));
  rep.set("presentMs", timingSummaryJson(presentSummary));
  Json gpuObj = Json::makeObject();
  gpuObj.set("validFrames", Json::makeNumber(static_cast<double>(gpuTotalMs.size())));
  gpuObj.set("total", timingSummaryJson(gpuSummary));
  gpuObj.set("shadow", timingSummaryJson(summarizeTimings(shadowMs)));
  gpuObj.set("depth", timingSummaryJson(summarizeTimings(depthMs)));
  gpuObj.set("ao", timingSummaryJson(summarizeTimings(aoMs)));
  gpuObj.set("opaque", timingSummaryJson(summarizeTimings(opaqueMs)));
  gpuObj.set("transparent", timingSummaryJson(summarizeTimings(transparentMs)));
  gpuObj.set("particle", timingSummaryJson(summarizeTimings(particleMs)));
  gpuObj.set("resolve", timingSummaryJson(summarizeTimings(resolveMs)));
  gpuObj.set("bloom", timingSummaryJson(summarizeTimings(bloomMs)));
  gpuObj.set("tonemap", timingSummaryJson(summarizeTimings(tonemapMs)));
  gpuObj.set("fxaa", timingSummaryJson(summarizeTimings(fxaaMs)));
  gpuObj.set("hud", timingSummaryJson(summarizeTimings(hudMs)));
  rep.set("gpuMs", gpuObj);
  rep.set("drawCalls", countSummaryJson(drawCalls));
  rep.set("triangles", countSummaryJson(triangles));
  {
    Json culled = Json::makeObject();
    culled.set("view", countSummaryJson(culledView));
    culled.set("shadow", countSummaryJson(culledShadow));
    rep.set("culled", culled);
  }
  rep.set("culling", Json::makeBool(!opt.noCull));
  rep.set("gpuErrors", Json::makeNumber(static_cast<double>(gpuErrors)));
  {
    Json res = Json::makeObject();
    res.set("srvSlotsInUse", Json::makeNumber(static_cast<double>(srvInUse)));
    res.set("textureResources", Json::makeNumber(static_cast<double>(texResources)));
    res.set("modelResources", Json::makeNumber(static_cast<double>(modelResources)));
    res.set("textureReloads", Json::makeNumber(static_cast<double>(texReloads)));
    res.set("modelReloads", Json::makeNumber(static_cast<double>(modelReloads)));
    res.set("shaderReloads", Json::makeNumber(static_cast<double>(shaderReloads)));
    res.set("resolutionResources", Json::makeNumber(static_cast<double>(resolutionResources)));
    res.set("resolutionCreates", Json::makeNumber(static_cast<double>(resolutionCreates)));
    res.set("resolutionReleases", Json::makeNumber(static_cast<double>(resolutionReleases)));
    res.set("resizeCount", Json::makeNumber(static_cast<double>(resizeCount)));
    rep.set("gpuResources", res);
  }

  if (!opt.report.empty()) {
    ensureParentDir(opt.report);
    std::ofstream f(fs::path(opt.report), std::ios::binary | std::ios::trunc);
    if (!f) throw std::runtime_error("cannot write bench report: " + opt.report);
    f << rep.dump(2) << "\n";
  }

  char line[512];
  std::snprintf(line, sizeof(line),
                "[bench] %s frames=%d warmup=%d render=%dx%d  frameMs p50=%.3f p95=%.3f max=%.3f  "
                "cpuWork p50=%.3f  gpuWait p50=%.3f  present p50=%.3f  gpuMs p50=%.3f p95=%.3f  draws=%.0f tris=%.0f  "
                "lights=%u tileRefs=%u tileMax=%u overflowTiles=%u fallback=%s skin=%s chars=%u gpuErrors=%zu",
                def.name.c_str(), measuredCount, warmup, renderW, renderH, frameSummary.p50, frameSummary.p95,
                frameSummary.max, cpuSummary.p50, waitSummary.p50, presentSummary.p50, gpuSummary.p50, gpuSummary.p95,
                rep.at("drawCalls").at("mean").number(0.0), rep.at("triangles").at("mean").number(0.0), activeLights,
                lightTileRefs, maxTileLights, lightOverflowTiles, lightFallback ? "on" : "off", gpuSkin ? "gpu" : "cpu",
                skinnedCharacters, gpuErrors);
  std::cout << line << "\n";
  if (!opt.report.empty()) std::cout << "[report] " << opt.report << "\n";

  if (gpuErrors > 0) {
    std::cerr << "[gpu-error] GPUエラーが " << gpuErrors
              << " 件検出されたため終了します（終了コード1: GPUエラーによる終了）\n";
    return 1;
  }
  return 0;
}

// ----------------------------------------------------------- validate / diff

static std::wstring utf8ToWide(const std::string& s) {
  if (s.empty()) return std::wstring();
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

static int runValidate(const Options& opt, const SceneDef& def, const std::string& scenePath, const std::string& rootDir) {
  const ValidationResult res = validateScene(def, rootDir, scenePath);
  for (const ValidationIssue& is : res.issues) {
    std::cout << (is.severity == "error" ? "[error] " : "[warn]  ") << is.message << "\n";
  }
  const bool pass = res.valid() && (!opt.strict || res.warningCount == 0);
  const Json rep = res.toJson(scenePath, def.name, opt.strict);
  if (!opt.report.empty()) {
    ensureParentDir(opt.report);
    std::ofstream f(fs::path(opt.report), std::ios::binary | std::ios::trunc);
    if (!f) throw std::runtime_error("cannot write report: " + opt.report);
    f << rep.dump(2) << "\n";
  }
  std::cout << "[validate] " << (pass ? "PASS" : "FAIL") << " scene=\"" << def.name << "\" entities=" << res.entityCount
            << " collectibles=" << res.collectibleCount << " triggers=" << res.triggerCount << " solids=" << res.solidCount
            << " dynamics=" << res.dynamicCount << " hud=" << res.hudWidgetCount << " sfx=" << res.sfxCount
            << " errors=" << res.errorCount << " warnings=" << res.warningCount << " strict=" << (opt.strict ? "true" : "false")
            << "\n";
  if (!opt.report.empty()) std::cout << "[report] " << opt.report << "\n";
  return pass ? 0 : 1;
}

static int runImageDiff(const Options& opt) {
  if (opt.positional.size() < 2) throw std::runtime_error("image-diff requires two image paths: image-diff <a.png> <b.png>");
  const std::string& pathA = opt.positional[0];
  const std::string& pathB = opt.positional[1];
  std::vector<uint8_t> a;
  std::vector<uint8_t> b;
  int wa = 0, ha = 0, wb = 0, hb = 0;
  std::string err;
  if (!readPngBgra(pathA, a, wa, ha, err)) throw std::runtime_error("image-diff: " + pathA + ": " + err);
  if (!readPngBgra(pathB, b, wb, hb, err)) throw std::runtime_error("image-diff: " + pathB + ": " + err);
  const ImageDiffResult r = compareImagesBgra(a.data(), wa, ha, b.data(), wb, hb, 16);
  if (!opt.diffOut.empty() && r.sameSize) {
    std::vector<uint8_t> diffImg;
    if (buildDiffImageBgra(a.data(), b.data(), wa, ha, 4, diffImg)) {
      ensureParentDir(opt.diffOut);
      std::string werr;
      if (!writePngBgra(utf8ToWide(opt.diffOut), diffImg.data(), wa, ha, wa * 4, werr))
        throw std::runtime_error("cannot write diff image: " + werr);
    }
  }
  const Json rep = imageDiffToJson(pathA, pathB, r, opt.threshold);
  const bool pass = rep.at("passed").boolean(false);
  if (!opt.report.empty()) {
    ensureParentDir(opt.report);
    std::ofstream f(fs::path(opt.report), std::ios::binary | std::ios::trunc);
    if (!f) throw std::runtime_error("cannot write report: " + opt.report);
    f << rep.dump(2) << "\n";
  }
  char buf[512];
  if (r.sameSize) {
    std::snprintf(buf, sizeof(buf),
                  "[image-diff] %s %dx%d meanAbsDiff=%.4f rmse=%.4f similarity=%.6f changed=%.3f%% (%d px) "
                  "bbox=[%d,%d,%d,%d] threshold=%.3f\n",
                  pass ? "PASS" : "FAIL", r.widthA, r.heightA, r.meanAbsDiff, r.rmse, r.similarity,
                  r.changedRatio * 100.0, r.diffPixels, r.bboxX0, r.bboxY0, r.bboxX1, r.bboxY1, opt.threshold);
  } else {
    std::snprintf(buf, sizeof(buf), "[image-diff] FAIL size mismatch %dx%d vs %dx%d\n", r.widthA, r.heightA, r.widthB,
                  r.heightB);
  }
  std::cout << buf;
  if (!opt.report.empty()) std::cout << "[report] " << opt.report << "\n";
  if (!opt.diffOut.empty()) std::cout << "[diff] " << opt.diffOut << "\n";
  return pass ? 0 : 1;
}

// ------------------------------------------------------------------- main

int main(int argc, char** argv) {
  SetConsoleOutputCP(CP_UTF8);
  setvbuf(stdout, nullptr, _IONBF, 0);
  std::cout << std::unitbuf;
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  installCrashHandler("AIEngine");
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

  std::string argErr;
  bool hasErr = false;
  const Options opt = parseArgs(argc, argv, argErr, hasErr);
  if (hasErr) {
    std::cerr << "[error] " << argErr << "\n\n" << usageText();
    CoUninitialize();
    return 2;
  }
  if (opt.help) {
    std::cout << usageText();
    CoUninitialize();
    return 0;
  }
  if (opt.crashTest) {
    std::cerr << "[crash-test] triggering a deliberate access violation (expect a reports/crash_AIEngine_*.txt)...\n";
    std::cerr.flush();
    triggerTestCrash();
    return 1;
  }

  int rc = 0;
  try {
    if (opt.cmd == "mcp") {
      rc = runMcpServer();
    } else if (opt.cmd == "image-diff") {
      rc = runImageDiff(opt);
    } else {
      std::error_code ec;
      std::string scenePath;
      // `validate` prefers the scene path as given (cwd-relative) so it checks the source scene being edited.
      if (opt.cmd == "validate" && !opt.scene.empty() && fs::exists(fs::path(opt.scene), ec)) scenePath = opt.scene;
      else scenePath = resolveAsset(opt.scene);
      const SceneDef def = loadScene(scenePath);
      if (opt.cmd == "validate") {
        std::string rootDir;
        const fs::path sp(scenePath);
        if (sp.has_parent_path() && sp.parent_path().filename() == "scenes" && sp.parent_path().has_parent_path())
          rootDir = sp.parent_path().parent_path().string();
        else rootDir = fs::current_path(ec).string();
        rc = runValidate(opt, def, scenePath, rootDir);
      } else if (opt.cmd == "play") {
        rc = runPlay(opt, def, scenePath);
      } else if (opt.cmd == "sim") {
        rc = runSim(opt, def, scenePath);
      } else if (opt.cmd == "bench") {
        rc = runBench(opt, def, scenePath);
      } else {
        rc = runWatch(opt, def, scenePath);
      }
    }
  } catch (const std::exception& e) {
    std::cerr << "[error] " << e.what() << "\n";
    rc = 1;
  }
  CoUninitialize();
  return rc;
}
