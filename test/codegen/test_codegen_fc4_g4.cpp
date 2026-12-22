// ============================================================
// test/codegen/test_codegen_fc4_g4.cpp — FC4-3（G4 + N-31 + N-19）CodeGen/运行期测试
//
// 覆盖：
//   · N-31 g1 / 六种泛型比较（T=V* 走 ComparableAdapterRef<V*>::cmpImpl；T=int/string
//     走 compare_any 的算术/字典序分支）：< <= > >= == != 语义正确；
//   · N-31 g2：无 Comparable 约束在编译期被拒绝（Sema 错误含 Comparable，不生成可执行）；
//   · N-19：-2147483648 运行期输出正确；i2 编译期 `#(2147483647 + 1)` 报 integer overflow；
//   · 合法对照（ok.aura：direct_eq=true）。
// 全部子进程 + 超时（fc4_proc.h）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/fc4_proc.h"

#include <string>

using namespace aura_test;
using namespace aura_test::fc4;

namespace {

std::string g4Diag(const Fc4CompileRun& r) {
    std::ostringstream os;
    os << "genRc=" << r.genRc << " buildRc=" << r.buildRc << " runRc=" << r.runRc;
    if (r.genTimedOut) os << " genTIMEOUT";
    if (r.buildTimedOut) os << " buildTIMEOUT";
    if (r.runTimedOut) os << " runTIMEOUT";
    if (!r.genOk) os << " | genOut=" << r.genOut.substr(0, 400);
    else if (!r.buildOk) os << " | buildOut=" << r.buildOut.substr(0, 400);
    else os << " | runOut=" << r.runOut.substr(0, 400);
    return os.str();
}

void g4Expect(bool cond, const Fc4CompileRun& r, const std::string& what,
              const char* file, int line) {
    if (!cond) aura_test::fail(file, line, what + " | " + g4Diag(r));
}

#define G4_RUN_OK(r)                                                            \
    g4Expect((r).genOk && (r).buildOk && (r).runRc == 0 && !(r).runTimedOut, (r), \
             "expected genOk && buildOk && runRc == 0 (no timeout)", __FILE__, __LINE__)
#define G4_OUT(r, needle)                                                       \
    g4Expect((r).runOut.find(needle) != std::string::npos, (r),                 \
             std::string("expected run output contains '") + needle + "'",      \
             __FILE__, __LINE__)

} // namespace

// ============================================================
// N-31 g1 + 六种泛型比较（record T=V* / int / string 三种实例化）
// ============================================================
TEST(CodeGenFc4G4, GenericSixComparisonsAndIdentity) {
    const char* src =
        "type V = { v: int }\n"
        "fun (self V impl Comparable<V>) cmp(o: V) -> int { return self.v - o.v }\n"
        "fun eq<T>(a: T, b: T) -> bool where { T impl Comparable<T> } { return a == b }\n"
        "fun ne<T>(a: T, b: T) -> bool where { T impl Comparable<T> } { return a != b }\n"
        "fun lt<T>(a: T, b: T) -> bool where { T impl Comparable<T> } { return a < b }\n"
        "fun le<T>(a: T, b: T) -> bool where { T impl Comparable<T> } { return a <= b }\n"
        "fun gt<T>(a: T, b: T) -> bool where { T impl Comparable<T> } { return a > b }\n"
        "fun ge<T>(a: T, b: T) -> bool where { T impl Comparable<T> } { return a >= b }\n"
        "fun main(io: Io) {\n"
        "    let p = V { v = 1 }\n"
        "    let q = V { v = 3 }\n"
        "    let r = V { v = 1 }\n"
        "    io.println(\"g_eq=\" + str(eq(p, r)) + \" g_ne=\" + str(ne(p, q))\n"
        "        + \" g_lt=\" + str(lt(p, q)) + \" g_le=\" + str(le(p, r))\n"
        "        + \" g_gt=\" + str(gt(q, p)) + \" g_ge=\" + str(ge(r, p)))\n"
        "    io.println(\"i_eq=\" + str(eq(1, 1)) + \" i_ne=\" + str(ne(1, 2))\n"
        "        + \" i_lt=\" + str(lt(1, 2)) + \" i_le=\" + str(le(1, 1))\n"
        "        + \" i_gt=\" + str(gt(2, 1)) + \" i_ge=\" + str(ge(1, 1)))\n"
        "    io.println(\"s_eq=\" + str(eq(\"ab\", \"ab\")) + \" s_lt=\" + str(lt(\"ab\", \"cd\")))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_3_g1");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G4_RUN_OK(r);
    G4_OUT(r, "g_eq=true g_ne=true g_lt=true g_le=true g_gt=true g_ge=true");
    G4_OUT(r, "i_eq=true i_ne=true i_lt=true i_le=true i_gt=true i_ge=true");
    G4_OUT(r, "s_eq=true s_lt=true");
}

