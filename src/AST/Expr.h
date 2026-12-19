#pragma once

#include "ASTNode.h"
#include "Type.h"
#include <cstdint>
#include <memory>
#include <ostream>
#include <string>
#include <vector>

namespace Aura {

// ============================================================
// Expr ─ 表达式节点
// ============================================================

struct IntLiteral final : ASTNode {
    int64_t value = 0;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<IntLiteral>();
        n->value = value; n->line = line; n->col = col;
        return n;
    }
};

struct FloatLiteral final : ASTNode {
    double value = 0.0;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<FloatLiteral>();
        n->value = value; n->line = line; n->col = col;
        return n;
    }
};

struct StringLiteral final : ASTNode {
    std::string value;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<StringLiteral>();
        n->value = value; n->line = line; n->col = col;
        return n;
    }
};

struct BoolLiteral final : ASTNode {
    bool value = false;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<BoolLiteral>();
        n->value = value; n->line = line; n->col = col;
        return n;
    }
};

struct NoneLiteral final : ASTNode {
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<NoneLiteral>();
        n->line = line; n->col = col;
        return n;
    }
};

struct Identifier final : ASTNode {
    std::string name;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<Identifier>();
        n->name = name; n->line = line; n->col = col;
        return n;
    }
};

struct ListExpr final : ASTNode {
    std::vector<std::unique_ptr<ASTNode>> elements;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<ListExpr>();
        for (auto& e : elements)
            n->elements.push_back(e ? e->clone() : nullptr);
        n->line = line; n->col = col;
        return n;
    }
};

struct RecordField {
    std::string name;
    std::unique_ptr<ASTNode> value;
};

struct RecordExpr final : ASTNode {
    // #5：具名 record 字面量 `Point { x = 1, y = 2 }` 的类型名；空 = 匿名
    // （`{ x = 1 }`）。类型身份由 typeName 显式给出，Sema 据此查符号表构造带
    // canonicalName 的 RecordSemType（CodeGen 走 gc_alloc 而非 designated init）。
    std::string typeName;
    std::vector<RecordField> fields;
    // bug-51：record 字面量显式类型实参（仿 CallExpr）——`Box<int> { value = 7 }`，
    // 空 = 未使用（与 N2 调用 `B<int>(...)` 的 typeArgs 分工：`{` 形态归本字段）
    std::vector<std::unique_ptr<TypeExpr>> typeArgs;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<RecordExpr>();
        n->typeName = typeName;
        for (const auto& [name, value] : fields) {
            RecordField rf;
            rf.name = name;
            rf.value = value ? value->clone() : nullptr;
            n->fields.push_back(std::move(rf));
        }
        for (auto& t : typeArgs)
            n->typeArgs.emplace_back(t ? std::unique_ptr<TypeExpr>(dynamic_cast<TypeExpr*>(t->clone().release())) : nullptr);
        n->line = line; n->col = col;
        return n;
    }
};

// ============================================================
// feature-21：编译期元数据表达式（Phase 1 只解析）
// ============================================================
struct MetaConstructExpr final : ASTNode {
    std::string typeName;
    // feature-24 批 8（A11，D1）：`#mod.T{...}` 的限定前缀段（源码顺序；末段仍为 typeName）。
    //   旧的非限定构造 `#T{...}` 恒为空 ⇒ 既有行为逐字不变。仅 Parser 按语法形状收集，
    //   求值期经 CrossModuleContext 的 import 表解析 base 模块。
    std::vector<std::string> qualifier;
    // bug-185（外审 B，批 7）：`#Container<int>{ ... }` 的显式类型实参（可省略）。
    // 旧式 `#Container{ ... }` 恒为空 ⇒ 既有行为逐字不变（与 MetaCallExpr::typeArgs 同形态）。
    std::vector<std::unique_ptr<TypeExpr>> typeArgs;
    std::vector<RecordField> fields;   // 复用 { name, value }

    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<MetaConstructExpr>();
        n->typeName = typeName;
        n->qualifier = qualifier;
        for (auto& t : typeArgs)
            n->typeArgs.emplace_back(t ? std::unique_ptr<TypeExpr>(dynamic_cast<TypeExpr*>(t->clone().release())) : nullptr);
        for (auto& f : fields) {
            RecordField c;
            c.name = f.name;
            c.value = f.value ? f.value->clone() : nullptr;
            n->fields.push_back(std::move(c));
        }
        n->line = line; n->col = col;
        return n;
    }
};

struct EvalExpr final : ASTNode {                 // #(expr)
    std::unique_ptr<ASTNode> expr;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<EvalExpr>();
        if (expr) n->expr = expr->clone();
        n->line = line; n->col = col;
        return n;
    }
};

struct MetaValueRefExpr final : ASTNode {         // #c
    std::string name;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<MetaValueRefExpr>();
        n->name = name; n->line = line; n->col = col;
        return n;
    }
};

struct MetaCallExpr final : ASTNode {             // #f(...) / #X{...}.m(...)
    std::unique_ptr<ASTNode> callee;
    // feature-21 Phase 3（L1）：`#f<int>(...)` 的显式类型实参（可省略）。
    // 旧式 `#f(...)` 恒为空 ⇒ 既有行为逐字不变。
    std::vector<std::unique_ptr<TypeExpr>> typeArgs;
    std::vector<std::unique_ptr<ASTNode>> args;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<MetaCallExpr>();
        if (callee) n->callee = callee->clone();
        for (auto& t : typeArgs)
            n->typeArgs.emplace_back(t ? std::unique_ptr<TypeExpr>(dynamic_cast<TypeExpr*>(t->clone().release())) : nullptr);
        for (auto& a : args) n->args.push_back(a ? a->clone() : nullptr);
        n->line = line; n->col = col;
        return n;
    }
};

