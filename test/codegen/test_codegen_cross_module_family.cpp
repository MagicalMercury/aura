// ============================================================
// test_codegen_cross_module_family.cpp — 跨模块缺陷族 145 / 146 / 147
//
// 背景：三个缺陷是**同一条断掉的管道**的三个下游后果 ——
//   Sema 早就把依赖模块的元信息写进模块摘要（types / funcs / ctors / impls / …），
//   CodeGen 侧的导入项只带 path/alias/modName/nsName/artifactKey；批 1/2 用旧导出表
//   打通管道，**feature-24 批 4 起改由 `ModuleView`/`ModuleSummary` 取数**
//   （`GenerateOptions::xmod`；导入项不再携带旧导出表指针）⇒ 三个修复点都读 summary：
//     · bug-147 非别名 import 的符号归属（裸名 `twice(3)` → `aura_mod_x::twice(3)`）
//     · bug-146 跨模块构造（别名 `a.C(7)` → `a::C_ctor(7)`；非别名同理）
//     · bug-145 跨模块显式 impl 可见（`str(p)` 走 Stringer 适配器而不是 `string_of`）
//
// 机制说明（与 test_codegen_enum_import.cpp 同口径）：多模块 CodeGen 统一走
// `framework/module_graph.h` 的 `aura_test::compileModuleGraph`（Sema 各模块
// `setCrossModule` + buildSummary/publish + GenerateOptions{xmod}）；
//   ⚠️ 驱动与 main.cpp 的 runCgModule 同构：xmod 必须包含全部模块 summary。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include "framework/aura_pch.h"
#include "Module/ModuleManager.h"
#include "Sema/SemAnalyzer.h"
#include "CodeGen/CodeGen.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

using namespace aura_test;

namespace {

std::string cmfTempDir() {
    auto base = std::filesystem::temp_directory_path();
    auto dir = base / ("aura_cg_cross_module_" + std::to_string(::getpid())
                       + aura_test::testThreadTag());
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir.string();
}

std::string writeCmFile(const std::string& dir, const std::string& name,
                        const std::string& content) {
    std::string path = (std::filesystem::path(dir) / name).string();
    std::ofstream f(path);
    f << content;
    return path;
}

// feature-24 批 4：原本地 compileModuleGraph 副本已删除，统一调用
//   framework/module_graph.h 的 aura_test::compileModuleGraph（导入项不再携带旧导出表）。

const Aura::CompileUnit* unitOf(const std::map<std::string, Aura::CompileUnit>& units,
                                const std::string& stem) {
    for (auto& [path, u] : units)
        if (std::filesystem::path(path).stem().string() == stem) return &u;
    return nullptr;
}

bool has(const std::string& s, const std::string& sub) {
    return s.find(sub) != std::string::npos;
}

// 诊断消息命中查询（负例测试用：确认「报错的是该报的那条」，而不是别的错误被顺带撞上）
bool diagMentions(const Aura::DiagnosticEngine& diag, const std::string& sub) {
    for (const auto& d : diag.diagnostics())
        if (d.message.find(sub) != std::string::npos) return true;
    return false;
}

// 依赖模块：函数 + record（带显式构造函数）
const char* kLibFn =
    "pub fun twice(x: int) -> int { return x * 2 }\n";

const char* kLibCtor =
    "pub type C = { v: int }\n"
    "pub fun (self C) C(v: int) { self.v = v }\n";

// 依赖模块：record + 显式构造 + 方法（bug-153 的跨模块方法值判据）
const char* kLibCtorMethod =
    "pub type C = { v: int }\n"
    "pub fun (self C) C(v: int) { self.v = v }\n"
    "pub fun (self C) get() -> int { return self.v }\n";

// 依赖模块：enum（bug-151 的跨模块变体访问判据）
const char* kLibEnum =
    "pub enum type Color = { Red, Green }\n";

// 依赖模块：record + Stringer 实现（bug-145 的同族 ①）
const char* kLibStringer =
    "pub type Pt = { x: int }\n"
    "pub fun (self Pt impl Stringer) to_string() -> string {\n"
    "    return \"Pt(\" + str(self.x) + \")\"\n"
    "}\n";

// 依赖模块：record + Comparable 实现（bug-145 的同族 ②）
const char* kLibComparable =
    "pub type Pt = { x: int }\n"
    "pub fun (self Pt impl Comparable<Pt>) cmp(other: Pt) -> int {\n"
    "    return self.x - other.x\n"
    "}\n";

// 依赖模块：**接口** + record + 该 record 的 impl（bug-147 遗留 缺陷 A 的三层）
//   注意接口方法不带 `fun` 关键字（READMEs/07 §66-68）。
const char* kLibIface =
    "pub interface Shape {\n"
    "    area() -> int\n"
    "}\n"
    "pub type Pt = { x: int }\n"
    "pub fun (self Pt impl Shape) area() -> int { return self.x }\n";

} // namespace

