# ============================================================
# test/CMakeLists.txt — Aura 编译器单元测试
#
# 构建策略（2026-11-08）：
#   · aura_tests            兼容总入口：链接全部测试 OBJECT，仍可直接运行；
#   · aura_tests_<category> 按类别拆分：rt/lexer/parser/ast/sema/codegen/diag/module/integration；
#   · 编译器/运行时核心为 OBJECT 库 aura_test_core，所有 exe 共用，只编一次；
#   · 测试源也是 OBJECT 库，总入口与分类 exe 共用，不重复编译。
#
# 常用命令：
#   cmake --build test/build                    # 构建全部
#   cmake --build test/build --target aura_tests_sema
#   ./test/build/aura_tests_sema.exe            # 只跑 sema
#   ctest --test-dir test/build -j4             # 并行跑 9 个类别
#
# 目录组织（按编译器管道阶段）：
#   framework/    测试基础设施（框架 / 入口 / 辅助工具）
#   lexer/        词法分析单元测试
#   parser/       语法分析单元测试
#   ast/          AST 单元测试
#   sema/         语义分析单元测试
#   codegen/      代码生成单元测试
#   diag/         诊断引擎单元测试
#   module/       模块管理单元测试
#   integration/  端到端集成测试（example 回归）
#
# 用法：
#   ctest --test-dir build            # 运行全部测试
#   ./build/aura_tests.exe --filter=Lexer   # 运行指定套件（精确匹配套件名）
# ============================================================
# 独立构建：cmake -S test -B test/build（需要项目级设置）
# 子模块构建：根 CMakeLists 的 AURA_BUILD_TESTS=ON ⇒ add_subdirectory(test)，
#             此时编译器/标准等全部继承根项目，不再重复 project()。
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 4.1)
    project(AuraTests)
endif()

# ============================================================
# 覆盖率构建（gcov/gcovr）
#   AUTO = 仅当构建目录名为 build-cov 时自动启用（test/build-cov）；
#          ON/OFF = 命令行 -DAURA_COVERAGE=ON/OFF 强制。
#   必须在目标定义前以目录作用域加入：编译 --coverage + -fprofile-abs-path，
#   链接 --coverage（否则链接不到 gcov 运行时）。先 cmake 配置一次，
#   之后即可直接 cmake --build test/build-cov。
# ============================================================
set(AURA_COVERAGE "AUTO" CACHE STRING "Coverage instrumented build (AUTO/ON/OFF)")
set_property(CACHE AURA_COVERAGE PROPERTY STRINGS AUTO ON OFF)
get_filename_component(_aura_build_dir_name "${CMAKE_BINARY_DIR}" NAME)
if(AURA_COVERAGE STREQUAL "AUTO")
    if(_aura_build_dir_name STREQUAL "build-cov")
        set(_aura_coverage_enabled ON)
    else()
        set(_aura_coverage_enabled OFF)
    endif()
elseif(AURA_COVERAGE)
    set(_aura_coverage_enabled ON)
else()
    set(_aura_coverage_enabled OFF)
endif()

if(_aura_coverage_enabled)
    add_compile_options(--coverage)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        # 构建目录在 test/ 下时让 .gcno/.gcda 记录绝对源路径（旧手动配置同款）
        add_compile_options(-fprofile-abs-path)
    endif()
    add_link_options(--coverage)
    message(STATUS ">>> coverage: ON（--coverage -fprofile-abs-path，目录 ${_aura_build_dir_name}）")
else()
    message(STATUS ">>> coverage: OFF（目录 ${_aura_build_dir_name}；需要时 -DAURA_COVERAGE=ON）")
endif()

