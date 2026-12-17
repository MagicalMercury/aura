#pragma once
// ============================================================
// CgModuleEnv — feature-24 批 4（plan §5.2）
//
// CodeGen 侧「模块事实」的唯一派生点 + 只读查询门面：
//   · 查询全部转发 `meta::ModuleView`（**不在 env 里再写一套名字解析**）；
//   · `initFromSummary(view, cg)` 是**唯一派生点**：把 change.md §5.1.1 旧表 1–19
//     从 `ModuleSummary`/`ModuleView` 一次派生（键格式逐字沿用旧口径）；
//   · 批 4 尚无 `CgContext`（批 9 才拆类）：构造方式与 plan 的 `CgModuleEnv(CgContext&)`
//     不同 —— 由 `CodeGenerator::generate` 传入 `CodeGenerator&`（friend 访问旧表），
//     批 9 拆类时收敛；`view_` 由 `initFromSummary` 设置（可重复初始化，先清后填）。
// ============================================================
#include "../Metadata/ModuleView.h"
#include "../Metadata/ModuleSummary.h"

#include <string>
#include <vector>

namespace Aura {

struct ASTNode;

class CodeGenerator;

class CgModuleEnv {
public:
    CgModuleEnv() = default;

    // 批 4 唯一派生点（清空并重建 CodeGenerator 的旧表 1–19；生成期状态不动）。
    // `view` 由 generate 入口按 xmod + self 路径构造；声明周期覆盖整个 generate 调用。
    void initFromSummary(const meta::ModuleView& view, CodeGenerator& cg);

    // ---- plan §5.2 的类型化查询（只读转发 ModuleView）----
    bool isCoroutineFn(const std::string& name) const;
    bool isCoroutineMethod(const std::string& recvSpelling, const std::string& method) const;
    bool isKnownTypeName(const std::string& name) const;
    const meta::MethodFact* method(const std::string& recvSpelling, const std::string& name) const;
    std::vector<const ASTNode*> defaultsOf(const std::string& callee) const;
    std::vector<const ASTNode*> defaultsOfMethod(const std::string& recvSpelling,
                                                 const std::string& method) const;
    const meta::TypeFact* typeFact(const std::string& spelling) const;
    bool isGcUClosureReturning(const std::string& fn) const;
    bool isAliasRetTransparent(const std::string& fn) const;
    std::string cppNameOf(const meta::SymbolKey& key) const;
    std::string adapterCppName(const meta::SymbolKey& rec, const meta::SymbolKey& iface,
                               const std::string& method, bool wantImpl) const;
    bool adapterOwnedHere(const meta::SymbolKey& rec, const meta::SymbolKey& iface) const;

    // ---- 批 4 过渡辅助（CodeGen 既有查询点/派生内部使用；不另造名字解析）----
    const meta::ModuleView* view() const { return view_; }
    const meta::ModuleSummary* summaryOfPath(const std::string& path) const;
    const meta::FuncFact* funcFact(const std::string& spelling) const;
    std::vector<const ASTNode*> defaultsOfFunc(const std::string& callee) const;
    // 导入模块导出的类型/函数/构造器/接口查询（等价旧 `exports->types/funcs/ctors` 口径）
    const meta::TypeFact* exportedTypeFromPath(const std::string& path,
                                               const std::string& local) const;
    const meta::FuncFact* exportedFuncFromPath(const std::string& path,
                                               const std::string& local) const;
    bool hasExportedCtorFromPath(const std::string& path, const std::string& typeLocal) const;
    bool isExportedIfaceFromPath(const std::string& path, const std::string& local) const;

private:
    const meta::ModuleView* view_ = nullptr;
    const meta::CrossModuleContext* xmod_ = nullptr;
    CodeGenerator* cg_ = nullptr;
};

} // namespace Aura
