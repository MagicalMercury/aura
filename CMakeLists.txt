cmake_minimum_required(VERSION 4.1)

# 深度调试选项：开启后切换到 MSYS2 CLANG64 的 clang 并启用 AddressSanitizer
# 默认关闭，使用环境变量配置的 g++（UCRT64 GCC，即当前常规模式）
option(ENABLE_ASAN "启用 AddressSanitizer 深度调试（切换到 CLANG64 clang）" OFF)

if(ENABLE_ASAN)
    # 深度调试：CLANG64 的 clang 带 ASAN 运行时，UCRT64 的 GCC 不支持 ASAN
    set(CMAKE_C_COMPILER "C:/msys64/clang64/bin/clang.exe")
    set(CMAKE_CXX_COMPILER "C:/msys64/clang64/bin/clang++.exe")
else()
    # 常规模式：使用环境变量配置的 g++（UCRT64 GCC）
    set(CMAKE_C_COMPILER "C:/msys64/ucrt64/bin/gcc.exe")
    set(CMAKE_CXX_COMPILER "C:/msys64/ucrt64/bin/g++.exe")
endif()

project(Aura)

# ccache：重复构建/切分支后命中对象缓存（2026-11-08）
find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
    set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
    message(STATUS ">>> ccache: ${CCACHE_PROGRAM}")
endif()

# 默认 Debug 编译
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wextra -Wpedantic")
set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -g -O0")
set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -O2 -DNDEBUG")
set(CMAKE_CXX_FLAGS_MINSIZEREL "${CMAKE_CXX_FLAGS_MINSIZEREL} -Os -g -DNDEBUG")
set(CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO} -O2 -g -DNDEBUG")

# AddressSanitizer 配置（仅在 ENABLE_ASAN 开启时生效）
# 注意：clang++ 默认调用 UCRT64 的 GNU ld，但 GNU ld 不会自动链接 ASAN 运行时库。
# 必须用 -fuse-ld=lld 强制 clang 使用 clang64 自带的 ld.lld，后者能正确发现并链接
# libclang_rt.asan_dynamic-x86_64.dll.a 等运行时库。
if(ENABLE_ASAN)
    message(STATUS ">>> 深度调试模式：CLANG64 clang + lld + AddressSanitizer")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fsanitize=address -fno-omit-frame-pointer -g")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -fsanitize=address -fno-omit-frame-pointer -g")
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -fsanitize=address -fuse-ld=lld")
    set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -fsanitize=address -fuse-ld=lld")
else()
    message(STATUS ">>> 常规模式：UCRT64 g++")
endif()

# 禁用 C++20 模块自动扫描（本项目不使用模块）
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# ---- 源码：递归收集，不再手动维护列表 ----
# CONFIGURE_DEPENDS：新增/删除 .cpp/.h 时由构建系统自动检测并重新配置；
# 没有文件变化时不触发 reconfigure（增量构建保持原样）。
# 排除构建产物目录（若 build 目录误落在 src 下）。
file(GLOB_RECURSE AURA_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
file(GLOB_RECURSE AURA_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.h")
list(FILTER AURA_SOURCES EXCLUDE REGEX "/build/")
list(FILTER AURA_HEADERS EXCLUDE REGEX "/build/")

add_executable(aurac ${AURA_SOURCES} ${AURA_HEADERS})

target_include_directories(aurac PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

# ---- 运行期库子模块 ----
# runtime/ 作为子目录参与根构建：`cmake --build build` 会一并增量构建 aura_rt；
# runtime 没有变化时 ninja 不会重编。runtime/CMakeLists.txt 仍可单独配置：
#   cmake -S runtime -B runtime/build   （ASAN_Test.ps1 走这条路径）
add_subdirectory(runtime)

# ---- 单元测试（可选，默认关）----
# 打开后 test/ 作为子模块进入根构建，CLion 的 CMake 面板就能看到
# `aura_tests` / `aura_tests_<category>` 目标并直接右键运行。
#   · 命令行：cmake -S . -B build -DAURA_BUILD_TESTS=ON
#   · CLion ：Settings → Build, Execution, Deployment → CMake → Debug
#             → CMake options 追加 -DAURA_BUILD_TESTS=ON → Reload CMake Project
# 关着的时候 test/build 仍可独立构建（`cmake -S test -B test/build`）。
option(AURA_BUILD_TESTS "把 test/ 作为子模块一起构建（CLion 可见测试目标）" OFF)
if(AURA_BUILD_TESTS)
    enable_testing()
    add_subdirectory(test)
endif()

# ASAN 模式下：编译后将 ASAN 动态运行时 DLL 复制到 aurac 输出目录
# 这样 aurac.exe 同目录就有 libclang_rt.asan_dynamic-x86_64.dll，运行时自动找到
if(ENABLE_ASAN)
    set(ASAN_DLL "C:/msys64/clang64/bin/libclang_rt.asan_dynamic-x86_64.dll")
    add_custom_command(TARGET aurac POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${ASAN_DLL}"
            "$<TARGET_FILE_DIR:aurac>"
        COMMENT "Copying ASAN runtime DLL to output directory")
endif()
