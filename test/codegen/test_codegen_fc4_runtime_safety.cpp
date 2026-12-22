// ============================================================
// test/codegen/test_codegen_fc4_runtime_safety.cpp — FC4-1b 永久单测
//
// 覆盖：N-02（for-in range：负步长倒序 / start>end 空区间 / step==0 抛 RuntimeError）、
//       N-03（string slice 越界抛可捕获 IndexError + 合法 slice 不回归）、
//       N-25 / legacy 90（整数 `/` `%` 除零 / INT_MIN÷-1 可捕获 RuntimeError，
//       int_mod 的 INT_MIN % -1 = 0，普通除法/取模/float 除法不回归）。
//
// 性能：4 个正向单文件用例合并为同一份 Aura 源（kRsSharedSrc）只编译/运行一次，
// 各 TEST 仍独立断言自己的唯一输出标记（共享缓存 rsShared()）。
// 编译/运行一律走 test/framework/fc4_proc.h 的子进程 + 超时 helper；禁止进程内跑
// 可能崩溃/挂死的被测代码。
// ============================================================
#include "framework/test_framework.h"
#include "framework/fc4_proc.h"

#include <filesystem>
#include <string>

using namespace aura_test;
using namespace aura_test::fc4;

namespace {

std::string rsDiag(const Fc4CompileRun& r) {
    std::ostringstream os;
    os << "genRc=" << r.genRc << " buildRc=" << r.buildRc << " runRc=" << r.runRc;
    if (r.genTimedOut) os << " genTIMEOUT";
    if (r.buildTimedOut) os << " buildTIMEOUT";
    if (r.runTimedOut) os << " runTIMEOUT";
    if (!r.genOk) os << " | genOut=" << r.genOut.substr(0, 400);
    else if (!r.buildOk) os << " | buildOut=" << r.buildOut.substr(0, 400);
    else os << " | runOut=" << r.runOut.substr(0, 600);
    return os.str();
}

void rsExpect(bool cond, const Fc4CompileRun& r, const std::string& what,
              const char* file, int line) {
    if (!cond) aura_test::fail(file, line, what + " | " + rsDiag(r));
}

#define RS_EXPECT_RUN_OK(r)                                                        \
    rsExpect((r).genOk && (r).buildOk && (r).runRc == 0 && !(r).runTimedOut, (r),  \
             "expected genOk && buildOk && runRc == 0 (no timeout)", __FILE__, __LINE__)
#define RS_EXPECT_OUT(r, needle)                                                   \
    rsExpect((r).runOut.find(needle) != std::string::npos, (r),                    \
             std::string("expected run output contains '") + needle + "'",         \
             __FILE__, __LINE__)
#define RS_EXPECT_NO_OUT(r, needle)                                                \
    rsExpect((r).runOut.find(needle) == std::string::npos, (r),                    \
             std::string("expected run output NOT contains '") + needle + "'",     \
             __FILE__, __LINE__)

const char* kRsSharedSrc =
    "fun rs1(io: Io) {\n"
    "    let n = 0\n"
    "    for x in range(5, 2) { n = n + 1 }\n"
    "    io.println(\"RS1_n=\" + str(n))\n"
    "    let acc = \"\"\n"
    "    for i in range(10, 0, -2) { acc = acc + str(i) + \" \" }\n"
    "    io.println(\"RS1_desc=[\" + acc + \"]\")\n"
    "    let acc2 = \"\"\n"
    "    for i in range(0, 6, 2) { acc2 = acc2 + str(i) + \" \" }\n"
    "    io.println(\"RS1_asc=[\" + acc2 + \"]\")\n"
    "    let acc3 = \"\"\n"
    "    for i in range(3) { acc3 = acc3 + str(i) }\n"
    "    io.println(\"RS1_one=\" + acc3)\n"
    "    let acc4 = \"\"\n"
    "    for i in range(2, 6) { acc4 = acc4 + str(i) }\n"
    "    io.println(\"RS1_two=\" + acc4)\n"
    "}\n"
    "fun rs2(io: Io) {\n"
    "    try { for x in range(0, 10, 0) { io.println(str(x)) } }\n"
    "    catch (e) { io.println(\"RS2_for=\" + str(e.kind) + \":\" + e.message) }\n"
    "    try { let r = range(0, 10, 0); io.println(\"RS2_made\") }\n"
    "    catch (e) { io.println(\"RS2_let=\" + str(e.kind) + \":\" + e.message) }\n"
    "    io.println(\"RS2_alive\")\n"
    "}\n"
    "fun rs3(io: Io) {\n"
    "    let s = \"abcdef\"\n"
    "    try { io.println(s.slice(3, 100)) }\n"
    "    catch (e) { io.println(\"RS3_caught=\" + str(e.kind)) }\n"
    "    io.println(\"RS3_alive\")\n"
    "    try { io.println(s.slice(-2, 2)) }\n"
    "    catch (e) { io.println(\"RS3_neg=\" + str(e.kind)) }\n"
    "    io.println(\"RS3_ok=\" + s.slice(1, 3))\n"
    "    let xs = [1, 2, 3]\n"
    "    try { let ys = xs.slice(1, 100); io.println(\"RS3_nope\") }\n"
    "    catch (e) { io.println(\"RS3_list=\" + str(e.kind)) }\n"
    "}\n"
    "fun rs4(io: Io) {\n"
    "    try { let a = 7; let b = 0; io.println(str(a / b)) }\n"
    "    catch (e) { io.println(\"RS4_div0=\" + str(e.kind) + \":\" + e.message) }\n"
    "    try { let a = 7; let b = 0; io.println(str(a % b)) }\n"
    "    catch (e) { io.println(\"RS4_mod0=\" + str(e.kind) + \":\" + e.message) }\n"
    "    let m: int = -2147483647 - 1\n"
    "    let nb: int = -1\n"
    "    try { io.println(str(m / nb)) }\n"
    "    catch (e) { io.println(\"RS4_intmin=\" + str(e.kind) + \":\" + e.message) }\n"
    "    io.println(\"RS4_modmin=\" + str(m % nb))\n"
    "    io.println(\"RS4_ok=\" + str(7 / 2) + \",\" + str(-7 / 2) + \",\" + str(7 % 3) + \",\" + str(-7 % 3))\n"
    "    io.println(\"RS4_f=\" + str(7.0 / 2.0))\n"
    "}\n"
    "fun main(io: Io) {\n"
    "    rs1(io)\n"
    "    rs2(io)\n"
    "    rs3(io)\n"
    "    rs4(io)\n"
    "}\n";

const Fc4CompileRun& rsShared() {
    static const Fc4CompileRun shared = [] {
        auto dir = fc4MakeTempDir("rs_shared");
        Fc4CompileRun r = fc4CompileAndRun("main.aura", kRsSharedSrc, {}, dir);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        return r;
    }();
    return shared;
}

} // namespace