struct MetaMemberExpr final : ASTNode {           // #CFG.priority / #reflect.target
    std::unique_ptr<ASTNode> base;
    std::string member;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<MetaMemberExpr>();
        if (base) n->base = base->clone();
        n->member = member; n->line = line; n->col = col;
        return n;
    }
};

struct BinaryExpr final : ASTNode {
    std::string op;
    std::unique_ptr<ASTNode> left;
    std::unique_ptr<ASTNode> right;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<BinaryExpr>();
        n->op = op;
        n->left  = left  ? left->clone()  : nullptr;
        n->right = right ? right->clone() : nullptr;
        n->line = line; n->col = col;
        return n;
    }
};

struct ConditionalExpr final : ASTNode {
    std::unique_ptr<ASTNode> cond;
    std::unique_ptr<ASTNode> thenBranch;
    std::unique_ptr<ASTNode> elseBranch;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<ConditionalExpr>();
        n->cond       = cond       ? cond->clone()       : nullptr;
        n->thenBranch = thenBranch ? thenBranch->clone() : nullptr;
        n->elseBranch = elseBranch ? elseBranch->clone() : nullptr;
        n->line = line; n->col = col;
        return n;
    }
};

struct UnaryExpr final : ASTNode {
    std::string op;
    std::unique_ptr<ASTNode> operand;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<UnaryExpr>();
        n->op = op;
        n->operand = operand ? operand->clone() : nullptr;
        n->line = line; n->col = col;
        return n;
    }
};

struct CallExpr final : ASTNode {
    std::unique_ptr<ASTNode> callee;
    std::vector<std::unique_ptr<ASTNode>> args;
    // 调用点显式类型实参（N2）：B<int>(...) / M<int, string>(...) — 显式给泛型实参，
    // 空 = 未使用显式类型实参（普通调用，泛型由实参推导 / 期望类型绑定）
    std::vector<std::unique_ptr<TypeExpr>> typeArgs;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<CallExpr>();
        n->callee = callee ? callee->clone() : nullptr;
        for (auto& a : args) n->args.push_back(a ? a->clone() : nullptr);
        for (auto& t : typeArgs)
            n->typeArgs.emplace_back(t ? std::unique_ptr<TypeExpr>(dynamic_cast<TypeExpr*>(t->clone().release())) : nullptr);
        n->line = line; n->col = col;
        return n;
    }
};

struct MethodCallExpr final : ASTNode {
    std::unique_ptr<ASTNode> object;
    std::string method;
    std::vector<std::unique_ptr<ASTNode>> args;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<MethodCallExpr>();
        n->object = object ? object->clone() : nullptr;
        n->method = method;
        for (auto& a : args) n->args.push_back(a ? a->clone() : nullptr);
        n->line = line; n->col = col;
        return n;
    }
};

struct MemberAccessExpr final : ASTNode {
    std::unique_ptr<ASTNode> object;
    std::string member;
    // enum 变体访问标记（change.md §4.4-④ 改动 8）：**由 Sema 置位**——当且仅当
    // `object` 解析为**类型名**（`SymKind::TypeAlias` + `EnumSemType`）且 `member` 命中
    // 该 enum 的 variant 表时为 true。CodeGen 依此生成 `Enum::Variant`（§4.4-⑪）。
    // ⚠️ 换掉「名字在 enumTypeNames_ 里」的纯名字判据（E-1）：影子变量
    //    `let Color = {...}` 之后 `Color.x` 在 Sema 侧解析为**变量** ⇒ 标记保持 false
    //    ⇒ 按值语义生成，不再静默错生成 `Color::x`。
    bool enumVariantAccess = false;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<MemberAccessExpr>();
        n->object = object ? object->clone() : nullptr;
        n->member = member;
        n->enumVariantAccess = enumVariantAccess;   // 必须一并拷贝
        n->line = line; n->col = col;
        return n;
    }
};

struct IndexExpr final : ASTNode {
    std::unique_ptr<ASTNode> object;
    std::unique_ptr<ASTNode> index;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<IndexExpr>();
        n->object = object ? object->clone() : nullptr;
        n->index  = index  ? index->clone()  : nullptr;
        n->line = line; n->col = col;
        return n;
    }
};

struct AssignExpr final : ASTNode {
    std::unique_ptr<ASTNode> target;
    std::unique_ptr<ASTNode> value;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<AssignExpr>();
        n->target = target ? target->clone() : nullptr;
        n->value  = value  ? value->clone()  : nullptr;
        n->line = line; n->col = col;
        return n;
    }
};

struct ErrorPropagationExpr final : ASTNode {
    std::unique_ptr<ASTNode> expr;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<ErrorPropagationExpr>();
        n->expr = expr ? expr->clone() : nullptr;
        n->line = line; n->col = col;
        return n;
    }
};

struct PipeExpr final : ASTNode {
    std::unique_ptr<ASTNode> left;
    std::unique_ptr<ASTNode> right;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<PipeExpr>();
        n->left  = left  ? left->clone()  : nullptr;
        n->right = right ? right->clone() : nullptr;
        n->line = line; n->col = col;
        return n;
    }
};

} // namespace Aura
