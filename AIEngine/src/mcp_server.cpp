#include "mcp_server.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "bot.h"
#include "image_diff.h"
#include "json.h"
#include "png.h"
#include "scene.h"
#include "validate.h"

namespace {

namespace fs = std::filesystem;

fs::path pathFromUtf8(const std::string& s) {
  if (s.empty()) return fs::path();
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return fs::path(w);
}

std::string pathToUtf8(const fs::path& p) {
  const std::wstring w = p.wstring();
  if (w.empty()) return std::string();
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

fs::path exePath() {
  wchar_t buf[MAX_PATH]{};
  const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  return n > 0 ? fs::path(std::wstring(buf, n)) : fs::path();
}

// MCP tools resolve scene paths against the current working directory first (the source tree the AI edits), then
// next to the executable.
std::string resolveSceneArg(const std::string& scene) {
  const std::string rel = scene.empty() ? std::string("scenes/collector.json") : scene;
  std::error_code ec;
  const fs::path p = pathFromUtf8(rel);
  if (fs::exists(p, ec)) return pathToUtf8(fs::absolute(p, ec));
  const fs::path ep = exePath().parent_path() / p;
  if (fs::exists(ep, ec)) return pathToUtf8(fs::absolute(ep, ec));
  return pathToUtf8(fs::absolute(p, ec));
}

std::string rootDirForScene(const std::string& sceneAbs) {
  std::error_code ec;
  const fs::path sp = pathFromUtf8(sceneAbs);
  if (sp.has_parent_path() && sp.parent_path().filename() == "scenes" && sp.parent_path().has_parent_path())
    return pathToUtf8(sp.parent_path().parent_path());
  return pathToUtf8(fs::current_path(ec));
}

std::string readTextFile(const std::string& path) {
  std::ifstream f(pathFromUtf8(path), std::ios::binary);
  if (!f) return std::string();
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

Json prop(const char* type, const char* desc) {
  Json p = Json::makeObject();
  p.set("type", Json::makeString(type));
  p.set("description", Json::makeString(desc));
  return p;
}

Json toolResult(bool isError, const std::string& text) {
  Json r = Json::makeObject();
  Json content = Json::makeArray();
  Json c = Json::makeObject();
  c.set("type", Json::makeString("text"));
  c.set("text", Json::makeString(text));
  content.push(c);
  r.set("content", content);
  r.set("isError", Json::makeBool(isError));
  return r;
}

Json stringArray(const std::vector<std::string>& items) {
  Json a = Json::makeArray();
  for (const std::string& s : items) a.push(Json::makeString(s));
  return a;
}

struct SpawnResult {
  bool started = false;
  bool timedOut = false;
  int exitCode = -1;
};

SpawnResult runChildHidden(const std::wstring& cmdLine, DWORD timeoutMs) {
  SpawnResult out;
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE nulIn = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
  HANDLE nulOut = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  si.hStdInput = nulIn;
  si.hStdOutput = nulOut;
  si.hStdError = nulOut;
  PROCESS_INFORMATION pi{};
  std::vector<wchar_t> buf(cmdLine.begin(), cmdLine.end());
  buf.push_back(L'\0');
  const BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  if (nulIn != INVALID_HANDLE_VALUE) CloseHandle(nulIn);
  if (nulOut != INVALID_HANDLE_VALUE) CloseHandle(nulOut);
  if (!ok) return out;
  out.started = true;
  const DWORD wr = WaitForSingleObject(pi.hProcess, timeoutMs);
  if (wr == WAIT_TIMEOUT) {
    out.timedOut = true;
    TerminateProcess(pi.hProcess, 1);
  }
  DWORD code = 0;
  if (GetExitCodeProcess(pi.hProcess, &code)) out.exitCode = static_cast<int>(code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return out;
}

std::wstring widen(const std::string& s) {
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

Json callTool(const std::string& name, const Json& args) {
  const Json empty = Json::makeObject();
  const Json& a = args.isObject() ? args : empty;
  try {
    if (name == "validate_scene") {
      const std::string sceneAbs = resolveSceneArg(a.has("scene") ? a.at("scene").string("") : "");
      const SceneDef def = loadScene(sceneAbs);
      const ValidationResult res = validateScene(def, rootDirForScene(sceneAbs), sceneAbs);
      return toolResult(res.errorCount > 0, res.toJson(sceneAbs, def.name, false).dump(2));
    }
    if (name == "run_playtest") {
      const std::string sceneAbs = resolveSceneArg(a.has("scene") ? a.at("scene").string("") : "");
      const SceneDef def = loadScene(sceneAbs);
      const std::string bot = a.has("bot") ? a.at("bot").string("greedy") : std::string("greedy");
      const int frames = a.has("frames") ? std::max(1, a.at("frames").i(3600)) : 3600;
      HeadlessResult res = runHeadlessPlaytest(def, bot, frames, sceneAbs, "mcp");
      const bool pass = res.pt.passed(res.game);
      return toolResult(!pass, res.report.dump(2));
    }
    if (name == "capture_screenshot") {
      const std::string sceneAbs = resolveSceneArg(a.has("scene") ? a.at("scene").string("") : "");
      std::error_code ec;
      fs::path shotsDir = fs::current_path(ec) / "shots";
      if (a.has("shotsDir") && !a.at("shotsDir").string("").empty()) shotsDir = pathFromUtf8(a.at("shotsDir").string(""));
      if (!shotsDir.is_absolute()) shotsDir = fs::current_path(ec) / shotsDir;
      const std::string bot = a.has("bot") ? a.at("bot").string("greedy") : std::string("greedy");
      const int frames = a.has("frames") ? std::max(1, a.at("frames").i(3600)) : 3600;
      const bool overlay = a.has("overlay") && a.at("overlay").boolean(false);
      const std::string lang = a.has("lang") ? a.at("lang").string("") : std::string("");
      const fs::path reportPath = shotsDir / "report.json";
      std::wstring cmd = L"\"" + exePath().wstring() + L"\" watch --scene \"" + pathFromUtf8(sceneAbs).wstring() +
                         L"\" --bot " + widen(bot) + L" --frames " + std::to_wstring(frames) + L" --shots \"" +
                         shotsDir.wstring() + L"\" --shot-every 100000 --report \"" + reportPath.wstring() + L"\"";
      if (overlay) cmd += L" --overlay";
      if (!lang.empty()) cmd += L" --lang " + widen(lang);
      const SpawnResult sr = runChildHidden(cmd, 120000);
      std::vector<std::string> pngs;
      if (fs::exists(shotsDir, ec) && fs::is_directory(shotsDir, ec)) {
        for (const fs::directory_entry& de : fs::directory_iterator(shotsDir, ec)) {
          if (de.is_regular_file(ec) && de.path().extension() == ".png") pngs.push_back(pathToUtf8(de.path()));
        }
      }
      std::sort(pngs.begin(), pngs.end());
      Json res = Json::makeObject();
      res.set("started", Json::makeBool(sr.started));
      res.set("timedOut", Json::makeBool(sr.timedOut));
      res.set("exitCode", Json::makeNumber(sr.exitCode));
      res.set("scene", Json::makeString(sceneAbs));
      res.set("shotsDir", Json::makeString(pathToUtf8(shotsDir)));
      res.set("screenshots", stringArray(pngs));
      const std::string reportText = readTextFile(pathToUtf8(reportPath));
      if (!reportText.empty()) {
        try {
          res.set("report", Json::parse(reportText, "mcp-report"));
        } catch (...) {
        }
      }
      return toolResult(!sr.started || sr.timedOut, res.dump(2));
    }
    if (name == "image_diff") {
      const std::string pa = a.has("a") ? a.at("a").string("") : std::string("");
      const std::string pb = a.has("b") ? a.at("b").string("") : std::string("");
      const double threshold = a.has("threshold") ? a.at("threshold").number(2.5) : 2.5;
      std::vector<uint8_t> ia, ib;
      int wa = 0, ha = 0, wb = 0, hb = 0;
      std::string err;
      if (!readPngBgra(pa, ia, wa, ha, err)) return toolResult(true, "image_diff: cannot read " + pa + ": " + err);
      if (!readPngBgra(pb, ib, wb, hb, err)) return toolResult(true, "image_diff: cannot read " + pb + ": " + err);
      const ImageDiffResult r = compareImagesBgra(ia.data(), wa, ha, ib.data(), wb, hb, 16);
      const Json rep = imageDiffToJson(pa, pb, r, threshold);
      return toolResult(!rep.at("passed").boolean(false), rep.dump(2));
    }
    if (name == "read_scene") {
      const std::string sceneAbs = resolveSceneArg(a.has("scene") ? a.at("scene").string("") : "");
      const std::string text = readTextFile(sceneAbs);
      if (text.empty()) return toolResult(true, "cannot read scene: " + sceneAbs);
      return toolResult(false, text);
    }
    return toolResult(true, "unknown tool: " + name);
  } catch (const std::exception& e) {
    return toolResult(true, std::string("error: ") + e.what());
  }
}

Json buildToolsList() {
  Json tools = Json::makeArray();
  auto addTool = [&tools](const char* name, const char* desc, Json props, Json required) {
    Json t = Json::makeObject();
    t.set("name", Json::makeString(name));
    t.set("description", Json::makeString(desc));
    Json schema = Json::makeObject();
    schema.set("type", Json::makeString("object"));
    schema.set("properties", props);
    if (required.isArray() && required.size() > 0) schema.set("required", required);
    t.set("inputSchema", schema);
    tools.push(t);
  };
  {
    Json p = Json::makeObject();
    p.set("scene", prop("string", "Scene JSON path (default scenes/collector.json, relative to the project root)"));
    Json req = Json::makeArray();
    addTool("validate_scene", "Validate a scene (entity rules, HUD tokens/localization, WAV audio, textures/models).",
            p, req);
  }
  {
    Json p = Json::makeObject();
    p.set("scene", prop("string", "Scene JSON path (default scenes/collector.json)"));
    p.set("bot", prop("string", "greedy | idle | wander (default greedy)"));
    p.set("frames", prop("integer", "Max simulation frames (default 3600)"));
    Json req = Json::makeArray();
    addTool("run_playtest", "Run the deterministic headless bot playtest and return the JSON report (summary/checks/events/stateHash).",
            p, req);
  }
  {
    Json p = Json::makeObject();
    p.set("scene", prop("string", "Scene JSON path (default scenes/collector.json)"));
    p.set("bot", prop("string", "greedy | idle | wander (default greedy)"));
    p.set("frames", prop("integer", "Max simulation frames (default 3600)"));
    p.set("shotsDir", prop("string", "Output directory for PNG screenshots (default shots/)"));
    p.set("overlay", prop("boolean", "Show the F3 debug overlay in the captured frames"));
    p.set("lang", prop("string", "HUD language override: ja | en"));
    Json req = Json::makeArray();
    addTool("capture_screenshot", "Run AIEngine.exe watch and save PNG screenshots (final.png etc.) plus the report; returns paths.",
            p, req);
  }
  {
    Json p = Json::makeObject();
    p.set("a", prop("string", "First PNG path"));
    p.set("b", prop("string", "Second PNG path"));
    p.set("threshold", prop("number", "Max allowed meanAbsDiff on a 0..255 scale (default 2.5)"));
    Json req = Json::makeArray();
    req.push(Json::makeString("a"));
    req.push(Json::makeString("b"));
    addTool("image_diff", "Compare two screenshots pixel by pixel (meanAbsDiff, rmse, changed ratio/bbox, pass/fail).", p, req);
  }
  {
    Json p = Json::makeObject();
    p.set("scene", prop("string", "Scene JSON path (default scenes/collector.json)"));
    Json req = Json::makeArray();
    addTool("read_scene", "Return the raw text of a scene JSON file.", p, req);
  }
  return tools;
}

void writeResponse(const Json& resp) {
  std::cout << resp.dump(-1) << "\n" << std::flush;
}

void writeError(const Json& id, int code, const std::string& message) {
  Json resp = Json::makeObject();
  resp.set("jsonrpc", Json::makeString("2.0"));
  resp.set("id", id);
  Json err = Json::makeObject();
  err.set("code", Json::makeNumber(code));
  err.set("message", Json::makeString(message));
  resp.set("error", err);
  writeResponse(resp);
}

void writeResult(const Json& id, const Json& result) {
  Json resp = Json::makeObject();
  resp.set("jsonrpc", Json::makeString("2.0"));
  resp.set("id", id);
  resp.set("result", result);
  writeResponse(resp);
}

}  // namespace

int runMcpServer() {
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
  std::string line;
  while (std::getline(std::cin, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    Json req;
    try {
      req = Json::parse(line, "mcp-request");
    } catch (const std::exception& e) {
      writeError(Json(), -32700, std::string("parse error: ") + e.what());
      continue;
    }
    if (!req.isObject()) {
      writeError(Json(), -32600, "invalid request: expected an object");
      continue;
    }
    const bool hasId = req.has("id");
    const Json id = hasId ? req.at("id") : Json();
    const std::string method = req.has("method") ? req.at("method").string("") : std::string();
    const Json params = req.has("params") && req.at("params").isObject() ? req.at("params") : Json::makeObject();
    if (!hasId) continue;  // notification (e.g. notifications/initialized): no response
    if (method == "initialize") {
      Json result = Json::makeObject();
      const std::string pv =
          params.has("protocolVersion") ? params.at("protocolVersion").string("2024-11-05") : std::string("2024-11-05");
      result.set("protocolVersion", Json::makeString(pv));
      Json caps = Json::makeObject();
      caps.set("tools", Json::makeObject());
      result.set("capabilities", caps);
      Json si = Json::makeObject();
      si.set("name", Json::makeString("AIEngine"));
      si.set("version", Json::makeString("0.4.0"));
      result.set("serverInfo", si);
      writeResult(id, result);
    } else if (method == "notifications/initialized" || method == "initialized") {
      Json empty = Json::makeObject();
      writeResult(id, empty);
    } else if (method == "ping") {
      writeResult(id, Json::makeObject());
    } else if (method == "tools/list") {
      Json result = Json::makeObject();
      result.set("tools", buildToolsList());
      writeResult(id, result);
    } else if (method == "tools/call") {
      const std::string tool = params.has("name") ? params.at("name").string("") : std::string();
      const Json args = params.has("arguments") && params.at("arguments").isObject() ? params.at("arguments") : Json::makeObject();
      const Json r = callTool(tool, args);
      writeResult(id, r);
    } else {
      writeError(id, -32601, "method not found: " + method);
    }
  }
  return 0;
}