// ============================================================
// ① bug-147：非别名 import 的裸名函数调用必须带依赖模块的命名空间
// ============================================================
TEST(CodeGenCrossModule, NonAliasedImportFunctionGetsNamespace) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibFn);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "fun main(io: Io) {\n"
        "    let x = twice(3)\n"
        "    io.println(str(x))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::twice(3)"));
        EXPECT_FALSE(has(b->impl, "= twice(3)"));   // 裸名即坏 C++（'twice' was not declared）
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ② bug-147（红线）：别名 import 的产物**一个字节都不许变** —— `a::twice(...)`
//    （走既有 `alias.name` → `alias::name` 通路，不由本批的新逻辑接管）
// ============================================================
TEST(CodeGenCrossModule, AliasedImportFunctionUnchanged) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibFn);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let x = a.twice(3)\n"
        "    io.println(str(x))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "a::twice(3)"));
        EXPECT_FALSE(has(b->impl, "aura_mod_modA::twice(3)"));
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ③ bug-146（别名形态）：`a.C(7)` 曾生成 `a->C(7)`（对象访问）⇒ 必须是 `a::C_ctor(7)`
// ============================================================
TEST(CodeGenCrossModule, AliasedImportCtor) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibCtor);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let c: a.C = a.C(7)\n"
        "    io.println(\"v=\" + str(c.v))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "a::C_ctor(7)"));
        EXPECT_FALSE(has(b->impl, "a->C(7)"));
        // 类型标注同样要有归属（否则 `C c = …` 在 C++ 侧无此名）
        EXPECT_TRUE(has(b->impl, "a::C* "));
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ④ bug-146（非别名形态）：`C(7)` 曾报 `undefined function 'C'`
//    （Sema：ctor 信息被同名 TypeAlias 拒绝而丢失；CodeGen：构造名归属）
// ============================================================
TEST(CodeGenCrossModule, NonAliasedImportCtor) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibCtor);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "fun main(io: Io) {\n"
        "    let c: C = C(7)\n"
        "    io.println(\"v=\" + str(c.v))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());          // Sema 侧不再 undefined function
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::C_ctor(7)"));
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::C* "));
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑤ bug-145：跨模块 `impl Stringer` 可见 ⇒ `str(p)` 走适配器，而不是退化成
//     `string_of(p)`（默认重载落到 bool ⇒ 输出 "true"）
// ============================================================
TEST(CodeGenCrossModule, ImportedStringerImplVisible) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibStringer);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let p: a.Pt = { x = 7 }\n"
        "    io.println(\"str=\" + str(p))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        // 键归一的判据：适配器名 = safeName(canonicalName) + "Stringer"
        //   canonicalName 在导入侧是 `a::Pt`（Sema qualifyRecordTypes 产物）⇒ `a::PtStringer`
        EXPECT_TRUE(has(b->impl, "a::PtStringer::view("));
        // 退化形态的特征：`aura_rt::string_of(p)`（裸 record 指针）
        EXPECT_FALSE(has(b->impl, "aura_rt::string_of(p"));
        // 适配器由**声明 impl 的模块**生成（本单元不得重复定义）
        EXPECT_FALSE(has(b->header, "struct a::PtStringer"));
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑥ bug-147 遗留（函数值取值）：非别名 import 的函数名**作为值**被取用
//   bug-147 首版只修了 `genCallExpr` 的 callee 位置；`let f = twice` 是取值表达式
//   ⇒ 曾生成裸 `twice`（g++ `'twice' was not declared`）。
//   本用例断言**产物**：取值点必须带 `aura_mod_modA::` 前缀，且被 `fun` 标注时
//   走 CallableObj<sig>* 的 `__fnval_N` 包装（其 `__invoke` 转发到限定名）。
// ============================================================
TEST(CodeGenCrossModule, NonAliasedImportFunctionValue) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibFn);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "fun main(io: Io) {\n"
        "    let f = twice\n"                        // 取值（无标注）
        "    let g: fun(int) -> int = twice\n"       // 取值（fun 标注 ⇒ CallableObj 物化）
        "    io.println(str(f(3)) + str(g(4)))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        // 两处取值都必须经过 CallableObj 包装，且包装体内的转发带命名空间前缀
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::twice(a0)"));
        EXPECT_FALSE(has(b->impl, "= twice;"));          // 裸函数指针（修复前形态）
        EXPECT_FALSE(has(b->impl, "= aura_mod_modA::twice;"));  // 裸限定名（第 1 层修复后、第 2 层未修时的形态）
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑥b bug-149：**别名** import 的函数名作为值被取用（`let f = a.twice`）
//   修复前**两层**都缺：
//     · Sema `inferMemberAccess` 没有导入别名分支 ⇒ object 是 alias 占位符号
//       （`Variable` + `belongsToModule` + `ErrorSemType`，SemAnalyzer.cpp:404-411）
//       ⇒ 一路落到函数末尾静默 ErrorSemType ⇒ let 的 containsErrorElement 提交点
//       报出 bug-123 的**列表**兜底文案（`[int] = []`，与函数值无关）。
//     · 即使带标注绕过 Sema（标注提供期望类型），CodeGen 的
//       `genFnRefCallableObjValue` 只认 record 方法值 ⇒ 回退 `genMemberAccess`
//       ⇒ 生成 `a->twice`（坏 C++）。
//   本用例断言产物：必须走 `__fnval_N`（CallableObj 包装）且转发到 `a::twice()`。
// ============================================================
TEST(CodeGenCrossModule, AliasedImportFunctionValue) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibFn);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let f = a.twice\n"                       // 无标注：Sema 必须能推断出 FuncSemType
        "    let g: fun(int) -> int = a.twice\n"      // 带标注：CodeGen 必须包装成 CallableObj
        "    io.println(str(f(3)) + str(g(4)))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    // 诊断面回归：修复前的误导文案（bug-123 的列表兜底）不得再出现
    EXPECT_FALSE(diagMentions(diag, "cannot infer element type from initializer"));
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "a::twice(a0)"));     // 包装体转发到别名命名空间
        EXPECT_FALSE(has(b->impl, "a->twice"));        // 修复前的成员访问坏形态
        EXPECT_FALSE(has(b->impl, "= a::twice;"));     // 裸限定名（未包装成 CallableObj）
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑥c bug-149 诊断面：别名命名空间的**拼错成员**要给「模块无此导出符号」，
//   而不是漏到 let 的列表兜底文案（与调用形态 `a.nope()` 的文案同一句）。
// ============================================================
TEST(CodeGenCrossModule, AliasedImportMissingMemberDiagnostic) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibFn);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let f = a.nope\n"
        "    io.println(str(f(3)))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    (void)compileModuleGraph(entry, diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(diagMentions(diag, "module 'a' has no exported symbol 'nope'"));
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑥d bug-151：**别名** import 的 enum 变体访问必须限定成 `a::Color::Red`
//   修复前（Sema 通过、CodeGen 坏）：`a.Color.Red` ⇒ `a->Color->Red`（两处 `->` 都是
//   在命名空间/类型名上取成员）。Sema 侧此前也只认裸 Identifier 形态 ⇒ 变体标记未置位。
// ============================================================
TEST(CodeGenCrossModule, AliasedImportEnumVariantAccess) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibEnum);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let c: a.Color = a.Color.Red\n"
        "    io.println(str(c == a.Color.Red))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "a::Color::Red"));       // 修复后形态
        EXPECT_FALSE(has(b->impl, "a->Color"));           // 修复前坏形态
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑥e bug-151：**非别名** import 的 enum 变体访问必须限定成
//   `aura_mod_modA::Color::Red`（壳名是 record 级跨模块符号，裸 `Color::Red` 不可见）。
// ============================================================
TEST(CodeGenCrossModule, NonAliasedImportEnumVariantAccess) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibEnum);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "fun main(io: Io) {\n"
        "    let c: Color = Color.Red\n"
        "    io.println(str(c == Color.Red))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::Color::Red"));
        EXPECT_FALSE(has(b->impl, "= Color::Red"));       // 修复前：壳名未限定
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑥f bug-153：跨模块 record 的**方法作为值**必须走 kind3（`__mv_N` + cap_recv 槽）
//   修复前：`recordMethods_` 只登记本模块方法 ⇒ 判据 miss ⇒ 回退通用成员访问 ⇒
//   `CallableObj<int32_t>* m_raw = p.get()->get;`（g++：方法引用无法转 CallableObj）。
// ============================================================
TEST(CodeGenCrossModule, CrossModuleRecordMethodValue) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibCtorMethod);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let p = a.C(5)\n"
        "    let m = p.get\n"
        "    io.println(str(m()))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "__mv_"));          // kind3 包装类
        EXPECT_TRUE(has(b->impl, "cap_recv"));       // receiver 槽
        EXPECT_TRUE(has(b->impl, "a::C*"));          // recvCppType（recordCppName 产物）
        EXPECT_FALSE(has(b->impl, "get()->get"));    // 修复前坏形态
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑥g bug-155：**非别名** import 的构造函数作为值
//   修复前（Sema 通过、CodeGen 坏）：`CallableObj<C*, int32_t>*`（record 名未限定）
//   + 转发成 `C(a0)`（ctor 走了 kind1 具名函数转发，C++ 里没有这个函数）。
//   修复后：`CallableObj<aura_mod_modA::C*, int32_t>*` + `aura_mod_modA::C_ctor(a0)`。
// ============================================================
TEST(CodeGenCrossModule, NonAliasedImportCtorValue) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibCtor);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "fun main(io: Io) {\n"
        "    let k = C\n"
        "    let b = k(7)\n"
        "    io.println(str(b.v))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "CallableObj<aura_mod_modA::C*, int32_t>*"));
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::C_ctor(a0)"));   // kind2 `_ctor` 转发
        EXPECT_FALSE(has(b->impl, "CallableObj<C*, int32_t>*"));  // 修复前：裸名
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑥h bug-152：**别名** import 的构造函数作为值（`let k = a.C`）
//   修复前（**Sema 侧**，与 ⑥g 的 CodeGen 断点不同）：`types` 段先把 `a.C` 注册成
//   TypeAlias，ctors 段的 `importFuncSymbol("a.C")` 被 `defineGlobal` 以「不同种类」
//   拒绝 ⇒ 符号上 `ctorDeclared=false` ⇒ bug-149 的别名成员分支（只认 Function/Method）
//   不介入 ⇒ 静默 `ErrorSemType` ⇒ 报 bug-123 的**列表**兜底文案。
//   修复后：ctor 段改为合并进 `qualified(name)` 的 TypeAlias + 别名分支补「TypeAlias +
//   ctorDeclared ⇒ FuncSemType(ctor 签名)」⇒ kind2 `_ctor` 转发。
//   ⚠️ C++ 类型是 `a::C*`（alias 形态，impl 侧的 `namespace a = aura_mod_modA;` 可见）。
// ============================================================
TEST(CodeGenCrossModule, AliasedImportCtorValue) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibCtor);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let k = a.C\n"
        "    let b = k(7)\n"
        "    io.println(str(b.v))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    // 诊断面：修复前那条误导文案（列表兜底）不得再出现
    EXPECT_FALSE(diagMentions(diag, "cannot infer element type from initializer"));
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "CallableObj<a::C*, int32_t>*"));
        EXPECT_TRUE(has(b->impl, "a::C_ctor(a0)"));           // kind2 `_ctor` 转发
        EXPECT_FALSE(has(b->impl, "a->C_ctor"));              // 修复前的成员访问坏形态
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑥i bug-154：**内置模块**的成员作为值（`let f = m.sqrt`）
//   修复前：builtin 模块名/别名**不在符号表**（`importExports` 只管用户模块）⇒
//   `inferIdentifier("m")` 报 `undefined identifier 'm'` —— 模块明明导入了，纯误导。
//   修复后：Sema 物化 FuncSemType（唯一且全具体）+ CodeGen kind1 转发
//   `<模块/别名>::<member>`（与调用形态同一个 C++ 名）。
// ============================================================
TEST(CodeGenCrossModule, BuiltinModuleMemberAsValue) {
    auto dir = cmfTempDir();
    std::string entry = writeCmFile(dir, "modB.aura",
        "import math as m\n"
        "fun main(io: Io) {\n"
        "    let f = m.sqrt\n"
        "    io.println(str(f(9.0)))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    EXPECT_FALSE(diagMentions(diag, "undefined identifier"));
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "m::sqrt(a0)"));                    // kind1 转发（别名形态）
        EXPECT_TRUE(has(b->impl, "CallableObj<double, double>*"));   // Aura float → double
        EXPECT_FALSE(has(b->impl, "m->sqrt"));                       // 通用成员访问坏形态
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑥j bug-154 诊断面：builtin 模块的**拼错成员**要给模块级文案，
//   而不是 `undefined identifier '<别名>'`（那会让人以为模块没导入）。
// ============================================================
TEST(CodeGenCrossModule, BuiltinModuleMemberMissingDiagnostic) {
    auto dir = cmfTempDir();
    std::string entry = writeCmFile(dir, "modB.aura",
        "import math as m\n"
        "fun main(io: Io) {\n"
        "    let f = m.nope\n"
        "    io.println(str(f(9.0)))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    (void)compileModuleGraph(entry, diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(diagMentions(diag, "module 'math' has no exported symbol 'nope'"));
    std::filesystem::remove_all(dir);
}


// ============================================================
// ⑦ 同上（红线）：**局部变量遮蔽**同名导入函数时**不许**加前缀
//   判据二重：① 静态类型不是函数类型（int）⇒ 不命中归属查询。
//   （若只按名字判，`let twice = 5` 会被误加前缀 ⇒ 坏 C++。）
// ============================================================
TEST(CodeGenCrossModule, LocalVariableShadowingImportedFunction) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibFn);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "fun main(io: Io) {\n"
        "    let twice = 5\n"                     // 局部变量遮蔽导入函数 twice
        "    io.println(str(twice))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "int32_t twice = 5;"));       // 局部变量本体
        EXPECT_FALSE(has(b->impl, "aura_mod_modA::twice"));    // 遮蔽处绝不加前缀
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑧ bug-145（同族覆盖）：跨模块 `impl Comparable` ⇒ 比较运算符走适配器虚调用
// ============================================================
TEST(CodeGenCrossModule, ImportedComparableImplVisible) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibComparable);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let p1: a.Pt = { x = 1 }\n"
        "    let p2: a.Pt = { x = 3 }\n"
        "    io.println(\"lt=\" + str(p1 < p2))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "a::PtComparable::view("));
        EXPECT_FALSE(has(b->header, "struct a::PtComparable"));
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑨ bug-147 遗留（接口类型名·缺陷 A 的 L1+L3）：**非别名** import 的接口视图物化
//   L1 = `extractExports` 导出 Interface + `importExports` 按 `kind = Interface` 导入
//        （缺了它连 `let s: Shape` 都报 `undefined type 'Shape'`）；
//   L3 = record → 接口视图物化（`gcConstruct<依赖模块的适配器>` + `::view`）。
//   断言**产物**三件事：接口是值视图（不补 `*`）、适配器来自依赖模块命名空间、
//   走 record→view IIFE（而不是直接把 record 指针赋给视图）。
// ============================================================
// ============================================================
// ⑯ bug-158（2026-12-12）：非别名 import 的适配器名未限定
//   `str(a)` 把跨模块 record 装箱成 Stringer 视图，生成
//   `<Rec>Stringer::view(gcConstruct<<Rec>Stringer>(&<Rec>Stringer::desc(), …))`。
//   修前：非别名 import 时 canonicalName 就是裸 `A` ⇒ 裸 `AStringer`
//        ⇒ g++ 三处 `'AStringer' has not been declared`。
//   修后：record 部分过 `recordCppName` 单源（bug-155）⇒ `aura_mod_modA::AStringer`。
//   同模块 / 别名形态在该单源里原样返回 ⇒ 产物逐字节不变（产物 md5 22/22 为证）。
// ============================================================
TEST(CodeGenCrossModule, NonAliasedImportStrRecordAdapterQualified) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub type A = { v: int }\n"
        "pub fun (self A) A(v: int) { self.v = v }\n"
        "pub fun (self A impl Stringer) to_string() -> string {\n"
        "    return \"A(\" + str(self.v) + \")\"\n"
        "}\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "fun main(io: Io) {\n"
        "    let a = A(1)\n"
        "    io.println(str(a))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        // 适配器名三处（view / gcConstruct / desc）都必须带依赖模块命名空间
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::AStringer::view("));
        EXPECT_TRUE(has(b->impl, "gcConstruct<aura_mod_modA::AStringer>"));
        EXPECT_TRUE(has(b->impl, "&aura_mod_modA::AStringer::desc()"));
        // 反面：不许残留裸 `AStringer::`（修前的坏 C++ 形态）
        EXPECT_FALSE(has(b->impl, " AStringer::"));
        EXPECT_FALSE(has(b->impl, "<AStringer>"));
    }
    std::filesystem::remove_all(dir);
}

// ⑯b 别名形态对照：必须逐字是 `a::AStringer`（本批不得改动别名产物）
TEST(CodeGenCrossModule, AliasedImportStrRecordAdapterUnchanged) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub type A = { v: int }\n"
        "pub fun (self A) A(v: int) { self.v = v }\n"
        "pub fun (self A impl Stringer) to_string() -> string {\n"
        "    return \"A(\" + str(self.v) + \")\"\n"
        "}\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let x = a.A(1)\n"
        "    io.println(str(x))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "a::AStringer::view("));
        EXPECT_TRUE(has(b->impl, "gcConstruct<a::AStringer>"));
        EXPECT_FALSE(has(b->impl, "aura_mod_modA::AStringer::view("));
    }
    std::filesystem::remove_all(dir);
}

// ⑯c 非别名 import 的 record impl Iterator ⇒ `for-in` 的适配器名与 `_ar` 类型同样要限定
//   （StmtControl.cpp 的 `for` 生成点；修前生成裸 `Fib* _ar` + 裸 `FibIterator`）
TEST(CodeGenCrossModule, NonAliasedImportIteratorForInAdapterQualified) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub type Fib = { cur: int, lim: int }\n"
        "pub fun (self Fib) Fib(limit: int) { self.cur = 1\n    self.lim = limit }\n"
        "pub fun (self Fib impl Iterator<int>) next() -> Optional<int> {\n"
        "    if self.cur > self.lim { return none() }\n"
        "    let v = self.cur\n"
        "    self.cur = self.cur + 1\n"
        "    return some(v)\n"
        "}\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "fun main(io: Io) {\n"
        "    for x in Fib(3) {\n"
        "        io.println(str(x))\n"
        "    }\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::FibIterator::view("));
        EXPECT_TRUE(has(b->impl, "gcConstruct<aura_mod_modA::FibIterator>"));
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::Fib* _ar"));
        EXPECT_FALSE(has(b->impl, " Fib* _ar"));
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑰ bug-159（2026-12-12）：跨模块**函数的接口形参**从不装箱
//   `use_show(s: Show)` 在依赖模块里；调用 `use_show(a)` 时实参 record 必须装箱成
//   `<Rec><Iface>` 视图。修前：`fnInterfaceParams_` 只登记**本模块**函数（DeclFun 的 A 遍）
//   ⇒ 跨模块函数查表恒 miss ⇒ 生成裸实参 ⇒ g++ `could not convert 'A*' to 'Show'`。
//   修后：`ModuleExports::funcIfaceParams`（纯新增字段）经 `collectImportedFnIfaceParams`
//   并入 `fnInterfaceParams_`。
//   ⚠️ 别名形态（`a.use_show(x)`）实测**不走** `genCallExpr`（callee 是 MemberAccessExpr
//      ⇒ calleeName 为空），故它在 `ExprMethodCall.cpp` 的 isNs 分支另行从同一导出表取条目。
// ============================================================
TEST(CodeGenCrossModule, NonAliasedImportFuncIfaceParamBoxed) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub interface Show { show() -> string }\n"
        "pub type A = { v: int }\n"
        "pub fun (self A) A(v: int) { self.v = v }\n"
        "pub fun (self A impl Show) show() -> string { return \"A(\" + str(self.v) + \")\" }\n"
        "pub fun use_show(s: Show) -> string { return s.show() }\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "fun main(io: Io) {\n"
        "    let a = A(1)\n"
        "    io.println(use_show(a))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        // 实参 record → 依赖模块生成的接口视图适配器
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::AShow::view("));
        EXPECT_TRUE(has(b->impl, "gcConstruct<aura_mod_modA::AShow>"));
    }
    std::filesystem::remove_all(dir);
}

