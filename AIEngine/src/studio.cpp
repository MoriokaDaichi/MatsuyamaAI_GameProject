// Rule exception: this Sprint 0 prototype is a single GUI translation unit that still uses file-scope
// UI state and C-style casts for fast iteration. Refactoring into a StudioApp class (no globals) and
// a static_cast pass is planned in the next Sprint; do not copy this style into new engine code.
//
// AIEngine Studio — native editor GUI (Dear ImGui + Direct3D 12).
// Layout is modeled after UE / Unity style editors:
//   top: menu bar + playback toolbar
//   left: Hierarchy (Outliner)    center: Viewport    right: Inspector (Details)
//   bottom: Content / Playtest / Console / AI Notes tabs
//   very bottom: status bar
// The Studio is a view over the same text JSON scenes, code and CLI the AI uses.
// Inspector edits modify the in-memory scene; "Save" writes the same JSON format back to disk.

#include <windows.h>
#include <objbase.h>
#include <wrl/client.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wincodec.h>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx12.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "bot.h"
#include "crashlog.h"
#include "game.h"
#include "gpu_device.h"
#include "input.h"
#include "json.h"
#include "localization.h"
#include "platform_win32.h"
#include "savegame.h"
#include "scene.h"
#include "scene_gpu.h"
#include "settings.h"

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// ============================================================================
// Small utilities
// ============================================================================

static float g_uiScale = 1.0f;
static float UI(float v) { return v * g_uiScale; }
static std::string g_rootDir;  // project root (cwd when it contains scenes/collector.json, else exe dir)
static std::string g_exeDirUtf8;

static std::string toUtf8(const std::wstring& w) {
  if (w.empty()) return std::string();
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s((size_t)n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
  return s;
}

static std::wstring toWide(const std::string& s) {
  if (s.empty()) return std::wstring();
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w((size_t)n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
  return w;
}

static bool fileExists(const std::string& p) {
  std::error_code ec;
  return fs::exists(fs::path(p), ec);
}

static void fatalBox(const std::string& msg) {
  MessageBoxW(nullptr, toWide(msg).c_str(), L"AIEngine Studio - エラー", MB_OK | MB_ICONERROR);
}

// Prefer the working directory (repo root during development), then the exe directory.
static std::string studioResolve(const std::string& rel) {
  std::error_code ec;
  fs::path p = fs::current_path(ec) / fs::path(rel);
  if (fs::exists(p, ec)) return p.string();
  p = fs::path(toWide(g_exeDirUtf8)) / fs::path(rel);
  if (fs::exists(p, ec)) return p.string();
  return rel;
}

static std::string pathInRoot(const std::string& rel) {
  std::error_code ec;
  return (fs::path(toWide(g_rootDir)) / fs::path(rel)).string();
}

static uint64_t fileMtime(const std::string& path) {
  std::error_code ec;
  auto t = fs::last_write_time(fs::path(path), ec);
  if (ec) return 0;
  return (uint64_t)t.time_since_epoch().count();
}

static std::string clockString() {
  SYSTEMTIME st;
  GetLocalTime(&st);
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
  return std::string(buf);
}

static std::string dateTimeString() {
  SYSTEMTIME st;
  GetLocalTime(&st);
  char buf[40];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                st.wSecond);
  return std::string(buf);
}

static std::string humanSize(uint64_t bytes) {
  char buf[32];
  if (bytes < 1024) std::snprintf(buf, sizeof(buf), "%llu B", (unsigned long long)bytes);
  else if (bytes < 1024 * 1024) std::snprintf(buf, sizeof(buf), "%.1f KB", (double)bytes / 1024.0);
  else std::snprintf(buf, sizeof(buf), "%.1f MB", (double)bytes / (1024.0 * 1024.0));
  return std::string(buf);
}

static Vec3 vadd(const Vec3& a, const Vec3& b) { return Vec3(a.x + b.x, a.y + b.y, a.z + b.z); }
static Vec3 vsub(const Vec3& a, const Vec3& b) { return Vec3(a.x - b.x, a.y - b.y, a.z - b.z); }
static Vec3 vmul(const Vec3& a, float s) { return Vec3(a.x * s, a.y * s, a.z * s); }
static Vec3 vcross(const Vec3& a, const Vec3& b) {
  return Vec3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
static Vec3 vnorm(const Vec3& v) {
  const float l = vlen(v);
  return l > 1e-6f ? Vec3(v.x / l, v.y / l, v.z / l) : Vec3(0, 0, 0);
}

// ============================================================================
// Log ring buffer
// ============================================================================

enum class LogLevel { Info, Success, Warning, Error };
struct LogLine {
  std::string time;
  LogLevel level;
  std::string text;
};
static std::vector<LogLine> g_log;
static bool g_logScrollToBottom = false;

static void studioLog(LogLevel lvl, const std::string& text) {
  g_log.push_back(LogLine{clockString(), lvl, text});
  if (g_log.size() > 600) g_log.erase(g_log.begin(), g_log.begin() + 100);
  g_logScrollToBottom = true;
}

static void logf(LogLevel lvl, const char* fmt, ...) {
  char buf[1024];
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  studioLog(lvl, std::string(buf));
}

// ============================================================================
// Minimal Direct3D 12 host for the editor window (modeled on the Dear ImGui DX12 example)
// ============================================================================

static constexpr int kFramesInFlight = 2;
static constexpr int kBackBuffers = 2;
static constexpr int kSrvHeapSize = 64;

static std::string hrText(HRESULT hr) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "0x%08X", (unsigned)hr);
  return std::string(buf);
}

struct SrvHeapAllocator {
  ID3D12DescriptorHeap* heap = nullptr;
  D3D12_CPU_DESCRIPTOR_HANDLE startCpu{};
  D3D12_GPU_DESCRIPTOR_HANDLE startGpu{};
  UINT inc = 0;
  std::vector<int> freeIndices;

  void create(ID3D12Device* device, ID3D12DescriptorHeap* h) {
    heap = h;
    const D3D12_DESCRIPTOR_HEAP_DESC desc = heap->GetDesc();
    startCpu = heap->GetCPUDescriptorHandleForHeapStart();
    startGpu = heap->GetGPUDescriptorHandleForHeapStart();
    inc = device->GetDescriptorHandleIncrementSize(desc.Type);
    freeIndices.clear();
    for (int n = (int)desc.NumDescriptors; n > 0; n--) freeIndices.push_back(n - 1);
  }
  void alloc(D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    if (freeIndices.empty()) {
      cpu->ptr = 0;
      gpu->ptr = 0;
      return;
    }
    const int idx = freeIndices.back();
    freeIndices.pop_back();
    cpu->ptr = startCpu.ptr + (SIZE_T)idx * inc;
    gpu->ptr = startGpu.ptr + (UINT64)idx * inc;
  }
  void free(D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE gpu) {
    const int cpuIdx = (int)((cpu.ptr - startCpu.ptr) / inc);
    const int gpuIdx = (int)((gpu.ptr - startGpu.ptr) / inc);
    if (cpuIdx == gpuIdx && cpuIdx >= 0) freeIndices.push_back(cpuIdx);
  }
};

struct Dx12Host {
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12InfoQueue> infoQueue;
  std::string adapterName;
  bool debugLayerActive = false;
  std::size_t gpuErrorCount = 0;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<IDXGISwapChain3> swap;
  ComPtr<ID3D12DescriptorHeap> rtvHeap;
  ComPtr<ID3D12DescriptorHeap> srvHeap;
  SrvHeapAllocator srvAlloc;
  ComPtr<ID3D12CommandAllocator> alloc;
  ComPtr<ID3D12GraphicsCommandList> cmd;
  ComPtr<ID3D12Fence> fence;
  HANDLE fenceEvent = nullptr;
  UINT64 fenceValue = 0;
  UINT64 lastSignaled = 0;
  ComPtr<ID3D12Resource> backbuffers[kBackBuffers];
  D3D12_CPU_DESCRIPTOR_HANDLE rtvHandles[kBackBuffers]{};
  D3D12_RESOURCE_STATES bbState[kBackBuffers]{};
  int width = 0;
  int height = 0;

  Dx12Host() = default;
  ~Dx12Host() { shutdown(); }

  void waitValue(UINT64 v) {
    if (!fence || v == 0) return;
    if (fence->GetCompletedValue() < v) {
      if (SUCCEEDED(fence->SetEventOnCompletion(v, fenceEvent))) WaitForSingleObject(fenceEvent, 10000);
    }
  }
  void waitIdle() { waitValue(lastSignaled); }

  void pollGpuErrors() {
    std::vector<std::string> messages;
    const std::size_t count = drainGpuErrors(infoQueue.Get(), messages);
    for (const std::string& line : messages) {
      studioLog(LogLevel::Error, line);
      std::fprintf(stderr, "%s\n", line.c_str());
    }
    if (count > 0) {
      std::fflush(stderr);
      gpuErrorCount += count;
    }
  }

  void createRenderTargets() {
    const UINT inc = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_CPU_DESCRIPTOR_HANDLE h = rtvHeap->GetCPUDescriptorHandleForHeapStart();
    for (int i = 0; i < kBackBuffers; ++i) {
      if (FAILED(swap->GetBuffer((UINT)i, IID_PPV_ARGS(backbuffers[i].ReleaseAndGetAddressOf())))) return;
      rtvHandles[i] = h;
      device->CreateRenderTargetView(backbuffers[i].Get(), nullptr, rtvHandles[i]);
      bbState[i] = D3D12_RESOURCE_STATE_COMMON;
      h.ptr += inc;
    }
  }
  void releaseRenderTargets() {
    for (int i = 0; i < kBackBuffers; ++i) backbuffers[i].Reset();
  }

  bool init(HWND hwnd, int w, int h, const GpuDeviceOptions& gpuOptions, std::string& err) {
    width = w;
    height = h;
    GpuDevice gpu;
    if (!createGpuDevice(gpuOptions, gpu, err)) return false;
    ComPtr<IDXGIFactory4> factory = gpu.factory;
    device = gpu.device;
    infoQueue = gpu.infoQueue;
    adapterName = gpu.adapterName;
    debugLayerActive = gpu.debugLayerActive;
    gpuErrorCount = 0;
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    qd.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(queue.GetAddressOf())))) { err = "CreateCommandQueue failed"; return false; }

    D3D12_DESCRIPTOR_HEAP_DESC rtvHd{};
    rtvHd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvHd.NumDescriptors = kBackBuffers;
    if (FAILED(device->CreateDescriptorHeap(&rtvHd, IID_PPV_ARGS(rtvHeap.GetAddressOf())))) { err = "Create RTV heap failed"; return false; }

    D3D12_DESCRIPTOR_HEAP_DESC srvHd{};
    srvHd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvHd.NumDescriptors = kSrvHeapSize;
    srvHd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(device->CreateDescriptorHeap(&srvHd, IID_PPV_ARGS(srvHeap.GetAddressOf())))) { err = "Create SRV heap failed"; return false; }
    srvAlloc.create(device.Get(), srvHeap.Get());

    if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(alloc.GetAddressOf())))) { err = "CreateCommandAllocator failed"; return false; }
    if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(cmd.GetAddressOf())))) { err = "CreateCommandList failed"; return false; }
    cmd->Close();

    if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.GetAddressOf())))) { err = "CreateFence failed"; return false; }
    fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!fenceEvent) { err = "CreateEventW failed"; return false; }

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.BufferCount = kBackBuffers;
    sd.Width = (UINT)w;
    sd.Height = (UINT)h;
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
    sd.Scaling = DXGI_SCALING_STRETCH;
    sd.Stereo = FALSE;
    sd.Flags = 0;
    ComPtr<IDXGISwapChain1> sc1;
    if (FAILED(factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &sd, nullptr, nullptr, sc1.GetAddressOf()))) { err = "CreateSwapChainForHwnd failed"; return false; }
    if (FAILED(sc1.As(&swap))) { err = "QueryInterface IDXGISwapChain3 failed"; return false; }
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

    createRenderTargets();
    pollGpuErrors();
    return true;
  }

  void resize(UINT w, UINT h) {
    if (!swap || w == 0 || h == 0) return;
    if ((int)w == width && (int)h == height) return;
    waitIdle();
    releaseRenderTargets();
    const HRESULT hr = swap->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) {
      logf(LogLevel::Error, "ResizeBuffers failed (%s)", hrText(hr).c_str());
      return;
    }
    width = (int)w;
    height = (int)h;
    createRenderTargets();
  }

  void shutdown() {
    waitIdle();
    pollGpuErrors();
    releaseRenderTargets();
    if (fenceEvent) { CloseHandle(fenceEvent); fenceEvent = nullptr; }
    cmd.Reset();
    alloc.Reset();
    fence.Reset();
    rtvHeap.Reset();
    srvHeap.Reset();
    swap.Reset();
    queue.Reset();
    // Resource releases above can emit debug-layer messages; drain them before dropping the info queue.
    pollGpuErrors();
    infoQueue.Reset();
    device.Reset();
  }
};

static Dx12Host* g_dxPtr = nullptr;
static bool g_imguiWin32Ready = false;
static bool g_quitRequested = false;

