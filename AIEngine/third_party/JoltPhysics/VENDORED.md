# Jolt Physics (vendored)

- Upstream: https://github.com/jrouwe/JoltPhysics (cloned 2026-12-17, version 5.7.0 + master commit e1e237ba59550369145b8f05b0e81a909d8d9e2c)
- License: MIT (see `LICENSE`)
- Kept: `Jolt/` (library sources) and `Build/` (CMake). Samples / UnitTests / Viewer / PerformanceTest / HelloWorld were removed.
- Integrated in `AIEngine/CMakeLists.txt` via `add_subdirectory(third_party/JoltPhysics/Build ... EXCLUDE_FROM_ALL)`
  (when included as a subdirectory, Jolt builds only the `Jolt` static library target).
- Build options set by AIEngine: no LTO, no debug symbols, no install, no all-warnings, static library, no MSVC runtime override.
- Sprint 2 will use Jolt for rigid bodies, the character controller, ray casts and collision events.