// ⑰b 别名形态：走 `ExprMethodCall.cpp` 的 isNs 链，数据源仍是同一导出表
TEST(CodeGenCrossModule, AliasedImportFuncIfaceParamBoxed) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub interface Show { show() -> string }\n"
        "pub type A = { v: int }\n"
        "pub fun (self A) A(v: int) { self.v = v }\n"
        "pub fun (self A impl Show) show() -> string { return \"A(\" + str(self.v) + \")\" }\n"
        "pub fun use_show(s: Show) -> string { return s.show() }\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let x = a.A(1)\n"
        "    io.println(a.use_show(x))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        // 别名形态走 genRecordToViewIIFE：适配器名用**依赖模块的真实命名空间**
        // （`importedRecordNs` 查 exports 得到 `aura_mod_modA`；`a::AShow` 与它等价，
        //  但产物逐字是前者 —— 实测确认，见 scripts/_tmp/t4f 产物）
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::AShow::view("));
        EXPECT_TRUE(has(b->impl, "gcConstruct<aura_mod_modA::AShow>"));
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑱ bug-160（2026-12-12）：跨模块**方法**的接口形参从不装箱（bug-159 的函数侧已修）
//   `lib` 的 `pub fun (self Box) give(s: Show)`，main 里 `b.give(a)` 修前生成裸实参
//   `_a0_0->give(_a0_1)` ⇒ g++ `cannot convert 'A*' to 'Show'`。
//   根因：`methodInterfaceParams_` 只登记本模块方法（DeclFun 的 regIface），
//   `extractExports` 从未导出方法侧接口形参表。
//   修后：`ModuleExports::methodIfaceParams`（纯新增）经 `collectImportedMethodIfaceParams`
//   并入 `methodInterfaceParams_`；消费面仍是 bug-159 建立的 `ifaceParams`（未推翻）。
//   键形态（打点实测）：跨模块 record 的**方法调用** `isNs=0`，`recvTypeKey` 非别名 = `Box`、
//   别名 = `lib::Box` ⇒ 键归一只在导入侧做一处（加 `<alias>::` 前缀）。
// ============================================================
TEST(CodeGenCrossModule, NonAliasedImportMethodIfaceParamBoxed) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub interface Show { show() -> string }\n"
        "pub type A = { v: int }\n"
        "pub fun (self A) A(v: int) { self.v = v }\n"
        "pub fun (self A impl Show) show() -> string { return \"A(\" + str(self.v) + \")\" }\n"
        "pub type Box = { w: int }\n"
        "pub fun (self Box) Box(w: int) { self.w = w }\n"
        "pub fun (self Box) give(s: Show) -> string { return s.show() }\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "fun main(io: Io) {\n"
        "    let b = Box(2)\n"
        "    let a = A(1)\n"
        "    io.println(b.give(a))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::AShow::view("));
        EXPECT_TRUE(has(b->impl, "gcConstruct<aura_mod_modA::AShow>"));
    }
    std::filesystem::remove_all(dir);
}

// ⑱b 别名形态：`recvTypeKey = lib::Box` ⇒ 导入侧按 `<alias>::` 前缀归一后命中
TEST(CodeGenCrossModule, AliasedImportMethodIfaceParamBoxed) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub interface Show { show() -> string }\n"
        "pub type A = { v: int }\n"
        "pub fun (self A) A(v: int) { self.v = v }\n"
        "pub fun (self A impl Show) show() -> string { return \"A(\" + str(self.v) + \")\" }\n"
        "pub type Box = { w: int }\n"
        "pub fun (self Box) Box(w: int) { self.w = w }\n"
        "pub fun (self Box) give(s: Show) -> string { return s.show() }\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as lib\n"
        "fun main(io: Io) {\n"
        "    let b = lib.Box(2)\n"
        "    let a = lib.A(1)\n"
        "    io.println(b.give(a))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        // 适配器名走 genRecordToViewIIFE 的真实命名空间（与 bug-159 别名形态同款）
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::AShow::view("));
        EXPECT_TRUE(has(b->impl, "gcConstruct<aura_mod_modA::AShow>"));
    }
    std::filesystem::remove_all(dir);
}

TEST(CodeGenCrossModule, NonAliasedImportInterfaceView) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibIface);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "fun main(io: Io) {\n"
        "    let p: Pt = { x = 7 }\n"
        "    let s: Shape = p\n"
        "    io.println(str(s.area()))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        // 接口是**值视图** ⇒ 不补 `*`（补了就是 `Shape* s = p.get()` 坏 C++）
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::Shape s_raw"));
        EXPECT_FALSE(has(b->impl, "aura_mod_modA::Shape* s"));
        // record→view 物化必须指向**依赖模块**生成的适配器
        EXPECT_TRUE(has(b->impl, "gcConstruct<aura_mod_modA::PtShape>"));
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::PtShape::view("));
        // 视图变量必须被 ViewRoot 包裹（self 跨 GC 保活）
        EXPECT_TRUE(has(b->impl, "aura_rt::ViewRoot<aura_mod_modA::Shape>"));
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑩ bug-148（缺陷 A 的 L2 + L3 别名形态）：`import ... as a` 下的接口视图
//   L2 = 接口**身份**限定不对称（`Assignability.cpp:327` 用 `iface->name` = `a.Shape`
//        去比 `ImplRec::iface` = `Shape`，永远不等 ⇒ 别名形态从未工作过）；
//   L3 = 别名形态的类型映射 `a::Shape` 同样不得补 `*`。
//   本用例同时锁住「别名形态真的能物化」——修复前这里报
//   `type mismatch: cannot assign '{ x: int }' to 'interface a.Shape'`。
// ============================================================
TEST(CodeGenCrossModule, AliasedImportInterfaceView) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibIface);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let p: a.Pt = { x = 7 }\n"
        "    let s: a.Shape = p\n"
        "    io.println(str(s.area()))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "a::Shape s_raw"));            // 别名形态的值视图
        EXPECT_FALSE(has(b->impl, "a::Shape* s"));             // 不得补 `*`
        EXPECT_TRUE(has(b->impl, "gcConstruct<aura_mod_modA::PtShape>"));
        EXPECT_TRUE(has(b->impl, "aura_rt::ViewRoot<a::Shape>"));
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑪ bug-148（红线：接口身份必须**精确**，不许退化成「剥前缀比较」）
//   本地接口 `Shape` 与导入接口 `a.Shape` 是**两个不同接口**：
//   把本地 Shape 视图赋给 `a.Shape` 形参必须仍报明确诊断（type mismatch），
//   绝不能被放行成 g++ 坏 C++（`a::Shape s = 本地 Shape`）。
//   ⚠️ 这条同时锁住 `hasIface` 的归一化口径：归一化只对「跨模块 impl 的裸接口名」
//      生效方向，不会把两个模块的同名接口混为一谈。
// ============================================================
TEST(CodeGenCrossModule, LocalIfaceNotConfusedWithImportedIface) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibIface);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "interface Shape {\n"
        "    area() -> int\n"
        "}\n"
        "type LPt = { x: int }\n"
        "fun (self LPt impl Shape) area() -> int { return self.x }\n"
        "fun mk() -> Shape {\n"
        "    let q: LPt = { x = 1 }\n"
        "    let s: Shape = q\n"
        "    return s\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    let s: a.Shape = mk()\n"        // 本地 Shape 视图 ≠ 导入 a.Shape
        "    io.println(str(s.area()))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    // 必须报明确诊断（而不是放行到 CodeGen）
    EXPECT_TRUE(diag.hasErrors());
    (void)units;
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑫ bug-148（红线：**record → 接口** 这条路径也必须精确）
//   本地 record `LPt` 只 impl **本地** `Shape`，却赋给**导入**的 `a.Shape` ⇒
//   必须报明确诊断。
//   ⚠️ 与 ⑪ 是**两条不同路径**：⑪ 是「接口视图 → 接口」（`Assignability.cpp:313`，
//      比两个 `InterfaceSemType::name`）；本条是「record → 接口」
//      （`Assignability.cpp:327` 的 `hasIface`）。只测 ⑪ 覆盖不到这里。
//   ⚠️ 这条正是「hasIface 无条件剥掉 iface 的 `.` 前缀」的致命场景：
//      `a.Shape` 剥成 `Shape`，与本模块 `ImplRec.iface == "Shape"` 撞车 ⇒ 误判
//      「LPt 已实现 a.Shape」⇒ Sema 放行，g++ 报
//      `conversion from 'aura_mod_modB::Shape' to 'aura_mod_modA::Shape'`（坏 C++）。
// ============================================================
TEST(CodeGenCrossModule, LocalRecordNotConfusedWithImportedInterface) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibIface);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "interface Shape {\n"
        "    area() -> int\n"
        "}\n"
        "type LPt = { x: int }\n"
        "fun (self LPt impl Shape) area() -> int { return self.x }\n"
        "fun main(io: Io) {\n"
        "    let q: LPt = { x = 7 }\n"
        "    let s: a.Shape = q\n"        // 只实现本地 Shape ⇒ 必须拒绝
        "    io.println(str(s.area()))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(diagMentions(diag, "type mismatch"));
    (void)units;
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑬ bug-148（同一红线的**反向**）：导入 record 赋给本模块同名接口
//   `a.Pt` 只 impl `a.Shape`，赋给本模块 `Shape` ⇒ 同样必须明确拒绝。
//   与 ⑫ 一起把 `hasIface` 的「模块段对齐」四格矩阵锁死：
//     本模块 rec → 本模块 iface（正例，见 mlocalview 探针 / 其它既有用例）
//     本模块 rec → 导入 iface   （⑫ 拒绝）
//     导入 rec   → 本模块 iface （⑬ 拒绝）
//     导入 rec   → 导入 iface   （⑩ `AliasedImportInterfaceView` 通过）
// ============================================================
TEST(CodeGenCrossModule, ImportedRecordNotConfusedWithLocalInterface) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibIface);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "interface Shape {\n"
        "    area() -> int\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    let p: a.Pt = { x = 7 }\n"
        "    let s: Shape = p\n"          // a.Pt 实现的是 a.Shape，不是本模块 Shape
        "    io.println(str(s.area()))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(diagMentions(diag, "type mismatch"));
    (void)units;
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑭ bug-148（矩阵第 1 格 · 正例）：本模块 record → 本模块接口
//   `hasIface` 的**主路径**（recKey 与 iface 的模块段都为空）：
//   模块段对齐的改动不许动它 —— 产物仍须是本模块适配器 `LPtShape::view`。
// ============================================================
TEST(CodeGenCrossModule, LocalRecordToLocalInterfaceUnaffected) {
    auto dir = cmfTempDir();
    std::string entry = writeCmFile(dir, "modB.aura",
        "interface Shape {\n"
        "    area() -> int\n"
        "}\n"
        "type LPt = { x: int }\n"
        "fun (self LPt impl Shape) area() -> int { return self.x }\n"
        "fun main(io: Io) {\n"
        "    let q: LPt = { x = 7 }\n"
        "    let s: Shape = q\n"
        "    io.println(str(s.area()))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "LPtShape::view("));
        EXPECT_TRUE(has(b->impl, "Shape s_raw"));
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ⑮ bug-156：`path.join` 的**字符串形参**必须包 `aura_rt::path::new_`
//   修复前：`path.join("x", "y")` ⇒ `path::join(GcString*, GcString*)`，
//   而 `runtime/builtin/path.h` 的 join 重载**首参恒为 `const Path&`**
//   ⇒ g++ `no matching function`。bug-38 的包装原来只服务 **Io 方法**，
//   `path.*` 是 builtin **模块**函数（走 `::` 通路）⇒ 从未覆盖。
//   判据：形参 Path + 实参 string ⇒ 包 `path::new_`；Path 实参**不得**再包一层
//   （双重包装会生成 `path::new_(p)` ⇒ 同样无匹配重载）。
// ============================================================
TEST(CodeGenCrossModule, PathJoinStringArgWrapped) {
    auto dir = cmfTempDir();
    std::string entry = writeCmFile(dir, "modB.aura",
        "import path\n"
        "fun main(io: Io) {\n"
        "    let p = path.new(\"/tmp\")\n"
        "    let a = path.join(\"x\", \"y\")\n"          // 字符串首参：必须包
        "    let b = path.join(p, \"docs\")\n"          // Path 首参：不得包
        "    io.println(a.to_string() + b.to_string())\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        // 字符串首参被包装 ⇒ 实参物化成 `_a0_0` 后是 `aura_rt::path::new_(intern_string("x"))`
        //（`path.new("/tmp")` 的产物是 `intern_string("/tmp")`，两者可区分）
        EXPECT_TRUE(has(b->impl, "aura_rt::path::new_(aura_rt::intern_string(\"x\"))"));
        // Path 实参不得再包一层
        EXPECT_FALSE(has(b->impl, "aura_rt::path::new_(p)"));
        EXPECT_FALSE(has(b->impl, "aura_rt::path::new_(p.get())"));
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-207：别名 import 的导入类型出现在**签名**时，header 里的 `a::Pt`
//   依赖 `namespace a = aura_mod_modA;` 在头文件内可见。
//   修复前别名只发到 impl（且排在 `#include "...h"` 之后）⇒ header 的
//   `int32_t use(a::Pt* p_raw);` 在 g++ 报 `'a' has not been declared`。
//   同时锁红线：非别名 import 的 header 不得冒出别名行（既有产物零漂移）。
// ============================================================
TEST(CodeGenCrossModule, AliasedImportSignatureAliasInHeader) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibIface);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun use(p: a.Pt) -> int { return p.x }\n"
        "fun main(io: Io) {\n"
        "    let p: a.Pt = { x = 3 }\n"
        "    io.println(str(use(p)))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        // 别名行在 header、在签名之前（header 里的 `a::Pt` 才能编译）
        const auto aliasPos = b->header.find("namespace a = aura_mod_modA;");
        const auto sigPos = b->header.find("a::Pt* p_raw");
        EXPECT_TRUE(aliasPos != std::string::npos);
        EXPECT_TRUE(sigPos != std::string::npos);
        if (aliasPos != std::string::npos && sigPos != std::string::npos)
            EXPECT_TRUE(aliasPos < sigPos);
        // 别名行在 include 块 + `#pragma once` 之后（不破坏头前缀断言）
        const auto pragmaPos = b->header.find("#pragma once");
        EXPECT_TRUE(pragmaPos != std::string::npos);
        if (pragmaPos != std::string::npos && aliasPos != std::string::npos)
            EXPECT_TRUE(pragmaPos < aliasPos);
    }
    std::filesystem::remove_all(dir);
}

TEST(CodeGenCrossModule, NonAliasedImportHeaderHasNoAliasLine) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibIface);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "fun use(p: Pt) -> int { return p.x }\n"
        "fun main(io: Io) {\n"
        "    let p: Pt = { x = 3 }\n"
        "    io.println(str(use(p)))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->header, "aura_mod_modA::Pt* p_raw"));
        EXPECT_FALSE(has(b->header, "namespace modA = "));
        EXPECT_FALSE(has(b->header, "namespace a = "));
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-213：内置模块函数实参传空列表字面量 `[]`
//   修前：内置模块函数分支只 `inferExpr(*arg)`（不传期望形参类型、不做实参校验）
//   ⇒ `reflect.call("", "missing", [])` 把 `[]` 推成 List<Error>，Sema 零诊断 →
//   CodeGen 报 `unresolved 'error_type' reached code generation`。
//   修后按注册形参 typeName（`[Any]`）解析期望类型传入 + 重载感知 isAssignable 校验
//   ⇒ 空列表从期望定型为 [Any]，编译通过（运行时才报 symbol not found，与 f1g 一致）。
// ============================================================
TEST(CodeGenCrossModule, BuiltinModuleFnEmptyListArgTyped) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(
        "import reflect\n"
        "fun main(io: Io) {\n"
        "    let r = reflect.call(\"\", \"missing\", [])\n"
        "}\n", diag);
    EXPECT_FALSE(diag.hasErrors());
    // 实参空列表已定型为 [Any]，不再有 error_type 占位泄漏进产物
    EXPECT_FALSE(has(unit.header + unit.impl, "error_type"));
    EXPECT_TRUE(has(unit.impl, "call("));
}