static LRESULT WINAPI studioWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (g_imguiWin32Ready && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return TRUE;
  switch (msg) {
    case WM_SIZE:
      if (wp != SIZE_MINIMIZED && g_dxPtr && g_dxPtr->device) {
        g_dxPtr->resize((UINT)LOWORD(lp), (UINT)HIWORD(lp));
      }
      return 0;
    case WM_SYSCOMMAND:
      if ((wp & 0xfff0) == SC_KEYMENU) return 0;  // disable ALT application menu
      break;
    case WM_CLOSE:
      g_quitRequested = true;
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
    default:
      break;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

// ============================================================================
// Colors used by Studio UI (kept in one place so panels feel consistent)
// ============================================================================

static const ImVec4 kColPlay(0.13f, 0.50f, 0.24f, 1.0f);
static const ImVec4 kColPlayHover(0.17f, 0.60f, 0.30f, 1.0f);
static const ImVec4 kColStop(0.62f, 0.20f, 0.20f, 1.0f);
static const ImVec4 kColStopHover(0.74f, 0.25f, 0.25f, 1.0f);
static const ImVec4 kColAccent(0.24f, 0.48f, 0.88f, 1.0f);
static const ImVec4 kColAccentHover(0.30f, 0.56f, 0.96f, 1.0f);
static const ImVec4 kColOk(0.36f, 0.86f, 0.52f, 1.0f);
static const ImVec4 kColWarn(0.98f, 0.76f, 0.32f, 1.0f);
static const ImVec4 kColBad(1.0f, 0.42f, 0.42f, 1.0f);
static const ImVec4 kColMuted(0.58f, 0.61f, 0.66f, 1.0f);

// ============================================================================
// Studio state
// ============================================================================

struct FileEntry {
  std::string rel;
  std::string full;
  uint64_t size = 0;
};

// GPU texture loaded from a PNG file for the Studio content preview (cached per path + mtime).
struct CachedTexture {
  std::string path;
  uint64_t mtime = 0;
  int width = 0;
  int height = 0;
  ImTextureID texId = 0;
  D3D12_CPU_DESCRIPTOR_HANDLE srvCpu{};
  D3D12_GPU_DESCRIPTOR_HANDLE srvGpu{};
  Microsoft::WRL::ComPtr<ID3D12Resource> resource;
};

// Sprint 34: viewport transform gizmo modes (Move / Rotate / Scale while stopped).
enum class GizmoMode : int { Move = 0, Rotate = 1, Scale = 2 };

static constexpr int kGizmoNoHandle = -1;
static constexpr int kGizmoRingSegments = 48;
static constexpr float kGizmoAxisHitPx = 9.0f;
static constexpr float kGizmoScaleMin = 0.01f;
static constexpr float kGizmoScaleMax = 200.0f;
static constexpr float kGizmoRingRadiusScale = 0.95f;
static constexpr float kGizmoLabelTopPad = 48.0f;  // keep the gizmo label clear of the top-center mode bar
static constexpr float kGizmoPi = 3.14159265358979323846f;
static constexpr float kGizmoTwoPi = 2.0f * kGizmoPi;

// Wraps an angle in degrees to [-180, 180) (matches the inspector's yawDeg slider range).
static float wrapDegrees180(const float deg) {
  float w = std::fmod(deg + 180.0f, 360.0f);
  if (w < 0.0f) w += 360.0f;
  return w - 180.0f;
}

// Wraps an angle difference in radians to [-pi, pi).
static float wrapRadiansPi(const float rad) {
  float w = std::fmod(rad + kGizmoPi, kGizmoTwoPi);
  if (w < 0.0f) w += kGizmoTwoPi;
  return w - kGizmoPi;
}

struct StudioState {
  // ---- scene / simulation
  std::string scenePath;   // absolute path of the open scene
  SceneDef sceneDef;
  Game game;
  int selected = -1;       // index into sceneDef.entities
  bool dirty = false;
  uint64_t sceneMtime = 0;
  char sceneNameBuf[128]{};

  // ---- playback (Unity style Play / Pause / Step)
  int playMode = 0;        // 0 = stopped, 1 = playing, 2 = paused
  bool stepOnce = false;
  bool transitionDeferredLogged = false;  // logged once while a flow.nextScene request waits for Save
  int controlIdx = 0;      // 0 = manual, 1 = greedy, 2 = idle, 3 = wander
  const char* controlName() const {
    static const char* names[4] = {"manual", "greedy", "idle", "wander"};
    return names[controlIdx < 0 || controlIdx > 3 ? 0 : controlIdx];
  }
  Bot bot;

  // ---- Sprint 2: input recording / replay, gamepad, collider overlay
  bool recording = false;
  std::vector<InputState> recordFrames;  // inputs captured while recording
  bool hasReplay = false;
  std::vector<InputState> replayFrames;  // recorded or loaded input script
  int replayFrame = 0;                   // next frame index to apply / current scrub position
  bool useReplayInput = false;           // drive the simulation from replayFrames instead of manual/bot
  bool showColliders = true;             // viewport wireframe overlay for Jolt colliders / triggers
  bool showHud = true;                   // HUD preview over the viewport (same 2D pass as the runtime)
  bool showDebugOverlay = false;         // FPS / player pos / sim counters overlay (same 2D pass as runtime F3)
  double fpsSmooth = 60.0;
  FrameStats lastGpuStats;               // Sprint 21b: GPU timestamps of the last completed frame
  bool hasLastGpuStats = false;
  Localization loc;                      // active locale table (locales/<lang>.json)
  AudioEngine audio;                     // XAudio2 playback for Studio play mode (silent if no device)
  bool audioReady = false;
  size_t soundCursor = 0;
  float volMaster = 1.0f;
  float volBgm = 1.0f;
  float volSfx = 1.0f;
  Settings settings;                     // settings.json (volumes / language / key bindings)
  bool prevResetKey = false;
  // change review tab (read-only git status / diff --stat / recent commits)
  bool reviewDirty = true;
  std::string reviewText;
  InputState lastInput;
  GamepadState pad;
  bool prevPadStart = false;

  // ---- editor camera (orbit)
  float camYaw = 0.72f;
  float camPitch = 0.62f;
  float camDist = 26.0f;
  Vec3 camPivot{0.0f, 1.0f, 0.0f};

  // ---- Sprint 34: viewport transform gizmo state (default stays Move)
  GizmoMode gizmoMode = GizmoMode::Move;
  int gizmoDragHandle = kGizmoNoHandle;  // dragging handle: Move/Scale 0=X 1=Y 2=Z, Rotate 1=Y ring
  int gizmoDragEntity = -1;              // selected entity index when the drag started
  float gizmoDragAngle = 0.0f;           // last pointer angle around the Y ring (radians)
  float gizmoDragAlong = 0.0f;           // accumulated screen pixels along the dragged scale axis
  Vec3 gizmoDragStartPos{0.0f, 0.0f, 0.0f};   // transform captured when the drag started (restored on cancel)
  Vec3 gizmoDragStartScale{1.0f, 1.0f, 1.0f};
  float gizmoDragStartYawDeg = 0.0f;

  // ---- hierarchy
  char hierFilter[64]{};

  // ---- viewport texture
  ImTextureID viewportTex = 0;

  // ---- content browser
  int contentCat = 0;
  int contentSel = -1;
  bool contentDirty = true;
  std::vector<FileEntry> contentFiles;
  std::string previewText;
  uint64_t previewMtime = 0;
  std::vector<CachedTexture> textures;  // PNG previews (see loadTextureCached)

  // ---- playtest hub
  int ptBotIdx = 0;
  int ptFrames = 3600;
  bool ptHasReport = false;
  bool ptPassed = false;
  Json ptReport;
  std::string ptSummary;
  std::string ptReportPath;

  // ---- AI notes
  char noteText[1024]{};
  bool noteAttach = true;
  std::vector<Json> notes;

  // ---- misc
  bool showHelp = false;
  std::string windowTitle;
  int uiFrame = 0;
};

// ============================================================================
// Scene helpers
// ============================================================================

static std::string uniqueEntityId(const SceneDef& def, const std::string& base) {
  int n = 1;
  while (true) {
    const std::string cand = base + "_" + std::to_string(n);
    bool used = false;
    for (const EntityDef& e : def.entities) {
      if (e.id == cand) { used = true; break; }
    }
    if (!used) return cand;
    n++;
  }
}

static std::string relToRoot(const std::string& absPath) {
  std::error_code ec;
  fs::path rel = fs::relative(fs::path(absPath), fs::path(toWide(g_rootDir)), ec);
  if (ec || rel.empty()) return absPath;
  const std::string s = rel.generic_string();
  if (s.rfind("..", 0) == 0) return absPath;
  return s;
}

// Runs a command line and captures stdout+stderr (used by the read-only change review tab; git window is hidden).
static std::string runCommandCapture(const std::string& cmdLine) {
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE readPipe = nullptr;
  HANDLE writePipe = nullptr;
  if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) return "(CreatePipe failed)";
  SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  si.hStdOutput = writePipe;
  si.hStdError = writePipe;
  PROCESS_INFORMATION pi{};
  std::wstring wcmd = toWide(cmdLine);
  std::vector<wchar_t> buf(wcmd.begin(), wcmd.end());
  buf.push_back(L'\0');
  const BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  CloseHandle(writePipe);
  if (!ok) {
    CloseHandle(readPipe);
    return "(failed to run command)";
  }
  std::string out;
  char tmp[1024];
  DWORD n = 0;
  while (ReadFile(readPipe, tmp, sizeof(tmp), &n, nullptr) && n > 0) out.append(tmp, static_cast<size_t>(n));
  CloseHandle(readPipe);
  WaitForSingleObject(pi.hProcess, 5000);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return out;
}

static void applyStudioAudioConfig(StudioState& st) {
  st.audio.setConfig(st.sceneDef.audio);
  st.audio.setVolumes(st.volMaster, st.volBgm, st.volSfx);
}

static void appendStudioDebugLines(std::vector<std::string>& lines, const StudioState& st) {
  lines.clear();
  char buf[224];
  const Vec3 p = st.game.playerPos();
  std::snprintf(buf, sizeof(buf), "DEBUG Studio  FPS %5.1f  frame %d  t=%.2fs  playMode %d", st.fpsSmooth, st.game.frame,
                static_cast<double>(st.game.time), st.playMode);
  lines.push_back(buf);
  {
    const double frameMs = st.fpsSmooth > 0.01 ? 1000.0 / st.fpsSmooth : 0.0;
    const double gpuMs = (st.hasLastGpuStats && st.lastGpuStats.gpu.valid) ? static_cast<double>(st.lastGpuStats.gpu.totalMs) : 0.0;
    std::snprintf(buf, sizeof(buf), "frame %.2fms  gpu %.2fms  draws %u  tris %u", frameMs, gpuMs,
                  st.lastGpuStats.drawCalls, st.lastGpuStats.triangles);
    lines.push_back(buf);
  }
  std::snprintf(buf, sizeof(buf), "player pos (%.2f, %.2f, %.2f)", static_cast<double>(p.x), static_cast<double>(p.y),
                static_cast<double>(p.z));
  lines.push_back(buf);
  std::snprintf(buf, sizeof(buf), "vel (%.2f, %.2f, %.2f)  grounded %s", static_cast<double>(st.game.playerVel.x),
                static_cast<double>(st.game.playerVel.y), static_cast<double>(st.game.playerVel.z),
                st.game.playerGrounded ? "true" : "false");
  lines.push_back(buf);
  std::snprintf(buf, sizeof(buf), "orbs %d/%d  cleared %s  triggers %d  contacts %d  sounds %d", st.game.collected,
                st.game.totalOrbs, st.game.cleared ? "true" : "false", static_cast<int>(st.game.triggerEvents.size()),
                static_cast<int>(st.game.contactEvents.size()), static_cast<int>(st.game.soundEvents.size()));
  lines.push_back(buf);
  std::snprintf(buf, sizeof(buf), "camera %s  yaw %.0f  pitch %.0f  fov %.0f", st.game.scene.camera.mode.c_str(),
                static_cast<double>(st.game.cameraYaw() * 57.29578f), static_cast<double>(st.game.cameraPitch() * 57.29578f),
                static_cast<double>(st.game.camera.fovDeg));
  lines.push_back(buf);
  std::snprintf(buf, sizeof(buf), "audio voices %d  lang %s  control %s  replay %d/%d", st.audio.activeVoiceCount(),
                st.settings.language.c_str(), st.controlName(), st.replayFrame, static_cast<int>(st.replayFrames.size()));
  lines.push_back(buf);
}

static void applySceneEdit(StudioState& st) {
  st.game.load(st.sceneDef);
  st.soundCursor = 0;
  if (st.audioReady) {
    applyStudioAudioConfig(st);
    st.audio.stopBgm(0.2f);
    if (st.playMode == 1) st.audio.startBgm();
  }
  if (st.playMode == 1 && st.controlIdx != 0) {
    try {
      st.bot.init(st.controlName(), st.game.scene.seed);
    } catch (...) {
    }
  }
}

static void resetEditorCamera(StudioState& st) {
  st.camPivot = Vec3(0.0f, 1.0f, 0.0f);
  st.camYaw = 0.72f;
  st.camPitch = 0.62f;
  st.camDist = std::max(14.0f, st.sceneDef.arenaHalf * 1.9f);
}

static void selectEntityById(StudioState& st, const std::string& id) {
  st.selected = -1;
  for (int i = 0; i < (int)st.sceneDef.entities.size(); ++i) {
    if (st.sceneDef.entities[i].id == id) { st.selected = i; break; }
  }
}

// Loads (or reloads) a scene file. If keepView is true, the editor camera and selection are preserved when possible.
static bool openSceneFile(StudioState& st, const std::string& path, bool keepView, std::string& errOut) {
  try {
    SceneDef def = loadScene(path);
    const std::string prevSelected = (st.selected >= 0 && st.selected < (int)st.sceneDef.entities.size())
                                         ? st.sceneDef.entities[st.selected].id
                                         : std::string("player");
    st.scenePath = path;
    st.sceneDef = def;
    st.game.load(st.sceneDef);
    std::snprintf(st.sceneNameBuf, sizeof(st.sceneNameBuf), "%s", st.sceneDef.name.c_str());
    st.dirty = false;
    st.sceneMtime = fileMtime(path);
    st.playMode = 0;
    st.stepOnce = false;
    st.recording = false;
    st.recordFrames.clear();
    st.hasReplay = false;
    st.replayFrames.clear();
    st.replayFrame = 0;
    st.useReplayInput = false;
    st.soundCursor = 0;
    if (st.audioReady) {
      applyStudioAudioConfig(st);
      st.audio.stopBgm(0.15f);
    }
    st.ptHasReport = false;
    st.ptReport = Json();
    st.ptSummary.clear();
    selectEntityById(st, prevSelected);
    if (st.selected < 0) selectEntityById(st, "player");
    if (!keepView) resetEditorCamera(st);
    return true;
  } catch (const std::exception& e) {
    errOut = e.what();
    return false;
  }
}

static bool saveSceneFile(StudioState& st) {
  try {
    // Keep the scene name buffer in sync before writing.
    if (st.sceneNameBuf[0] != '\0') st.sceneDef.name = st.sceneNameBuf;
    saveScene(st.sceneDef, st.scenePath);
    st.sceneMtime = fileMtime(st.scenePath);
    st.dirty = false;
    logf(LogLevel::Success, "シーンを保存しました: %s", relToRoot(st.scenePath).c_str());
    return true;
  } catch (const std::exception& e) {
    logf(LogLevel::Error, "シーン保存に失敗: %s", e.what());
    return false;
  }
}

static void loadNotes(StudioState& st) {
  st.notes.clear();
  const std::string p = pathInRoot("ai_notes.json");
  if (!fileExists(p)) return;
  try {
    Json j = Json::parseFile(p);
    if (j.has("notes") && j.at("notes").isArray()) st.notes = j.at("notes").arrayValue;
  } catch (const std::exception& e) {
    logf(LogLevel::Warning, "ai_notes.json を読めませんでした: %s", e.what());
  }
}

static bool saveNotesFile(const StudioState& st) {
  try {
    Json root = Json::makeObject();
    Json arr = Json::makeArray();
    for (const Json& n : st.notes) arr.push(n);
    root.set("notes", arr);
    const std::string p = pathInRoot("ai_notes.json");
    std::ofstream f(fs::path(p), std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f << root.dump(2) << "\n";
    return true;
  } catch (...) {
    return false;
  }
}

// ============================================================================
// UI: menu bar + toolbar + status bar
// ============================================================================

static const ImGuiWindowFlags kPanelFlags =
    ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;

static void applyReplayToFrame(StudioState& st, int targetFrame) {
  targetFrame = std::clamp(targetFrame, 0, (int)st.replayFrames.size());
  st.game.load(st.sceneDef);
  for (int i = 0; i < targetFrame; ++i) {
    const InputState in = st.replayFrames[i];
    st.lastInput = in;
    st.game.step(in, kFixedDt);
  }
  st.replayFrame = targetFrame;
  st.recording = false;
  st.stepOnce = false;
  st.soundCursor = st.game.soundEvents.size();  // do not replay every cue while scrubbing
  if (st.audioReady) st.audio.stopBgm(0.15f);
  st.playMode = 2;  // pause on the scrubbed frame (game camera)
}

static void togglePlayStop(StudioState& st) {
  if (st.playMode == 0) {
    st.game.load(st.sceneDef);
    st.soundCursor = 0;
    st.playMode = 1;
    st.stepOnce = false;
    if (st.audioReady) st.audio.startBgm();
    if (st.useReplayInput && st.hasReplay) {
      st.replayFrame = 0;
      logf(LogLevel::Info, "再生開始 (操作: リプレイ %d フレーム)", (int)st.replayFrames.size());
    } else if (st.controlIdx != 0) {
      try {
        st.bot.init(st.controlName(), st.game.scene.seed);
        logf(LogLevel::Info, "再生開始 (操作: ボット %s)", st.controlName());
      } catch (const std::exception& e) {
        st.controlIdx = 0;
        logf(LogLevel::Error, "ボット初期化に失敗: %s", e.what());
      }
    } else {
      studioLog(LogLevel::Info, "再生開始 (操作: 手動 — ビューポート上で WASD / 矢印キー / Space / Q・E)");
    }
  } else {
    st.playMode = 0;
    st.stepOnce = false;
    st.game.load(st.sceneDef);
    st.soundCursor = 0;
    if (st.audioReady) st.audio.stopBgm(0.3f);
    studioLog(LogLevel::Info, "停止しました（シーンを初期状態に戻しました）");
  }
}

static void resetPlayback(StudioState& st) {
  st.game.load(st.sceneDef);
  st.replayFrame = 0;
  st.soundCursor = 0;
  if (st.recording) st.recordFrames.clear();
  if (st.playMode == 1 && st.controlIdx != 0 && !(st.useReplayInput && st.hasReplay)) {
    try {
      st.bot.init(st.controlName(), st.game.scene.seed);
    } catch (...) {
    }
  }
  studioLog(LogLevel::Info, "シミュレーションをリセットしました");
}

// Project root used to resolve flow.nextScene fallbacks: parent of a "scenes" directory, otherwise g_rootDir.
// Keep in sync with main.cpp sceneProjectRoot / validate.cpp / mcp_server rootDirForScene.
static std::string sceneProjectRoot(const std::string& scenePath) {
  std::error_code ec;
  const fs::path sp(scenePath);
  if (sp.has_parent_path() && sp.parent_path().filename() == "scenes" && sp.parent_path().has_parent_path())
    return sp.parent_path().parent_path().string();
  return g_rootDir.empty() ? fs::current_path(ec).string() : g_rootDir;
}

// Resolves flow.nextScene: absolute paths as-is; relative paths try the current scene's directory first,
// then the project root. Returns an existing file path, or an empty string when nothing was found.
// nextScene comes from the scene JSON (UTF-8), while currentScenePath / projectRoot use the native narrow encoding.
static std::string resolveNextScenePath(const std::string& currentScenePath, const std::string& nextScene) {
  if (nextScene.empty()) return std::string();
  std::error_code ec;
  auto isFile = [&ec](const fs::path& p) { return fs::is_regular_file(p, ec); };
  const fs::path np(toWide(nextScene));
  if (np.is_absolute()) return isFile(np) ? np.string() : std::string();
  const fs::path cur(currentScenePath);
  if (cur.has_parent_path()) {
    const fs::path p = cur.parent_path() / np;
    if (isFile(p)) return p.string();
  }
  const std::string root = sceneProjectRoot(currentScenePath);
  if (!root.empty()) {
    const fs::path p = fs::path(root) / np;
    if (isFile(p)) return p.string();
  }
  return std::string();
}

// Consumes a pending post-clear flow.nextScene request while Studio is playing. Unsaved edits defer the
// transition (same policy as external live reload) so they are never discarded silently; the request stays
// pending in Game and fires after Save. On success the next scene is loaded into a temporary Game first and
// then swapped in, keeping playMode (and bot/replay/audio state) consistent.
static void handleSceneTransitionRequest(StudioState& st) {
  if (st.dirty) {
    if (st.game.sceneTransitionPending()) {
      if (!st.transitionDeferredLogged) {
        st.transitionDeferredLogged = true;
        studioLog(LogLevel::Warning, "シーン遷移リクエストがありますが未保存の編集があるため保留します（保存すると遷移します）");
      }
    } else {
      st.transitionDeferredLogged = false;
    }
    return;
  }
  st.transitionDeferredLogged = false;
  if (!st.game.takeSceneTransitionRequest()) return;
  const std::string oldName = st.game.scene.name;
  const std::string nextRef = st.game.scene.nextScene;
  std::string resolved;
  try {
    resolved = resolveNextScenePath(st.scenePath, nextRef);
  } catch (const std::exception& e) {
    logf(LogLevel::Error, "シーン遷移に失敗しました（現在のシーンに留まります）: %s", e.what());
    return;
  }
  if (resolved.empty()) {
    logf(LogLevel::Warning, "シーン遷移: nextScene が見つかりません: '%s'（現在のシーンに留まります）", nextRef.c_str());
    return;
  }
  try {
    const SceneDef nextDef = loadScene(resolved);
    Game nextGame;
    nextGame.load(nextDef);
    const std::string nextName = nextDef.name;
    const float nextBgmFade = nextDef.audio.bgm.fade;
    st.scenePath = resolved;
    st.sceneDef = nextDef;
    st.game = std::move(nextGame);
    std::snprintf(st.sceneNameBuf, sizeof(st.sceneNameBuf), "%s", st.sceneDef.name.c_str());
    st.dirty = false;
    st.sceneMtime = fileMtime(resolved);
    resetEditorCamera(st);
    selectEntityById(st, "player");
    if (st.selected < 0) st.selected = -1;
    // Recording / replay scripts belong to the old scene; stop them and keep playing the new scene.
    st.recording = false;
    st.recordFrames.clear();
    st.hasReplay = false;
    st.replayFrames.clear();
    st.replayFrame = 0;
    st.useReplayInput = false;
    st.soundCursor = 0;
    st.ptHasReport = false;
    st.ptReport = Json();
    st.ptSummary.clear();
    if (st.audioReady) {
      applyStudioAudioConfig(st);
      st.audio.stopBgm(nextBgmFade);
      st.audio.startBgm();
    }
    if (st.controlIdx != 0) {
      try {
        st.bot.init(st.controlName(), st.game.scene.seed);
      } catch (...) {
      }
    }
    st.contentDirty = true;
    logf(LogLevel::Success, "シーン遷移: %s -> %s (%s)", oldName.c_str(), nextName.c_str(), relToRoot(resolved).c_str());
  } catch (const std::exception& e) {
    logf(LogLevel::Error, "シーン遷移に失敗しました（現在のシーンに留まります）: %s", e.what());
  }
}

static void drawMenuBar(StudioState& st) {
  if (!ImGui::BeginMainMenuBar()) return;
  if (ImGui::BeginMenu("ファイル")) {
    if (ImGui::MenuItem("シーンを保存", "Ctrl+S", false, true)) {
      if (saveSceneFile(st)) st.contentDirty = true;
    }
    if (ImGui::MenuItem("シーンを再読込（未保存の変更を破棄）")) {
      std::string err;
      if (openSceneFile(st, st.scenePath, false, err)) studioLog(LogLevel::Info, "シーンを再読込しました");
      else logf(LogLevel::Error, "シーン再読込に失敗: %s", err.c_str());
    }
    ImGui::Separator();
    if (ImGui::MenuItem("終了")) g_quitRequested = true;
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("編集")) {
    if (ImGui::MenuItem("選択を解除", nullptr, false, st.selected >= 0)) st.selected = -1;
    const bool canDelete = st.selected >= 0 && st.selected < (int)st.sceneDef.entities.size() &&
                           st.sceneDef.entities[st.selected].id != "player";
    if (ImGui::MenuItem("選択中のエンティティを削除", nullptr, false, canDelete)) {
      const std::string id = st.sceneDef.entities[st.selected].id;
      st.sceneDef.entities.erase(st.sceneDef.entities.begin() + st.selected);
      st.selected = -1;
      applySceneEdit(st);
      st.dirty = true;
      st.contentDirty = true;
      logf(LogLevel::Info, "エンティティ '%s' を削除しました", id.c_str());
    }
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("ヘルプ")) {
    if (ImGui::MenuItem("操作説明")) st.showHelp = true;
    ImGui::EndMenu();
  }
  // Right-aligned app name.
  const char* appName = "AIEngine Studio  v0.1";
  const float tw = ImGui::CalcTextSize(appName).x;
  ImGui::SameLine(ImGui::GetWindowWidth() - tw - UI(16));
  ImGui::TextColored(kColMuted, "%s", appName);
  ImGui::EndMainMenuBar();
}

static void drawToolbar(StudioState& st, float y, float width, float height) {
  ImGui::SetNextWindowPos(ImVec2(0, y));
  ImGui::SetNextWindowSize(ImVec2(width, height));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(UI(8), UI(5)));
  ImGui::Begin("##toolbar", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(st.dirty ? kColWarn : kColMuted, "%s%s", st.sceneDef.name.c_str(), st.dirty ? " *" : "");
  ImGui::SameLine(UI(265));

  // Play / Stop
  const bool playing = st.playMode != 0;
  if (playing) {
    ImGui::PushStyleColor(ImGuiCol_Button, kColStop);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kColStopHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, kColStop);
  } else {
    ImGui::PushStyleColor(ImGuiCol_Button, kColPlay);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kColPlayHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, kColPlay);
  }
  if (ImGui::Button(playing ? "■ 停止" : "▶ 再生", ImVec2(UI(92), 0))) togglePlayStop(st);
  ImGui::PopStyleColor(3);
  ImGui::SameLine();

  // Pause / Resume
  ImGui::BeginDisabled(st.playMode == 0);
  if (ImGui::Button(st.playMode == 2 ? "▶ 再開" : "|| 一時停止", ImVec2(UI(102), 0))) {
    if (st.playMode == 2) {
      if (st.useReplayInput && st.hasReplay && st.replayFrame >= (int)st.replayFrames.size()) {
        applyReplayToFrame(st, 0);  // replay finished: restart from the first frame
      }
      st.playMode = 1;
      if (st.audioReady) st.audio.startBgm();
    } else {
      st.playMode = 2;
    }
    studioLog(LogLevel::Info, st.playMode == 2 ? "一時停止" : "再開");
  }
  ImGui::EndDisabled();
  ImGui::SameLine();

  // Step one frame (Unity style)
  ImGui::BeginDisabled(st.playMode != 2);
  if (ImGui::Button(">| 1コマ進む", ImVec2(UI(112), 0))) st.stepOnce = true;
  ImGui::EndDisabled();
  ImGui::SameLine();

  if (ImGui::Button("リセット", ImVec2(UI(84), 0))) resetPlayback(st);
  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("操作");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(UI(116));
  static const char* controlLabels[4] = {"手動", "ボット: greedy", "ボット: idle", "ボット: wander"};
  if (ImGui::Combo("##control", &st.controlIdx, controlLabels, 4)) {
    if (st.playMode == 1) {
      resetPlayback(st);
    }
    logf(LogLevel::Info, "操作を「%s」に変更しました", controlLabels[st.controlIdx]);
  }

  // Save button (right side) + dirty indicator
  const float saveW = UI(108);
  const float rightX = width - saveW - UI(14);
  if (rightX > ImGui::GetCursorPosX() + UI(8)) ImGui::SameLine(rightX);
  else ImGui::SameLine();
  ImGui::BeginDisabled(!st.dirty);
  if (ImGui::Button("保存 (Ctrl+S)", ImVec2(saveW, 0))) {
    if (saveSceneFile(st)) st.contentDirty = true;
  }
  ImGui::EndDisabled();
  if (st.dirty) {
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(kColWarn, "● 未保存");
  }
  ImGui::End();
  ImGui::PopStyleVar();
}

static void drawStatusBar(StudioState& st, float y, float width, float height) {
  ImGui::SetNextWindowPos(ImVec2(0, y));
  ImGui::SetNextWindowSize(ImVec2(width, height));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(UI(10), UI(4)));
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.075f, 0.08f, 0.095f, 1.0f));
  ImGui::Begin("##statusbar", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
  const char* modeTxt = st.playMode == 0 ? "停止中" : (st.playMode == 1 ? "再生中" : "一時停止中");
  const ImVec4 modeCol = st.playMode == 0 ? kColMuted : (st.playMode == 1 ? kColOk : kColWarn);
  ImGui::TextColored(modeCol, "● %s", modeTxt);
  ImGui::SameLine(0, UI(18));
  ImGui::Text("フレーム %d  (%.2fs)", st.game.frame, st.game.time);
  if (st.recording) {
    ImGui::SameLine(0, UI(12));
    ImGui::TextColored(kColBad, "● 録画中 (%d)", (int)st.recordFrames.size());
  }
  if (st.useReplayInput && st.hasReplay) {
    ImGui::SameLine(0, UI(12));
    ImGui::TextColored(kColAccent, "リプレイ %d / %d", st.replayFrame, (int)st.replayFrames.size());
  }
  ImGui::SameLine(0, UI(18));
  ImGui::Text("収集 %d / %d", st.game.collected, st.game.totalOrbs);
  if (st.game.cleared) {
    ImGui::SameLine(0, UI(12));
    ImGui::TextColored(kColOk, "[クリア]");
  }
  ImGui::SameLine(0, UI(18));
  const std::string selTxt = (st.selected >= 0 && st.selected < (int)st.sceneDef.entities.size())
                                 ? st.sceneDef.entities[st.selected].id
                                 : std::string("なし");
  ImGui::Text("選択: %s", selTxt.c_str());
  ImGui::SameLine(0, UI(18));
  ImGui::TextColored(kColMuted, "AIEngine Studio 0.1 | D3D12 | 右ドラッグ回転 / ホイールズーム");
  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();
}

// ============================================================================
// UI: Hierarchy (left)
// ============================================================================

static void drawHierarchy(StudioState& st, const ImVec2& pos, const ImVec2& size) {
  ImGui::SetNextWindowPos(pos);
  ImGui::SetNextWindowSize(size);
  ImGui::Begin("ヒエラルキー", nullptr, kPanelFlags);

  ImGui::SetNextItemWidth(-1.0f);
  ImGui::InputTextWithHint("##hierFilter", "エンティティを検索...", st.hierFilter, sizeof(st.hierFilter));
  if (ImGui::SmallButton("+ 追加")) {
    EntityDef e;
    e.id = uniqueEntityId(st.sceneDef, "entity");
    e.mesh = MeshKind::Cube;
    e.pos = Vec3(0.0f, 1.0f, 0.0f);
    e.scale = Vec3(1.0f, 1.0f, 1.0f);
    e.color = Vec3(0.85f, 0.55f, 0.25f);
    e.emissive = Vec3(0.05f, 0.03f, 0.01f);
    st.sceneDef.entities.push_back(e);
    st.selected = (int)st.sceneDef.entities.size() - 1;
    applySceneEdit(st);
    st.dirty = true;
    st.contentDirty = true;
    logf(LogLevel::Info, "エンティティ '%s' を追加しました", e.id.c_str());
  }
  ImGui::SameLine();
  ImGui::BeginDisabled(st.selected < 0 || st.selected >= (int)st.sceneDef.entities.size());
  if (ImGui::SmallButton("複製")) {
    EntityDef copy = st.sceneDef.entities[st.selected];
    copy.id = uniqueEntityId(st.sceneDef, copy.id);
    copy.pos.x += 1.0f;
    st.sceneDef.entities.push_back(copy);
    st.selected = (int)st.sceneDef.entities.size() - 1;
    applySceneEdit(st);
    st.dirty = true;
    st.contentDirty = true;
    logf(LogLevel::Info, "エンティティ '%s' を複製しました", copy.id.c_str());
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  const bool canDelete = st.selected >= 0 && st.selected < (int)st.sceneDef.entities.size() &&
                         st.sceneDef.entities[st.selected].id != "player";
  ImGui::BeginDisabled(!canDelete);
  if (ImGui::SmallButton("削除")) {
    const std::string id = st.sceneDef.entities[st.selected].id;
    st.sceneDef.entities.erase(st.sceneDef.entities.begin() + st.selected);
    st.selected = -1;
    applySceneEdit(st);
    st.dirty = true;
    st.contentDirty = true;
    logf(LogLevel::Info, "エンティティ '%s' を削除しました", id.c_str());
  }
  ImGui::EndDisabled();
  ImGui::Separator();

  // Filter (ASCII case-insensitive substring).
  auto matches = [&](const std::string& id) {
    if (st.hierFilter[0] == '\0') return true;
    std::string a = id, b = st.hierFilter;
    for (char& c : a) c = (char)std::tolower((unsigned char)c);
    for (char& c : b) c = (char)std::tolower((unsigned char)c);
    return a.find(b) != std::string::npos;
  };

  ImGui::BeginChild("##hierList", ImVec2(0, 0), ImGuiChildFlags_None);
  int shown = 0;
  for (int i = 0; i < (int)st.sceneDef.entities.size(); ++i) {
    const EntityDef& e = st.sceneDef.entities[i];
    if (!matches(e.id)) continue;
    shown++;
    ImGui::PushID(i);
    const bool isPlayer = (e.id == "player");
    const char* icon = isPlayer ? "[P]" : (e.collectible ? "[C]" : (e.dynamic ? "[D]" : (e.grid ? "---" : "[ ]")));
    const char* meshShort = e.mesh == MeshKind::Sphere ? "球" : (e.mesh == MeshKind::Cube ? "箱" : (e.mesh == MeshKind::Plane ? "面" : "結晶"));
    // Color swatch (clickable to select as well).
    ImGui::ColorButton("##sw", ImVec4(e.color.x, e.color.y, e.color.z, 1.0f),
                       ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop | ImGuiColorEditFlags_NoPicker |
                           ImGuiColorEditFlags_NoAlpha,
                       ImVec2(UI(14), UI(14)));
    if (ImGui::IsItemClicked()) st.selected = i;
    ImGui::SameLine();
    const std::string label = std::string(icon) + " " + e.id + "  (" + meshShort + ")";
    if (ImGui::Selectable(label.c_str(), st.selected == i, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(0, UI(18)))) {
      st.selected = i;
      if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        st.camPivot = e.pos;
        st.camDist = std::min(st.camDist, 14.0f);
        logf(LogLevel::Info, "'%s' にエディタカメラをフォーカスしました", e.id.c_str());
      }
    }
    ImGui::PopID();
  }
  if (shown == 0) ImGui::TextDisabled("一致するエンティティがありません");
  ImGui::EndChild();
  ImGui::End();
}

// ============================================================================
// UI: Viewport (center)
// ============================================================================

