// ============================================================
// test/codegen/test_codegen_fc4_g2.cpp — FC4-2（G2 期望类型）+ N-22 正向端到端回归
//
// 来源：scripts/fc4_repro/{10_record_union_literal,20_generic_arg_record_literal,
//   22_closure_ret_closure,23_union_let_literal}/。
// 修复链（FC4-2，2026-12-22）：
//   · G2（N-10/N-20/N-23）：src/Sema/CanonicalPropagation.cpp —— 具名 RecordExpr 的
//     inferredType 由自身类型决定，期望类型（未绑定泛型 T / Union 变体 / Optional 元素 /
//     RecordSemType）不覆盖它；Union 按自身 record 身份匹配变体；匿名 record 保持原逻辑。
//   · N-22：src/CodeGen/StmtLet.cpp —— let/const 初始化器为「函数类型值调用且返回函数
//     类型」时按 CallableObj<...>* 带类型 FrameSlot 存储，后续 f(1) 走 invoke 接线。
//
// 性能：7 个正向单文件用例合并为同一份 Aura 源（kG2SharedSrc）只编译/运行一次，
// 各 TEST 仍独立断言自己的唯一输出标记（共享结果缓存 g2Shared()）。
// 全部子进程 + 超时（helper 见 test/framework/fc4_proc.h）：崩溃/挂死不会带走测试进程。
// ============================================================
#include "framework/test_framework.h"
#include "framework/fc4_proc.h"

#include <filesystem>
#include <sstream>
#include <string>

using namespace aura_test;
using namespace aura_test::fc4;

