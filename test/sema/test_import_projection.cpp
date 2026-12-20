// ============================================================
// test_import_projection.cpp — feature-24 批 3（P2-2）：Sema 导入投影（plan §4.1/§4.2）
//
// 覆盖：
//   · 非别名 / 别名 / 多别名（A9）；
//   · 同名类型身份（A7/A8：两依赖各定义 Pt，别名导入各自身份）；
//   · 泛型 receiver（A8：`lib::Stack` / `lib.Stack` 经 resolveTypeName 归一）；
//   · where trait 别名（bug-215 两形态：导入 record impl / 本地 record impl lib.Shape）；
//   · 非别名同名导入报错（裁定 ① 文案）；
//   · 私有声明不投影（hasAnyPub=false 全导出 vs 有 pub 只 pub；方法按 receiver 类型）。
// driver：analyzeFile（ModuleManager 多模块图 → analyzeModuleGraph，带 xmod 投影）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include <filesystem>
#include <fstream>
#include <string>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

using namespace Aura;
using namespace aura_test;

namespace {

std::string projTempDir() {
    auto base = std::filesystem::temp_directory_path();
    auto dir = base / ("aura_sema_proj_" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir.string();
}

std::string writeProjFile(const std::string& dir, const std::string& name,
                          const std::string& content) {
    std::string path = (std::filesystem::path(dir) / name).string();
    std::ofstream f(path);
    f << content;
    return path;
}

std::string allErrorsOf(const DiagnosticEngine& diag) {
    std::string all;
    for (auto& m : diag.errorMessages()) all += m + " | ";
    return all.empty() ? std::string("(no diagnostics)") : all;
}

#define EXPECT_NO_SEMA_ERRORS(diag)                                           \
    do {                                                                     \
        if ((diag).hasErrors())                                              \
            aura_test::fail(__FILE__, __LINE__,                              \
                std::string("unexpected errors: ") + allErrorsOf(diag));      \
    } while (0)

#define EXPECT_SEMA_DIAG(diag, sub)                                           \
    do {                                                                     \
        if (!aura_test::hasErrorContaining((diag), (sub))) {                  \
            aura_test::fail(__FILE__, __LINE__,                              \
                std::string("missing substring \"") + (sub) + "\" in: " +     \
                    allErrorsOf(diag));                                      \
        }                                                                    \
    } while (0)

} // namespace

// ============================================================
// ① 非别名 / 别名 / 多别名（A9）
// ============================================================
TEST(SemaImportProjection, PlainImportTypesFuncsMethods) {
    auto dir = projTempDir();
    writeProjFile(dir, "lib.aura",
        "pub type Pt = { x: int, y: int }\n"
        "pub fun double_it(n: int) -> int { return n * 2 }\n"
        "pub fun (self Pt) sum() -> int { return self.x + self.y }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"lib.aura\"\n"
        "fun main(io: Io) {\n"
        "    let p: Pt = { x = 1, y = 2 };\n"
        "    let r = p.sum();\n"
        "    let q = double_it(r)\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, AliasedImportGenericReceiverA8) {
    // `lib.Box<int>` 的 canonicalName 是 `lib::Box<int32_t>`（Record 投影加 alias:: 前缀）。
    // A8 判别点：方法/构造器查找与 receiver 泛型实参替换用 resolveTypeKey 归一
    //   （`lib::Box` → 目标模块键），旧 substr 查 symtab_ 会 miss ⇒ T 泄漏。
    auto dir = projTempDir();
    writeProjFile(dir, "lib.aura",
        "pub type Box<T> = { value: T }\n"
        "pub fun (self Box<T>) get() -> T { return self.value }\n"
        "pub fun twice(n: int) -> int { return n * 2 }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"lib.aura\" as lib\n"
        "fun main(io: Io) {\n"
        "    let b: lib.Box<int> = { value = 7 };\n"
        "    let g = b.get();\n"
        "    let d = lib.twice(g)\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, MultiAliasSameDependencyA9) {
    // A9：同一依赖 import 两次（x / y 两个别名）——两个别名都要能调用函数与类型方法。
    auto dir = projTempDir();
    writeProjFile(dir, "lib.aura",
        "pub type V = { n: int }\n"
        "pub fun (self V) twice_val() -> int { return self.n * 2 }\n"
        "pub fun triple(n: int) -> int { return n * 3 }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"lib.aura\" as x\n"
        "import \"lib.aura\" as y\n"
        "fun main(io: Io) {\n"
        "    let a = x.triple(1);\n"
        "    let b = y.triple(2);\n"
        "    let p: x.V = { n = 3 };\n"
        "    let q: y.V = { n = 4 };\n"
        "    let r = p.twice_val();\n"
        "    let s = q.twice_val()\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, MultiAliasImplConstraintNotDuplicated) {
    // A9 多别名 × impl 投影：两个别名各投影一次 summary，同一 ImplFact 不得在
    // recordImplIfaces_ 里重复（否则 where 约束的 implHas 会把唯一实现数成 2 → 误报）。
    auto dir = projTempDir();
    writeProjFile(dir, "lib.aura",
        "pub interface Shape { area() -> int }\n"
        "pub type Pt = { x: int }\n"
        "pub fun (self Pt impl Shape) area() -> int { return self.x }\n"
        "pub fun useShape(v: <T>) -> T where { T impl Shape } { return v }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"lib.aura\" as x\n"
        "import \"lib.aura\" as y\n"
        "fun main(io: Io) {\n"
        "    let p: x.Pt = { x = 1 };\n"
        "    let a = x.useShape(p);\n"
        "    let q: y.Pt = { x = 2 };\n"
        "    let b = y.useShape(q)\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

// ============================================================
// ② 同名类型身份（A7/A8）
// ============================================================
TEST(SemaImportProjection, SameNamedTypesAliasedKeepIdentity) {
    auto dir = projTempDir();
    writeProjFile(dir, "a.aura",
        "pub type Pt = { a: int }\n"
        "pub fun (self Pt) val() -> int { return self.a }\n");
    writeProjFile(dir, "b.aura",
        "pub type Pt = { b: string }\n"
        "pub fun (self Pt) val2() -> int { return 1 }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"a.aura\" as a\n"
        "import \"b.aura\" as b\n"
        "fun main(io: Io) {\n"
        "    let pa: a.Pt = { a = 1 };\n"
        "    let pb: b.Pt = { b = \"x\" };\n"
        "    let r1 = pa.val();\n"
        "    let r2 = pb.val2()\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, SameNamedTypesMethodsDoNotLeakAcrossModules) {
    // 身份不是裸名：b.Pt 调 a.Pt 的方法必须 E013（不得因为同名 Pt 串表）。
    auto dir = projTempDir();
    writeProjFile(dir, "a.aura",
        "pub type Pt = { a: int }\n"
        "pub fun (self Pt) only_a() -> int { return self.a }\n");
    writeProjFile(dir, "b.aura",
        "pub type Pt = { b: string }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"a.aura\" as a\n"
        "import \"b.aura\" as b\n"
        "fun main(io: Io) {\n"
        "    let pb: b.Pt = { b = \"x\" };\n"
        "    let bad = pb.only_a()\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_FALSE(ok);
    EXPECT_SEMA_DIAG(diag, "has no method 'only_a'");
}

// ============================================================
// ③ 非别名同名导入报错（裁定 ①）
// ============================================================
TEST(SemaImportProjection, PlainImportSameNameConflictRejected) {
    auto dir = projTempDir();
    writeProjFile(dir, "a.aura", "pub type Pt = { a: int }\n");
    writeProjFile(dir, "b.aura", "pub type Pt = { b: string }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"a.aura\"\n"
        "import \"b.aura\"\n"
        "fun main(io: Io) { let p: Pt = { a = 1 } }\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_FALSE(ok);
    EXPECT_SEMA_DIAG(diag, "'Pt' is imported from both 'a' and 'b' in the same scope");
    // 先到先得仅作错误后的兼容占位：只报一条冲突诊断（后续用法仍按 a.Pt 可用）
    EXPECT_EQ(diag.errorCount(), 1);
}

// ============================================================
// ④ where trait 别名（bug-215 两形态）
//   注：源码 `where { T impl lib.Shape }` 当前 Parser 尚不支持（parseBound 只收单个
//   Identifier），故这里用依赖模块自己声明的 `where { T impl Shape }`：该 where 子句
//   随 CallableFact 投影到调用方后，bound 名 "Shape" 必须在调用方经身份键归一为
//   `{lib215, Shape}` 才能与两形态的 impl 记录匹配（旧字符串启发式对形态 2 会 miss）。
// ============================================================
TEST(SemaImportProjection, WhereTraitAliasBothForms) {
    auto dir = projTempDir();
    writeProjFile(dir, "lib215.aura",
        "pub interface Shape { area() -> int }\n"
        "pub type Pt = { x: int }\n"
        "pub fun (self Pt impl Shape) area() -> int { return self.x }\n"
        "pub fun useShape(v: <T>) -> T where { T impl Shape } { return v }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"lib215.aura\" as lib\n"
        "type LP = { y: int }\n"
        "fun (self LP impl lib.Shape) area() -> int { return self.y }\n"
        "fun main(io: Io) {\n"
        "    let p: lib.Pt = { x = 1 };\n"
        "    let a = lib.useShape(p);\n"      // 形态 1：导入 record 的 impl（摘要投影）
        "    let l: LP = { y = 2 };\n"
        "    let b = lib.useShape(l)\n"       // 形态 2：本地 record `impl lib.Shape`
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, WhereTraitAliasStillRejectsNonImplementer) {
    // 对照：where 约束真的在检查（int 未 impl Shape ⇒ 报错）
    auto dir = projTempDir();
    writeProjFile(dir, "lib215.aura",
        "pub interface Shape { area() -> int }\n"
        "pub type Pt = { x: int }\n"
        "pub fun (self Pt impl Shape) area() -> int { return self.x }\n"
        "pub fun useShape(v: <T>) -> T where { T impl Shape } { return v }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"lib215.aura\" as lib\n"
        "fun main(io: Io) { let a = lib.useShape(1) }\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_FALSE(ok);
    EXPECT_SEMA_DIAG(diag, "does not implement 'Shape'");
}

// ============================================================
// ⑤ 私有声明不投影（hasAnyPub=false 全导出 vs 有 pub 只 pub；方法按 receiver 类型）
// ============================================================
TEST(SemaImportProjection, NoPubExportsEverything) {
    auto dir = projTempDir();
    writeProjFile(dir, "nopub.aura",
        "type Thing = { v: int }\n"
        "fun make_thing() -> Thing { return { v = 1 } }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"nopub.aura\"\n"
        "fun main(io: Io) { let x: Thing = make_thing() }\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, MixedVisibilityHidesPrivateDecls) {
    auto dir = projTempDir();
    writeProjFile(dir, "mixed.aura",
        "pub type Open = { v: int }\n"
        "type Hidden = { h: int }\n"
        "fun secret() -> int { return 1 }\n"
        "pub fun make_open() -> Open { return { v = 1 } }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"mixed.aura\"\n"
        "fun main(io: Io) {\n"
        "    let o: Open = make_open();\n"
        "    let h: Hidden = { h = 1 };\n"     // 私有类型不投影
        "    let s = secret()\n"               // 私有函数不投影
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_FALSE(ok);
    EXPECT_SEMA_DIAG(diag, "undefined type 'Hidden'");
    EXPECT_SEMA_DIAG(diag, "undefined identifier 'secret'");
}

TEST(SemaImportProjection, MethodsFollowReceiverTypeVisibility) {
    auto dir = projTempDir();
    writeProjFile(dir, "vis.aura",
        "pub type PubT = { v: int }\n"
        "pub fun (self PubT) pub_method() -> int { return self.v }\n"
        "type PrivT = { w: int }\n"
        "fun (self PrivT) priv_method() -> int { return self.w }\n");
    std::string okEntry = writeProjFile(dir, "main_ok.aura",
        "import \"vis.aura\"\n"
        "fun main(io: Io) { let p: PubT = { v = 5 }; let r = p.pub_method() }\n");
    {
        DiagnosticEngine diag;
        const bool ok = analyzeFile(okEntry, diag);
        EXPECT_TRUE(ok);
        EXPECT_NO_SEMA_ERRORS(diag);
    }
    // 私有类型不投影 ⇒ 无法以 PrivT 标注；其方法也不投影
    std::string badEntry = writeProjFile(dir, "main_bad.aura",
        "import \"vis.aura\"\n"
        "fun use(q: PrivT) -> int { return q.priv_method() }\n");
    {
        DiagnosticEngine diag;
        const bool ok = analyzeFile(badEntry, diag);
        EXPECT_FALSE(ok);
        EXPECT_SEMA_DIAG(diag, "undefined type 'PrivT'");
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑥ feature-24 批 3.5（裁定 ①）：`where { T impl lib.Shape }` 限定接口 bound
// ============================================================
TEST(SemaImportProjection, WhereQualifiedInterfaceAliasEndToEnd) {
    auto dir = projTempDir();
    writeProjFile(dir, "libq.aura",
        "pub interface Shape { area() -> int }\n"
        "pub type Pt = { x: int }\n"
        "pub fun (self Pt impl Shape) area() -> int { return self.x }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"libq.aura\" as lib\n"
        "type LSq = { s: int }\n"
        "fun (self LSq impl lib.Shape) area() -> int { return self.s }\n"
        "fun useShape(v: <T>) -> T where { T impl lib.Shape } { return v }\n"
        "fun main(io: Io) {\n"
        "    let sq: LSq = { s = 3 };\n"
        "    let a = useShape(sq);\n"
        "    let p: lib.Pt = { x = 4 };\n"
        "    let b = useShape(p)\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, WhereQualifiedInterfaceUnknownRejected) {
    auto dir = projTempDir();
    writeProjFile(dir, "libq.aura", "pub interface Shape { area() -> int }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"libq.aura\" as lib\n"
        "fun f(v: <T>) -> T where { T impl lib.Nope } { return v }\n"
        "fun main(io: Io) { }\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_FALSE(ok);
    EXPECT_SEMA_DIAG(diag, "unknown interface 'lib.Nope' in 'where'");
}

TEST(SemaImportProjection, WhereQualifiedByModuleNameNonAliased) {
    // 非别名 import：where bound 用**模块名**限定（`libqm.Shape`）经 ctx.resolve
    //   （e.moduleName == prefix）归一为目标模块键。
    auto dir = projTempDir();
    writeProjFile(dir, "libqm.aura",
        "pub interface Shape { area() -> int }\n"
        "pub type Pt = { x: int }\n"
        "pub fun (self Pt impl Shape) area() -> int { return self.x }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"libqm.aura\"\n"
        "fun useShape(v: <T>) -> T where { T impl libqm.Shape } { return v }\n"
        "fun main(io: Io) {\n"
        "    let p: Pt = { x = 1 };\n"
        "    let a = useShape(p)\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

// ============================================================
// ⑦ feature-24 批 3.5（裁定 ②）：泛型构造器（别名 / 非别名 / 标注 / 无标注 / 反哺 / 负例）
// ============================================================
TEST(SemaImportProjection, AliasedGenericCtorAnnotated) {
    auto dir = projTempDir();
    writeProjFile(dir, "blib.aura",
        "pub type Box<T> = { value: T }\n"
        "pub fun (self Box<T>) Box(v: T) { self.value = v }\n"
        "pub fun (self Box<T>) get() -> T { return self.value }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"blib.aura\" as lib\n"
        "fun main(io: Io) {\n"
        "    let b: lib.Box<int> = lib.Box(7);\n"
        "    let v = b.get()\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, AliasedGenericCtorUnannotated) {
    auto dir = projTempDir();
    writeProjFile(dir, "blib.aura",
        "pub type Box<T> = { value: T }\n"
        "pub fun (self Box<T>) Box(v: T) { self.value = v }\n"
        "pub fun (self Box<T>) get() -> T { return self.value }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"blib.aura\" as lib\n"
        "fun main(io: Io) {\n"
        "    let b = lib.Box(7);\n"
        "    let v = b.get()\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, PlainGenericCtorUnannotated) {
    auto dir = projTempDir();
    writeProjFile(dir, "blib.aura",
        "pub type Box<T> = { value: T }\n"
        "pub fun (self Box<T>) Box(v: T) { self.value = v }\n"
        "pub fun (self Box<T>) get() -> T { return self.value }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"blib.aura\"\n"
        "fun main(io: Io) {\n"
        "    let b = Box(7);\n"
        "    let v = b.get()\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, PlainGenericCtorAnnotated) {
    auto dir = projTempDir();
    writeProjFile(dir, "blib.aura",
        "pub type Box<T> = { value: T }\n"
        "pub fun (self Box<T>) Box(v: T) { self.value = v }\n"
        "pub fun (self Box<T>) get() -> T { return self.value }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"blib.aura\"\n"
        "fun main(io: Io) {\n"
        "    let b: Box<int> = Box(7);\n"
        "    let v = b.get()\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, AliasedGenericCtorExpectedBackfill) {
    // 构造器形参不含 receiver 泛型 T ⇒ 只能靠 `let b: lib.Box<int>` 标注反哺；
    //   别名 imported 的 canonicalName 是 `lib::Box<int>`（不能靠符号表基名查符号）。
    auto dir = projTempDir();
    writeProjFile(dir, "blib.aura",
        "pub type Box<T> = { value: T }\n"
        "pub fun (self Box<T>) Box(n: int) { }\n"
        "pub fun (self Box<T>) get() -> T { return self.value }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"blib.aura\" as lib\n"
        "fun main(io: Io) {\n"
        "    let b: lib.Box<int> = lib.Box(7);\n"
        "    let v = b.get()\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, AliasedGenericCtorCannotInferRejected) {
    // 无标注 + 形参不含 T ⇒ 干净报错（不能留坏 C++）
    auto dir = projTempDir();
    writeProjFile(dir, "blib.aura",
        "pub type Box<T> = { value: T }\n"
        "pub fun (self Box<T>) Box(n: int) { }\n"
        "pub fun (self Box<T>) get() -> T { return self.value }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"blib.aura\" as lib\n"
        "fun main(io: Io) { let b = lib.Box(7) }\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_FALSE(ok);
    EXPECT_SEMA_DIAG(diag, "cannot infer type parameter(s)");
}

// ============================================================
// ⑧ feature-24 批 3.6：泛型 where-bound 接口方法返回类型推断
//    （`fun f(v: <T>) -> int where { T impl I } { return v.area() }`）
// ============================================================
TEST(SemaImportProjection, WhereBoundMethodReturnLocalInterface) {
    auto dir = projTempDir();
    std::string entry = writeProjFile(dir, "main.aura",
        "interface Shape { area() -> int }\n"
        "type LSq = { s: int }\n"
        "fun (self LSq impl Shape) area() -> int { return self.s }\n"
        "fun areaOf(v: <T>) -> int where { T impl Shape } { return v.area() }\n"
        "fun main(io: Io) {\n"
        "    let sq: LSq = { s = 7 };\n"
        "    let n = areaOf(sq)\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, WhereBoundMethodReturnQualifiedInterface) {
    auto dir = projTempDir();
    writeProjFile(dir, "shape_lib.aura", "pub interface Shape { area() -> int }\n");
    std::string entry = writeProjFile(dir, "main.aura",
        "import \"shape_lib.aura\" as lib\n"
        "type LSq = { s: int }\n"
        "fun (self LSq impl lib.Shape) area() -> int { return self.s }\n"
        "fun areaOf(v: <T>) -> int where { T impl lib.Shape } { return v.area() }\n"
        "fun main(io: Io) {\n"
        "    let sq: LSq = { s = 7 };\n"
        "    let n = areaOf(sq)\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, WhereBoundMethodUnannotatedLet) {
    // 无标注 `let a = v.area()`：a 被推断为 int（接口方法返回类型），能赋给 int 标注
    auto dir = projTempDir();
    std::string entry = writeProjFile(dir, "main.aura",
        "interface Shape { area() -> int }\n"
        "type LSq = { s: int }\n"
        "fun (self LSq impl Shape) area() -> int { return self.s }\n"
        "fun twice(v: <T>) -> int where { T impl Shape } {\n"
        "    let a = v.area();\n"
        "    let b: int = a;\n"
        "    return a + b\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    let sq: LSq = { s = 3 };\n"
        "    let n = twice(sq)\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, WhereBoundMethodPack) {
    // Pack 界 `T: {impl Shape, impl Named}`：两接口的方法都能按界推断返回类型
    auto dir = projTempDir();
    std::string entry = writeProjFile(dir, "main.aura",
        "interface Shape { area() -> int }\n"
        "interface Named { name() -> string }\n"
        "type Pt = { x: int }\n"
        "fun (self Pt impl Shape) area() -> int { return self.x }\n"
        "fun (self Pt impl Named) name() -> string { return \"p\" }\n"
        "fun useBoth(v: <T>) -> int where { T: {impl Shape, impl Named} } {\n"
        "    let a = v.area();\n"
        "    let n = v.name();\n"
        "    return a\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    let p: Pt = { x = 5 };\n"
        "    let r = useBoth(p)\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, WhereBoundMethodArgMismatch) {
    // 实参面：接口方法形参 string 收到 int ⇒ 与接口接收者分支同文案的可赋值报错
    auto dir = projTempDir();
    std::string entry = writeProjFile(dir, "main.aura",
        "interface Taker { take(s: string) -> int }\n"
        "type Pt = { x: int }\n"
        "fun (self Pt impl Taker) take(s: string) -> int { return self.x }\n"
        "fun bad(v: <T>) -> int where { T impl Taker } { return v.take(5) }\n"
        "fun main(io: Io) {\n"
        "    let p: Pt = { x = 1 };\n"
        "    let r = bad(p)\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_FALSE(ok);
    EXPECT_SEMA_DIAG(diag, "argument type mismatch: expected 'string', got 'int'");
}

TEST(SemaImportProjection, WhereBoundMethodGenericInterfaceArgs) {
    // 带类型实参的接口界 `T impl Conv<int>` / `T impl Boxer<int>`：接口形参按
    //   bound.implArgs 代入 ⇒ 返回类型/形参期望正确（若未代入，`return v.get()` 的
    //   未绑定 T 会被 isAssignable 按 return type mismatch 拒掉）。
    auto dir = projTempDir();
    std::string entry = writeProjFile(dir, "main.aura",
        "interface Conv<T> { conv(v: T) -> int }\n"
        "interface Boxer<T> { get() -> T }\n"
        "type Pt = { x: int }\n"
        "fun (self Pt impl Conv<int>) conv(v: int) -> int { return self.x + v }\n"
        "fun (self Pt impl Boxer<int>) get() -> int { return self.x }\n"
        "fun useConv(v: <T>, o: int) -> int where { T impl Conv<int> } { return v.conv(o) }\n"
        "fun useBox(v: <T>) -> int where { T impl Boxer<int> } { return v.get() }\n"
        "fun main(io: Io) {\n"
        "    let p: Pt = { x = 5 };\n"
        "    let a = useConv(p, 2);\n"
        "    let b = useBox(p)\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, WhereBoundMethodGenericInterfaceArgMismatch) {
    // 带类型实参的接口界 + 实参不匹配：`v.conv("x")` 期望代入后的 int
    auto dir = projTempDir();
    std::string entry = writeProjFile(dir, "main.aura",
        "interface Conv<T> { conv(v: T) -> int }\n"
        "type Pt = { x: int }\n"
        "fun (self Pt impl Conv<int>) conv(v: int) -> int { return self.x + v }\n"
        "fun bad(v: <T>) -> int where { T impl Conv<int> } { return v.conv(\"x\") }\n"
        "fun main(io: Io) {\n"
        "    let p: Pt = { x = 1 };\n"
        "    let r = bad(p)\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_FALSE(ok);
    EXPECT_SEMA_DIAG(diag, "argument type mismatch: expected 'int', got 'string'");
}

// ============================================================
// 批 11-FIX（探针 p5，A7/A8 闭环）：非别名 import + 本模块同名类型
//   修前：TypeProjector 只在别名 import 时给导入类型加模块前缀；非别名导入的
//   RecordSemType.canonicalName 保持裸名 `Pt` ⇒ importer 本地同名 `Pt` 遮蔽符号表时，
//   resolveTypeKey("Pt") 先命中本地类型 ⇒ 方法表/impl/接口身份全走本地（E013）。
//   修后：投影名统一带目标 nsName（`aura_mod_modA::Pt` / `aura_mod_modA.Shape` /
//   declModule=`aura_mod_modA`），身份不再丢，本地与导入类型方法互不串。
// ============================================================
TEST(SemaImportProjection, NonAliasedImportLocalSameNameRecordKeepsIdentity) {
    auto dir = projTempDir();
    writeProjFile(dir, "modA.aura",
        "pub type Pt = { a: int }\n"
        "pub fun (self Pt) only_a() -> int { return self.a }\n"
        "pub fun mk_a() -> Pt { return Pt { a = 9 } }\n");
    std::string entry = writeProjFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "type Pt = { b: string }\n"
        "fun (self Pt) only_b() -> string { return self.b }\n"
        "fun main(io: Io) {\n"
        "    let local: Pt = { b = \"x\" }\n"
        "    let pa = mk_a()\n"
        "    let r = pa.only_a()\n"
        "    let l = local.only_b()\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, NonAliasedLocalRecordDoesNotSeeImportedMethod) {
    auto dir = projTempDir();
    writeProjFile(dir, "modA.aura",
        "pub type Pt = { a: int }\n"
        "pub fun (self Pt) only_a() -> int { return self.a }\n"
        "pub fun mk_a() -> Pt { return Pt { a = 9 } }\n");
    std::string entry = writeProjFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "type Pt = { b: string }\n"
        "fun main(io: Io) {\n"
        "    let local: Pt = { b = \"x\" }\n"
        "    let bad = local.only_a()\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_FALSE(ok);
    EXPECT_SEMA_DIAG(diag, "has no method 'only_a'");
}

TEST(SemaImportProjection, NonAliasedImportedRecordDoesNotSeeLocalMethod) {
    auto dir = projTempDir();
    writeProjFile(dir, "modA.aura",
        "pub type Pt = { a: int }\n"
        "pub fun mk_a() -> Pt { return Pt { a = 9 } }\n");
    std::string entry = writeProjFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "type Pt = { b: string }\n"
        "fun (self Pt) only_b() -> string { return self.b }\n"
        "fun main(io: Io) {\n"
        "    let pa = mk_a()\n"
        "    let bad = pa.only_b()\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_FALSE(ok);
    EXPECT_SEMA_DIAG(diag, "has no method 'only_b'");
}

TEST(SemaImportProjection, NonAliasedImportLocalSameNameEnumKeepsIdentity) {
    auto dir = projTempDir();
    writeProjFile(dir, "modA.aura",
        "pub enum type Color = { Red = 1, Blue = 2 }\n"
        "pub fun (self Color) code() -> int { return self == Color.Red ? 1 : 2 }\n"
        "pub fun mk_c() -> Color { return Color.Red }\n");
    std::string entry = writeProjFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "enum type Color = { Green = 3 }\n"
        "fun (self Color) local_code() -> int { return 3 }\n"
        "fun main(io: Io) {\n"
        "    let c = mk_c()\n"
        "    let r = c.code()\n"
        "    let lc = Color.Green\n"
        "    let r2 = lc.local_code()\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, NonAliasedLocalEnumDoesNotSeeImportedMethod) {
    auto dir = projTempDir();
    writeProjFile(dir, "modA.aura",
        "pub enum type Color = { Red = 1, Blue = 2 }\n"
        "pub fun (self Color) code() -> int { return self == Color.Red ? 1 : 2 }\n"
        "pub fun mk_c() -> Color { return Color.Red }\n");
    std::string entry = writeProjFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "enum type Color = { Green = 3 }\n"
        "fun main(io: Io) {\n"
        "    let lc = Color.Green\n"
        "    let bad = lc.code()\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_FALSE(ok);
    EXPECT_SEMA_DIAG(diag, "has no method 'code'");
}

TEST(SemaImportProjection, NonAliasedImportedEnumDoesNotSeeLocalMethod) {
    auto dir = projTempDir();
    writeProjFile(dir, "modA.aura",
        "pub enum type Color = { Red = 1, Blue = 2 }\n"
        "pub fun mk_c() -> Color { return Color.Red }\n");
    std::string entry = writeProjFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "enum type Color = { Green = 3 }\n"
        "fun (self Color) local_code() -> int { return 3 }\n"
        "fun main(io: Io) {\n"
        "    let c = mk_c()\n"
        "    let bad = c.local_code()\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_FALSE(ok);
    EXPECT_SEMA_DIAG(diag, "has no method 'local_code'");
}

TEST(SemaImportProjection, NonAliasedImportLocalSameNameInterfaceKeepsIdentity) {
    auto dir = projTempDir();
    writeProjFile(dir, "modA.aura",
        "pub interface Shape { area() -> int }\n"
        "pub type Sq = { w: int }\n"
        "pub fun (self Sq impl Shape) area() -> int { return self.w * self.w }\n"
        "pub fun mk_sq() -> Sq { return Sq { w = 3 } }\n"
        "pub fun use_shape(s: Shape) -> int { return s.area() }\n");
    std::string entry = writeProjFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "interface Shape { label() -> string }\n"
        "type Local = { v: int }\n"
        "fun (self Local impl Shape) label() -> string { return \"L\" }\n"
        "fun main(io: Io) {\n"
        "    let s = mk_sq()\n"
        "    let r = use_shape(s)\n"
        "    let l: Local = { v = 1 }\n"
        "    let rl = l.label()\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}

TEST(SemaImportProjection, NonAliasedLocalInterfaceNotSatisfiedByImportedRecord) {
    auto dir = projTempDir();
    writeProjFile(dir, "modA.aura",
        "pub interface Shape { area() -> int }\n"
        "pub type Sq = { w: int }\n"
        "pub fun (self Sq impl Shape) area() -> int { return self.w * self.w }\n"
        "pub fun mk_sq() -> Sq { return Sq { w = 3 } }\n");
    std::string entry = writeProjFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "interface Shape { label() -> string }\n"
        "fun localUse(s: Shape) -> string { return s.label() }\n"
        "fun main(io: Io) {\n"
        "    let s = mk_sq()\n"
        "    let bad = localUse(s)\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_FALSE(ok);
    EXPECT_SEMA_DIAG(diag, "argument type mismatch");
}

// 无本地同名接口时：标注侧构造的 InterfaceSemType（裸名 `Shape`）与导入投影名
// （`aura_mod_modA.Shape`）必须按身份键判等价（Assignability 接口→接口分支）。
TEST(SemaImportProjection, NonAliasedImportInterfaceAnnotationAssignableToProjected) {
    auto dir = projTempDir();
    writeProjFile(dir, "modA.aura",
        "pub interface Shape { area() -> int }\n"
        "pub type Sq = { w: int }\n"
        "pub fun (self Sq impl Shape) area() -> int { return self.w * self.w }\n"
        "pub fun mk_sq() -> Sq { return Sq { w = 3 } }\n"
        "pub fun id_shape(s: Shape) -> Shape { return s }\n");
    std::string entry = writeProjFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "fun take(s: Shape) -> int { return s.area() }\n"
        "fun main(io: Io) {\n"
        "    let q: Shape = id_shape(mk_sq())\n"
        "    let r = take(mk_sq())\n"
        "    let n = q.area()\n"
        "}\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    EXPECT_NO_SEMA_ERRORS(diag);
}
