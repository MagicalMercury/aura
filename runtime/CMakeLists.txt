# ============================================================
# aura_rt 运行期库
#
# 两种构建方式：
#   1) 子模块（默认）：根 CMakeLists 的 `add_subdirectory(runtime)` 把它带进来，
#      `cmake --build build` 会一并增量构建 aura_rt（无变化不重编）。
#   2) 独立构建：`cmake -S runtime -B runtime/build [-DENABLE_ASAN=ON]`
#      （ASAN_Test.ps1 / runtime 单独调试走这条）
#
# 下面的 `if(独立构建)` 块只对方式 2 生效；作为子目录时编译器、标准、优化选项
# 全部继承根项目，避免重复设置互相覆盖。
# ============================================================

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.20)

    # 深度调试选项：开启后切换到 MSYS2 CLANG64 的 clang 并启用 AddressSanitizer
    # 默认关闭，使用环境变量配置的 g++（即当前常规模式）
    option(ENABLE_ASAN "启用 AddressSanitizer 深度调试（切换到 CLANG64 clang）" OFF)

    if(ENABLE_ASAN)
        set(CMAKE_C_COMPILER "C:/msys64/clang64/bin/clang.exe")
        set(CMAKE_CXX_COMPILER "C:/msys64/clang64/bin/clang++.exe")
    else()
        set(CMAKE_C_COMPILER "C:/msys64/ucrt64/bin/gcc.exe")
        set(CMAKE_CXX_COMPILER "C:/msys64/ucrt64/bin/g++.exe")
    endif()

    project(aura_rt LANGUAGES CXX)

    # 默认 Debug 编译
    if(NOT CMAKE_BUILD_TYPE)
        set(CMAKE_BUILD_TYPE Debug)
    endif()

    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wextra -Wpedantic")
    set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -g -O0")
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} -O3 -DNDEBUG")
    set(CMAKE_CXX_FLAGS_MINSIZEREL "${CMAKE_CXX_FLAGS_MINSIZEREL} -Os -DNDEBUG")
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
        message(STATUS ">>> 常规模式：环境变量配置的 g++")
    endif()
endif()

# ---- 源文件：递归收集，不再手动维护列表 ----
# CONFIGURE_DEPENDS：新增/删除 .cpp/.h/.tcc 时自动触发重新配置；无变化不重配。
file(GLOB_RECURSE AURA_RT_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
file(GLOB_RECURSE AURA_RT_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.tcc")

# 排除构建产物目录（runtime/build 里有 CMake 生成的 CompilerIdCXX.cpp 探测文件）
list(FILTER AURA_RT_SOURCES EXCLUDE REGEX "/build/")
list(FILTER AURA_RT_HEADERS EXCLUDE REGEX "/build/")

# 平台专用中断原语（Linux SIGURG / Windows APC + IOCP 伪完成包）：
# GLOB 会把两份都收进来，按平台各排除一份。
if(WIN32)
    list(FILTER AURA_RT_SOURCES EXCLUDE REGEX "safepoint_signal_linux\\.cpp$")
else()
    list(FILTER AURA_RT_SOURCES EXCLUDE REGEX "safepoint_interrupt_win\\.cpp$")
endif()

add_library(aura_rt STATIC ${AURA_RT_SOURCES} ${AURA_RT_HEADERS})

target_include_directories(aura_rt PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(aura_rt PUBLIC stdc++exp)   # <filesystem> (某些 GCC 版本需要)

# 作为子目录时，把库目标信息显式暴露在状态行（便于确认根构建确实带上了它）
if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    message(STATUS ">>> aura_rt: 作为子模块构建（${CMAKE_CURRENT_SOURCE_DIR}）")
endif()
