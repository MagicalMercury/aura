// ============================================================
// test/codegen/test_codegen_fc4_g3.cpp — FC4-4（G3 跨模块类型身份收尾）回归
//
// 覆盖（scripts/fc4_4_brief.md）：
//   · N-33：跨模块 union match（lib.U）A/B 变体绑定与输出（探针 33 等价：r=A7）；
//           无 `_` 穷尽场景（Sema 穷尽性走 SymbolKey 身份）也通过。
//   · N-34：跨模块限定枚举变体模式 lib.Color.Red/Green/Blue 穷尽 match（n=green）、
//           带 `_` 形态与裸变体 ok_bare 对照不回归。
//   · N-35：跨模块返回 union 的声明头返回类型必须是 Variant<...>*（非 auto mkA()），
//           且多文件编译+链接+运行成功（定义落 .cpp，非靠 inline 掩盖 auto/multiple definition）；
//           本地 union 别名返回同样修正。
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

std::string g3Diag(const Fc4CompileRun& r) {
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

void g3Expect(bool cond, const Fc4CompileRun& r, const std::string& what,
              const char* file, int line) {
    if (!cond) aura_test::fail(file, line, what + " | " + g3Diag(r));
}

#define G3_EXPECT_RUN_OK(r)                                                       \
    g3Expect((r).genOk && (r).buildOk && (r).runRc == 0 && !(r).runTimedOut, (r), \
             "expected genOk && buildOk && runRc == 0 (no timeout)", __FILE__, __LINE__)
#define G3_EXPECT_OUT(r, needle)                                                  \
    g3Expect((r).runOut.find(needle) != std::string::npos, (r),                   \
             std::string("expected run output contains '") + needle + "'",        \
             __FILE__, __LINE__)

std::string readTextFile(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

const char* kLibUnion =
    "pub type A = { v: int }\n"
    "pub type B = { s: string }\n"
    "pub type U = A | B\n"
    "pub fun mkA() -> U { let a: A = A { v = 7 } return a }\n";

const char* kLibEnum =
    "pub enum type Color = { Red, Green, Blue }\n"
    "pub fun pick() -> Color { return Color.Green }\n";

} // namespace

// ============================================================
// N-33：跨模块 union match 的 A/B 绑定与输出（探针 33 等价）
// ============================================================
TEST(CodeGenFc4G3, XmodUnionMatchBindsVariants) {
    const char* mainSrc =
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
    auto dir = fc4MakeTempDir("fc4_g3_n33");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", mainSrc, {{"lib/u.aura", kLibUnion}}, dir);
    G3_EXPECT_RUN_OK(r);
    G3_EXPECT_OUT(r, "r=A7");
}

// ============================================================
// N-33：无 `_` 穷尽场景（Sema 穷尽性按 SymbolKey 身份判定，不再误报 E014）
// ============================================================
TEST(CodeGenFc4G3, XmodUnionMatchExhaustiveWithoutWildcard) {
    const char* mainSrc =
        "import \"lib/u.aura\" as lib\n"
        "fun show(u: lib.U) -> string {\n"
        "    match u {\n"
        "        A a => { return \"A\" + str(a.v) }\n"
        "        B b => { return \"B\" + b.s }\n"
        "    }\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    io.println(\"r=\" + show(lib.mkA()))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_g3_n33_exh");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", mainSrc, {{"lib/u.aura", kLibUnion}}, dir);
    G3_EXPECT_RUN_OK(r);
    G3_EXPECT_OUT(r, "r=A7");
}

// ============================================================
// N-34：限定枚举变体模式 lib.Color.Red/Green/Blue 穷尽 match（无 `_`）
// ============================================================
TEST(CodeGenFc4G3, XmodEnumQualifiedMatchExhaustive) {
    const char* mainSrc =
        "import \"lib/e.aura\" as lib\n"
        "fun name(c: lib.Color) -> string {\n"
        "    match c {\n"
        "        lib.Color.Red => { return \"red\" }\n"
        "        lib.Color.Green => { return \"green\" }\n"
        "        lib.Color.Blue => { return \"blue\" }\n"
        "    }\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    io.println(\"n=\" + name(lib.pick()))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_g3_n34_exh");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", mainSrc, {{"lib/e.aura", kLibEnum}}, dir);
    G3_EXPECT_RUN_OK(r);
    G3_EXPECT_OUT(r, "n=green");
}

