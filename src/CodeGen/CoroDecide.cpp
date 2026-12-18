#include "CodeGen.h"
#include "../Metadata/CoroAnalysis.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"

namespace Aura {

namespace {

// 旧 CodeGen 路径的 CoroLookup：按旧 coroutineFunctions_ 集合查名（行为不变）。
//   · fnIsCoro：源码名直查旧集合；
//   · methodIsCoro：复刻旧 coroFns_ 查法 —— RecordSemType（canonicalName 截 '<' 前）/
//     EnumSemType（name）拼 "Receiver.method" 查 coroutineFunctions_；其它 false。
meta::CoroLookup legacyCoroLookup(const std::set<std::string>& coroFns) {
    meta::CoroLookup lk;
    lk.fnIsCoro = [&coroFns](const std::string& n) -> bool {
        return coroFns.contains(n);
    };
    lk.methodIsCoro = [&coroFns](const SemType* rt, const std::string& m) -> bool {
        if (!rt) return false;
        if (auto* r = dynamic_cast<const RecordSemType*>(rt)) {
            std::string recvKey = r->canonicalName;
            size_t lt = recvKey.find('<');
            if (lt != std::string::npos) recvKey = recvKey.substr(0, lt);
            if (!recvKey.empty() && coroFns.contains(recvKey + "." + m)) return true;
        }
        if (auto* en = dynamic_cast<const EnumSemType*>(rt)) {
            if (!en->name.empty() && coroFns.contains(en->name + "." + m)) return true;
        }
        return false;
    };
    return lk;
}

} // namespace

// ============================================================
// 协程判定（plan §4.8）
//
// 决策算法：
//   1. 扫描函数体所有调用表达式和 spawn 块
//   2. 若调用了返回 task<T> 的运行时原语，或调用了
//      已被标记为协程的用户函数 → 协程
//   3. 若未发现任何挂起点 → 普通函数
//   4. 标记了 throws 的函数若无挂起点 → 保持普通函数
//
// ⚠️ 批 2（feature-24）：CoroScanner 已上移到 src/Metadata/CoroAnalysis.{h,cpp}；
//    本文件的 4 个入口只把旧的 coroutineFunctions_ 集合换成 CoroLookup 回调，
//    行为不变（固定点迭代仍在 CodeGen.cpp，批 5 再迁）。
// ============================================================

CoroDecision CodeGenerator::decideCoro(const FunDecl& decl) const {
    if (!decl.body) return CoroDecision::Plain;
    // Bug 2-A: 外层函数返回函数类型（fun -> T，映射为 std::function）时，
    // 闭包作为返回值生成普通 lambda，闭包体内挂起点不传播（否则外层被误判为协程，
    // 生成 task<std::function<...>>，与 std::function 无法容纳协程 lambda 冲突）
    bool skipClosure = decl.returnType
        && dynamic_cast<const FunctionType*>(decl.returnType.get()) != nullptr;
    meta::CoroScanner scanner(legacyCoroLookup(coroutineFunctions_), ioSync_, skipClosure);
    if (scanner.scan(*decl.body))
        return CoroDecision::Coroutine;
    return CoroDecision::Plain;
}

CoroDecision CodeGenerator::decideCoro(const MethodDecl& decl) const {
    if (!decl.body) return CoroDecision::Plain;
    bool skipClosure = decl.returnType
        && dynamic_cast<const FunctionType*>(decl.returnType.get()) != nullptr;
    meta::CoroScanner scanner(legacyCoroLookup(coroutineFunctions_), ioSync_, skipClosure);
    if (scanner.scan(*decl.body))
        return CoroDecision::Coroutine;
    return CoroDecision::Plain;
}

// feature-24 批 5：`ifaceNameForMethod` 已删除（全仓无调用；接口默认方法协程判定
//   改由 `env_.isCoroutineMethod` 从 summary 查询）。

bool CodeGenerator::decideCoro(const BlockStmt& body) const {
    meta::CoroScanner scanner(legacyCoroLookup(coroutineFunctions_), ioSync_, /*skipClosureBody=*/false);
    return scanner.scan(body);
}

// bug-78：闭包体「是否含挂起点」判定（genFunExpr 的 closureIsCoro 用）。
// 复用 CoroScanner（与具名函数/方法同源判据），并注入闭包侧信号集：
//   - closureTaskVars_ / coroClosureNames_：调用其它协程闭包（co_await d(...)）
//   - channel send/receive、io.async 方法：纯挂起表达式（体内无 io.xxx 语句）
//   - 嵌套 FunExpr 穿透：外层闭包体内定义的协程闭包，其挂起点传播至外层
//     （CoroScanner::visit(FunExpr) 已递归扫描闭包体）
// 与旧 IoDetector（仅识别语句级 io.xxx MethodCallExpr）相比，消除全部漏判面。
bool CodeGenerator::closureBodyIsCoro(const BlockStmt& body) const {
    // feature-24 批 5：闭包体协程扫描改从 summary 查询（本地/导入统一；不再依赖
    //   coroutineFunctions_ 旧集合）。方法与旧 legacyCoroLookup 同口径：RecordSemType
    //   （canonicalName 截 '<' 前）/ EnumSemType（name）；其它 false。
    meta::CoroLookup lk;
    lk.fnIsCoro = [this](const std::string& n) -> bool {
        return env_.isCoroutineFn(n);
    };
    lk.methodIsCoro = [this](const SemType* rt, const std::string& m) -> bool {
        if (!rt) return false;
        if (auto* r = dynamic_cast<const RecordSemType*>(rt)) {
            std::string recvKey = r->canonicalName;
            size_t lt = recvKey.find('<');
            if (lt != std::string::npos) recvKey = recvKey.substr(0, lt);
            return !recvKey.empty() && env_.isCoroutineMethod(recvKey, m);
        }
        if (auto* en = dynamic_cast<const EnumSemType*>(rt))
            return !en->name.empty() && env_.isCoroutineMethod(en->name, m);
        return false;
    };
    meta::CoroScanner scanner(std::move(lk), ioSync_, /*skipClosureBody=*/false,
                              &closureTaskVars_, &coroClosureNames_);
    return scanner.scan(body);
}

} // namespace Aura
