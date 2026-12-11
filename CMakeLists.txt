cmake_minimum_required(VERSION 3.24)

project(mm-asio-dsd-bridge
  VERSION 0.1.0
  DESCRIPTION "DSD-only ASIO bridge for MediaMonkey: direct DSF playback over native ASIO DSD or DoP, with WASAPI for everything else."
  LANGUAGES CXX
)

if(NOT WIN32)
  message(FATAL_ERROR "mm-asio-dsd-bridge targets Windows.")
endif()

# One source tree, two architectures. MediaMonkey is a 32-bit process, so the
# output plugin is x86; the ASIO host exists in both so it can load 64-bit and
# 32-bit-only drivers.
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(MMB_ARCH "x64")
  set(MMB_HOST_TARGET "asio-bridge-host64")
elseif(CMAKE_SIZEOF_VOID_P EQUAL 4)
  set(MMB_ARCH "x86")
  set(MMB_HOST_TARGET "asio-bridge-host32")
else()
  message(FATAL_ERROR "Unsupported pointer size ${CMAKE_SIZEOF_VOID_P}.")
endif()
if(MMB_TARGET_ARCH AND NOT MMB_TARGET_ARCH STREQUAL MMB_ARCH)
  message(FATAL_ERROR "The preset asked for ${MMB_TARGET_ARCH} but the compiler targets ${MMB_ARCH}. Delete the build directory and configure again.")
endif()
message(STATUS "mm-asio-dsd-bridge: building for ${MMB_ARCH}")

# CMake's MSVC ABI probe does not record INCLUDE/LIB when they come from the
# toolchain environment. Put the toolset and Windows SDK on every target so
# `cmake --build` works outside a developer prompt.
if(MMB_MSVC_INCLUDE_DIRS)
  include_directories(SYSTEM ${MMB_MSVC_INCLUDE_DIRS})
endif()
if(MMB_MSVC_LINK_DIRS)
  link_directories(${MMB_MSVC_LINK_DIRS})
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Static CRT, matching the *-windows-static vcpkg triplets: the plugin, the
# hosts and the probe must load on a machine with no Visual C++ runtime.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(MSVC)
  add_compile_options(
    /W4
    /WX
    /permissive-
    /Zc:__cplusplus
    /utf-8
    /external:W0
    /external:anglebrackets
  )
  add_compile_definitions(
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
  )
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

find_package(nlohmann_json CONFIG REQUIRED)
find_package(Catch2 CONFIG REQUIRED)
find_package(AsioSdk QUIET)

option(MMB_USE_ASIO_SDK "Compile against the Steinberg ASIO SDK headers instead of src/common/asio_defs.hpp" ${AsioSdk_FOUND})
if(MMB_USE_ASIO_SDK AND NOT AsioSdk_FOUND)
  message(FATAL_ERROR "MMB_USE_ASIO_SDK is ON but the ASIO SDK was not found. Set ASIO_SDK_DIR or unpack it to third_party/asiosdk.")
endif()

