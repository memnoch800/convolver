cmake_minimum_required(VERSION 3.16)
project(kspace_convolver C CXX)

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
  core/ir_switcher.cpp
  core/kspace_ir.cpp)
target_include_directories(kc_core PUBLIC core)

# ---------------------------------------------------------------- tests
if(KC_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
  add_executable(test_core tests/test_core.cpp)
  target_link_libraries(test_core PRIVATE kc_core)
endif()

# ---------------------------------------------------------------- desktop
if(KC_BUILD_DESKTOP)
  set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
  add_subdirectory(third_party/glfw EXCLUDE_FROM_ALL)

  set(IMGUI third_party/imgui)
  add_library(imgui STATIC
    ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp
    ${IMGUI}/imgui_widgets.cpp
    ${IMGUI}/backends/imgui_impl_glfw.cpp ${IMGUI}/backends/imgui_impl_opengl3.cpp)
  target_include_directories(imgui PUBLIC ${IMGUI} ${IMGUI}/backends)
  target_link_libraries(imgui PUBLIC glfw)

  add_library(miniaudio STATIC third_party/miniaudio/miniaudio.c)
  target_include_directories(miniaudio PUBLIC third_party/miniaudio)
  # The tone/noise generators are not used.
  target_compile_definitions(miniaudio PUBLIC MA_NO_GENERATION)

  add_executable(kspace_convolver WIN32
    desktop/main.cpp desktop/engine.cpp desktop/cfl_io.cpp)
  target_link_libraries(kspace_convolver PRIVATE kc_core imgui miniaudio glfw)
  if(WIN32)
    target_link_libraries(kspace_convolver PRIVATE opengl32 ole32)
    # WIN32 subsystem: keep a normal main() as the entry point.
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
      target_link_options(kspace_convolver PRIVATE -Wl,--subsystem,windows)
    endif()
  else()
    find_package(OpenGL REQUIRED)
    target_link_libraries(kspace_convolver PRIVATE OpenGL::GL pthread dl m)
  endif()
endif()
