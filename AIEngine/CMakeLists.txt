cmake_minimum_required(VERSION 3.24)
project(AIEngine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_executable(AIEngine
  src/main.cpp
  src/json.cpp
  src/scene.cpp
  src/game.cpp
  src/bot.cpp
  src/renderer.cpp
  src/platform_win32.cpp
  src/png.cpp
)

target_include_directories(AIEngine PRIVATE src)
target_compile_options(AIEngine PRIVATE /W4 /permissive- /utf-8 /EHsc /MP)
target_compile_definitions(AIEngine PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(AIEngine PRIVATE d3d12 dxgi d3dcompiler windowscodecs ole32 user32 gdi32)

set_target_properties(AIEngine PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Keep shaders and scenes next to the exe so it can be launched from anywhere.
add_custom_command(TARGET AIEngine POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/shaders" "$<TARGET_FILE_DIR:AIEngine>/shaders"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/scenes" "$<TARGET_FILE_DIR:AIEngine>/scenes"
  COMMENT "Copying shaders and scenes next to AIEngine.exe"
)
