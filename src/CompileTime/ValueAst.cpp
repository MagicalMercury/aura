// ============================================================
// feature-21 Phase 6 · H2：编译期 Value → 运行期 AST 字面量（实现）
//
// 权威：change.md §2.3（迁移自 EvalPass：匿名 namespace 的
//   trimCopy / splitTopLevel / hasTopLevel + valueToAst / typeExprFromString，
//   逐字搬运，只去掉 `EvalPass::` 前缀并改成同文件直接递归）。
// ============================================================

#include "ValueAst.h"
#include "Value.h"
#include "../AST/Expr.h"
#include "../AST/Type.h"

#include <memory>
#include <string>
#include <vector>

namespace Aura::ct {

namespace {

std::string trimCopy(const std::string& s) {
    const std::size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    const std::size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

// 在顶层分隔符处切分（忽略 <> / [] / () 内部的逗号或竖线）
std::vector<std::string> splitTopLevel(const std::string& s, const char sep) {
    std::vector<std::string> out;
    int depth = 0;
    std::string cur;
    for (const char c : s) {
        if (c == '<' || c == '[' || c == '(') ++depth;
        else if (c == '>' || c == ']' || c == ')') --depth;
        if (c == sep && depth == 0) {
            out.push_back(trimCopy(cur));
            cur.clear();
            continue;
        }
        cur.push_back(c);
    }
    out.push_back(trimCopy(cur));
    return out;
}

bool hasTopLevel(const std::string& s, const char sep) {
    int depth = 0;
    for (const char c : s) {
        if (c == '<' || c == '[' || c == '(') ++depth;
        else if (c == '>' || c == ']' || c == ')') --depth;
        else if (c == sep && depth == 0) return true;
    }
    return false;
}

} // namespace

std::unique_ptr<TypeExpr> typeExprFromString(const std::string& text,
                                             const int line, const int col) {
    std::string s = trimCopy(text);
    if (s.empty()) return nullptr;

    // 联合类型：`int | string`（顶层竖线）
    if (hasTopLevel(s, '|')) {
        auto u = std::make_unique<UnionType>();
        for (const auto& part : splitTopLevel(s, '|')) {
            if (auto t = typeExprFromString(part, line, col)) u->types.push_back(std::move(t));
        }
        u->line = line;
        u->col = col;
        return u;
    }
    // 列表类型：`[T]`
    if (s.size() >= 2 && s.front() == '[' && s.back() == ']') {
        auto l = std::make_unique<ListType>();
        l->elementType = typeExprFromString(s.substr(1, s.size() - 2), line, col);
        l->line = line;
        l->col = col;
        return l;
    }
    // 泛型实例化：`Foo<A, B>`（右尖括号收尾，内部允许嵌套）
    if (const std::size_t lp = s.find('<'); lp != std::string::npos && s.back() == '>') {
        auto n = std::make_unique<NamedType>();
        n->name = trimCopy(s.substr(0, lp));
        for (const auto& part : splitTopLevel(s.substr(lp + 1, s.size() - lp - 2), ',')) {
            auto t = typeExprFromString(part, line, col);
            if (t) n->typeArgs.push_back(std::move(t));
        }
        n->line = line;
        n->col = col;
        return n;
    }
    auto n = std::make_unique<NamedType>();
    n->name = s;
    n->line = line;
    n->col = col;
    return n;
}

std::unique_ptr<ASTNode> valueToAst(const Value& v, const int line, const int col) {
    switch (v.kind) {
        case Value::Kind::Int: {
            auto n = std::make_unique<IntLiteral>();
            n->value = v.i;
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::Float: {
            auto n = std::make_unique<FloatLiteral>();
            n->value = v.f;
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::Bool: {
            auto n = std::make_unique<BoolLiteral>();
            n->value = v.b;
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::String: {
            auto n = std::make_unique<StringLiteral>();
            n->value = v.s;
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::None: {
            auto n = std::make_unique<NoneLiteral>();
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::List: {
            auto n = std::make_unique<ListExpr>();
            for (const auto& e : v.elems) n->elements.push_back(valueToAst(e, line, col));
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::Record: {
            auto n = std::make_unique<RecordExpr>();
            n->typeName = v.s;
            for (std::size_t k = 0; k < v.elems.size(); ++k) {
                RecordField f;
                f.name = k < v.names.size() ? v.names[k] : std::string();
                f.value = valueToAst(v.elems[k], line, col);
                n->fields.push_back(std::move(f));
            }
            // S5（S1 二-2）：typeArgs 由类型串解析成真实 TypeExpr，
            // `Box<Box<int>>` / `[int]` 不再被压平成裸名。
            if (v.type) for (const auto& ta : v.type->typeArgs) {
                if (auto t = typeExprFromString(ta, line, col)) n->typeArgs.push_back(std::move(t));
            }
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::Enum: {
            auto obj = std::make_unique<Identifier>();
            obj->name = v.s;
            obj->line = line; obj->col = col;
            auto n = std::make_unique<MemberAccessExpr>();
            n->object = std::move(obj);
            n->member = v.variant;
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::Optional: {
            auto callee = std::make_unique<Identifier>();
            callee->name = v.hasValue ? "some" : "none";
            callee->line = line; callee->col = col;
            auto n = std::make_unique<CallExpr>();
            n->callee = std::move(callee);
            if (v.hasValue && !v.elems.empty())
                n->args.push_back(valueToAst(v.elems.front(), line, col));
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::Union: {
            if (v.elems.empty()) {
                auto n = std::make_unique<NoneLiteral>();
                n->line = line; n->col = col;
                return n;
            }
            return valueToAst(v.elems.front(), line, col);
        }
    }
    auto n = std::make_unique<NoneLiteral>();
    n->line = line; n->col = col;
    return n;
}

} // namespace Aura::ct
