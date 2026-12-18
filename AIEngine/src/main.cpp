#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "audio.h"
#include "bot.h"
#include "game.h"
#include "input.h"
#include "json.h"
#include "localization.h"
#include "platform_win32.h"
#include "renderer.h"
#include "scene.h"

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
};

static const char* usageText() {
  return
      "AIEngine - AI-first native Windows 3D engine (Phase 0 demo)\n"
      "\n"
      "USAGE\n"
      "  AIEngine.exe [play] [--scene <file>]\n"
      "      Opens a window for manual play.\n"
      "      WASD / Arrow keys: move   Space: jump   Q / E: turn camera (thirdPerson / firstPerson)\n"
      "      R: reset   Esc: quit   Gamepad: left stick move, right stick camera, A jump, Start reset\n"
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
      "\n"
      "  AIEngine.exe sim [options]\n"
      "      Headless deterministic playtest (no window, no GPU). Same options as watch,\n"
      "      except --shots. Exit code 0 = passed, 1 = failed.\n"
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
      "  AIEngine.exe sim --bot idle --frames 300 --report reports/sim_idle.json\n";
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
  if (o.cmd != "play" && o.cmd != "watch" && o.cmd != "sim") {
    err = "unknown command '" + o.cmd + "' (expected play, watch or sim)";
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
  return o;
}

static std::string resolveAsset(const std::string& rel) {
  std::error_code ec;
  fs::path p = fs::path(exeDirWide()) / fs::path(rel);
  if (fs::exists(p, ec)) return p.string();
  p = fs::current_path(ec) / fs::path(rel);
  if (fs::exists(p, ec)) return p.string();
  return rel;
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

static int runPlay(const SceneDef& def) {
  std::string err;
  Window win;
  if (!win.create(L"AIEngine - 手動プレイ  [WASD/矢印:移動  Space:ジャンプ  R:リセット  Esc:終了]", 1280, 720, err))
    throw std::runtime_error("window: " + err);
  Renderer rend;
  rend.init(win.hwnd(), win.width(), win.height(), resolveAsset("shaders/basic.hlsl"));
  Game game;
  game.load(def);
  Localization loc;
  loc.load("ja", "");
  AudioEngine audio;
  if (audio.init()) {
    audio.setConfig(def.audio);
    audio.setVolumes(1.0f, 1.0f, 1.0f);
    audio.startBgm();
  } else {
    std::cout << "[play] audio device unavailable - running silent\n";
  }
  size_t soundCursor = 0;
  std::cout << "[play] " << def.name << " - WASD/Arrows: move  Space: jump  R: reset  Esc: quit\n";
  std::cout << "[play] window opened (" << win.width() << "x" << win.height() << ")\n";

  std::vector<DrawItem> items;
  items.reserve(64);
  bool prevR = false;
  bool prevStart = false;
  auto kd = [&](int vk) { return win.keyDown(vk); };
  while (win.pump()) {
    if (kd(VK_ESCAPE)) break;
    InputState in;
    in.x = ((kd('D') || kd(VK_RIGHT)) ? 1.0f : 0.0f) - ((kd('A') || kd(VK_LEFT)) ? 1.0f : 0.0f);
    in.z = ((kd('S') || kd(VK_DOWN)) ? 1.0f : 0.0f) - ((kd('W') || kd(VK_UP)) ? 1.0f : 0.0f);
    in.jump = kd(VK_SPACE);
    in.lookX = (kd('E') ? 1.0f : 0.0f) - (kd('Q') ? 1.0f : 0.0f);
    const GamepadState pad = pollGamepad();
    mergeGamepad(in, pad);
    const bool r = kd('R') || pad.start;
    if ((r && !prevR) || (pad.start && !prevStart)) {
      game.reset();
      soundCursor = 0;
      std::cout << "[play] reset\n";
    }
    prevR = r;
    prevStart = pad.start;
    game.step(in, kFixedDt);
    for (; soundCursor < game.soundEvents.size(); ++soundCursor)
      audio.playEvent(game.soundEvents[soundCursor], game.camera.eye);
    audio.update(kFixedDt);
    game.buildDrawList(items);
    HudFrameInput hud;
    hud.cfg = &game.scene.hud;
    hud.ctx = game.hudContext();
    hud.loc = &loc;
    rend.render(game.camera, def.render, items, nullptr, &hud);
  }
  audio.shutdown();
  rend.shutdown();
  win.destroy();
  std::cout << "[play] exit\n";
  return 0;
}

// ------------------------------------------------------------------ watch

static int runWatch(const Options& opt, const SceneDef& def, const std::string& scenePath) {
  Game game;
  game.load(def);
  Localization loc;
  loc.load("ja", "");
  AudioEngine audio;
  if (audio.init()) {
    audio.setConfig(game.scene.audio);
    audio.setVolumes(1.0f, 1.0f, 1.0f);
    audio.startBgm();
  }
  size_t soundCursor = 0;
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
  if (!win.create(L"AIEngine - AI 自動テストプレイ  [Esc:終了]", 1280, 720, err))
    throw std::runtime_error("window: " + err);
  Renderer rend;
  rend.init(win.hwnd(), win.width(), win.height(), resolveAsset("shaders/basic.hlsl"));
  std::cout << "[watch] scene=\"" << game.scene.name << "\" bot=" << bot.name() << " maxFrames=" << maxFrames;
  if (shotsEnabled) std::cout << " shots=" << opt.shots;
  std::cout << "\n";

  std::vector<DrawItem> items;
  items.reserve(64);
  bool aborted = false;
  while (true) {
    if (!win.pump()) { aborted = true; break; }
    if (win.keyDown(VK_ESCAPE)) { aborted = true; break; }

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
      audio.playEvent(game.soundEvents[soundCursor], game.camera.eye);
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
    rend.render(game.camera, game.scene.render, items, takeShot ? shotW.c_str() : nullptr, &hud);
    if (finishing) break;
  }
  audio.shutdown();
  rend.shutdown();
  win.destroy();
  if (aborted) std::cout << "[watch] closed before finishing at frame " << game.frame << "\n";
  if (record) {
    saveInputScript(opt.recordInput, def.name, recorded);
    std::cout << "[record] " << opt.recordInput << " (" << recorded.size() << " frames)\n";
  }
  const bool ok = finishPlaytest(opt, game, pt, scenePath, shots);
  if (aborted) return 1;
  return ok ? 0 : 1;
}

// -------------------------------------------------------------------- sim

static int runSim(const Options& opt, const SceneDef& def, const std::string& scenePath) {
  Game game;
  game.load(def);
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
  finishPlaytest(opt, game, pt, scenePath, {});
  return pt.passed(game) ? 0 : 1;
}

// ------------------------------------------------------------------- main

int main(int argc, char** argv) {
  SetConsoleOutputCP(CP_UTF8);
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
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

  int rc = 0;
  try {
    const std::string scenePath = resolveAsset(opt.scene);
    const SceneDef def = loadScene(scenePath);
        if (opt.cmd == "play") {
      rc = runPlay(def);
    } else if (opt.cmd == "sim") {
      rc = runSim(opt, def, scenePath);
    } else {
      rc = runWatch(opt, def, scenePath);
    }
  } catch (const std::exception& e) {
    std::cerr << "[error] " << e.what() << "\n";
    rc = 1;
  }
  CoUninitialize();
  return rc;
}
