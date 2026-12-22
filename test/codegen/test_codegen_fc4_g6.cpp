// ============================================================
// test/codegen/test_codegen_fc4_g6.cpp — FC4-6 回归（G6 命名限定 + 其余坏 C++/命名 + N-29）
//
// 覆盖（scripts/fc4_6_brief.md）：
//   · N-15：单文件用户函数与 libc 符号同名（fun div）不再冲突；用户声明落在模块命名空间
//           `namespace aura_mod_<stem>`（生成码检查）。
//   · N-30：用户 `desc`/`invoke` 直接调用 + 作为函数值（__fnval_ 转发）均可用；
//           转发名显式限定 `aura_mod_<stem>::desc`（不命中 CallableObj::desc/invoke）。
//   · N-08：channel<接口视图> 无 GC / 有 GC（gc_force）的 send record→view 与接收侧视图
//           访问（ViewRoot）。
//   · N-09：channel<union> 多种变体 send + match 接收。
//   · N-13：str(Optional<enum>.unwrap()) → 裸变体名；none 分支不回归。
//   · N-29：match 泛型类型模式（Optional<Optional<int>> 的 `Optional<int> inner`、
//           none 分支、some(none()) 载荷）；泛型实参不匹配拒绝；缺 None 穷尽报错；
//           union 中的泛型模式按完整类型匹配。
// 子进程 + 超时（helper 见 test/framework/fc4_proc.h）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/fc4_proc.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

using namespace aura_test;
using namespace aura_test::fc4;

namespace {

std::string g6Diag(const Fc4CompileRun& r) {
    std::ostringstream os;
    os << "genRc=" << r.genRc << " buildRc=" << r.buildRc << " runRc=" << r.runRc;
    if (r.genTimedOut) os << " genTIMEOUT";
    if (r.buildTimedOut) os << " buildTIMEOUT";
    if (r.runTimedOut) os << " runTIMEOUT";
    if (!r.genOk) os << " | genOut=" << r.genOut.substr(0, 500);
    else if (!r.buildOk) os << " | buildOut=" << r.buildOut.substr(0, 500);
    else os << " | runOut=" << r.runOut.substr(0, 500);
    return os.str();
}

void g6Expect(bool cond, const Fc4CompileRun& r, const std::string& what,
              const char* file, int line) {
    if (!cond) aura_test::fail(file, line, what + " | " + g6Diag(r));
}

#define G6_EXPECT_RUN_OK(r)                                                       \
    g6Expect((r).genOk && (r).buildOk && (r).runRc == 0 && !(r).runTimedOut, (r), \
             "expected genOk && buildOk && runRc == 0 (no timeout)", __FILE__, __LINE__)
#define G6_EXPECT_OUT(r, needle)                                                  \
    g6Expect((r).runOut.find(needle) != std::string::npos, (r),                   \
             std::string("expected run output contains '") + needle + "'",        \
             __FILE__, __LINE__)

std::string readTextFile(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

const char* kShapeIfaceSq =
    "interface Shape { area() -> int }\n"
    "type Sq = { s: int }\n"
    "fun (self Sq impl Shape) area() -> int { return self.s * self.s }\n";

} // namespace

// ============================================================
// N-15：单文件 `fun div` 与 libc ::div 不再冲突，用户声明进模块命名空间
// ============================================================
TEST(CodeGenFc4G6, SingleFileLibcNameDiv) {
    const char* src =
        "fun div(a: int, b: int) -> int { return a / b }\n"
        "fun main(io: Io) { io.println(str(div(8, 2))) }\n";
    auto dir = fc4MakeTempDir("fc4_g6_n15");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G6_EXPECT_RUN_OK(r);
    G6_EXPECT_OUT(r, "4");

    const std::string cpp = readTextFile(dir / "gen" / "main.cpp");
    // 单文件用户声明统一进模块命名空间（aura_mod_<stem>），main 入口在命名空间外调用
    EXPECT_CONTAINS(cpp, "namespace aura_mod_main {");
    EXPECT_CONTAINS(cpp, "aura_mod_main::aura_main");
}

// ============================================================
// N-30：用户 desc/invoke 直接调用 + 作为函数值（__fnval_ 显式限定）
// ============================================================
TEST(CodeGenFc4G6, UserDescInvokeAsValuesQualified) {
    const char* src =
        "fun desc(x: int) -> int { return x + 100 }\n"
        "fun invoke(x: int) -> int { return x + 200 }\n"
        "fun main(io: Io) {\n"
        "    io.println(str(desc(1)))\n"
        "    io.println(str(invoke(2)))\n"
        "    let f: fun(int) -> int = desc\n"
        "    io.println(str(f(3)))\n"
        "    let g: fun(int) -> int = invoke\n"
        "    io.println(str(g(4)))\n"
        "    let h = desc\n"
        "    io.println(str(h(5)))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_g6_n30");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G6_EXPECT_RUN_OK(r);
    G6_EXPECT_OUT(r, "101");
    G6_EXPECT_OUT(r, "202");
    G6_EXPECT_OUT(r, "103");
    G6_EXPECT_OUT(r, "204");
    G6_EXPECT_OUT(r, "105");

    const std::string cpp = readTextFile(dir / "gen" / "main.cpp");
    // __fnval_ 内转发名显式带模块命名空间（不得为裸名 desc/invoke）
    EXPECT_CONTAINS(cpp, "aura_mod_main::desc(a0)");
    EXPECT_CONTAINS(cpp, "aura_mod_main::invoke(a0)");
    EXPECT_NOT_CONTAINS(cpp, "return desc(a0);");
    EXPECT_NOT_CONTAINS(cpp, "return invoke(a0);");
}

