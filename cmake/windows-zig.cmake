# Cross-compile for 64-bit Windows from Linux or macOS using zig as the
# toolchain (pip install ziglang).
#   cmake -B build-win -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/windows-zig.cmake -DCMAKE_BUILD_TYPE=Release
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_C_COMPILER   ${CMAKE_CURRENT_LIST_DIR}/zig-cc)
set(CMAKE_CXX_COMPILER ${CMAKE_CURRENT_LIST_DIR}/zig-c++)
set(CMAKE_AR           ${CMAKE_CURRENT_LIST_DIR}/zig-ar)
set(CMAKE_RANLIB       ${CMAKE_CURRENT_LIST_DIR}/zig-ranlib)
set(CMAKE_RC_COMPILER  ${CMAKE_CURRENT_LIST_DIR}/zig-rc)
