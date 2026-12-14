#pragma once
// feature-21 Phase 6（B2）：注解器应用 + 织入 + 语句位 Code 注入。
// 位置：EvalPass A+B 之后、C 之前（main.cpp）。
#include <map>          // H3：bindArgs 的 std::map
#include <memory>       // P8 阶段 5：makeClosure 返回 shared_ptr<FunExpr>
#include <string>
#include <vector>
#include "DeclIndex.h"
#include "Evaluator.h"
#include "MountTable.h" // H3：ct::MountRecord 的完整定义（按值定义）
#include "Value.h"
#include "../AST/Stmt.h"
#include "../Diag/DiagnosticEngine.h"

namespace Aura {
struct Program;
struct FunExpr;
}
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
    // feature-21 P8（B5）阶段 5：注解器目标视图 —— fun 与 method 共用一条织入路径。
    //   `selfName` 非空 ⇒ method：闭包前置 `self` 形参（`target.func()` 的展开依赖它）。
    struct AnnotTargetView {
        const Decl*                 decl    = nullptr;
        std::vector<Param>*         params  = nullptr;   // FunDecl::params / MethodDecl::params
        std::unique_ptr<BlockStmt>* body    = nullptr;
        bool                        throws  = false;
        const TypeExpr*             retType = nullptr;
        std::string                 selfName;            // 非空 = method：闭包前置 self 形参
        std::string                 selfType;            // 方法接收者的 Aura 类型名
    };
    static AnnotTargetView viewOf(Decl& d);
    static std::shared_ptr<FunExpr> makeClosure(const AnnotTargetView& v);
    // 语句位 Code 注入（R4/戊）；C7：递归进入所有嵌套 block
    void injectSplice(Decl& d);
    bool spliceInBlock(BlockStmt& b);
    // H6：语句位 `#c` 的「Code 生产者」识别（D1/D2/D21）
    const FunDecl* resolveCodeProducer(const MetaCallExpr& mc) const;
    // 注解器应用（B 部分）：P8 阶段 5 起 fun / method 两目标共用 `applyOne(Decl&, ...)`。
    void applyAnnotators(Decl& d);
    void applyOne(Decl& d, const MetaCallExpr& mc);
    // D18：`#fun`/method 体内的 CodeSpliceStmt
    void scanComptimeBodies(Decl& d) const;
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
