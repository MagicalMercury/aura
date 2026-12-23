// ============================================================
// test/rt/test_string_float_format.cpp — 批 F（F3 / CT_R3 §9.6）：str(float) 最短往返
//
// 缺陷：`runtime/builtin/string.cpp` 的 `GcString::from(double)`（= `str(float)`）与
//   `GcString::append(double)`（= `s += float`）用 `snprintf("%.6g")` 固定 6 位有效数字：
//   `str(1.0)`="1"（可接受）、`str(0.1+0.2)`="0.3"、`str(1/3)`="0.333333"、
//   `str(123456789.5)`="1.23457e+08" ⇒ `float(str(x)) != x`（信息静默丢失）。
//
// 修法：改用 `std::to_chars`（无格式参数 = 最短表示，保证 round-trip；失败回退 "%.17g"）。
//   本文件用例：
//   1) 承重：关键值文本 + `float(str(x)) == x` 往返；
//   2) `append(double)` 与 `from(double)` 输出一致（`s += float` 同源）；
//   3) 不再出现「两个不相等的 double 打印成同一文本」（0.3 与 0.1+0.2）。
//
// ⚠️ 框架非 gtest：EXPECT_EQ 只对可 << 的类型安全（std::string 可用）；`--filter=RtStringFormat`。
// ============================================================
#include "builtin/string.h"      // GcString / string_to_float
#include "gc/gc.h"              // GcHeap / GcRootScope
#include "gc/handles.h"         // GcRootHandle<T>
#include "framework/test_framework.h"

#include <limits>
#include <string>

using aura_rt::GcRootHandle;
using aura_rt::GcRootScope;
using aura_rt::GcString;

namespace {

std::string viewOf(GcString* s) {
    if (s == nullptr) return std::string("<null>");
    return std::string(s->view());
}

// 格式化一个 double（走 from(double)）并在返回前立刻取文本/往返校验
struct FmtResult {
    std::string text;
    double back = 0.0;
};

FmtResult fmtAndBack(double v) {
    GcString* s = GcString::from(v);
    FmtResult r;
    if (s == nullptr) return r;
    GcRootHandle<GcString*> hold(s, GcRootScope::ThreadLocal);
    r.text = viewOf(*hold);
    r.back = aura_rt::string_to_float(*hold);
    return r;
}

} // namespace

// ------------------------------------------------------------
// ① 承重：关键值文本与往返（前 5 个来自 CT_R3 §9.6 复现矩阵）
// ------------------------------------------------------------
TEST(RtStringFormat, ShortestRoundTripKeyValues) {
    const FmtResult one = fmtAndBack(1.0);
    EXPECT_EQ(one.text, std::string("1"));
    EXPECT_TRUE(one.back == 1.0);

    // 旧实现 "0.3"：与字面量 0.3 的文本相同但值不同 ⇒ 往返必失败
    const FmtResult sum = fmtAndBack(0.1 + 0.2);
    EXPECT_EQ(sum.text, std::string("0.30000000000000004"));
    EXPECT_TRUE(sum.back == 0.1 + 0.2);

    const FmtResult third = fmtAndBack(1.0 / 3.0);
    EXPECT_EQ(third.text, std::string("0.3333333333333333"));
    EXPECT_TRUE(third.back == 1.0 / 3.0);

    const FmtResult big = fmtAndBack(123456789.5);
    EXPECT_EQ(big.text, std::string("123456789.5"));
    EXPECT_TRUE(big.back == 123456789.5);

    const FmtResult frac = fmtAndBack(1.23456789012345);
    EXPECT_EQ(frac.text, std::string("1.23456789012345"));
    EXPECT_TRUE(frac.back == 1.23456789012345);
}

// ------------------------------------------------------------
// ② 极端量级：旧实现 1e-7 变 "0"（往返失败）、1.7976931348623157e308 截成 6 位
// ------------------------------------------------------------
TEST(RtStringFormat, ExtremeMagnitudesRoundTrip) {
    const double vals[] = {
        0.1,
        1e-7,
        1e21,
        12345678901234567890.0,
        2.2250738585072014e-308,
        1.7976931348623157e308,
        -1.5,
    };
    for (double v : vals) {
        const FmtResult r = fmtAndBack(v);
        EXPECT_TRUE(r.back == v);
    }

    // 文本抽查（最短表示的具体写法）
    EXPECT_EQ(fmtAndBack(1e-7).text, std::string("1e-07"));
    EXPECT_EQ(fmtAndBack(1e21).text, std::string("1e+21"));
    EXPECT_EQ(fmtAndBack(1.7976931348623157e308).text,
              std::string("1.7976931348623157e+308"));
    EXPECT_EQ(fmtAndBack(0.1).text, std::string("0.1"));
}

// ------------------------------------------------------------
// ③ 不变式：两个不相等的 double 不再打印成同一文本（0.3 vs 0.1+0.2）
// ------------------------------------------------------------
TEST(RtStringFormat, DistinctDoublesDistinctText) {
    const FmtResult a = fmtAndBack(0.3);
    const FmtResult b = fmtAndBack(0.1 + 0.2);
    EXPECT_TRUE(0.3 != 0.1 + 0.2);          // 前提：两者数值确实不同
    EXPECT_TRUE(a.text != b.text);          // 旧实现两者都是 "0.3"
    EXPECT_TRUE(a.back == 0.3);
    EXPECT_TRUE(b.back == 0.1 + 0.2);
}

// ------------------------------------------------------------
// ④ FC4-7a（N-28）：NaN 归一为不带符号的 "nan"；±inf 保留符号区别
// ------------------------------------------------------------
TEST(RtStringFormat, NanNormalizedAndInfSignKept) {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const FmtResult posNan = fmtAndBack(nan);
    EXPECT_EQ(posNan.text, std::string("nan"));
    const FmtResult negNan = fmtAndBack(-nan);
    EXPECT_EQ(negNan.text, std::string("nan"));
    // 0.0/0.0 的 NaN 位模式（libstdc++ 曾输出 "-nan"）
    const FmtResult zeroDiv = fmtAndBack(0.0 / 0.0);
    EXPECT_EQ(zeroDiv.text, std::string("nan"));
    const FmtResult posInf = fmtAndBack(std::numeric_limits<double>::infinity());
    EXPECT_EQ(posInf.text, std::string("inf"));
    const FmtResult negInf = fmtAndBack(-std::numeric_limits<double>::infinity());
    EXPECT_EQ(negInf.text, std::string("-inf"));
}

// ------------------------------------------------------------
// ⑤ `s += float`（append(double)）与 str(float) 同源
// ------------------------------------------------------------
TEST(RtStringFormat, AppendDoubleMatchesFrom) {
    const double v = 0.1 + 0.2;
    GcString* base = GcString::make("x=");
    ASSERT_TRUE(base != nullptr);
    GcRootHandle<GcString*> hold(base, GcRootScope::ThreadLocal);
    GcString* appended = (*hold)->append(v);
    ASSERT_TRUE(appended != nullptr);
    GcRootHandle<GcString*> holdApp(appended, GcRootScope::ThreadLocal);
    EXPECT_EQ(viewOf(*holdApp), std::string("x=0.30000000000000004"));

    // 与 from(double) 逐字一致
    GcString* f = GcString::from(v);
    ASSERT_TRUE(f != nullptr);
    GcRootHandle<GcString*> holdF(f, GcRootScope::ThreadLocal);
    EXPECT_EQ(viewOf(*holdApp), std::string("x=") + viewOf(*holdF));
}