# ---------------------------------------------------------------------------
# Shared library, both architectures
# ---------------------------------------------------------------------------
add_library(mm_bridge_common STATIC
  src/common/asio_registry.cpp
  src/common/config.cpp
  src/common/ipc_protocol.cpp
  src/common/logger.cpp
  src/common/paths.cpp
  src/common/text.cpp
)
target_include_directories(mm_bridge_common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(mm_bridge_common
  PUBLIC
    advapi32
    ole32
    shell32
  PRIVATE
    nlohmann_json::nlohmann_json
)
if(MMB_USE_ASIO_SDK)
  target_compile_definitions(mm_bridge_common PUBLIC MMB_USE_STEINBERG_ASIO_SDK)
  target_include_directories(mm_bridge_common SYSTEM PUBLIC ${AsioSdk_INCLUDE_DIRS})
  message(STATUS "mm-asio-dsd-bridge: using the Steinberg ASIO SDK at ${AsioSdk_ROOT_DIR}")
else()
  message(STATUS "mm-asio-dsd-bridge: ASIO SDK not used; compiling against src/common/asio_defs.hpp")
endif()

# ---------------------------------------------------------------------------
# Architecture-specific targets
#   x64: ${MMB_HOST_TARGET} (Sprint 1), mm_asio_bridge_ca (Sprint 5)
#   x86: ${MMB_HOST_TARGET} (Sprint 1), out_asio_bridge (Sprint 2), out_mm_probe
# ---------------------------------------------------------------------------
# The ASIO host. It is the only process that loads an ASIO driver, so it is
# built for both architectures: x64 for 64-bit drivers, x86 for 32-bit-only ones.
add_library(mm_host_core STATIC
  src/host/asio_engine.cpp
  src/host/driver_probe.cpp
  src/host/dsd_packer.cpp
  src/host/dsd_stream.cpp
  src/host/dsf_reader.cpp
  src/host/host_session.cpp
  src/host/playback_pump.cpp
)
target_link_libraries(mm_host_core
  PUBLIC
    mm_bridge_common
  PRIVATE
    nlohmann_json::nlohmann_json
)

add_executable(${MMB_HOST_TARGET} src/host/main.cpp)
target_link_libraries(${MMB_HOST_TARGET} PRIVATE mm_host_core nlohmann_json::nlohmann_json user32)

if(MMB_ARCH STREQUAL "x64")
  # msiexec for an x64 package is 64-bit. The custom action DLL is x64 only.
  # It never loads an ASIO driver; probing is asio-bridge-host --probe.
  add_library(mm_asio_bridge_ca SHARED
    installer/ca/mm_asio_bridge_ca.cpp
    installer/ca/install_logic.cpp
    installer/ca/mm_asio_bridge_ca.def
  )
  target_include_directories(mm_asio_bridge_ca PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/installer/ca")
  target_link_libraries(mm_asio_bridge_ca
    PRIVATE
      mm_bridge_common
      nlohmann_json::nlohmann_json
      msi
      shell32
      ole32
      advapi32
      user32
      wtsapi32
      version
      rstrtmgr
      uuid
  )
  set_target_properties(mm_asio_bridge_ca PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS OFF OUTPUT_NAME mm_asio_bridge_ca)

  # Not part of the default build: it needs the x86 plugin and host already
  # built, and it invokes dotnet. The dev gate builds this target by name.
  find_program(MMB_DOTNET NAMES dotnet)
  find_program(MMB_INSTALLER_POWERSHELL NAMES powershell pwsh)
  if(MMB_DOTNET AND MMB_INSTALLER_POWERSHELL)
    # Separate intermediate directories, and Rebuild, because the two
    # packages share one wixproj and an incremental build would reuse the
    # other version's object file.
    add_custom_target(mm_installer
      COMMAND "${MMB_INSTALLER_POWERSHELL}" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "${CMAKE_SOURCE_DIR}/addon/package_mmip.ps1"
      COMMAND "${MMB_DOTNET}" build "${CMAKE_SOURCE_DIR}/installer/msi/mm-asio-dsd-bridge.wixproj" -c Release -t:Rebuild -p:InstallerPlatform=x64
              "-p:MmbX64Bin=${CMAKE_BINARY_DIR}/"
              "-p:MmbX86Bin=${CMAKE_SOURCE_DIR}/out/build/x86-release/"
              "-p:MmbCaDll=$<TARGET_FILE:mm_asio_bridge_ca>"
              "-p:MmbAddon=${CMAKE_SOURCE_DIR}/addon/mmAsioDsdBridge/"
              "-p:MmbMmip=${CMAKE_SOURCE_DIR}/out/mmAsioDsdBridge.mmip"
              "-p:IntermediateOutputPath=${CMAKE_BINARY_DIR}/wix-obj/v01/"
              -o "${CMAKE_BINARY_DIR}/installer"
      COMMAND "${MMB_DOTNET}" build "${CMAKE_SOURCE_DIR}/installer/msi/mm-asio-dsd-bridge.wixproj" -c Release -t:Rebuild -p:InstallerPlatform=x64
              "-p:MmbX64Bin=${CMAKE_BINARY_DIR}/"
              "-p:MmbX86Bin=${CMAKE_SOURCE_DIR}/out/build/x86-release/"
              "-p:MmbCaDll=$<TARGET_FILE:mm_asio_bridge_ca>"
              "-p:MmbAddon=${CMAKE_SOURCE_DIR}/addon/mmAsioDsdBridge/"
              "-p:MmbMmip=${CMAKE_SOURCE_DIR}/out/mmAsioDsdBridge.mmip"
              "-p:MmbProductVersion=1.0.1.0"
              "-p:MmbProductCode={9B6EA872-A831-4ECF-A0C7-38F66873397F}"
              "-p:IntermediateOutputPath=${CMAKE_BINARY_DIR}/wix-obj/v02/"
              -o "${CMAKE_BINARY_DIR}/installer/upgrade"
      DEPENDS ${MMB_HOST_TARGET} mm_asio_bridge_ca
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
      COMMENT "Building mm-asio-dsd-bridge.msi and the 1.0.1 upgrade package"
      VERBATIM
    )
  else()
    message(STATUS "mm_installer was not added. Install the .NET SDK.")
  endif()
endif()

if(MMB_ARCH STREQUAL "x86")
  # Diagnostic output plugin for the MediaMonkey behaviour probe
  # (docs/asio_dop_spec.md section 9.1). Never installed by the MSI.
  add_library(out_mm_probe SHARED
    tools/mm_probe/out_mm_probe.cpp
    tools/mm_probe/out_mm_probe.def
  )
  target_link_libraries(out_mm_probe PRIVATE mm_bridge_common user32)
  set_target_properties(out_mm_probe PROPERTIES OUTPUT_NAME out_mm_probe PREFIX "")

  # MediaMonkey's output plugin. x86 only: MediaMonkey 5/2024 is a 32-bit process.
  # ASIO drivers are never loaded in this DLL; that stays in asio-bridge-host.
  add_library(out_asio_bridge SHARED
    src/plugin/out_module.cpp
    src/plugin/bridge.cpp
    src/plugin/config_dialog.cpp
    src/plugin/host_process.cpp
    src/plugin/http_server.cpp
    src/plugin/track_router.cpp
    src/plugin/wasapi_devices.cpp
    src/plugin/wasapi_sink.cpp
    src/plugin/out_asio_bridge.rc
    src/plugin/out_asio_bridge.def
  )
  target_link_libraries(out_asio_bridge
    PRIVATE
      mm_bridge_common
      nlohmann_json::nlohmann_json
      user32
      ws2_32
      bcrypt
      mmdevapi
      propsys
      uuid
  )
  set_target_properties(out_asio_bridge PROPERTIES OUTPUT_NAME out_asio_bridge PREFIX "")

  # Qualification harness. It opens a real WASAPI stream and starts the ASIO
  # host, so it is built here and run only on the test computer.
  add_executable(winamp_host_harness tests/qualify/winamp_host_harness.cpp)
  target_include_directories(winamp_host_harness PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(winamp_host_harness PRIVATE nlohmann_json::nlohmann_json winhttp shell32 ole32)
  add_dependencies(winamp_host_harness out_asio_bridge)
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
include(CTest)
if(BUILD_TESTING)
  add_executable(mm_bridge_tests
    tests/test_common.cpp
  )
  target_link_libraries(mm_bridge_tests
    PRIVATE
      mm_bridge_common
      Catch2::Catch2WithMain
      nlohmann_json::nlohmann_json
  )
  include(Catch)
  catch_discover_tests(mm_bridge_tests DISCOVERY_MODE PRE_TEST)

  # The ASIO host core: packer, DSF reader, prefetch stream, pump and engine,
  # driven through a scripted fake driver. No test touches a real audio device.
  add_executable(mm_host_tests
    tests/test_asio_engine.cpp
    tests/test_dsd_packer.cpp
    tests/test_dsf_reader.cpp
    tests/test_playback.cpp
  )
  target_include_directories(mm_host_tests PRIVATE tests)
  target_link_libraries(mm_host_tests
    PRIVATE
      mm_host_core
      Catch2::Catch2WithMain
      nlohmann_json::nlohmann_json
      winmm
  )
  catch_discover_tests(mm_host_tests DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 300)

  # The real host executable: command line, pipe protocol and exit behavior.
  add_executable(mm_host_process_tests tests/test_host_process.cpp)
  target_include_directories(mm_host_process_tests PRIVATE tests)
  target_link_libraries(mm_host_process_tests
    PRIVATE
      mm_bridge_common
      Catch2::Catch2WithMain
      nlohmann_json::nlohmann_json
  )
  target_compile_definitions(mm_host_process_tests PRIVATE "MMB_HOST_EXE_PATH=L\"$<TARGET_FILE:${MMB_HOST_TARGET}>\"")
  add_dependencies(mm_host_process_tests ${MMB_HOST_TARGET})
  catch_discover_tests(mm_host_process_tests DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 300)

  # Track routing, DSD pacing and WASAPI device choice. Both architectures:
  # the decision code is pure and the plugin DLL is x86-only.
  add_executable(mm_plugin_router_tests
    tests/test_track_router.cpp
    src/plugin/track_router.cpp
  )
  target_link_libraries(mm_plugin_router_tests
    PRIVATE
      mm_bridge_common
      Catch2::Catch2WithMain
  )
  catch_discover_tests(mm_plugin_router_tests DISCOVERY_MODE PRE_TEST)

  add_executable(mm_install_tests
    tests/installer/test_install_logic.cpp
    installer/ca/install_logic.cpp
  )
  target_include_directories(mm_install_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/installer/ca"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests"
  )
  target_link_libraries(mm_install_tests
    PRIVATE
      mm_bridge_common
      Catch2::Catch2WithMain
      nlohmann_json::nlohmann_json
  )
  catch_discover_tests(mm_install_tests DISCOVERY_MODE PRE_TEST)

  if(TARGET out_mm_probe)
    add_executable(mm_probe_tests tests/test_mm_probe.cpp)
    target_link_libraries(mm_probe_tests PRIVATE mm_bridge_common Catch2::Catch2WithMain)
    target_compile_definitions(mm_probe_tests PRIVATE "MMB_PROBE_DLL_PATH=L\"$<TARGET_FILE:out_mm_probe>\"")
    add_dependencies(mm_probe_tests out_mm_probe)
    catch_discover_tests(mm_probe_tests DISCOVERY_MODE PRE_TEST)
  endif()

  # --- Script tests ---------------------------------------------------------
  # Windows PowerShell ships with Windows; the field scripts must run in it.
  find_program(MMB_POWERSHELL NAMES powershell pwsh REQUIRED)
  set(MMB_POWERSHELL_ARGS -NoProfile -NonInteractive -ExecutionPolicy Bypass)

  add_test(NAME merge_probe_logs_script
    COMMAND "${MMB_POWERSHELL}" ${MMB_POWERSHELL_ARGS}
      -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_merge_probe_logs.ps1"
      -RepoRoot "${CMAKE_CURRENT_SOURCE_DIR}"
  )

  # The addon runs inside MediaMonkey. Its logic is exercised here against a
  # stand-in for the MediaMonkey API, which needs Node.js on the build machine.
  find_program(MMB_NODE NAMES node)
  add_test(NAME mm_asio_addon_package
    COMMAND "${MMB_POWERSHELL}" ${MMB_POWERSHELL_ARGS}
      -File "${CMAKE_CURRENT_SOURCE_DIR}/addon/package_mmip.ps1"
  )

  if(MMB_NODE)
    add_test(NAME mm_probe_addon_script
      COMMAND "${MMB_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mm_probe_addon.js"
    )
    add_test(NAME mm_asio_addon_verify
      COMMAND "${MMB_POWERSHELL}" ${MMB_POWERSHELL_ARGS}
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/addon/verify_addon.ps1"
    )
  else()
    message(WARNING "Node.js not found: the mmProbe addon test and the ASIO addon verify script are not registered.")
  endif()

  if(TARGET out_mm_probe)
    # The kit holds binaries of both architectures, so this test also needs the
    # x64-release build tree (out/build/x64-release) to be built.
    add_test(NAME field_kit_script
      COMMAND "${MMB_POWERSHELL}" ${MMB_POWERSHELL_ARGS}
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_field_kit.ps1"
        -RepoRoot "${CMAKE_CURRENT_SOURCE_DIR}"
        -X86BuildDir "$<TARGET_FILE_DIR:out_mm_probe>"
    )

    # MediaMonkey looks the entry point up by its undecorated name. The export
    # name is the last column, optionally followed by " = <target>" in an
    # incrementally linked build. "_winampGetOutModule" or
    # "winampGetOutModule@0" in that column would not match.
    find_program(MMB_DUMPBIN NAMES dumpbin HINTS "${MMB_MSVC_TOOL_DIR}" REQUIRED)
    add_test(NAME out_mm_probe_exports
      COMMAND "${MMB_DUMPBIN}" /NOLOGO /EXPORTS "$<TARGET_FILE:out_mm_probe>"
    )
    set_tests_properties(out_mm_probe_exports PROPERTIES
      PASS_REGULAR_EXPRESSION "[0-9A-F]+ winampGetOutModule([\r\n]| = )"
    )

    add_executable(mm_plugin_tests tests/test_plugin_x86.cpp)
    target_link_libraries(mm_plugin_tests
      PRIVATE
        mm_bridge_common
        Catch2::Catch2WithMain
        nlohmann_json::nlohmann_json
        ws2_32
    )
    target_compile_definitions(mm_plugin_tests PRIVATE "MMB_PLUGIN_DLL_PATH=L\"$<TARGET_FILE:out_asio_bridge>\"")
    add_dependencies(mm_plugin_tests out_asio_bridge)
    catch_discover_tests(mm_plugin_tests DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 120)

    add_test(NAME out_asio_bridge_exports
      COMMAND "${MMB_DUMPBIN}" /NOLOGO /EXPORTS "$<TARGET_FILE:out_asio_bridge>"
    )
    set_tests_properties(out_asio_bridge_exports PROPERTIES
      PASS_REGULAR_EXPRESSION "[0-9A-F]+ winampGetOutModule([\r\n]| = )"
    )
  endif()
endif()
