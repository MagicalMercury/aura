#pragma once
// ============================================================
// module_graph.h — feature-24 批 4（plan §10.1）公共多模块测试驱动
//
// 统一原 `test_helpers.h` 的 initXmodForModules / analyzeModuleGraph 与各 codegen
// 测试里的 `compileModuleGraph` 副本；与 main.cpp 同构：
//   · 拓扑层序 × 层内路径字典序 的 CrossModuleContext entries；
//   · A15 尽力模式 Sema + 成功模块 buildSummary/publish；
//   · CodeGen 走 `GenerateOptions` + xmod（CodeGenImport 不再带 exports）；
//   · feature-24 批 5：过渡表 crossDefaults / crossParamSemTypes 已删（CodeGen 经 env_ 查询）。
// 单文件 helper `generateSingleFile`：从已 analyze 的 Sema 构建/发布 self summary，
// 再以 GenerateOptions 调 generate（保持旧 NullMetadata / sourcePath 语义）。
// ============================================================
#include "Module/ModuleManager.h"
#include "Sema/SemAnalyzer.h"
#include "CodeGen/CodeGen.h"
#include "Diag/DiagnosticEngine.h"
#include "Metadata/CrossModuleContext.h"
#include "Metadata/ModuleView.h"
#include "Metadata/BuiltinModules.h"   // feature-24 批 7（D4）：builtin 伪模块条目
#include "Metadata/DeclSymbols.h"      // feature-24 批 7（D1）：ModuleEntry.decls

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace aura_test {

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
            e.decls = Aura::meta::collectDeclSymbols(e.id, *mod->ast);   // feature-24 批 7（D1）
            e.source = Aura::readFile(mod->sourcePath);
            entries.push_back(std::move(e));
        }
    }
    // feature-24 批 7（D4）：builtin 伪模块（固定序）排最前。
    Aura::meta::prependBuiltinModuleEntries(entries);
    xmod.buildDecls(std::move(entries));
}

// 多文件模块分析：按拓扑层分析所有模块（与 main.cpp compileMultiFile 的 Sema 流程一致）
//   · 构造 CrossModuleContext；每模块 setCrossModule → analyze() 内 installImports() 投影；
//   · A15（批 3.5 尽力模式）：只有直接依赖 Failed/Skipped 的模块才 Skipped（各一条
//     `dependency '<x>' failed to analyze` 诊断）；失败模块不 publish；
//   · 成功模块 buildSummary + publish（批 4 起 CodeGen 的唯一事实来源；测试驱动不再
//     extractExports）。
// 返回 false = 有错误（含循环依赖）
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
        // A15（批 3.5 裁定 ③ 尽力模式）：只有直接依赖 Failed/Skipped 的模块才跳过（各一条
        //   dependency 诊断）；没有坏直接依赖的模块即使他人失败也照常 Sema（不全局短路）。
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
            state[p] = State::Pending;
            runTasks.push_back(mod);
        }
        for (auto* mod : runTasks) {
            auto sema = std::make_unique<Aura::SemAnalyzer>(*moduleDiags[mod->sourcePath]);
            sema->setCrossModule(&xmod, mod->sourcePath);
            const bool ok = sema->analyze(*mod->ast);
            if (ok) {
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
                } else {
                    state[p] = State::Ok;
                }
            }
        }
        for (auto* mod : tasks) diag.mergeFrom(*moduleDiags[mod->sourcePath]);
    }
    if (outXmod) *outXmod = std::move(xmod);
    return !diag.hasErrors();
}

// 构造单模块的 CodeGenImport 列表（main.cpp runCgModule 同口径；不再带 exports）。
inline std::vector<Aura::CodeGenImport> makeCgImports(const Aura::ModuleManager& mgr,
                                                      const Aura::ModuleInfo& mod) {
    std::vector<Aura::CodeGenImport> cgImports;
    for (const auto& imp : mod.imports) {
        Aura::CodeGenImport ci;
        ci.path = imp.path;
        ci.alias = imp.alias;
        ci.isBuiltin = imp.isBuiltin;
        if (!imp.isBuiltin) {
            auto it = mgr.modules().find(imp.path);
            if (it != mgr.modules().end()) {
                ci.nsName = it->second.nsName;
                ci.modName = it->second.moduleName;
            }
        } else {
            ci.modName = imp.path;
        }
        cgImports.push_back(std::move(ci));
    }
    return cgImports;
}

// feature-24 批 5：`fillCrossModuleDefaultsFromSummary` 已删除（过渡表退役；CodeGen 经
//   CgModuleEnv/ModuleView 从 summary 查询默认值/形参类型）。

