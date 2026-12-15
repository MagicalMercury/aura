// ============================================================
// test/rt/test_string_parse.cpp — 批 F（F7 / CT_R3 §9.13）：int()/float() 两侧空白裁剪
//
// 缺陷：`runtime/builtin/string.cpp` 的 `string_to_int` / `string_to_float` 只靠
//   strtoll/strtod 吃**前导**空白，尾随空白 ⇒ ValueError（不对称）：
//   `int(" 42")`=42，`int("42 ")` / `float(" 3.5 ")` 抛错。
//
// 修法（裁定 a，对齐 Python 3）：进入解析前两侧 `std::isspace` 裁剪；错误文案仍显示
//   原始输入（含空白）。
//
// 用例：
//   1) int：前导 / 尾随 / 两侧 / 制表符换行 / 正负号；
//   2) int：显式 base（`int(" ff ", 16)`）与 base=0 前缀检测；
//   3) float：前导 / 尾随 / 两侧 / 正负号 / inf / infinity / nan；
//   4) 空白-only 与内部非法字符仍抛 ValueError，且错误文案保留原始输入（含空白）。
//
// ⚠️ 框架非 gtest：EXPECT_EQ 只对可 << 的类型安全；`--filter=RtStringParse`。
// ============================================================
#include "builtin/string.h"   // GcString / string_to_int / string_to_float
#include "builtin/error.h"    // make_value_error / Error
#include "gc/gc.h"            // GcHeap / GcRootScope
#include "gc/handles.h"       // GcRootHandle<T>
#include "framework/test_framework.h"

#include <cmath>
#include <limits>
#include <string>

using aura_rt::Error;
using aura_rt::GcRootHandle;
using aura_rt::GcRootScope;
using aura_rt::GcString;

namespace {

int32_t parseInt(const char* text, int32_t base = 10) {
    GcString* s = GcString::make(text);
    GcRootHandle<GcString*> hold(s, GcRootScope::ThreadLocal);
    return aura_rt::string_to_int(*hold, base);
}

double parseFloat(const char* text) {
    GcString* s = GcString::make(text);
    GcRootHandle<GcString*> hold(s, GcRootScope::ThreadLocal);
    return aura_rt::string_to_float(*hold);
}

// 解析失败：捕获 ValueError 并取 message（原样显示输入）
struct ParseError {
    bool threw = false;
    std::string kind;
    std::string message;
};

ParseError parseIntErr(const char* text, int32_t base = 10) {
    GcString* s = GcString::make(text);
    GcRootHandle<GcString*> hold(s, GcRootScope::ThreadLocal);
    ParseError r;
    try {
        (void)aura_rt::string_to_int(*hold, base);
    } catch (const Error& e) {
        r.threw = true;
        r.kind = e.kind ? std::string(e.kind->view()) : std::string();
        r.message = e.message ? std::string(e.message->view()) : std::string();
    } catch (...) {
        r.threw = true;
        r.kind = "<non-Error>";
    }
    return r;
}

ParseError parseFloatErr(const char* text) {
    GcString* s = GcString::make(text);
    GcRootHandle<GcString*> hold(s, GcRootScope::ThreadLocal);
    ParseError r;
    try {
        (void)aura_rt::string_to_float(*hold);
    } catch (const Error& e) {
        r.threw = true;
        r.kind = e.kind ? std::string(e.kind->view()) : std::string();
        r.message = e.message ? std::string(e.message->view()) : std::string();
    } catch (...) {
        r.threw = true;
        r.kind = "<non-Error>";
    }
    return r;
}

} // namespace