// Projects collider / trigger / player wireframes with the active camera (same RH look-at + perspective as SceneGpu)
// and draws them over the viewport image with ImGui's draw list. No GPU pipeline changes needed.
static void drawColliderOverlay(StudioState& st, ImDrawList* dl, const CameraState& cam, const ImVec2& origin, float w,
                                float h, float aspect) {
  using namespace DirectX;
  const XMMATRIX view = XMMatrixLookAtRH(XMVectorSet(cam.eye.x, cam.eye.y, cam.eye.z, 1.0f),
                                         XMVectorSet(cam.target.x, cam.target.y, cam.target.z, 1.0f),
                                         XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
  const XMMATRIX proj = XMMatrixPerspectiveFovRH(XMConvertToRadians(cam.fovDeg), aspect, 0.1f, 250.0f);
  const float thickness = std::max(1.0f, 1.4f * g_uiScale);
  auto seg = [&](const Vec3& pa, const Vec3& pb, ImU32 col) {
    const XMFLOAT3 fa{pa.x, pa.y, pa.z};
    const XMFLOAT3 fb{pb.x, pb.y, pb.z};
    XMFLOAT3 a{};
    XMFLOAT3 b{};
    XMStoreFloat3(&a, XMVector3TransformCoord(XMLoadFloat3(&fa), view));
    XMStoreFloat3(&b, XMVector3TransformCoord(XMLoadFloat3(&fb), view));
    const float kNear = -0.15f;
    if (a.z > kNear && b.z > kNear) return;
    if (a.z > kNear) {
      const float t = (kNear - a.z) / (b.z - a.z);
      a.x += (b.x - a.x) * t;
      a.y += (b.y - a.y) * t;
      a.z = kNear;
    } else if (b.z > kNear) {
      const float t = (kNear - b.z) / (a.z - b.z);
      b.x += (a.x - b.x) * t;
      b.y += (a.y - b.y) * t;
      b.z = kNear;
    }
    auto toScreen = [&](const XMFLOAT3& v) {
      XMFLOAT3 n{};
      XMStoreFloat3(&n, XMVector3TransformCoord(XMLoadFloat3(&v), proj));
      return ImVec2(origin.x + (n.x * 0.5f + 0.5f) * w, origin.y + (1.0f - (n.y * 0.5f + 0.5f)) * h);
    };
    dl->AddLine(toScreen(a), toScreen(b), col, thickness);
  };
  auto wireBox = [&](const Vec3& c, const Vec3& he, ImU32 col) {
    Vec3 p[8];
    for (int i = 0; i < 8; ++i) {
      p[i] = Vec3(c.x + ((i & 1) ? he.x : -he.x), c.y + ((i & 2) ? he.y : -he.y), c.z + ((i & 4) ? he.z : -he.z));
    }
    static const int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3},
                                     {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (const auto& e : edges) seg(p[e[0]], p[e[1]], col);
  };
  auto wireSphere = [&](const Vec3& c, float r, ImU32 col) {
    constexpr int kSegs = 24;
    constexpr float kTau = 6.2831853f;
    for (int axis = 0; axis < 3; ++axis) {
      Vec3 prev{};
      for (int i = 0; i <= kSegs; ++i) {
        const float t = kTau * static_cast<float>(i) / static_cast<float>(kSegs);
        const float u = std::cos(t) * r;
        const float v = std::sin(t) * r;
        const Vec3 cur = axis == 0 ? Vec3(c.x, c.y + u, c.z + v)
                        : axis == 1 ? Vec3(c.x + u, c.y, c.z + v)
                                    : Vec3(c.x + u, c.y + v, c.z);
        if (i > 0) seg(prev, cur, col);
        prev = cur;
      }
    }
  };
  const ImU32 colSolid = IM_COL32(255, 196, 70, 230);    // static box (solid)
  const ImU32 colDynamic = IM_COL32(80, 220, 255, 230);  // dynamic sphere rigid body
  const ImU32 colTrigger = IM_COL32(235, 110, 255, 235); // trigger sphere
  const ImU32 colPlayer = IM_COL32(110, 250, 150, 235);  // player character sphere
  for (int i = 0; i < (int)st.game.entities.size(); ++i) {
    const Entity& e = st.game.entities[i];
    if (e.def.solid)
      wireBox(e.pos, Vec3(e.def.scale.x * 0.5f, e.def.scale.y * 0.5f, e.def.scale.z * 0.5f), colSolid);
    if (e.def.dynamic) wireSphere(e.pos, e.def.radius, colDynamic);
    if (e.def.trigger) wireSphere(e.pos, e.def.triggerRadius, colTrigger);
    if (i == st.game.playerIndex && !(st.playMode != 0 && st.game.scene.camera.mode == "firstPerson"))
      wireSphere(e.pos, st.game.scene.player.radius, colPlayer);
  }
}

// ============================================================================
// Viewport transform gizmo (Sprint 31 move / Sprint 34 move, rotate, scale)
// ============================================================================

static const char* const kGizmoModeLabels[3] = {"移動", "回転", "スケール"};
static const char* const kGizmoModeKeys[3] = {"W", "E", "R"};

struct GizmoModeBarLayout {
  ImVec2 barMin{};
  ImVec2 barMax{};
  ImVec2 btnMin[3]{};
  ImVec2 btnMax[3]{};
};

// Compact top-center selector geometry. Shared by the hit test in drawViewport (to keep double-click focus and
// drag starts from firing under the bar) and by drawGizmoModeBar.
static GizmoModeBarLayout computeGizmoModeBarLayout(const ImVec2& imgScreen, const float w) {
  GizmoModeBarLayout l{};
  const float padX = UI(9.0f);
  const float gap = UI(4.0f);
  const float barPad = UI(3.0f);
  const float btnH = ImGui::GetTextLineHeight() + UI(8.0f);
  float widths[3]{};
  float total = barPad * 2.0f + gap * 2.0f;
  for (int i = 0; i < 3; ++i) {
    widths[i] = ImGui::CalcTextSize(kGizmoModeLabels[i]).x + ImGui::CalcTextSize(kGizmoModeKeys[i]).x + padX * 2.0f +
                UI(10.0f);
    total += widths[i];
  }
  l.barMin = ImVec2(imgScreen.x + (w - total) * 0.5f, imgScreen.y + UI(8.0f));
  l.barMax = ImVec2(l.barMin.x + total, l.barMin.y + btnH + barPad * 2.0f);
  float bx = l.barMin.x + barPad;
  for (int i = 0; i < 3; ++i) {
    l.btnMin[i] = ImVec2(bx, l.barMin.y + barPad);
    l.btnMax[i] = ImVec2(bx + widths[i], l.barMin.y + barPad + btnH);
    bx += widths[i] + gap;
  }
  return l;
}

static void resetGizmoDrag(StudioState& st) {
  st.gizmoDragHandle = kGizmoNoHandle;
  st.gizmoDragEntity = -1;
}

// Cancels the active drag and restores the transform captured when it started (Escape / right-click / mode change).
// Edits are applied live during the drag, so cancelling has to put pos / scale / yawDeg back.
static void cancelGizmoDrag(StudioState& st) {
  if (st.gizmoDragHandle != kGizmoNoHandle && st.gizmoDragEntity == st.selected && st.selected >= 0 &&
      st.selected < static_cast<int>(st.sceneDef.entities.size())) {
    EntityDef& ed = st.sceneDef.entities[static_cast<size_t>(st.selected)];
    const Vec3& p0 = st.gizmoDragStartPos;
    const Vec3& s0 = st.gizmoDragStartScale;
    if (ed.pos.x != p0.x || ed.pos.y != p0.y || ed.pos.z != p0.z || ed.scale.x != s0.x || ed.scale.y != s0.y ||
        ed.scale.z != s0.z || ed.yawDeg != st.gizmoDragStartYawDeg) {
      ed.pos = p0;
      ed.scale = s0;
      ed.yawDeg = st.gizmoDragStartYawDeg;
      applySceneEdit(st);
      st.dirty = true;
      st.contentDirty = true;
    }
  }
  resetGizmoDrag(st);
}

// Squared distance from p to segment [a, b] in screen pixels (axis / ring handle hit tests).
static float segmentDistSq(const ImVec2& p, const ImVec2& a, const ImVec2& b) {
  const float sx = b.x - a.x;
  const float sy = b.y - a.y;
  const float len2 = sx * sx + sy * sy;
  if (len2 <= 1e-6f) {
    const float dx = p.x - a.x;
    const float dy = p.y - a.y;
    return dx * dx + dy * dy;
  }
  const float t = std::clamp(((p.x - a.x) * sx + (p.y - a.y) * sy) / len2, 0.0f, 1.0f);
  const float qx = a.x + sx * t - p.x;
  const float qy = a.y + sy * t - p.y;
  return qx * qx + qy * qy;
}

// Draws the mode selector and handles clicks / W, E, R shortcuts while the viewport is hovered.
static void drawGizmoModeBar(StudioState& st, ImDrawList* dl, const GizmoModeBarLayout& l, const bool viewportHovered) {
  ImGuiIO& io = ImGui::GetIO();
  const GizmoMode prevMode = st.gizmoMode;
  const float padX = UI(9.0f);
  auto inside = [&](const int i) {
    return viewportHovered && io.MousePos.x >= l.btnMin[i].x && io.MousePos.x <= l.btnMax[i].x &&
           io.MousePos.y >= l.btnMin[i].y && io.MousePos.y <= l.btnMax[i].y;
  };
  // Keyboard shortcuts W / E / R while the viewport is hovered (no text field, popup or modifier active).
  const bool popupOpen = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
  if (viewportHovered && !io.WantTextInput && !ImGui::IsAnyItemActive() && !popupOpen && !io.KeyCtrl && !io.KeyAlt &&
      !io.KeyShift && !io.KeySuper) {
    if (ImGui::IsKeyPressed(ImGuiKey_W, false)) st.gizmoMode = GizmoMode::Move;
    else if (ImGui::IsKeyPressed(ImGuiKey_E, false)) st.gizmoMode = GizmoMode::Rotate;
    else if (ImGui::IsKeyPressed(ImGuiKey_R, false)) st.gizmoMode = GizmoMode::Scale;
  }
  if (viewportHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    for (int i = 0; i < 3; ++i) {
      if (inside(i)) st.gizmoMode = static_cast<GizmoMode>(i);
    }
  }
  if (st.gizmoMode != prevMode) cancelGizmoDrag(st);

  dl->AddRectFilled(l.barMin, l.barMax, IM_COL32(10, 12, 16, 205), UI(4.0f));
  dl->AddRect(l.barMin, l.barMax, IM_COL32(255, 255, 255, 28), UI(4.0f));
  for (int i = 0; i < 3; ++i) {
    const bool activeMode = static_cast<int>(st.gizmoMode) == i;
    if (activeMode) {
      dl->AddRectFilled(l.btnMin[i], l.btnMax[i], IM_COL32(42, 110, 200, 255), UI(3.0f));
    } else if (inside(i)) {
      dl->AddRectFilled(l.btnMin[i], l.btnMax[i], IM_COL32(38, 44, 56, 235), UI(3.0f));
    }
    const float textY = l.btnMin[i].y + (l.btnMax[i].y - l.btnMin[i].y - ImGui::GetTextLineHeight()) * 0.5f;
    dl->AddText(ImVec2(l.btnMin[i].x + padX, textY),
                activeMode ? IM_COL32(255, 255, 255, 255) : IM_COL32(222, 228, 238, 255), kGizmoModeLabels[i]);
    const float keyW = ImGui::CalcTextSize(kGizmoModeKeys[i]).x;
    dl->AddText(ImVec2(l.btnMax[i].x - padX - keyW, textY),
                activeMode ? IM_COL32(210, 228, 255, 255) : IM_COL32(140, 150, 165, 255), kGizmoModeKeys[i]);
  }
}

// Gizmo for the selected entity in the stopped editor camera.
//   Move   : drag the X/Y/Z axis arrows to edit transform.pos.
//   Rotate : drag the Y ring around the entity to edit transform.yawDeg (the scene schema only has Y rotation).
//   Scale  : drag the X/Y/Z box handles to edit transform.scale on that world axis (kGizmoScaleMin..kGizmoScaleMax).
// Left-button release commits the drag; Escape / right-click cancels it and restores the drag-start transform.
// Selection changes, deselection and play mode reset the drag state.
static void drawGizmo(StudioState& st, ImDrawList* dl, const ImVec2& imgScreen, float w, float h, float aspect,
                      const bool hovered) {
  if (st.playMode != 0 || st.selected < 0 || st.selected >= static_cast<int>(st.sceneDef.entities.size())) {
    resetGizmoDrag(st);
    return;
  }
  if (st.gizmoDragEntity != st.selected) resetGizmoDrag(st);
  using namespace DirectX;
  CameraState cam;
  cam.eye = vadd(st.camPivot, Vec3(std::cos(st.camPitch) * std::sin(st.camYaw), std::sin(st.camPitch),
                                   std::cos(st.camPitch) * std::cos(st.camYaw)) * st.camDist);
  cam.target = st.camPivot;
  cam.fovDeg = 45.0f;
  const XMMATRIX view = XMMatrixLookAtRH(XMVectorSet(cam.eye.x, cam.eye.y, cam.eye.z, 1.0f),
                                         XMVectorSet(cam.target.x, cam.target.y, cam.target.z, 1.0f),
                                         XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
  const XMMATRIX proj = XMMatrixPerspectiveFovRH(XMConvertToRadians(cam.fovDeg), aspect, 0.1f, 250.0f);
  const XMMATRIX invViewProj = XMMatrixInverse(nullptr, view * proj);
  auto project = [&](const Vec3& p, ImVec2& out) -> bool {
    const XMFLOAT3 fp{p.x, p.y, p.z};
    XMFLOAT3 v{};
    XMStoreFloat3(&v, XMVector3TransformCoord(XMLoadFloat3(&fp), view));
    if (v.z > -0.15f) return false;
    XMFLOAT3 n{};
    XMStoreFloat3(&n, XMVector3TransformCoord(XMLoadFloat3(&v), proj));
    out = ImVec2(imgScreen.x + (n.x * 0.5f + 0.5f) * w, imgScreen.y + (1.0f - (n.y * 0.5f + 0.5f)) * h);
    return true;
  };
  // Intersects the mouse ray with the horizontal plane y = planeY (used by the Y rotation ring drag).
  auto pointerOnPlaneY = [&](const ImVec2& p, const float planeY, Vec3& out) -> bool {
    const float nx = (p.x - imgScreen.x) / w * 2.0f - 1.0f;
    const float ny = 1.0f - (p.y - imgScreen.y) / h * 2.0f;
    XMFLOAT3 a{};
    XMFLOAT3 b{};
    XMStoreFloat3(&a, XMVector3TransformCoord(XMVectorSet(nx, ny, 0.0f, 1.0f), invViewProj));
    XMStoreFloat3(&b, XMVector3TransformCoord(XMVectorSet(nx, ny, 1.0f, 1.0f), invViewProj));
    const float dy = b.y - a.y;
    if (std::fabs(dy) < 1e-6f) return false;
    const float t = (planeY - a.y) / dy;
    if (t <= 0.0f) return false;
    out = Vec3{a.x + (b.x - a.x) * t, planeY, a.z + (b.z - a.z) * t};
    return true;
  };

  EntityDef& ed = st.sceneDef.entities[static_cast<size_t>(st.selected)];
  const float axisLen = clampf(st.camDist * 0.10f, 0.4f, 2.5f);
  const Vec3 axes[3] = {Vec3(1.0f, 0.0f, 0.0f), Vec3(0.0f, 1.0f, 0.0f), Vec3(0.0f, 0.0f, 1.0f)};
  const ImU32 cols[3] = {IM_COL32(245, 80, 80, 255), IM_COL32(90, 225, 100, 255), IM_COL32(90, 150, 255, 255)};
  ImVec2 o{};
  if (!project(ed.pos, o)) {
    resetGizmoDrag(st);
    return;
  }
  ImGuiIO& io = ImGui::GetIO();
  const float thickness = std::max(2.0f, 2.2f * g_uiScale);
  const float hitPx = kGizmoAxisHitPx * g_uiScale;
  const float hitD2 = hitPx * hitPx;
  const bool rotateMode = st.gizmoMode == GizmoMode::Rotate;

  // Axis handles (Move / Scale): origin -> pos + axis * axisLen.
  ImVec2 ends[3]{};
  bool ok[3] = {false, false, false};
  if (!rotateMode) {
    for (int i = 0; i < 3; ++i) {
      ok[i] = project(
          Vec3{ed.pos.x + axes[i].x * axisLen, ed.pos.y + axes[i].y * axisLen, ed.pos.z + axes[i].z * axisLen},
          ends[i]);
    }
  }
  // Y rotation ring: horizontal circle around the entity, plus a knob on the camera-facing side.
  ImVec2 ring[kGizmoRingSegments]{};
  bool ringOk[kGizmoRingSegments] = {};
  ImVec2 knob{};
  bool knobOk = false;
  const float ringRadius = axisLen * kGizmoRingRadiusScale;
  if (rotateMode) {
    for (int i = 0; i < kGizmoRingSegments; ++i) {
      const float a = kGizmoTwoPi * static_cast<float>(i) / static_cast<float>(kGizmoRingSegments);
      ringOk[i] =
          project(Vec3{ed.pos.x + std::sin(a) * ringRadius, ed.pos.y, ed.pos.z + std::cos(a) * ringRadius}, ring[i]);
    }
    const float camDx = cam.eye.x - ed.pos.x;
    const float camDz = cam.eye.z - ed.pos.z;
    const float camLen = std::sqrt(camDx * camDx + camDz * camDz);
    if (camLen > 1e-4f) {
      knobOk = project(
          Vec3{ed.pos.x + camDx / camLen * ringRadius, ed.pos.y, ed.pos.z + camDz / camLen * ringRadius}, knob);
    }
  }

  auto pickAxis = [&]() -> int {
    int best = kGizmoNoHandle;
    float bestD2 = hitD2;
    for (int i = 0; i < 3; ++i) {
      if (!ok[i]) continue;
      const float d2 = segmentDistSq(io.MousePos, o, ends[i]);
      if (d2 < bestD2) {
        bestD2 = d2;
        best = i;
      }
    }
    return best;
  };
  auto pickRing = [&]() -> bool {
    for (int i = 0; i < kGizmoRingSegments; ++i) {
      const int j = (i + 1) % kGizmoRingSegments;
      if (ringOk[i] && ringOk[j] && segmentDistSq(io.MousePos, ring[i], ring[j]) <= hitD2) return true;
    }
    if (knobOk) {
      const float dx = io.MousePos.x - knob.x;
      const float dy = io.MousePos.y - knob.y;
      const float r = hitPx + UI(2.0f);
      if (dx * dx + dy * dy <= r * r) return true;
    }
    return false;
  };

  // Hit test under the cursor (hover highlight and click-to-drag).
  int hoverHandle = kGizmoNoHandle;
  if (st.gizmoDragHandle == kGizmoNoHandle) {
    if (rotateMode) {
      if (pickRing()) hoverHandle = 1;
    } else {
      hoverHandle = pickAxis();
    }
  }

  // Start dragging on left click over a handle; the click frame itself does not apply any movement.
  bool dragStarted = false;
  if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && st.gizmoDragHandle == kGizmoNoHandle &&
      hoverHandle != kGizmoNoHandle) {
    st.gizmoDragHandle = hoverHandle;
    st.gizmoDragEntity = st.selected;
    st.gizmoDragAlong = 0.0f;
    st.gizmoDragStartPos = ed.pos;
    st.gizmoDragStartScale = ed.scale;
    st.gizmoDragStartYawDeg = ed.yawDeg;
    dragStarted = true;
    if (rotateMode) {
      Vec3 hit{};
      if (pointerOnPlaneY(io.MousePos, ed.pos.y, hit)) {
        st.gizmoDragAngle = std::atan2(hit.x - ed.pos.x, hit.z - ed.pos.z);
      } else {
        resetGizmoDrag(st);
        dragStarted = false;
      }
    }
  }
  // Escape or right-click cancels the active drag and restores the pre-drag transform.
  if (st.gizmoDragHandle != kGizmoNoHandle &&
      (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
    cancelGizmoDrag(st);
  }

  // Apply the drag to sceneDef. applySceneEdit reloads the game copy so viewport and inspector update immediately.
  if (st.gizmoDragHandle != kGizmoNoHandle && !dragStarted && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    if (!rotateMode) {
      const int a = st.gizmoDragHandle;
      if (a >= 0 && a < 3 && ok[a]) {
        const float sx = ends[a].x - o.x;
        const float sy = ends[a].y - o.y;
        const float len = std::sqrt(sx * sx + sy * sy);
        if (len > 1.0f) {
          const float alongPx = (io.MouseDelta.x * sx + io.MouseDelta.y * sy) / len;
          if (st.gizmoMode == GizmoMode::Move) {
            // Move: screen delta along the projected axis converted to world units (axisLen spans len pixels).
            const float worldDelta = alongPx * axisLen / len;
            if (worldDelta != 0.0f) {
              ed.pos.x += axes[a].x * worldDelta;
              ed.pos.y += axes[a].y * worldDelta;
              ed.pos.z += axes[a].z * worldDelta;
              applySceneEdit(st);
              st.dirty = true;
              st.contentDirty = true;
            }
          } else if (alongPx != 0.0f) {
            // Scale: proportional to the drag-start scale. Dragging by the handle's projected length (len pixels)
            // multiplies that axis by (1 + alongPx / len): toward the tip grows, back toward the origin shrinks.
            st.gizmoDragAlong += alongPx;
            const float factor = 1.0f + st.gizmoDragAlong / len;
            const float startComp = a == 0 ? st.gizmoDragStartScale.x
                                           : (a == 1 ? st.gizmoDragStartScale.y : st.gizmoDragStartScale.z);
            const float next = clampf(startComp * factor, kGizmoScaleMin, kGizmoScaleMax);
            float* const comp = a == 0 ? &ed.scale.x : (a == 1 ? &ed.scale.y : &ed.scale.z);
            if (next != *comp) {
              *comp = next;
              applySceneEdit(st);
              st.dirty = true;
              st.contentDirty = true;
            }
          }
        }
      }
    } else {
      // Rotate: angle swept by the pointer around the entity on the horizontal plane through its origin.
      Vec3 hit{};
      if (pointerOnPlaneY(io.MousePos, ed.pos.y, hit)) {
        const float theta = std::atan2(hit.x - ed.pos.x, hit.z - ed.pos.z);
        const float delta = wrapRadiansPi(theta - st.gizmoDragAngle);
        st.gizmoDragAngle = theta;
        if (delta != 0.0f) {
          ed.yawDeg = wrapDegrees180(ed.yawDeg + XMConvertToDegrees(delta));
          applySceneEdit(st);
          st.dirty = true;
          st.contentDirty = true;
        }
      }
    }
  }
  if (st.gizmoDragHandle != kGizmoNoHandle && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) resetGizmoDrag(st);

  // Draw handles. The active (dragged) handle turns white; a hovered handle also gets the highlight.
  const int activeHandle = st.gizmoDragHandle != kGizmoNoHandle ? st.gizmoDragHandle : hoverHandle;
  if (!rotateMode) {
    const bool scaleMode = st.gizmoMode == GizmoMode::Scale;
    for (int i = 0; i < 3; ++i) {
      if (!ok[i]) continue;
      const ImU32 col = i == activeHandle ? IM_COL32(255, 255, 255, 255) : cols[i];
      dl->AddLine(o, ends[i], col, thickness);
      if (scaleMode) {
        // Box tips distinguish scale handles from the round move arrow tips.
        const float half = 4.5f * g_uiScale;
        const ImVec2 b0(ends[i].x - half, ends[i].y - half);
        const ImVec2 b1(ends[i].x + half, ends[i].y + half);
        dl->AddRectFilled(b0, b1, col, UI(1.0f));
        dl->AddRect(b0, b1, IM_COL32(10, 12, 16, 200), UI(1.0f));
      } else {
        dl->AddCircleFilled(ends[i], (i == activeHandle ? 6.0f : 5.0f) * g_uiScale, col);
      }
    }
  } else {
    const ImU32 ringCol = activeHandle == 1 ? IM_COL32(255, 255, 255, 255)
                                            : (hoverHandle == 1 ? IM_COL32(170, 255, 175, 255) : cols[1]);
    for (int i = 0; i < kGizmoRingSegments; ++i) {
      const int j = (i + 1) % kGizmoRingSegments;
      if (ringOk[i] && ringOk[j]) dl->AddLine(ring[i], ring[j], ringCol, thickness);
    }
    if (knobOk) {
      dl->AddCircleFilled(knob, 6.5f * g_uiScale, ringCol);
      dl->AddCircle(knob, 6.5f * g_uiScale, IM_COL32(10, 12, 16, 220), 0, 1.5f * g_uiScale);
    }
  }
  dl->AddCircleFilled(o, 3.0f * g_uiScale, IM_COL32(235, 240, 250, 235));

  // Label with live values (position, angle, scale), clamped inside the viewport below the mode bar.
  char label[160];
  if (st.gizmoMode == GizmoMode::Move) {
    std::snprintf(label, sizeof(label), "移動ギズモ: 軸を左ドラッグ  X %.2f  Y %.2f  Z %.2f",
                  static_cast<double>(ed.pos.x), static_cast<double>(ed.pos.y), static_cast<double>(ed.pos.z));
  } else if (rotateMode) {
    std::snprintf(label, sizeof(label), "Y回転 (yawDeg): %.1f°  — リングを左ドラッグ", static_cast<double>(ed.yawDeg));
  } else {
    std::snprintf(label, sizeof(label), "スケールギズモ: 四角を左ドラッグ  X %.2f  Y %.2f  Z %.2f",
                  static_cast<double>(ed.scale.x), static_cast<double>(ed.scale.y), static_cast<double>(ed.scale.z));
  }
  const ImVec2 labelSize = ImGui::CalcTextSize(label);
  const float labelPad = 13.0f * g_uiScale;  // 8px inset + 5px pill padding
  const float minLx = imgScreen.x + labelPad;
  const float maxLx = std::max(minLx, imgScreen.x + w - labelSize.x - labelPad);
  const float minLy = imgScreen.y + UI(kGizmoLabelTopPad);
  const float maxLy = std::max(minLy, imgScreen.y + h - labelSize.y - labelPad);
  const float lx = clampf(o.x + 12.0f * g_uiScale, minLx, maxLx);
  const float ly = clampf(o.y - labelSize.y - 8.0f * g_uiScale, minLy, maxLy);
  // Dark pill keeps the label readable over the ring / axis lines and bright meshes.
  dl->AddRectFilled(ImVec2(lx - UI(5.0f), ly - UI(2.0f)), ImVec2(lx + labelSize.x + UI(5.0f), ly + labelSize.y + UI(2.0f)),
                    IM_COL32(10, 12, 16, 175), UI(3.0f));
  dl->AddText(ImVec2(lx, ly), IM_COL32(232, 238, 248, 245), label);
}

static void drawViewport(StudioState& st, SceneGpu& sceneGpu, const ImVec2& pos, const ImVec2& size) {
  ImGui::SetNextWindowPos(pos);
  ImGui::SetNextWindowSize(size);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::Begin("ビューポート", nullptr, kPanelFlags);
  ImGui::PopStyleVar();

  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float aspect = (float)sceneGpu.width() / (float)sceneGpu.height();
  float w = avail.x;
  float h = w / aspect;
  if (h > avail.y) {
    h = avail.y;
    w = h * aspect;
  }
  w = std::max(w, 64.0f);
  h = std::max(h, 36.0f);
  const float offX = (avail.x - w) * 0.5f;
  const float offY = (avail.y - h) * 0.5f;

  // Backdrop behind the letterboxed image.
  const ImVec2 winPos = ImGui::GetWindowPos();
  const ImVec2 contentOrigin(winPos.x + ImGui::GetCursorPosX(), winPos.y + ImGui::GetCursorPosY());
  ImGui::GetWindowDrawList()->AddRectFilled(contentOrigin, ImVec2(contentOrigin.x + avail.x, contentOrigin.y + avail.y),
                                            IM_COL32(8, 9, 12, 255));

  ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + offX, ImGui::GetCursorPosY() + offY));
  const ImVec2 imgScreen = ImGui::GetCursorScreenPos();
  ImGui::Image(ImTextureRef(st.viewportTex), ImVec2(w, h));

  // Invisible interaction layer over the image.
  ImGui::SetCursorScreenPos(imgScreen);
  ImGui::InvisibleButton("##vp_input", ImVec2(w, h),
                         ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                             ImGuiButtonFlags_MouseButtonMiddle);
  const bool hovered = ImGui::IsItemHovered();
  const bool active = ImGui::IsItemActive();
  ImGuiIO& io = ImGui::GetIO();

  // Sprint 34: top-center gizmo mode bar (stopped with a selected entity). Its rect is computed before the camera
  // controls so double-click focus and gizmo drags ignore clicks that land on the bar; it is drawn after overlays.
  const bool hasGizmoTarget = st.playMode == 0 && st.selected >= 0 &&
                              st.selected < static_cast<int>(st.sceneDef.entities.size());
  GizmoModeBarLayout modeBar{};
  bool overModeBar = false;
  if (hasGizmoTarget) {
    modeBar = computeGizmoModeBarLayout(imgScreen, w);
    overModeBar = hovered && io.MousePos.x >= modeBar.barMin.x && io.MousePos.x <= modeBar.barMax.x &&
                  io.MousePos.y >= modeBar.barMin.y && io.MousePos.y <= modeBar.barMax.y;
  }

  // Editor camera controls only while simulation is stopped (like editing mode in UE/Unity).
  if (st.playMode == 0) {
    if (hovered || active) {
      if (ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
        st.camYaw -= io.MouseDelta.x * 0.006f;
        st.camPitch = clampf(st.camPitch + io.MouseDelta.y * 0.006f, 0.06f, 1.50f);
      }
      if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
        // Pan the pivot in camera space.
        const Vec3 eye = vadd(st.camPivot, Vec3(std::cos(st.camPitch) * std::sin(st.camYaw), std::sin(st.camPitch),
                                                 std::cos(st.camPitch) * std::cos(st.camYaw)) * st.camDist);
        const Vec3 fwd = vnorm(vsub(st.camPivot, eye));
        const Vec3 right = vnorm(vcross(fwd, Vec3(0, 1, 0)));
        const Vec3 up = vcross(right, fwd);
        const float k = st.camDist * 0.0017f;
        st.camPivot = vadd(st.camPivot, vadd(vmul(right, -io.MouseDelta.x * k), vmul(up, io.MouseDelta.y * k)));
      }
      if (hovered && io.MouseWheel != 0.0f) {
        st.camDist = clampf(st.camDist * std::pow(0.88f, io.MouseWheel), 2.5f, 95.0f);
      }
      if (hovered && !overModeBar && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && st.selected >= 0 &&
          st.selected < (int)st.sceneDef.entities.size()) {
        st.camPivot = st.sceneDef.entities[st.selected].pos;
        st.camDist = std::min(st.camDist, 12.0f);
      }
    }
  }

  // Overlay badges & hints (drawn over the image via the window draw list). Hidden while the HUD preview is on so
  // the viewport shows the same clean game frame as the runtime.
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float pad = UI(8);
  if (!st.showHud) {
  {
    const char* camLabel = st.playMode == 0 ? "エディタカメラ" : "ゲームカメラ";
    char ov[160];
    std::snprintf(ov, sizeof(ov), " %s  |  %d x %d ", camLabel, sceneGpu.width(), sceneGpu.height());
    const ImVec2 ts = ImGui::CalcTextSize(ov);
    const ImVec2 p0(imgScreen.x + pad, imgScreen.y + pad);
    const ImVec2 p1(p0.x + ts.x + UI(8), p0.y + ts.y + UI(6));
    dl->AddRectFilled(p0, p1, IM_COL32(10, 12, 16, 195), UI(3));
    dl->AddRect(p0, p1, IM_COL32(255, 255, 255, 22), UI(3));
    dl->AddText(ImVec2(p0.x + UI(4), p0.y + UI(3)), IM_COL32(225, 232, 242, 255), ov);
  }
  if (st.showColliders) {
    const char* legend = "コライダー: 黄=固体箱  水=動的球  紫=トリガー  緑=プレイヤー";
    const ImVec2 lts = ImGui::CalcTextSize(legend);
    const ImVec2 lp0(imgScreen.x + pad, imgScreen.y + pad + UI(30));
    dl->AddRectFilled(lp0, ImVec2(lp0.x + lts.x + UI(10), lp0.y + lts.y + UI(6)), IM_COL32(10, 12, 16, 165), UI(3));
    dl->AddText(ImVec2(lp0.x + UI(5), lp0.y + UI(3)), IM_COL32(215, 222, 235, 255), legend);
  }
  {
    const char* modeTxt = st.playMode == 0 ? "停止中" : (st.playMode == 1 ? "再生中" : "一時停止中");
    const ImU32 modeCol = st.playMode == 0 ? IM_COL32(200, 205, 215, 255)
                                           : (st.playMode == 1 ? IM_COL32(110, 240, 150, 255) : IM_COL32(255, 205, 100, 255));
    char ov[96];
    std::snprintf(ov, sizeof(ov), " %s ", modeTxt);
    const ImVec2 ts = ImGui::CalcTextSize(ov);
    const ImVec2 p1(imgScreen.x + w - pad, imgScreen.y + pad);
    const ImVec2 p0(p1.x - ts.x - UI(12), p1.y);
    dl->AddRectFilled(p0, ImVec2(p1.x, p0.y + ts.y + UI(6)), IM_COL32(10, 12, 16, 195), UI(3));
    dl->AddText(ImVec2(p0.x + UI(6), p0.y + UI(3)), modeCol, ov);
  }
  {
    // Bottom hint strip.
    const char* hint = "";
    if (st.playMode == 0)
      hint = "ギズモ: W=移動 / E=回転 / R=スケール (左ドラッグ)   右ドラッグ: 回転   中ドラッグ: 平行移動   ホイール: ズーム";
    else if (st.playMode == 2)
      hint = "一時停止中 — ツールバーの「1コマ進む」で 1 フレームずつ確認できます";
    else if (st.controlIdx == 0)
      hint = "手動操作: W A S D / 矢印キー: 移動   Space: ジャンプ   ※ テキスト入力中は操作できません";
    else
      hint = "ボットが自動プレイ中 — 停止すると結果を確認できます";
    const ImVec2 ts = ImGui::CalcTextSize(hint);
    const ImVec2 p0(imgScreen.x, imgScreen.y + h - ts.y - UI(14));
    dl->AddRectFilled(p0, ImVec2(imgScreen.x + w, imgScreen.y + h), IM_COL32(8, 10, 14, 170));
    dl->AddText(ImVec2(imgScreen.x + UI(10), p0.y + UI(6)), IM_COL32(215, 222, 235, 255), hint);
  }
  }
  if (st.showColliders) {
    CameraState cam;
    if (st.playMode != 0) {
      cam = st.game.camera;
    } else {
      cam.eye = vadd(st.camPivot, Vec3(std::cos(st.camPitch) * std::sin(st.camYaw), std::sin(st.camPitch),
                                       std::cos(st.camPitch) * std::cos(st.camYaw)) * st.camDist);
      cam.target = st.camPivot;
      cam.fovDeg = 45.0f;
    }
    drawColliderOverlay(st, dl, cam, imgScreen, w, h, aspect);
  }
  if (st.playMode != 0) {
    resetGizmoDrag(st);
  } else if (hasGizmoTarget) {
    drawGizmoModeBar(st, dl, modeBar, hovered);
    drawGizmo(st, dl, imgScreen, w, h, aspect, hovered && !overModeBar);
  } else {
    resetGizmoDrag(st);
  }
  ImGui::End();
}

