// ============================================================
// test_codegen_cross_module_family.cpp — 跨模块缺陷族 145 / 146 / 147
//
// 背景：三个缺陷是**同一条断掉的管道**的三个下游后果 ——
//   Sema 早就把依赖模块的元信息装进 `ModuleExports`（types / funcs / ctors /
//   impls / …），但 `CodeGenImport` 只带 path/alias/modName/nsName/artifactKey，
//   CodeGen 拿不到符号表。本批给 `CodeGenImport::exports` 加了**只读指针**并在
//   构造点填充 ⇒ 三个修复点都读它：
//     · bug-147 非别名 import 的符号归属（裸名 `twice(3)` → `aura_mod_x::twice(3)`）
//     · bug-146 跨模块构造（别名 `a.C(7)` → `a::C_ctor(7)`；非别名同理）
//     · bug-145 跨模块显式 impl 可见（`str(p)` 走 Stringer 适配器而不是 `string_of`）
//
// 机制说明（与 test_codegen_enum_import.cpp 同口径，逐字对齐 src/main.cpp 的
// `runCgModule`）：本文件自带最小多文件 CodeGen 驱动 —— 既有 `compileSource`
// 只做单文件、`analyzeModuleGraph` 只做多文件 Sema，两者都不产出多模块产物。
//   ⚠️ 驱动里**必须**填 `ci.exports = &it->second.exports;`：它是生产路径
//   （main.cpp）的同一填充点；漏填 ⇒ 本文件的全部断言都会退化成「修复前」形态。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include "Module/ModuleManager.h"
#include "Sema/SemAnalyzer.h"
#include "CodeGen/CodeGen.h"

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
    auto dir = base / ("aura_cg_cross_module_" + std::to_string(::getpid()));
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

// 多文件 Sema（按拓扑层注入依赖 exports）+ 逐模块 CodeGen
//   与 src/main.cpp 的 runCgModule 同口径（含 `CodeGenImport::exports` 填充）
std::map<std::string, Aura::CompileUnit>
compileModuleGraph(const std::string& entry, Aura::DiagnosticEngine& diag) {
    std::map<std::string, Aura::CompileUnit> units;
    Aura::ModuleManager mgr(diag);
    mgr.loadBuiltinAurai();
    if (!mgr.loadAll(entry)) return units;
    if (mgr.hasCycle()) return units;
    auto layers = mgr.topologicalLayers();

    std::map<std::string, std::unique_ptr<Aura::DiagnosticEngine>> diags;
    // 🔴 必须把每个模块的 SemAnalyzer **保活到 CodeGen 结束**：CodeGen 读的是
    //   AST 节点上的 `SemType*`（`TypeExpr::inferredType` / `TypeDecl::inferredType`），
    //   那些对象归 `SemAnalyzer::typeStore_` 所有 —— 循环内局部析构 ⇒ 指针悬垂 ⇒
    //   generate() 里 `registerImportedEnumAnnotations` 的 `dynamic_cast` 直接崩
    //   （实测：0xC0000005）。与 test_codegen_enum_import.cpp 的 `semas` 同口径。
    std::map<std::string, std::unique_ptr<Aura::SemAnalyzer>> semas;
    for (auto& layer : layers) {
        std::vector<Aura::ModuleInfo*> tasks;
        for (auto* mod : layer) {
            if (mod->isBuiltin || !mod->ast) continue;
            tasks.push_back(mod);
            auto d = std::make_unique<Aura::DiagnosticEngine>();
            d->setSourceView(Aura::readFile(mod->sourcePath));
            d->setFileName(mod->sourcePath);
            diags[mod->sourcePath] = std::move(d);
        }
        for (auto* mod : tasks) {
            auto sema = std::make_unique<Aura::SemAnalyzer>(*diags[mod->sourcePath]);
            for (auto& depPath : mod->deps) {
                auto depIt = mgr.modules().find(depPath);
                if (depIt == mgr.modules().end()) continue;
                std::string alias;
                for (auto& imp : mod->imports)
                    if (imp.path == depPath) { alias = imp.alias; break; }
                sema->importExports(alias, depIt->second.exports);
            }
            (void)sema->analyze(*mod->ast);
            mod->exports = sema->extractExports();
            semas[mod->sourcePath] = std::move(sema);   // 保活（见上）
        }
        for (auto* mod : tasks) diag.mergeFrom(*diags[mod->sourcePath]);
    }

    for (auto& layer : layers) {
        for (auto* mod : layer) {
            if (mod->isBuiltin || !mod->ast) continue;
            std::vector<Aura::CodeGenImport> cgImports;
            for (auto& imp : mod->imports) {
                Aura::CodeGenImport ci;
                ci.path = imp.path;
                ci.alias = imp.alias;
                ci.isBuiltin = imp.isBuiltin;
                if (!imp.isBuiltin) {
                    auto it = mgr.modules().find(imp.path);
                    if (it != mgr.modules().end()) {
                        ci.nsName = it->second.nsName;
                        ci.modName = it->second.moduleName;
                        // 🔴 本批管道的填充点（与 main.cpp 的 runCgModule 一一对应）
                        ci.exports = &it->second.exports;
                    }
                } else {
                    ci.modName = imp.path;
                }
                cgImports.push_back(ci);
            }
            Aura::CodeGenerator cg(*diags[mod->sourcePath]);
            units[mod->sourcePath] = cg.generate(*mod->ast, mod->moduleName, cgImports,
                                                 mod->nsName, Aura::CodeGenConfig{},
                                                 {}, {}, "", Aura::NullMetadata);
        }
    }
    return units;
}

const Aura::CompileUnit* unitOf(const std::map<std::string, Aura::CompileUnit>& units,
                                const std::string& stem) {
    for (auto& [path, u] : units)
        if (std::filesystem::path(path).stem().string() == stem) return &u;
    return nullptr;
}

bool has(const std::string& s, const std::string& sub) {
    return s.find(sub) != std::string::npos;
}

// 依赖模块：函数 + record（带显式构造函数）
const char* kLibFn =
    "pub fun twice(x: int) -> int { return x * 2 }\n";

const char* kLibCtor =
    "pub type C = { v: int }\n"
    "pub fun (self C) C(v: int) { self.v = v }\n";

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