// ============================================================
// bug-209（批 G）：本地 record 实现**别名 import** 的接口 `impl lib.Shape`。
//   Parser 接受限定接口名 → Sema hasIface 按模块段对齐（只认显式 `impl lib.Shape`，
//   不把 `lib.Shape` 误当本模块同名 `Shape`）→ CodeGen 为导入接口生成本模块适配器
//   `LSqShape`（view 返回 `lib::Shape`），直调走 `LSqShape::areaImpl`。
// ============================================================
TEST(CodeGenCrossModule, AliasedImplInterfaceLocalRecord) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibIface);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as lib\n"
        "type LSq = { s: int }\n"
        "fun (self LSq impl lib.Shape) area() -> int { return self.s * self.s }\n"
        "fun main(io: Io) {\n"
        "    let sq: LSq = { s = 2 }\n"
        "    let xs: [lib.Shape] = [sq]\n"
        "    io.println(str(xs.len()))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->header, "struct LSqShape"));
        EXPECT_TRUE(has(b->header, "lib::Shape view("));
        EXPECT_TRUE(has(b->impl, "LSqShape::areaImpl("));
        EXPECT_FALSE(has(b->header, "aura_mod_modA::LSqShape"));
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-210（批 G）：跨模块 impl 方法**直调**必须发依赖模块适配器的 `methodImpl`
//   bug-171 单轨后方法体从 `struct Rec::method` 搬进模块 A 的 `Adapter::methodImpl`；
//   模块 B 的 `p.to_string()` 此前只查本模块 `recordMethodIface_` ⇒ 退化为
//   `p->to_string()`（成员只有声明）⇒ 链接 undefined。
//   修后：B 发 `aura_mod_modA::PtStringer::to_stringImpl(recv)`（适配器归 record 的模块）。
// ============================================================
TEST(CodeGenCrossModule, ImportedImplMethodDirectCallUsesModuleAdapter) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibStringer);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let p: a.Pt = { x = 7 }\n"
        "    io.println(p.to_string())\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::PtStringer::to_stringImpl("));
        EXPECT_FALSE(has(b->impl, "->to_string()"));
    }
    std::filesystem::remove_all(dir);
}

TEST(CodeGenCrossModule, NonAliasedImportedImplMethodDirectCallUsesModuleAdapter) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibStringer);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "fun main(io: Io) {\n"
        "    let p: Pt = { x = 7 }\n"
        "    io.println(p.to_string())\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::PtStringer::to_stringImpl("));
        EXPECT_FALSE(has(b->impl, "->to_string()"));
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// feature-24 批 5（A1–A6 / B6–B8）：跨模块事实消费端到端
//   端到端驱动与 test_codegen_b35_fixes.cpp 同模式：真 aurac.exe -S 生成 →
//   g++ 链接 build/runtime/libaura_rt.a → 真运行（cwd=仓库根以读 builtins）。
//   每例先经 compileModuleGraph 断言产物（内存生成），再 CLI 端到端验证可编译运行。
// ============================================================
namespace {

const std::string kCmfRepo = AURA_PROJECT_ROOT;

std::string cmfToSlash(std::string p) {
    for (char& c : p) if (c == '\\') c = '/';
    return p;
}

std::string cmfOutDir(const std::string& dir, const std::string& tag) {
    std::string outDir = cmfToSlash(dir + "/" + tag);
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);
    return outDir;
}

int cmfAurac(const std::string& entry, const std::string& outDir) {
    const std::string exe = kCmfRepo + "/build/aurac.exe";
    std::string cmd = "cd /d \"" + kCmfRepo + "\" && \"" + exe + "\" \"" + entry +
                      "\" --cpp \"" + outDir + "\" -S > \"" + outDir + "/gen.log\" 2>&1";
    return std::system(cmd.c_str());
}

std::string cmfCompileAndRun(const std::string& outDir, int& buildRc, int& runRc) {
    std::vector<std::string> cpps;
    std::error_code ec;
    for (const auto& ent : std::filesystem::directory_iterator(outDir, ec)) {
        if (!ent.is_regular_file()) continue;
        if (ent.path().extension() == ".cpp") cpps.push_back(cmfToSlash(ent.path().string()));
    }
    buildRc = -2;
    runRc = -1;
    if (cpps.empty()) return {};
    const std::string exe = outDir + "/prog.exe";
    std::string cmd = "g++ -std=gnu++20 -fcoroutines -O0 -w -I \"" + outDir +
                      "\"" + ::aura_test::auraTestPchInclude() + " -I \"" + kCmfRepo + "/runtime\"";
    for (const auto& c : cpps) cmd += " \"" + c + "\"";
    cmd += " \"" + kCmfRepo + "/build/runtime/libaura_rt.a\" -o \"" + exe + "\" 2>&1";
    buildRc = std::system(cmd.c_str());
    if (buildRc != 0) return {};
    cmd = "cd /d \"" + outDir + "\" && prog.exe > prog.out 2>&1";
    runRc = std::system(cmd.c_str());
    return Aura::readFile(outDir + "/prog.out");
}

} // namespace