// ============================================================================
// UI: Inspector (right)
// ============================================================================

static bool dragFloat3(const char* label, Vec3& v, float speed, float lo, float hi) {
  float arr[3] = {v.x, v.y, v.z};
  if (ImGui::DragFloat3(label, arr, speed, lo, hi, "%.3f")) {
    v = Vec3(arr[0], arr[1], arr[2]);
    return true;
  }
  return false;
}

static bool colorEdit3(const char* label, Vec3& v, ImGuiColorEditFlags flags = 0) {
  float arr[3] = {v.x, v.y, v.z};
  if (ImGui::ColorEdit3(label, arr, flags)) {
    v = Vec3(arr[0], arr[1], arr[2]);
    return true;
  }
  return false;
}

// Editable std::string field backed by a shared char buffer (refreshed whenever the bound string changes
// and the widget is not being edited). Used for the optional texture / model asset paths.
static bool inputStringField(const char* label, std::string& value) {
  static char buf[256];
  static const void* bound = nullptr;
  const bool editing = bound == static_cast<const void*>(&value) && ImGui::IsAnyItemActive();
  if (bound != static_cast<const void*>(&value) || (!editing && std::strncmp(buf, value.c_str(), sizeof(buf)) != 0)) {
    std::snprintf(buf, sizeof(buf), "%s", value.c_str());
    bound = static_cast<const void*>(&value);
  }
  if (ImGui::InputText(label, buf, sizeof(buf))) {
    value = buf;
    return true;
  }
  return false;
}

// Mirrors loadScene()'s 'when' validation so the inspector can warn before saving an unloadable scene.
static bool isValidFlowWhen(const std::string& when) {
  if (when == "cleared") return true;
  for (const char* prefix : {"time:", "frame:", "collected:"}) {
    const std::string p(prefix);
    if (when.rfind(p, 0) != 0) continue;
    const std::string num = when.substr(p.size());
    if (num.empty()) return false;
    char* end = nullptr;
    const double v = std::strtod(num.c_str(), &end);
    return end != nullptr && *end == '\0' && std::isfinite(v) && v >= 0.0;
  }
  if (when.rfind("trigger:", 0) == 0) {
    const size_t colon = when.rfind(':');
    if (colon == std::string::npos || colon <= 8) return false;
    const std::string id = when.substr(8, colon - 8);
    const std::string phase = when.substr(colon + 1);
    return !id.empty() && (phase == "enter" || phase == "exit");
  }
  return false;
}