// ============================================================
// ModuleGraph — plan §10.1 的公共测试驱动（mgr/diags/semas/xmod/units）
//   buildGraph(entry) → analyzeAll() → compileAll()
// ============================================================
struct ModuleGraph {
    explicit ModuleGraph(Aura::DiagnosticEngine& d) : diag(&d), mgr(d) {}
    Aura::DiagnosticEngine* diag = nullptr;   // 调用方 diag（load 诊断与层内 merge 目标）
    Aura::ModuleManager mgr;
    std::map<std::string, std::unique_ptr<Aura::DiagnosticEngine>> diags;   // per-module diag
    std::map<std::string, std::unique_ptr<Aura::SemAnalyzer>> semas;        // 保活（AST SemType*）
    Aura::meta::CrossModuleContext xmod;
    std::map<std::string, Aura::CompileUnit> units;                         // sourcePath → unit
    std::vector<std::string> orderedModules;   // 层序 × 层内路径字典序（非 builtin）

    bool buildGraph(const std::string& entry) {
        mgr.loadBuiltinAurai();
        if (!mgr.loadAll(entry)) return false;
        if (mgr.hasCycle()) return false;
        auto layers = mgr.topologicalLayers();
        for (auto& layer : layers) {
            std::vector<Aura::ModuleInfo*> sorted;
            for (auto* mod : layer)
                if (mod && !mod->isBuiltin && mod->ast) sorted.push_back(mod);
            std::sort(sorted.begin(), sorted.end(),
                      [](const Aura::ModuleInfo* a, const Aura::ModuleInfo* b) {
                          return a->sourcePath < b->sourcePath;
                      });
            for (auto* mod : sorted) orderedModules.push_back(mod->sourcePath);
        }
        initXmodForModules(mgr, xmod);
        return true;
    }

    // A15 尽力模式 Sema + 成功模块 summary publish；诊断按层内序 merge 进 *diag。
    bool analyzeAll() {
        if (!diag) return false;
        auto layers = mgr.topologicalLayers();
        enum class State { Pending, Ok, Failed, Skipped };
        std::map<std::string, State> state;
        for (auto& layer : layers) {
            std::vector<Aura::ModuleInfo*> tasks;
            for (auto* mod : layer) {
                if (!mod || mod->isBuiltin || !mod->ast) continue;
                tasks.push_back(mod);
                auto md = std::make_unique<Aura::DiagnosticEngine>();
                md->setSourceView(Aura::readFile(mod->sourcePath));
                md->setFileName(mod->sourcePath);
                diags[mod->sourcePath] = std::move(md);
            }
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
                    diags[p]->error(0, 0, "dependency '" + depName + "' failed to analyze");
                    continue;
                }
                state[p] = State::Pending;
                runTasks.push_back(mod);
            }
            for (auto* mod : runTasks) {
                auto sema = std::make_unique<Aura::SemAnalyzer>(*diags[mod->sourcePath]);
                sema->setCrossModule(&xmod, mod->sourcePath);
                const bool ok = sema->analyze(*mod->ast);
                if (ok) {
                    auto summary = sema->buildSummary(*mod->ast);
                    if (!summary || !xmod.publish(std::move(summary))) {
                        diags[mod->sourcePath]->error(0, 0,
                            "internal error: failed to publish module summary for '"
                            + mod->sourcePath + "'");
                    }
                }
                semas[mod->sourcePath] = std::move(sema);
            }
            for (auto* mod : tasks) {
                const std::string& p = mod->sourcePath;
                if (state[p] == State::Pending)
                    state[p] = diags[p]->hasErrors() ? State::Failed : State::Ok;
            }
            for (auto* mod : tasks) diag->mergeFrom(*diags[mod->sourcePath]);
        }
        return !diag->hasErrors();
    }

    // 逐模块 CodeGen（默认配置 + NullMetadata；sourcePath="" 保持旧测试驱动 sourceFile_ 语义，
    //   selfPath 显式给 mod->sourcePath 用于 ModuleView 查询）。
    void compileAll() {
        for (const std::string& modPath : orderedModules) {
            auto* mod = mgr.moduleAt(modPath);
            if (!mod || !mod->ast) continue;
            auto dit = diags.find(modPath);
            if (dit == diags.end() || !dit->second) continue;
            Aura::CodeGenerator cg(*dit->second);
            Aura::GenerateOptions opts;
            opts.moduleName = mod->moduleName;
            opts.imports = makeCgImports(mgr, *mod);
            opts.nsName = mod->nsName;
            opts.config = Aura::CodeGenConfig{};
            opts.sourcePath = "";
            opts.selfPath = mod->sourcePath;
            opts.metaCollector = Aura::NullMetadata;
            opts.xmod = &xmod;
            units[modPath] = cg.generate(*mod->ast, opts);
        }
    }
};

// 统一多模块 compileModuleGraph（旧各测试本地副本的替代）：
//   失败时返回空/部分 units；CodeGen 仍尝试（与原副本一致，负例只断言 diag）。
inline std::map<std::string, Aura::CompileUnit>
compileModuleGraph(const std::string& entry, Aura::DiagnosticEngine& diag) {
    ModuleGraph g(diag);
    if (!g.buildGraph(entry)) return {};
    (void)g.analyzeAll();
    g.compileAll();
    return g.units;
}

