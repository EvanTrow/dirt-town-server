cmake_minimum_required(VERSION 3.24)
project(dirttown_dedicated LANGUAGES CXX)

# Everything here is a Windows x64 binary: the server shim runs inside the Windows game under
# Wine/Proton on Linux, and the client mod and browser run on players' PCs.
if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Build for Windows x64 (MSVC or clang-cl).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")  # no VC++ redist needed
add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
if(MSVC)
  add_compile_options(/W4 /permissive- /utf-8 /wd4100 /wd4505)
endif()

add_library(dt_common STATIC
  common/aob.cpp
  common/log.cpp
  common/sidechannel.cpp
  common/steamid_codec.cpp
  common/toml_lite.cpp)
target_include_directories(dt_common PUBLIC common)

# dtserver: replaces steam_api64.dll in the server's copy of the game.
add_library(dtserver SHARED
  server/autohost.cpp
  server/bans.cpp
  server/config.cpp
  server/console.cpp
  server/datadir.cpp
  server/fake_steam.cpp
  server/net.cpp
  server/patches.cpp
  server/query.cpp
  server/tick.cpp)
target_link_libraries(dtserver PRIVATE dt_common ws2_32)
set_target_properties(dtserver PROPERTIES OUTPUT_NAME steam_api64)

# dtclient: version.dll proxy dropped into players' game folders.
add_library(dtclient SHARED
  client/dtclient.cpp
  client/toast.cpp
  client/version_proxy.cpp)
target_link_libraries(dtclient PRIVATE dt_common)
set_target_properties(dtclient PROPERTIES OUTPUT_NAME version)

# dtbrowser: server browser (plan step A).
add_executable(dtbrowser WIN32 launcher/dtbrowser.cpp)
target_link_libraries(dtbrowser PRIVATE dt_common ws2_32 comctl32 shell32)
target_compile_definitions(dtbrowser PRIVATE UNICODE _UNICODE)
if(MSVC)
  target_link_options(dtbrowser PRIVATE "/MANIFESTDEPENDENCY:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='amd64' publicKeyToken='6595b64144ccf1df' language='*'")
endif()

# Interop spike (plan phase 2); see docs/runbook.md.
add_executable(dt_spike tests/spike.cpp)
target_link_libraries(dt_spike PRIVATE dt_common)

add_executable(dt_tests tests/unit_tests.cpp)
target_link_libraries(dt_tests PRIVATE dt_common)
enable_testing()
add_test(NAME unit COMMAND dt_tests
  ${CMAKE_SOURCE_DIR}/deploy/dtserver.toml.example
  ${CMAKE_SOURCE_DIR}/deploy/dtclient.toml.example
  ${CMAKE_SOURCE_DIR}/deploy/servers.toml.example)
