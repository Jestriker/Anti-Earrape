cmake_minimum_required(VERSION 3.24)
project(AntiEarrape VERSION 1.0.0 LANGUAGES CXX RC)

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
  src/core/levels.cpp src/core/policy.cpp src/core/detector.cpp src/core/journal.cpp)
target_include_directories(ae_core PUBLIC src)

add_library(ae_engine STATIC
  src/engine/audio_engine.cpp src/engine/journal_store.cpp src/engine/file.cpp)
target_link_libraries(ae_engine PUBLIC ae_core ole32 avrt mmdevapi)

add_executable(replay EXCLUDE_FROM_ALL tests/replay.cpp)
target_link_libraries(replay PRIVATE ae_core)

add_executable(e2e EXCLUDE_FROM_ALL tests/e2e.cpp)
target_link_libraries(e2e PRIVATE ae_engine advapi32 user32 winmm)

enable_testing()
add_executable(unit tests/unit.cpp)
target_link_libraries(unit PRIVATE ae_core)
foreach(group levels policy detector journal)
  add_test(NAME ${group} COMMAND unit ${group})
endforeach()