// ============================================================
// A1：跨模块协程函数 / 方法 / 接口默认方法
//   旧版协程判定只查本地 `coroutineFunctions_`（跨模块函数/方法缺项）⇒ 产物缺
//   co_await，把 task<T> 直接赋给 int / 调用未等待 ⇒ g++ 编译错。
//   新版经 env_/summary 事实判定：产物含 co_await，真运行输出 libc/mc/dc/15。
// ============================================================
TEST(CodeGenCrossModule, CrossModuleCoroFnMethodIfaceDefaultRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub fun libCoro(io: Io) -> int {\n"
        "    io.println(\"libc\")\n"
        "    return 7\n"
        "}\n"
        "pub type LibR = { v: int }\n"
        "pub fun (self LibR) mCoro(io: Io) -> int {\n"
        "    io.println(\"mc\")\n"
        "    return self.v\n"
        "}\n"
        "pub interface LibIface {\n"
        "    tag() -> string\n"
        "    run(io: Io) -> int {\n"
        "        io.println(\"dc\")\n"
        "        return 3\n"
        "    }\n"
        "}\n"
        "pub type LibD = { z: int }\n"
        "pub fun (self LibD impl LibIface) tag() -> string { return \"D\" }\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let x = a.libCoro(io)\n"
        "    let r: a.LibR = { v = 5 }\n"
        "    let y = r.mCoro(io)\n"
        "    let d: a.LibD = { z = 1 }\n"
        "    let v: a.LibIface = d\n"
        "    let z = v.run(io)\n"
        "    io.println(str(x + y + z))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        // 产物形态实测：`co_await [&]() -> auto {` 包住调用体（co_await 前缀 + lambda 内 return）
        EXPECT_TRUE(has(b->impl, "co_await [&]() -> auto {"));
        EXPECT_TRUE(has(b->impl, "a::libCoro(_a0_0)"));
        EXPECT_TRUE(has(b->impl, "->mCoro(_a1_1)"));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "A1 g++ build failed; modB.cpp:\n"
                + Aura::readFile(outDir + "/modB.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "libc"));
            EXPECT_TRUE(has(output, "mc"));
            EXPECT_TRUE(has(output, "dc"));
            EXPECT_TRUE(has(output, "15"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// A2：跨模块 impl 方法值 `let f = p.to_string; f()`
//   旧版方法值物化查本地 `recordMethodIface_`/本地适配器表 ⇒ 无适配器名 ⇒ 链接失败。
//   新版用 MethodFact::implIface + env_.adapterRef(wantImpl=true)：产物发
//   `aura_mod_modA::PtStringer::to_stringImpl(__c->cap_recv)`，链接运行输出 Pt(7)。
// ============================================================
TEST(CodeGenCrossModule, CrossModuleImplMethodValueRuns) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura", kLibStringer);
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let p: a.Pt = { x = 7 }\n"
        "    let f = p.to_string\n"
        "    io.println(f())\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::PtStringer::to_stringImpl("));
        EXPECT_TRUE(has(b->impl, "__c->cap_recv"));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "A2 g++ build failed; modB.cpp:\n"
                + Aura::readFile(outDir + "/modB.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "Pt(7)"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// A3：跨模块方法 / 构造器默认参数 + 方法默认闭包
//   旧版默认参数取自过渡表 crossDefaults_（summary 派生缺失项/未按方法归一）⇒
//   产物调用少实参（`Pt_ctor(1)` / `add()`）⇒ g++ 编译错。
//   新版 env_.defaultsOfCtor/defaultsOfFunc/method 即时查询：`a::Pt_ctor(1, 4)`、
//   `add(_a0_1)`（=3）、`apply(_a1_1)`（默认闭包），运行输出 4,5,2。
// ============================================================
TEST(CodeGenCrossModule, CrossModuleMethodAndCtorDefaultsRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub type Pt = { x: int }\n"
        "pub fun (self Pt) Pt(x: int, y: int = 4) { self.x = x + y }\n"
        "pub fun (self Pt) add(k: int = 3) -> int { return self.x + k }\n"
        "pub fun (self Pt) apply(f: fun(int) -> int = fun(x: int) -> int { return x + 1 }) -> int {\n"
        "    return f(self.x)\n"
        "}\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let p: a.Pt = { x = 1 }\n"
        "    let q = p.add()\n"
        "    let r = a.Pt(1)\n"
        "    let w = p.apply()\n"
        "    io.println(str(q) + \",\" + str(r.x) + \",\" + str(w))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "a::Pt_ctor(1, 4)"));
        EXPECT_TRUE(has(b->impl, "->add("));
        EXPECT_TRUE(has(b->impl, "->apply("));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "A3 g++ build failed; modB.cpp:\n"
                + Aura::readFile(outDir + "/modB.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "4,5,2"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// A4/A5：非别名 import 的导入接口作形参 + 导入 record 传接口 + 本地 impl on 导入接口
//   旧版：接口形参装箱判据读本地表（缺导入接口）/适配器归属本地表（缺跨模块适配器）
//   ⇒ 产物 `BShow` 未声明、实参缺 view 转换 ⇒ g++ 编译错。
//   新版 env_.funcIfaceParams/methodIfaceParams + adapterRef：本地 B 适配器
//   `BShow::showImpl` 生成、`aura_mod_modA::AShow::view` 用于 A 传 Show，运行 A3,A3,L4。
// ============================================================
TEST(CodeGenCrossModule, CrossModuleLocalImplImportInterfaceRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub interface Show { show() -> string }\n"
        "pub type A = { v: int }\n"
        "pub type B = { w: int }\n"
        "pub fun (self A impl Show) show() -> string { return \"A\" + str(self.v) }\n"
        "pub fun use_show(s: Show) -> string { return s.show() }\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "fun (self B impl Show) show() -> string { return \"L\" + str(self.w) }\n"
        "fun localUse(s: Show) -> string { return s.show() }\n"
        "fun main(io: Io) {\n"
        "    let a: A = { v = 3 }\n"
        "    let b: B = { w = 4 }\n"
        "    io.println(use_show(a) + \",\" + localUse(a) + \",\" + b.show())\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "BShow::showImpl("));
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::AShow::view("));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "A4/A5 g++ build failed; modB.cpp:\n"
                + Aura::readFile(outDir + "/modB.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "A3,A3,L4"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// B7：别名 import 的值类型别名（函数别名）/ enum / interface
//   旧版 importedTypeCppName 的值/指针判定只按「声明名为 record」 ⇒ 函数别名
//   `lib.Mapper` 被当堆类型补 `*` ⇒ `lib::Mapper* m` 编译错（函数式别名是
//   CallableObj 值）。
//   新版按 TypeFact::kind（非 record ⇒ 值）：产物 `lib::Mapper m`，运行 5,Red。
// ============================================================
TEST(CodeGenCrossModule, CrossModuleAliasedValueTypeAliasRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub enum type Color = { Red, Green }\n"
        "pub type Mapper = fun(int) -> int\n"
        "pub interface Shape { area() -> int }\n"
        "pub type Pt = { x: int }\n"
        "pub fun (self Pt impl Shape) area() -> int { return self.x }\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as lib\n"
        "fun main(io: Io) {\n"
        "    let m: lib.Mapper = fun(x: int) -> int { return x + 1 }\n"
        "    let p: lib.Pt = { x = 5 }\n"
        "    let s: lib.Shape = p\n"
        "    let c: lib.Color = lib.Color.Red\n"
        "    io.println(str(s.area()) + \",\" + str(c))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "lib::Mapper m"));
        EXPECT_FALSE(has(b->impl, "lib::Mapper* m"));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "B7 g++ build failed; modB.cpp:\n"
                + Aura::readFile(outDir + "/modB.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "5,Red"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// B6：F 家族（返回泛型闭包的函数）事实来自 summary
//   `let g = lib.makeU()` 的 F 家族判据旧版查本地旧表（跨模块条目按裸名派生，
//   别名调用不命中）⇒ 产物缺 `__GcUClosure_*` 判据路径。
//   新版 env_.isGcUClosureReturning / isAliasRetTransparent 查 FuncFact::closureReturn。
//   ⚠️ 跨模块 F 家族头文件内 `auto makeU()` 非 inline 定义有既有 ODR 问题（批 4
//   基线同样存在，旧/新 aurac 链接都 `multiple definition`），故 B6 只断产物。
// ============================================================
TEST(CodeGenCrossModule, CrossModuleGcUClosureReturningProduct) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub fun makeU() -> fun(U) -> U {\n"
        "    return fun(x: U) -> U { return x }\n"
        "}\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as lib\n"
        "fun main(io: Io) {\n"
        "    let g = lib.makeU()\n"
        "    io.println(str(g(5)))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* a = unitOf(units, "modA");
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(a != nullptr);
    EXPECT_TRUE(b != nullptr);
    if (a) EXPECT_TRUE(has(a->header, "struct __GcUClosure_0"));
    if (b) EXPECT_TRUE(has(b->impl, "FrameSlot<decltype(g_raw)> g("));
    std::filesystem::remove_all(dir);
}

// ============================================================
// A6：导入 record / interface 作形参不产生伪模板
//   旧版 collectTParams 的已知类型判定只认本模块 registeredTypes_/interfaceNames_
//   + 内置类型（导入 record/interface 不在）⇒ 签名被当泛型形参补
//   `template<class A, class Show>`（伪模板）⇒ 调用点无法推导/编译错。
//   新版 env_.isKnownTypeName（summary 可见类型）⇒ header 无 template，签名合法，
//   运行输出 A。
// ============================================================
TEST(CodeGenCrossModule, CrossModuleImportedParamsNoPhantomTemplate) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub interface Show { show() -> string }\n"
        "pub type A = { v: int }\n"
        "pub fun (self A impl Show) show() -> string { return \"A\" }\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as lib\n"
        "fun idA(x: lib.A) -> lib.A { return x }\n"
        "fun idS(s: lib.Show) -> lib.Show { return s }\n"
        "fun main(io: Io) {\n"
        "    let a: lib.A = { v = 2 }\n"
        "    let a2 = idA(a)\n"
        "    let s: lib.Show = a\n"
        "    io.println(idS(s).show())\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->header, "lib::A* idA(lib::A* x_raw)"));
        EXPECT_TRUE(has(b->header, "lib::Show idS(lib::Show s_raw)"));
        EXPECT_FALSE(has(b->header, "template<"));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "A6 g++ build failed; modB.cpp:\n"
                + Aura::readFile(outDir + "/modB.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "A"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// B8：跨模块方法容器形参（`sum(xs: [int])`）
//   方法形参 C++ 类型改由 env_.methodParamCppTypes 从 MethodFact 的 typeAst 即时算
//   （拼写与声明逐字一致，不用 mapSemType 折叠）；旧版查跨模块旧表在别名
//   receiver 下不命中 ⇒ 缺形参类型/装箱错。产物 `int32_t Bag::sum(aura_rt::Array<int32_t>* xs_raw)`，
//   调用实参物化 `_a0_0->sum(_a0_1)`，运行输出 `4`。
// ============================================================
TEST(CodeGenCrossModule, CrossModuleMethodContainerParamTypeRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub type Bag = { total: int }\n"
        "pub fun (self Bag) sum(xs: [int]) -> int {\n"
        "    return self.total + xs.len()\n"
        "}\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as a\n"
        "fun main(io: Io) {\n"
        "    let b: a.Bag = { total = 1 }\n"
        "    io.println(str(b.sum([1, 2, 3])))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* a = unitOf(units, "modA");
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(a != nullptr);
    EXPECT_TRUE(b != nullptr);
    if (a) EXPECT_TRUE(has(a->impl, "int32_t Bag::sum(aura_rt::Array<int32_t>* xs_raw)"));
    if (b) EXPECT_TRUE(has(b->impl, "_a0_0->sum(_a0_1)"));
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "B8 g++ build failed; modB.cpp:\n"
                + Aura::readFile(outDir + "/modB.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "4"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// 批 11-FIX（探针 p5，A7/A8 闭环）：非别名 import + 本模块同名 record 遮蔽
//   修前：导入函数返回的 record canonicalName 为裸 `Pt`；importer 本地同名 `Pt` 遮蔽
//   ⇒ 方法查找命中本地类型（Sema E013）；即使放行，CodeGen 也把导入值当本地 `Pt*`。
//   修后：投影 canonicalName 带目标 nsName（`aura_mod_modA::Pt`）⇒ 本地/导入类型不混，
//   `pa.only_a()` 指向 modA 类型并通过 g++ 链接运行。
// ============================================================
TEST(CodeGenCrossModule, NonAliasedImportLocalSameNameRecordIdentityRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub type Pt = { a: int }\n"
        "pub fun (self Pt) only_a() -> int { return self.a }\n"
        "pub fun mk_a() -> Pt { return Pt { a = 9 } }\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "type Pt = { b: string }\n"
        "fun main(io: Io) {\n"
        "    let local: Pt = { b = \"x\" }\n"
        "    let pa = mk_a()\n"
        "    io.println(local.b + \",\" + str(pa.only_a()))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        // 导入值声明为 modA 类型、调 modA 的 mk_a 与 only_a；本地值仍是本地 `Pt`（互不混）
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::Pt* pa_raw = aura_mod_modA::mk_a();"));
        EXPECT_TRUE(has(b->impl, "Pt* local_raw = "));
        EXPECT_FALSE(has(b->impl, " Pt* pa_raw"));
        EXPECT_FALSE(has(b->impl, "aura_mod_modA::Pt* local_raw"));
        EXPECT_TRUE(has(b->impl, "->only_a()"));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "batch11-fix record g++ build failed; modB.cpp:\n"
                + Aura::readFile(outDir + "/modB.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "x,9"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// 批 11-FIX：非别名 import + 本模块同名 enum 遮蔽
//   declModule 同带目标 nsName（`aura_mod_modA`）⇒ 导入 enum 值的方法按 modA 身份查表；
//   本地 enum 自有方法/变体不受影响。产物：导入值用 `aura_mod_modA::mk_c()`，壳名各归其主。
// ============================================================
TEST(CodeGenCrossModule, NonAliasedImportLocalSameNameEnumIdentityRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub enum type Color = { Red = 1, Blue = 2 }\n"
        "pub fun (self Color) code() -> int { return self == Color.Red ? 1 : 2 }\n"
        "pub fun mk_c() -> Color { return Color.Red }\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "enum type Color = { Green = 3 }\n"
        "fun (self Color) local_code() -> int { return 3 }\n"
        "fun main(io: Io) {\n"
        "    let c = mk_c()\n"
        "    let r = c.code()\n"
        "    let lc = Color.Green\n"
        "    let r2 = lc.local_code()\n"
        "    io.println(str(r) + \",\" + str(r2))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "auto c = aura_mod_modA::mk_c();"));
        EXPECT_TRUE(has(b->impl, "c.code()"));
        EXPECT_TRUE(has(b->impl, "Color::Green"));
        EXPECT_TRUE(has(b->impl, "lc.local_code()"));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "batch11-fix enum g++ build failed; modB.cpp:\n"
                + Aura::readFile(outDir + "/modB.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "1,3"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// 批 11-FIX：非别名 import + 本模块同名 interface 遮蔽
//   导入 record Sq 传导入接口形参 use_shape（modA Shape）：适配器/视图用 modA 类型；
//   本地 interface Shape + 本地 Local impl 仍走本地壳 `LocalShape`。
// ============================================================
TEST(CodeGenCrossModule, NonAliasedImportLocalSameNameInterfaceIdentityRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub interface Shape { area() -> int }\n"
        "pub type Sq = { w: int }\n"
        "pub fun (self Sq impl Shape) area() -> int { return self.w * self.w }\n"
        "pub fun mk_sq() -> Sq { return Sq { w = 3 } }\n"
        "pub fun use_shape(s: Shape) -> int { return s.area() }\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\"\n"
        "interface Shape { label() -> string }\n"
        "type Local = { v: int }\n"
        "fun (self Local impl Shape) label() -> string { return \"L\" }\n"
        "fun main(io: Io) {\n"
        "    let s = mk_sq()\n"
        "    let l: Local = { v = 1 }\n"
        "    io.println(str(use_shape(s)) + \",\" + l.label())\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::Sq* s_raw = aura_mod_modA::mk_sq();"));
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::use_shape("));
        EXPECT_TRUE(has(b->impl, "aura_mod_modA::SqShape::view("));
        EXPECT_TRUE(has(b->header, "LocalShape"));
        EXPECT_TRUE(has(b->impl, "LocalShape::labelImpl("));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "batch11-fix interface g++ build failed; modB.cpp:\n"
                + Aura::readFile(outDir + "/modB.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "9,L"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-215 ①：同一 record 同时 impl 两个**裸名相同、模块不同**的别名导入接口
//   （`a.Shape` 与 `b.Shape`）。修前：适配器 C++ 名都按裸接口名拼成 `BoxShape`
//   ⇒ 只生成 1 个适配器、第二个 impl 的 view/方法缺失，g++ `conversion from
//   'aura_mod_a::Shape' to 'aura_mod_b::Shape'`。
//   修后：仅冲突时追加接口模块身份段（`BoxShape__aura_mod_a` / `BoxShape__aura_mod_b`），
//   两个适配器均生成且各自 view() 返回对应接口视图；视图赋值 + 视图调用 + record 直调
//   都指向正确适配器，编译链接运行输出 `7,B7` / `7:B7`。
// ============================================================
TEST(CodeGenCrossModule, AliasedDualSameNameInterfaceAdaptersRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub interface Shape { area() -> int }\n");
    writeCmFile(dir, "modB.aura",
        "pub interface Shape { kind() -> string }\n");
    std::string entry = writeCmFile(dir, "modC.aura",
        "import \"modA.aura\" as a\n"
        "import \"modB.aura\" as b\n"
        "type Box = { v: int }\n"
        "fun (self Box impl a.Shape) area() -> int { return self.v }\n"
        "fun (self Box impl b.Shape) kind() -> string { return \"B\" + str(self.v) }\n"
        "fun main(io: Io) {\n"
        "    let x: Box = { v = 7 }\n"
        "    let sa: a.Shape = x\n"
        "    let sb: b.Shape = x\n"
        "    io.println(str(sa.area()) + \",\" + sb.kind())\n"
        "    io.println(str(x.area()) + \":\" + x.kind())\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* c = unitOf(units, "modC");
    EXPECT_TRUE(c != nullptr);
    if (c) {
        // 两个适配器都生成且 C++ 名不同（消歧段 = 接口所属模块 nsName）
        EXPECT_TRUE(has(c->header, "struct BoxShape__aura_mod_modA"));
        EXPECT_TRUE(has(c->header, "struct BoxShape__aura_mod_modB"));
        // 各自 view() 返回对应接口视图类型
        EXPECT_TRUE(has(c->header, "a::Shape view("));
        EXPECT_TRUE(has(c->header, "b::Shape view("));
        // 两个 impl 方法定义各归各的适配器
        EXPECT_TRUE(has(c->impl, "BoxShape__aura_mod_modA::areaImpl("));
        EXPECT_TRUE(has(c->impl, "BoxShape__aura_mod_modB::kindImpl("));
        // 视图赋值 IIFE 指向各自适配器
        EXPECT_TRUE(has(c->impl, "gcConstruct<BoxShape__aura_mod_modA>"));
        EXPECT_TRUE(has(c->impl, "gcConstruct<BoxShape__aura_mod_modB>"));
        // record 直调（ExprMethodCall 的 impl 直调面）同样按身份选对适配器
        EXPECT_TRUE(has(c->impl, "return BoxShape__aura_mod_modA::areaImpl(_a"));
        EXPECT_TRUE(has(c->impl, "return BoxShape__aura_mod_modB::kindImpl(_a"));
        // 反面：冲突时不残留裸名适配器
        EXPECT_FALSE(has(c->header, "struct BoxShape "));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "bug215-a g++ build failed; modC.cpp:\n"
                + Aura::readFile(outDir + "/modC.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "7,B7"));
            EXPECT_TRUE(has(output, "7:B7"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-215 ① 同型变体（本地同名接口 + 别名导入同名接口）：
//   本地 `interface Shape` 与 `import "modA.aura" as a` 的 `a.Shape` 同裸名；
//   本地 record Box 同时 impl 两者 ⇒ 适配器名分别为 `BoxShape__aura_mod_modC`
//   （接口归属本模块）与 `BoxShape__aura_mod_modA`（导入模块）；本地接口走 AST 版
//   genIfaceAdapter、导入接口走 SemType 版，两者都在且互不覆盖。运行输出 `8,14`。
// ============================================================
TEST(CodeGenCrossModule, LocalAndAliasedSameNameInterfaceAdaptersRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub interface Shape { area() -> int }\n");
    std::string entry = writeCmFile(dir, "modC.aura",
        "import \"modA.aura\" as a\n"
        "interface Shape { tag() -> int }\n"
        "type Box = { v: int }\n"
        "fun (self Box impl Shape) tag() -> int { return self.v + 1 }\n"
        "fun (self Box impl a.Shape) area() -> int { return self.v * 2 }\n"
        "fun main(io: Io) {\n"
        "    let x: Box = { v = 7 }\n"
        "    let la: Shape = x\n"
        "    let ia: a.Shape = x\n"
        "    io.println(str(la.tag()) + \",\" + str(ia.area()))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* c = unitOf(units, "modC");
    EXPECT_TRUE(c != nullptr);
    if (c) {
        EXPECT_TRUE(has(c->header, "struct BoxShape__aura_mod_modC"));
        EXPECT_TRUE(has(c->header, "struct BoxShape__aura_mod_modA"));
        EXPECT_TRUE(has(c->header, "static Shape view("));
        EXPECT_TRUE(has(c->header, "a::Shape view("));
        EXPECT_TRUE(has(c->impl, "BoxShape__aura_mod_modC::tagImpl("));
        EXPECT_TRUE(has(c->impl, "BoxShape__aura_mod_modA::areaImpl("));
        EXPECT_TRUE(has(c->impl, "gcConstruct<BoxShape__aura_mod_modC>"));
        EXPECT_TRUE(has(c->impl, "gcConstruct<BoxShape__aura_mod_modA>"));
        EXPECT_FALSE(has(c->header, "struct BoxShape "));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "bug215-local-alias g++ build failed; modC.cpp:\n"
                + Aura::readFile(outDir + "/modC.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "8,14"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-215 ① 同型变体（非别名导入 + 别名导入同名接口）：
//   `import "modA.aura"`（非别名）与 `import "modB.aura" as b` 同导出 Shape；
//   record Box 同时 impl 两者 ⇒ 适配器 `BoxShape__aura_mod_modA` / `BoxShape__aura_mod_modB`。
//   同时锁住 TypeMap 的限定名基名修复：`let sb: b.Shape` 必须生成 `b::Shape`
//   （修前被非别名 import 的裸名归属翻译成 `b::aura_mod_modA::Shape` 坏 C++）。
//   运行输出 `7,K7`。
// ============================================================
TEST(CodeGenCrossModule, NonAliasedAndAliasedSameNameInterfaceAdaptersRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub interface Shape { area() -> int }\n");
    writeCmFile(dir, "modB.aura",
        "pub interface Shape { kind() -> string }\n");
    std::string entry = writeCmFile(dir, "modC.aura",
        "import \"modA.aura\"\n"
        "import \"modB.aura\" as b\n"
        "type Box = { v: int }\n"
        "fun (self Box impl Shape) area() -> int { return self.v }\n"
        "fun (self Box impl b.Shape) kind() -> string { return \"K\" + str(self.v) }\n"
        "fun main(io: Io) {\n"
        "    let x: Box = { v = 7 }\n"
        "    let sa: Shape = x\n"
        "    let sb: b.Shape = x\n"
        "    io.println(str(sa.area()) + \",\" + sb.kind())\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* c = unitOf(units, "modC");
    EXPECT_TRUE(c != nullptr);
    if (c) {
        EXPECT_TRUE(has(c->header, "struct BoxShape__aura_mod_modA"));
        EXPECT_TRUE(has(c->header, "struct BoxShape__aura_mod_modB"));
        EXPECT_TRUE(has(c->header, "aura_mod_modA::Shape view("));
        EXPECT_TRUE(has(c->header, "b::Shape view("));
        EXPECT_TRUE(has(c->impl, "BoxShape__aura_mod_modA::areaImpl("));
        EXPECT_TRUE(has(c->impl, "BoxShape__aura_mod_modB::kindImpl("));
        EXPECT_TRUE(has(c->impl, "gcConstruct<BoxShape__aura_mod_modA>"));
        EXPECT_TRUE(has(c->impl, "gcConstruct<BoxShape__aura_mod_modB>"));
        // 反面：限定名基名修复前的坏 C++ 形态不得出现
        EXPECT_FALSE(has(c->header + c->impl, "b::aura_mod_modA"));
        EXPECT_FALSE(has(c->header, "struct BoxShape "));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "bug215-plain-alias g++ build failed; modC.cpp:\n"
                + Aura::readFile(outDir + "/modC.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "7,K7"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-220（2026-12-20）：同名不同模块接口 + 同 TU 两个 where 泛型调用点
//   AdapterRef trait 的 needed/emitted 集合按**接口身份**（不再裸名），trait 名仅在
//   本 TU needed 中「同裸名接口身份 ≥2」时追加模块消歧段（`__<safeName(nsName)>`）。
//   alias + alias 场景：`a.Shape` 与 `b.Shape` 各一个身份 ⇒ trait 名为
//   `ShapeAdapterRef__aura_mod_modA` / `ShapeAdapterRef__aura_mod_modB`；
//   `f1` 调 `areaImpl`、`f2` 调 `kindImpl` 各归各的 trait，不再特化重定义。运行 `7,B7`。
// ============================================================
TEST(CodeGenCrossModule, AliasedDualSameNameInterfaceWhereTraitsRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub interface Shape { area() -> int }\n");
    writeCmFile(dir, "modB.aura",
        "pub interface Shape { kind() -> string }\n");
    std::string entry = writeCmFile(dir, "modC.aura",
        "import \"modA.aura\" as a\n"
        "import \"modB.aura\" as b\n"
        "type Box = { v: int }\n"
        "fun (self Box impl a.Shape) area() -> int { return self.v }\n"
        "fun (self Box impl b.Shape) kind() -> string { return \"B\" + str(self.v) }\n"
        "fun f1(v: <T>) -> int where { T impl a.Shape } { return v.area() }\n"
        "fun f2(v: <T>) -> string where { T impl b.Shape } { return v.kind() }\n"
        "fun main(io: Io) {\n"
        "    let x: Box = { v = 7 }\n"
        "    io.println(str(f1(x)) + \",\" + f2(x))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* c = unitOf(units, "modC");
    EXPECT_TRUE(c != nullptr);
    if (c) {
        // 两个 trait 主模板各按身份发一次、名字带各自模块消歧段
        EXPECT_TRUE(has(c->header, "struct ShapeAdapterRef__aura_mod_modA"));
        EXPECT_TRUE(has(c->header, "struct ShapeAdapterRef__aura_mod_modB"));
        // 各自调用点指向对应 trait
        EXPECT_TRUE(has(c->header, "ShapeAdapterRef__aura_mod_modA<T>::areaImpl"));
        EXPECT_TRUE(has(c->header, "ShapeAdapterRef__aura_mod_modB<T>::kindImpl"));
        // 反面：冲突时不得残留裸名 trait / 特化
        EXPECT_FALSE(has(c->header, "struct ShapeAdapterRef<"));
        EXPECT_FALSE(has(c->header, "template<class R> struct ShapeAdapterRef;"));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "bug220-alias-alias g++ build failed; modC.cpp:\n"
                + Aura::readFile(outDir + "/modC.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "7,B7"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-220 同型变体（本地接口 + 别名导入同名接口）：
//   本地 `Shape` 与 `a.Shape` 同裸名、两 where 调用点 ⇒ trait 名
//   `ShapeAdapterRef__aura_mod_modC`（本地身份）/ `ShapeAdapterRef__aura_mod_modA`；
//   本地接口走 AST 版适配器、导入接口走 SemType 版适配器，两边 trait 各归各。运行 `8,14`。
// ============================================================
TEST(CodeGenCrossModule, LocalAndAliasedSameNameInterfaceWhereTraitsRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub interface Shape { area() -> int }\n");
    std::string entry = writeCmFile(dir, "modC.aura",
        "import \"modA.aura\" as a\n"
        "interface Shape { tag() -> int }\n"
        "type Box = { v: int }\n"
        "fun (self Box impl Shape) tag() -> int { return self.v + 1 }\n"
        "fun (self Box impl a.Shape) area() -> int { return self.v * 2 }\n"
        "fun g1(v: <T>) -> int where { T impl Shape } { return v.tag() }\n"
        "fun g2(v: <T>) -> int where { T impl a.Shape } { return v.area() }\n"
        "fun main(io: Io) {\n"
        "    let x: Box = { v = 7 }\n"
        "    io.println(str(g1(x)) + \",\" + str(g2(x)))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* c = unitOf(units, "modC");
    EXPECT_TRUE(c != nullptr);
    if (c) {
        EXPECT_TRUE(has(c->header, "struct ShapeAdapterRef__aura_mod_modC"));
        EXPECT_TRUE(has(c->header, "struct ShapeAdapterRef__aura_mod_modA"));
        EXPECT_TRUE(has(c->header, "ShapeAdapterRef__aura_mod_modC<T>::tagImpl"));
        EXPECT_TRUE(has(c->header, "ShapeAdapterRef__aura_mod_modA<T>::areaImpl"));
        EXPECT_FALSE(has(c->header, "struct ShapeAdapterRef<"));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "bug220-local-alias g++ build failed; modC.cpp:\n"
                + Aura::readFile(outDir + "/modC.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "8,14"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-220 同型变体（非别名导入同名接口 + 别名导入同名接口）：
//   `import "modA.aura"`（非别名，裸名 Shape 身份经 import 声明序解析到 modA）与
//   `import "modB.aura" as b`（b.Shape）同裸名；两 where 调用点 ⇒ trait 名
//   `ShapeAdapterRef__aura_mod_modA` / `ShapeAdapterRef__aura_mod_modB`。运行 `7,K7`。
// ============================================================
TEST(CodeGenCrossModule, NonAliasedAndAliasedSameNameInterfaceWhereTraitsRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub interface Shape { area() -> int }\n");
    writeCmFile(dir, "modB.aura",
        "pub interface Shape { kind() -> string }\n");
    std::string entry = writeCmFile(dir, "modC.aura",
        "import \"modA.aura\"\n"
        "import \"modB.aura\" as b\n"
        "type Box = { v: int }\n"
        "fun (self Box impl Shape) area() -> int { return self.v }\n"
        "fun (self Box impl b.Shape) kind() -> string { return \"K\" + str(self.v) }\n"
        "fun f1(v: <T>) -> int where { T impl Shape } { return v.area() }\n"
        "fun f2(v: <T>) -> string where { T impl b.Shape } { return v.kind() }\n"
        "fun main(io: Io) {\n"
        "    let x: Box = { v = 7 }\n"
        "    io.println(str(f1(x)) + \",\" + f2(x))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* c = unitOf(units, "modC");
    EXPECT_TRUE(c != nullptr);
    if (c) {
        EXPECT_TRUE(has(c->header, "struct ShapeAdapterRef__aura_mod_modA"));
        EXPECT_TRUE(has(c->header, "struct ShapeAdapterRef__aura_mod_modB"));
        EXPECT_TRUE(has(c->header, "ShapeAdapterRef__aura_mod_modA<T>::areaImpl"));
        EXPECT_TRUE(has(c->header, "ShapeAdapterRef__aura_mod_modB<T>::kindImpl"));
        EXPECT_FALSE(has(c->header, "struct ShapeAdapterRef<"));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "bug220-plain-alias g++ build failed; modC.cpp:\n"
                + Aura::readFile(outDir + "/modC.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "7,K7"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-220 触发面变宽：`main_one` 形态——**只有一个 where 调用点**（`f1 @ a.Shape`），
//   但同一 record 还 impl 了另一同名接口 `b.Shape`。修前 needed/emitted 按裸名 ⇒ 两个
//   接口的 trait 特化都发射，`ShapeAdapterRef<Box*>` 重定义（build=1）。
//   修后：needed 按身份只收 a.Shape ⇒ 只发 a.Shape 的 trait 与 `ShapeAdapterRef<Box*>`
//   （无冲突，保持裸名）；b.Shape 的 impl 适配器仍生成、但不发 trait。运行 `7`。
// ============================================================
TEST(CodeGenCrossModule, SingleWhereWithOtherSameNameImplNoExtraTraitRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub interface Shape { area() -> int }\n");
    writeCmFile(dir, "modB.aura",
        "pub interface Shape { kind() -> string }\n");
    std::string entry = writeCmFile(dir, "modC.aura",
        "import \"modA.aura\" as a\n"
        "import \"modB.aura\" as b\n"
        "type Box = { v: int }\n"
        "fun (self Box impl a.Shape) area() -> int { return self.v }\n"
        "fun (self Box impl b.Shape) kind() -> string { return \"B\" + str(self.v) }\n"
        "fun f1(v: <T>) -> int where { T impl a.Shape } { return v.area() }\n"
        "fun main(io: Io) {\n"
        "    let x: Box = { v = 7 }\n"
        "    io.println(str(f1(x)))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* c = unitOf(units, "modC");
    EXPECT_TRUE(c != nullptr);
    if (c) {
        // 只有一个接口身份被 where 引用 ⇒ 无冲突，trait 名保持旧名 `ShapeAdapterRef`
        EXPECT_TRUE(has(c->header, "template<class R> struct ShapeAdapterRef;"));
        EXPECT_TRUE(has(c->header, "template<> struct ShapeAdapterRef<Box*>"));
        EXPECT_TRUE(has(c->header, "ShapeAdapterRef<T>::areaImpl"));
        // 反面：无消歧段；b.Shape 的 trait / 转发成员不得发射
        EXPECT_FALSE(has(c->header, "ShapeAdapterRef__"));
        EXPECT_FALSE(has(c->header, "ShapeAdapterRef<T>::kindImpl"));
        // b.Shape 的 impl 适配器本身仍要存在（Box 确实 impl 了它）
        EXPECT_TRUE(has(c->header, "struct BoxShape__aura_mod_modB"));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "bug220-single-where g++ build failed; modC.cpp:\n"
                + Aura::readFile(outDir + "/modC.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "7"));
            EXPECT_FALSE(has(output, "B7"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-219（2026-12-20）：Callable 目标 + 函数形态引用（本地全位置）
//   Sema 传播：目标 Callable 时 `MemberAccessExpr` 保留自身 FuncSemType（同 Identifier/FunExpr
//   豁免）；CodeGen `genErasedInitValue` 的形态识别统一走 `fillFnRefSpec`（与
//   `genFnRefCallableObjValue` 共用）。修前 `let c: Callable = p.to_string` 生成
//   `CallableErased* c_raw = p.get()->to_string;` 坏 C++；修后走方法值 kind3 → kind0 包装。
//   本测试覆盖：方法值 let / 返回 int 方法值 / 具名函数 / Callable 值拷贝透传 /
//   [Callable] 列表元素 / 返回位 / 实参位 / 赋值位。
// ============================================================
TEST(CodeGenCrossModule, CallableTargetLocalFnRefsRun) {
    auto dir = cmfTempDir();
    // CLI 多文件模式判据（入口含用户模块 import）；本测试形态本身全在本地入口模块
    writeCmFile(dir, "modUtil.aura", "pub fun noop(x: int) -> int { return x }\n");
    std::string entry = writeCmFile(dir, "modA.aura",
        "import \"modUtil.aura\"\n"
        "type Pair = { x: int }\n"
        "fun (self Pair) to_string() -> string { return \"Pair(\" + str(self.x) + \")\" }\n"
        "fun (self Pair) val() -> int { return self.x }\n"
        "fun inc(x: int) -> int { return x + 1 }\n"
        "fun take(c: Callable) -> string { return c() }\n"
        "fun make(p: Pair) -> Callable { return p.to_string }\n"
        "fun main(io: Io) {\n"
        "    let p: Pair = { x = 4 }\n"
        "    let c: Callable = p.to_string\n"
        "    let v: Callable = p.val\n"
        "    let f: Callable = inc\n"
        "    let cp: Callable = c\n"
        "    let l: [Callable] = [p.to_string]\n"
        "    let r: Callable = make(p)\n"
        "    io.println(c())\n"
        "    io.println(\"v=\" + str(v()))\n"
        "    io.println(\"f=\" + str(f(1)))\n"
        "    io.println(cp())\n"
        "    io.println(take(p.to_string))\n"
        "    io.println(l[0]())\n"
        "    io.println(r())\n"
        "    c = p.to_string\n"
        "    io.println(c())\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* c = unitOf(units, "modA");
    EXPECT_TRUE(c != nullptr);
    if (c) {
        // 方法值包装（kind3 派生 __mv_*）→ 经 kind0 erased 包装；不得出现裸成员引用
        EXPECT_TRUE(has(c->impl, "CallableErased* c_raw"));
        EXPECT_FALSE(has(c->impl, "c_raw = p.get()->to_string;"));
        EXPECT_FALSE(has(c->impl, "= p.get()->val;"));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "bug219-local-callable g++ build failed; modA.cpp:\n"
                + Aura::readFile(outDir + "/modA.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            // c() / cp() / take() / l[0]() / r() / 再赋值后 c() 均为 Pair(4)；v()=4；f(1)=2
            std::size_t pairCount = 0;
            for (std::size_t pos = output.find("Pair(4)"); pos != std::string::npos;
                 pos = output.find("Pair(4)", pos + 7))
                ++pairCount;
            EXPECT_EQ(pairCount, 6u);
            EXPECT_TRUE(has(output, "v=4"));
            EXPECT_TRUE(has(output, "f=2"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-219 跨模块（别名）形态：别名模块函数 let / 实参位 / 返回位 / 赋值位 / [Callable] 列表；
//   以及跨模块 impl 方法值作 Callable 目标（`p.to_string` 来自依赖模块的 Stringer impl，
//   与 bug-216 主探针同形，期望 `Pair(4)`）。
// ============================================================
TEST(CodeGenCrossModule, CallableTargetAliasedCrossModuleFnRefsRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub fun inc(x: int) -> int { return x + 7 }\n"
        "pub type Pair = { x: int }\n"
        "pub fun (self Pair impl Stringer) to_string() -> string {\n"
        "    return \"Pair(\" + str(self.x) + \")\"\n"
        "}\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as lib\n"
        "fun take(c: Callable) -> int { return c(1) }\n"
        "fun ret() -> Callable { return lib.inc }\n"
        "fun main(io: Io) {\n"
        "    let p: lib.Pair = { x = 4 }\n"
        "    let m: Callable = p.to_string\n"
        "    io.println(m())\n"
        "    let f: Callable = lib.inc\n"
        "    io.println(str(f(1)))\n"
        "    io.println(str(take(lib.inc)))\n"
        "    let l: [Callable] = [lib.inc]\n"
        "    io.println(\"list-ok\")\n"
        "    let r: Callable = ret()\n"
        "    io.println(\"ret-ok\")\n"
        "    let a: Callable = lib.inc\n"
        "    a = lib.inc\n"
        "    io.println(str(a(1)))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* b = unitOf(units, "modB");
    EXPECT_TRUE(b != nullptr);
    if (b) {
        // 别名模块函数值不得生成裸 `lib->inc`
        EXPECT_FALSE(has(b->impl, "lib->inc"));
        // 返回位（ret 的 return lib.inc）与 let 位都必须已包装为 CallableErased 值
        EXPECT_TRUE(has(b->impl, "CallableErased* m_raw"));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "bug219-alias-callable g++ build failed; modB.cpp:\n"
                + Aura::readFile(outDir + "/modB.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "Pair(4)"));
            EXPECT_TRUE(has(output, "8"));
            EXPECT_TRUE(has(output, "list-ok"));
            EXPECT_TRUE(has(output, "ret-ok"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-219 跨模块（非别名）+ 内置模块成员 + 构造器值：
//   · 非别名导入方法值 / 具名函数作 Callable 目标（`let m: Callable = p.to_string` /
//     `let f: Callable = inc`）；
//   · 内置模块成员 `let sq: Callable = math.sqrt`（kind1 转发 `math::sqrt`，不得 `math->sqrt`）；
//   · 构造器值：别名导入 `lib.Box`（显式 ctor）与本地 `Local`（显式 ctor）→ kind2 `_ctor` 转发。
// ============================================================
TEST(CodeGenCrossModule, CallableTargetNonAliasedBuiltinAndCtorRefsRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub fun inc(x: int) -> int { return x + 7 }\n"
        "pub type Pair = { x: int }\n"
        "pub fun (self Pair) to_string() -> string {\n"
        "    return \"Pair(\" + str(self.x) + \")\"\n"
        "}\n");
    writeCmFile(dir, "modB.aura",
        "pub type Box = { v: int }\n"
        "pub fun (self Box) Box(v: int) { self.v = v }\n");
    std::string entry = writeCmFile(dir, "modC.aura",
        "import \"modA.aura\"\n"
        "import \"modB.aura\" as lib\n"
        "import math\n"
        "type Local = { v: int }\n"
        "fun (self Local) Local(v: int) { self.v = v }\n"
        "fun main(io: Io) {\n"
        "    let p: Pair = { x = 4 }\n"
        "    let m: Callable = p.to_string\n"
        "    io.println(m())\n"
        "    let f: Callable = inc\n"
        "    io.println(str(f(1)))\n"
        "    let sq: Callable = math.sqrt\n"
        "    io.println(str(sq(4.0)))\n"
        "    let cb: Callable = lib.Box\n"
        "    let b = cb(5)\n"
        "    io.println(str(b.v))\n"
        "    let cl: Callable = Local\n"
        "    let q = cl(7)\n"
        "    io.println(str(q.v))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const Aura::CompileUnit* c = unitOf(units, "modC");
    EXPECT_TRUE(c != nullptr);
    if (c) {
        EXPECT_FALSE(has(c->impl, "math->sqrt"));
        EXPECT_FALSE(has(c->impl, "lib->Box"));
        EXPECT_FALSE(has(c->impl, "->to_string;"));
        EXPECT_TRUE(has(c->impl, "math::sqrt"));
    }
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "bug219-builtin-ctor g++ build failed; modC.cpp:\n"
                + Aura::readFile(outDir + "/modC.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "Pair(4)"));
            EXPECT_TRUE(has(output, "8"));
            EXPECT_TRUE(has(output, "2"));
            EXPECT_TRUE(has(output, "5"));
            EXPECT_TRUE(has(output, "7"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-219 裁定 (a)（2026-12-20）：别名导入的**非构造器类型名作值**
//   `let c: Callable = lib.Pair`（Pair 为无显式 ctor 的字段 record）此前静默放行
//   （inferMemberAccess 别名分支返回 ErrorSemType）⇒ CodeGen 生成 `lib->Pair` 坏 C++。
//   修法：Sema 别名成员作值分支对 `TypeAlias && !ctorDeclared` 报与本地 inferIdentifier
//   同款诊断 `cannot use type 'Pair' as a value`，编译失败且不落 CodeGen。
//   （别名 enum 变体 `lib.Color.Red` 的外层 `lib.Color` 在 inferMemberAccess 开头
//    variantEnum 分支已被拦截，不经过本分支——由既有 AliasedImportEnumVariantAccess 回归。）
// ============================================================
TEST(CodeGenCrossModule, AliasedNonCtorTypeNameAsValueDiagnosed) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modA.aura",
        "pub fun inc(x: int) -> int { return x + 7 }\n"
        "pub type Pair = { x: int }\n");
    std::string entry = writeCmFile(dir, "modB.aura",
        "import \"modA.aura\" as lib\n"
        "fun main(io: Io) {\n"
        "    let c: Callable = lib.Pair\n"
        "    io.println(\"ok\")\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    (void)units;
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(diagMentions(diag, "cannot use type 'Pair' as a value"));
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_TRUE(genRc != 0);
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-219 追加形态 ①（2026-12-20）：Callable **record 字段位**（`Holder { cb = p.to_string }`
//   / 泛型字段 `Hold<Callable> { cb = p.to_string }` / const 位）。
//   共用 `CgTypeSystem::genRecordFieldValue`：字段目标 C++ 类型实例化后为
//   `aura_rt::CallableErased*` ⇒ 字段值走 genErasedInitValue。修前字段值 genExpr ⇒
//   `h.get()->cb = _fv_1_cb;`（CallableObj* → CallableErased*）坏 C++。
// ============================================================
TEST(CodeGenCrossModule, CallableTargetRecordAndGenericFieldsRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modUtil.aura", "pub fun noop(x: int) -> int { return x }\n");
    std::string entry = writeCmFile(dir, "modA.aura",
        "import \"modUtil.aura\"\n"
        "type Pair = { x: int }\n"
        "fun (self Pair) to_string() -> string { return \"Pair(\" + str(self.x) + \")\" }\n"
        "type Holder = { cb: Callable }\n"
        "type Hold<T> = { cb: T }\n"
        "fun inc(x: int) -> int { return x + 1 }\n"
        "fun main(io: Io) {\n"
        "    let p: Pair = { x = 4 }\n"
        "    let h: Holder = { cb = p.to_string }\n"
        "    let hc: Callable = h.cb\n"
        "    io.println(hc())\n"
        "    const c: Callable = p.to_string\n"
        "    io.println(c())\n"
        "    const f: Callable = inc\n"
        "    io.println(\"f=\" + str(f(1)))\n"
        "    let g: Hold<Callable> = { cb = p.to_string }\n"
        "    let gc: Callable = g.cb\n"
        "    io.println(gc())\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "bug219-record-field g++ build failed; modA.cpp:\n"
                + Aura::readFile(outDir + "/modA.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            std::size_t pairCount = 0;
            for (std::size_t pos = output.find("Pair(4)"); pos != std::string::npos;
                 pos = output.find("Pair(4)", pos + 7))
                ++pairCount;
            EXPECT_EQ(pairCount, 3u);
            EXPECT_TRUE(has(output, "f=2"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-219 追加形态 ②：**多值返回元组** `fun mk(...) -> (Callable, Callable) { return a, b }`
//   `return a, b` 走 StmtControl 的 RecordExpr 快路径 → genRecordFieldValue(fieldRs=声明返回
//   类型)：字段目标 CallableErased* ⇒ 字段值走 genErasedInitValue。修前
//   `_raw->_0 = _fv_0__0;`（CallableObj* → CallableErased*）坏 C++。返回 `Pair(4)` / `n=9`。
// ============================================================
TEST(CodeGenCrossModule, CallableTargetTupleReturnRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modUtil.aura", "pub fun noop(x: int) -> int { return x }\n");
    std::string entry = writeCmFile(dir, "modA.aura",
        "import \"modUtil.aura\"\n"
        "type Pair = { x: int }\n"
        "fun (self Pair) to_string() -> string { return \"Pair(\" + str(self.x) + \")\" }\n"
        "fun (self Pair) val() -> int { return self.x }\n"
        "fun mk(p: Pair, q: Pair) -> (Callable, Callable) { return p.to_string, q.val }\n"
        "fun takeStr(c: Callable) -> string { return c() }\n"
        "fun takeInt(c: Callable) -> int { return c() }\n"
        "fun main(io: Io) {\n"
        "    let p: Pair = { x = 4 }\n"
        "    let q: Pair = { x = 9 }\n"
        "    let c, d = mk(p, q)\n"
        "    io.println(takeStr(c))\n"
        "    io.println(\"n=\" + str(takeInt(d)))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "bug219-tuple-return g++ build failed; modA.cpp:\n"
                + Aura::readFile(outDir + "/modA.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "Pair(4)"));
            EXPECT_TRUE(has(output, "n=9"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-219 追加形态 ③：**Optional<Callable> 元素位**（`some(p.to_string)` / 隐式装箱
//   `let o: Optional<Callable> = p.to_string` / 返回·实参位 some）——`genOptionalBoxIIFE`
//   else 分支：elemCpp == CallableErased* ⇒ 值走 genErasedInitValue。修前
//   `make_optional<CallableErased*>(_ox0)`（CallableObj*）坏 C++。
// ============================================================
TEST(CodeGenCrossModule, CallableTargetOptionalElementRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modUtil.aura", "pub fun noop(x: int) -> int { return x }\n");
    std::string entry = writeCmFile(dir, "modA.aura",
        "import \"modUtil.aura\"\n"
        "type Pair = { x: int }\n"
        "fun (self Pair) to_string() -> string { return \"Pair(\" + str(self.x) + \")\" }\n"
        "fun mk(p: Pair) -> Optional<Callable> { return some(p.to_string) }\n"
        "fun take(o: Optional<Callable>) -> string { return \"ok\" }\n"
        "fun main(io: Io) {\n"
        "    let p: Pair = { x = 4 }\n"
        "    let o: Optional<Callable> = some(p.to_string)\n"
        "    io.println(\"some-ok\")\n"
        "    let oi: Optional<Callable> = p.to_string\n"
        "    io.println(\"implicit-ok\")\n"
        "    let back = mk(p)\n"
        "    io.println(take(back))\n"
        "    io.println(take(some(p.to_string)))\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "bug219-opt-callable g++ build failed; modA.cpp:\n"
                + Aura::readFile(outDir + "/modA.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(has(output, "some-ok"));
            EXPECT_TRUE(has(output, "implicit-ok"));
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-219 追加形态 ④：**三元**——标注 Callable（`let c: Callable = flag ? a : b`；
//   genConditionalExpr 目标 CallableSemType 逐支 genErasedInitValue）与无标注函数值三元
//   （`let u = flag ? a : b` ⇒ FuncSemType：两支经 genFnRefCallableObjValue 包装为
//   CallableObj 值 + StmtLet 的 initIsConditionalFnValue 静态类型根化/登记，u() 走 invoke）。
//   修前三元两支各 genExpr ⇒ CallableObj* 三元赋 CallableErased* / auto 变量调用不是函数。
// ============================================================
TEST(CodeGenCrossModule, CallableTargetTernaryRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modUtil.aura", "pub fun noop(x: int) -> int { return x }\n");
    std::string entry = writeCmFile(dir, "modA.aura",
        "import \"modUtil.aura\"\n"
        "type Pair = { x: int }\n"
        "fun (self Pair) to_string() -> string { return \"Pair(\" + str(self.x) + \")\" }\n"
        "fun main(io: Io) {\n"
        "    let p: Pair = { x = 4 }\n"
        "    let flag = true\n"
        "    let c: Callable = flag ? p.to_string : p.to_string\n"
        "    io.println(c())\n"
        "    let u = flag ? p.to_string : p.to_string\n"
        "    io.println(u())\n"
        "    const k = flag ? p.to_string : p.to_string\n"
        "    io.println(k())\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "bug219-ternary g++ build failed; modA.cpp:\n"
                + Aura::readFile(outDir + "/modA.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            std::size_t pairCount = 0;
            for (std::size_t pos = output.find("Pair(4)"); pos != std::string::npos;
                 pos = output.find("Pair(4)", pos + 7))
                ++pairCount;
            EXPECT_EQ(pairCount, 3u);
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// bug-219 追加形态 ⑤：**spawn 显式 Callable 实参位**——协程块 `sync { spawn (c: Callable) {
//   ... }(p.to_string) }`（genSpawnStmt 的 genGcRootedArgs 前）与 sync thread 块
//   `sync thread(max = 1) { spawn (io: Io, c: Callable) { ... }(io, p.to_string) }`
//   （genSpawnAsThread 的 init-capture）。两处形参 C++ 为 CallableErased* ⇒ 实参先走
//   genErasedInitValue 包装（与 ExprCall 的 Callable 实参位同源）。
// ============================================================
TEST(CodeGenCrossModule, CallableTargetSpawnArgRun) {
    auto dir = cmfTempDir();
    writeCmFile(dir, "modUtil.aura", "pub fun noop(x: int) -> int { return x }\n");
    std::string entry = writeCmFile(dir, "modA.aura",
        "import \"modUtil.aura\"\n"
        "type Pair = { x: int }\n"
        "fun (self Pair) to_string() -> string { return \"Pair(\" + str(self.x) + \")\" }\n"
        "fun main(io: Io) {\n"
        "    let p: Pair = { x = 4 }\n"
        "    sync {\n"
        "        spawn (c: Callable) {\n"
        "            io.println(c())\n"
        "        }(p.to_string)\n"
        "    }\n"
        "    io.println(\"done\")\n"
        "    sync thread(max = 1) {\n"
        "        spawn (io: Io, c: Callable) {\n"
        "            io.println(c())\n"
        "        }(io, p.to_string)\n"
        "    }\n"
        "    io.println(\"done2\")\n"
        "}\n");
    Aura::DiagnosticEngine diag;
    auto units = compileModuleGraph(entry, diag);
    EXPECT_FALSE(diag.hasErrors());
    const std::string outDir = cmfOutDir(dir, "cli");
    const int genRc = cmfAurac(entry, outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc == 0) {
        int buildRc = -1, runRc = -1;
        const std::string output = cmfCompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, "bug219-spawn-arg g++ build failed; modA.cpp:\n"
                + Aura::readFile(outDir + "/modA.aura.cpp"));
        } else {
            EXPECT_EQ(runRc, 0);
            std::size_t pairCount = 0;
            for (std::size_t pos = output.find("Pair(4)"); pos != std::string::npos;
                 pos = output.find("Pair(4)", pos + 7))
                ++pairCount;
            EXPECT_EQ(pairCount, 2u);
            EXPECT_TRUE(has(output, "done"));
            EXPECT_TRUE(has(output, "done2"));
        }
    }
    std::filesystem::remove_all(dir);
}
