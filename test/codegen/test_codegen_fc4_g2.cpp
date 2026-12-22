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
// 全部子进程 + 超时（helper 见 test/framework/fc4_proc.h）：崩溃/挂死不会带走测试进程。
// ============================================================
#include "framework/test_framework.h"
#include "framework/fc4_proc.h"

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

} // namespace

// ============================================================
// N-20（G2）：显式类型 record 字面量作泛型函数实参 → 保留自身类型（非未绑定 T）
// ============================================================
TEST(CodeGenFc4G2, GenericArgRecordLiteralKeepsSelfType) {
    const char* src =
        "type A = { n: string }\n"
        "fun id<T>(x: T) -> T { return x }\n"
        "fun main(io: Io) {\n"
        "    let a = id(A { n = \"q\" })\n"
        "    io.println(\"n=\" + a.n)\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_2_n20");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G2_EXPECT_RUN_OK(r);
    G2_EXPECT_OUT(r, "n=q");
}

// ============================================================
// N-22：闭包字面量返回闭包后，let f = add(5) → 带类型 CallableObj FrameSlot，f(1) 走 invoke
// ============================================================
TEST(CodeGenFc4G2, ClosureReturningClosureLet) {
    const char* src =
        "fun main(io: Io) {\n"
        "    let add = fun (x: int) -> fun(int) -> int {\n"
        "        return fun (y: int) -> int { return x + y }\n"
        "    }\n"
        "    let f = add(5)\n"
        "    io.println(\"r=\" + str(f(1)))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_2_k1");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G2_EXPECT_RUN_OK(r);
    G2_EXPECT_OUT(r, "r=6");
}

// ============================================================
// N-22（const）：const f = add(5) 与 let 共用判定（同时验证调用点守卫 IIFE 不被当旧 lambda）
// ============================================================
TEST(CodeGenFc4G2, ClosureReturningClosureConst) {
    const char* src =
        "fun main(io: Io) {\n"
        "    let add = fun (x: int) -> fun(int) -> int {\n"
        "        return fun (y: int) -> int { return x + y }\n"
        "    }\n"
        "    const f = add(5)\n"
        "    io.println(\"r=\" + str(f(1)))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_2_k1c");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G2_EXPECT_RUN_OK(r);
    G2_EXPECT_OUT(r, "r=6");
}

// ============================================================
// N-22 对照：命名函数工厂返回闭包（既有语义保持，r=6）
// ============================================================
TEST(CodeGenFc4G2, NamedClosureFactoryControl) {
    const char* src =
        "fun make(inc: int) -> fun(int) -> int {\n"
        "    return fun (y: int) -> int { return inc + y }\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    let f = make(5)\n"
        "    io.println(\"r=\" + str(f(1)))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_2_named");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G2_EXPECT_RUN_OK(r);
    G2_EXPECT_OUT(r, "r=6");
}

// ============================================================
// N-10（G2）：A | B 返回非首成员具名 B 字面量（按自身身份匹配变体，g3 形态）
// ============================================================
TEST(CodeGenFc4G2, RecordUnionReturnMatchesSelfVariant) {
    const char* src =
        "type A = { a: int }\n"
        "type B = { b: string }\n"
        "fun pick(flag: bool) -> A | B {\n"
        "    if flag { return A { a = 5 } }\n"
        "    return B { b = \"hi\" }\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    match pick(true) {\n"
        "        A x => { io.println(\"A \" + str(x.a)) }\n"
        "        B y => { io.println(\"B \" + y.b) }\n"
        "    }\n"
        "    match pick(false) {\n"
        "        A x => { io.println(\"A \" + str(x.a)) }\n"
        "        B y => { io.println(\"B \" + y.b) }\n"
        "    }\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_2_g3");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G2_EXPECT_RUN_OK(r);
    G2_EXPECT_OUT(r, "A 5");
    G2_EXPECT_OUT(r, "B hi");
}

// ============================================================
// N-23（G2）：let 联合标注绑定非首成员具名 B 字面量（并 match 验证变体确为 B）
// ============================================================
TEST(CodeGenFc4G2, UnionLetNamedLiteralMatchesSelfVariant) {
    const char* src =
        "type A = { v: int }\n"
        "type B = { s: string }\n"
        "fun main(io: Io) {\n"
        "    let y: A | B = B { s = \"q\" }\n"
        "    match y {\n"
        "        A a => { io.println(\"a=\" + str(a.v)) }\n"
        "        B b => { io.println(\"b=\" + b.s) }\n"
        "    }\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_2_l1m");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G2_EXPECT_RUN_OK(r);
    G2_EXPECT_OUT(r, "b=q");
}

// ============================================================
// 不变量回归：匿名 record 仍按期望类型推断（标注 A / 联合首成员 A）
// ============================================================
TEST(CodeGenFc4G2, AnonymousRecordStillUsesExpectedType) {
    const char* src =
        "type A = { a: int }\n"
        "type B = { b: string }\n"
        "fun main(io: Io) {\n"
        "    let p: A = { a = 1 }\n"
        "    let u: A | B = { a = 2 }\n"
        "    io.println(\"p=\" + str(p.a))\n"
        "    match u {\n"
        "        A x => { io.println(\"u=\" + str(x.a)) }\n"
        "        B y => { io.println(\"u=\" + y.b) }\n"
        "    }\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_2_anon");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G2_EXPECT_RUN_OK(r);
    G2_EXPECT_OUT(r, "p=1");
    G2_EXPECT_OUT(r, "u=2");
}