# ============================================================
# 源文件（递归收集，不再手动维护列表）
#   CONFIGURE_DEPENDS：新增/删除 .cpp/.h 时自动触发重新配置；无变化不重配。
#   · AURA_LIB_*  编译器核心（排除 main.cpp：测试自带 framework/test_main.cpp 入口）
#   · AURA_RT_*   runtime（平台专用中断原语按平台二选一）
#   · AURA_TEST_* 测试源与框架头（排除 build*/ 构建产物目录）
# ============================================================
file(GLOB_RECURSE AURA_LIB_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/*.cpp)
list(FILTER AURA_LIB_SOURCES EXCLUDE REGEX "/build")
list(FILTER AURA_LIB_SOURCES EXCLUDE REGEX "/main\\.cpp$")
file(GLOB_RECURSE AURA_LIB_HEADERS CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/*.h)

file(GLOB_RECURSE AURA_RT_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/../runtime/*.cpp)
list(FILTER AURA_RT_SOURCES EXCLUDE REGEX "/build")
if(WIN32)
    list(FILTER AURA_RT_SOURCES EXCLUDE REGEX "safepoint_signal_linux\\.cpp$")
else()
    list(FILTER AURA_RT_SOURCES EXCLUDE REGEX "safepoint_interrupt_win\\.cpp$")
endif()
file(GLOB_RECURSE AURA_RT_HEADERS CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/../runtime/*.h
    ${CMAKE_CURRENT_SOURCE_DIR}/../runtime/*.tcc)

# ============================================================
# 测试动态编译用的运行时预编译头（PCH）
#   测试里大量 g++ 调用每次都会编译 Aura 生成码；生成码统一 include
#   aura_rt.h（整棵运行头文件树）。这里在构建期预编译一次 aura_rt.h.gch，
#   测试命令通过 AURA_TEST_PCH_DIR 的 -I 命中它，不再每次重新解析。
#   头文件变更由 DEPENDS 触发重建；flags 与测试 g++ 命令保持一致
#   （-std=gnu++20 -fcoroutines -O0 -w，且测试命令禁止 -g）。
# ============================================================
set(AURA_TEST_PCH_DIR "${CMAKE_BINARY_DIR}/test_pch")
set(AURA_TEST_PCH_FILE "${AURA_TEST_PCH_DIR}/aura_rt.h.gch")
file(TO_CMAKE_PATH "${AURA_TEST_PCH_DIR}" AURA_TEST_PCH_DIR_FWD)
add_custom_command(
    OUTPUT "${AURA_TEST_PCH_FILE}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${AURA_TEST_PCH_DIR}"
    COMMAND "${CMAKE_CXX_COMPILER}" -std=gnu++20 -fcoroutines -O0 -w
            -I "${CMAKE_CURRENT_SOURCE_DIR}/../runtime"
            -x c++-header "${CMAKE_CURRENT_SOURCE_DIR}/../runtime/aura_rt.h"
            -o "${AURA_TEST_PCH_FILE}"
    DEPENDS ${AURA_RT_HEADERS} "${CMAKE_CURRENT_SOURCE_DIR}/../runtime/aura_rt.h"
    COMMENT "Precompiling aura_rt.h for test g++ helpers"
    VERBATIM
)
add_custom_target(aura_test_pch ALL DEPENDS "${AURA_TEST_PCH_FILE}")

file(GLOB_RECURSE AURA_TEST_SOURCES RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}
    CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
list(FILTER AURA_TEST_SOURCES EXCLUDE REGEX "^build")
file(GLOB_RECURSE AURA_TEST_HEADERS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}
    CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.h)
list(FILTER AURA_TEST_HEADERS EXCLUDE REGEX "^build")

list(LENGTH AURA_LIB_SOURCES _aura_n_lib)
list(LENGTH AURA_RT_SOURCES _aura_n_rt)
list(LENGTH AURA_TEST_SOURCES _aura_n_test)
message(STATUS ">>> 源文件（GLOB 递归）：编译器 ${_aura_n_lib} 个 .cpp / runtime ${_aura_n_rt} 个 .cpp / 测试 ${_aura_n_test} 个 .cpp")
find_package(Threads REQUIRED)

# ccache：测试构建同样吃缓存（2026-11-08）
find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
    set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
    message(STATUS ">>> ccache: ${CCACHE_PROGRAM}")
endif()

# ============================================================
# 编译器 / 运行时核心：OBJECT 库只编一次，供所有测试 exe 复用
# ============================================================
add_library(aura_test_core OBJECT ${AURA_LIB_SOURCES} ${AURA_LIB_HEADERS} ${AURA_RT_SOURCES} ${AURA_RT_HEADERS})
target_include_directories(aura_test_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../runtime
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_definitions(aura_test_core PRIVATE
    AURA_PROJECT_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
)

# ============================================================
# CLion Google Test 集成识别标记（2026-12-16）
#   CLion 的 CMake 测试框架探测（CMakeTestBuildSystemSupport.isTargetWithLibs）检查
#   可执行目标的链接参数里是否有 libgtest.a / gtest.lib。这里编一个空静态库并设
#   OUTPUT_NAME=gtest（MSYS2 产物 = libgtest.a），链接到所有 aura_tests* 测试 exe，
#   只作识别标记；测试列举/过滤/输出由 framework/test_main.cpp 的 --gtest_list_tests
#   / --gtest_filter 兼容层实现，不依赖真实 GoogleTest。
# ============================================================
add_library(aura_gtest_marker STATIC framework/gtest_marker.cpp)
set_target_properties(aura_gtest_marker PROPERTIES OUTPUT_NAME gtest)

# ============================================================
# 测试按类别拆分；测试源用 OBJECT 库只编一次。
#   aura_tests_<cat>  : 单类别 exe（只编/链接该类）
#   aura_tests        : 兼容总入口（链接全部 OBJECT，不重复编译测试源）
# ============================================================
set(AURA_TEST_CATEGORIES rt lexer parser ast sema codegen diag metadata module compile_time integration)
set(AURA_TEST_OBJECTS "")

function(aura_add_test_exe name)
    add_executable(${name} framework/test_main.cpp
        $<TARGET_OBJECTS:aura_test_core> ${ARGN})
    target_include_directories(${name} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
        ${CMAKE_CURRENT_SOURCE_DIR}/../runtime
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_compile_definitions(${name} PRIVATE
        AURA_PROJECT_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
        AURA_TEST_PCH_DIR="${AURA_TEST_PCH_DIR_FWD}"
    )
    add_dependencies(${name} aura_test_pch)
    target_link_libraries(${name} PRIVATE Threads::Threads aura_gtest_marker)
endfunction()

enable_testing()

foreach(cat IN LISTS AURA_TEST_CATEGORIES)
    set(cat_sources ${AURA_TEST_SOURCES})
    list(FILTER cat_sources INCLUDE REGEX "^${cat}/")
    if(NOT cat_sources)
        continue()
    endif()
    add_library(aura_tests_${cat}_obj OBJECT ${cat_sources})
    target_include_directories(aura_tests_${cat}_obj PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
        ${CMAKE_CURRENT_SOURCE_DIR}/../runtime
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_compile_definitions(aura_tests_${cat}_obj PRIVATE
        AURA_PROJECT_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
        AURA_TEST_PCH_DIR="${AURA_TEST_PCH_DIR_FWD}"
    )
    aura_add_test_exe(aura_tests_${cat} $<TARGET_OBJECTS:aura_tests_${cat}_obj>)
    add_test(NAME aura_tests_${cat} COMMAND aura_tests_${cat})
    list(APPEND AURA_TEST_OBJECTS $<TARGET_OBJECTS:aura_tests_${cat}_obj>)
endforeach()

# 兼容既有命令：.	estuildura_tests.exe
aura_add_test_exe(aura_tests ${AURA_TEST_OBJECTS})
