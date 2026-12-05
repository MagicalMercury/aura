#pragma once
// feature-21 Phase 6（H2）：编译期 Value → 运行期 AST 字面量。
// 从 EvalPass 迁出（原为 private static），供 Evaluator / QuoteSubstitute 共用。
#include <memory>
#include <string>

namespace Aura {
struct ASTNode;
struct TypeExpr;
}
namespace Aura::ct {
struct Value;

// 值 → 字面量 AST。位置由调用点传入（回写点 = 原表达式的位置）。
std::unique_ptr<ASTNode> valueToAst(const Value& v, int line = 0, int col = 0);
// 类型串 → TypeExpr（`[T]` ⇒ ListType；`Foo<...>` ⇒ 带 typeArgs 的 NamedType）。
std::unique_ptr<TypeExpr> typeExprFromString(const std::string& text, int line, int col);
}
