// ============================================================
// test_helpers.h — Aura 编译器测试公共辅助函数
//
// 提供：源码 → Token / AST / 语义分析 / CodeGen 的便捷封装，
// 以及错误信息检索工具。
// ============================================================
#pragma once

#include "Lexer.h"
#include "Parser.h"
#include "AST/ASTNode.h"
#include "AST/Stmt.h"
#include "AST/Expr.h"
#include "AST/Type.h"
#include "Sema/SemAnalyzer.h"
#include "CodeGen/CodeGen.h"
#include "Module/ModuleManager.h"
#include "Diag/DiagnosticEngine.h"
#include "Metadata/CrossModuleContext.h"   // feature-24 批 3：Sema 导入投影驱动
#include "module_graph.h"                  // feature-24 批 4：统一多模块/单文件 CodeGen 驱动
#include "ct_ctx.h"                        // feature-24 批 7：CT 统一 context helper
// feature-24 批 5：带元数据管线准备的编译 helper（compileSourceWithMeta）所需
#include "CompileTime/AnnotatePass.h"
#include "CompileTime/DeclIndex.h"
#include "CompileTime/EvalPass.h"
#include "CompileTime/MetaRegistry.h"
#include "CompileTime/MountTable.h"
#include "CompileTime/TypeIndex.h"
#include "Module/CompilationDriver.h"

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace aura_test {
// 并行测试时给临时工作目录加线程后缀（同一进程内每个工作线程用自己的目录/文件名）。
inline std::string testThreadTag() {
    static thread_local const std::string tag =
        "_" + std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    return tag;
}
} // namespace aura_test

namespace Aura {
// 让 TokType 可被 << 输出，便于 EXPECT_EQ 失败时打印
inline std::ostream& operator<<(std::ostream& os, TokType t) {
    return os << tokTypeName(t);
}

// 让 InterfaceMethodSig::BodyKind 可被 << 输出
inline std::ostream& operator<<(std::ostream& os,
                                InterfaceMethodSig::BodyKind k) {
    switch (k) {
        case InterfaceMethodSig::BodyKind::Pure:        return os << "Pure";
        case InterfaceMethodSig::BodyKind::DefaultAura: return os << "DefaultAura";
        case InterfaceMethodSig::BodyKind::CppBridge:   return os << "CppBridge";
    }
    return os << "?";
}

// 让 DiagCode / DiagSeverity 可被 << 输出（EXPECT_EQ 失败时打印）
inline std::ostream& operator<<(std::ostream& os, DiagCode c) {
    const char* s = diagCodeStr(c);
    return os << (s[0] ? s : "None");
}

inline std::ostream& operator<<(std::ostream& os, DiagSeverity s) {
    switch (s) {
        case DiagSeverity::Error:   return os << "Error";
        case DiagSeverity::Warning: return os << "Warning";
        case DiagSeverity::Note:    return os << "Note";
    }
    return os << "?";
}
} // namespace Aura