// ============================================================
// N-08：channel<接口视图> 无 GC 路径（发送视图变量 → 接收侧 . 访问）
// ============================================================
TEST(CodeGenFc4G6, ChannelIfaceViewNoGc) {
    const std::string src = std::string(kShapeIfaceSq) +
        "fun main(io: Io) {\n"
        "    let ch: channel<Shape> = channel(2)\n"
        "    let q: Sq = { s = 5 }\n"
        "    let v: Shape = q\n"
        "    ch.send(v)\n"
        "    ch.close()\n"
        "    for sh in ch { io.println(str(sh.area())) }\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_g6_n08_nogc");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G6_EXPECT_RUN_OK(r);
    G6_EXPECT_OUT(r, "25");
}

// ============================================================
// N-08：channel<接口视图> 有 GC 压力（send record→view + 接收侧 ViewRoot）
// ============================================================
TEST(CodeGenFc4G6, ChannelIfaceViewWithGc) {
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
    auto dir = fc4MakeTempDir("fc4_g6_n08_gc");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G6_EXPECT_RUN_OK(r);
    G6_EXPECT_OUT(r, "sum=140");
}

// ============================================================
// N-09：channel<union> 多种变体 send + match 接收
// ============================================================
TEST(CodeGenFc4G6, ChannelUnionMultipleVariants) {
    const char* src =
        "fun main(io: Io) {\n"
        "    let ch: channel<int | string> = channel(8)\n"
        "    sync {\n"
        "        spawn (ch: channel<int | string>) {\n"
        "            ch.send(7)\n"
        "            ch.send(\"x\")\n"
        "            ch.send(9)\n"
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
    auto dir = fc4MakeTempDir("fc4_g6_n09");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G6_EXPECT_RUN_OK(r);
    G6_EXPECT_OUT(r, "i7");
    G6_EXPECT_OUT(r, "sx");
    G6_EXPECT_OUT(r, "i9");
}

// ============================================================
// N-13：str(Optional<enum>.unwrap()) → 裸变体名；none 分支不回归
// ============================================================
TEST(CodeGenFc4G6, StrOptionalEnumUnwrap) {
    const char* src =
        "enum type Color = { Red, Green }\n"
        "fun main(io: Io) {\n"
        "    let a: Optional<Color> = some(Color.Red)\n"
        "    io.println(str(a.unwrap()))\n"
        "    let b: Optional<Color> = none()\n"
        "    io.println(\"none=\" + str(b.is_none()))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_g6_n13");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G6_EXPECT_RUN_OK(r);
    G6_EXPECT_OUT(r, "Red");
    G6_EXPECT_OUT(r, "none=true");
}

// ============================================================
// N-29：match 泛型类型模式（Optional<Optional<int>> 的 Optional<int> inner）
//   some(some(3)) → inner:false；some(none()) → inner:true；none() → outer_none
// ============================================================
TEST(CodeGenFc4G6, MatchGenericOptionalPattern) {
    const char* src =
        "fun f(v: Optional<Optional<int>>) -> string {\n"
        "    match v {\n"
        "        Optional<int> inner => { return \"inner:\" + str(inner.is_none()) }\n"
        "        None => { return \"outer_none\" }\n"
        "    }\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    io.println(f(some(some(3))))\n"
        "    let n: Optional<int> = none()\n"
        "    io.println(f(some(n)))\n"
        "    io.println(f(none()))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_g6_n29");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G6_EXPECT_RUN_OK(r);
    G6_EXPECT_OUT(r, "inner:false");
    G6_EXPECT_OUT(r, "inner:true");
    G6_EXPECT_OUT(r, "outer_none");
}

// ============================================================
// N-29：不匹配的泛型实参必须被拒绝（不静默错配）
// ============================================================
TEST(CodeGenFc4G6, MatchGenericOptionalMismatchRejected) {
    const char* src =
        "fun f(v: Optional<Optional<int>>) -> string {\n"
        "    match v {\n"
        "        Optional<string> inner => { return \"inner\" }\n"
        "        None => { return \"outer_none\" }\n"
        "    }\n"
        "}\n"
        "fun main(io: Io) { io.println(f(some(some(3)))) }\n";
    auto dir = fc4MakeTempDir("fc4_g6_n29_bad");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    EXPECT_FALSE(r.genOk);
    EXPECT_TRUE(r.genOut.find("does not match") != std::string::npos);
}

// ============================================================
// N-29：泛型类型模式覆盖 some，缺 None 分支仍报穷尽错误
// ============================================================
TEST(CodeGenFc4G6, MatchGenericOptionalMissingNoneRejected) {
    const char* src =
        "fun f(v: Optional<Optional<int>>) -> string {\n"
        "    match v {\n"
        "        Optional<int> inner => { return \"inner\" }\n"
        "    }\n"
        "}\n"
        "fun main(io: Io) { io.println(f(some(some(3)))) }\n";
    auto dir = fc4MakeTempDir("fc4_g6_n29_exh");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    EXPECT_FALSE(r.genOk);
    EXPECT_TRUE(r.genOut.find("not exhaustive") != std::string::npos);
}

// ============================================================
// N-29：union 中的泛型类型模式（int | Optional<int>）按完整类型匹配
// ============================================================
TEST(CodeGenFc4G6, MatchGenericPatternInUnion) {
    const char* src =
        "fun f(v: int | Optional<int>) -> string {\n"
        "    match v {\n"
        "        int n => { return \"i\" + str(n) }\n"
        "        Optional<int> o => { return \"o\" + str(o.is_none()) }\n"
        "    }\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    io.println(f(7))\n"
        "    let o: Optional<int> = none()\n"
        "    io.println(f(o))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_g6_n29_union");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G6_EXPECT_RUN_OK(r);
    G6_EXPECT_OUT(r, "i7");
    G6_EXPECT_OUT(r, "otrue");
}