// ============================================================
// N-31 g2：无 Comparable 约束 → Sema 错误（不进入 g++）
// ============================================================
TEST(CodeGenFc4G4, GenericEqWithoutComparableRejected) {
    const char* src =
        "type V = { v: int }\n"
        "fun (self V impl Comparable<V>) cmp(o: V) -> int { return self.v - o.v }\n"
        "fun eq<T>(a: T, b: T) -> bool { return a == b }\n"
        "fun main(io: Io) {\n"
        "    let p = V { v = 1 }\n"
        "    let q = V { v = 1 }\n"
        "    io.println(\"nowhere_eq=\" + str(eq(p, q)))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_3_g2");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    EXPECT_FALSE(r.genOk);
    EXPECT_TRUE(r.genOut.find("Comparable") != std::string::npos);
}

// ============================================================
// 合法对照（ok.aura）：direct_eq=true
// ============================================================
TEST(CodeGenFc4G4, DirectComparableRecordEqStillWorks) {
    const char* src =
        "type V = { v: int }\n"
        "fun (self V impl Comparable<V>) cmp(o: V) -> int { return self.v - o.v }\n"
        "fun main(io: Io) {\n"
        "    let p = V { v = 1 }\n"
        "    let q = V { v = 1 }\n"
        "    io.println(\"direct_eq=\" + str(p == q))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_3_ok");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G4_RUN_OK(r);
    G4_OUT(r, "direct_eq=true");
}

// ============================================================
// Part B 事实核对：tuple 元素 channel e2e
//   语言事实：tuple 字面量 `(1, "a")` 不支持（Sema 报 clean error）；tuple 只能由
//   多值返回产生。以下用 `fun mk(...) -> (int, string) { return a, b }` 生成 Tuple2*
//   作为 channel<(int, string)> 元素收发。Tuple2* 是 GcObject 派生堆指针 ⇒ 元素走既有
//   GC 指针分支（ChannelBuf desc isPtrArray 快路径），C++ 侧静态断言见
//   test/rt/test_fc4_gc_value_root.cpp。
// ============================================================
TEST(CodeGenFc4G4, TupleChannelElementE2E) {
    const char* src =
        "fun mk(a: int, b: string) -> (int, string) { return a, b }\n"
        "fun main(io: Io) {\n"
        "    let ch: channel<(int, string)> = channel(2)\n"
        "    sync {\n"
        "        spawn (ch: channel<(int, string)>) {\n"
        "            let t1 = mk(1, \"alpha\")\n"
        "            let t2 = mk(2, \"beta\")\n"
        "            ch.send(t1)\n"
        "            ch.send(t2)\n"
        "            ch.close()\n"
        "        }\n"
        "        spawn (ch: channel<(int, string)>, io: Io) {\n"
        "            let n = 0\n"
        "            for t in ch { n = n + 1 }\n"
        "            io.println(\"tuple_n=\" + str(n))\n"
        "        }\n"
        "    }\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_3_tuple");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G4_RUN_OK(r);
    G4_OUT(r, "tuple_n=2");
}

// ============================================================
// N-19：-2147483648 运行输出正确；编译期 i2 溢出诊断
// ============================================================
TEST(CodeGenFc4G4, IntLiteralBoundaryAndCompileTimeOverflow) {
    // -2147483648（INT32_MIN）正控运行
    {
        const char* src =
            "fun main(io: Io) {\n"
            "    let a = -2147483648\n"
            "    let b = 2147483647\n"
            "    let c = -2147483647 - 1\n"
            "    io.println(\"a=\" + str(a) + \" b=\" + str(b) + \" c=\" + str(c))\n"
            "}\n";
        auto dir = fc4MakeTempDir("fc4_3_n19_ok");
        Fc4TempDirGuard guard(dir);
        auto r = fc4CompileAndRun("main.aura", src, {}, dir);
        G4_RUN_OK(r);
        G4_OUT(r, "a=-2147483648 b=2147483647 c=-2147483648");
    }
    // i2：`#(2147483647 + 1)` → 编译期 integer overflow
    {
        const char* src =
            "fun main(io: Io) {\n"
            "    let x = #(2147483647 + 1)\n"
            "    io.println(str(x))\n"
            "}\n";
        auto dir = fc4MakeTempDir("fc4_3_i2");
        Fc4TempDirGuard guard(dir);
        auto r = fc4CompileAndRun("main.aura", src, {}, dir);
        EXPECT_FALSE(r.genOk);
        EXPECT_TRUE(r.genOut.find("integer overflow") != std::string::npos);
    }
}