// ------------------------------------------------------------
// ① int：两侧空白（含 \t \n \r）
// ------------------------------------------------------------
TEST(RtStringParse, IntTrimsBothSides) {
    EXPECT_EQ(parseInt("42"), 42);
    EXPECT_EQ(parseInt(" 42"), 42);
    EXPECT_EQ(parseInt("42 "), 42);
    EXPECT_EQ(parseInt(" 42 "), 42);
    EXPECT_EQ(parseInt("\t42\n"), 42);
    EXPECT_EQ(parseInt("\r\n 42 \t"), 42);

    // 带符号：空白只允许在符号外侧
    EXPECT_EQ(parseInt(" +42 "), 42);
    EXPECT_EQ(parseInt(" -17\t"), -17);
    EXPECT_EQ(parseInt("\t+0\n"), 0);
}

// ------------------------------------------------------------
// ② int：显式 base / base=0 前缀（trim 后仍走既有前缀检测）
// ------------------------------------------------------------
TEST(RtStringParse, IntTrimWithBaseAndPrefix) {
    EXPECT_EQ(parseInt("ff", 16), 255);
    EXPECT_EQ(parseInt(" ff ", 16), 255);
    EXPECT_EQ(parseInt("\tFF\n", 16), 255);
    EXPECT_EQ(parseInt(" 1010 ", 2), 10);
    EXPECT_EQ(parseInt(" 0x10 ", 0), 16);
    EXPECT_EQ(parseInt("\t0b101\n", 0), 5);
    // 显式 base 与前缀一致（既有行为）
    EXPECT_EQ(parseInt(" 0x1f ", 16), 31);
}

// ------------------------------------------------------------
// ③ float：两侧空白 + 特殊 token（inf/infinity/nan）
// ------------------------------------------------------------
TEST(RtStringParse, FloatTrimsBothSides) {
    EXPECT_TRUE(parseFloat("3.5") == 3.5);
    EXPECT_TRUE(parseFloat(" 3.5") == 3.5);
    EXPECT_TRUE(parseFloat("3.5 ") == 3.5);
    EXPECT_TRUE(parseFloat(" 3.5 ") == 3.5);
    EXPECT_TRUE(parseFloat("\t-2.5\n") == -2.5);
    EXPECT_TRUE(parseFloat(" +1.25 ") == 1.25);
    EXPECT_TRUE(parseFloat("\t0\n") == 0.0);

    EXPECT_TRUE(std::isinf(parseFloat(" inf ")) && parseFloat(" inf ") > 0);
    EXPECT_TRUE(std::isinf(parseFloat("\t-INFINITY\n")) && parseFloat("\t-INFINITY\n") < 0);
    EXPECT_TRUE(std::isnan(parseFloat(" nan ")));
}

// ------------------------------------------------------------
// ④ 失败面：空白-only / 内部非法字符仍抛 ValueError，且文案保留原始输入（含空白）
// ------------------------------------------------------------
TEST(RtStringParse, ErrorsStillThrowAndKeepRawInput) {
    const ParseError intBlank = parseIntErr("   ");
    EXPECT_TRUE(intBlank.threw);
    EXPECT_EQ(intBlank.kind, std::string("ValueError"));
    EXPECT_CONTAINS(intBlank.message, "invalid literal for int() with base 10: '   '");

    const ParseError intBad = parseIntErr(" 42 x ");
    EXPECT_TRUE(intBad.threw);
    EXPECT_EQ(intBad.kind, std::string("ValueError"));
    EXPECT_CONTAINS(intBad.message, "invalid literal for int() with base 10: ' 42 x '");

    const ParseError floatBlank = parseFloatErr("\t ");
    EXPECT_TRUE(floatBlank.threw);
    EXPECT_EQ(floatBlank.kind, std::string("ValueError"));
    EXPECT_CONTAINS(floatBlank.message, "could not convert string to float: '\t '");

    const ParseError floatBad = parseFloatErr(" 3.5 x ");
    EXPECT_TRUE(floatBad.threw);
    EXPECT_EQ(floatBad.kind, std::string("ValueError"));
    EXPECT_CONTAINS(floatBad.message, "could not convert string to float: ' 3.5 x '");
}
