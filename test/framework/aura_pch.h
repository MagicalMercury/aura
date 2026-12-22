#pragma once
// ============================================================
// aura_pch.h — test g++ helper 的 Aura 运行时预编译头参数
//
// test/CMakeLists.txt 构建时把 runtime/aura_rt.h 预编译为
// <build>/test_pch/aura_rt.h.gch，并通过 AURA_TEST_PCH_DIR 注入路径。
// 测试里给「Aura 生成码」调 g++ 时，把本函数的字符串放在 -I runtime **之前**：
//   g++ -std=gnu++20 -fcoroutines -O0 -w -I gen <pch> -I runtime ...
// g++ 会在该目录命中 aura_rt.h.gch，跳过每次重新解析整个运行时头文件树。
// 若未定义 AURA_TEST_PCH_DIR（非 CMake 构建），返回空串，行为退回普通头编译。
// ============================================================
#include <string>

namespace aura_test {

inline const std::string& auraTestPchInclude() {
    static const std::string flags =
#ifdef AURA_TEST_PCH_DIR
        std::string(" -I \"") + AURA_TEST_PCH_DIR + "\"";
#else
        std::string();
#endif
    return flags;
}

} // namespace aura_test
