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

# ---- 预编译头（PCH）----
# 为什么：68 个 TU 每个冷编译约 2.5 s，其中 **phase parsing 占 44%**（-ftime-report 实测），
#   大头是每个 TU 重复解析同一批头。实测 include 分布：
#   <sstream>×28、<algorithm>×27、CodeGen.h×25、BuiltinRegistry.h×24、SemType.h×20。
#
# 实测收益（2026-12-12，g++ 16.2.0，-g -O0，8 核）：
#   · 单 TU（改一个 .cpp ⇒ 只重编它，日常最常走这条）：2.46 s → 1.78 s（**−28%**）
#     parsing 阶段 1.09 s → 0.19 s
#   · 全量冷构建（68 TU 并行）：24.4 s → 22.6 s（−7%，被并行度稀释，
#     且要额外承担一次 PCH 生成 ≈1.5 s）
#
# 选材原则：**放了就必须放全**。实测「标准库 + Stmt.h + SemType.h 但**不放 CodeGen.h**」
#   对 ExprCall.cpp 这类 TU **零收益**（2.55 s ≈ 基线）——因为它自己仍要 #include CodeGen.h，
#   25/68 的 TU 都这样 ⇒ 那个 160 KB 的头才是 parsing 成本的主体，必须入表。
#   ⚠️ 代价：改动 PCH 里的任一项目头（尤其 CodeGen.h）会触发 PCH 重建 + 依赖它的 TU 重编。
#      但那是「改了公共头」本来就有的代价；PCH 只是把「每 TU 解析一遍」变成「解析一次」。
#
# 注意 1：GCC 的 PCH 是「前置强制包含」（-include），会**隐式**把公共头带给每个 TU
#   ⇒ 某 TU 漏写 #include 也能编过。项目内部可接受（不是对外发布头文件库）。
# 注意 2（坑）：`cmake_pch.hxx` 由 **configure 阶段**写入
#   `build/CMakeFiles/<target>.dir/`。因此
#   · **不要**用「删 CMakeFiles/aurac.dir 强制全量重编」——会把 cmake_pch.hxx 一起删掉，
#     ninja 随即报 `cmake_pch.hxx ... missing and no known rule to make it`；
#     正确做法：`cmake -S . -B build` 重新 configure，或 `cmake --build build --clean-first`。
#   · 改了**本列表**（PCH 内容）后，若 ninja 仍报 `no work to do`，删一次
#     `build/CMakeFiles/aurac.dir/cmake_pch.hxx.gch` 强制重建（configure 重写 hxx 的 mtime
#     可能反而比旧 .gch 更早，ninja 按 mtime 判定）。
target_precompile_headers(aurac PRIVATE
    # --- 标准库（稳定）---
    <string>
    <string_view>
    <vector>
    <map>
    <set>
    <unordered_map>
    <unordered_set>
    <memory>
    <functional>
    <algorithm>
    <ranges>
    <utility>
    <optional>
    <variant>
    <sstream>
    <iostream>
    <filesystem>
    <cstdint>
    <cstring>
    <cctype>
    <cstdlib>
    <stdexcept>
    # --- 项目头（必须含 CodeGen.h，理由见上）---
    ${CMAKE_CURRENT_SOURCE_DIR}/src/AST/Stmt.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Sema/SemType.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/CodeGen/CodeGen.h
)

# ---- 运行期库子模块 ----
# runtime/ 作为子目录参与根构建：`cmake --build build` 会一并增量构建 aura_rt；
# runtime 没有变化时 ninja 不会重编。runtime/CMakeLists.txt 仍可单独配置：
#   cmake -S runtime -B runtime/build   （ASAN_Test.ps1 走这条路径）
add_subdirectory(runtime)

# ---- 单元测试 ----
# test/ **始终**作为子模块加入根工程，这样 CLion 的 CMake / CTest / Google Test
# 面板能看到 aura_tests* 测试目标与测试列表（2026-12-16：配合 test/framework 的
# Google Test 兼容层使用）。默认用 EXCLUDE_FROM_ALL：
#   · OFF（默认）：目标/测试注册可见，但 `cmake --build build` 不会顺带编译测试 exe；
#   · ON          ：测试 exe 纳入默认 ALL（等价于旧行为 -DAURA_BUILD_TESTS=ON）；
#   · test/build 仍可独立构建（`cmake -S test -B test/build`）。
option(AURA_BUILD_TESTS "把 test/ 纳入默认 ALL（OFF 时仍注册目标/测试，但不默认编译）" OFF)
enable_testing()
if(AURA_BUILD_TESTS)
    add_subdirectory(test)
else()
    add_subdirectory(test EXCLUDE_FROM_ALL)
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
