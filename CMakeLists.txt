# SPDX-License-Identifier: GPL-3.0-or-later
#
# This source code was AI generated from reverse engineering closed production software from Pimax.
# They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
# while using this code. Use at your own risk. Any issue you might have with this software should not
# be reported back to Pimax, because they do not support or endorse this software. All source code is
# licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
# licence, and the author asks to be contacted before commercial distribution - a separate commercial
# licence is available if you need written consent.
cmake_minimum_required(VERSION 3.16)
project(pimax_linux VERSION 0.2.3 LANGUAGES CXX)

# One version source: the manifest and both apps read this.
add_compile_definitions(PIMAX_VERSION="${PROJECT_VERSION}")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/driver.vrdrivermanifest.in"
               "${CMAKE_CURRENT_BINARY_DIR}/driver.vrdrivermanifest" @ONLY)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# Put it in the cache, not just in a local variable: a cache that reads "CMAKE_BUILD_TYPE:STRING=" gives
# no evidence of optimisation level to anyone inspecting the build, which is a question that keeps being
# asked. -O2 with -g is deliberate: the symbols are what make a compositor crash traceable.
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type (Release, RelWithDebInfo, Debug)" FORCE)
  set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Release RelWithDebInfo Debug)
endif()
message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")

# The OpenVR SDK is a pinned submodule (third_party/openvr, tag in ASSETS.md), so a fresh clone builds
# after `git submodule update --init`. Override with -DOPENVR_HEADERS=/path/to/openvr/headers when
# building against a different SDK.
set(OPENVR_HEADERS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/openvr/headers" CACHE PATH
    "Path to openvr_driver.h")
if(NOT EXISTS "${OPENVR_HEADERS}/openvr_driver.h")
  message(FATAL_ERROR "openvr_driver.h not found under ${OPENVR_HEADERS}")
endif()

find_package(Threads REQUIRED)

# PipeWire is how the headset's DisplayPort sink is found and published to SteamVR (docs/AUDIO.md).
# Optional: without the development package the driver still builds and runs, it just cannot tell
# SteamVR which node belongs to the headset.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(PIPEWIRE QUIET libpipewire-0.3)
endif()

