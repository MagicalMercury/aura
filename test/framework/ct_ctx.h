#pragma once
// ============================================================
// ct_ctx.h — feature-24 批 7（D1/D3）CT 测试统一 context helper
//
// 为编译期测试驱动构造「builtin 伪模块 + 用户模块 decls/imports」的
// `meta::CrossModuleContext`（与 main.cpp 单/多文件同口径），并把
// `DeclIndex` / `TypeIndex` / `MetaRegistry` 统一接到同一 context（setContext）。
//   · 没有 xmod / 没有 setContext 的索引 find 一律 nullptr（不保留旧扫描双轨）；
//   · 跨模块可见性 = 本模块全部 ∪ 直接 import 的 public DeclSymbol；builtin 按 D4
//     （interfaces/builtin 恒可见；io 需直接 import io）。测试里的 import 边从 Program
//     顶层 ImportDecl 读取（builtin 边：isBuiltin + path；用户边：targetPath = path 字面量）。
// ============================================================
#include "AST/Stmt.h"
#include "Metadata/BuiltinModules.h"
#include "Metadata/CrossModuleContext.h"
#include "Metadata/DeclSymbols.h"
#include "CompileTime/DeclIndex.h"
#include "CompileTime/MetaRegistry.h"
#include "CompileTime/TypeIndex.h"

#include <string>
#include <utility>
#include <vector>

namespace aura_test {

inline std::vector<Aura::meta::ImportEdge> ctImportEdgesOf(const Aura::Program& prog) {
    std::vector<Aura::meta::ImportEdge> out;
    for (const auto& d : prog.decls) {
        const auto* imp = dynamic_cast<const Aura::ImportDecl*>(d.get());
        if (!imp) continue;
        Aura::meta::ImportEdge ie;
        ie.alias = imp->alias;
        ie.isBuiltin = imp->isBuiltin;
        if (imp->isBuiltin) {
            ie.builtinName = imp->path;
        } else {
            ie.targetPath = imp->path;
            ie.moduleName = imp->path;
        }
        out.push_back(std::move(ie));
    }
    return out;
}

struct CtModuleSpec {
    std::string path;
    const Aura::Program* program = nullptr;
};

// 构造含 builtin 伪模块（固定序在前）+ 用户模块 decls/imports 的 xmod（entries 顺序 = specs 顺序）。
inline void initCtXmod(Aura::meta::CrossModuleContext& xmod,
                       const std::vector<CtModuleSpec>& modules) {
    std::vector<Aura::meta::ModuleEntry> entries;
    entries.reserve(modules.size());
    uint32_t order = 0;
    for (const auto& m : modules) {
        if (!m.program) continue;
        Aura::meta::ModuleEntry e;
        e.id.path = m.path;
        e.id.moduleName = m.path;
        e.id.nsName = "";
        e.id.order = order++;
        e.imports = ctImportEdgesOf(*m.program);
        e.decls = Aura::meta::collectDeclSymbols(e.id, *m.program);
        entries.push_back(std::move(e));
    }
    Aura::meta::prependBuiltinModuleEntries(entries);
    xmod.buildDecls(std::move(entries));
}

inline void initCtXmodSingle(Aura::meta::CrossModuleContext& xmod,
                             const std::string& modulePath, const Aura::Program& program) {
    initCtXmod(xmod, {{modulePath, &program}});
}

// 三索引统一接线（D3）：可见性/typeId 的唯一来源 = xmod。
inline void bindCtIndexes(const Aura::meta::CrossModuleContext& xmod,
                          Aura::ct::DeclIndex& declIndex,
                          Aura::ct::TypeIndex& typeIndex,
                          Aura::ct::MetaRegistry& metaRegistry) {
    declIndex.setContext(&xmod);
    typeIndex.setContext(&xmod);
    metaRegistry.setContext(&xmod);
}

} // namespace aura_test
