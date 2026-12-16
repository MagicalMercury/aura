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

#include <algorithm>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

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
    Aura::SemAnalyzer sema(diag);
    (void)sema.analyze(*program);
    if (diag.hasErrors()) return unit;
    Aura::CodeGenerator cg(diag);
    // 🔴 **显式声明「本框架默认不收集元数据」**（2026-10-02 主 Agent，见 change.md §11.11）：
    //    原先只写 5 个实参、靠末位默认值 ⇒ `metaCollector == nullptr`。而 feature-18 P4a 的
    //    `emitEntryFrame` 当时**无条件**查 `frameSeqOf_` 并硬报错 ⇒ **411 个走本函数的用例
    //    全部转红**（另有 5 个在 test_codegen_concurrency_gc.cpp 直调 `generate` 的 7 参形态）。
    //    ⇒ 现在把 8 个可选参数**全部显式列出**，其中 `nullptr` = 「本框架这趟不收集元数据」
    //      —— 这是**合法模式**（不发射元数据表 ⇒ 不注入帧/行号，产物与 feature-17 逐字一致），
    //      由 `CodeGenFrame.NoCollectorProducesNoInjection` 用例显式断言。
    //    ⚠️ 若将来需要本框架也收集元数据，改这里的 `nullptr` 为 `&collector` 即可（单点）。
    // ---- feature-15 S9-C7：组位（G1..G5）与旧轨均已删除，帧根表是**唯一**根载体 ----
    //   本框架不再需要「按组置位」的双轨参数：`CodeGenConfig::frameRoots` 恒为 true，
    //   故 cfg 直接透传即可（保留拷贝是为了未来可能的就地覆盖点，语义与透传等价）。
    Aura::CodeGenConfig effectiveCfg = cfg;
    return cg.generate(*program, moduleName, /*imports=*/{}, /*nsName=*/"", effectiveCfg,
                       /*crossDefaults=*/{}, /*crossParamSemTypes=*/{},
                       /*sourcePath=*/"", /*metaCollector=*/Aura::NullMetadata);
}

// ============================================================
// 多文件模块分析：按拓扑层分析所有模块
// 与 main.cpp compileMultiFile 的 Sema 流程一致（feature-24 批 3 起）：
//   · 构造 CrossModuleContext（entries 按层序×同层路径字典序，imports/source 同 main）；
//   · 每模块 setCrossModule(&xmod, sourcePath) → analyze() 内 installImports() 投影；
//   · A15 状态机：依赖失败/跳过 → Skipped + 单条 `dependency '<x>' failed to analyze`；
//     失败模块不 publish；后续层全部 Skipped；有失败即返回 false；
//   · 成功模块仍 `mod->exports = extractExports()`（给批 4 前的旧 CodeGen 消费）。
// 返回 false = 有错误（含循环依赖）
// ============================================================
// 按 mgr 当前模块图构造 CrossModuleContext（main.cpp 的 entries 填充同口径；
// 供 analyzeModuleGraph 与各 codegen 测试的本地 Sema 驱动复用）。
inline void initXmodForModules(Aura::ModuleManager& mgr,
                               Aura::meta::CrossModuleContext& xmod) {
    auto layers = mgr.topologicalLayers();
    std::vector<Aura::meta::ModuleEntry> entries;
    uint32_t order = 0;
    for (auto& layer : layers) {
        std::vector<Aura::ModuleInfo*> sorted;
        for (auto* mod : layer)
            if (mod && !mod->isBuiltin && mod->ast) sorted.push_back(mod);
        std::sort(sorted.begin(), sorted.end(),
                  [](const Aura::ModuleInfo* a, const Aura::ModuleInfo* b) {
                      return a->sourcePath < b->sourcePath;
                  });
        for (auto* mod : sorted) {
            Aura::meta::ModuleEntry e;
            e.id.path = mod->sourcePath;
            e.id.moduleName = mod->moduleName;
            e.id.nsName = mod->nsName;
            e.id.order = order++;
            for (const auto& imp : mod->imports) {
                Aura::meta::ImportEdge ie;
                ie.alias = imp.alias;
                ie.isBuiltin = imp.isBuiltin;
                if (imp.isBuiltin) {
                    ie.builtinName = imp.path;
                } else {
                    ie.targetPath = imp.path;
                    auto it = mgr.modules().find(imp.path);
                    if (it != mgr.modules().end()) {
                        ie.nsName = it->second.nsName;
                        ie.moduleName = it->second.moduleName;
                    }
                }
                e.imports.push_back(std::move(ie));
            }
            e.source = Aura::readFile(mod->sourcePath);
            entries.push_back(std::move(e));
        }
    }
    xmod.buildDecls(std::move(entries));
}

