#include "CgExprEmitter.h"
#include "../Metadata/CoroAnalysis.h"
#include "../Sema/SemType.h"

namespace Aura {

// ============================================================
// 闭包体挂起点判定（feature-24 批 6：旧 `decideCoro` 3 重载与 `legacyCoroLookup`
//   已删除；具名函数/方法协程事实全部来自 ModuleSummary）。
//
// bug-78：闭包体「是否含挂起点」判定（genFunExpr 的 closureIsCoro 用）。
// 复用 CoroScanner（与具名函数/方法同源判据），并注入闭包侧信号集：
//   - C.syms.closureTaskVars_ / C.syms.coroClosureNames_：调用其它协程闭包（co_await d(...)）
//   - channel send/receive、io.async 方法：纯挂起表达式（体内无 io.xxx 语句）
//   - 嵌套 FunExpr 穿透：外层闭包体内定义的协程闭包，其挂起点传播至外层
//     （CoroScanner::visit(FunExpr) 已递归扫描闭包体）
// 与旧 IoDetector（仅识别语句级 io.xxx MethodCallExpr）相比，消除全部漏判面。
// ============================================================
bool CgExprEmitter::closureBodyIsCoro(const BlockStmt& body) const {
    // feature-24 批 5：闭包体协程扫描改从 summary 查询（本地/导入统一）。
    // 方法与旧实现同口径：RecordSemType（canonicalName 截 '<' 前）/ EnumSemType（name）。
    meta::CoroLookup lk;
    lk.fnIsCoro = [this](const std::string& n) -> bool {
        return C.env->isCoroutineFn(n);
    };
    lk.methodIsCoro = [this](const SemType* rt, const std::string& m) -> bool {
        if (!rt) return false;
        if (auto* r = dynamic_cast<const RecordSemType*>(rt)) {
            std::string recvKey = r->canonicalName;
            size_t lt = recvKey.find('<');
            if (lt != std::string::npos) recvKey = recvKey.substr(0, lt);
            return !recvKey.empty() && C.env->isCoroutineMethod(recvKey, m);
        }
        if (auto* en = dynamic_cast<const EnumSemType*>(rt))
            return !en->name.empty() && C.env->isCoroutineMethod(en->name, m);
        return false;
    };
    meta::CoroScanner scanner(std::move(lk), C.mod.ioSync_, /*skipClosureBody=*/false,
                              &C.syms.closureTaskVars_, &C.syms.coroClosureNames_);
    return scanner.scan(body);
}

} // namespace Aura
