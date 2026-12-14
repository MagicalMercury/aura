// ============================================================
// test/rt/test_call_depth_guard.cpp — 批 D（D4，2026-12-14，缺陷 8.11）
//   运行期调用深度守卫（runtime/logical_stack.h 的 CallDepthGuard）：
//   · 构造自增 / 析构回退（RAII 配平），与逻辑栈（g_lsDepth）完全独立；
//   · 达阈值抛 RuntimeError（kind=RuntimeError、message 含 "stack overflow"），抛时不自增；
//   · 异常展开路径也回退（catch 后可继续调用）。
//   （阈值环境变量 AURA_MAX_CALL_DEPTH 由探针验证：d4 系列进程级实测，
//     maxCallDepth() 静态缓存一次 ⇒ 进程内无法重复改 env 测试。）
// ============================================================
#include "logical_stack.h"
#include "types.h"                // Error（kind/message）
#include "builtin/string.h"       // GcString::view()（Error.kind/message）
#include "framework/test_framework.h"
#include <string>

using namespace aura_rt;

TEST(CallDepthGuard, IncrementsAndRestores) {
    g_callDepth = 0;
    {
        CallDepthGuard g;
        EXPECT_EQ(g_callDepth, 1u);
        {
            CallDepthGuard g2;
            EXPECT_EQ(g_callDepth, 2u);
        }
        EXPECT_EQ(g_callDepth, 1u);      // 内层析构回退
    }
    EXPECT_EQ(g_callDepth, 0u);
}

TEST(CallDepthGuard, IndependentFromLogicalStack) {
    g_callDepth = 0;
    g_lsDepth = 0;
    {
        CallDepthGuard g;
        EXPECT_EQ(g_callDepth, 1u);
        EXPECT_EQ(g_lsDepth, 0u);        // 不触碰逻辑栈（不 pushFrame）
    }
    EXPECT_EQ(g_callDepth, 0u);
    EXPECT_EQ(g_lsDepth, 0u);
}

TEST(CallDepthGuard, ThrowsAtThreshold) {
    g_callDepth = 0;
    const uint32_t lim = maxCallDepth();
    EXPECT_TRUE(lim >= 1u);
    g_callDepth = lim;                   // 已达阈值
    bool threw = false;
    std::string kind;
    std::string msg;
    try {
        CallDepthGuard g;
        (void)g;
    } catch (const Error& e) {
        threw = true;
        kind = e.kind ? std::string(e.kind->view()) : std::string();
        msg = e.message ? std::string(e.message->view()) : std::string();
    } catch (...) {
        threw = false;
    }
    EXPECT_TRUE(threw);
    EXPECT_EQ(kind, std::string("RuntimeError"));
    EXPECT_CONTAINS(msg, "stack overflow");
    EXPECT_EQ(g_callDepth, lim);         // 抛错时未自增（不泄漏计数）
    g_callDepth = 0;
}

TEST(CallDepthGuard, UnwindsOnExceptionPath) {
    g_callDepth = 0;
    bool caught = false;
    try {
        CallDepthGuard g;
        EXPECT_EQ(g_callDepth, 1u);
        throw 42;                        // 模拟被调用函数抛异常
    } catch (...) {
        caught = true;
    }
    EXPECT_TRUE(caught);
    EXPECT_EQ(g_callDepth, 0u);          // 异常展开析构已回退
}
