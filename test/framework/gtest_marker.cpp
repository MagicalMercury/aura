// ============================================================
// gtest_marker.cpp — CLion Google Test 集成识别标记（空静态库）
//
// CLion 的 CMake 测试框架探测（CMakeTestBuildSystemSupport.isTargetWithLibs）
// 检查可执行目标的链接参数中是否出现 libgtest.a / gtest.lib。
// test/CMakeLists.txt 把本文件编成静态库并设 OUTPUT_NAME=gtest，再链接给
// 各 aura_tests* 测试可执行文件，仅作识别标记；真实测试协议由
// test_main.cpp 的 --gtest_list_tests / --gtest_filter 兼容层实现，
// 不依赖真实 GoogleTest。
// ============================================================
namespace aura_gtest_marker {
int anchor() { return 0; }
} // namespace aura_gtest_marker
