#pragma once
// feature-21 Phase 5c：`#where` 四界目标的**单一来源**（F10：Sema 与 EvalPass 共用，禁止分叉）。
#include <set>
#include <string>

#include "AST/Stmt.h"

namespace Aura::ct {

// 合法挂载目标（四界）。泛型目标（T/U 等）不在此列（Sema 报 M7 诊断）。
inline const std::set<std::string>& mountTargets() {
    static const std::set<std::string> k{"fun", "method", "type", "interface"};
    return k;
}

inline bool mountTargetMatches(const Decl& d, const std::string& t) {
    if (t == "fun")       return dynamic_cast<const FunDecl*>(&d) != nullptr;
    if (t == "method")    return dynamic_cast<const MethodDecl*>(&d) != nullptr;
    if (t == "type")      return dynamic_cast<const TypeDecl*>(&d) != nullptr;
    if (t == "interface") return dynamic_cast<const InterfaceDecl*>(&d) != nullptr;
    return false;
}

} // namespace Aura::ct