namespace aura_test {

// ============================================================
// 词法分析
// ============================================================
inline std::vector<Aura::Token> tokenize(const std::string& src) {
    Aura::Lexer lexer(src);
    return lexer.scanAll();
}

// ============================================================
// 解析：源码 → Program（含诊断）
// ============================================================
inline std::unique_ptr<Aura::Program> parseSource(
    const std::string& src, Aura::DiagnosticEngine& diag) {
    diag.setSourceView(src);
    diag.reset();
    Aura::Lexer lexer(src);
    auto tokens = lexer.scanAll();
    Aura::Parser parser(std::move(tokens), diag);
    return parser.parse();
}

// ============================================================
// 语义分析：源码 → Program + diag（含词法/语法/语义全流程）
// ============================================================
// 按需加载源码中 import 声明的内置模块 .aurai（如 import path → path.aurai），
// 与 main.cpp compileSingleFile 行为一致，否则 Sema 找不到 path/math 命名空间。
inline void loadImportedBuiltins(Aura::ModuleManager& mgr,
                                 const Aura::Program& program) {
    for (auto& d : program.decls) {
        if (auto* imp = dynamic_cast<Aura::ImportDecl*>(d.get())) {
            if (imp->isBuiltin) mgr.loadAuraiFile(imp->path + ".aurai");
        }
    }
}

inline std::unique_ptr<Aura::Program> analyzeSource(
    const std::string& src, Aura::DiagnosticEngine& diag,
    bool loadBuiltins = true) {
    diag.setSourceView(src);
    diag.reset();
    Aura::ModuleManager mgr(diag);
    if (loadBuiltins) mgr.loadBuiltinAurai();
    Aura::Lexer lexer(src);
    auto tokens = lexer.scanAll();
    Aura::Parser parser(std::move(tokens), diag);
    auto program = parser.parse();
    if (!program) return nullptr;
    loadImportedBuiltins(mgr, *program);
    Aura::SemAnalyzer sema(diag);
    (void)sema.analyze(*program);
    return program;
}

// ============================================================
// 完整编译：源码 → CompileUnit（CodeGen 输出）
// ============================================================
inline Aura::CompileUnit compileSource(
    const std::string& src, Aura::DiagnosticEngine& diag,
    const std::string& moduleName = "main",
    const Aura::CodeGenConfig& cfg = {}) {
    diag.setSourceView(src);
    diag.reset();
    Aura::ModuleManager mgr(diag);
    mgr.loadBuiltinAurai();
    Aura::Lexer lexer(src);
    auto tokens = lexer.scanAll();
    Aura::Parser parser(std::move(tokens), diag);
    auto program = parser.parse();
    Aura::CompileUnit unit;
    if (!program) return unit;
    loadImportedBuiltins(mgr, *program);
    // feature-24 批 5：先建 xmod 并在 analyze 前 setCrossModule（与 main.cpp 单文件同序）——
    //   Sema 的本地身份键/ImplFact 键用 modulePath_，必须等于 CodeGen 的 xmod self 键
    //   (`<single>`)，否则 adapterOwner 等 ImplFact 查询会失配。
    Aura::meta::CrossModuleContext xmod;
    const std::string selfPath = singleFileSelfPath("");
    initSingleFileXmod(xmod, moduleName, "", {}, selfPath, program.get());
    Aura::SemAnalyzer sema(diag);
    sema.setCrossModule(&xmod, selfPath);
    (void)sema.analyze(*program);
    if (diag.hasErrors()) return unit;
    Aura::CodeGenerator cg(diag);
    // 🔴 **显式声明「本框架默认不收集元数据」**（`NullMetadata`，强类型表态；见 change.md §11.11）：
    //    不发射元数据表 ⇒ 不注入帧/行号，产物与 feature-17 一致；
    //    由 `CodeGenFrame.NoCollector*` 用例显式断言。
    // ---- feature-15 S9-C7：组位（G1..G5）与旧轨均已删除，帧根表是**唯一**根载体 ----
    // feature-24 批 4：单文件也走 GenerateOptions + self summary（generateSingleFile helper）。
    Aura::CodeGenConfig effectiveCfg = cfg;
    return generateSingleFileInXmod(sema, *program, cg, diag, moduleName, {}, "", effectiveCfg,
                                    /*sourcePath=*/"", Aura::NullMetadata, xmod);
}

// ============================================================
// feature-24 批 5：带元数据管线准备的源码 → CompileUnit（`#Io{ sync = true }` 等）
// ------------------------------------------------------------
// 与 compileSource 的区别：完整走元数据管线（parse → #const 展开 → DeclIndex/TypeIndex/
//   MetaRegistry → EvalPass(runMetadata) → AnnotatePass → EvalPass(runExpressions) →
//   SemAnalyzer.setMetaContext + analyze → generateSingleFile）。
//   compileSource **不跑**元数据管线（411 个既有用例依赖其默认行为）；本 helper 供
//   需要 `#type` 挂载分析（如 `#Io{ sync = true }`）的用例使用。
//   模块路径统一用 `<meta-test>`（MetaRegistry / EvalPass / setMetaContext 同键）。
// ============================================================
inline Aura::CompileUnit compileSourceWithMeta(
    const std::string& src, Aura::DiagnosticEngine& diag,
    const std::string& moduleName = "main",
    const Aura::CodeGenConfig& cfg = {}) {
    diag.setSourceView(src);
    diag.reset();
    Aura::ModuleManager mgr(diag);
    mgr.loadBuiltinAurai();
    Aura::Lexer lexer(src);
    auto tokens = lexer.scanAll();
    Aura::Parser parser(std::move(tokens), diag);
    auto program = parser.parse();
    Aura::CompileUnit unit;
    if (!program) return unit;
    loadImportedBuiltins(mgr, *program);

    const std::string kModule = "<meta-test>";
    {
        Aura::CompilationDriver driver(diag);
        if (!driver.expandSingleFile(*program, kModule, mgr)) return unit;
    }
    // feature-24 批 7（D3）：统一 context —— xmod（builtin 伪模块 + self decls）在 CT 之前构建，
    //   三索引 setContext 后查找/typeId 都走同一可见性实现（与 main.cpp 单文件同序）。
    Aura::meta::CrossModuleContext xmod;
    // self 键 = kModule；imports 从 Program 的 ImportDecl 取（含 `import io` 的 builtin 边，
    // D4 下 `#Io` 需要它可见）；decls + builtin 伪模块同 main.cpp 单文件。
    initCtXmodSingle(xmod, kModule, *program);
    Aura::ct::DeclIndex index;
    index.setContext(&xmod);
    index.addModule(kModule, *program);
    Aura::ct::TypeIndex typeIndex;
    typeIndex.setContext(&xmod);
    typeIndex.addModule(kModule, *program);
    Aura::ct::MetaRegistry reg;
    reg.setContext(&xmod);
    Aura::ct::MountTable mounts;
    {
        std::vector<std::string> errors;
        reg.addModule(kModule, *program, errors);
        for (const auto& e : errors) diag.error(0, 0, e);
        if (!errors.empty()) return unit;
    }
    Aura::ct::EvalPass meta(diag, index, kModule);
    meta.setMetaDeps(&reg, &mounts);
    meta.setTypeIndex(&typeIndex);
    if (!meta.runMetadata(*program)) return unit;
    // feature-24 批 8（C2）：`by #f` 谓词后置（A+B 之后、Annotate/C/Sema 之前）。
    if (!meta.evaluatePredicatesForModule(kModule)) return unit;

    Aura::ct::AnnotatePass ann(diag, index, kModule, &reg, &mounts, &typeIndex);
    if (!ann.run(*program)) return unit;

    Aura::ct::EvalPass expr(diag, index, kModule);
    expr.setMetaDeps(&reg, &mounts);
    expr.setTypeIndex(&typeIndex);
    if (!expr.runExpressions(*program)) return unit;

    // feature-24 批 5：analyze 前绑定 xmod（self 键 = kModule，与 setMetaContext 的
    //   modulePath 同串）——本地身份键/ImplFact 键一致（main.cpp 单文件同序）。
    // （xmod 已在 CT 之前构建并接线到三索引；此处直接复用同一 context。）
    Aura::SemAnalyzer sema(diag);
    sema.setMetaContext(&reg, &mounts, kModule);
    sema.setComptimeDeps(&index, &typeIndex, kModule);
    sema.setCrossModule(&xmod, kModule);
    (void)sema.analyze(*program);
    if (diag.hasErrors()) return unit;
    Aura::CodeGenerator cg(diag);
    return generateSingleFileInXmod(sema, *program, cg, diag, moduleName, {}, "", cfg,
                                    /*sourcePath=*/kModule, Aura::NullMetadata, xmod);
}

// ============================================================
// feature-24 批 4：`initXmodForModules` / `analyzeModuleGraph` 已统一搬迁到
//   `framework/module_graph.h`（本文件已 include）；`analyzeFile` 仍走统一驱动。
// ============================================================

// 分析一个 .aura 文件（含用户模块 import 依赖，递归加载）
inline bool analyzeFile(const std::string& path, Aura::DiagnosticEngine& diag) {
    diag.reset();
    Aura::ModuleManager mgr(diag);
    mgr.loadBuiltinAurai();
    if (!mgr.loadAll(path)) return false;
    return analyzeModuleGraph(mgr, diag);
}

// ============================================================
// 错误检索工具
// ============================================================
inline std::string joinErrorMessages(const Aura::DiagnosticEngine& diag) {
    std::ostringstream os;
    for (const auto& m : diag.errorMessages()) os << m << "\n";
    return os.str();
}

// 是否存在包含指定子串的错误
inline bool hasErrorContaining(const Aura::DiagnosticEngine& diag,
                               const std::string& substr) {
    for (const auto& m : diag.errorMessages())
        if (m.find(substr) != std::string::npos) return true;
    return false;
}

// 是否存在包含指定子串的警告
inline bool hasWarningContaining(const Aura::DiagnosticEngine& diag,
                                 const std::string& substr) {
    for (const auto& d : diag.diagnostics())
        if (d.severity == Aura::DiagSeverity::Warning &&
            d.message.find(substr) != std::string::npos) return true;
    return false;
}

// 是否存在指定错误码
inline bool hasErrorCode(const Aura::DiagnosticEngine& diag,
                         Aura::DiagCode code) {
    for (const auto& d : diag.diagnostics())
        if (d.severity == Aura::DiagSeverity::Error && d.code == code)
            return true;
    return false;
}

// 是否存在指定错误码且消息含子串
inline bool hasErrorCodeAndMsg(const Aura::DiagnosticEngine& diag,
                               Aura::DiagCode code,
                               const std::string& substr) {
    for (const auto& d : diag.diagnostics())
        if (d.severity == Aura::DiagSeverity::Error && d.code == code &&
            d.message.find(substr) != std::string::npos) return true;
    return false;
}

// 是否存在某条 error 的 fixHint（"= help: ..." 提示行）含指定子串
inline bool hasErrorHintContaining(const Aura::DiagnosticEngine& diag,
                                   const std::string& substr) {
    for (const auto& d : diag.diagnostics())
        if (d.severity == Aura::DiagSeverity::Error &&
            d.fixHint.find(substr) != std::string::npos) return true;
    return false;
}

// 打印 AST（用于调试/快照）
inline std::string dumpAst(const Aura::Program& program) {
    std::ostringstream os;
    program.print(os, 0);
    return os.str();
}

// ============================================================
// 类型安全动态转换辅助
// ============================================================
template <typename T>
inline const T* as(const Aura::ASTNode* node) {
    return dynamic_cast<const T*>(node);
}

// Pattern 不是 ASTNode 子类，单独提供转换
template <typename T>
inline const T* asPattern(const Aura::Pattern* node) {
    return dynamic_cast<const T*>(node);
}

// 从 Program 中取第 idx 个声明
inline const Aura::Decl* declAt(const Aura::Program& program, size_t idx) {
    if (idx >= program.decls.size()) return nullptr;
    return program.decls[idx].get();
}

} // namespace aura_test