namespace {

std::string g2Diag(const Fc4CompileRun& r) {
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

void g2Expect(bool cond, const Fc4CompileRun& r, const std::string& what,
              const char* file, int line) {
    if (!cond) aura_test::fail(file, line, what + " | " + g2Diag(r));
}

#define G2_EXPECT_RUN_OK(r)                                                       \
    g2Expect((r).genOk && (r).buildOk && (r).runRc == 0 && !(r).runTimedOut, (r), \
             "expected genOk && buildOk && runRc == 0 (no timeout)", __FILE__, __LINE__)
#define G2_EXPECT_OUT(r, needle)                                                  \
    g2Expect((r).runOut.find(needle) != std::string::npos, (r),                   \
             std::string("expected run output contains '") + needle + "'",        \
             __FILE__, __LINE__)

const char* kG2SharedSrc =
    "type A1 = { n: string }\n"
    "fun idG2<T>(x: T) -> T { return x }\n"
    "fun makeG2(inc: int) -> fun(int) -> int {\n"
    "    return fun (y: int) -> int { return inc + y }\n"
    "}\n"
    "type A5 = { a: int }\n"
    "type B5 = { b: string }\n"
    "fun pickG2(flag: bool) -> A5 | B5 {\n"
    "    if flag { return A5 { a = 5 } }\n"
    "    return B5 { b = \"hi\" }\n"
    "}\n"
    "type A6 = { v: int }\n"
    "type B6 = { s: string }\n"
    "type A7 = { a: int }\n"
    "type B7 = { b: string }\n"
    "fun g2N20(io: Io) {\n"
    "    let a = idG2(A1 { n = \"q\" })\n"
    "    io.println(\"G2_N20=n=\" + a.n)\n"
    "}\n"
    "fun g2K1(io: Io) {\n"
    "    let add = fun (x: int) -> fun(int) -> int {\n"
    "        return fun (y: int) -> int { return x + y }\n"
    "    }\n"
    "    let f = add(5)\n"
    "    io.println(\"G2_K1=r=\" + str(f(1)))\n"
    "}\n"
    "fun g2K1c(io: Io) {\n"
    "    let add = fun (x: int) -> fun(int) -> int {\n"
    "        return fun (y: int) -> int { return x + y }\n"
    "    }\n"
    "    const f = add(5)\n"
    "    io.println(\"G2_K1C=r=\" + str(f(1)))\n"
    "}\n"
    "fun g2Named(io: Io) {\n"
    "    let f = makeG2(5)\n"
    "    io.println(\"G2_NAMED=r=\" + str(f(1)))\n"
    "}\n"
    "fun g2Ret(io: Io) {\n"
    "    match pickG2(true) {\n"
    "        A5 x => { io.println(\"G2_RET_A=\" + str(x.a)) }\n"
    "        B5 y => { io.println(\"G2_RET_B=\" + y.b) }\n"
    "    }\n"
    "    match pickG2(false) {\n"
    "        A5 x => { io.println(\"G2_RET_A2=\" + str(x.a)) }\n"
    "        B5 y => { io.println(\"G2_RET_B2=\" + y.b) }\n"
    "    }\n"
    "}\n"
    "fun g2Let(io: Io) {\n"
    "    let y: A6 | B6 = B6 { s = \"q\" }\n"
    "    match y {\n"
    "        A6 a => { io.println(\"G2_LET_A=\" + str(a.v)) }\n"
    "        B6 b => { io.println(\"G2_LET_B=\" + b.s) }\n"
    "    }\n"
    "}\n"
    "fun g2Anon(io: Io) {\n"
    "    let p: A7 = { a = 1 }\n"
    "    let u: A7 | B7 = { a = 2 }\n"
    "    io.println(\"G2_ANON_P=\" + str(p.a))\n"
    "    match u {\n"
    "        A7 x => { io.println(\"G2_ANON_U=\" + str(x.a)) }\n"
    "        B7 y => { io.println(\"G2_ANON_UB=\" + y.b) }\n"
    "    }\n"
    "}\n"
    "fun main(io: Io) {\n"
    "    g2N20(io)\n"
    "    g2K1(io)\n"
    "    g2K1c(io)\n"
    "    g2Named(io)\n"
    "    g2Ret(io)\n"
    "    g2Let(io)\n"
    "    g2Anon(io)\n"
    "}\n";

// 只编译/运行一次共享源；各 TEST 断言自己的标记，测试本身仍分离。
const Fc4CompileRun& g2Shared() {
    static const Fc4CompileRun shared = [] {
        auto dir = fc4MakeTempDir("g2_shared");
        Fc4CompileRun r = fc4CompileAndRun("main.aura", kG2SharedSrc, {}, dir);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        return r;
    }();
    return shared;
}

} // namespace

// ============================================================
// N-20（G2）：显式类型 record 字面量作泛型函数实参 → 保留自身类型（非未绑定 T）
// ============================================================
TEST(CodeGenFc4G2, GenericArgRecordLiteralKeepsSelfType) {
    const auto& r = g2Shared();
    G2_EXPECT_RUN_OK(r);
    G2_EXPECT_OUT(r, "G2_N20=n=q");
}

// ============================================================
// N-22：闭包字面量返回闭包后，let f = add(5) → 带类型 CallableObj FrameSlot，f(1) 走 invoke
// ============================================================
TEST(CodeGenFc4G2, ClosureReturningClosureLet) {
    const auto& r = g2Shared();
    G2_EXPECT_RUN_OK(r);
    G2_EXPECT_OUT(r, "G2_K1=r=6");
}

// ============================================================
// N-22（const）：const f = add(5) 与 let 共用判定（同时验证调用点守卫 IIFE 不被当旧 lambda）
// ============================================================
TEST(CodeGenFc4G2, ClosureReturningClosureConst) {
    const auto& r = g2Shared();
    G2_EXPECT_RUN_OK(r);
    G2_EXPECT_OUT(r, "G2_K1C=r=6");
}

// ============================================================
// N-22 对照：命名函数工厂返回闭包（既有语义保持，r=6）
// ============================================================
TEST(CodeGenFc4G2, NamedClosureFactoryControl) {
    const auto& r = g2Shared();
    G2_EXPECT_RUN_OK(r);
    G2_EXPECT_OUT(r, "G2_NAMED=r=6");
}

// ============================================================
// N-10（G2）：A | B 返回非首成员具名 B 字面量（按自身身份匹配变体，g3 形态）
// ============================================================
TEST(CodeGenFc4G2, RecordUnionReturnMatchesSelfVariant) {
    const auto& r = g2Shared();
    G2_EXPECT_RUN_OK(r);
    G2_EXPECT_OUT(r, "G2_RET_A=5");
    G2_EXPECT_OUT(r, "G2_RET_B2=hi");
    EXPECT_TRUE(r.runOut.find("G2_RET_A2=") == std::string::npos);
    EXPECT_TRUE(r.runOut.find("G2_RET_B=") == std::string::npos);
}

// ============================================================
// N-23（G2）：let 联合标注绑定非首成员具名 B 字面量（并 match 验证变体确为 B）
// ============================================================
TEST(CodeGenFc4G2, UnionLetNamedLiteralMatchesSelfVariant) {
    const auto& r = g2Shared();
    G2_EXPECT_RUN_OK(r);
    G2_EXPECT_OUT(r, "G2_LET_B=q");
    EXPECT_TRUE(r.runOut.find("G2_LET_A=") == std::string::npos);
}

// ============================================================
// 不变量回归：匿名 record 仍按期望类型推断（标注 A / 联合首成员 A）
// ============================================================
TEST(CodeGenFc4G2, AnonymousRecordStillUsesExpectedType) {
    const auto& r = g2Shared();
    G2_EXPECT_RUN_OK(r);
    G2_EXPECT_OUT(r, "G2_ANON_P=1");
    G2_EXPECT_OUT(r, "G2_ANON_U=2");
    EXPECT_TRUE(r.runOut.find("G2_ANON_UB=") == std::string::npos);
}
