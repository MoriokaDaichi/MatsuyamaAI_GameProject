cmake_minimum_required(VERSION 3.24)
project(AIEngine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------- Dear ImGui (vendored, needed files only)
add_library(imgui STATIC
  third_party/imgui/imgui.cpp
  third_party/imgui/imgui_draw.cpp
  third_party/imgui/imgui_tables.cpp
  third_party/imgui/imgui_widgets.cpp
  third_party/imgui/backends/imgui_impl_win32.cpp
  third_party/imgui/backends/imgui_impl_dx12.cpp
)
target_include_directories(imgui PUBLIC third_party/imgui third_party/imgui/backends)
target_compile_options(imgui PRIVATE /w /utf-8 /EHsc /MP)
target_compile_definitions(imgui PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)

# ---------------------------------------------------------------- Jolt Physics (vendored, MIT)
# Only the Jolt library target is built (Jolt's CMakeLists disables its apps when included as a subdirectory).
set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
set(GENERATE_DEBUG_SYMBOLS OFF CACHE BOOL "" FORCE)
set(ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
set(JPH_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(OVERRIDE_CXX_FLAGS OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/JoltPhysics/Build third_party/JoltPhysics/Build/bin EXCLUDE_FROM_ALL)

# ---------------------------------------------------------------- Core engine library (shared by runtime + Studio)
add_library(aie_core STATIC
  src/json.cpp
  src/scene.cpp
  src/validate.cpp
  src/image_diff.cpp
  src/crashlog.cpp
  src/gif.cpp
  src/steam_bridge.cpp
  src/mcp_server.cpp
  src/game.cpp
  src/input.cpp
  src/bot.cpp
  src/platform_win32.cpp
  src/png.cpp
  src/gltf_loader.cpp
  src/physics.cpp
  src/localization.cpp
  src/settings.cpp
  src/savegame.cpp
  src/audio.cpp
  src/font_atlas.cpp
  src/hud_gpu.cpp
  src/gpu_device.cpp
  src/asset_ids.cpp
  src/scene_gpu.cpp
  src/renderer.cpp
)
target_include_directories(aie_core PUBLIC src PRIVATE third_party/cgltf third_party/JoltPhysics)
target_compile_options(aie_core PRIVATE /W4 /permissive- /utf-8 /EHsc /MP)
target_compile_definitions(aie_core PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(aie_core PUBLIC d3d12 dxgi d3dcompiler windowscodecs ole32 user32 gdi32 xaudio2 Jolt)

# ---------------------------------------------------------------- Runtime executable (play / watch / sim)
add_executable(AIEngine src/main.cpp)
target_compile_options(AIEngine PRIVATE /W4 /permissive- /utf-8 /EHsc /MP)
target_link_libraries(AIEngine PRIVATE aie_core)
set_target_properties(AIEngine PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Keep shaders and scenes next to the exe so it can be launched from anywhere.
add_custom_command(TARGET AIEngine POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/shaders" "$<TARGET_FILE_DIR:AIEngine>/shaders"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/scenes" "$<TARGET_FILE_DIR:AIEngine>/scenes"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/assets" "$<TARGET_FILE_DIR:AIEngine>/assets"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/locales" "$<TARGET_FILE_DIR:AIEngine>/locales"
  COMMENT "Copying shaders, scenes, assets and locales next to AIEngine.exe"
)

# ---------------------------------------------------------------- Studio editor executable (optional for early bootstrap)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/studio.cpp")
  add_executable(AIEngineStudio src/studio.cpp)
  target_compile_options(AIEngineStudio PRIVATE /W4 /permissive- /utf-8 /EHsc /MP)
  target_link_libraries(AIEngineStudio PRIVATE aie_core imgui)
  set_target_properties(AIEngineStudio PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    WIN32_EXECUTABLE TRUE
  )
  # GUI subsystem (no console window) while keeping the standard main() entry point.
  target_link_options(AIEngineStudio PRIVATE /ENTRY:mainCRTStartup)
  add_custom_command(TARGET AIEngineStudio POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/shaders" "$<TARGET_FILE_DIR:AIEngineStudio>/shaders"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/scenes" "$<TARGET_FILE_DIR:AIEngineStudio>/scenes"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/assets" "$<TARGET_FILE_DIR:AIEngineStudio>/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/locales" "$<TARGET_FILE_DIR:AIEngineStudio>/locales"
    COMMENT "Copying shaders, scenes, assets and locales next to AIEngineStudio.exe"
  )
endif()
