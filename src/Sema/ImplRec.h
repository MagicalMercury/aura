#pragma once
// ============================================================
// feature-21 Phase 8（P0-3）：显式 impl 记录 —— SemAnalyzer 与 ModuleExports 共用
//   ⚠️ 必须独立成头：`ModuleManager.h` 的 `ModuleExports::impls` 也要用它，
//      而 `ModuleManager.h` 不能反向 include `SemAnalyzer.h`（循环依赖）。
//   ⚠️ 只存 AST 指针：`resolveType` 返回 unique_ptr，`implTypeArgs->inferredType`
//      全仓无写回 ⇒ `const SemType*` 必悬垂。AST 节点全编译期常驻。
// ============================================================
#include <string>

namespace Aura {
struct MethodDecl;   // 前向：AST 节点（全编译期常驻，ImplRec 只存指针）

struct ImplRec {
    std::string iface;                    // 接口名（裸名，如 "Iterator"）
    const MethodDecl* implDecl = nullptr; // 携带 implTypeArgs 的 AST 节点（比较时现解析、用完即弃）
};
} // namespace Aura
