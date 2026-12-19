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
    // feature-24 批 8（C2）：`by #f` 谓词后置 —— `runMetadata` 只做 A+B（全模块收集挂载记录）；
    //   main 在全部模块 A+B 完成后按 orderedModules 调用本方法求值（只对 rec.modulePath ==
    //   modulePath 的记录），结果只写回 `MountRecord::byResults`（谓词失败仍由 Sema 报）。
    bool evaluatePredicatesForModule(const std::string& modulePath);
    bool runExpressions(Program& program);     // C（walkDecls，带 EvalFailure 捕获）
    EvalPassResult run(Program& program);

private:
    void walkMetaValues(Program& program);     // A
    void collectMounts(Program& program);      // B
    // feature-21 Phase 5c（§5.1/B4）：两段式求值——B 阶段收集完挂载记录后，
    // 由 `evaluatePredicatesForModule` 统一求值 `by #f` 谓词，结果只写回
    // `MountRecord::byResults`（诊断留 5c-4）。
    void evalByForItem(ct::MountRecord& rec, std::size_t itemIndex,
                       const WhereItem& item, std::vector<std::size_t>& path);
    void evalByForBound(ct::MountRecord& rec, std::size_t itemIndex,
                        const Bound& b, std::vector<std::size_t>& path);   // F2：递归传 Bound
    void evalOneBy(ct::MountRecord& rec, std::size_t itemIndex,
                   const std::vector<std::size_t>& path, const Bound& b) const;
    void handleFailure(const EvalFailure& f);  // 复用 run() 的拼栈逻辑
    bool ensureEvaluator();                    // 延迟创建 + 注入
    static bool containsComptimeOnly(const Value& v);   // 递归（审查 🔴-2 v3）
    static std::string displayNameOfComptimeValue(const Value& v);   // 去 \x1f 前缀（§3.6）

    void walkDecls(const Program& program);
    void walkDecl(Decl& decl);
    // feature-21 P8（B7/F23）：递归下钻类型槽里的表达式位（数组长度 / 泛型实参里的 `#const`）。
    static void walkTypeExpr(TypeExpr* t);
    void walkStmt(Stmt& stmt, const std::set<std::string>& runtimeNames);
    void walkBlock(const BlockStmt& block, const std::set<std::string>& runtimeNames);
    void walkExpr(std::unique_ptr<ASTNode>& slot, const std::set<std::string>& runtimeNames);
    static void collectRuntimeNames(const BlockStmt& block, std::set<std::string>& out);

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
