#pragma once
// feature-21 Phase 6（Part A）：`Aura{...}` 的作用域感知名字替换。
// 归 Part A（H5）——Evaluator::evalQuote 依赖它，必须与 B 部分解耦。
#include <memory>
#include <set>          // C1：scopes_ 用 std::set
#include <string>
#include <vector>
#include "../AST/Stmt.h"
#include "../Diag/DiagnosticEngine.h"   // 偏差（§2.10 C1）：DiagnosticEngine 在 Aura 命名空间，
                                        // `class DiagnosticEngine;` 前置声明会声明出 Aura::ct::DiagnosticEngine

namespace Aura::ct {
class Env;
struct Value;           // C1：Value 只需前置声明（参数/返回都是引用）

class QuoteSubstitute {
public:
    QuoteSubstitute(const Env& env, const Env* frame,
                    std::string targetParam, DiagnosticEngine& diag);
    // 返回 false = 已产生诊断（调用方不再产出 Code 值）
    bool run(BlockStmt& body);
private:
    bool expr(std::unique_ptr<ASTNode>& slot);
    bool stmt(Stmt& s);
    bool block(BlockStmt& b);                       // 已压入作用域
    bool visible(const std::string& name, Value& out) const;
    bool shadowed(const std::string& name) const;
    static bool isTarget(const Value& v);            // H1：不用 static（与 .cpp 定义一致）

    const Env& env_;
    const Env* frame_;
    std::string targetParam_;
    DiagnosticEngine& diag_;
    std::vector<std::set<std::string>> scopes_;
    bool ok_ = true;
};
}
