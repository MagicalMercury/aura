// ============================================================
// feature-21 Phase 3 · S5：编译期求值遍历 EvalPass（header）
//
// 权威：change.md §4.7（`change.md:1536-1951`）、§4.8（`:1956-2033`）
// 简报：scripts/f21_p3_s5_brief.md
//
// 职责（1A + 2A）：
//   1A：跳过 `isComptimeDecl`（`#fun`/`#type`/`#const`）体、`QuoteExpr`、
//       `MetaConstructExpr`；`#fun` 体由 Evaluator 按需调用。
//   2A：把表达式位的 `#(...)` / `#{...}` / `#f(...)` / `#X.y` 求值并回写成
//       普通字面量 AST；其余位置只递归，不改变语义。
//
// S5 相对 §4.7 的最小适配（见报告 §五）：
//   - `valueToAst` 增加 `(line, col)`：回写的整棵子树都带源位置（S1 二-3）。
//   - `RecordExpr::typeArgs` 由类型串解析成真实 `TypeExpr`（S1 二-2），
//     嵌套 `[T]` / `Foo<Bar<int>>` 不再被压平。
// ============================================================

#pragma once
#include "DeclIndex.h"
#include "Evaluator.h"
#include "../AST/AstWalk.h"
#include "../AST/Stmt.h"
#include "../Diag/DiagnosticEngine.h"
#include <cstddef>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Aura::ct {

class MetaRegistry;
class MountTable;
class TypeIndex;

struct EvalPassResult {
    bool ok = true;
    std::size_t replaced = 0;
};

class EvalPass {
public:
    EvalPass(DiagnosticEngine& diag, const DeclIndex& index,
             std::string modulePath, const EvalLimits& limits = EvalLimits());

    // feature-21 Phase 4a §3.1：元数据依赖注入（main 持有 registry / mountTable）。
    void setMetaDeps(const MetaRegistry* registry, MountTable* mounts);
    // feature-21 Phase 5 §7（审查 🔴-4）：类型索引注入 → 传给 Evaluator（条目 id）。
    void setTypeIndex(const TypeIndex* t) { typeIndex_ = t; }
    bool runMetadata(Program& program);        // A + B（带 EvalFailure 捕获）
    bool runExpressions(Program& program);     // C（walkDecls，带 EvalFailure 捕获）
    EvalPassResult run(Program& program);

private:
    void walkMetaValues(Program& program);     // A
    void collectMounts(Program& program);      // B
    // feature-21 Phase 5c（§5.1/B4）：两段式求值——B 阶段收集完挂载记录后，
    // 末尾统一求值 `by #f` 谓词，结果只写回 `MountRecord::byResults`（诊断留 5c-4）。
    void evaluateMountPredicates();
    void evalByForItem(ct::MountRecord& rec, std::size_t itemIndex,
                       const WhereItem& item, std::vector<std::size_t>& path);
    void evalByForBound(ct::MountRecord& rec, std::size_t itemIndex,
                        const Bound& b, std::vector<std::size_t>& path);   // F2：递归传 Bound
    void evalOneBy(ct::MountRecord& rec, std::size_t itemIndex,
                   const std::vector<std::size_t>& path, const Bound& b);
    void handleFailure(const EvalFailure& f);  // 复用 run() 的拼栈逻辑
    bool ensureEvaluator();                    // 延迟创建 + 注入
    bool containsComptimeOnly(const Value& v) const;   // 递归（审查 🔴-2 v3）
    std::string displayNameOfComptimeValue(const Value& v) const;   // 去 \x1f 前缀（§3.6）

    void walkDecls(const Program& program);
    void walkDecl(Decl& decl);
    void walkStmt(Stmt& stmt, const std::set<std::string>& runtimeNames);
    void walkBlock(const BlockStmt& block, const std::set<std::string>& runtimeNames);
    void walkExpr(std::unique_ptr<ASTNode>& slot, const std::set<std::string>& runtimeNames);
    static void collectRuntimeNames(const BlockStmt& block, std::set<std::string>& out);

    // §4.8：值 → 字面量 AST。位置由调用点传入（回写点 = 原表达式的位置）。
    static std::unique_ptr<ASTNode> valueToAst(const Value& v, int line = 0, int col = 0);
    // 类型串 → `TypeExpr`（`[T]` ⇒ `ListType`；`Foo<...>` ⇒ 带 typeArgs 的
    // `NamedType`）。只用于 `RecordExpr::typeArgs` 回写。
    static std::unique_ptr<TypeExpr> typeExprFromString(const std::string& text, int line, int col);

    DiagnosticEngine& diag_;
    const DeclIndex& index_;
    std::string modulePath_;
    EvalLimits limits_;
    std::unique_ptr<Evaluator> evaluator_;
    std::set<std::string> moduleRuntimeNames_;
    bool ok_ = true;
    std::size_t replaced_ = 0;

    // feature-21 Phase 4a §3.1：元数据依赖与阶段（A = Meta，C = Expr）。
    const MetaRegistry* metaRegistry_ = nullptr;
    MountTable* mountTable_ = nullptr;
    // feature-21 Phase 5 §7：类型索引（`ensureEvaluator` 注入 Evaluator）。
    const TypeIndex* typeIndex_ = nullptr;
    enum class Phase { Meta, Expr } phase_ = Phase::Expr;
};

} // namespace Aura::ct
