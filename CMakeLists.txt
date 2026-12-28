cmake_minimum_required(VERSION 3.24)
project(AntiEarrape VERSION 1.2.1 LANGUAGES CXX RC)

if(NOT MSVC)
  message(FATAL_ERROR "Build with MSVC (Visual Studio 2022 or its Build Tools).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A00000B)
add_compile_options(/W4 /WX /permissive- /utf-8 /EHsc /guard:cf $<$<CONFIG:Release>:/Gy> $<$<CONFIG:Release>:/Gw>)
add_link_options(/guard:cf /CETCOMPAT $<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>)

add_library(ae_core STATIC
  src/core/levels.cpp src/core/policy.cpp src/core/detector.cpp src/core/journal.cpp
  src/core/lookahead.cpp src/core/memory.cpp)
target_include_directories(ae_core PUBLIC src)

add_library(ae_engine STATIC
  src/engine/audio_engine.cpp src/engine/journal_store.cpp src/engine/file.cpp src/engine/settings.cpp
  src/engine/relay.cpp src/engine/outputs.cpp)
target_link_libraries(ae_engine PUBLIC ae_core ole32 avrt mmdevapi)

add_library(ae_logic STATIC src/app/logic.cpp)
target_link_libraries(ae_logic PUBLIC ae_engine)

configure_file(src/app/version.h.in generated/app/version.h @ONLY)
add_executable(app WIN32
  src/app/main.cpp src/app/launch.cpp src/app/tray_app.cpp src/app/panel.cpp src/app/canvas.cpp
  src/app/programs.cpp src/app/startup.cpp src/app/style.cpp src/app/setup.cpp src/app/update.cpp src/app/app.rc res/app.manifest)
set_target_properties(app PROPERTIES OUTPUT_NAME Anti-Earrape)
target_include_directories(app PRIVATE ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(app PRIVATE ae_logic advapi32 user32 gdi32 shell32 d2d1 dwrite dwmapi version winhttp bcrypt delayimp)
# The guard is a second copy of this program that only sleeps, so load
# everything it does not need when it is first used.
target_link_options(app PRIVATE /DELAYLOAD:d2d1.dll /DELAYLOAD:dwrite.dll /DELAYLOAD:dwmapi.dll
  /DELAYLOAD:winhttp.dll /DELAYLOAD:bcrypt.dll
  /DELAYLOAD:version.dll /DELAYLOAD:avrt.dll /DELAYLOAD:mmdevapi.dll)

add_executable(replay EXCLUDE_FROM_ALL tests/replay.cpp)
target_link_libraries(replay PRIVATE ae_core)

add_executable(e2e EXCLUDE_FROM_ALL tests/e2e.cpp)
target_link_libraries(e2e PRIVATE ae_engine advapi32 user32 winmm)

enable_testing()
add_executable(unit tests/unit.cpp src/app/startup.cpp src/app/programs.cpp)
target_link_libraries(unit PRIVATE ae_logic advapi32 shell32 user32 version)
foreach(group levels policy detector delay learns memory journal app search)
  add_test(NAME ${group} COMMAND unit ${group})
endforeach()
