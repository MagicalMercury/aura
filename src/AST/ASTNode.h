#pragma once

#include "../Sema/SemType.h"
#include <ostream>
#include <memory>

namespace Aura {

// ============================================================
// ASTNode ─ 所有 AST 节点基类
// ============================================================
struct ASTNode {
    virtual ~ASTNode() = default;
    virtual void print(std::ostream& os, int indent = 0) const = 0;
    [[nodiscard]] virtual std::unique_ptr<ASTNode> clone() const = 0;
    int line = 0;
    int col = 0;

    // 类型标注：SemAnalyzer 在分析阶段设置，CodeGen 在翻译阶段读取
    // 所有权归 SemAnalyzer，CodeGen 只读访问，clone() 自动重置为 nullptr
    const SemType* inferredType = nullptr;

    // bug-177：本节点是「引述展开（unquote splice）」产出的**新副本**。
    //   用途：Sema 的「同作用域重复声明」检查只对引述展开生效 ——
    //   语言**允许**用户手写同作用域 shadowing（test/sema/test_sema_types.cpp
    //   的 SemaTypes.ShadowingAllowed 锁定），但引述展开制造的撞名是**意外冲突**
    //   （用户看不到展开后的名字）⇒ 报诊断而不是静默生成重复声明。
    //   由 ExpandConst 的 spliceStmts / spliceDecls 在投递前置位；
    //   clone() 默认不复制（拼接点对被 clone 的副本显式设置）。
    bool fromQuote = false;
};

inline void printIndent(std::ostream& os, int indent) {
    for (int i = 0; i < indent; ++i) os << "  ";
}

} // namespace Aura
