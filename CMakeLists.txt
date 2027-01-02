cmake_minimum_required(VERSION 3.16)
# macOS: Big Sur or later (Apple's AudioUnitSDK needs 11.0). Ignored elsewhere.
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version")
project(kspace_convolver C CXX)
if(WIN32)
  enable_language(RC)
endif()
if(APPLE)
  enable_language(OBJCXX)
  set(CMAKE_OBJCXX_STANDARD 17)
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

if(MSVC)
  add_compile_definitions(NOMINMAX _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
  add_compile_options(/utf-8 /bigobj)
endif()

option(KC_BUILD_TESTS "Build the core tests" ON)
option(KC_BUILD_DESKTOP "Build the painter libraries (ImGui + miniaudio) used by the app and plugins" ON)
if(APPLE)
  # The standalone app is not ported to macOS yet (the plugins are).
  option(KC_BUILD_APP "Build the standalone desktop app (GLFW)" OFF)
else()
  option(KC_BUILD_APP "Build the standalone desktop app (GLFW)" ON)
endif()

# ---------------------------------------------------------------- core
# Portable: no allocation after init, no exceptions needed, no OS calls.
# The same sources are meant to build for the bare-metal Pi later.
add_library(kc_core STATIC
  core/fft.cpp
  core/convolver.cpp
  core/spectral_mac.cpp
  core/test_sound.cpp core/key_synth.cpp
  core/ir_switcher.cpp
  core/zl_convolver.cpp
  core/zl_dual.cpp
  core/kspace_ir.cpp
  core/live_ir.cpp
  core/instant_live.cpp core/fx.cpp core/fx_scenes.cpp core/fx_talkbox.cpp
  third_party/pffft/pffft.c)
target_include_directories(kc_core PUBLIC core)
# pffft: SIMD FFT (SSE / NEON), set up in arena memory; no malloc linked.
target_compile_definitions(kc_core PRIVATE PFFFT_NO_MALLOC)

# ---------------------------------------------------------------- canvas model
# Painter data and editing logic without GUI (shared by app, plugin, tests).
# WebP pictures: the decoder half of libwebp.
file(GLOB KC_WEBP CONFIGURE_DEPENDS third_party/libwebp/src/*/*.c)
add_library(webpdec STATIC ${KC_WEBP})
target_include_directories(webpdec PUBLIC third_party/libwebp)
set_target_properties(webpdec PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(NOT MSVC)
  target_compile_options(webpdec PRIVATE -w)
endif()

add_library(kc_model STATIC desktop/shared/canvas_model.cpp desktop/shared/image_io.cpp
  desktop/shared/live_runner.cpp desktop/shared/midi_map.cpp desktop/shared/presets.cpp
  desktop/shared/fx_model.cpp desktop/shared/front_model.cpp desktop/shared/shape.cpp desktop/shared/shape_solve.cpp
  desktop/shared/shape_film.cpp
  desktop/shared/chord_ear.cpp)
if(APPLE)
  target_sources(kc_model PRIVATE desktop/shared/shape_film_mac.mm)
  set_source_files_properties(desktop/shared/shape_film_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(kc_model PUBLIC "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo" "-framework Foundation")
endif()
find_package(Threads REQUIRED)
target_include_directories(kc_model PUBLIC desktop/shared)
target_include_directories(kc_model PRIVATE third_party/stb)
target_link_libraries(kc_model PUBLIC kc_core Threads::Threads)
target_link_libraries(kc_model PRIVATE webpdec)
# TIFF, HEIC and AVIF pictures: the system's own decoders.
if(WIN32)
  target_link_libraries(kc_model PUBLIC windowscodecs ole32)
elseif(APPLE)
  target_link_libraries(kc_model PUBLIC "-framework ImageIO" "-framework CoreGraphics" "-framework CoreFoundation")
endif()

# ---------------------------------------------------------------- tests
if(KC_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
  add_executable(test_core tests/test_core.cpp)
  target_link_libraries(test_core PRIVATE kc_core Threads::Threads)
  add_executable(test_model tests/test_model.cpp)
  target_link_libraries(test_model PRIVATE kc_model)
  add_executable(test_presets tests/test_presets.cpp)
  add_executable(test_key_synth tests/test_key_synth.cpp)
  target_link_libraries(test_key_synth PRIVATE kc_core Threads::Threads)
  add_executable(test_echo tests/test_echo.cpp)
  target_link_libraries(test_echo PRIVATE kc_core Threads::Threads)
  add_executable(test_front_model tests/test_front_model.cpp)
  add_executable(test_clicks tests/test_clicks.cpp)
  target_link_libraries(test_clicks PRIVATE kc_model)
  target_link_libraries(test_front_model PRIVATE kc_model)
  target_link_libraries(test_presets PRIVATE kc_model)
  add_executable(test_talkbox tests/test_talkbox.cpp)
  target_link_libraries(test_talkbox PRIVATE kc_core)
  add_executable(test_scenes tests/test_scenes.cpp core/fx_scenes.cpp)
  add_executable(test_robust tests/test_robust.cpp)
  target_link_libraries(test_robust PRIVATE kc_model Threads::Threads)
  add_executable(test_pictures tests/test_pictures.cpp)
  target_link_libraries(test_pictures PRIVATE kc_model)
  add_executable(test_shape tests/test_shape.cpp)
  target_link_libraries(test_shape PRIVATE kc_model)
  enable_testing()
  foreach(t core model key_synth echo front_model clicks talkbox scenes robust)
    add_test(NAME ${t} COMMAND test_${t})
  endforeach()
  add_test(NAME shape COMMAND test_shape ${CMAKE_SOURCE_DIR}/tests/data)
  add_test(NAME pictures COMMAND test_pictures ${CMAKE_SOURCE_DIR}/tests/data)
  add_test(NAME presets COMMAND test_presets ${CMAKE_SOURCE_DIR}/tests/data)
endif()

# ---------------------------------------------------------------- desktop
if(KC_BUILD_DESKTOP)
  set(IMGUI third_party/imgui)
  add_library(imgui_core STATIC
    ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp
    ${IMGUI}/imgui_widgets.cpp ${IMGUI}/backends/imgui_impl_opengl3.cpp)
  target_include_directories(imgui_core PUBLIC ${IMGUI} ${IMGUI}/backends)

  add_library(miniaudio STATIC third_party/miniaudio/miniaudio.c)
  target_include_directories(miniaudio PUBLIC third_party/miniaudio)
  # The tone/noise generators are not used.
  target_compile_definitions(miniaudio PUBLIC MA_NO_GENERATION)

  # Painting UI + impulse-response worker, shared by the app and the plugin.
  add_library(kc_painter STATIC desktop/shared/painter.cpp desktop/shared/rack_ui.cpp desktop/shared/preset_browser.cpp
    desktop/shared/rack_board.cpp desktop/shared/sound_panel.cpp desktop/shared/keyboard_panel.cpp desktop/shared/shape_ui.cpp desktop/shared/audio_clip.cpp desktop/cfl_io.cpp
    third_party/barlow/barlow.cpp)
  if(APPLE)
    target_sources(kc_painter PRIVATE desktop/shared/audio_clip_mac.mm)
    set_source_files_properties(desktop/shared/audio_clip_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  elseif(WIN32)
    target_link_libraries(kc_painter PUBLIC comdlg32)
  endif()
  target_include_directories(kc_painter PUBLIC desktop ${IMGUI})
  target_link_libraries(kc_painter PUBLIC kc_model miniaudio)
  if(APPLE)
    target_compile_definitions(kc_painter PUBLIC GL_SILENCE_DEPRECATION)
    target_link_libraries(kc_painter PUBLIC "-framework OpenGL" "-framework CoreFoundation"
                          "-framework CoreAudio" "-framework AudioToolbox" "-framework Cocoa"
                          "-framework UniformTypeIdentifiers")
  endif()
endif()

# Clicks through the Presets window without a screen (Dear ImGui's test hooks).
if(KC_BUILD_DESKTOP AND KC_BUILD_TESTS)
  add_library(imgui_test STATIC ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp
    ${IMGUI}/imgui_widgets.cpp)
  target_compile_definitions(imgui_test PUBLIC IMGUI_ENABLE_TEST_ENGINE IMGUI_DISABLE_DEMO_WINDOWS
    IMGUI_DISABLE_DEBUG_TOOLS)
  target_include_directories(imgui_test PUBLIC ${IMGUI} desktop/shared)
  foreach(t "test_preset_window;preset_browser" "test_rack_board;rack_board" "test_sound_panel;sound_panel"
      "test_keyboard_panel;keyboard_panel")
    list(GET t 0 name)
    list(GET t 1 part)
    add_executable(${name} tests/${name}.cpp desktop/shared/${part}.cpp)
    target_link_libraries(${name} PRIVATE imgui_test kc_model)
    string(REPLACE "test_" "" t ${name})
    add_test(NAME ${t} COMMAND ${name})
  endforeach()
endif()

if(KC_BUILD_DESKTOP AND KC_BUILD_APP)
  set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
  add_subdirectory(third_party/glfw EXCLUDE_FROM_ALL)
  add_library(imgui STATIC ${IMGUI}/backends/imgui_impl_glfw.cpp)
  target_link_libraries(imgui PUBLIC imgui_core glfw)

  add_executable(kspace_convolver WIN32 desktop/main.cpp desktop/engine.cpp desktop/midi_in.cpp)
  if(MSVC)
    target_link_options(kspace_convolver PRIVATE /ENTRY:mainCRTStartup)  # a window program with main()
  endif()
  target_link_libraries(kspace_convolver PRIVATE kc_painter imgui miniaudio glfw)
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
option(KC_BUILD_VST3 "Build the VST3 plugin (Windows, macOS)" ON)
option(KC_BUILD_AU "Build the Audio Unit (macOS, wraps the VST3)" ON)
if(KC_BUILD_VST3 AND KC_BUILD_DESKTOP)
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
  if(APPLE)
    target_link_libraries(vst3sdk PUBLIC "-framework CoreFoundation" "-framework Foundation")
  endif()
endif()

# Loads the built plugin as Windows hosts do (run_win_load_test.sh does the same when cross-building).
if(KC_BUILD_VST3 AND KC_BUILD_DESKTOP AND KC_BUILD_TESTS AND WIN32 AND NOT CMAKE_CROSSCOMPILING)
  add_executable(win_load_test tests/win_load_test.cpp ${SDK}/public.sdk/source/common/memorystream.cpp)
  target_link_libraries(win_load_test PRIVATE vst3sdk ole32)
  if(MINGW)
    target_link_options(win_load_test PRIVATE -municode)
  endif()
  add_test(NAME win_load COMMAND win_load_test
    "${CMAKE_BINARY_DIR}/bundle/K-space Convolver.vst3/Contents/x86_64-win/K-space Convolver.vst3")
endif()

# The plugin itself, driven like a host would (no window). On Linux, where
# there is no plugin to ship, tests/stubs stands in for the GL headers.
if(KC_BUILD_VST3 AND KC_BUILD_DESKTOP AND KC_BUILD_TESTS AND NOT WIN32 AND NOT APPLE)
  add_library(plugin_native STATIC plugin/kc_plugin.cpp plugin/kc_editor.cpp
    ${SDK}/public.sdk/source/common/memorystream.cpp)
  target_include_directories(plugin_native PUBLIC ${SDK} plugin desktop tests/stubs)
  target_link_libraries(plugin_native PUBLIC kc_painter imgui_core miniaudio vst3sdk Threads::Threads ${CMAKE_DL_LIBS})
  foreach(t plugin_host plugin_stereo plugin_shape)
    add_executable(${t}_test tests/${t}_test.cpp)
    target_link_libraries(${t}_test PRIVATE plugin_native)
    add_test(NAME ${t} COMMAND ${t}_test)
  endforeach()
endif()

if(KC_BUILD_VST3 AND KC_BUILD_DESKTOP AND WIN32)
  add_library(kspace_convolver_vst3 SHARED
    plugin/kc_factory.cpp plugin/kc_plugin.cpp plugin/kc_editor.cpp
    ${SDK}/public.sdk/source/main/dllmain.cpp
    ${IMGUI}/backends/imgui_impl_win32.cpp)
  target_include_directories(kspace_convolver_vst3 PRIVATE ${SDK} plugin)
  target_link_libraries(kspace_convolver_vst3 PRIVATE kc_painter imgui_core miniaudio vst3sdk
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

# ---------------------------------------------------------------- macOS: VST3 + Audio Unit
# Universal build: cmake -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" ...
# Both bundles are ad-hoc signed after the build (Apple silicon needs a
# signature to load code); see .github/workflows/mac.yml for packaging.
if(KC_BUILD_VST3 AND KC_BUILD_DESKTOP AND APPLE)
  file(STRINGS resources/version.h _kc_ver REGEX "^#define KC_VERSION_(MAJOR|MINOR|PATCH) ")
  foreach(_l ${_kc_ver})
    string(REGEX MATCH "KC_VERSION_([A-Z]+) ([0-9]+)" _m "${_l}")
    set(KC_V_${CMAKE_MATCH_1} ${CMAKE_MATCH_2})
  endforeach()
  set(KC_VERSION "${KC_V_MAJOR}.${KC_V_MINOR}.${KC_V_PATCH}")
  set(KC_AUTHOR "memnoch800")
  math(EXPR KC_AU_VERSION_INT "(${KC_V_MAJOR} << 16) | (${KC_V_MINOR} << 8) | ${KC_V_PATCH}")
  math(EXPR KC_AU_VERSION_HEX "${KC_AU_VERSION_INT}" OUTPUT_FORMAT HEXADECIMAL)

  set(KC_VST3_NAME "K-space Convolver")
  configure_file(resources/mac/vst3-Info.plist.in ${CMAKE_BINARY_DIR}/vst3-Info.plist @ONLY)
  add_library(kspace_convolver_vst3 MODULE
    plugin/kc_factory.cpp plugin/kc_plugin.cpp plugin/kc_editor.cpp plugin/kc_editor_mac.mm
    ${SDK}/public.sdk/source/main/macmain.cpp)
  set_source_files_properties(plugin/kc_editor_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_include_directories(kspace_convolver_vst3 PRIVATE ${SDK} plugin)
  target_link_libraries(kspace_convolver_vst3 PRIVATE kc_painter imgui_core miniaudio vst3sdk
                        "-framework Cocoa" "-framework OpenGL" "-framework Carbon")
  target_link_options(kspace_convolver_vst3 PRIVATE
    "-Wl,-exported_symbols_list,${CMAKE_SOURCE_DIR}/${SDK}/public.sdk/source/main/macexport.exp")
  set_target_properties(kspace_convolver_vst3 PROPERTIES
    BUNDLE TRUE BUNDLE_EXTENSION vst3 OUTPUT_NAME "${KC_VST3_NAME}"
    MACOSX_BUNDLE_INFO_PLIST ${CMAKE_BINARY_DIR}/vst3-Info.plist
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bundle
    VISIBILITY_INLINES_HIDDEN ON CXX_VISIBILITY_PRESET hidden OBJCXX_VISIBILITY_PRESET hidden)
  set(KC_VST3_BUNDLE "${CMAKE_BINARY_DIR}/bundle/${KC_VST3_NAME}.vst3")
  add_custom_command(TARGET kspace_convolver_vst3 POST_BUILD
    COMMAND /bin/sh -c "printf 'BNDL????' > '${KC_VST3_BUNDLE}/Contents/PkgInfo'"
    COMMAND codesign --force --sign - "${KC_VST3_BUNDLE}"
    VERBATIM)

  if(KC_BUILD_AU)
    set(AUSDK third_party/AudioUnitSDK)
    configure_file(resources/mac/au-Info.plist.in ${CMAKE_BINARY_DIR}/au-Info.plist @ONLY)
    file(GLOB KC_AUSDK_SOURCES ${AUSDK}/src/AudioUnitSDK/*.cpp)
    set(AUW ${SDK}/public.sdk/source/vst/auwrapper)
    set(HOST ${SDK}/public.sdk/source/vst/hosting)
    add_library(kspace_convolver_au MODULE
      ${AUW}/auwrapper.mm ${AUW}/aucocoaview.mm ${AUW}/NSDataIBStream.mm
      ${HOST}/eventlist.cpp ${HOST}/hostclasses.cpp ${HOST}/parameterchanges.cpp
      ${HOST}/pluginterfacesupport.cpp ${HOST}/processdata.cpp
      ${SDK}/base/source/fdynlib.cpp ${SDK}/base/source/timer.cpp
      ${SDK}/public.sdk/source/vst/vsteditcontroller.cpp
      ${SDK}/public.sdk/source/vst/utility/stringconvert.cpp
      ${SDK}/public.sdk/source/common/commonstringconvert.cpp
      ${KC_AUSDK_SOURCES})
    target_include_directories(kspace_convolver_au PRIVATE ${SDK} ${AUSDK}/include)
    # One Cocoa view class name per build, so two versions never clash.
    target_compile_definitions(kspace_convolver_au PRIVATE
      SMTG_AUWRAPPER_USES_AUSDK CA_USE_AUDIO_PLUGIN_ONLY=0
      SMTG_AUCocoaUIBase_CLASS_NAME=SMTG_AUCocoaUIBase_KspaceConvolver_${KC_V_MAJOR}_${KC_V_MINOR}_${KC_V_PATCH})
    target_compile_options(kspace_convolver_au PRIVATE -Wno-deprecated-declarations)
    target_link_libraries(kspace_convolver_au PRIVATE vst3sdk
      "-framework AudioUnit" "-framework CoreMIDI" "-framework AudioToolbox" "-framework CoreFoundation"
      "-framework Carbon" "-framework Cocoa" "-framework CoreAudio")
    set_target_properties(kspace_convolver_au PROPERTIES
      BUNDLE TRUE BUNDLE_EXTENSION component OUTPUT_NAME "${KC_VST3_NAME}"
      MACOSX_BUNDLE_INFO_PLIST ${CMAKE_BINARY_DIR}/au-Info.plist
      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bundle
      CXX_STANDARD 23 OBJCXX_STANDARD 23)  # AudioUnitSDK 1.4 uses std::expected
    add_dependencies(kspace_convolver_au kspace_convolver_vst3)
    # The wrapper loads the VST3 from Contents/Resources/plugin.vst3.
    set(KC_AU_BUNDLE "${CMAKE_BINARY_DIR}/bundle/${KC_VST3_NAME}.component")
    add_custom_command(TARGET kspace_convolver_au POST_BUILD
      COMMAND /bin/sh -c "printf 'BNDL????' > '${KC_AU_BUNDLE}/Contents/PkgInfo'"
      COMMAND ${CMAKE_COMMAND} -E rm -rf "${KC_AU_BUNDLE}/Contents/Resources/plugin.vst3"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${KC_AU_BUNDLE}/Contents/Resources"
      COMMAND /bin/cp -R "${KC_VST3_BUNDLE}" "${KC_AU_BUNDLE}/Contents/Resources/plugin.vst3"
      COMMAND codesign --force --sign - "${KC_AU_BUNDLE}"
      VERBATIM)
  endif()
endif()
