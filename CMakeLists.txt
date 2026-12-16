cmake_minimum_required(VERSION 3.16)
project(kspace_convolver C CXX)
if(WIN32)
  enable_language(RC)
endif()

# Windows version resource + manifest for one target (see resources/).
function(kc_add_version_resource target filetype original description manifest manifest_id)
  set(KC_RC_FILETYPE ${filetype})
  set(KC_RC_ORIGINAL ${original})
  set(KC_RC_DESCRIPTION ${description})
  set(KC_RC_MANIFEST ${CMAKE_SOURCE_DIR}/resources/${manifest})
  set(KC_RC_MANIFEST_ID ${manifest_id})
  set(KC_RC_VERSION_H ${CMAKE_SOURCE_DIR}/resources/version.h)
  configure_file(${CMAKE_SOURCE_DIR}/resources/version.rc.in ${CMAKE_BINARY_DIR}/${target}_version.rc @ONLY)
  target_sources(${target} PRIVATE ${CMAKE_BINARY_DIR}/${target}_version.rc)
  # The resource compiler's includes are not scanned: rebuild on any change.
  set_source_files_properties(${CMAKE_BINARY_DIR}/${target}_version.rc PROPERTIES
    OBJECT_DEPENDS "${KC_RC_VERSION_H};${KC_RC_MANIFEST}")
  if(MSVC)
    # The manifest comes from the resource; do not let the linker add another.
    target_link_options(${target} PRIVATE /MANIFEST:NO)
  endif()
endfunction()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(KC_BUILD_TESTS "Build the core tests" ON)
option(KC_BUILD_DESKTOP "Build the desktop painting app (GLFW + ImGui + miniaudio)" ON)

# ---------------------------------------------------------------- core
# Portable: no allocation after init, no exceptions needed, no OS calls.
# The same sources are meant to build for the bare-metal Pi later.
add_library(kc_core STATIC
  core/fft.cpp
  core/convolver.cpp
  core/spectral_mac.cpp
  core/ir_switcher.cpp
  core/zl_convolver.cpp
  core/zl_dual.cpp
  core/kspace_ir.cpp
  core/live_ir.cpp
  core/instant_live.cpp
  third_party/pffft/pffft.c)
target_include_directories(kc_core PUBLIC core)
# pffft: SIMD FFT (SSE / NEON), set up in arena memory; no malloc linked.
target_compile_definitions(kc_core PRIVATE PFFFT_NO_MALLOC)

# ---------------------------------------------------------------- canvas model
# Painter data and editing logic without GUI (shared by app, plugin, tests).
add_library(kc_model STATIC desktop/shared/canvas_model.cpp desktop/shared/image_io.cpp
  desktop/shared/live_runner.cpp desktop/shared/midi_map.cpp desktop/shared/presets.cpp)
find_package(Threads REQUIRED)
target_include_directories(kc_model PUBLIC desktop/shared)
target_include_directories(kc_model PRIVATE third_party/stb)
target_link_libraries(kc_model PUBLIC kc_core Threads::Threads)