// ============================================================
// 单文件（无用户 import）CodeGen 驱动
// ============================================================
inline std::string singleFileSelfPath(const std::string& sourcePath) {
    return sourcePath.empty() ? std::string("<single>") : sourcePath;
}

// 构造单文件 xmod（self entry；imports 按 CodeGenImport 列表填 ImportEdge）。
//   selfPath 必须与 Sema analyze 时的 modulePath_ 同串（本地身份键/ImplFact 键依赖它；
//   main.cpp 单文件在 analyze 前 setCrossModule，测试 helper 同序）。
inline void initSingleFileXmod(Aura::meta::CrossModuleContext& xmod,
                               const std::string& moduleName,
                               const std::string& nsName,
                               const std::vector<Aura::CodeGenImport>& imports,
                               const std::string& selfPath,
                               const Aura::Program* program = nullptr) {
    Aura::meta::ModuleEntry e;
    e.id.path = selfPath;
    e.id.moduleName = moduleName;
    e.id.nsName = nsName;
    e.id.order = 0;
    for (const auto& ci : imports) {
        Aura::meta::ImportEdge ie;
        ie.alias = ci.alias;
        ie.isBuiltin = ci.isBuiltin;
        if (ci.isBuiltin) {
            ie.builtinName = ci.path;
        } else {
            ie.targetPath = ci.path;
            ie.nsName = ci.nsName;
            ie.moduleName = ci.modName;
        }
        e.imports.push_back(std::move(ie));
    }
    if (program) e.decls = Aura::meta::collectDeclSymbols(e.id, *program);   // feature-24 批 7（D1）
    std::vector<Aura::meta::ModuleEntry> es;
    es.push_back(std::move(e));
    Aura::meta::prependBuiltinModuleEntries(es);   // feature-24 批 7（D4）
    xmod.buildDecls(std::move(es));
}

// 向已建好的 xmod（self 路径 = singleFileSelfPath(sourcePath)）发布 self summary，
// 再以 GenerateOptions 调 generate。调用方须保证 `sema.setCrossModule(&xmod, selfPath)`
// 已在 analyze 之前完成（modulePath_ 与 xmod self 键同串）。
inline Aura::CompileUnit generateSingleFileInXmod(
    Aura::SemAnalyzer& sema, const Aura::Program& program, Aura::CodeGenerator& cg,
    Aura::DiagnosticEngine& diag,
    const std::string& moduleName,
    const std::vector<Aura::CodeGenImport>& imports,
    const std::string& nsName,
    const Aura::CodeGenConfig& cfg,
    const std::string& sourcePath,
    Aura::MetadataSink metaCollector,
    Aura::meta::CrossModuleContext& xmod) {
    const std::string selfPath = singleFileSelfPath(sourcePath);
    auto summary = sema.buildSummary(program);
    if (!summary || !xmod.publish(std::move(summary))) {
        diag.error(0, 0, "internal error: failed to publish module summary for single-file CodeGen");
        return {};
    }
    Aura::GenerateOptions opts;
    opts.moduleName = moduleName;
    opts.imports = imports;
    opts.nsName = nsName;
    opts.config = cfg;
    opts.sourcePath = sourcePath;
    opts.metaCollector = metaCollector;
    opts.xmod = &xmod;
    opts.selfPath = selfPath;
    return cg.generate(program, opts);
}

// 从已 analyze 的 Sema 构造/发布 self summary，再以 GenerateOptions 调 generate。
//   保持旧参数语义：moduleName/imports/nsName/cfg/sourcePath/metaCollector 原样进 Options；
//   sourcePath 为空时 xmod self 键用 `<single>`（sourceFile_ 仍为空 ⇒ 产物注入不变）。
inline Aura::CompileUnit generateSingleFile(
    Aura::SemAnalyzer& sema, const Aura::Program& program, Aura::CodeGenerator& cg,
    Aura::DiagnosticEngine& diag,
    const std::string& moduleName,
    const std::vector<Aura::CodeGenImport>& imports,
    const std::string& nsName,
    const Aura::CodeGenConfig& cfg,
    const std::string& sourcePath,
    Aura::MetadataSink metaCollector) {
    Aura::meta::CrossModuleContext xmod;
    const std::string selfPath = singleFileSelfPath(sourcePath);
    initSingleFileXmod(xmod, moduleName, nsName, imports, selfPath, &program);
    // 单文件测试只含 builtin import（analyze 无需 xmod 投影）；此处绑定 xmod 以构建 self summary。
    sema.setCrossModule(&xmod, selfPath);
    return generateSingleFileInXmod(sema, program, cg, diag, moduleName, imports, nsName,
                                    cfg, sourcePath, metaCollector, xmod);
}

} // namespace aura_test