add_library(pimax_core STATIC
  src/common/Log.cpp
  src/transport/HidRaw.cpp
  src/transport/DirectXR2.cpp
  src/imu/OrientationTracker.cpp
  src/display/RadialBezier.cpp
  src/display/HeadsetDisplay.cpp
  src/driver/Config.cpp
  src/driver/ControlSocket.cpp
  src/tracking/Calibration.cpp
  src/edid/EdidPatch.cpp
  src/eyetrack/TobiiLink.cpp
  src/audio/AudioRouter.cpp
)
target_include_directories(pimax_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
  # nlohmann/json is a submodule of the whole library; its single-header build is what we include.
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party/nlohmann/single_include"
)
target_compile_options(pimax_core PUBLIC -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(pimax_core PUBLIC Threads::Threads)
if(PIPEWIRE_FOUND)
  target_compile_definitions(pimax_core PUBLIC PMX_HAVE_PIPEWIRE=1)
  target_include_directories(pimax_core PUBLIC ${PIPEWIRE_INCLUDE_DIRS})
  target_link_directories(pimax_core PUBLIC ${PIPEWIRE_LIBRARY_DIRS})
  target_link_libraries(pimax_core PUBLIC ${PIPEWIRE_LIBRARIES})
  message(STATUS "libpipewire ${PIPEWIRE_VERSION}: HMD audio routing enabled")
else()
  message(STATUS "libpipewire-0.3 not found: HMD audio routing is compiled out")
endif()

# The OpenVR driver. SteamVR loads bin/linux64/driver_pimax.so.
add_library(driver_pimax SHARED
  src/driver/Provider.cpp
  src/driver/HeadsetDevice.cpp
    src/driver/EyeTracker.cpp
  src/driver/ControllerDevice.cpp
  src/driver/VirtualDisplayDevice.cpp
)
set_target_properties(driver_pimax PROPERTIES
  PREFIX ""
  OUTPUT_NAME "driver_pimax"
)
target_include_directories(driver_pimax PRIVATE "${OPENVR_HEADERS}")
target_link_libraries(driver_pimax PRIVATE pimax_core ${CMAKE_DL_LIBS})
# A shared object links even with unresolved symbols, and the failure then surfaces only
# when SteamVR loads it as VRInitError_Init_FileNotFound. Refuse to link instead.
target_link_options(driver_pimax PRIVATE -Wl,--no-undefined)

# Implicit Vulkan layer used only inside vrcompositor to rotate the right eye.
# Dev-only: the right-eye layer was superseded by the NVIDIA viewport fix and is not shipped.
add_library(pimax_layer SHARED EXCLUDE_FROM_ALL src/layer/pimax_layer.cpp)
target_compile_options(pimax_layer PRIVATE -Wall -Wextra -Wno-unused-parameter
  # Vulkan's structs are aggregate-initialised field by field throughout this layer; the warning is
  # about the fields the API leaves optional, not about an uninitialised value we rely on.
  -Wno-missing-field-initializers)
target_link_libraries(pimax_layer PRIVATE ${CMAKE_DL_LIBS})

add_executable(pimax-probe src/tools/probe.cpp)
target_link_libraries(pimax-probe PRIVATE pimax_core)

# Offline scoring of two distortion configurations, in degrees and pixels. The
# gate for every optics change; see docs/DISPLAY.md.
# Eye-tracker protocol tool (raw usbfs, no libusb). Needed to exercise calibration ops.
add_executable(tobii_probe tools/tobii_probe.cpp)

add_executable(warp_compare tools/warp_compare.cpp)
target_link_libraries(warp_compare PRIVATE pimax_core)

# Prints the warp at the centre and the four edges. The first sanity check after
# any optics change: the centre must land on exactly (0.5, 0.5).
add_executable(probe_distort tools/probe_distort.cpp)
target_link_libraries(probe_distort PRIVATE pimax_core)

# ---------------------------------------------------------------------------------------------
# Pimax Control: the overlay app SteamVR launches (see resources/pimax-control.vrmanifest).
#
# Card art comes from resources/guide/*.svg when librsvg is available, so the artwork can be edited
# without touching code; the built-in art stays as a fallback.
# ---------------------------------------------------------------------------------------------
# Valve ships the prebuilt client library in the SDK submodule; Pimax Control links it and is installed
# beside it (RUNPATH $ORIGIN), so no system-wide libopenvr_api is needed or shipped.
set(OPENVR_LIB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/openvr/lib/linux64" CACHE PATH
    "Directory holding libopenvr_api.so")

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(RSVG QUIET librsvg-2.0)
endif()

# Application-side check for the haptic chain: it calls TriggerHapticPulse and lets vrserver route the
# pulse to this driver, so a working motor means the whole path works, not just the HID message.
add_executable(haptic_test tools/haptic_test.cpp)
set_target_properties(haptic_test PROPERTIES BUILD_RPATH "${OPENVR_LIB_DIR}")
target_include_directories(haptic_test PRIVATE "${OPENVR_HEADERS}")
target_link_directories(haptic_test PRIVATE "${OPENVR_LIB_DIR}")
target_link_libraries(haptic_test PRIVATE openvr_api)

option(PIMAX_NO_GUIDE
  "Do not build Pimax Control; Qt 6 Gui and librsvg are otherwise required" OFF)

if(PIMAX_NO_GUIDE)
  message(STATUS "Pimax Control disabled (PIMAX_NO_GUIDE=ON)")
else()
  # The panel is Qt-compiled unconditionally, so a missing Qt is a configure-time failure with a way
  # out, not a build failure halfway through. The guide rasterises SVG itself; without librsvg it
  # cannot draw its cards, so that is required for the same reason.
  find_package(Qt6 COMPONENTS Gui QUIET)
  if(NOT Qt6Gui_FOUND)
    message(FATAL_ERROR
      "Pimax Control needs Qt 6 Gui for the settings panel. Install qt6-base-dev, or configure with "
      "-DPIMAX_NO_GUIDE=ON to build only the driver, probe and tools.")
  endif()
  if(NOT RSVG_FOUND)
    message(FATAL_ERROR
      "Pimax Control needs librsvg-2.0 for its card art. Install librsvg, or configure with "
      "-DPIMAX_NO_GUIDE=ON to build only the driver, probe and tools.")
  endif()

  add_executable(pimax_control tools/eye_placement_overlay.cpp tools/settings_panel.cpp
                               tools/gl_overlay.cpp)
  set_target_properties(pimax_control PROPERTIES
    OUTPUT_NAME pimax-control
    BUILD_RPATH "$ORIGIN"
    INSTALL_RPATH "$ORIGIN")
  target_include_directories(pimax_control PRIVATE "${OPENVR_HEADERS}" "${CMAKE_CURRENT_SOURCE_DIR}/tools")
  target_link_directories(pimax_control PRIVATE "${OPENVR_LIB_DIR}")
  target_link_libraries(pimax_control PRIVATE openvr_api Qt6::Gui)
  target_compile_definitions(pimax_control PRIVATE PIMAX_HAVE_QT=1 PIMAX_HAVE_RSVG=1)
  target_include_directories(pimax_control PRIVATE ${RSVG_INCLUDE_DIRS})
  target_link_directories(pimax_control PRIVATE ${RSVG_LIBRARY_DIRS})
  target_link_libraries(pimax_control PRIVATE ${RSVG_LIBRARIES})

  # Overlay textures go through a surfaceless EGL context so a content change is a texture swap rather than a
  # multi-megabyte copy into vrserver's shared memory.
  find_package(OpenGL QUIET)
  if(OpenGL_FOUND)
    target_link_libraries(pimax_control PRIVATE OpenGL::EGL OpenGL::GL)
    message(STATUS "Pimax Control: overlay textures via EGL/GL")
  else()
    message(STATUS "Pimax Control: no EGL/GL, overlay textures via SetOverlayRaw")
  endif()
  message(STATUS "Pimax Control: Qt ${Qt6Gui_VERSION}, librsvg ${RSVG_VERSION}")
endif()

# ---------------------------------------------------------------------------------------------
# P3C protocol layer: the 65-byte HID family used by Crystal Light, Crystal Super and K10/K11.
# Deliberately independent of the OG driver above and of OpenVR: p3c-probe links it, and the P3C
# device classes will sit on top of it without pulling the 1024-byte transport in.
# ---------------------------------------------------------------------------------------------
add_library(p3c_core STATIC
  src/p3c/HidRaw.cpp
  src/p3c/Protocol.cpp
  src/p3c/Status.cpp
  src/p3c/Device.cpp
)
target_include_directories(p3c_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_options(p3c_core PUBLIC -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(p3c_core PUBLIC Threads::Threads)

add_executable(p3c-probe tools/p3c_probe.cpp)
target_link_libraries(p3c-probe PRIVATE p3c_core)

# Offline parser checks. Runs anywhere; p3c-probe is the on-hardware check.
add_executable(p3c-selftest tests/p3c_selftest.cpp)
target_link_libraries(p3c-selftest PRIVATE p3c_core)
enable_testing()
add_test(NAME p3c-selftest COMMAND p3c-selftest)

# Assemble a drop-in SteamVR driver directory in build/pimax.
set(DRIVER_DIST "${CMAKE_BINARY_DIR}/pimax")
set(dist_targets driver_pimax pimax-probe)
set(dist_commands
  COMMAND ${CMAKE_COMMAND} -E rm -rf "${DRIVER_DIST}"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${DRIVER_DIST}/bin/linux64"
  COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:driver_pimax>"
          "${DRIVER_DIST}/bin/linux64/driver_pimax.so"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/resources"
          "${DRIVER_DIST}/resources"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/config"
          "${DRIVER_DIST}/config"
  COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_BINARY_DIR}/driver.vrdrivermanifest"
          "${DRIVER_DIST}/driver.vrdrivermanifest"
  COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:pimax-probe>"
          "${DRIVER_DIST}/pimax-probe")
if(NOT PIMAX_NO_GUIDE)
  list(APPEND dist_targets pimax_control)
  list(APPEND dist_commands
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:pimax_control>"
            "${DRIVER_DIST}/pimax-control")
endif()
add_custom_target(dist ALL ${dist_commands}
  DEPENDS ${dist_targets}
  COMMENT "Assembling SteamVR driver directory at ${DRIVER_DIST}"
)
