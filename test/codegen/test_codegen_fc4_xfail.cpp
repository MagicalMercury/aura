// ============================================================
// test/codegen/test_codegen_fc4_xfail.cpp — FC4-0 回归网：CodeGen / 运行期缺陷代表探针（xfail）
//
// 来源：scripts/fc4_repro/（源码内嵌、自包含；计划 plan/fc4_fix_plan.md §3.1）。
//   每例：写盘 → build/aurac.exe -S（子进程 30s）→ g++ 链接 build/runtime/libaura_rt.a
//   （子进程 120s）→ 运行 exe（子进程 20s）。全部子进程 + 超时，被测程序崩溃/挂死
//   不会带走 aura_tests 进程（helper 见 test/framework/fc4_proc.h）。
//   断言按「修复后行为」写：当前缺陷下断言预期失败 → 计 xfailed；对应批次修好后
//   断言通过会计 xpassed 并报失败，届时把 TEST_XFAIL 改成 TEST（转正）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/fc4_proc.h"

#include <string>

using namespace aura_test;
using namespace aura_test::fc4;

namespace {

std::string fc4Diag(const Fc4CompileRun& r) {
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

void fc4Expect(bool cond, const Fc4CompileRun& r, const std::string& what,
               const char* file, int line) {
    if (!cond) aura_test::fail(file, line, what + " | " + fc4Diag(r));
}

#define FC4_EXPECT_RUN_OK(r)                                                       \
    fc4Expect((r).genOk && (r).buildOk && (r).runRc == 0 && !(r).runTimedOut, (r), \
              "expected genOk && buildOk && runRc == 0 (no timeout)", __FILE__, __LINE__)
#define FC4_EXPECT_OUT(r, needle)                                                  \
    fc4Expect((r).runOut.find(needle) != std::string::npos, (r),                   \
              std::string("expected run output contains '") + needle + "'",        \
              __FILE__, __LINE__)

// 公共源码前缀
const char* kShapeIfaceSq =
    "interface Shape { area() -> int }\n"
    "type Sq = { s: int }\n"
    "fun (self Sq impl Shape) area() -> int { return self.s * self.s }\n";

} // namespace

// ============================================================
// N-31（G1）：泛型 T 的 == 落裸指针比较（generic_eq=false）
//   修后：where Comparable<T> 下 == 走适配器/比较分派，输出 generic_eq=true。
// ============================================================
TEST(CodeGenFc4Xfail, Xfail_N31_GenericEqIdentity) {
    const char* src =
        "type V = { v: int }\n"
        "fun (self V impl Comparable<V>) cmp(o: V) -> int { return self.v - o.v }\n"
        "fun eq<T>(a: T, b: T) -> bool where { T impl Comparable<T> } { return a == b }\n"
        "fun main(io: Io) {\n"
        "    let p = V { v = 1 }\n"
        "    let q = V { v = 1 }\n"
        "    io.println(\"generic_eq=\" + str(eq(p, q)))\n"
        "}\n";
    auto dir = fc4MakeTempDir("n31");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    FC4_EXPECT_RUN_OK(r);
    FC4_EXPECT_OUT(r, "generic_eq=true");
}

// ============================================================
// N-06（G1）：where 泛型接口方法调用 a.cmp(b) 未走适配器（链接错 undefined V::cmp(V*)）
//   修后：编译链接成功并运行，输出 -6（p.x=3, q.x=9, cmp 返回 self.x - o.x）。
// ============================================================
TEST(CodeGenFc4Xfail, Xfail_N06_WhereGenericIfaceCmp) {
    const char* src =
        "type V = { x: int }\n"
        "fun (self V impl Comparable<V>) cmp(o: V) -> int { return self.x - o.x }\n"
        "fun cmp_based<T>(a: T, b: T) -> int where { T impl Comparable<T> } {\n"
        "    return a.cmp(b)\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    let p: V = { x = 3 }\n"
        "    let q: V = { x = 9 }\n"
        "    io.println(str(cmp_based(p, q)))\n"
        "}\n";
    auto dir = fc4MakeTempDir("n06");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    FC4_EXPECT_RUN_OK(r);
    FC4_EXPECT_OUT(r, "-6");
}

// ============================================================
// N-10（G2）：具名 B 字面量返回 A | B 被期望类型改写成 A（'struct A' has no member 'b'）
//   修后：GEN=0 编译成功并运行输出 ok（B 字面量按 B 生成）。
//   FC4-2（2026-12-22）：CanonicalPropagation 具名 RecordExpr 不被期望类型覆盖（Union
//   按自身 record 身份匹配变体）后本探针通过 → 由 TEST_XFAIL 转正。
// ============================================================
TEST(CodeGenFc4Xfail, Xfail_N10_RecordUnionLiteral) {
    const char* src =
        "type A = { a: int }\n"
        "type B = { b: string }\n"
        "fun mk() -> A | B { return B { b = \"hi\" } }\n"
        "fun main(io: Io) { io.println(\"ok\") }\n";
    auto dir = fc4MakeTempDir("n10");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    FC4_EXPECT_RUN_OK(r);
    FC4_EXPECT_OUT(r, "ok");
}

// ============================================================
// N-23（G2）：let 联合绑定 B 字面量被改写成 A（'struct A' has no member 's'）
//   修后：GEN=0 编译成功并运行输出 ok。
//   FC4-2（2026-12-22）：同 N-10 修复后本探针通过 → 由 TEST_XFAIL 转正。
// ============================================================
TEST(CodeGenFc4Xfail, Xfail_N23_UnionLetLiteral) {
    const char* src =
        "type A = { v: int }\n"
        "type B = { s: string }\n"
        "fun main(io: Io) {\n"
        "    let y: A | B = B { s = \"q\" }\n"
        "    io.println(\"ok\")\n"
        "}\n";
    auto dir = fc4MakeTempDir("n23");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    FC4_EXPECT_RUN_OK(r);
    FC4_EXPECT_OUT(r, "ok");
}

// ============================================================
// N-33（G3）：跨模块 union match 的 TypePattern 用本地名表匹配不上 lib.U 变体
//   （'a'/'b' was not declared）→ 修后多文件编译运行输出 r=A7（mkA 的 A{v=7} 命中 A a）。
// ============================================================
TEST(CodeGenFc4Xfail, Xfail_N33_XmodUnionMatch) {
    const char* mainSrc =
        "// @expect: ok\n"
        "import \"lib/u.aura\" as lib\n"
        "fun show(u: lib.U) -> string {\n"
        "    match u {\n"
        "        A a => { return \"A\" + str(a.v) }\n"
        "        B b => { return \"B\" + b.s }\n"
        "        _ => { return \"?\" }\n"
        "    }\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    io.println(\"r=\" + show(lib.mkA()))\n"
        "}\n";
    const char* libSrc =
        "pub type A = { v: int }\n"
        "pub type B = { s: string }\n"
        "pub type U = A | B\n"
        "pub fun mkA() -> U { let a: A = A { v = 7 } return a }\n";
    auto dir = fc4MakeTempDir("n33");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", mainSrc, {{"lib/u.aura", libSrc}}, dir);
    FC4_EXPECT_RUN_OK(r);
    FC4_EXPECT_OUT(r, "r=A7");
}

// ============================================================
// N-34（G3）：跨模块限定 enum 变体模式 lib.Color.Red 被当普通成员链（expected primary-expression
//   before '->'）；修后多文件编译运行输出 n=green（lib.pick() 返回 Color.Green）。
// ============================================================
TEST(CodeGenFc4Xfail, Xfail_N34_XmodEnumQualified) {
    const char* mainSrc =
        "// @expect: ok\n"
        "import \"lib/e.aura\" as lib\n"
        "fun name(c: lib.Color) -> string {\n"
        "    match c {\n"
        "        lib.Color.Red => { return \"red\" }\n"
        "        lib.Color.Green => { return \"green\" }\n"
        "        _ => { return \"other\" }\n"
        "    }\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    io.println(\"n=\" + name(lib.pick()))\n"
        "}\n";
    const char* libSrc =
        "pub enum type Color = { Red, Green, Blue }\n"
        "pub fun pick() -> Color { return Color.Green }\n";
    auto dir = fc4MakeTempDir("n34");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", mainSrc, {{"lib/e.aura", libSrc}}, dir);
    FC4_EXPECT_RUN_OK(r);
    FC4_EXPECT_OUT(r, "n=green");
}

// ============================================================
// N-01（G5，P0）：channel awaiter 持裸 Channel*，GC compact 后 UAF（RUN=0xC0000005）
//   修后：运行不崩溃、输出 v=7（子进程 + 超时保护，不会带走测试进程）。
//   FC4-1a（2026-12-21）：runtime/builtin/channel.h 的 send_awaiter/recv_awaiter
//   改持 GcRootHandle<Channel<T>*>（Global）后本探针已输出 v=7 → 由 TEST_XFAIL 转正。
// ============================================================
TEST(CodeGenFc4Xfail, Xfail_N01_ChannelAwaiterCrash) {
    const char* src =
        "fun main(io: Io) {\n"
        "    let ch: channel<int> = channel(1)\n"
        "    sync {\n"
        "        spawn (ch: channel<int>, io: Io) {\n"
        "            let v = ch.receive()\n"
        "            io.println(\"v=\" + str(v))\n"
        "        }\n"
        "        spawn (ch: channel<int>) {\n"
        "            gc_force()\n"
        "            ch.send(7)\n"
        "            ch.close()\n"
        "        }\n"
        "    }\n"
        "}\n";
    auto dir = fc4MakeTempDir("n01");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    FC4_EXPECT_RUN_OK(r);
    FC4_EXPECT_OUT(r, "v=7");
}

// ============================================================
// N-03（G5，P0）：string slice 越界原生 abort（0xC0000409，不可捕获）
//   → FC4-1b 修复后转正（TEST_XFAIL → TEST，断言不变）：可捕获 IndexError 且继续执行
//   → caught=IndexError、alive。
// ============================================================
TEST(CodeGenFc4Xfail, Xfail_N03_StringSliceOobAbort) {
    const char* src =
        "fun main(io: Io) {\n"
        "    let s = \"abcdef\"\n"
        "    try { io.println(s.slice(3, 100)) } catch (e) { io.println(\"caught=\" + str(e.kind)) }\n"
        "    io.println(\"alive\")\n"
        "}\n";
    auto dir = fc4MakeTempDir("n03");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    FC4_EXPECT_RUN_OK(r);
    FC4_EXPECT_OUT(r, "caught=IndexError");
    FC4_EXPECT_OUT(r, "alive");
}

// ============================================================
// N-15（G6）：单文件模式用户函数 div 与 libc ::div 冲突（ambiguating new declaration）
//   修后：GEN=0 编译成功并运行输出 4（div(8, 2)）。
// ============================================================
// FC4-6（2026-12-22）：单文件用户声明统一进模块命名空间（N-15）后本探针通过 → 转正。
TEST(CodeGenFc4Xfail, Xfail_N15_SingleFileLibcName) {
    const char* src =
        "fun div(a: int, b: int) -> int { return a / b }\n"
        "fun main(io: Io) { io.println(str(div(8, 2))) }\n";
    auto dir = fc4MakeTempDir("n15");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    FC4_EXPECT_RUN_OK(r);
    FC4_EXPECT_OUT(r, "4");
}

// ============================================================
// N-30（G6）：用户函数 desc 与 CallableObj 成员 desc()/invoke 同名（no matching function）
//   修后：GEN=0 编译成功并运行输出 d1（desc(1)）。
// ============================================================
// FC4-6（2026-12-22）：`__fnval_` 转发名显式命名空间限定（N-30）后本探针通过 → 转正。
TEST(CodeGenFc4Xfail, Xfail_N30_DescInvokeName) {
    const char* src =
        "fun desc(x: int) -> string { return \"d\" + str(x) }\n"
        "fun main(io: Io) {\n"
        "    io.println(desc(1))\n"
        "}\n";
    auto dir = fc4MakeTempDir("n30");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    FC4_EXPECT_RUN_OK(r);
    FC4_EXPECT_OUT(r, "d1");
}

// ============================================================
// N-28（G7）：str(float) 把 NaN 打成 -nan
//   修后：nan=nan、sqrt=nan、inf=inf（保留 -inf/inf 区别）。
// ============================================================
TEST_XFAIL(CodeGenFc4Xfail, Xfail_N28_NanSign) {
    const char* src =
        "import math\n"
        "fun main(io: Io) {\n"
        "    let z = 0.0\n"
        "    io.println(\"nan=\" + str(z / z))\n"
        "    io.println(\"sqrt=\" + str(math.sqrt(-1.0)))\n"
        "    io.println(\"inf=\" + str(1.0e308 * 10.0))\n"
        "}\n";
    auto dir = fc4MakeTempDir("n28");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    FC4_EXPECT_RUN_OK(r);
    FC4_EXPECT_OUT(r, "nan=nan");
    FC4_EXPECT_OUT(r, "sqrt=nan");
    FC4_EXPECT_OUT(r, "inf=inf");
}

// ============================================================
// N-08（未归类）：channel<接口视图> 发送 record 实参 / 接收侧视图值访问坏 C++
//   修后：GEN=0 编译成功运行输出 sum=140（sum_{i=0..7} i*i = 140）。
// ============================================================
// FC4-6（2026-12-22）：channel<接口视图> send record→view / 接收侧 ViewRoot 视图访问（N-08）后转正。
TEST(CodeGenFc4Xfail, Xfail_N08_ChannelIfaceView) {
    const std::string src = std::string(kShapeIfaceSq) +
        "fun main(io: Io) {\n"
        "    let ch: channel<Shape> = channel(8)\n"
        "    sync {\n"
        "        spawn (ch: channel<Shape>) {\n"
        "            for i in range(0, 8) {\n"
        "                let q: Sq = { s = i }\n"
        "                ch.send(q)\n"
        "                gc_force()\n"
        "            }\n"
        "            ch.close()\n"
        "        }\n"
        "        spawn (ch: channel<Shape>, io: Io) {\n"
        "            let acc = 0\n"
        "            for sh in ch { acc = acc + sh.area() }\n"
        "            io.println(\"sum=\" + str(acc))\n"
        "        }\n"
        "    }\n"
        "}\n";
    auto dir = fc4MakeTempDir("n08");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    FC4_EXPECT_RUN_OK(r);
    FC4_EXPECT_OUT(r, "sum=140");
}

// ============================================================
// N-09（未归类）：channel<union> 的 send 实参未装箱成 Variant（invalid conversion）
//   修后：GEN=0 编译成功运行输出 i1 与 sa。
// ============================================================
// FC4-6（2026-12-22）：channel<union> send 实参 union boxing + 元素类型还原（N-09）后转正。
TEST(CodeGenFc4Xfail, Xfail_N09_ChannelUnion) {
    const char* src =
        "fun main(io: Io) {\n"
        "    let ch: channel<int | string> = channel(8)\n"
        "    sync {\n"
        "        spawn (ch: channel<int | string>) {\n"
        "            ch.send(1)\n"
        "            ch.send(\"a\")\n"
        "            ch.close()\n"
        "        }\n"
        "        spawn (ch: channel<int | string>, io: Io) {\n"
        "            for v in ch {\n"
        "                match v {\n"
        "                    int n => { io.println(\"i\" + str(n)) }\n"
        "                    string s => { io.println(\"s\" + s) }\n"
        "                }\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n";
    auto dir = fc4MakeTempDir("n09");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    FC4_EXPECT_RUN_OK(r);
    FC4_EXPECT_OUT(r, "i1");
    FC4_EXPECT_OUT(r, "sa");
}
