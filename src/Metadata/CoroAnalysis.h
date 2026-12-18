#pragma once
// ============================================================
// CoroAnalysis — 协程判定（plan §3.6）
//
//   · CoroScanner：从 CodeGen/CoroDecide.cpp 上移的挂起点扫描器（visit 规则逐字保留）；
//     具名函数/方法的协程判定改为 CoroLookup 回调（不再持 coroFns_ 集合）。
//   · CoroAnalysis::run：模块内固定点（只增不减，直到无新增），写回
//     self.funcs/methods 的 sig.isCoroutine。
// 只依赖 Metadata / AST / Sema 类型，不 include CodeGen。
// ============================================================
#include "ModuleSummary.h"
#include <functional>
#include <memory>
#include <set>
#include <string>

namespace Aura {
struct ASTNode;
struct Program;
struct SemType;
}

namespace Aura::meta {

class CrossModuleContext;

struct CoroLookup {
    // 源码名（本地名 / 非别名裸名 / "alias.name"）→ 是否协程
    std::function<bool(const std::string& sourceName)> fnIsCoro;
    // 接收者类型推断 + 方法名 → 是否协程（解析到 SymbolKey 后查目标 summary）
    std::function<bool(const SemType* recvType, const std::string& method)> methodIsCoro;
};

// 挂起点扫描器（实现见 CoroAnalysis.cpp；pimpl 让 visit 实现留在 .cpp）
class CoroScanner {
public:
    explicit CoroScanner(CoroLookup lookup, bool ioSync = false,
                         bool skipClosureBody = false,
                         const std::set<std::string>* closureTaskVars = nullptr,
                         const std::set<std::string>* coroClosureNames = nullptr);
    ~CoroScanner();
    CoroScanner(CoroScanner&&) noexcept;
    CoroScanner& operator=(CoroScanner&&) noexcept;
    CoroScanner(const CoroScanner&) = delete;
    CoroScanner& operator=(const CoroScanner&) = delete;

    // 统一入口：自动区分 Stmt/Expr
    bool scan(const ASTNode& node);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class CoroAnalysis {
public:
    // 固定点：只增不减，直到一轮无新增。写回 self.funcs/methods 的 sig.isCoroutine。
    // 前提：self.methodsByReceiver 已建好（finalizeIndexes 之后调用）。
    // feature-24 批 5：io 同步按**函数**取 `sig.ioSync`（`#Io{ sync = true }` 事实），
    //   不再有模块级 ioSync 参数。
    static void run(ModuleSummary& self, const Program& program,
                    const CrossModuleContext& ctx);
};

} // namespace Aura::meta
