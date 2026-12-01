#pragma once
// feature-21 Phase 6（B2）：注解器应用 + 织入 + 语句位 Code 注入。
// 位置：EvalPass A+B 之后、C 之前（main.cpp）。
#include <map>          // H3：bindArgs 的 std::map
#include <string>
#include <vector>
#include "DeclIndex.h"
#include "Evaluator.h"
#include "MountTable.h" // H3：ct::MountRecord 的完整定义（按值定义）
#include "Value.h"
#include "../AST/Stmt.h"
#include "../Diag/DiagnosticEngine.h"

namespace Aura { struct Program; }
namespace Aura::ct {
class MetaRegistry;
class MountTable;
class TypeIndex;

class AnnotatePass {
public:
    AnnotatePass(DiagnosticEngine& diag, const DeclIndex& index, std::string modulePath,
                 const MetaRegistry* registry, const MountTable* mounts,
                 const TypeIndex* typeIndex);
    // 返回 false = 有诊断
    bool run(Program& program);

private:
    // 语句位 Code 注入（R4/戊）；C7：递归进入所有嵌套 block
    void injectSplice(Decl& d);
    bool spliceInBlock(BlockStmt& b);
    // H6：语句位 `#c` 的「Code 生产者」识别（D1/D2/D21）
    const FunDecl* resolveCodeProducer(const MetaCallExpr& mc);
    // 注解器应用（B 部分）
    void applyAnnotators(Decl& d);
    void applyOne(FunDecl& f, const MetaCallExpr& mc);
    // D18：`#fun`/method 体内的 CodeSpliceStmt
    void scanComptimeBodies(Decl& d);
    // 实参绑定（D4/D5/D13/D14/D21）；返回不含 target 的业务实参
    std::vector<Value> bindArgs(const MetaCallExpr& mc, const FunDecl& ann,
                                const std::string& targetParam);

    DiagnosticEngine& diag_;
    const DeclIndex& index_;
    std::string modulePath_;
    const MetaRegistry* metaRegistry_;
    const MountTable* mounts_;
    const TypeIndex* typeIndex_;
    Evaluator ev_;                    // C2：自建 Evaluator（N2），走构造初始化列表
    bool ok_ = true;
};
}