static void drawInspector(StudioState& st, const ImVec2& pos, const ImVec2& size) {
  ImGui::SetNextWindowPos(pos);
  ImGui::SetNextWindowSize(size);
  ImGui::Begin("インスペクター", nullptr, kPanelFlags);

  bool changed = false;
  const ImGuiColorEditFlags kHdr = ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR;

  if (st.selected >= 0 && st.selected < (int)st.sceneDef.entities.size()) {
    EntityDef& e = st.sceneDef.entities[st.selected];
    // Self-heal an old unsaved edit where the player had been ticked as a collectible.
    if (e.id == "player" && e.collectible) {
      e.collectible = false;
      changed = true;
    }
    ImGui::TextColored(kColAccent, "%s", e.id.c_str());
    ImGui::SameLine();
    if (e.id == "player") ImGui::TextColored(kColOk, "[プレイヤー]");
    else if (e.collectible) ImGui::TextColored(kColWarn, "[コレクティブル]");
    else if (e.dynamic) ImGui::TextColored(ImVec4(0.55f, 0.75f, 1.0f, 1.0f), "[動く球]");
    else if (e.grid) ImGui::TextColored(kColMuted, "[グリッド床]");
    else ImGui::TextColored(kColMuted, "[静的]");
    ImGui::Separator();

    int meshIdx = (int)e.mesh;
    static const char* meshLabels[4] = {"sphere (球)", "cube (立方体)", "plane (平面)", "diamond (結晶)"};
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::Combo("##mesh", &meshIdx, meshLabels, 4)) {
      int cnt = 0;
      const MeshKind* kinds = allMeshKinds(cnt);
      if (meshIdx >= 0 && meshIdx < cnt) {
        e.mesh = kinds[meshIdx];
        changed = true;
      }
    }
    ImGui::TextDisabled("メッシュ");
    changed |= inputStringField("テクスチャ (PNG)", e.texture);
    changed |= inputStringField("法線マップ (normalTexture)", e.normalTexture);
    changed |= inputStringField("ORMマップ (ormTexture)", e.ormTexture);
    changed |= inputStringField("モデル (glTF/GLB)", e.model);
    ImGui::TextDisabled("アセットパスは AIEngine フォルダ基準 (例: assets/textures/crate.png)");
    ImGui::TextDisabled("normal/orm は手続きメッシュ用。ORM = R:AO / G:roughness / B:metallic");

    if (ImGui::CollapsingHeader("トランスフォーム", ImGuiTreeNodeFlags_DefaultOpen)) {
      changed |= dragFloat3("位置", e.pos, 0.05f, -200.0f, 200.0f);
      changed |= dragFloat3("スケール", e.scale, 0.01f, 0.001f, 200.0f);
      changed |= ImGui::SliderFloat("初期回転 (yawDeg)", &e.yawDeg, -180.0f, 180.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
    }
    if (ImGui::CollapsingHeader("マテリアル", ImGuiTreeNodeFlags_DefaultOpen)) {
      changed |= colorEdit3("ベースカラー", e.color);
      changed |= colorEdit3("発光色", e.emissive, kHdr);
      changed |= ImGui::SliderFloat("発光強度 (emissiveIntensity)", &e.emissiveIntensity, 0.0f, 20.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
      if (e.emissiveIntensity > 1.0f) ImGui::TextDisabled("1 より大きいと発光が HDR になりブルームに乗ります (0..20)");
      changed |= ImGui::SliderFloat("金属度 (metallic)", &e.metallic, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
      changed |= ImGui::SliderFloat("粗さ (roughness)", &e.roughness, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
      changed |= ImGui::SliderFloat("不透明度 (opacity)", &e.opacity, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
      if (e.opacity < 0.999f) ImGui::TextDisabled("不透明 < 1 で半透明パス（深度書き込みなし・奥から描画）。glTF モデルは対象外");
      if (!e.ormTexture.empty()) ImGui::TextDisabled("ORM テクスチャ指定中は metallic/roughness より ORM が優先されます");
      changed |= ImGui::Checkbox("グリッド床シェーダー", &e.grid);
    }
    if (ImGui::CollapsingHeader("物理学 (body)", ImGuiTreeNodeFlags_DefaultOpen)) {
      bool dyn = e.dynamic;
      if (ImGui::Checkbox("動く球として物理演算する", &dyn)) {
        e.dynamic = dyn;
        if (dyn && e.radius <= 0.0f) e.radius = 0.5f;
        changed = true;
      }
      changed |= ImGui::Checkbox("固体コライダー (solid・立方体を箱として衝突)", &e.solid);
      if (e.dynamic) {
        changed |= ImGui::DragFloat("半径", &e.radius, 0.01f, 0.05f, 20.0f, "%.2f");
        changed |= ImGui::SliderFloat("反発係数", &e.restitution, 0.0f, 1.0f, "%.2f");
        changed |= ImGui::DragFloat("重力", &e.gravity, 0.1f, -60.0f, 0.0f, "%.2f");
        changed |= dragFloat3("初速", e.velocity, 0.05f, -50.0f, 50.0f);
      }
      changed |= ImGui::Checkbox("トリガー体積 (trigger・プレイヤー進入で enter/exit イベント)", &e.trigger);
      if (e.trigger) changed |= ImGui::DragFloat("トリガー半径", &e.triggerRadius, 0.05f, 0.1f, 30.0f, "%.2f");
    }
    if (ImGui::CollapsingHeader("コレクティブル (collectible)", ImGuiTreeNodeFlags_DefaultOpen)) {
      const bool isPlayerEntity = (e.id == "player");
      if (isPlayerEntity) ImGui::BeginDisabled();
      bool collectible = e.collectible;
      if (ImGui::Checkbox("集められる結晶にする", &collectible) && !isPlayerEntity) e.collectible = collectible;
      if (isPlayerEntity) ImGui::EndDisabled();
      if (isPlayerEntity) ImGui::TextDisabled("プレイヤーはコレクティブルにできません（自分を回収して消えてしまうため）");
      if (e.collectible) changed |= ImGui::DragFloat("取得半径", &e.collectRadius, 0.05f, 0.1f, 10.0f, "%.2f");
    }
    if (ImGui::CollapsingHeader("モーション (motion)", ImGuiTreeNodeFlags_DefaultOpen)) {
      changed |= ImGui::DragFloat("ふわふわ振幅", &e.bobAmp, 0.01f, 0.0f, 5.0f, "%.2f");
      changed |= ImGui::DragFloat("ふわふわ周波数", &e.bobFreq, 0.05f, 0.0f, 20.0f, "%.2f");
      changed |= ImGui::SliderFloat("回転速度 (rad/s)", &e.spinSpeed, -10.0f, 10.0f, "%.2f");
    }
    if (ImGui::CollapsingHeader("アニメーション (anim)")) {
      changed |= ImGui::Checkbox("クリップを再生する (anim)", &e.anim);
      if (e.anim) {
        changed |= inputStringField("クリップ名 (clip)", e.animClip);
        changed |= ImGui::Checkbox("ループ (loop)", &e.animLoop);
        changed |= ImGui::SliderFloat("再生速度 (speed)", &e.animSpeed, -4.0f, 4.0f, "%.2f");
        changed |= ImGui::DragFloat("開始オフセット (start 秒)", &e.animStart, 0.05f, -60.0f, 60.0f, "%.2f");
        changed |= ImGui::DragFloat("クロスフェード (fade 秒)", &e.animFade, 0.01f, 0.0f, kAnimFadeMax, "%.2f",
                                    ImGuiSliderFlags_AlwaysClamp);
        // Sprint 40: move clip + threshold (empty moveClip = base clip only, same as before).
        changed |= inputStringField("移動クリップ (moveClip)", e.animMoveClip);
        changed |= ImGui::DragFloat("移動しきい値 (moveThreshold 単位/秒)", &e.animMoveThreshold, 0.05f,
                                    kAnimMoveThresholdMin, kAnimMoveThresholdMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::TextDisabled("スキン付き glTF/GLB モデル用 (例: humanoid.glb の Idle / Walk)。時間はシミュレーション時刻から決まります");
        ImGui::TextDisabled("fade は flow の action \"anim\" や moveClip の自動切替のときのクロスフェード秒数 (0 = 即時)");
        ImGui::TextDisabled("moveClip は水平速度が moveThreshold を超えると再生 (0.8×以下で base clip に戻る)。flow の action \"anim\" が優先");
      }
    }
    if (ImGui::CollapsingHeader("パーティクル (emitter)")) {
      changed |= ImGui::Checkbox("パーティクルを放出する", &e.emitter);
      if (e.emitter) {
        changed |= ImGui::DragFloat("放出レート (個/秒)", &e.emitRate, 0.2f, 0.1f, 120.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat("寿命 (秒)", &e.emitLife, 0.05f, 0.05f, 20.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat("放射速度", &e.emitSpeed, 0.02f, 0.0f, 20.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat("粒サイズ", &e.emitSize, 0.005f, 0.005f, 3.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat("上昇速度 (rise)", &e.emitRise, 0.02f, -10.0f, 10.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat("発生半径", &e.emitRadius, 0.01f, 0.0f, 10.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat("重力 (gravity)", &e.emitGravity, 0.05f, -30.0f, 30.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat("抗力 (drag)", &e.emitDrag, 0.02f, 0.0f, 10.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        changed |= inputStringField("パーティクル用テクスチャ (PNG)", e.emitTexture);
        changed |= ImGui::DragFloat("フェードイン (fadeIn 秒)", &e.emitFadeIn, 0.01f, 0.0f, kEmitFadeInMax, "%.2f",
                                    ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat("ソフトパーティクル距離 (softDistance m)", &e.emitSoftDistance, 0.01f, 0.0f,
                                    kEmitSoftDistanceMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::TextDisabled("テクスチャは加算グローに乗算 (空欄 = 既定の円形グロー)。色は上のマテリアル設定を継承");
        ImGui::TextDisabled("fadeIn 秒かけてフェードインした後、寿命で (1-t)^2 フェードアウト。最大 512 粒");
        ImGui::TextDisabled("softDistance: 不透明ジオメトリと交差する粒を手前 softDistance m でフェード (0 = 無効)");
      }
    }

    if (st.playMode != 0 && st.selected < (int)st.game.entities.size()) {
      const Entity& re = st.game.entities[st.selected];
      ImGui::SeparatorText("実行時の状態（読み取り専用）");
      ImGui::Text("active: %s   現在位置: (%.2f, %.2f, %.2f)", re.active ? "true" : "false", re.pos.x, re.pos.y, re.pos.z);
      if (st.selected == st.game.playerIndex) {
        ImGui::Text("速度: (%.2f, %.2f, %.2f)  接地: %s", st.game.playerVel.x, st.game.playerVel.y, st.game.playerVel.z,
                    st.game.playerGrounded ? "true" : "false");
      }
    }
  } else {
    ImGui::TextWrapped("エンティティが選択されていません。\n左のヒエラルキーから選択すると、ここで細かく調整できます。");
  }

  ImGui::Separator();
  ImGui::SeparatorText("シーン設定");

  // Scene name lives in a char buffer so InputText can edit it directly.
  if (ImGui::InputText("シーン名", st.sceneNameBuf, sizeof(st.sceneNameBuf))) {
    st.sceneDef.name = st.sceneNameBuf;
  }
  changed |= ImGui::DragFloat("アリーナ半径", &st.sceneDef.arenaHalf, 0.1f, 2.0f, 200.0f, "%.2f");
  changed |= ImGui::InputInt("シード", &st.sceneDef.seed);

  if (ImGui::CollapsingHeader("フロー (flow)", ImGuiTreeNodeFlags_DefaultOpen)) {
    changed |= ImGui::Checkbox("タイトル画面 (titleScreen・手動プレイ)", &st.sceneDef.titleScreen);
    // Explicit widths leave room for the trailing labels at 125% DPI (the inspector column is narrow).
    ImGui::SetNextItemWidth(UI(118.0f));
    changed |= inputStringField("次のシーン (nextScene)", st.sceneDef.nextScene);
    ImGui::PushStyleColor(ImGuiCol_Text, kColMuted);
    ImGui::TextWrapped("現在のシーンディレクトリ → プロジェクトルートの順に解決（空 = 遷移なし）");
    ImGui::PopStyleColor();
    ImGui::SetNextItemWidth(UI(118.0f));
    if (ImGui::DragFloat("遷移待ち (nextDelay 秒)", &st.sceneDef.nextDelay, 0.05f, kNextSceneDelayMin, kNextSceneDelayMax, "%.2f",
                         ImGuiSliderFlags_AlwaysClamp)) {
      // Keep typed values inside the range loadScene() accepts, otherwise the saved scene could not be reopened.
      st.sceneDef.nextDelay = std::clamp(st.sceneDef.nextDelay, kNextSceneDelayMin, kNextSceneDelayMax);
      changed = true;
    }
    ImGui::PushStyleColor(ImGuiCol_Text, kColMuted);
    if (st.sceneDef.nextScene.empty() && st.sceneDef.nextDelay != kNextSceneDelayDefault) {
      ImGui::TextWrapped("nextScene が空のため nextDelay は効果ありません（validate は warning）");
    } else if (!st.sceneDef.nextScene.empty()) {
      ImGui::TextWrapped("クリア後に nextScene へ遷移（0..60 秒、既定 %.1f）。再生中のみ動作し、未保存の編集がある間は保留",
                         static_cast<double>(kNextSceneDelayDefault));
    }
    ImGui::PopStyleColor();
    ImGui::SeparatorText("フローイベント (flow.events)");
    static const char* kFlowActions[5] = {"activate", "deactivate", "spawn", "sound", "anim"};
    auto& events = st.sceneDef.flowEvents;
    if (ImGui::Button("＋ フローイベントを追加")) {
      FlowEventDef fe;
      fe.when = "cleared";
      fe.action = "activate";
      for (const EntityDef& ent : st.sceneDef.entities) {
        if (ent.id != "player") {
          fe.target = ent.id;
          break;
        }
      }
      events.push_back(fe);
      changed = true;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%d 件", static_cast<int>(events.size()));
    for (int fi = 0; fi < static_cast<int>(events.size()); ++fi) {
      FlowEventDef& fe = events[static_cast<size_t>(fi)];
      ImGui::PushID(7600 + fi);
      bool actionOk = false;
      for (const char* a : kFlowActions) actionOk = actionOk || fe.action == a;
      const bool whenOk = isValidFlowWhen(fe.when);
      const bool eventOk = actionOk && whenOk && !fe.target.empty() && (fe.action != "sound" || !fe.sound.empty()) &&
                           (fe.action != "anim" || !fe.clip.empty()) && (fe.action == "anim" || fe.clip.empty());
      // "###flowEvent" keeps the header ID stable while the displayed summary changes (otherwise it closes mid-edit).
      char hdr[320];
      std::snprintf(hdr, sizeof(hdr), "%s#%d: %s → %s %s###flowEvent", eventOk ? "" : "[要確認] ", fi + 1, fe.when.c_str(),
                    fe.action.c_str(), fe.target.c_str());
      if (ImGui::CollapsingHeader(hdr, ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::SetNextItemWidth(UI(250.0f));
        changed |= inputStringField("条件 (when)", fe.when);
        ImGui::PushStyleColor(ImGuiCol_Text, kColMuted);
        ImGui::TextWrapped("例: cleared / time:1.0 / frame:60 / collected:3 / trigger:robot:enter");
        ImGui::PopStyleColor();
        if (!whenOk) {
          ImGui::PushStyleColor(ImGuiCol_Text, kColWarn);
          ImGui::TextWrapped("when の書式が不正です（このまま保存すると再読込でエラー）");
          ImGui::PopStyleColor();
        }
        int actionIdx = 0;
        for (int i = 0; i < 5; ++i) {
          if (fe.action == kFlowActions[i]) actionIdx = i;
        }
        ImGui::SetNextItemWidth(UI(178.0f));
        if (ImGui::Combo("アクション (action)", &actionIdx, kFlowActions, 5)) {
          fe.action = kFlowActions[actionIdx];
          // Keep the event valid for loadScene(): clip is only allowed with "anim", sound is required for "sound".
          if (fe.action != "anim") fe.clip.clear();
          if (fe.action != "sound") {
            fe.sound.clear();
          } else if (fe.sound.empty()) {
            fe.sound = st.sceneDef.audio.sfx.empty() ? std::string("trigger") : st.sceneDef.audio.sfx.front().name;
          }
          if (fe.action == "anim" && fe.clip.empty()) {
            for (const EntityDef& ent : st.sceneDef.entities) {
              if (ent.anim && !ent.animClip.empty()) {
                fe.clip = ent.animClip;
                break;
              }
            }
          }
          changed = true;
        }
        ImGui::SetNextItemWidth(UI(150.0f));
        changed |= inputStringField("対象 (target)", fe.target);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(UI(84.0f));
        if (ImGui::BeginCombo("##targetPick", "候補")) {
          for (const EntityDef& ent : st.sceneDef.entities) {
            const bool selected = (ent.id == fe.target);
            if (ImGui::Selectable(ent.id.c_str(), selected)) {
              fe.target = ent.id;
              changed = true;
            }
            if (selected) ImGui::SetItemDefaultFocus();
          }
          ImGui::EndCombo();
        }
        if (fe.target.empty()) {
          ImGui::PushStyleColor(ImGuiCol_Text, kColWarn);
          ImGui::TextWrapped("target は必須です（空のまま保存すると再読込でエラー）");
          ImGui::PopStyleColor();
        }
        if (fe.action == "sound") {
          ImGui::SetNextItemWidth(UI(190.0f));
          changed |= inputStringField("効果音 (sound)", fe.sound);
          if (fe.sound.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, kColWarn);
            ImGui::TextWrapped("action \"sound\" には sound が必須です");
            ImGui::PopStyleColor();
          }
          std::string sfxHint = "利用可能な sfx:";
          for (const AudioSfxDef& sf : st.sceneDef.audio.sfx) sfxHint += " " + sf.name;
          if (st.sceneDef.audio.sfx.empty()) sfxHint += " (なし・audio.sfx に定義してください)";
          ImGui::PushStyleColor(ImGuiCol_Text, kColMuted);
          ImGui::TextWrapped("%s", sfxHint.c_str());
          ImGui::PopStyleColor();
        }
        if (fe.action == "anim") {
          ImGui::SetNextItemWidth(UI(190.0f));
          changed |= inputStringField("クリップ (clip)", fe.clip);
          if (fe.clip.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, kColWarn);
            ImGui::TextWrapped("action \"anim\" には clip が必須です");
            ImGui::PopStyleColor();
          }
        }
        changed |= ImGui::Checkbox("位置を指定 (at)", &fe.hasPos);
        if (fe.hasPos) changed |= dragFloat3("位置 (at)", fe.pos, 0.05f, -200.0f, 200.0f);
        if (ImGui::Button("このイベントを削除")) {
          events.erase(events.begin() + fi);
          changed = true;
          ImGui::PopID();
          break;
        }
      }
      ImGui::PopID();
    }
    if (events.empty()) ImGui::TextDisabled("フローイベントはありません");
  }

  if (ImGui::CollapsingHeader("カメラ設定", ImGuiTreeNodeFlags_DefaultOpen)) {
    static const char* kCamModes[4] = {"follow (固定追従)", "thirdPerson (三人称)", "firstPerson (一人称)",
                                       "orbit (周回)"};
    static const char* kCamKeys[4] = {"follow", "thirdPerson", "firstPerson", "orbit"};
    int camMode = 0;
    for (int i = 0; i < 4; ++i) {
      if (st.sceneDef.camera.mode == kCamKeys[i]) camMode = i;
    }
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::Combo("##camMode", &camMode, kCamModes, 4)) {
      st.sceneDef.camera.mode = kCamKeys[camMode];
      changed = true;
    }
    ImGui::TextDisabled("カメラリグ (モード)");
    CameraCfg& cam = st.sceneDef.camera;
    changed |= ImGui::DragFloat("距離", &cam.distance, 0.1f, 1.0f, 80.0f, "%.2f");
    changed |= ImGui::DragFloat("高さ", &cam.height, 0.1f, 0.5f, 80.0f, "%.2f");
    changed |= ImGui::DragFloat("注視点 Y", &cam.lookY, 0.02f, -10.0f, 10.0f, "%.2f");
    changed |= ImGui::DragFloat("注視点 Z", &cam.lookZ, 0.02f, -20.0f, 20.0f, "%.2f");
    changed |= ImGui::SliderFloat("視野角 (FOV)", &cam.fovDeg, 20.0f, 110.0f, "%.1f");
    if (cam.mode == "thirdPerson" || cam.mode == "firstPerson") {
      changed |= ImGui::DragFloat("カメラ角度 (yaw)", &cam.yawDeg, 0.5f, -720.0f, 720.0f, "%.1f");
      changed |= ImGui::DragFloat("カメラ仰角 (pitch)", &cam.pitchDeg, 0.5f, -60.0f, 80.0f, "%.1f");
    }
    if (cam.mode == "firstPerson") changed |= ImGui::DragFloat("目の高さ", &cam.eyeHeight, 0.02f, 0.1f, 3.0f, "%.2f");
    if (cam.mode == "thirdPerson") changed |= ImGui::Checkbox("壁補正 (Jolt レイキャスト)", &cam.wallAvoid);
    if (cam.mode == "orbit") changed |= ImGui::DragFloat("周回速度 (deg/s)", &cam.orbitSpeedDeg, 0.2f, -90.0f, 90.0f, "%.1f");
    if (cam.mode == "thirdPerson" || cam.mode == "firstPerson") {
      ImGui::TextDisabled("Q / E または右スティックでカメラ回転 (再生中)");
    }
  }
  if (ImGui::CollapsingHeader("プレイヤー設定")) {
    changed |= ImGui::DragFloat("半径", &st.sceneDef.player.radius, 0.01f, 0.1f, 5.0f, "%.2f");
    changed |= ImGui::DragFloat("移動速度", &st.sceneDef.player.moveSpeed, 0.1f, 0.5f, 50.0f, "%.2f");
    changed |= ImGui::DragFloat("加速度", &st.sceneDef.player.accel, 0.5f, 0.0f, 200.0f, "%.1f");
    changed |= ImGui::DragFloat("減速度", &st.sceneDef.player.decel, 0.5f, 0.0f, 200.0f, "%.1f");
    changed |= ImGui::DragFloat("ジャンプ速度", &st.sceneDef.player.jumpSpeed, 0.1f, 0.0f, 40.0f, "%.2f");
    changed |= ImGui::DragFloat("重力", &st.sceneDef.player.gravity, 0.1f, -80.0f, 0.0f, "%.2f");
  }
  if (ImGui::CollapsingHeader("レンダー設定")) {
    changed |= colorEdit3("クリア色", st.sceneDef.render.clearColor);
    changed |= colorEdit3("フォグ色", st.sceneDef.render.fogColor);
    changed |= ImGui::DragFloat("フォグ濃度", &st.sceneDef.render.fogDensity, 0.0005f, 0.0f, 0.2f, "%.4f");
    changed |= colorEdit3("環境光", st.sceneDef.render.ambient);
    changed |= dragFloat3("太陽方向", st.sceneDef.render.sunDir, 0.02f, -5.0f, 5.0f);
    if (colorEdit3("太陽色", st.sceneDef.render.sunColor, kHdr)) {
      // Keep typed values inside the range loadScene() accepts, otherwise the saved scene could not be reopened.
      constexpr float kMaxSunColor = 4.0f;
      Vec3& sunColor = st.sceneDef.render.sunColor;
      sunColor = Vec3(std::clamp(sunColor.x, 0.0f, kMaxSunColor), std::clamp(sunColor.y, 0.0f, kMaxSunColor),
                      std::clamp(sunColor.z, 0.0f, kMaxSunColor));
      changed = true;
    }
    changed |= ImGui::SliderFloat("太陽強度 (sunIntensity)", &st.sceneDef.render.sunIntensity, 0.0f, 20.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SeparatorText("露出・グレーディング (Sprint 13)");
    changed |= ImGui::SliderFloat("露出 (exposure)", &st.sceneDef.render.exposure, 0.1f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    changed |= ImGui::SliderFloat("彩度 (saturation)", &st.sceneDef.render.saturation, 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    changed |= ImGui::SliderFloat("コントラスト (contrast)", &st.sceneDef.render.contrast, 0.5f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SeparatorText("自動露出 (Sprint 41)");
    changed |= ImGui::Checkbox("自動露出 (autoExposure)", &st.sceneDef.render.autoExposure);
    changed |= ImGui::DragFloat("適応速度 (autoExposureSpeed /秒)", &st.sceneDef.render.autoExposureSpeed, 0.05f, 0.0f,
                                kAutoExposureSpeedMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::DragFloat("露出 最小 (autoExposureMin)", &st.sceneDef.render.autoExposureMin, 0.01f, kAutoExposureMinLo,
                         kAutoExposureMinHi, "%.2f", ImGuiSliderFlags_AlwaysClamp)) {
      // Keep min <= max so the saved scene always reloads (min <= 4, max <= 8).
      if (st.sceneDef.render.autoExposureMin > st.sceneDef.render.autoExposureMax)
        st.sceneDef.render.autoExposureMax = st.sceneDef.render.autoExposureMin;
      changed = true;
    }
    if (ImGui::DragFloat("露出 最大 (autoExposureMax)", &st.sceneDef.render.autoExposureMax, 0.01f, kAutoExposureMaxLo,
                         kAutoExposureMaxHi, "%.2f", ImGuiSliderFlags_AlwaysClamp)) {
      // max >= 0.1 and max < min <= 4 here, so lowering min to max stays inside 0.05..4.
      if (st.sceneDef.render.autoExposureMax < st.sceneDef.render.autoExposureMin)
        st.sceneDef.render.autoExposureMin = st.sceneDef.render.autoExposureMax;
      changed = true;
    }
    changed |= ImGui::DragFloat("目標輝度 (autoExposureKey)", &st.sceneDef.render.autoExposureKey, 0.005f, kAutoExposureKeyLo,
                                kAutoExposureKeyHi, "%.3f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::TextDisabled("ON: HDR シーンの対数平均輝度から露出を GPU で自動算出（固定 1/60 秒で適応）。");
    ImGui::TextDisabled("speed=0 で固定。手動の露出 (exposure) は自動露出の開始値になります。");
    ImGui::SeparatorText("ポストプロセス (Sprint 26 HDR)");
    changed |= ImGui::Checkbox("FXAA", &st.sceneDef.render.fxaa);
    changed |= ImGui::SliderFloat("ブルーム強度 (bloom)", &st.sceneDef.render.bloom, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    changed |= ImGui::SliderFloat("ブルームしきい値 (bloomThreshold)", &st.sceneDef.render.bloomThreshold, 0.0f, 1.5f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::TextDisabled("HDR (R16G16B16A16_FLOAT) → ブルーム → 露出/トーンマップ/彩度/コントラスト → FXAA → HUD");
    ImGui::TextDisabled("bloomThreshold は露出前のリニア輝度に対するしきい値（soft knee）。");
    ImGui::SeparatorText("環境光と遮蔽 (Sprint 29)");
    changed |= ImGui::SliderFloat("AO 強度 (ao)", &st.sceneDef.render.ao, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    changed |= ImGui::SliderFloat("AO 半径 (aoRadius)", &st.sceneDef.render.aoRadius, 0.05f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    changed |= ImGui::Checkbox("HDR 環境マップ IBL (environmentMap)", &st.sceneDef.render.environmentMap);
    changed |= ImGui::SliderFloat("環境マップ強度 (environmentIntensity)", &st.sceneDef.render.environmentIntensity, 0.0f, 4.0f, "%.2f",
                                  ImGuiSliderFlags_AlwaysClamp);
    ImGui::TextDisabled("AO は環境光・IBL のみ減衰（直接光・発光は対象外、半透明は AO なし）。");
    ImGui::TextDisabled("環境マップは空の色・太陽の向き・太陽の色から実行時に生成（素材なし）。");
    ImGui::SeparatorText("テクスチャ (Sprint 25)");
    changed |= ImGui::SliderInt("異方性フィルタ (anisotropy)", &st.sceneDef.render.anisotropy, 1, 16, "%dx", ImGuiSliderFlags_AlwaysClamp);
    ImGui::TextDisabled("ミップは常に生成（ベース=リニア空間で縮小、法線=正規化、ORM=平均）。1 はトリリニア。");
    ImGui::TextDisabled("MSAA 4x は 4x 対応 GPU で自動適用 (Sprint 10)。変更は再生ビューに即時反映されます。");
    ImGui::SeparatorText("ローカルライト (render.lights・Sprint 19/35)");
    auto& lights = st.sceneDef.render.lights;
    if (ImGui::Button("＋ ポイントライトを追加")) {
      if (static_cast<int>(lights.size()) < kMaxSceneLights) {
        LightDef nl;
        nl.type = "point";
        nl.pos = Vec3{0.0f, 4.0f, 0.0f};
        lights.push_back(nl);
        changed = true;
      }
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%d / %d 灯", static_cast<int>(lights.size()), kMaxSceneLights);
    if (static_cast<int>(lights.size()) > kMaxSceneLights)
      ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%d 灯を超えています（validate エラー・描画は先頭 %d 灯のみ）",
                         static_cast<int>(lights.size()), kMaxSceneLights);
    ImGui::TextDisabled("Sprint 35: StructuredBuffer 化 + 画面タイルごとのライトカリング（128 灯以上対応）");
    for (int li = 0; li < static_cast<int>(lights.size()); ++li) {
      LightDef& l = lights[static_cast<size_t>(li)];
      ImGui::PushID(7000 + li);
      // "###light" keeps the header ID stable while the displayed values change (otherwise it closes mid-drag).
      char hdr[128];
      std::snprintf(hdr, sizeof(hdr), "%s #%d  (%.1f, %.1f, %.1f)  強度 %.2f###light", l.type.c_str(), li + 1, l.pos.x, l.pos.y,
                    l.pos.z, l.intensity);
      if (ImGui::CollapsingHeader(hdr)) {
        static const char* kLightTypes[2] = {"point", "spot"};
        int typeIdx = l.type == "spot" ? 1 : 0;
        if (ImGui::Combo("種類", &typeIdx, kLightTypes, 2)) {
          l.type = kLightTypes[typeIdx];
          changed = true;
        }
        changed |= dragFloat3("位置", l.pos, 0.05f, -100.0f, 100.0f);
        if (colorEdit3("ライト色", l.color)) {
          l.color = Vec3(std::clamp(l.color.x, 0.0f, 1.0f), std::clamp(l.color.y, 0.0f, 1.0f),
                         std::clamp(l.color.z, 0.0f, 1.0f));
          changed = true;
        }
        changed |= ImGui::DragFloat("強度 (intensity)", &l.intensity, 0.05f, 0.0f, 40.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat("範囲 (range)", &l.range, 0.1f, 0.5f, 100.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        if (l.type == "spot") {
          // loadScene() rejects inner >= outer and validate rejects a zero direction, so never store either.
          constexpr float kMaxConeDeg = 89.0f;
          constexpr float kMinConeGapDeg = 0.5f;
          constexpr float kMinDirLenSq = 1e-4f;
          Vec3 dir = l.dir;
          if (dragFloat3("照射方向 (dir)", dir, 0.02f, -5.0f, 5.0f) &&
              dir.x * dir.x + dir.y * dir.y + dir.z * dir.z > kMinDirLenSq) {
            l.dir = dir;
            changed = true;
          }
          if (ImGui::SliderFloat("内側コーン (度)", &l.innerConeDeg, 0.0f, kMaxConeDeg - kMinConeGapDeg, "%.1f",
                                 ImGuiSliderFlags_AlwaysClamp)) {
            l.outerConeDeg = std::max(l.outerConeDeg, l.innerConeDeg + kMinConeGapDeg);
            changed = true;
          }
          if (ImGui::SliderFloat("外側コーン (度)", &l.outerConeDeg, kMinConeGapDeg, kMaxConeDeg, "%.1f",
                                 ImGuiSliderFlags_AlwaysClamp)) {
            l.innerConeDeg = std::min(l.innerConeDeg, l.outerConeDeg - kMinConeGapDeg);
            changed = true;
          }
          ImGui::TextDisabled("内側 < 外側 になるよう自動調整されます (0..89)");
        }
        bool removeLight = false;
        if (ImGui::Button("このライトを削除")) removeLight = true;
        if (removeLight) {
          lights.erase(lights.begin() + li);
          changed = true;
          ImGui::PopID();
          break;
        }
      }
      ImGui::PopID();
    }
  }
  if (ImGui::CollapsingHeader("サウンド設定 (audio)")) {
    AudioCfg& au = st.sceneDef.audio;
    changed |= ImGui::SliderFloat("マスター音量", &au.master, 0.0f, 1.0f, "%.2f");
    ImGui::SeparatorText("BGM");
    changed |= inputStringField("BGM クリップ (WAV)", au.bgm.clip);
    changed |= ImGui::SliderFloat("BGM 音量", &au.bgm.volume, 0.0f, 1.0f, "%.2f");
    changed |= ImGui::DragFloat("BGM フェード (秒)", &au.bgm.fade, 0.05f, 0.05f, 10.0f, "%.2f");
    ImGui::SeparatorText("効果音 (sfx)");
    for (size_t i = 0; i < au.sfx.size(); ++i) {
      AudioSfxDef& sf = au.sfx[i];
      ImGui::PushID(static_cast<int>(i) + 900);
      char label[64];
      std::snprintf(label, sizeof(label), "%s クリップ (WAV)", sf.name.c_str());
      changed |= inputStringField(label, sf.clip);
      std::snprintf(label, sizeof(label), "%s 音量", sf.name.c_str());
      changed |= ImGui::SliderFloat(label, &sf.volume, 0.0f, 1.0f, "%.2f");
      ImGui::PopID();
    }
    ImGui::TextDisabled("クリップは assets/sounds/*.wav (16bit PCM)。再生は再生/テスト再生時に反映されます。");
  }

  if (changed) {
    applySceneEdit(st);
    st.dirty = true;
    st.contentDirty = true;
  }
  ImGui::End();
}

// ============================================================================
// PNG image textures for the content preview (WIC decode -> D3D12 texture -> ImGui texture ID)
// ============================================================================

static bool hasExtensionNoCase(const std::string& name, const std::string& ext) {
  if (name.size() < ext.size()) return false;
  const size_t off = name.size() - ext.size();
  for (size_t i = 0; i < ext.size(); ++i) {
    const unsigned char a = static_cast<unsigned char>(name[off + i]);
    const unsigned char b = static_cast<unsigned char>(ext[i]);
    if (std::tolower(a) != std::tolower(b)) return false;
  }
  return true;
}

static void freeAllTextures(StudioState& st, Dx12Host& dx) {
  for (CachedTexture& t : st.textures) {
    if (t.srvCpu.ptr != 0) dx.srvAlloc.free(t.srvCpu, t.srvGpu);
    t.resource.Reset();
  }
  st.textures.clear();
}

static bool decodeImageToBgra(const std::string& path, std::vector<uint8_t>& outPixels, int& outW, int& outH,
                              std::string& err) {
  ComPtr<IWICImagingFactory> factory;
  HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.GetAddressOf()));
  if (FAILED(hr)) { err = "WIC factory"; return false; }
  ComPtr<IWICBitmapDecoder> decoder;
  hr = factory->CreateDecoderFromFilename(toWide(path).c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad,
                                          decoder.GetAddressOf());
  if (FAILED(hr)) { err = "image open"; return false; }
  ComPtr<IWICBitmapFrameDecode> frame;
  hr = decoder->GetFrame(0, frame.GetAddressOf());
  if (FAILED(hr)) { err = "image frame"; return false; }
  UINT w = 0, h = 0;
  frame->GetSize(&w, &h);
  if (w == 0 || h == 0 || w > 4096 || h > 4096) { err = "unsupported image size"; return false; }
  ComPtr<IWICFormatConverter> conv;
  hr = factory->CreateFormatConverter(conv.GetAddressOf());
  if (FAILED(hr)) { err = "WIC converter"; return false; }
  hr = conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                        WICBitmapPaletteTypeCustom);
  if (FAILED(hr)) { err = "WIC convert"; return false; }
  const UINT stride = w * 4u;
  outPixels.resize(static_cast<size_t>(stride) * static_cast<size_t>(h));
  hr = conv->CopyPixels(nullptr, stride, static_cast<UINT>(outPixels.size()), outPixels.data());
  if (FAILED(hr)) { err = "WIC copy pixels"; return false; }
  outW = static_cast<int>(w);
  outH = static_cast<int>(h);
  return true;
}

// Loads a PNG as a BGRA8 texture and returns its ImGui texture ID (0 on failure).
// Safe to call while building the UI: the GPU is idle at the start of each Studio frame and this function
// performs its upload synchronously on the shared command list before the frame is recorded.
static ImTextureID loadTextureCached(StudioState& st, Dx12Host& dx, const std::string& path, int& outW, int& outH) {
  const uint64_t m = fileMtime(path);
  for (const CachedTexture& t : st.textures) {
    if (t.path == path && t.mtime == m) {
      outW = t.width;
      outH = t.height;
      return t.texId;
    }
  }
  if (st.textures.size() >= 16) freeAllTextures(st, dx);

  std::vector<uint8_t> pixels;
  int w = 0, h = 0;
  std::string err;
  if (!decodeImageToBgra(path, pixels, w, h, err)) {
    logf(LogLevel::Warning, "画像を読み込めません (%s): %s", err.c_str(), relToRoot(path).c_str());
    return 0;
  }

  dx.waitIdle();
  const UINT rowPitch = (static_cast<UINT>(w) * 4u + 255u) & ~255u;
  const UINT64 uploadSize = static_cast<UINT64>(rowPitch) * static_cast<UINT64>(h);

  D3D12_HEAP_PROPERTIES uploadProps{};
  uploadProps.Type = D3D12_HEAP_TYPE_UPLOAD;
  D3D12_RESOURCE_DESC bufDesc{};
  bufDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  bufDesc.Width = uploadSize;
  bufDesc.Height = 1;
  bufDesc.DepthOrArraySize = 1;
  bufDesc.MipLevels = 1;
  bufDesc.Format = DXGI_FORMAT_UNKNOWN;
  bufDesc.SampleDesc.Count = 1;
  bufDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  ComPtr<ID3D12Resource> upload;
  if (FAILED(dx.device->CreateCommittedResource(&uploadProps, D3D12_HEAP_FLAG_NONE, &bufDesc,
                                                 D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                 IID_PPV_ARGS(upload.GetAddressOf())))) {
    logf(LogLevel::Warning, "画像アップロードバッファの作成に失敗: %s", relToRoot(path).c_str());
    return 0;
  }
  uint8_t* dst = nullptr;
  D3D12_RANGE noRead{0, 0};
  if (FAILED(upload->Map(0, &noRead, reinterpret_cast<void**>(&dst)))) return 0;
  for (int y = 0; y < h; ++y) {
    std::memcpy(dst + static_cast<size_t>(y) * rowPitch, pixels.data() + static_cast<size_t>(y) * w * 4,
                static_cast<size_t>(w) * 4);
  }
  upload->Unmap(0, nullptr);

  D3D12_HEAP_PROPERTIES defaultProps{};
  defaultProps.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC texDesc{};
  texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  texDesc.Width = static_cast<UINT64>(w);
  texDesc.Height = static_cast<UINT>(h);
  texDesc.DepthOrArraySize = 1;
  texDesc.MipLevels = 1;
  texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  texDesc.SampleDesc.Count = 1;
  texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  ComPtr<ID3D12Resource> tex;
  if (FAILED(dx.device->CreateCommittedResource(&defaultProps, D3D12_HEAP_FLAG_NONE, &texDesc,
                                                 D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                 IID_PPV_ARGS(tex.GetAddressOf())))) {
    logf(LogLevel::Warning, "テクスチャ作成に失敗: %s", relToRoot(path).c_str());
    return 0;
  }

  if (FAILED(dx.alloc->Reset()) || FAILED(dx.cmd->Reset(dx.alloc.Get(), nullptr))) return 0;
  D3D12_TEXTURE_COPY_LOCATION srcLoc{};
  srcLoc.pResource = upload.Get();
  srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  srcLoc.PlacedFootprint.Offset = 0;
  srcLoc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  srcLoc.PlacedFootprint.Footprint.Width = static_cast<UINT>(w);
  srcLoc.PlacedFootprint.Footprint.Height = static_cast<UINT>(h);
  srcLoc.PlacedFootprint.Footprint.Depth = 1;
  srcLoc.PlacedFootprint.Footprint.RowPitch = rowPitch;
  D3D12_TEXTURE_COPY_LOCATION dstLoc{};
  dstLoc.pResource = tex.Get();
  dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  dstLoc.SubresourceIndex = 0;
  dx.cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.pResource = tex.Get();
  barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
  barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  dx.cmd->ResourceBarrier(1, &barrier);
  if (FAILED(dx.cmd->Close())) return 0;
  ID3D12CommandList* lists[] = {dx.cmd.Get()};
  dx.queue->ExecuteCommandLists(1, lists);
  const UINT64 sig = ++dx.fenceValue;
  if (FAILED(dx.queue->Signal(dx.fence.Get(), sig))) return 0;
  dx.lastSignaled = sig;
  dx.waitValue(sig);

  D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
  D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
  dx.srvAlloc.alloc(&cpu, &gpu);
  if (cpu.ptr == 0) return 0;
  D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
  srv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  srv.Texture2D.MipLevels = 1;
  dx.device->CreateShaderResourceView(tex.Get(), &srv, cpu);

  CachedTexture ct;
  ct.path = path;
  ct.mtime = m;
  ct.width = w;
  ct.height = h;
  ct.srvCpu = cpu;
  ct.srvGpu = gpu;
  ct.texId = static_cast<ImTextureID>(gpu.ptr);
  ct.resource = tex;
  st.textures.push_back(ct);
  outW = w;
  outH = h;
  return ct.texId;
}

// ============================================================================
// Bottom panel: Content browser
// ============================================================================

static void refreshContentFiles(StudioState& st) {
  static const char* kDirs[4] = {"scenes", "shaders", "shots", "reports"};
  st.contentFiles.clear();
  st.contentSel = -1;
  st.contentDirty = false;
  st.previewText.clear();
  const std::string dir = pathInRoot(kDirs[st.contentCat]);
  std::error_code ec;
  if (!fs::exists(fs::path(dir), ec)) return;
  std::vector<FileEntry> list;
  for (auto it = fs::recursive_directory_iterator(fs::path(dir), fs::directory_options::skip_permission_denied, ec);
       !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    const std::string rel = fs::relative(it->path(), fs::path(dir), ec).generic_string();
    // Skip noisy deep trees (e.g. image folders with more than 2 levels).
    int depth = 0;
    for (char c : rel) if (c == '/') depth++;
    if (depth > 2) continue;
    FileEntry fe;
    fe.rel = rel;
    fe.full = it->path().string();
    fe.size = (uint64_t)it->file_size(ec);
    list.push_back(fe);
  }
  std::sort(list.begin(), list.end(), [](const FileEntry& a, const FileEntry& b) { return a.rel < b.rel; });
  st.contentFiles = std::move(list);
}

static std::string readPreview(const std::string& path, size_t maxLines) {
  std::ifstream f(fs::path(path), std::ios::binary);
  if (!f) return "(開けません)";
  std::string out, line;
  size_t n = 0;
  while (n < maxLines && std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    out += line;
    out.push_back('\n');
    n++;
  }
  if (n == maxLines) out += "...\n";
  return out;
}

static void drawContentTab(StudioState& st, Dx12Host& dx) {
  static const char* kCats[4] = {"シーン", "シェーダー", "スクリーンショット", "レポート"};
  static const char* kDirs[4] = {"scenes", "shaders", "shots", "reports"};

  ImGui::BeginChild("##content_left", ImVec2(UI(210), 0), ImGuiChildFlags_Borders);
  ImGui::TextColored(kColMuted, "コンテンツ ブラウザ");
  ImGui::Separator();
  for (int i = 0; i < 4; ++i) {
    if (ImGui::Selectable(kCats[i], st.contentCat == i, 0, ImVec2(0, UI(22)))) {
      st.contentCat = i;
      st.contentDirty = true;
    }
  }
  ImGui::Separator();
  ImGui::TextDisabled("%s/", kDirs[st.contentCat]);
  ImGui::TextDisabled("項目数: %d", (int)st.contentFiles.size());
  if (ImGui::Button("再読込")) st.contentDirty = true;
  ImGui::EndChild();

  ImGui::SameLine();
  ImGui::BeginChild("##content_right", ImVec2(UI(430), 0), ImGuiChildFlags_Borders);
  if (st.contentDirty) {
    freeAllTextures(st, dx);
    refreshContentFiles(st);
  }
  if (st.contentFiles.empty()) {
    ImGui::TextDisabled("ファイルがありません");
  } else {
    if (ImGui::BeginTable("##files", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV)) {
      ImGui::TableSetupColumn("ファイル", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("サイズ", ImGuiTableColumnFlags_WidthFixed, UI(78));
      ImGui::TableHeadersRow();
      for (int i = 0; i < (int)st.contentFiles.size(); ++i) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        if (ImGui::Selectable(st.contentFiles[i].rel.c_str(), st.contentSel == i)) {
          st.contentSel = i;
          st.contentDirty = false;
          static const char* textExts[5] = {".json", ".jsonl", ".hlsl", ".md", ".txt"};
          const std::string& name = st.contentFiles[i].rel;
          const bool isText = std::any_of(std::begin(textExts), std::end(textExts),
                                          [&](const char* ext) { return name.size() >= strlen(ext) && name.substr(name.size() - strlen(ext)) == ext; });
          if (hasExtensionNoCase(name, ".png")) {
            st.previewText.clear();
          } else if (isText && name.rfind(".jsonl") == std::string::npos) {
            st.previewText = readPreview(st.contentFiles[i].full, 40);
          } else {
            st.previewText = "(" + humanSize(st.contentFiles[i].size) + " のファイルです — プレビュー非対応)";
          }
        }
        ImGui::TableSetColumnIndex(1);
        ImGui::TextDisabled("%s", humanSize(st.contentFiles[i].size).c_str());
      }
      ImGui::EndTable();
    }
  }
  ImGui::EndChild();

  ImGui::SameLine();
  ImGui::BeginChild("##content_preview", ImVec2(0, 0), ImGuiChildFlags_Borders);
  if (st.contentSel >= 0 && st.contentSel < (int)st.contentFiles.size()) {
    ImGui::TextColored(kColAccent, "%s", st.contentFiles[st.contentSel].rel.c_str());
    if (st.contentCat == 0 && st.contentFiles[st.contentSel].rel.rfind(".json") != std::string::npos) {
      if (ImGui::SmallButton("このシーンを開く")) {
        std::string err;
        if (openSceneFile(st, st.contentFiles[st.contentSel].full, false, err)) {
          logf(LogLevel::Success, "シーンを開きました: %s", st.contentFiles[st.contentSel].rel.c_str());
        } else {
          logf(LogLevel::Error, "シーンを開けません: %s", err.c_str());
        }
      }
      ImGui::SameLine();
      ImGui::TextDisabled("(未保存の変更は破棄されます)");
    }
    ImGui::Separator();
    const bool isPng = hasExtensionNoCase(st.contentFiles[st.contentSel].rel, ".png");
    if (isPng) {
      // Image preview (PNG): decoded with WIC and uploaded as a D3D12 texture on first use.
      int iw = 0, ih = 0;
      const ImTextureID tid = loadTextureCached(st, dx, st.contentFiles[st.contentSel].full, iw, ih);
      if (tid != 0 && iw > 0 && ih > 0) {
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        float scale = std::min(avail.x / static_cast<float>(iw), (avail.y - UI(22)) / static_cast<float>(ih));
        scale = std::max(scale, 0.05f);
        scale = std::min(scale, 1.0f);
        const ImVec2 drawSize(static_cast<float>(iw) * scale, static_cast<float>(ih) * scale);
        ImGui::TextDisabled("%d x %d  (%.0f%%)  %s", iw, ih, scale * 100.0f, st.contentFiles[st.contentSel].rel.c_str());
        const ImVec2 cur = ImGui::GetCursorPos();
        ImGui::SetCursorPos(ImVec2(cur.x + std::max(0.0f, (avail.x - drawSize.x) * 0.5f), cur.y));
        ImGui::Image(ImTextureRef(tid), drawSize);
      } else {
        ImGui::TextDisabled("画像をプレビューできませんでした");
      }
    } else {
      ImGui::BeginChild("##preview_text", ImVec2(0, 0), ImGuiChildFlags_None);
      ImGui::TextUnformatted(st.previewText.c_str());
      ImGui::EndChild();
    }
  } else {
    ImGui::TextDisabled("ファイルを選択するとプレビューを表示します");
  }
  ImGui::EndChild();
}

// ============================================================================
// Bottom panel: Playtest hub
// ============================================================================

static void runStudioPlaytest(StudioState& st) {
  static const char* kBotNames[3] = {"greedy", "idle", "wander"};
  const std::string botName = kBotNames[std::clamp(st.ptBotIdx, 0, 2)];
  try {
    studioLog(LogLevel::Info, "ヘッドレス自動プレイを実行中...");
    HeadlessResult res = runHeadlessPlaytest(st.sceneDef, botName, st.ptFrames, relToRoot(st.scenePath), "sim");
    st.ptReport = res.report;
    st.ptHasReport = true;
    st.ptPassed = res.pt.passed(res.game);
    st.ptSummary = res.pt.summary(res.game);

    // Save the report next to the other reports so teammates / AI can read it.
    const std::string outRel = "reports/studio_playtest.json";
    const std::string outAbs = pathInRoot(outRel);
    std::error_code ec;
    fs::create_directories(fs::path(outAbs).parent_path(), ec);
    std::ofstream f(fs::path(outAbs), std::ios::binary | std::ios::trunc);
    if (f) f << st.ptReport.dump(2) << "\n";
    st.ptReportPath = outRel;
    st.contentDirty = true;
    logf(st.ptPassed ? LogLevel::Success : LogLevel::Error, "%s", st.ptSummary.c_str());
    logf(LogLevel::Info, "レポートを保存: %s", outRel.c_str());
  } catch (const std::exception& e) {
    logf(LogLevel::Error, "プレイテスト実行エラー: %s", e.what());
  }
}

static void drawPlaytestTab(StudioState& st) {
  static const char* kBotLabels[3] = {"greedy (最寄りへ)", "idle (何もしない)", "wander (ランダム)"};
  ImGui::BeginChild("##pt_left", ImVec2(UI(360), 0), ImGuiChildFlags_Borders);
  ImGui::TextColored(kColMuted, "ヘッドレス自動テストプレイ（現在のシーン内容で実行）");
  ImGui::SetNextItemWidth(UI(170));
  ImGui::Combo("ボット", &st.ptBotIdx, kBotLabels, 3);
  ImGui::SetNextItemWidth(UI(120));
  ImGui::InputInt("最大フレーム", &st.ptFrames, 60, 600);
  st.ptFrames = std::clamp(st.ptFrames, 1, 36000);
  ImGui::PushStyleColor(ImGuiCol_Button, kColAccent);
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kColAccentHover);
  if (ImGui::Button("▶ 自動プレイを実行", ImVec2(UI(190), UI(30)))) runStudioPlaytest(st);
  ImGui::PopStyleColor(2);
  ImGui::TextDisabled("レポート保存先: reports/studio_playtest.json");
  ImGui::Separator();

  if (!st.ptHasReport) {
    ImGui::TextWrapped("まだ実行されていません。\nボットを選んで「自動プレイを実行」を押すと、ゲームを最後まで自動でプレイし、\n収集・境界・接地・NaN・スタックの観点で合否を判定します。");
  } else {
    ImGui::TextColored(st.ptPassed ? kColOk : kColBad, "%s", st.ptPassed ? "PASS — 全チェック合格" : "FAIL — 不合格あり");
    const Json& rep = st.ptReport;
    ImGui::Text("収集: %d / %d    フレーム: %d (%.2f 秒)", rep.at("collectibles").at("collected").i(0),
                rep.at("collectibles").at("total").i(0), rep.at("frames").i(0), rep.at("simSeconds").number(0.0));
    ImGui::Text("走行距離: %.1f    軌跡ハッシュ: %s", rep.at("distanceTraveled").number(0.0),
                rep.at("metrics").at("stateHash").string("-").c_str());
    const int nTrig = rep.has("triggerEvents") && rep.at("triggerEvents").isArray() ? (int)rep.at("triggerEvents").size() : 0;
    const int nCont = rep.has("contactEvents") && rep.at("contactEvents").isArray() ? (int)rep.at("contactEvents").size() : 0;
    const int nSnd = rep.has("soundEvents") && rep.at("soundEvents").isArray() ? (int)rep.at("soundEvents").size() : 0;
    ImGui::Text("トリガーイベント: %d 件    接触イベント: %d 件    サウンドイベント: %d 件", nTrig, nCont, nSnd);
    ImGui::TextDisabled("レポート: %s", st.ptReportPath.c_str());
  }
  ImGui::EndChild();

  ImGui::SameLine();
  ImGui::BeginChild("##pt_right", ImVec2(0, 0), ImGuiChildFlags_Borders);
  if (!st.ptHasReport) {
    ImGui::TextDisabled("ここにチェック結果と収集イベントが表示されます");
  } else {
    // Checks list on the left half, events on the right half.
    const float halfW = (ImGui::GetContentRegionAvail().x - UI(8)) * 0.55f;
    ImGui::BeginChild("##pt_checks", ImVec2(halfW, 0), ImGuiChildFlags_None);
    ImGui::TextColored(kColMuted, "チェック項目");
    if (st.ptReport.has("checks") && st.ptReport.at("checks").isArray()) {
      for (const Json& c : st.ptReport.at("checks").arrayValue) {
        const bool ok = c.at("passed").boolean(false);
        ImGui::TextColored(ok ? kColOk : kColBad, "%s %s", ok ? "PASS" : "FAIL", c.at("name").string("").c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s", c.at("detail").string("").c_str());
      }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##pt_events", ImVec2(0, 0), ImGuiChildFlags_None);
    ImGui::TextColored(kColMuted, "収集イベント");
    if (st.ptReport.has("events") && st.ptReport.at("events").isArray()) {
      if (ImGui::BeginTable("##evt", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("結晶");
        ImGui::TableSetupColumn("フレーム");
        ImGui::TableSetupColumn("時刻 (s)");
        ImGui::TableHeadersRow();
        for (const Json& ev : st.ptReport.at("events").arrayValue) {
          ImGui::TableNextRow();
          ImGui::TableSetColumnIndex(0);
          ImGui::TextUnformatted(ev.at("orb").string("").c_str());
          ImGui::TableSetColumnIndex(1);
          ImGui::Text("%d", ev.at("frame").i(0));
          ImGui::TableSetColumnIndex(2);
          ImGui::Text("%.2f", ev.at("time").number(0.0));
        }
        ImGui::EndTable();
      }
    }
    ImGui::EndChild();
  }
  ImGui::EndChild();
}

// ============================================================================
// Bottom panel: Replay (input recording, playback, frame scrubbing, collider overlay)
// ============================================================================

static void drawReplayTab(StudioState& st) {
  const std::string replayRel = "replays/studio_replay.json";
  const std::string replayAbs = pathInRoot(replayRel);

  ImGui::BeginChild("##rp_left", ImVec2(UI(470), 0), ImGuiChildFlags_Borders);
  ImGui::TextColored(kColMuted, "入力の録画・リプレイ（決定論的・JSON スクリプト）");
  if (!st.recording) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.62f, 0.20f, 0.20f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.74f, 0.25f, 0.25f, 1.0f));
    if (ImGui::Button("● 録画開始", ImVec2(UI(140), UI(28)))) {
      st.recordFrames.clear();
      st.recording = true;
      st.useReplayInput = false;
      st.game.load(st.sceneDef);
      st.soundCursor = 0;
      st.playMode = 1;
      st.stepOnce = false;
      if (st.audioReady) st.audio.startBgm();
      if (st.controlIdx != 0) {
        try {
          st.bot.init(st.controlName(), st.game.scene.seed);
        } catch (...) {
        }
      }
      studioLog(LogLevel::Info, "入力の録画を開始しました（手動またはボットで再生中）");
    }
    ImGui::PopStyleColor(2);
  } else {
    ImGui::PushStyleColor(ImGuiCol_Button, kColStop);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kColStopHover);
    if (ImGui::Button("■ 録画停止して保存", ImVec2(UI(190), UI(28)))) {
      st.recording = false;
      st.replayFrames = st.recordFrames;
      st.hasReplay = !st.replayFrames.empty();
      st.replayFrame = (int)st.replayFrames.size();
      if (st.hasReplay) {
        try {
          saveInputScript(replayAbs, st.sceneDef.name, st.replayFrames);
          logf(LogLevel::Success, "入力スクリプトを保存しました: %s (%d フレーム)", replayRel.c_str(),
               (int)st.replayFrames.size());
          st.contentDirty = true;
        } catch (const std::exception& e) {
          logf(LogLevel::Error, "入力スクリプトの保存に失敗: %s", e.what());
        }
      }
    }
    ImGui::PopStyleColor(2);
  }
  ImGui::SameLine();
  if (st.recording) ImGui::TextColored(kColBad, "● 録画中: %d フレーム", (int)st.recordFrames.size());
  else ImGui::TextDisabled("保存先: %s", replayRel.c_str());

  if (ImGui::Button("読込", ImVec2(UI(90), 0))) {
    try {
      InputScript sc = loadInputScript(replayAbs);
      st.replayFrames = sc.frames;
      st.hasReplay = !st.replayFrames.empty();
      st.replayFrame = 0;
      st.recording = false;
      logf(LogLevel::Success, "入力スクリプトを読み込みました: %s (%d フレーム)", replayRel.c_str(),
           (int)st.replayFrames.size());
    } catch (const std::exception& e) {
      logf(LogLevel::Error, "入力スクリプトを読み込めません: %s", e.what());
    }
  }
  ImGui::SameLine();
  ImGui::BeginDisabled(!st.hasReplay);
  if (ImGui::Button("上書き保存", ImVec2(UI(110), 0))) {
    try {
      saveInputScript(replayAbs, st.sceneDef.name, st.replayFrames);
      logf(LogLevel::Success, "入力スクリプトを保存しました: %s", replayRel.c_str());
    } catch (const std::exception& e) {
      logf(LogLevel::Error, "入力スクリプトの保存に失敗: %s", e.what());
    }
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  bool replayToggle = st.useReplayInput;
  if (ImGui::Checkbox("再生にリプレイ入力を使う", &replayToggle)) {
    if (replayToggle && !st.hasReplay) {
      studioLog(LogLevel::Warning, "リプレイがありません（録画するか読込してください）");
    } else {
      st.useReplayInput = replayToggle;
      st.recording = false;
      st.game.load(st.sceneDef);
      st.replayFrame = 0;
      st.playMode = 0;
      st.stepOnce = false;
      if (st.useReplayInput)
        logf(LogLevel::Info, "リプレイ入力を有効にしました (%d フレーム) — 再生で再生します", (int)st.replayFrames.size());
    }
  }
  ImGui::Separator();

  // Timeline scrubber: drags re-simulate from frame 0 to the target frame with the recorded inputs.
  ImGui::BeginDisabled(!st.hasReplay);
  int frameSel = st.replayFrame;
  ImGui::SetNextItemWidth(UI(-1));
  ImGui::SliderInt("##replayFrame", &frameSel, 0, st.hasReplay ? (int)st.replayFrames.size() : 0);
  if (ImGui::IsItemActive() && frameSel != st.replayFrame) applyReplayToFrame(st, frameSel);
  ImGui::BeginDisabled(st.replayFrame <= 0);
  if (ImGui::Button("|< 先頭", ImVec2(UI(74), 0))) applyReplayToFrame(st, 0);
  ImGui::SameLine();
  if (ImGui::Button("< 戻る", ImVec2(UI(70), 0))) applyReplayToFrame(st, st.replayFrame - 1);
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::BeginDisabled(st.replayFrame >= (int)st.replayFrames.size());
  if (ImGui::Button("進む >", ImVec2(UI(70), 0))) applyReplayToFrame(st, st.replayFrame + 1);
  ImGui::SameLine();
  if (ImGui::Button("最後 >|", ImVec2(UI(74), 0))) applyReplayToFrame(st, (int)st.replayFrames.size());
  ImGui::EndDisabled();
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::Text("フレーム %d / %d", st.replayFrame, (int)st.replayFrames.size());
  ImGui::Separator();
  ImGui::Checkbox("HUDを表示", &st.showHud);
  ImGui::SameLine();
  ImGui::Checkbox("コライダーを表示 (ワイヤーフレーム)", &st.showColliders);
  ImGui::SameLine();
  ImGui::Checkbox("デバッグ情報 (FPS/座標)", &st.showDebugOverlay);
  ImGui::SameLine();
  ImGui::TextColored(kColMuted, "黄=固体箱  水=動的球  紫=トリガー  緑=プレイヤー");
  ImGui::EndChild();

  ImGui::SameLine();
  ImGui::BeginChild("##rp_right", ImVec2(0, 0), ImGuiChildFlags_Borders);
  ImGui::TextColored(kColMuted, "使い方");
  ImGui::TextWrapped(
      "1. 「録画開始」で再生が始まります（手動操作またはボット）。\n"
      "2. 「録画停止して保存」で入力を replays/studio_replay.json に保存します。\n"
      "3. 「再生にリプレイ入力を使う」を ON にして「再生」を押すと、同じ入力が同じ軌跡で再現されます。\n"
      "4. スライダーや < > ボタンで任意のフレームまでシミュレーションを進めて確認できます（全フレームを再計算して一時停止）。");
  ImGui::Separator();
  ImGui::Text("最終入力: x=%.2f z=%.2f jump=%s lookX=%.2f lookY=%.2f", st.lastInput.x, st.lastInput.z,
              st.lastInput.jump ? "true" : "false", st.lastInput.lookX, st.lastInput.lookY);
  ImGui::Text("カメラ: %s (yaw %.0f / pitch %.0f 度)  接地: %s", st.sceneDef.camera.mode.c_str(),
              st.game.cameraYaw() * 57.29578f, st.game.cameraPitch() * 57.29578f, st.game.playerGrounded ? "true" : "false");
  ImGui::Text("ゲームパッド: %s", st.pad.connected ? "接続済み (左スティック移動 / 右スティックカメラ / A ジャンプ / Start リセット)"
                                                 : "未接続");
  ImGui::Text("オーディオ: %s", st.audioReady ? "準備完了" : "無効（デバイスなし・無音）");
  ImGui::SeparatorText("実行時イベント");
  ImGui::Text("トリガー: %d 件  接触: %d 件  収集: %d 件  サウンド: %d 件", (int)st.game.triggerEvents.size(),
              (int)st.game.contactEvents.size(), (int)st.game.events.size(), (int)st.game.soundEvents.size());
  int shownT = 0;
  for (int i = (int)st.game.triggerEvents.size() - 1; i >= 0 && shownT < 5; --i, ++shownT) {
    const TriggerEvent& ev = st.game.triggerEvents[i];
    ImGui::TextDisabled("  [%d] trigger %s: %s", ev.frame, ev.entityId.c_str(), ev.phase.c_str());
  }
  int shownC = 0;
  for (int i = (int)st.game.contactEvents.size() - 1; i >= 0 && shownC < 5; --i, ++shownC) {
    const ContactEvent& ev = st.game.contactEvents[i];
    ImGui::TextDisabled("  [%d] contact %s <-> %s: %s", ev.frame, ev.entityAId.c_str(), ev.entityBId.c_str(),
                        ev.phase.c_str());
  }
  ImGui::EndChild();
}

// ============================================================================
// Bottom panel: Change review (read-only git status / diff stat / recent commits)
// ============================================================================

static void drawReviewTab(StudioState& st) {
  if (ImGui::SmallButton("更新")) st.reviewDirty = true;
  ImGui::SameLine();
  ImGui::TextDisabled("変更レビュー: 現在のブランチ・変更ファイル・差分統計・直近コミット（読み取り専用 / git 必須）");
  ImGui::Separator();
  if (st.reviewDirty || (st.uiFrame % 180) == 0) {
    const std::string qroot = "\"" + g_rootDir + "\"";
    const std::string cmd = "cmd /c \"chcp 65001>nul & git -C " + qroot + " status --short --branch & echo. & git -C " +
                            qroot + " diff --stat & echo. & git -C " + qroot + " log --oneline -8\"";
    st.reviewText = runCommandCapture(cmd);
    st.reviewDirty = false;
  }
  ImGui::BeginChild("##review_scroll", ImVec2(0, 0), ImGuiChildFlags_None);
  ImGui::TextUnformatted(st.reviewText.c_str());
  ImGui::EndChild();
}

// ============================================================================
// Bottom panel: Console
// ============================================================================

static void drawConsoleTab(StudioState& st) {
  (void)st;
  if (ImGui::SmallButton("クリア")) g_log.clear();
  ImGui::SameLine();
  ImGui::TextDisabled("%d 行   (エラー・警告・操作ログを表示)", (int)g_log.size());
  ImGui::Separator();
  ImGui::BeginChild("##console_scroll", ImVec2(0, 0), ImGuiChildFlags_None);
  for (const LogLine& l : g_log) {
    const char* lvl = l.level == LogLevel::Info ? "INFO" : (l.level == LogLevel::Success ? " OK " : (l.level == LogLevel::Warning ? "WARN" : "ERR "));
    const ImVec4 col = l.level == LogLevel::Info ? ImVec4(0.72f, 0.75f, 0.80f, 1.0f)
                       : l.level == LogLevel::Success ? kColOk
                       : l.level == LogLevel::Warning ? kColWarn : kColBad;
    ImGui::TextDisabled("%s", l.time.c_str());
    ImGui::SameLine(0, UI(8));
    ImGui::TextColored(col, "[%s]", lvl);
    ImGui::SameLine(0, UI(8));
    ImGui::TextUnformatted(l.text.c_str());
  }
  if (g_logScrollToBottom) {
    ImGui::SetScrollHereY(1.0f);
    g_logScrollToBottom = false;
  }
  ImGui::EndChild();
}

// ============================================================================
// Bottom panel: AI notes (tasks for the AI from a human)
// ============================================================================

static void drawNotesTab(StudioState& st) {
  ImGui::BeginChild("##notes_left", ImVec2(UI(440), 0), ImGuiChildFlags_Borders);
  ImGui::TextColored(kColMuted, "AI への依頼メモ（保存すると ai_notes.json に追記されます）");
  ImGui::Checkbox("選択中のエンティティに紐付ける", &st.noteAttach);
  std::string attachTo = (st.noteAttach && st.selected >= 0 && st.selected < (int)st.sceneDef.entities.size())
                             ? st.sceneDef.entities[st.selected].id
                             : std::string("(なし)");
  ImGui::SameLine();
  ImGui::TextDisabled("→ %s", attachTo.c_str());
  ImGui::InputTextMultiline("##noteText", st.noteText, sizeof(st.noteText), ImVec2(-1, UI(72)));
  ImGui::BeginDisabled(st.noteText[0] == '\0');
  ImGui::PushStyleColor(ImGuiCol_Button, kColAccent);
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kColAccentHover);
  if (ImGui::Button("メモを保存", ImVec2(UI(140), 0))) {
    Json note = Json::makeObject();
    const long long t = (long long)std::time(nullptr);
    note.set("id", Json::makeString("note_" + std::to_string(t)));
    note.set("created", Json::makeString(dateTimeString()));
    note.set("scene", Json::makeString(relToRoot(st.scenePath)));
    note.set("entity", Json::makeString(attachTo == "(なし)" ? std::string() : attachTo));
    note.set("text", Json::makeString(std::string(st.noteText)));
    st.notes.push_back(note);
    if (saveNotesFile(st)) {
      logf(LogLevel::Success, "AIメモを保存しました: %s", st.noteText);
      st.noteText[0] = '\0';
      st.contentDirty = true;
    } else {
      studioLog(LogLevel::Error, "ai_notes.json の保存に失敗しました");
    }
  }
  ImGui::PopStyleColor(2);
  ImGui::EndDisabled();
  ImGui::EndChild();

  ImGui::SameLine();
  ImGui::BeginChild("##notes_right", ImVec2(0, 0), ImGuiChildFlags_Borders);
  ImGui::TextColored(kColMuted, "保存済みメモ: %d 件  (ai_notes.json)", (int)st.notes.size());
  ImGui::Separator();
  for (int i = (int)st.notes.size() - 1; i >= 0; --i) {
    const Json& n = st.notes[i];
    const std::string ent = n.has("entity") ? n.at("entity").string("") : std::string();
    ImGui::TextDisabled("%s  %s", n.has("created") ? n.at("created").string("").c_str() : "",
                        ent.empty() ? "" : ("対象: " + ent).c_str());
    ImGui::TextWrapped("%s", n.has("text") ? n.at("text").string("").c_str() : "");
    if (i > 0) ImGui::Separator();
  }
  ImGui::EndChild();
}

// ============================================================================
// Bottom panel: Settings (volumes, language, key bindings, save/load slot 1, game flow notes)
// ============================================================================

static void drawSettingsTab(StudioState& st) {
  const std::string settingsPath = pathInRoot("settings.json");
  const std::string savePath = pathInRoot("saves/slot1.json");
  bool settingsChanged = false;

  ImGui::BeginChild("##set_left", ImVec2(UI(460), 0), ImGuiChildFlags_Borders);
  ImGui::TextColored(kColMuted, "サウンド音量（settings.json・即時反映）");
  ImGui::SetNextItemWidth(UI(230));
  if (ImGui::SliderFloat("マスター音量", &st.volMaster, 0.0f, 1.0f, "%.2f")) {
    st.settings.masterVolume = st.volMaster;
    settingsChanged = true;
  }
  ImGui::SetNextItemWidth(UI(230));
  if (ImGui::SliderFloat("BGM 音量", &st.volBgm, 0.0f, 1.0f, "%.2f")) {
    st.settings.bgmVolume = st.volBgm;
    settingsChanged = true;
  }
  ImGui::SetNextItemWidth(UI(230));
  if (ImGui::SliderFloat("SE 音量", &st.volSfx, 0.0f, 1.0f, "%.2f")) {
    st.settings.sfxVolume = st.volSfx;
    settingsChanged = true;
  }
  if (settingsChanged) st.audio.setVolumes(st.volMaster, st.volBgm, st.volSfx);
  ImGui::Separator();
  ImGui::TextColored(kColMuted, "言語（HUD の textKey を locales/<lang>.json から解決）");
  static const char* kLangKeys[2] = {"ja", "en"};
  static const char* kLangLabels[2] = {"ja (日本語)", "en (English)"};
  int langIdx = st.settings.language == "en" ? 1 : 0;
  ImGui::SetNextItemWidth(UI(200));
  if (ImGui::Combo("言語", &langIdx, kLangLabels, 2)) {
    st.settings.language = kLangKeys[langIdx];
    if (!st.loc.load(st.settings.language, g_rootDir))
      logf(LogLevel::Warning, "locales/%s.json が見つかりません（scene の text を使用）", st.settings.language.c_str());
    settingsChanged = true;
    logf(LogLevel::Info, "言語を %s に変更しました", st.settings.language.c_str());
  }
  ImGui::Separator();
  ImGui::TextColored(kColMuted, "描画（settings.json・play に反映）");
  if (ImGui::Checkbox("垂直同期 (vsync)", &st.settings.vsync)) settingsChanged = true;
  ImGui::SetNextItemWidth(UI(230));
  int fpsLimit = st.settings.fpsLimit;
  if (ImGui::SliderInt("FPS上限 (0=無制限)", &fpsLimit, 0, 300)) {
    st.settings.fpsLimit = fpsLimit;
    settingsChanged = true;
  }
  int qCount = 0;
  const char* const* qNames = qualityNames(qCount);
  int qIdx = 0;
  for (int i = 0; i < qCount; ++i) {
    if (st.settings.quality == qNames[i]) qIdx = i;
  }
  static const char* kQualityLabels[4] = {"低 (low)", "中 (medium)", "高 (high・既定)", "最高 (ultra)"};
  ImGui::SetNextItemWidth(UI(230));
  if (ImGui::Combo("画質プリセット", &qIdx, kQualityLabels, qCount)) {
    st.settings.quality = qNames[qIdx];
    st.settings.internalResolution = defaultInternalResolutionFor(st.settings.quality);
    settingsChanged = true;
    logf(LogLevel::Info, "画質プリセット: %s (内部解像度 %d%%)", st.settings.quality.c_str(), st.settings.internalResolution);
  }
  ImGui::SetNextItemWidth(UI(230));
  int internalRes = st.settings.internalResolution;
  if (ImGui::SliderInt("内部解像度 (%)", &internalRes, 50, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
    st.settings.internalResolution = internalRes;
    settingsChanged = true;
  }
  if (ImGui::Checkbox("フルスクリーンで起動 (play)", &st.settings.fullscreen)) settingsChanged = true;
  ImGui::TextDisabled("プリセットごとの変更点は README の表を参照（play に反映。watch は既定 high / 100%）");
  ImGui::Separator();
  ImGui::TextColored(kColMuted, "キー設定（手動プレイ / Studio 手動操作に反映）");
  int nAct = 0;
  const KeyActionDef* acts = keyActionDefs(nAct);
  int nKeys = 0;
  const char* const* keys = keyNameChoices(nKeys);
  for (int i = 0; i < nAct; ++i) {
    std::string* slot = findKeySlot(st.settings, acts[i].id);
    if (!slot) continue;
    int cur = 0;
    for (int k = 0; k < nKeys; ++k) {
      if (*slot == keys[k]) {
        cur = k;
        break;
      }
    }
    ImGui::PushID(i + 300);
    ImGui::SetNextItemWidth(UI(120));
    if (ImGui::Combo(acts[i].label, &cur, keys, nKeys)) {
      *slot = keys[cur];
      settingsChanged = true;
      logf(LogLevel::Info, "キー設定: %s → %s", acts[i].label, slot->c_str());
    }
    ImGui::PopID();
  }
  ImGui::TextDisabled("設定保存先: settings.json（AI が直接編集しても OK）");
  ImGui::EndChild();

  ImGui::SameLine();
  ImGui::BeginChild("##set_right", ImVec2(0, 0), ImGuiChildFlags_Borders);
  ImGui::TextColored(kColMuted, "セーブ / ロード（スロット 1: saves/slot1.json）");
  ImGui::TextWrapped(
      "現在のシミュレーション状態（プレイヤー位置・取得済み結晶・トリガー・動く球）を JSON で保存し、一時停止状態で復元します。"
      "手動プレイでは F5 でセーブ、F9 でロードできます。");
  if (ImGui::Button("スロット1にセーブ", ImVec2(UI(180), UI(30)))) {
    if (writeSaveFile(savePath, st.game))
      logf(LogLevel::Success, "セーブしました: saves/slot1.json (frame %d, 収集 %d/%d)", st.game.frame, st.game.collected,
           st.game.totalOrbs);
    else
      studioLog(LogLevel::Error, "セーブに失敗しました");
  }
  ImGui::SameLine();
  if (ImGui::Button("スロット1をロード", ImVec2(UI(180), UI(30)))) {
    std::string err;
    if (readSaveFile(savePath, st.game, err)) {
      st.playMode = 2;
      st.stepOnce = false;
      st.recording = false;
      st.soundCursor = st.game.soundEvents.size();
      if (st.audioReady) st.audio.stopBgm(0.2f);
      logf(LogLevel::Success, "ロードしました: saves/slot1.json (frame %d, 収集 %d/%d, クリア=%s)", st.game.frame,
           st.game.collected, st.game.totalOrbs, st.game.cleared ? "true" : "false");
    } else {
      logf(LogLevel::Error, "ロードに失敗しました: %s", err.c_str());
    }
  }
  ImGui::TextDisabled("セーブファイル: %s", relToRoot(savePath).c_str());
  ImGui::Separator();
  ImGui::TextColored(kColMuted, "ゲームフロー");
  ImGui::TextWrapped(
      "・手動プレイ（AIEngine.exe play）: タイトル画面 → Space/Enter でスタート → プレイ → クリア表示 → R でリトライ。P で一時停止。\n"
      "・watch / sim（ボット）と Studio 再生は、そのままプレイ開始（タイトル画面なし）。\n"
      "・HUD の表示条件: always / playing / cleared / notCleared / paused / title。\n"
      "・言語と音量は settings.json に保存され、ランタイム起動時にも読み込まれます。");
  ImGui::Separator();
  ImGui::TextDisabled("設定ファイル: %s", relToRoot(settingsPath).c_str());
  ImGui::EndChild();

  if (settingsChanged) {
    if (!saveSettings(st.settings, settingsPath)) studioLog(LogLevel::Warning, "settings.json の保存に失敗しました");
  }
}

// ============================================================================
// Bottom panel container
// ============================================================================

static void drawBottomPanel(StudioState& st, Dx12Host& dx, const ImVec2& pos, const ImVec2& size) {
  ImGui::SetNextWindowPos(pos);
  ImGui::SetNextWindowSize(size);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(UI(4), UI(2)));
  ImGui::Begin("##bottom", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoBringToFrontOnFocus);
  ImGui::PopStyleVar();
  if (ImGui::BeginTabBar("##bottomTabs", ImGuiTabBarFlags_None)) {
    if (ImGui::BeginTabItem("コンテンツ")) {
      drawContentTab(st, dx);
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("プレイテスト")) {
      drawPlaytestTab(st);
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("リプレイ")) {
      drawReplayTab(st);
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("設定")) {
      drawSettingsTab(st);
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("レビュー")) {
      drawReviewTab(st);
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("コンソール")) {
      drawConsoleTab(st);
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("AIメモ")) {
      drawNotesTab(st);
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
  ImGui::End();
}

// ============================================================================
// Help modal
// ============================================================================

static void drawHelpModal(StudioState& st) {
  if (st.showHelp) {
    ImGui::OpenPopup("操作説明");
    st.showHelp = false;
  }
  if (ImGui::BeginPopupModal("操作説明", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted(
        "AIEngine Studio — UE / Unity のエディタ構成を参考にした編集画面\n"
        "\n"
        "【再生コントロール（上部ツールバー）】\n"
        "  ▶ 再生 / ■ 停止 : シミュレーションの開始・停止（停止で初期状態に戻ります）\n"
        "  || 一時停止      : 再生を一時停止 / 再開\n"
        "  >| 1コマ進む     : 一時停止中に 1 フレームだけ進めます\n"
        "  リセット         : シーンを初期状態に戻します\n"
        "  操作             : 手動（WASD / 矢印 / Space）またはボット自動プレイ\n"
        "\n"
        "【ビューポート（中央）】\n"
        "  停止中はエディタカメラ：右ドラッグで回転、中ドラッグで平行移動、ホイールでズーム\n"
        "  エンティティ選択中は上部のモードバーでギズモ切替：W=移動 / E=回転(Y) / R=スケール（左ドラッグ、Esc・右クリックで取消）\n"
        "  再生中はゲームカメラに切り替わります\n"
        "\n"
        "【ヒエラルキー（左）／インスペクター（右）】\n"
        "  エンティティを選択すると、右で全パラメータを数値ドラッグ／カラーピッカーで調整できます\n"
        "  変更は即座にビューポートへ反映されます。「保存 (Ctrl+S)」でシーン JSON に書き戻します\n"
        "  シーン設定の「フロー (flow)」で titleScreen / nextScene / nextDelay / flow.events を編集できます\n"
        "  再生中に nextScene の遷移が発火すると次のシーンを読み込んで再生を続けます（未保存の編集がある間は保留）\n"
        "\n"
        "【下部タブ】\n"
        "  コンテンツ : scenes / shaders / shots / reports のファイル一覧とプレビュー\n"
        "  プレイテスト : ボットを選んでヘッドレス自動プレイを実行し、合否とイベントを確認\n"
        "  コンソール : 操作ログ・エラー\n"
        "  AIメモ     : 気づいた点をメモして保存すると ai_notes.json に追記され、AI が読みます\n");
    ImGui::Separator();
    if (ImGui::Button("閉じる", ImVec2(UI(120), 0))) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
}

// ============================================================================
// Simulation stepping (human input or bot)
// ============================================================================

static ImGuiKey imguiKeyFromVk(int vk) {
  if (vk >= 'A' && vk <= 'Z') return static_cast<ImGuiKey>(ImGuiKey_A + (vk - 'A'));
  if (vk >= '0' && vk <= '9') return static_cast<ImGuiKey>(ImGuiKey_0 + (vk - '0'));
  switch (vk) {
    case VK_SPACE: return ImGuiKey_Space;
    case VK_RETURN: return ImGuiKey_Enter;
    case VK_ESCAPE: return ImGuiKey_Escape;
    case VK_UP: return ImGuiKey_UpArrow;
    case VK_DOWN: return ImGuiKey_DownArrow;
    case VK_LEFT: return ImGuiKey_LeftArrow;
    case VK_RIGHT: return ImGuiKey_RightArrow;
    case VK_TAB: return ImGuiKey_Tab;
    default: break;
  }
  if (vk >= VK_F1 && vk <= VK_F12) return static_cast<ImGuiKey>(ImGuiKey_F1 + (vk - VK_F1));
  return ImGuiKey_None;
}

static void stepSimulation(StudioState& st, bool manualAllowed, bool recordFrame) {
  InputState in;
  if (st.useReplayInput && st.hasReplay) {
    // Drive the simulation from the recorded script (bit-identical replay).
    in = st.replayFrame < (int)st.replayFrames.size() ? st.replayFrames[st.replayFrame] : InputState{};
    st.replayFrame++;
  } else if (st.controlIdx == 0) {
    if (manualAllowed) {
      ImGuiIO& io = ImGui::GetIO();
      // Do not use io.WantCaptureKeyboard here: with keyboard navigation it is true whenever any ImGui
      // window/item is focused, which blocked WASD control after clicking Play. Only block manual input while
      // a text field is being edited (or a popup such as a combo list is open).
      const bool popupOpen = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
      if (!io.WantTextInput && !ImGui::IsAnyItemActive() && !popupOpen) {
        // Key bindings come from settings.json (設定 tab) so rebinding works in Studio and the runtime alike.
        auto kdName = [](const std::string& name) {
          const ImGuiKey k = imguiKeyFromVk(keyNameToVk(name));
          return k != ImGuiKey_None && ImGui::IsKeyDown(k);
        };
        in.x = (kdName(st.settings.keyRight) ? 1.0f : 0.0f) - (kdName(st.settings.keyLeft) ? 1.0f : 0.0f);
        in.z = (kdName(st.settings.keyBack) ? 1.0f : 0.0f) - (kdName(st.settings.keyForward) ? 1.0f : 0.0f);
        in.jump = kdName(st.settings.keyJump);
        in.lookX = (kdName(st.settings.keyCamRight) ? 1.0f : 0.0f) - (kdName(st.settings.keyCamLeft) ? 1.0f : 0.0f);
        mergeGamepad(in, st.pad);
      }
    }
  } else {
    if (!st.game.cleared) {
      try {
        in = st.bot.decide(st.game);
      } catch (...) {
      }
    }
  }
  st.lastInput = in;
  st.game.step(in, kFixedDt);
  if (recordFrame && st.recording) st.recordFrames.push_back(in);
  // flow.nextScene: after the clear delay elapses, Studio loads the next scene and keeps playing (see helper).
  handleSceneTransitionRequest(st);
}

// ============================================================================
// Frame composition (all panels, fixed editor layout)
// ============================================================================

static void updateExternalReload(StudioState& st) {
  const uint64_t m = fileMtime(st.scenePath);
  if (m == 0 || m == st.sceneMtime) return;
  if (st.dirty) return;  // keep local unsaved edits; will reload after save (mtime refreshed)
  std::string err;
  if (openSceneFile(st, st.scenePath, true, err)) {
    logf(LogLevel::Success, "外部変更を検知してシーンを再読込しました（AI / 他メンバーの編集）: %s", relToRoot(st.scenePath).c_str());
    st.contentDirty = true;
    st.ptHasReport = false;
  } else {
    st.sceneMtime = m;  // avoid spamming the same broken file; retry when it changes again
    logf(LogLevel::Error, "外部変更の再読込に失敗しました: %s", err.c_str());
  }
}

static void updateWindowTitle(StudioState& st, HWND hwnd) {
  const std::string title = "AIEngine Studio - " + st.sceneDef.name + (st.dirty ? " *" : "");
  if (title != st.windowTitle) {
    st.windowTitle = title;
    SetWindowTextW(hwnd, toWide(title).c_str());
  }
}

static void drawStudioUI(StudioState& st, Dx12Host& dx, SceneGpu& sceneGpu, HWND hwnd) {
  ImGuiIO& io = ImGui::GetIO();
  const float W = io.DisplaySize.x;
  const float H = io.DisplaySize.y;

  // Keyboard shortcut: Ctrl+S saves the scene.
  if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S)) {
    if (saveSceneFile(st)) st.contentDirty = true;
  }

  drawMenuBar(st);
  const float menuH = ImGui::GetFrameHeight();
  const float toolbarH = UI(42);
  const float statusH = UI(26);
  const float bottomH = clampf(H * 36.5f / 100.0f, UI(150), UI(420));
  const float leftW = clampf(W * 0.16f, UI(220), UI(360));
  const float rightW = clampf(W * 0.225f, UI(300), UI(460));

  drawToolbar(st, menuH, W, toolbarH);
  const float topY = menuH + toolbarH;
  const float bottomY = H - statusH - bottomH;
  const float bodyH = std::max(UI(120), bottomY - topY);
  const float centerX = leftW;
  const float centerW = std::max(UI(200), W - leftW - rightW);

  drawHierarchy(st, ImVec2(0, topY), ImVec2(leftW, bodyH));
  drawViewport(st, sceneGpu, ImVec2(centerX, topY), ImVec2(centerW, bodyH));
  drawInspector(st, ImVec2(W - rightW, topY), ImVec2(rightW, bodyH));
  drawBottomPanel(st, dx, ImVec2(0, bottomY), ImVec2(W, bottomH));
  drawStatusBar(st, H - statusH, W, statusH);
  drawHelpModal(st);

  // Periodically poll for external scene edits (AI / teammates).
  if ((st.uiFrame % 20) == 0) updateExternalReload(st);
  updateWindowTitle(st, hwnd);
}

// ============================================================================
// main
// ============================================================================

int main(int argc, char** argv) {
  SetConsoleOutputCP(CP_UTF8);
  installCrashHandler("AIEngineStudio");
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  g_exeDirUtf8 = toUtf8(exeDirWide());

  std::string sceneArg = "scenes/collector.json";
  bool helpAsked = false;
  bool gpuDebug = false;
  bool warp = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--help" || a == "-h") helpAsked = true;
    else if (a == "--scene" && i + 1 < argc) sceneArg = argv[++i];
    else if (a == "--gpu-debug") gpuDebug = true;
    else if (a == "--warp") warp = true;
  }
  if (helpAsked) {
    std::printf("AIEngine Studio - native editor GUI (Dear ImGui + Direct3D 12)\n"
                "Usage: AIEngineStudio.exe [--scene <file>] [--gpu-debug] [--warp]\n"
                "  --gpu-debug  enable the D3D12 debug layer (needs Windows Graphics Tools)\n"
                "  --warp       use the WARP software GPU\n"
                "Editor layout: menu + play toolbar, Hierarchy (left), Viewport (center), Inspector (right),\n"
                "Content / Playtest / Console / AI Notes (bottom). Ctrl+S saves the scene back to JSON.\n"
                "Inspector edits are written to the same text JSON the CLI and AI use.\n");
    return 0;
  }

  // ---------- Project root & default scene ----------
  {
    std::error_code ec;
    const fs::path cwd = fs::current_path(ec);
    if (fs::exists(cwd / "scenes" / "collector.json", ec)) g_rootDir = cwd.string();
    else g_rootDir = toUtf8(exeDirWide());
  }
  std::string scenePath;
  {
    std::error_code ec;
    fs::path p = fs::path(toWide(g_rootDir)) / fs::path(sceneArg);
    if (!fs::exists(p, ec)) p = fs::path(toWide(g_exeDirUtf8)) / fs::path(sceneArg);
    scenePath = p.string();
  }

  // ---------- DPI, window, D3D12 ----------
  ImGui_ImplWin32_EnableDpiAwareness();
  const float dpiScale =
      clampf(ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY)), 1.0f, 2.0f);
  g_uiScale = dpiScale;

  // Fit the initial window inside the primary monitor's work area (DPI-aware physical pixels) so the
  // title bar and bottom panels are always visible on 1152p laptops as well as larger displays.
  RECT work{0, 0, 1920, 1080};
  {
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi)) work = mi.rcWork;
  }
  const int workW = work.right - work.left;
  const int workH = work.bottom - work.top;
  int clientW = std::min(static_cast<int>(UI(1600.0f)), workW - static_cast<int>(UI(70.0f)));
  int clientH = std::min(static_cast<int>(UI(900.0f)), workH - static_cast<int>(UI(110.0f)));
  clientW = std::max(clientW, 980);
  clientH = std::max(clientH, 640);

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_CLASSDC;
  wc.lpfnWndProc = studioWndProc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = L"AIEngineStudioWindowClass";
  RegisterClassExW(&wc);

  const DWORD winStyle = WS_OVERLAPPEDWINDOW;
  RECT wr{0, 0, clientW, clientH};
  AdjustWindowRectEx(&wr, winStyle, FALSE, 0);
  const int winW = wr.right - wr.left;
  const int winH = wr.bottom - wr.top;
  const int winX = work.left + std::max(0, (workW - winW) / 2);
  const int winY = work.top + std::max(0, (workH - winH) / 2);
  HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"AIEngine Studio", winStyle, winX, winY, winW, winH, nullptr, nullptr,
                              wc.hInstance, nullptr);
  if (!hwnd) {
    fatalBox("ウィンドウの作成に失敗しました。");
    return 1;
  }

  Dx12Host dx;
  std::string err;
  GpuDeviceOptions gpuOptions;
  gpuOptions.debugLayer = gpuDebug;
  gpuOptions.warp = warp;
  if (!dx.init(hwnd, clientW, clientH, gpuOptions, err)) {
    dx.pollGpuErrors();
    fatalBox("Direct3D 12 の初期化に失敗しました: " + err);
    return 1;
  }
  g_dxPtr = &dx;
  ShowWindow(hwnd, SW_SHOWDEFAULT);
  UpdateWindow(hwnd);

  // ---------- ImGui context, style, fonts, backends ----------
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  // Keyboard navigation stays off: the Studio is mouse-driven and WASD/Space are gameplay keys while playing
  // (nav also makes io.WantCaptureKeyboard true whenever a window is focused).
  io.IniFilename = nullptr;

  ImGuiStyle& style = ImGui::GetStyle();
  ImGui::StyleColorsDark();
  style.WindowRounding = 0.0f;
  style.ChildRounding = UI(2.0f);
  style.FrameRounding = UI(3.0f);
  style.GrabRounding = UI(3.0f);
  style.PopupRounding = UI(2.0f);
  style.ScrollbarRounding = UI(2.0f);
  style.TabRounding = UI(2.0f);
  style.WindowBorderSize = 1.0f;
  style.FrameBorderSize = 0.0f;
  style.ChildBorderSize = 1.0f;
  style.TabBarBorderSize = 1.0f;
  style.WindowPadding = ImVec2(UI(8.0f), UI(6.0f));
  style.FramePadding = ImVec2(UI(6.0f), UI(3.0f));
  style.ItemSpacing = ImVec2(UI(8.0f), UI(5.0f));
  style.ItemInnerSpacing = ImVec2(UI(6.0f), UI(4.0f));
  style.IndentSpacing = UI(16.0f);
  style.ScrollbarSize = UI(12.0f);
  style.SeparatorTextBorderSize = 1.0f;
  style.DisabledAlpha = 0.45f;
  ImVec4* c = style.Colors;
  c[ImGuiCol_Text] = ImVec4(0.88f, 0.89f, 0.92f, 1.0f);
  c[ImGuiCol_TextDisabled] = ImVec4(0.48f, 0.50f, 0.54f, 1.0f);
  c[ImGuiCol_WindowBg] = ImVec4(0.125f, 0.13f, 0.145f, 1.0f);
  c[ImGuiCol_ChildBg] = ImVec4(0.105f, 0.11f, 0.125f, 1.0f);
  c[ImGuiCol_PopupBg] = ImVec4(0.11f, 0.115f, 0.13f, 0.98f);
  c[ImGuiCol_Border] = ImVec4(0.055f, 0.058f, 0.065f, 1.0f);
  c[ImGuiCol_FrameBg] = ImVec4(0.165f, 0.17f, 0.19f, 1.0f);
  c[ImGuiCol_FrameBgHovered] = ImVec4(0.21f, 0.22f, 0.25f, 1.0f);
  c[ImGuiCol_FrameBgActive] = ImVec4(0.25f, 0.26f, 0.30f, 1.0f);
  c[ImGuiCol_TitleBg] = ImVec4(0.10f, 0.105f, 0.12f, 1.0f);
  c[ImGuiCol_TitleBgActive] = ImVec4(0.115f, 0.12f, 0.14f, 1.0f);
  c[ImGuiCol_MenuBarBg] = ImVec4(0.095f, 0.10f, 0.115f, 1.0f);
  c[ImGuiCol_ScrollbarBg] = ImVec4(0.10f, 0.105f, 0.12f, 1.0f);
  c[ImGuiCol_ScrollbarGrab] = ImVec4(0.27f, 0.28f, 0.32f, 1.0f);
  c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.35f, 0.37f, 0.42f, 1.0f);
  c[ImGuiCol_CheckMark] = ImVec4(0.29f, 0.56f, 0.95f, 1.0f);
  c[ImGuiCol_SliderGrab] = ImVec4(0.29f, 0.56f, 0.95f, 1.0f);
  c[ImGuiCol_SliderGrabActive] = ImVec4(0.38f, 0.64f, 1.0f, 1.0f);
  c[ImGuiCol_Button] = ImVec4(0.20f, 0.21f, 0.24f, 1.0f);
  c[ImGuiCol_ButtonHovered] = ImVec4(0.27f, 0.29f, 0.33f, 1.0f);
  c[ImGuiCol_ButtonActive] = ImVec4(0.22f, 0.45f, 0.80f, 1.0f);
  c[ImGuiCol_Header] = ImVec4(0.18f, 0.31f, 0.55f, 0.85f);
  c[ImGuiCol_HeaderHovered] = ImVec4(0.22f, 0.26f, 0.34f, 1.0f);
  c[ImGuiCol_HeaderActive] = ImVec4(0.22f, 0.40f, 0.72f, 1.0f);
  c[ImGuiCol_Separator] = ImVec4(0.22f, 0.23f, 0.26f, 1.0f);
  c[ImGuiCol_Tab] = ImVec4(0.135f, 0.14f, 0.16f, 1.0f);
  c[ImGuiCol_TabHovered] = ImVec4(0.22f, 0.25f, 0.31f, 1.0f);
  c[ImGuiCol_TabSelected] = ImVec4(0.20f, 0.21f, 0.245f, 1.0f);
  c[ImGuiCol_TabSelectedOverline] = ImVec4(0.29f, 0.56f, 0.95f, 1.0f);
  c[ImGuiCol_TabDimmed] = ImVec4(0.12f, 0.125f, 0.14f, 1.0f);
  c[ImGuiCol_TabDimmedSelected] = ImVec4(0.165f, 0.17f, 0.20f, 1.0f);
  c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
  style.ScaleAllSizes(dpiScale);

  // Font: Japanese-capable system font, falling back to other CJK / default fonts.
  style.FontSizeBase = 15.0f * dpiScale;
  ImFont* loadedFont = nullptr;
  const char* fontCandidates[] = {"C:\\Windows\\Fonts\\YuGothM.ttc", "C:\\Windows\\Fonts\\meiryo.ttc",
                                  "C:\\Windows\\Fonts\\msgothic.ttc", "C:\\Windows\\Fonts\\BIZ-UDGothicR.ttc",
                                  "C:\\Windows\\Fonts\\NotoSansJP-VF.ttf", "C:\\Windows\\Fonts\\segoeui.ttf"};
  for (const char* fp : fontCandidates) {
    if (!fileExists(fp)) continue;
    loadedFont = io.Fonts->AddFontFromFileTTF(fp, 0.0f);
    if (loadedFont) {
      studioLog(LogLevel::Info, std::string("UIフォント: ") + fp);
      break;
    }
  }
  if (!loadedFont) {
    io.Fonts->AddFontDefault();
    studioLog(LogLevel::Warning, "日本語フォントが見つかりませんでした（既定フォントを使用）");
  }

  ImGui_ImplWin32_Init(hwnd);
  g_imguiWin32Ready = true;

  ImGui_ImplDX12_InitInfo initInfo{};
  initInfo.Device = dx.device.Get();
  initInfo.CommandQueue = dx.queue.Get();
  initInfo.NumFramesInFlight = kFramesInFlight;
  initInfo.RTVFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
  initInfo.DSVFormat = DXGI_FORMAT_UNKNOWN;
  initInfo.SrvDescriptorHeap = dx.srvHeap.Get();
  initInfo.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* outCpu,
                                     D3D12_GPU_DESCRIPTOR_HANDLE* outGpu) {
    // The allocator lives in Dx12Host; reached through the global pointer.
    g_dxPtr->srvAlloc.alloc(outCpu, outGpu);
  };
  initInfo.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu,
                                    D3D12_GPU_DESCRIPTOR_HANDLE gpu) { g_dxPtr->srvAlloc.free(cpu, gpu); };
  if (!ImGui_ImplDX12_Init(&initInfo)) {
    fatalBox("ImGui の Direct3D 12 バックエンド初期化に失敗しました。");
    return 1;
  }

  // Reserve one SRV descriptor for the SceneGpu viewport texture (never freed while Studio runs).
  D3D12_CPU_DESCRIPTOR_HANDLE vpSrvCpu{};
  D3D12_GPU_DESCRIPTOR_HANDLE vpSrvGpu{};
  dx.srvAlloc.alloc(&vpSrvCpu, &vpSrvGpu);

  // ---------- Scene GPU pass (1280x720 offscreen color target sampled by the viewport) ----------
  SceneGpu sceneGpu;
  try {
    sceneGpu.init(dx.device.Get(), dx.queue.Get(), 1280, 720, studioResolve("shaders/basic.hlsl"), &vpSrvCpu);
  } catch (const std::exception& e) {
    dx.pollGpuErrors();
    fatalBox(std::string("シーン描画の初期化に失敗しました: ") + e.what());
    return 1;
  }

  // ---------- Studio state & initial scene ----------
  StudioState st;
  st.viewportTex = (ImTextureID)vpSrvGpu.ptr;
  std::string openErr;
  studioLog(LogLevel::Info, "AIEngine Studio 0.1 を起動しました");
  logf(LogLevel::Info, "GPU: %s%s  debugLayer=%s", dx.adapterName.c_str(), warp ? " (WARP)" : "",
       dx.debugLayerActive ? "on" : "off");
  dx.pollGpuErrors();
  if (!openSceneFile(st, scenePath, false, openErr)) {
    logf(LogLevel::Error, "シーンの読み込みに失敗: %s", openErr.c_str());
  } else {
    logf(LogLevel::Success, "シーンを読み込みました: %s (%d エンティティ)", relToRoot(scenePath).c_str(),
          (int)st.sceneDef.entities.size());
  }
  st.settings = loadSettings("settings.json");
  st.volMaster = st.settings.masterVolume;
  st.volBgm = st.settings.bgmVolume;
  st.volSfx = st.settings.sfxVolume;
  if (!st.loc.load(st.settings.language, g_rootDir))
    logf(LogLevel::Warning, "locales/%s.json が見つかりません（HUD は scene の text を使用）", st.settings.language.c_str());
  st.audioReady = st.audio.init();
  if (st.audioReady) applyStudioAudioConfig(st);
  else studioLog(LogLevel::Warning, "オーディオデバイスを初期化できませんでした（無音で動作します）");
  loadNotes(st);
  logf(LogLevel::Info, "エディタカメラ: 右ドラッグ=回転 / 中ドラッグ=平行移動 / ホイール=ズーム");

  std::vector<DrawItem> items;
  items.reserve(128);
  bool done = false;
  auto lastSimTime = std::chrono::steady_clock::now();
  double simAccumulator = 0.0;
  const std::string shaderWatchPath = studioResolve("shaders/basic.hlsl");
  uint64_t shaderWatchMtime = fileMtime(shaderWatchPath);
  std::string preloadedScenePath;

  while (!done) {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
      if (msg.message == WM_QUIT) done = true;
    }
    if (done || g_quitRequested) break;
    if (IsIconic(hwnd) || dx.width <= 0 || dx.height <= 0) {
      Sleep(10);
      continue;
    }
    if (FAILED(dx.device->GetDeviceRemovedReason())) {
      studioLog(LogLevel::Error, "GPU デバイスが失われました（デバイスロスト）");
      break;
    }

    // Make sure the previous frame has finished on the GPU before building the UI: UI code may upload
    // texture previews or release cached textures synchronously.
    dx.waitIdle();
    if (dx.lastSignaled > 0) sceneGpu.collectGarbage(dx.lastSignaled);
    if (st.scenePath != preloadedScenePath) {
      preloadedScenePath = st.scenePath;  // report a failed preload once; do not retry until the scene changes
      try {
        sceneGpu.preloadScene(st.game.scene);
      } catch (const std::exception& e) {
        logf(LogLevel::Error, "シーンアセットの先読みに失敗しました: %s", e.what());
      }
    }
    if (st.uiFrame > 0) {
      FrameStats fs;
      if (sceneGpu.readSlotStats(sceneGpu.lastRecordedSlot(), fs)) {
        st.lastGpuStats = fs;
        st.hasLastGpuStats = true;
      }
    }
    for (const std::string& assetMsg : sceneGpu.takeAssetMessages()) studioLog(LogLevel::Warning, assetMsg);
    // Shader hot reload: editing shaders/basic.hlsl and saving rebuilds the SceneGpu pipelines in place.
    if ((st.uiFrame % 20) == 0) {
      const uint64_t sm = fileMtime(shaderWatchPath);
      if (sm != 0 && sm != shaderWatchMtime) {
        shaderWatchMtime = sm;
        try {
          sceneGpu.init(dx.device.Get(), dx.queue.Get(), 1280, 720, shaderWatchPath, &vpSrvCpu);
          studioLog(LogLevel::Success, "シェーダを再読み込みしました: shaders/basic.hlsl");
        } catch (const std::exception& e) {
          studioLog(LogLevel::Error, std::string("シェーダ再読み込みに失敗しました（現在のシェーダで継続）: ") + e.what());
        }
      }
    }
    st.pad = pollGamepad();
    if (st.pad.start && !st.prevPadStart && st.playMode != 0 && !st.recording &&
        !(st.useReplayInput && st.hasReplay)) {
      resetPlayback(st);  // gamepad Start = reset
    }
    st.prevPadStart = st.pad.start;
    ImGui_ImplDX12_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    // Reset hotkey (bindable, default R) during live manual play in Studio.
    {
      const ImGuiKey resetIk = imguiKeyFromVk(keyNameToVk(st.settings.keyReset));
      const ImGuiIO& ioNow = ImGui::GetIO();
      const bool resetDown = resetIk != ImGuiKey_None && ImGui::IsKeyDown(resetIk) && !ioNow.WantTextInput &&
                             !ImGui::IsAnyItemActive();
      if (resetDown && !st.prevResetKey && st.playMode == 1 && st.controlIdx == 0 && !st.recording &&
          !(st.useReplayInput && st.hasReplay)) {
        resetPlayback(st);
      }
      st.prevResetKey = resetDown;
    }

    drawStudioUI(st, dx, sceneGpu, hwnd);

    // Advance the simulation after UI actions are processed, paced to real-time 60 Hz (fixed 1/60 s steps).
    const auto nowT = std::chrono::steady_clock::now();
    double realDt = std::chrono::duration<double>(nowT - lastSimTime).count();
    lastSimTime = nowT;
    realDt = std::clamp(realDt, 0.0, 0.1);
    if (realDt > 0.0001) st.fpsSmooth += (1.0 / realDt - st.fpsSmooth) * 0.06;
    if (st.playMode == 1) {
      simAccumulator += realDt;
      int steps = 0;
      while (simAccumulator >= static_cast<double>(kFixedDt) && steps < 4) {
        simAccumulator -= static_cast<double>(kFixedDt);
        steps++;
        stepSimulation(st, true, true);
        if (st.useReplayInput && st.hasReplay && st.replayFrame >= (int)st.replayFrames.size()) {
          st.playMode = 2;
          st.stepOnce = false;
          simAccumulator = 0.0;
          studioLog(LogLevel::Info, "リプレイを最後まで再生しました（一時停止）");
          break;
        }
      }
      if (st.playMode != 1) simAccumulator = 0.0;
    } else {
      simAccumulator = 0.0;
      if (st.playMode == 2 && st.stepOnce) {
        st.stepOnce = false;
        stepSimulation(st, false, false);
      }
    }
    if (st.audioReady) {
      for (; st.soundCursor < st.game.soundEvents.size(); ++st.soundCursor)
        st.audio.playEvent(st.game.soundEvents[st.soundCursor], st.game.camera.eye, audioListenerRight(st.game.camera.eye, st.game.camera.target));
      st.audio.update(static_cast<float>(realDt > 0.0 ? realDt : kFixedDt));
    }

    ImGui::Render();

    // ----- Record one command list: scene pass into offscreen RT, then ImGui into the backbuffer.
    dx.waitIdle();
    if (FAILED(dx.alloc->Reset())) { studioLog(LogLevel::Error, "alloc Reset failed"); break; }
    if (FAILED(dx.cmd->Reset(dx.alloc.Get(), nullptr))) { studioLog(LogLevel::Error, "cmd Reset failed"); break; }

    // Scene pass
    CameraState cam;
    if (st.playMode != 0) {
      cam = st.game.camera;
    } else {
      cam.eye = vadd(st.camPivot, Vec3(std::cos(st.camPitch) * std::sin(st.camYaw), std::sin(st.camPitch),
                                       std::cos(st.camPitch) * std::cos(st.camYaw)) * st.camDist);
      cam.target = st.camPivot;
      cam.fovDeg = 45.0f;
    }
    st.game.buildDrawList(items);
    std::vector<std::string> debugLines;
    HudFrameInput hudInput;
    if (st.showHud || st.showDebugOverlay) {
      hudInput.cfg = st.showHud ? &st.game.scene.hud : nullptr;
      hudInput.ctx = st.game.hudContext();
      hudInput.loc = &st.loc;
      if (st.showDebugOverlay) {
        appendStudioDebugLines(debugLines, st);
        hudInput.debugLines = &debugLines;
      }
    }
    sceneGpu.setRetireFence(dx.fenceValue + 1);
    sceneGpu.setAutoExposureDt(static_cast<float>(realDt));
    sceneGpu.record(dx.cmd.Get(), cam, st.game.scene.render, items,
                    (st.showHud || st.showDebugOverlay) ? &hudInput : nullptr);

    // ImGui pass to the current backbuffer
    const UINT bb = dx.swap->GetCurrentBackBufferIndex();
    auto transition = [](ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
      D3D12_RESOURCE_BARRIER b{};
      b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      b.Transition.pResource = res;
      b.Transition.StateBefore = before;
      b.Transition.StateAfter = after;
      b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
      return b;
    };
    {
      D3D12_RESOURCE_BARRIER b = transition(dx.backbuffers[bb].Get(), dx.bbState[bb], D3D12_RESOURCE_STATE_RENDER_TARGET);
      dx.cmd->ResourceBarrier(1, &b);
      dx.bbState[bb] = D3D12_RESOURCE_STATE_RENDER_TARGET;
    }
    const float clearCol[4] = {0.085f, 0.09f, 0.105f, 1.0f};
    dx.cmd->ClearRenderTargetView(dx.rtvHandles[bb], clearCol, 0, nullptr);
    dx.cmd->OMSetRenderTargets(1, &dx.rtvHandles[bb], FALSE, nullptr);
    ID3D12DescriptorHeap* heaps[] = {dx.srvHeap.Get()};
    dx.cmd->SetDescriptorHeaps(1, heaps);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), dx.cmd.Get());
    {
      D3D12_RESOURCE_BARRIER b = transition(dx.backbuffers[bb].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
      dx.cmd->ResourceBarrier(1, &b);
      dx.bbState[bb] = D3D12_RESOURCE_STATE_PRESENT;
    }
    if (FAILED(dx.cmd->Close())) { studioLog(LogLevel::Error, "cmd Close failed"); break; }
    ID3D12CommandList* lists[] = {dx.cmd.Get()};
    dx.queue->ExecuteCommandLists(1, lists);
    const HRESULT hrp = dx.swap->Present(1, 0);
    if (FAILED(hrp)) {
      logf(LogLevel::Error, "Present failed (%s)", hrText(hrp).c_str());
      break;
    }
    // Signal after Present so waitIdle() also waits for the presented backbuffer (same order as Renderer::render).
    const UINT64 sig = ++dx.fenceValue;
    if (FAILED(dx.queue->Signal(dx.fence.Get(), sig))) { studioLog(LogLevel::Error, "fence Signal failed"); break; }
    dx.lastSignaled = sig;
    dx.pollGpuErrors();
    st.uiFrame++;
  }

  studioLog(LogLevel::Info, "終了処理中...");
  st.audio.shutdown();
  dx.waitIdle();
  dx.pollGpuErrors();
  ImGui_ImplDX12_Shutdown();
  ImGui_ImplWin32_Shutdown();
  g_imguiWin32Ready = false;
  ImGui::DestroyContext();
  sceneGpu.shutdown();
  dx.pollGpuErrors();
  dx.shutdown();
  g_dxPtr = nullptr;
  if (dx.gpuErrorCount > 0) {
    logf(LogLevel::Error,
         "[gpu-error] GPUエラーが %d 件検出されたため終了します（終了コード1: GPUエラーによる終了）",
         static_cast<int>(dx.gpuErrorCount));
  }
  for (const LogLine& l : g_log) std::printf("[%s] %s\n", l.time.c_str(), l.text.c_str());
  std::fflush(stdout);
  if (hwnd) DestroyWindow(hwnd);
  UnregisterClassW(wc.lpszClassName, wc.hInstance);
  CoUninitialize();
  return dx.gpuErrorCount > 0 ? 1 : 0;
}
