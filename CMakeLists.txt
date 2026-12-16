cmake_minimum_required(VERSION 3.25)
project(SkyrimRenderOptimizations VERSION 1.0.2 LANGUAGES CXX)

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Use the MSVC x64 toolchain")
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
option(SRO_DIAGNOSTICS "Build the render mode controls and per-draw CSV instrumentation" OFF)
set(SRO_CROWD_CPU "" CACHE STRING "Optional logical CPU for the main thread under heavy skinning load")
option(SRO_CROWD_JOBS "Test separate BSJobs CPU sets on the measured 8-core layout" OFF)
if(SRO_CROWD_JOBS AND NOT SRO_CROWD_CPU STREQUAL "8")
  message(FATAL_ERROR "SRO_CROWD_JOBS requires SRO_CROWD_CPU=8")
endif()
if(NOT SRO_CROWD_CPU STREQUAL "" AND
    (NOT SRO_CROWD_CPU MATCHES "^(0|[1-9][0-9]?)$" OR SRO_CROWD_CPU GREATER 63))
  message(FATAL_ERROR "SRO_CROWD_CPU must be empty or a logical CPU from 0 to 63")
endif()

find_package(CommonLibSSE CONFIG QUIET)
if(NOT CommonLibSSE_FOUND)
  include(FetchContent)
  set(BUILD_TESTS OFF CACHE BOOL "Build CommonLib tests")
  set(ENABLE_SKYRIM_SE ON CACHE BOOL "CommonLib SE layout")
  set(ENABLE_SKYRIM_AE ON CACHE BOOL "CommonLib version data")
  set(ENABLE_SKYRIM_VR OFF CACHE BOOL "CommonLib VR layout")
  set(SKSE_SUPPORT_XBYAK ON CACHE BOOL "CommonLib Xbyak support")
  FetchContent_Declare(CommonLibSSE
    GIT_REPOSITORY https://github.com/alandtse/CommonLibVR.git
    GIT_TAG cce63b4c8aacd2766c21f44b408df92a3ad9e95c)
  FetchContent_MakeAvailable(CommonLibSSE)
endif()
find_package(xbyak CONFIG REQUIRED)
set(render_sources src/PaletteCache.cpp src/GeometryMatchAVX2.cpp)
set_source_files_properties(src/GeometryMatchAVX2.cpp PROPERTIES
  SKIP_PRECOMPILE_HEADERS ON COMPILE_OPTIONS "/arch:AVX2")

add_library(SkyrimRenderOptimizations SHARED
  src/Plugin.cpp src/PaletteHook.cpp src/LightingHooks.cpp ${render_sources}
  $<$<BOOL:${SRO_DIAGNOSTICS}>:src/GeometryPool.cpp>)
set_property(SOURCE src/Plugin.cpp APPEND PROPERTY COMPILE_DEFINITIONS SRO_VERSION="${PROJECT_VERSION}")
target_link_libraries(SkyrimRenderOptimizations PRIVATE CommonLibSSE::CommonLibSSE xbyak::xbyak d3d11)
target_compile_options(SkyrimRenderOptimizations PRIVATE /utf-8 /bigobj /Zi /EHsc)
target_link_options(SkyrimRenderOptimizations PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF)
target_compile_definitions(SkyrimRenderOptimizations PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
  $<$<BOOL:${SRO_DIAGNOSTICS}>:SRO_DIAGNOSTICS>
  $<$<BOOL:${SRO_CROWD_JOBS}>:SRO_CROWD_JOBS>)
if(NOT SRO_CROWD_CPU STREQUAL "")
  target_compile_definitions(SkyrimRenderOptimizations PRIVATE SRO_CROWD_CPU=${SRO_CROWD_CPU})
endif()
target_precompile_headers(SkyrimRenderOptimizations PRIVATE <RE/Skyrim.h> <SKSE/SKSE.h>)
install(TARGETS SkyrimRenderOptimizations RUNTIME DESTINATION SKSE/Plugins)
install(FILES $<TARGET_PDB_FILE:SkyrimRenderOptimizations> DESTINATION symbols OPTIONAL)

include(CTest)
if(BUILD_TESTING)
  add_executable(RenderPlanTests tests/RenderPlanTests.cpp tests/ShaderSlotTests.cpp)
  target_include_directories(RenderPlanTests PRIVATE src)
  target_compile_definitions(RenderPlanTests PRIVATE $<$<BOOL:${SRO_DIAGNOSTICS}>:SRO_DIAGNOSTICS>)
  add_test(NAME HookCoexistence COMMAND RenderPlanTests)

  if(SRO_DIAGNOSTICS)
    add_executable(RenderModeTests tests/RenderModeTests.cpp)
    target_include_directories(RenderModeTests PRIVATE src)
    target_link_libraries(RenderModeTests PRIVATE CommonLibSSE::CommonLibSSE d3d11)
    target_compile_definitions(RenderModeTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN SRO_DIAGNOSTICS)
    target_compile_options(RenderModeTests PRIVATE /bigobj /utf-8 /EHsc)
    add_test(NAME DiagnosticControls COMMAND RenderModeTests)
  endif()

  add_executable(PaletteCacheTests
    tests/PaletteCacheTests.cpp tests/GeometryPoolTests.cpp
    tests/LightingBufferTests.cpp src/GeometryPool.cpp ${render_sources})
  target_include_directories(PaletteCacheTests PRIVATE src)
  target_compile_definitions(PaletteCacheTests PRIVATE SRO_DIAGNOSTICS $<$<BOOL:${SRO_CROWD_JOBS}>:SRO_CROWD_JOBS>)
  target_link_libraries(PaletteCacheTests PRIVATE d3d11)
  add_test(NAME RenderCache COMMAND PaletteCacheTests)

  add_executable(PluginTests tests/PluginTests.cpp)
  target_link_libraries(PluginTests PRIVATE CommonLibSSE::CommonLibSSE)
  target_compile_definitions(PluginTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  target_compile_options(PluginTests PRIVATE /bigobj /utf-8 /EHsc)
  add_dependencies(PluginTests SkyrimRenderOptimizations)
  add_test(NAME StandalonePlugin COMMAND PluginTests $<TARGET_FILE:SkyrimRenderOptimizations>)
endif()