// ============================================================
// N-34 对照：裸变体模式（ok_bare）不回归
// ============================================================
TEST(CodeGenFc4G3, XmodEnumBareVariantControl) {
    const char* mainSrc =
        "import \"lib/e.aura\" as lib\n"
        "fun name(c: lib.Color) -> string {\n"
        "    match c {\n"
        "        Red => { return \"red\" }\n"
        "        Green => { return \"green\" }\n"
        "        Blue => { return \"blue\" }\n"
        "    }\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    io.println(\"n=\" + name(lib.pick()))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_g3_n34_bare");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", mainSrc, {{"lib/e.aura", kLibEnum}}, dir);
    G3_EXPECT_RUN_OK(r);
    G3_EXPECT_OUT(r, "n=green");
}

// ============================================================
// N-35：跨模块返回 union 的声明头必须是 Variant<...>*（非 auto mkA()），
//   多文件编译+链接+运行成功；头里不能出现定义体（防 inline 掩盖 auto / multiple definition）
// ============================================================
TEST(CodeGenFc4G3, XmodUnionReturnHeaderDeclaresVariant) {
    const char* mainSrc =
        "import \"lib/u.aura\" as lib\n"
        "fun main(io: Io) {\n"
        "    let u: lib.U = lib.mkA()\n"
        "    io.println(\"ok\")\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_g3_n35");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", mainSrc, {{"lib/u.aura", kLibUnion}}, dir);
    G3_EXPECT_RUN_OK(r);
    G3_EXPECT_OUT(r, "ok");

    const std::string hdr = readTextFile(dir / "gen" / "u.aura.h");
    EXPECT_CONTAINS(hdr, "aura_rt::Variant<");
    EXPECT_CONTAINS(hdr, "mkA();");
    EXPECT_NOT_CONTAINS(hdr, "auto mkA()");          // 不得退化 auto
    EXPECT_NOT_CONTAINS(hdr, "mkA() {");             // 定义落 .cpp（非 inline 掩盖）
}

// ============================================================
// legacy 92 裁定（FC4-4，(a)）：探针 92 的 a.aura 漏写 `impl Stringer`（不是产品缺陷）。
//   正向：跨模块**显式** `impl Stringer` 的 `str(p)`（非别名 import）编译+运行输出 P(9)；
//   别名 import 的显式 impl 由既有 `CodeGenCrossModule.ImportedStringerImplVisible` 覆盖。
// ============================================================
TEST(CodeGenFc4G3, XmodStringerExplicitImplStrPrint) {
    const char* libSrc =
        "pub type P = { x: int }\n"
        "pub fun (self P impl Stringer) to_string() -> string {\n"
        "    return \"P(\" + str(self.x) + \")\"\n"
        "}\n";
    const char* mainSrc =
        "import \"a.aura\"\n"
        "fun main(io: Io) {\n"
        "    let p: P = { x = 9 }\n"
        "    io.println(str(p))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_g3_92_pos");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", mainSrc, {{"a.aura", libSrc}}, dir);
    G3_EXPECT_RUN_OK(r);
    G3_EXPECT_OUT(r, "P(9)");
}

// ============================================================
// legacy 92 负例：跨模块 record 未声明 `impl Stringer`（探针原文形态）⇒ `str(p)` 仍报错
//   （不得放松为「有 to_string 方法即 Stringer」；语义依 READMEs/07 §7.4 显式 impl）。
// ============================================================
TEST(CodeGenFc4G3, XmodStringerMissingImplRejected) {
    const char* libSrc =
        "pub type P = { x: int }\n"
        "pub fun (self P) to_string() -> string {\n"
        "    return \"P(\" + str(self.x) + \")\"\n"
        "}\n";
    const char* mainSrc =
        "import \"a.aura\"\n"
        "fun main(io: Io) {\n"
        "    let p: P = { x = 9 }\n"
        "    io.println(str(p))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_g3_92_neg");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", mainSrc, {{"a.aura", libSrc}}, dir);
    EXPECT_FALSE(r.genOk);
    EXPECT_NE(r.genRc, int64_t(0));
    EXPECT_CONTAINS(r.genOut, "'str' expects a scalar, 'string', or a type implementing 'Stringer'");
}

// ============================================================
// N-35（本地形态）：本地 union 类型别名返回同样用 mapSemType 渲染（非 auto）
// ============================================================
TEST(CodeGenFc4G3, LocalUnionAliasReturnNotAuto) {
    const char* src =
        "type A = { v: int }\n"
        "type B = { s: string }\n"
        "type U = A | B\n"
        "fun mkA() -> U { let a: A = A { v = 7 } return a }\n"
        "fun main(io: Io) {\n"
        "    let u: U = mkA()\n"
        "    io.println(\"ok\")\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_g3_n35_local");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G3_EXPECT_RUN_OK(r);
    G3_EXPECT_OUT(r, "ok");

    const std::string gen = readTextFile(dir / "gen" / "main.cpp");
    EXPECT_CONTAINS(gen, "aura_rt::Variant<A*, B*>* mkA()");
    EXPECT_NOT_CONTAINS(gen, "auto mkA()");
}
