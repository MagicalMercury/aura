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

// feature-21 P8（B5）：声明 → 挂载目标名（"fun"/"method"/"type"/"interface"；其它 ""）。
// 与 `mountTargetMatches` 同源（同一组 dynamic_cast 分支），供注解器 / 诊断统一取目标名。
inline std::string declMountTarget(const Decl& d) {
    if (dynamic_cast<const FunDecl*>(&d))       return "fun";
    if (dynamic_cast<const MethodDecl*>(&d))    return "method";
    if (dynamic_cast<const TypeDecl*>(&d))      return "type";
    if (dynamic_cast<const InterfaceDecl*>(&d)) return "interface";
    return "";
}

// feature-21 P8（B4）：注解器（`#fun` 返回 `Code`）的 `#where` ⇒ 可贴目标集合。
//   语义：`#where { fun }` ⇒ 只允许贴在 fun 上；`#where { fun, method }` ⇒ 二者；
//   无 `#where` ⇒ 不限制（全部可贴目标）。
//   ⚠️ 与 `#type` 元数据的 `mountTargets()`（四界，含 type/interface）**分开**：
//   注解器 = 替换目标函数体 ⇒ 只有 fun/method 有体可替换。
inline const std::set<std::string>& annotatorTargets() {
    static const std::set<std::string> k{"fun", "method"};
    return k;
}

inline bool annotatorAllowsTarget(const WhereClause* w, const std::string& target) {
    if (!w || w->items.empty()) return true;
    for (const WhereItem& it : w->items)
        if (it.target == target) return true;
    return false;
}

} // namespace Aura::ct