inline bool analyzeModuleGraph(Aura::ModuleManager& mgr,
                               Aura::DiagnosticEngine& diag,
                               Aura::meta::CrossModuleContext* outXmod = nullptr) {
    if (mgr.hasCycle()) return false;
    auto layers = mgr.topologicalLayers();
    Aura::meta::CrossModuleContext xmod;
    initXmodForModules(mgr, xmod);

    std::map<std::string, std::unique_ptr<Aura::DiagnosticEngine>> moduleDiags;
    std::map<std::string, std::unique_ptr<Aura::SemAnalyzer>> moduleSemas;
    enum class State { Pending, Ok, Failed, Skipped };
    std::map<std::string, State> state;
    bool failedSeen = false;

    for (auto& layer : layers) {
        std::vector<Aura::ModuleInfo*> tasks;
        for (auto* mod : layer) {
            if (!mod || mod->isBuiltin || !mod->ast) continue;
            tasks.push_back(mod);
            auto modDiag = std::make_unique<Aura::DiagnosticEngine>();
            modDiag->setSourceView(Aura::readFile(mod->sourcePath));
            modDiag->setFileName(mod->sourcePath);
            moduleDiags[mod->sourcePath] = std::move(modDiag);
        }
        // A15 跳过集合
        std::vector<Aura::ModuleInfo*> runTasks;
        for (auto* mod : tasks) {
            const std::string& p = mod->sourcePath;
            std::string badDep;
            for (const auto& depPath : mod->deps) {
                auto st = state.find(depPath);
                if (st != state.end()
                    && (st->second == State::Failed || st->second == State::Skipped)) {
                    badDep = depPath;
                    break;
                }
            }
            if (!badDep.empty()) {
                state[p] = State::Skipped;
                std::string depName = badDep;
                if (auto* dm = mgr.moduleAt(badDep)) depName = dm->moduleName;
                moduleDiags[p]->error(0, 0,
                    "dependency '" + depName + "' failed to analyze");
                continue;
            }
            if (failedSeen) {
                state[p] = State::Skipped;
                continue;
            }
            state[p] = State::Pending;
            runTasks.push_back(mod);
        }
        for (auto* mod : runTasks) {
            auto sema = std::make_unique<Aura::SemAnalyzer>(*moduleDiags[mod->sourcePath]);
            sema->setCrossModule(&xmod, mod->sourcePath);
            const bool ok = sema->analyze(*mod->ast);
            if (ok) {
                mod->exports = sema->extractExports();
                auto summary = sema->buildSummary(*mod->ast);
                if (!summary || !xmod.publish(std::move(summary))) {
                    moduleDiags[mod->sourcePath]->error(0, 0,
                        "internal error: failed to publish module summary for '"
                        + mod->sourcePath + "'");
                }
            }
            moduleSemas[mod->sourcePath] = std::move(sema);
        }
        for (auto* mod : tasks) {
            const std::string& p = mod->sourcePath;
            if (state[p] == State::Pending) {
                if (moduleDiags[p]->hasErrors()) {
                    state[p] = State::Failed;
                    failedSeen = true;
                } else {
                    state[p] = State::Ok;
                }
            }
        }
        for (auto* mod : tasks) diag.mergeFrom(*moduleDiags[mod->sourcePath]);
    }
    if (outXmod) *outXmod = std::move(xmod);
    return !(failedSeen || diag.hasErrors());
}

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