# ---------------------------------------------------------------- tests
if(KC_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
  add_executable(test_core tests/test_core.cpp)
  target_link_libraries(test_core PRIVATE kc_core Threads::Threads)
  add_executable(test_model tests/test_model.cpp)
  target_link_libraries(test_model PRIVATE kc_model)
endif()

# ---------------------------------------------------------------- desktop
if(KC_BUILD_DESKTOP)
  set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
  add_subdirectory(third_party/glfw EXCLUDE_FROM_ALL)

  set(IMGUI third_party/imgui)
  add_library(imgui_core STATIC
    ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp
    ${IMGUI}/imgui_widgets.cpp ${IMGUI}/backends/imgui_impl_opengl3.cpp)
  target_include_directories(imgui_core PUBLIC ${IMGUI} ${IMGUI}/backends)
  add_library(imgui STATIC ${IMGUI}/backends/imgui_impl_glfw.cpp)
  target_link_libraries(imgui PUBLIC imgui_core glfw)

  add_library(miniaudio STATIC third_party/miniaudio/miniaudio.c)
  target_include_directories(miniaudio PUBLIC third_party/miniaudio)
  # The tone/noise generators are not used.
  target_compile_definitions(miniaudio PUBLIC MA_NO_GENERATION)

  # Painting UI + impulse-response worker, shared by the app and the plugin.
  add_library(kc_painter STATIC desktop/shared/painter.cpp desktop/cfl_io.cpp)
  target_include_directories(kc_painter PUBLIC desktop ${IMGUI})
  target_link_libraries(kc_painter PUBLIC kc_model kc_core miniaudio)

  add_executable(kspace_convolver WIN32 desktop/main.cpp desktop/engine.cpp desktop/midi_in.cpp)
  target_link_libraries(kspace_convolver PRIVATE kc_painter kc_core imgui miniaudio glfw)
  if(WIN32)
    kc_add_version_resource(kspace_convolver VFT_APP kspace_convolver.exe
                            "K-space Convolver (standalone)" app.manifest 1)
    target_link_libraries(kspace_convolver PRIVATE opengl32 ole32 winmm)
    # WIN32 subsystem: keep a normal main() as the entry point.
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
      target_link_options(kspace_convolver PRIVATE -Wl,--subsystem,windows)
    endif()
  else()
    find_package(OpenGL REQUIRED)
    target_link_libraries(kspace_convolver PRIVATE OpenGL::GL pthread dl m)
  endif()
endif()

# ---------------------------------------------------------------- VST3 plugin
option(KC_BUILD_VST3 "Build the VST3 plugin (Windows editor)" ON)
if(KC_BUILD_VST3 AND KC_BUILD_DESKTOP AND WIN32)
  set(SDK third_party/vst3sdk)
  add_library(vst3sdk STATIC
    ${SDK}/base/source/baseiids.cpp ${SDK}/base/source/fbuffer.cpp ${SDK}/base/source/fdebug.cpp
    ${SDK}/base/source/fobject.cpp ${SDK}/base/source/fstreamer.cpp ${SDK}/base/source/fstring.cpp
    ${SDK}/base/source/updatehandler.cpp ${SDK}/base/thread/source/flock.cpp
    ${SDK}/pluginterfaces/base/coreiids.cpp ${SDK}/pluginterfaces/base/funknown.cpp
    ${SDK}/pluginterfaces/base/ustring.cpp ${SDK}/pluginterfaces/base/conststringtable.cpp
    ${SDK}/public.sdk/source/main/pluginfactory.cpp ${SDK}/public.sdk/source/main/moduleinit.cpp
    ${SDK}/public.sdk/source/vst/vstsinglecomponenteffect.cpp ${SDK}/public.sdk/source/vst/vstbus.cpp
    ${SDK}/public.sdk/source/vst/vstcomponentbase.cpp
    ${SDK}/public.sdk/source/vst/vstparameters.cpp ${SDK}/public.sdk/source/vst/vstinitiids.cpp
    ${SDK}/public.sdk/source/common/pluginview.cpp ${SDK}/public.sdk/source/common/commoniids.cpp)
  target_include_directories(vst3sdk PUBLIC ${SDK})
  target_compile_definitions(vst3sdk PUBLIC RELEASE=1 UNICODE _UNICODE)

  add_library(kspace_convolver_vst3 SHARED
    plugin/kc_factory.cpp plugin/kc_plugin.cpp plugin/kc_editor.cpp
    ${SDK}/public.sdk/source/main/dllmain.cpp
    ${IMGUI}/backends/imgui_impl_win32.cpp)
  target_include_directories(kspace_convolver_vst3 PRIVATE ${SDK} plugin)
  target_link_libraries(kspace_convolver_vst3 PRIVATE kc_painter kc_core imgui_core miniaudio vst3sdk
                        opengl32 gdi32 user32 shell32 ole32 dwmapi)
  kc_add_version_resource(kspace_convolver_vst3 VFT_DLL "K-space Convolver.vst3"
                          "K-space Convolver (VST3 effect)" dll.manifest 2)
  set_target_properties(kspace_convolver_vst3 PROPERTIES
    OUTPUT_NAME "K-space Convolver" PREFIX "" SUFFIX ".vst3")
  # Lay out the standard bundle: K-space Convolver.vst3/Contents/x86_64-win/K-space Convolver.vst3
  add_custom_command(TARGET kspace_convolver_vst3 POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/bundle/K-space Convolver.vst3/Contents/x86_64-win"
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:kspace_convolver_vst3>"
            "${CMAKE_BINARY_DIR}/bundle/K-space Convolver.vst3/Contents/x86_64-win/K-space Convolver.vst3")
endif()