// ============================================================
// N-02：for-in range 三形态（1/2/3 参）
//   range(5,2) 空 → n=0；range(10,0,-2) 倒序 → 10 8 6 4 2；正向 3 参/1 参/2 参不回归。
// ============================================================
TEST(CodeGenFc4RuntimeSafety, RangeReverseNegStepAndEmpty) {
    const auto& r = rsShared();
    RS_EXPECT_RUN_OK(r);
    RS_EXPECT_OUT(r, "RS1_n=0");
    RS_EXPECT_OUT(r, "RS1_desc=[10 8 6 4 2 ]");
    RS_EXPECT_OUT(r, "RS1_asc=[0 2 4 ]");
    RS_EXPECT_OUT(r, "RS1_one=012");
    RS_EXPECT_OUT(r, "RS1_two=2345");
}

// ============================================================
// N-02：step==0 抛可捕获 RuntimeError（for-in 形态 + `let r = range(0,10,0)` 表达式形态）
//   消息含 `range step`（`range step cannot be 0`）。
// ============================================================
TEST(CodeGenFc4RuntimeSafety, RangeStepZeroThrowsRuntimeError) {
    const auto& r = rsShared();
    RS_EXPECT_RUN_OK(r);
    RS_EXPECT_OUT(r, "RS2_for=RuntimeError:range step cannot be 0");
    RS_EXPECT_OUT(r, "RS2_let=RuntimeError:range step cannot be 0");
    RS_EXPECT_OUT(r, "RS2_alive");
}

// ============================================================
// N-03：string slice 越界抛可捕获 IndexError（不原生 abort）；合法 slice（零拷贝）与
//   list slice 的 IndexError 行为不回归。
// ============================================================
TEST(CodeGenFc4RuntimeSafety, StringSliceOutOfRangeCaught) {
    const auto& r = rsShared();
    RS_EXPECT_RUN_OK(r);
    RS_EXPECT_OUT(r, "RS3_caught=IndexError");
    RS_EXPECT_OUT(r, "RS3_alive");
    RS_EXPECT_OUT(r, "RS3_neg=IndexError");
    RS_EXPECT_OUT(r, "RS3_ok=bcd");
    RS_EXPECT_OUT(r, "RS3_list=IndexError");
    RS_EXPECT_NO_OUT(r, "RS3_nope");
}

// ============================================================
// N-25 / legacy 90：整数 `/` `%` 除零 / INT_MIN÷-1 抛可捕获 RuntimeError；
//   INT_MIN % -1 = 0；普通整数除法/取模（C++ 截断）与 float 除法不回归。
// ============================================================
TEST(CodeGenFc4RuntimeSafety, IntDivModSafeRuntimeErrors) {
    const auto& r = rsShared();
    RS_EXPECT_RUN_OK(r);
    RS_EXPECT_OUT(r, "RS4_div0=RuntimeError:integer division by zero");
    RS_EXPECT_OUT(r, "RS4_mod0=RuntimeError:integer modulo by zero");
    RS_EXPECT_OUT(r, "RS4_intmin=RuntimeError:integer overflow in division");
    RS_EXPECT_OUT(r, "RS4_modmin=0");
    RS_EXPECT_OUT(r, "RS4_ok=3,-3,1,-1");
    RS_EXPECT_OUT(r, "RS4_f=3.5");
}
