#include "CgStmtEmitter.h"
#include "CodeGen.h"
#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgExprEmitter.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"
#include <functional>
#include <sstream>

namespace Aura {

namespace {

// bug-03/bug-04：空列表兜底作用域守卫——仅在生成 return 语句的返回表达式期间启用
// ctx().ret.cppType 兜底（genListExpr 空列表分支用 C.fn.inReturnValueCtx_ 判定）。
// RAII 构造置位 / 析构恢复，覆盖 genReturnStmt 全部提前 return 路径；非 return 上下文
// （无标注 let / 实参 / 字段初始化）不得用返回类型替换现状 ctx().tParams 兜底（守 A==U
// 回归，repro_aeqU）。
struct ReturnValueCtxGuard {
    bool& flag;
    bool  saved;
    explicit ReturnValueCtxGuard(bool& f, bool v) : flag(f), saved(f) { flag = v; }
    ~ReturnValueCtxGuard() { flag = saved; }
};

} // namespace

// ============================================================
// 控制流
// ============================================================

void CgStmtEmitter::genReturnStmt(std::ostream& cpp, const ReturnStmt& stmt,
                                   bool isCoroutine, FunctionGenContext& c) {
    std::string prefix = isCoroutine ? "co_return" : "return";
    // bug-03/bug-04：return 语句上下文标记（无返回表达式的裸 return; 不启用兜底）
    ReturnValueCtxGuard returnValueCtx(C.fn.inReturnValueCtx_, stmt.expr != nullptr);

    // P3b：函数返回"含堆联合"（Variant 指针）且返回值为非联合值时 → 隐式装箱 make_variant<I>
    // 优先于 RecordExpr 特判：record 字面量作为联合变体时经 genRecordExpr 生成 T* 后装箱
    bool returnIsUnion = !c.ret.variantCppTypes.empty() && stmt.expr;
    if (returnIsUnion && !dynamic_cast<const UnionSemType*>(stmt.expr->inferredType)) {
        std::string boxed = C.typeSys->genUnionBoxingImpl(c.ret.variantCppTypes, *stmt.expr, isCoroutine, c);
        if (!boxed.empty()) {
            C.writeLine(cpp, prefix + " " + boxed + ";");
            return;
        }
    }

    // P1-2：函数返回"含 None 变体的全值联合"（std::variant<T..., NoneType>）且
    // return none() → 生成 None 变体值 aura_rt::None（std::variant 由 NoneType 直接
    // 构造），而非 make_none<...>（Optional 指针，类型不匹配）。含堆联合（Variant*）
    // 已由上方 ctx().ret.variantCppTypes 装箱处理；`-> Point|None` 折叠为
    // Optional 的返回由 none() inferredType/ctx().ret.elem 路径（make_none<elem>）处理。
    if (stmt.expr && isNoneCallExpr(*stmt.expr) && c.ret.hasNoneVariant
        && c.ret.variantCppTypes.empty()) {
        C.writeLine(cpp, prefix + " aura_rt::None;");
        return;
    }

    // #1：显式 Optional<X> / 折叠 Point|None 返回类型 + 非 record 返回值 → 装箱。
    //   some(p)（元素接口视图 → record→view）、some(lambda)（→ 显式模板参数）、
    //   裸值 p/7（→ make_optional<X>）、已是 Optional 值（→ 裸返回不装箱）。
    //   record 字面量由下方 RecordExpr 分支处理（其 recType 取自 optElem 更直接）；
    //   none() 已由上方处理；`-> int|None` 全值 variant（非 Optional）不落入。
    if (stmt.expr && !dynamic_cast<const RecordExpr*>(stmt.expr.get())
        && c.ret.cppType.rfind("aura_rt::Optional<", 0) == 0) {
        std::string optElem = CgTypeSystem::optionalElemCpp(c.ret.cppType);
        if (!optElem.empty()) {
            std::string boxed = C.typeSys->genOptionalTargetInit(*stmt.expr, optElem, isCoroutine, c);
            C.writeLine(cpp, prefix + " " + boxed + ";");
            return;
        }
    }

    // #3：返回类型为接口视图（-> Stringer / -> Greetable / -> Comparable<Point>）且
    // 返回值为 record 变量/表达式 → record→view 转换（与 genLetStmt 接口视图 let 同构）。
    // record 字面量由下方 RecordExpr 分支处理；返回值已是视图 → 落兜底直返。
    if (stmt.expr && !dynamic_cast<const RecordExpr*>(stmt.expr.get())
        && C.typeSys->isIfaceViewTypeName(c.ret.cppType)) {
        if (auto* rt = dynamic_cast<const RecordSemType*>(stmt.expr->inferredType);
            rt && !rt->canonicalName.empty()) {
            C.writeLine(cpp, prefix + " " + C.typeSys->genRecordToViewIIFE(
                C.exprs->genExpr(*stmt.expr, isCoroutine, c), rt->canonicalName,
                c.ret.cppType) + ";");
            return;
        }
    }

    // RecordExpr 在 return 语句中 → 生成 gc_alloc + 字段赋值
    if (stmt.expr && dynamic_cast<const RecordExpr*>(stmt.expr.get())) {
        auto* rec = dynamic_cast<const RecordExpr*>(stmt.expr.get());
        // #2：函数返回 Optional（Point|None 折叠 / 显式 Optional<T> 标注，
        // ctx().ret.cppType = aura_rt::Optional<elem>）且返回 record 字面量
        // → 构造 record 后 make_optional<elem>(record) 装箱返回（否则裸返回 T*
        // 与 Optional<T> 返回类型不匹配，C++ 编译失败）
        bool returnIsOptional = c.ret.cppType.find("aura_rt::Optional<") == 0;
        std::string optElem;
        if (returnIsOptional) {
            auto lt = c.ret.cppType.find('<');
            if (auto rt = c.ret.cppType.rfind('>'); lt != std::string::npos && rt != std::string::npos && rt > lt)
                optElem = c.ret.cppType.substr(lt + 1, rt - lt - 1);
            if (optElem.empty()) returnIsOptional = false;  // 提取失败回退原逻辑
        }
        // 优先从表达式 inferredType 取类型，其次从当前函数返回类型
        std::string recType;
        const auto* rs = dynamic_cast<const RecordSemType*>(stmt.expr->inferredType);
        // bug-188（批 8）：**字段类型来源**优先用「声明返回类型」的 SemType（c.ret.declRetSem，
        //   由 fillReturnCtx 从 TypeExpr::inferredType 取得）。理由：
        //   多值返回 `return 5, 1` 且声明 `(Any, int)` 时，RecordExpr.inferredType 是
        //   **按值自身**推断的元组 `{_0: int, _1: int}` —— 用它查字段类型会得到 `int`
        //   而非 `Any`，genRecordFieldValue 因而不进 Any 装箱分支，直赋
        //   `_raw->_0 = 5;`，而 C++ 目标字段是 `aura_rt::reflect::Any`
        //   ⇒ `no match for 'operator=' (operands 'aura_rt::reflect::Any' and 'int')`。
        //   取不到（Sema 未填 / 非 RecordSemType）⇒ 回退值自身，既有行为逐字不变。
        // ⚠️ 只换**字段类型来源**；下方的 recType 串仍按既有判据从 rs/c.ret.cppType 推，
        //    不动（rs 仍是「值的记录类型」，canonicalName 语义属它）。
        const auto* fieldRs = dynamic_cast<const RecordSemType*>(c.ret.declRetSem);
        if (!fieldRs) fieldRs = rs;
        if (returnIsOptional) {
            recType = optElem;
        } else if (rs && !rs->canonicalName.empty()) {
            recType = rs->canonicalName + "*";
        } else {
            recType = c.ret.cppType;
        }
        bool isPtr = false;
        if (recType.size() > 1 && recType.back() == '*') {
            recType.pop_back();
            isPtr = true;
        }
        // 如果是 aura_rt::task<T>，提取 T
        // "aura_rt::task<" 长度为 14：内层 T 起始于下标 14，止于末尾 '>' 前（substr 长度 = size - 15）
        // 原 substr(15, size-16) 偏移 1，会漏掉首字符且多截末尾，此处修正
        if (recType.find("aura_rt::task<") == 0 && recType.size() > 15) {
            recType = recType.substr(14, recType.size() - 15);
            if (!recType.empty() && recType.back() == '*') { recType.pop_back(); isPtr = true; }
        }

        if (isPtr) {
            int recIdx = C.fn.recordAllocCounter_++;
            std::string var = "_rec_" + std::to_string(recIdx);
            C.writeLine(cpp, "auto* _raw = aura_rt::gc_alloc<" + recType
                      + ">(&" + recType + "::_desc);");
            // feature-15 S7-B1（G2 A 类点 #17）：`_raw` 已是裸变量 ⇒ 新分支只需登记帧槽，
            //   `_rec_N` 句柄不再声明；消费点统一走 `handle`（新 = `_raw`，旧 = `_rec_N.get()`）。
            //   A 类为何可切：`_rec_N` 是**生成器内部名**（不进 genIdentifier / 名字集合），
            //   且本语句紧跟 `return`（函数级 `RootFrame` 或所在块的 `Scope` 兜底清槽）。
            const bool g2 = true;   // S9-C7: 旧轨已删，G2 恒生效
            const std::string handle = g2 ? "_raw" : (var + ".get()");
            if (g2) {
                C.writeLine(cpp, "_rf_" + std::to_string(C.fn.currentFrameId_)
                          + ".add((aura_rt::GcObject**)&_raw);");
            } else {
                C.writeLine(cpp, "aura_rt::GcRootHandle<decltype(_raw)> " + var + "(_raw, aura_rt::GcRootScope::ThreadLocal);");
            }
            for (auto& f : rec->fields) {
                // #10：按字段声明类型（fieldRs->fields）装箱（Optional/Variant/Any 字段）；
                // fieldRs 为 nullptr（returnIsOptional 等场景）时直赋不误伤
                // bug-188：fieldRs = 声明返回类型的 SemType，优先于值自身的 rs（见上）
                // #3：接口视图字段（值类型）→ outViewValue 置 true，跳过 GcRootHandle
                bool isViewField = false;
                std::string fval = f.value
                    ? C.typeSys->genRecordFieldValue(fieldRs, *f.value, f.name, isCoroutine, c, &isViewField) : "???";
                bool isHeapF = f.value && C.exprs->isHeapSemType(f.value->inferredType, &c.tParams) && !isViewField;
                bool deferredF = isHeapF && f.value && C.exprs->isDeferredGcRoot(f.value->inferredType, &c.tParams);
                if (isHeapF && !deferredF) {
                    std::string fv = "_fv_" + std::to_string(recIdx) + "_" + meta::AuraNames::safeName(f.name);
                    std::string fh = "_fh_" + std::to_string(recIdx) + "_" + meta::AuraNames::safeName(f.name);
                    C.writeLine(cpp, "auto " + fv + " = (" + fval + ");");
                    // feature-15 S7-B2（G2 B 类点 #18）：`_fh_` 的根化改走帧槽
                    //   （语句级、紧随 `return`；旧轨 g2=false ⇒ 逐字不变）。
                    if (g2) {
                        C.writeLine(cpp, "_rf_" + std::to_string(C.fn.currentFrameId_)
                                  + ".add((aura_rt::GcObject**)&" + fv + ");");
                    } else {
                        C.writeLine(cpp, "aura_rt::GcRootHandle<decltype(" + fv
                                  + ")> " + fh + "(" + fv + ");");
                    }
                    C.writeLine(cpp, handle + "->" + meta::AuraNames::safeName(f.name)
                              + " = " + (g2 ? fv : (fh + ".get()")) + ";");
                } else if (deferredF) {
                    std::string fv = "_fv_" + std::to_string(recIdx) + "_" + meta::AuraNames::safeName(f.name);
                    std::string fh = "_fh_" + std::to_string(recIdx) + "_" + meta::AuraNames::safeName(f.name);
                    C.writeLine(cpp, "auto " + fv + " = (" + fval + ");");
                    C.writeLine(cpp, "if constexpr (std::is_convertible_v<decltype(" + fv
                              + "), aura_rt::GcObject*>) {");
                    // feature-15 S7-B2（G2 B 类点 #19）：延迟判定保护分支内的根化改走帧槽；
                    //   值类型分支（else）不登记（与旧轨一致，消除假根）。旧轨逐字不变。
                    if (g2) {
                        C.writeLine(cpp, "    _rf_" + std::to_string(C.fn.currentFrameId_)
                                  + ".add((aura_rt::GcObject**)&" + fv + ");");
                        C.writeLine(cpp, "    " + handle + "->" + meta::AuraNames::safeName(f.name)
                                  + " = " + fv + ";");
                    } else {
                        C.writeLine(cpp, "    aura_rt::GcRootHandle<decltype(" + fv + ")> "
                                  + fh + "(" + fv + ");");
                        C.writeLine(cpp, "    " + handle + "->" + meta::AuraNames::safeName(f.name)
                                  + " = " + fh + ".get();");
                    }
                    C.writeLine(cpp, "} else {");
                    C.writeLine(cpp, "    " + handle + "->" + meta::AuraNames::safeName(f.name)
                              + " = " + fv + ";");
                    C.writeLine(cpp, "}");
                } else {
                    C.writeLine(cpp, handle + "->" + meta::AuraNames::safeName(f.name) + " = " + fval + ";");
                }
            }
            C.writeLine(cpp, prefix + " "
                + (returnIsOptional
                   ? "aura_rt::make_optional<" + optElem + ">(" + handle + ")"
                   : handle)
                + ";");
            return;
        }
    }

    // feature-21 P8（2.8 / P0-2 第四路径）：返回类型为 Any —— 装箱（若表达式不是 Any 值）
    //  + Ref 模式根保护「装箱后 → return」之间的窗口（design §4.1(c) 第三行）。
    if (stmt.expr && c.ret.cppType == "aura_rt::reflect::Any") {
        const SemType* it = stmt.expr->inferredType;
        std::string val = C.exprs->genExpr(*stmt.expr, isCoroutine, c);
        if (it && !dynamic_cast<const AnySemType*>(it))
            val = C.exprs->genAnyBoxing(*it, val, c);
        C.writeLine(cpp, "aura_rt::reflect::Any __ret = " + val + ";");
        // feature-15 S7-B2（G2 B 类点 #20）：`__ret.v.p` 直接登记帧槽。
        //   该句柄是纯 RAII 根（0 消费点）⇒ 只 add、不再声明 `__gcroot_ret`。
        //   S9-C7：旧轨分支已删除。
        C.writeLine(cpp, "_rf_" + std::to_string(C.fn.currentFrameId_)
                  + ".add((aura_rt::GcObject**)&__ret.v.p);");
        C.writeLine(cpp, prefix + " __ret;");
        return;
    }

    // bug-130 形态 1（B3）：返回类型是**具体函数类型**（`-> fun(int) -> string`，
    // C++ = `aura_rt::CallableObj<...>*`）且返回值是「函数形态引用」（具名函数名 /
    // 方法值 / 构造器名）→ 与 let 位共用 genFnRefCallableObjValue 包装（不写第三份）。
    // 否则产物 `return single;`（函数指针 → 对象指针）坏 C++。
    // 非引用形态（闭包字面量 / 函数值变量 / 普通调用返回值）该入口返回空串 ⇒ 落兜底
    // 直返（它们本来就是 CallableObj 值，禁二次包装）。
    if (stmt.expr && c.ret.cppType.rfind("aura_rt::CallableObj<", 0) == 0) {
        std::string wrapped = C.exprs->genFnRefCallableObjValue(*stmt.expr, c);
        if (!wrapped.empty()) {
            C.writeLine(cpp, prefix + " " + wrapped + ";");
            return;
        }
    }

    // bug-130 形态 2（B3）：返回类型是**裸 Callable**（`-> Callable`，
    // C++ = `aura_rt::CallableErased*`）且返回值是**函数形态**（inferredType 为
    // FuncSemType：具名函数名 / 方法值 / 闭包字面量 / 返回函数值的调用）→ 与 let 位
    // 共用 genErasedInitValue 生成 erased 包装（sig = 该函数签名）。
    // `return c;`（Callable 变量）/ `return make_callable();`（返回 Callable 的调用）
    // 的 inferredType 是 CallableSemType ⇒ 不命中 ⇒ 落兜底直返（值已是 CallableErased*）。
    if (stmt.expr && c.ret.cppType == "aura_rt::CallableErased*") {
        if (auto* fst = dynamic_cast<const FuncSemType*>(stmt.expr->inferredType)) {
            C.writeLine(cpp, prefix + " " + C.exprs->genErasedInitValue(*stmt.expr, fst, c) + ";");
            return;
        }
    }

    if (stmt.expr)
        C.writeLine(cpp, prefix + " " + C.exprs->genExpr(*stmt.expr, isCoroutine, c) + ";");
    else if (C.fn.closureBodyDepth_ > 0 && c.ret.cppType == "aura_rt::NoneType"
             && (isCoroutine ? c.ret.coroTaskRetCpp == "aura_rt::NoneType" : true))
        // 配套 C：NoneType（非 void）闭包体中裸 `return;` 是 g++ 编译错误
        // （return-statement with no value）→ 补 `return aura_rt::NoneType{};`。
        // 仅闭包内生效：顶层函数/方法 None 返回已映射为 void 签名（funSignature/
        // genMethodDecl），裸 `return;` 合法不得改写；协程闭包仅显式 `-> None`
        // （task<NoneType>，promise 只有 return_value）补 `co_return aura_rt::NoneType{};`，
        // 推断 None（task<void>，有 return_void）保持 `co_return;`
        // （bug-27 配套 C + bug-34 + bug-39 协程闭包）
        C.writeLine(cpp, prefix + " aura_rt::NoneType{};");
    else
        C.writeLine(cpp, prefix + ";");
}

// ============================================================
// feature-18 P3 §3.9：throwSite 接线常量
//   ⚠️ `aura_rt::kMaxThrowSites` / `kThrowSiteUnknown` 定义在 `runtime/logical_stack.h:33-37`
//      （= 4096 / 0xFFFFFFFFu），而 `src/` **从不 include runtime 头**（全仓 grep 零命中）⇒
//      此处写**同值字面量**并在注释里注明出处；生成码侧仍发 `aura_rt::kThrowSiteUnknown`
//      文本（由 runtime 头解析），二者语义一致。
// ============================================================
namespace {
constexpr uint32_t kMaxThrowSitesLocal    = 4096u;          // = aura_rt::kMaxThrowSites
constexpr uint32_t kThrowSiteUnknownLocal = 0xFFFFFFFFu;    // = aura_rt::kThrowSiteUnknown
} // namespace

void CgStmtEmitter::genThrowStmt(std::ostream& cpp, const ThrowStmt& stmt, FunctionGenContext& c) {
    // ---- 🔴 feature-18 P4a 批 2（A8，change.md §3.4-1）：抛出点行号注入 ----
    // 无条件一行，置于 `if (stmt.expr)` **之前**（函数开头）⇒ 一处覆盖全 3 分支 5 形态：
    //   (a) RecordExpr :204-245 / (b) 普通表达式 :246-271 / (c) 裸 `throw;` :272-274。
    // ⚠️ 行号取 `stmt.line` —— 与 `Error.line` **同源**（RecordExpr 分支 :240 / 表达式分支 :267
    //   用的就是它）⇒ R4。语义 = 更新**栈顶帧**的行号（D1：本帧内最近一次抛出点）；无帧时为 no-op。
    C.writeLine(cpp, "aura_rt::setFrameLine(" + std::to_string(stmt.line) + ");");
    if (stmt.expr) {
        if (auto* rec = dynamic_cast<const RecordExpr*>(stmt.expr.get())) {
            std::string kind, message;
            // bug-189（外审 K）：`path` 是 Error 的第 7 个构造参数（末尾 + 默认值 nullptr）。
            //   README §10.1 把 path 列为内置字段，此前这里**静默丢弃**它（只认 kind/message）
            //   ⇒ `throw { kind=.., message=.., path=.. }` 的 path 丢失，而 `e.path` 又能过
            //   Sema（ErrorSemType 万能类型、不校验字段）⇒ 卡在 g++ `has no member named 'path'`。
            std::string path;
            for (const auto& [name, value] : rec->fields) {
                if (name == "kind")    kind    = value ? C.exprs->genExpr(*value, false, c) : "???";
                if (name == "message") message = value ? C.exprs->genExpr(*value, false, c) : "???";
                if (name == "path")    path    = value ? C.exprs->genExpr(*value, false, c) : "???";
            }
            // 预求值 + 根化保护 kind/message（Error 浅拷贝裸指针）
            // feature-15 S7-B2（G2 B 类点 #21/#22）：根化改走帧槽；4 个消费点
            //   （:295/:298 两个 throw 分支各 2 处）统一收口到 hkExpr/hmExpr。
            //   ⚠️ 本块为手写 `{`、语句级，紧随 `throw` ⇒ 函数级 RootFrame / 所在块 Scope 兜底；
            //      旧轨 g2Thr=false ⇒ `_hk`/`_hm` 声明与 `.get()` 逐字不变。
            const bool g2Thr = true;   // S9-C7: 旧轨已删，G2 恒生效
            const std::string hkExpr = g2Thr ? "_k" : "_hk.get()";
            const std::string hmExpr = g2Thr ? "_m" : "_hm.get()";
            C.writeLine(cpp, "{");
            C.writeLine(cpp, "    auto _k = (" + kind + ");");
            if (g2Thr) {
                C.writeLine(cpp, "    _rf_" + std::to_string(C.fn.currentFrameId_)
                          + ".add((aura_rt::GcObject**)&_k);");
            } else {
                C.writeLine(cpp, "    aura_rt::GcRootHandle<decltype(_k)> _hk(_k);");
            }
            C.writeLine(cpp, "    auto _m = (" + message + ");");
            if (g2Thr) {
                C.writeLine(cpp, "    _rf_" + std::to_string(C.fn.currentFrameId_)
                          + ".add((aura_rt::GcObject**)&_m);");
            } else {
                C.writeLine(cpp, "    aura_rt::GcRootHandle<decltype(_m)> _hm(_m);");
            }
            // bug-189（外审 K）：path 与 _k/_m **同款**「先物化 + 根化再抛」——
            //   path 若是非字面量表达式（变量 / 字段读 / 拼接），其产物是 GC 指针；
            //   紧随其后的 `intern_string(C.mod.sourceFile_)` 与 Error 构造体内的
            //   `captureLogicalStack()`（分配 Array）都**可能触发 GC** ⇒ 不根化就是悬垂。
            //   （字面量经 intern_string 全局根常驻，但这里不按表达式形态分叉 ——
            //     一条路径覆盖两种形态，与 _k/_m 口径一致，避免以后改表达式少了根化。）
            //   ⚠️ 只在**真有 path 字段**时才物化 + 追参：无 path 的 throw 生成
            //     **逐字不变的 6 参调用**（第 7 参走默认值 nullptr，语义等价）⇒ 既有
            //     产物零漂移。`pathArg` 为此处的「追加后缀」载体。
            std::string pathArg;
            if (!path.empty()) {
                C.writeLine(cpp, "    auto _p = (" + path + ");");
                if (g2Thr) {
                    C.writeLine(cpp, "    _rf_" + std::to_string(C.fn.currentFrameId_)
                              + ".add((aura_rt::GcObject**)&_p);");
                    pathArg = ", _p";
                } else {
                    C.writeLine(cpp, "    aura_rt::GcRootHandle<decltype(_p)> _hp(_p);");
                    pathArg = ", _hp.get()";
                }
            }
            // feature-18 P2：填 Error.file / Error.line（唯一自然填装点）。
            // file 用 intern_string（同字面量 intern 命中 ⇒ 零分配；全局根常驻 ⇒ 无需二次根化）。
            // 【M-R2 / E3 修正（2026-09-30）】`C.mod.sourceFile_` 为空（如单测 `compileSource` 只传 5 参）
            //   ⇒ **不生成填装**（与下方表达式路径同款守卫）：
            //   ① 否则生成 `intern_string("")` ⇒ 空串非 nullptr + 首次 intern 同样分配，
            //      破坏「`file == nullptr` 表示无来源」判据；
            //   ② `file`/`line` 是**坐标整体**（同补同不补）⇒ 空路径下两者同置（nullptr + 0）。
            //   ⚠️ `_f` 为 intern 产物（全局根常驻）⇒ 无需根化；`_hk`/`_hm` 是真句柄、
            //      在 `_f` 的 intern 期间保护 kind/message，不得删。
            // feature-18 P3 §3.9：**先算 id，再替换两处末参字面量**。
            //   id = moduleIdx * CodeGenerator::kSlotsPerModule + localSeq；超界 ⇒ clamp 到 kThrowSiteUnknown（安全侧：
            //   该点恒不降级、只是无收益，**不是**错误行为）。
            //   ⚠️ `moduleIdx` 由 `setThrowSiteModuleIdx` 注入（change.md 未给该值载体 —— 见回报 §6）；
            //      单文件不设置 ⇒ 缺省 0 ⇒ `id = localSeq`（自洽，§3.9 判据）。
            const uint32_t local = C.fn.throwSiteLocalSeq_++;
            const uint32_t raw   = C.fn.throwSiteModuleIdx_ * CodeGenerator::kSlotsPerModule + local;
            const uint32_t site  = (local < CodeGenerator::kSlotsPerModule && raw < kMaxThrowSitesLocal)
                                   ? raw : kThrowSiteUnknownLocal;
            const std::string siteExpr = (site == kThrowSiteUnknownLocal)
                ? std::string("aura_rt::kThrowSiteUnknown")
                : std::to_string(site);
            if (!C.mod.sourceFile_.empty()) {
                C.writeLine(cpp, "    auto _f = aura_rt::intern_string(\"" + meta::AuraNames::escapeStringLiteral(C.mod.sourceFile_) + "\");");
                C.writeLine(cpp, "    throw aura_rt::Error(" + hkExpr + ", " + hmExpr + ", nullptr, _f, " +
                               std::to_string(stmt.line) + ", " + siteExpr + pathArg + ");");
            } else {
                C.writeLine(cpp, "    throw aura_rt::Error(" + hkExpr + ", " + hmExpr + ", nullptr, nullptr, 0, " +
                               siteExpr + pathArg + ");");
            }
            C.writeLine(cpp, "}");
        } else {
            std::string eVal = C.exprs->genExpr(*stmt.expr, false, c);
            C.writeLine(cpp, "{");
            // 【M-R1 修正（GLM 盲审，2026-09-30）】**预 intern 前置**：唯一分配点必须在 `_e` 出现**之前**
            //   原因：`intern_string` 首次（L1 缓存/全局池未命中）会走 `GcString::make` → `alloc`
            //   （`runtime/builtin/string.cpp:769` 注释自认「make → alloc → **可能触发 safepoint/GC**」）
            //   ⇒ 若在 `_e` 已存在时调用，窗口内 `_e.message/_e.extra/_e.stack` 三个 GC 指针**无任何根**
            //   （原 `_he` 是伪句柄、已按 M2 删除）⇒ compact 后 `throw _e` 携悬垂 ⇒ **UAF**。
            //   ⚠️ 原实现（`throw Error(_he.get())` 纯拷贝 + throw）**零分配** ⇒ P2 的 intern 调用属
            //      **回归性新增窗口**，必须前置消除。
            //   ⚠️ `_f` 本身是 intern 产物（全局根常驻）⇒ 无需根化。
            // 【M-R2 修正】`C.mod.sourceFile_` 为空（如单测 `compileSource` 只传 5 参）⇒ **不生成填装**：
            //   ① 与 C1「file/line 坐标整体、同补同不补」自洽；
            //   ② 保持「`file == nullptr` 表示无来源」判据（否则生成 `intern_string("")` ⇒ 空串非
            //      nullptr + 首次 intern 同样分配）。
            if (!C.mod.sourceFile_.empty()) {
                C.writeLine(cpp, "    auto _f = aura_rt::intern_string(\"" + meta::AuraNames::escapeStringLiteral(C.mod.sourceFile_) + "\");");
            }
            C.writeLine(cpp, "    auto _e = (" + eVal + ");");
            if (!C.mod.sourceFile_.empty()) {
                C.writeLine(cpp, "    if (_e.file == nullptr) { _e.file = _f; _e.line = " +
                               std::to_string(stmt.line) + "; }");
            }
            C.writeLine(cpp, "    throw _e;");
            C.writeLine(cpp, "}");
        }
    } else {
        C.writeLine(cpp, "throw;");
    }
}

void CgStmtEmitter::genIfStmt(std::ostream& cpp, const IfStmt& stmt,
                               const bool isCoroutine, FunctionGenContext& c) {
    // #31（bug-59 补修，change.md §1.5 顺序）：if / else-if 条件内协程调用的 outer
    // 前缀（auto _aX_Y = (实参);）必须在 if 链输出【之前】落盘为函数体内独立语句。
    // 因此先求值 if 条件与全部 else-if 条件文本（outer 依次累积进缓冲）→ flush →
    // 再输出 if 链。若 flush 在 "if (" 之后执行 → outer 被拼入条件头（if-init / 坏
    // C++）；若在 "else if (" 之前就地落盘 → 声明语句插入 `}` 与 else 之间 →
    // g++ 'else' without a previous 'if'。统一提前到 if 链前落盘两者皆免。
    const std::string cond0 = C.exprs->genExpr(*stmt.condition, isCoroutine, c);
    std::vector<std::string> condN;
    condN.reserve(stmt.elseIfs.size());
    for (const auto& [condition, body] : stmt.elseIfs)
        condN.push_back(C.exprs->genExpr(*condition, isCoroutine, c));
    C.flushHoistPrefix(cpp);
    cpp << C.indentStr() << "if (" << cond0 << ") {\n";
    // feature-14 U5：if/while/for/match 的每个分支体都**生成了自己的 `{}`**
    // → opensScope=true，块内声明的 future 在该分支块尾驱动（铁律 2：块尾 =
    //   声明所在的那个 `{}` 的闭合点，不是 sync 块尾）。
    if (stmt.thenBranch) genBlock(cpp, *stmt.thenBranch, isCoroutine, c, /*opensScope=*/true);
    cpp << C.indentStr() << "}";
    for (size_t i = 0; i < stmt.elseIfs.size(); ++i) {
        cpp << " else if (" << condN[i] << ") {\n";
        if (stmt.elseIfs[i].body) genBlock(cpp, *stmt.elseIfs[i].body, isCoroutine, c, /*opensScope=*/true);
        cpp << C.indentStr() << "}";
    }
    if (stmt.elseBranch) {
        cpp << " else {\n";
        genBlock(cpp, *stmt.elseBranch, isCoroutine, c, /*opensScope=*/true);
        cpp << C.indentStr() << "}";
    }
    cpp << '\n';
}

void CgStmtEmitter::genWhileStmt(std::ostream& cpp, const WhileStmt& stmt,
                                  const bool isCoroutine, FunctionGenContext& c) {
    // #31（bug-59 补修）：同 if 条件——先求值 → flush 落盘 → 再输出 "while ("（原
    // 顺序 flush 在 "while (" 之后 → outer 声明被拼入条件头 → while 无 init-statement
    // 支持 → g++ 坏 C++ '_aX' was not declared）
    const std::string condW = C.exprs->genExpr(*stmt.condition, isCoroutine, c);
    C.flushHoistPrefix(cpp);   // #31：while 条件内协程调用的 outer 前缀先落盘
    cpp << C.indentStr() << "while (" << condW << ") {\n";
    if (stmt.body) genBlock(cpp, *stmt.body, isCoroutine, c, /*opensScope=*/true);
    C.writeLine(cpp, "aura_rt::gc_safepoint();");  // L2 safepoint：长循环可被 GC 暂停
    cpp << C.indentStr() << "}\n";
}

void CgStmtEmitter::genForStmt(std::ostream& cpp, const ForStmt& stmt,
                                bool isCoroutine, FunctionGenContext& c) {
    // bug-184：for 迭代变量占据**独立命名层**（覆盖整个 for 语句，含循环体）。
    //   形态：`for i in ...` 的 i 与循环体首层 `let i` 在 Aura 是两层，而 C++ 里
    //   `for (auto i : ...) { T i = ...; }` 的 i 与体首层 let 同处一个 C++ 作用域
    //   ⇒ 同名遮蔽 ⇒ 内层必须改 `i_1`。
    //   迭代变量本身是外层 ⇒ 保留原名（register 而非 declare），产物零漂移。
    [[maybe_unused]] CgNameScopeGuard cgForScope(C);
    C.nameScopes->registerCgName(stmt.itemName);

    [[maybe_unused]] IterVarGuard iterGuard(C, meta::AuraNames::safeName(stmt.itemName));

    // 检测 range() 调用 — FC4-1b（N-02）：1/2/3 参统一发 runtime 零分配 range 视图
    //   `make_range_for`（与 RangeIter 共享 range_has_next 判据）：负步长倒序、
    //   start>end 空区间、step==0 构造即抛可捕获 RuntimeError（原 2 参 iota 在
    //   start>end 时永不终止；3 参 `var < end` 对负步长空循环且每轮重复求值 end/step）。
    //   参数表达式在视图构造时求值一次（对齐 `let it = range(...)` 语义）。
    if (auto* call = dynamic_cast<const CallExpr*>(stmt.iterable.get())) {
        if (auto* id = dynamic_cast<const Identifier*>(call->callee.get()); id && id->name == "range") {
            std::string var = meta::AuraNames::safeName(stmt.itemName);
            if (call->args.size() >= 1 && call->args.size() <= 3) {
                const bool hasStart = call->args.size() >= 2;
                std::string start = hasStart
                    ? C.exprs->genExpr(*call->args[0], isCoroutine, c) : std::string("0");
                std::string end = C.exprs->genExpr(
                    *call->args[hasStart ? 1 : 0], isCoroutine, c);
                std::string step = call->args.size() == 3
                    ? C.exprs->genExpr(*call->args[2], isCoroutine, c) : std::string("1");
                cpp << C.indentStr() << "for (auto " << var
                    << " : aura_rt::make_range_for<int32_t>(" << start << ", " << end
                    << ", " << step << ")) {\n";
            }
            if (stmt.body) genBlock(cpp, *stmt.body, isCoroutine, c, /*opensScope=*/true);
            C.writeLine(cpp, "aura_rt::gc_safepoint();");  // L2 safepoint
            cpp << C.indentStr() << "}\n";
            return;
        }
    }

    // 检测 Iterator 遍历：for v in it → while + next()/is_none()/unwrap()
    // 覆盖：内置迭代器表达式（range/map/filter/from 返回值）、Iterator 接口变量/参数、
    //       record 显式 impl Iterator<T>（其 for-in 语义，record 直接可迭代）
    bool iterIsIterator = false;
    bool iterIsBareGenericIterator = false;   // FC4-5（N-21）：裸泛型 T + where Iterator<elem>
    std::string bareIterElem = "int32_t";
    if (stmt.iterable->inferredType) {
        auto* ty = stmt.iterable->inferredType;
        if (auto* g = dynamic_cast<const GenericSemType*>(ty)) {
            if (g->resolvedName.empty()) {
                // FC4-5（N-21）：裸泛型形参 T 仅当当前声明 where 含 Iterator<...> 约束
                // （接口身份按 C.env->ifaceIdentityKey，与 Sema checkForStmt 同判据）时
                // 走迭代协议；元素 C++ 类型取约束实参（Iterator<int> → int32_t）。
                std::function<bool(const Bound&)> walk = [&](const Bound& b) -> bool {
                    if (b.kind == Bound::Kind::Impl) {
                        if (C.env->ifaceIdentityKey(b.name)
                            == C.env->ifaceIdentityKey("Iterator")) {
                            if (!b.implArgs.empty() && b.implArgs[0]) {
                                const std::string e = C.typeSys->mapType(*b.implArgs[0]);
                                if (!e.empty()) bareIterElem = e;
                            }
                            return true;
                        }
                        return false;
                    }
                    if (b.kind == Bound::Kind::Pack)
                        for (const auto& sub : b.pack)
                            if (walk(sub)) return true;
                    return false;
                };
                if (C.fn.currentDeclWhere_) {
                    for (const auto& item : C.fn.currentDeclWhere_->items) {
                        if (item.target != g->name || !item.hasBound) continue;
                        if (walk(item.bound)) {
                            iterIsBareGenericIterator = true;
                            iterIsIterator = true;
                            break;
                        }
                    }
                }
            } else {
                iterIsIterator = g->name == "Iterator"
                              || g->resolvedName.find("Iterator") != std::string::npos;
            }
        } else if (auto* is = dynamic_cast<const InterfaceSemType*>(ty))
            iterIsIterator = is->name == "Iterator";
        else if (auto* r = dynamic_cast<const RecordSemType*>(ty)) {
            // record 显式 impl Iterator<T> → 用接口元素类型生成 next() 循环
            if (C.env->implEntryExists(r->canonicalName, "Iterator"))
                iterIsIterator = true;
        }
    }
    if (iterIsIterator) {
        std::string var = meta::AuraNames::safeName(stmt.itemName);
        std::string itExpr = C.exprs->genExpr(*stmt.iterable, isCoroutine, c);
        cpp << C.indentStr() << "{\n";
        C.out.indentLevel_++;
        // record impl：GC 化适配器（desc 扫描 owner，GC compact 安全）+ view → 值视图
        //（IIFE 先 root record 指针：gcConstruct 内 alloc 可能触发 GC）
        if (auto* r = dynamic_cast<const RecordSemType*>(stmt.iterable->inferredType)) {
            std::string recName = r->canonicalName;
            // bug-158：record 的 C++ 名与适配器名都必须过 `recordCppName` 单源。
            //   修前：非别名 import 时 canonicalName 是裸 `Fib` ⇒ 生成裸 `Fib* _ar` 与
            //   裸 `FibIterator` ⇒ g++ `'Fib' was not declared in this scope`（实测）。
            //   别名（`lib.Fib` ⇒ `lib::Fib`，含 `::`）与本模块 record（`C.types.registeredTypes_`
            //   命中）都原样返回 ⇒ 这两类产物逐字节不变。
            const std::string recCpp = C.env->recordClassName(meta::AuraNames::safeName(recName));
            // bug-215 ①：仅冲突时追加消歧段（与 genIfaceAdapter 定义同源；无冲突为空串）
            std::string adName = recCpp + "Iterator"
                + C.env->adapterDisambigSuffix(recName, "Iterator");
            C.writeLine(cpp, "auto _it_raw = [&]() -> auto {");
            // feature-15 S7-B3：本 IIFE 是 S7-B0 审计**漏掉的第 12 处**（见
            //   scripts/f15_s7b0_scan.md），体内含 G2 点 #23 的帧槽登记 ⇒ 必须自带清理守卫，
            //   否则每次求值都 add、只在**外层**块退出时才清（槽位只增不减）。
            //   无帧上下文时返回空串 ⇒ 不生成裸 `_rf_` 引用。
            cpp << C.exprs->iifeScopeGuardStmt("    ");
            C.writeLine(cpp, "    " + recCpp + "* _ar = (" + itExpr + ");");
            // feature-15 S7-B3（G2 B 类点 #23）：`_ah` 的根化改走帧槽；唯一消费点
            //   （`gcConstruct` 实参）用裸名 `_ar`。旧轨逐字保留 `_ah` + `.get()`。
            //   （`gcConstruct` 实参）用裸名 `_ar`。S9-C7：旧轨分支已删除。
            C.writeLine(cpp, "    _rf_" + std::to_string(C.fn.currentFrameId_)
                      + ".add((aura_rt::GcObject**)&_ar);");
            C.writeLine(cpp, "    auto* _ad = aura_rt::gcConstruct<" + adName
                      + ">(&" + adName + "::desc(), _ar);");
            C.writeLine(cpp, "    return " + adName + "::view(_ad);");
            C.writeLine(cpp, "  }();");
        } else if (iterIsBareGenericIterator) {
            // FC4-5（N-21）：裸泛型 T + where Iterator<elem>——按实例化类型构造统一
            // `aura_rt::Iterator<elem>` 值视图：
            //   · T = record*（polymorphic）→ 借用 IteratorAdapterRef<T>::nextImpl 作为
            //     nextFn，self = record 指针本身（record 继承 GcObject，起始即 GcObject*），
            //     随后 ViewRoot 负责 compact 重定位（与 for-in record impl 同机制）；
            //   · T 已是 Iterator 视图值（非指针）→ 直接透传。
            // 语法一致，后续 while/ViewRoot/next()/is_none()/unwrap() 路径共享。
            const bool iteratorTraitEmitted =
                C.types.adapterRefIfaceEmitted_.contains(C.env->ifaceIdentityKey("Iterator"));
            C.writeLine(cpp, "auto _it_src = " + itExpr + ";");
            if (iteratorTraitEmitted) {
                C.writeLine(cpp, "auto _it_raw = [&]() -> aura_rt::Iterator<" + bareIterElem + "> {");
                C.writeLine(cpp, "    using __IT = std::remove_cvref_t<decltype(_it_src)>;");
                C.writeLine(cpp, "    if constexpr (std::is_pointer_v<__IT>) {");
                C.writeLine(cpp, "      return { +[](aura_rt::GcObject* __self) -> aura_rt::Optional<"
                                  + bareIterElem + ">* {");
                C.writeLine(cpp, "        return IteratorAdapterRef<__IT>::nextImpl(static_cast<__IT>(__self));");
                C.writeLine(cpp, "      }, static_cast<aura_rt::GcObject*>(_it_src) };");
                C.writeLine(cpp, "    } else {");
                C.writeLine(cpp, "      return _it_src;");
                C.writeLine(cpp, "    }");
                C.writeLine(cpp, "  }();");
            } else {
                // 本 TU 未发射 IteratorAdapterRef（无 record impl 可供延迟解析）：
                // 仅视图值形态可直通；record* 实例化仍会由 g++ 报错（保持可诊断）。
                C.writeLine(cpp, "auto _it_raw = _it_src;");
            }
        } else {
            // 内置迭代器：表达式即值视图（make_range/make_map/make_filter/视图变量）
            C.writeLine(cpp, "auto _it_raw = " + itExpr + ";");
        }
        // P1：迭代器视图含 self 裸指针，循环体内 alloc/gc_safepoint 可能触发 GC compact，
        //     compact 不重写栈上裸指针 → ViewRoot 注册 self 为 GcRootHandle，
        //     循环内每次 _it.get() 重建视图取最新 self（与 iter_gc_test 手动 ViewRoot 同机制）
        C.writeLine(cpp, "aura_rt::ViewRoot<decltype(_it_raw)> _it(_it_raw);");
        cpp << C.indentStr() << "while (true) {\n";
        C.out.indentLevel_++;
        // 视图统一用 .next()（值视图 {nextFn, self}；self 经 ViewRoot 保护）
        C.writeLine(cpp, "auto _opt = _it.get().next();");
        C.writeLine(cpp, "if (_opt->is_none()) break;");
        C.writeLine(cpp, "auto " + var + " = _opt->unwrap();");
        if (stmt.body) genBlock(cpp, *stmt.body, isCoroutine, c, /*opensScope=*/true);
        C.writeLine(cpp, "aura_rt::gc_safepoint();");  // L2 safepoint
        C.out.indentLevel_--;
        cpp << C.indentStr() << "}\n";
        C.out.indentLevel_--;
        cpp << C.indentStr() << "}\n";
        return;
    }

    // 检测 channel 遍历：for val in ch → while + receive 循环
    // bug-11 方向①：入口判定放开——iterable 推断类型为 GenericSemType{name=="channel" 或
    // "sync.Channel"}（覆盖函数/方法参数、record 字段 b.ch、调用返回 getCh()、spawn 参数等
    // 非 let 形态，对齐上方 iterIsIterator 已用 inferredType 的判定哲学）；保留 Identifier +
    // C.syms.channelVarNames_ 兜底（let 变量/sync.Channel 构造跟踪的旧形态）。
    bool iterIsChannel = false;
    if (stmt.iterable->inferredType) {
        if (auto* g = dynamic_cast<const GenericSemType*>(stmt.iterable->inferredType))
            iterIsChannel = g->name == "channel" || g->name == "sync.Channel";
    }
    if (auto* idCh = dynamic_cast<const Identifier*>(stmt.iterable.get()))
        if (C.syms.channelVarNames_.contains(idCh->name)) iterIsChannel = true;
    if (iterIsChannel) {
        std::string var = meta::AuraNames::safeName(stmt.itemName);
        // Identifier 形态：走 genIdentifier 路径（若 channel 变量被注册为 GcRootHandle（如
        // sync thread 块内 spawn 参数），自动生成 .get() 解引用；否则原样使用）。
        // 非 Identifier 形态（record 字段 b.ch / 调用返回 getCh()）→ 预求值 + GC 根保护：
        //   auto _ch_raw = <iterable 表达式>;   一次性求值——杜绝 while 循环每轮对带副作用
        //                                      表达式（函数调用）重求值（getChannel 仅调用一次）
        //   aura_rt::GcRootHandle<decltype(_ch_raw)> _ch(_ch_raw);  协程 co_await 挂起期间
        //                                      防 GC compact 悬垂（channel<T>* 是 GC 堆对象）
        // 循环体统一引用 _ch.get()（对齐上方 Iterator 分支 ViewRoot/GcRootHandle 先例）。
        bool isIdent = dynamic_cast<const Identifier*>(stmt.iterable.get()) != nullptr;
        std::string varName;
        std::string chName;
        if (isIdent) {
            varName = dynamic_cast<const Identifier*>(stmt.iterable.get())->name;
            chName = C.exprs->genIdentifier(*dynamic_cast<const Identifier*>(stmt.iterable.get()), c);
        } else {
            cpp << C.indentStr() << "{\n";
            C.out.indentLevel_++;
            C.writeLine(cpp, "auto _ch_raw = " + C.exprs->genExpr(*stmt.iterable, isCoroutine, c) + ";");
            // feature-15 S7-B2（G2 B 类点 #25）：`_ch` 的根化改走帧槽；
            //   4 个消费点（:522/:540/:553/:554）全部经 chName 收口
            //   ⇒ 新分支 chName 用裸名 `_ch_raw`、不声明 `_ch`；旧轨逐字不变。
            //   ⇒ chName 用裸名 `_ch_raw`、不声明 `_ch`。S9-C7：旧轨分支已删除。
            C.writeLine(cpp, "_rf_" + std::to_string(C.fn.currentFrameId_)
                      + ".add((aura_rt::GcObject**)&_ch_raw);");
            chName = "_ch_raw";
        }
        // N-08（FC4-6）：`channel<接口视图>` 的 for-in 元素 —— 接收值是该视图的值类型
        //   （Channel<View>::receive()/unwrap() 返回值视图，含 self GC 指针）。旧产物
        //   `auto sh = ...;` 后循环变量无 inferredType、未登记值类型/ViewRoot ⇒ 方法调用
        //   落 `->` 兜底 + self 跨 GC 不更新（探针 08_c1/c6 坏 C++）。修法与列表遍历的
        //   接口视图元素分支（下方 elemIsIfaceView）同构：`sh_raw` + `ViewRoot<View> sh`，
        //   块作用域登记 valueTypeVarNames_/forElemValueVars_/viewRootVarNames_/viewRootTypes_。
        const bool savedValueSem = C.types.valueTypeVarNames_.contains(var);
        const bool savedForElem = C.types.forElemValueVars_.contains(var);
        const bool savedViewRoot = C.syms.viewRootVarNames_.contains(var);
        std::string savedViewRootType;
        if (savedViewRoot) savedViewRootType = C.syms.viewRootTypes_[var];
        bool chanElemIsIfaceView = false;
        std::string chanElemViewCpp;
        {
            const std::string elemCpp = C.typeSys->channelElemCppName(stmt.iterable->inferredType);
            if (!elemCpp.empty() && C.typeSys->isIfaceViewTypeName(elemCpp)) {
                chanElemIsIfaceView = true;
                chanElemViewCpp = elemCpp;
            }
        }
        if (chanElemIsIfaceView) {
            C.types.valueTypeVarNames_.insert(var);    // 视图是值类型 ⇒ `.` 访问
            C.types.forElemValueVars_.insert(var);     // 视图接收者不包 GcRootHandle（假根）
            C.syms.viewRootVarNames_.insert(var);      // genIdentifier → var.get()
            C.syms.viewRootTypes_[var] = chanElemViewCpp;
        }
        auto cleanupChanElem = [&]() {
            if (!savedValueSem) C.types.valueTypeVarNames_.erase(var);
            if (!savedForElem) C.types.forElemValueVars_.erase(var);
            if (chanElemIsIfaceView) {
                if (savedViewRoot) C.syms.viewRootTypes_[var] = savedViewRootType;
                else { C.syms.viewRootVarNames_.erase(var); C.syms.viewRootTypes_.erase(var); }
            }
        };
        auto emitRecvDecl = [&](const std::string& rhs) {
            if (chanElemIsIfaceView) {
                C.writeLine(cpp, "auto " + var + "_raw = " + rhs + ";");
                C.writeLine(cpp, "aura_rt::ViewRoot<" + chanElemViewCpp + "> " + var
                                 + "(" + var + "_raw);");
            } else {
                C.writeLine(cpp, "auto " + var + " = " + rhs + ";");
            }
        };
        // sync thread 内：阻塞 while + receive（不调用 is_done()，避免冗余锁）
        // sync.ThreadChannel.receive() 返回 Optional<T>，关闭且空时返回 None
        if (c.inSyncThreadBlock) {
            // bug-11 方向④：协程 channel 的 receive() 返回 recv_awaiter（须 co_await 的
            // awaitable；N-26 起 await_resume 返回 Optional<T>*，仍不可同步阻塞调用），
            // 同步阻塞 receive 不存在；sync thread 块体（isCoroutine=false，
            // StmtSync.cpp genSyncThreadStmt）与 spawn 闭包体（ctx().inSyncThreadBlock 恒 true，
            // genSpawnAsThread 不改标志）内无法 co_await → 干净报错，避免生成
            // co_await 于非协程上下文坏 C++。sync.Channel 保持阻塞路径。
            if (!C.exprs->isSyncChannelType(stmt.iterable->inferredType, varName)) {
                C.error(*stmt.iterable,
                      "cannot iterate coroutine channel in sync thread block; "
                      "use sync.Channel<T> instead");
                if (!isIdent) { C.out.indentLevel_--; cpp << C.indentStr() << "}\n"; }
                cleanupChanElem();
                return;
            }
            cpp << C.indentStr() << "while (true) {\n";
            C.out.indentLevel_++;
            C.writeLine(cpp, "auto _opt = " + chName + "->receive();");
            C.writeLine(cpp, "if (_opt->is_none()) break;");
            emitRecvDecl("_opt->unwrap()");
            if (stmt.body) genBlock(cpp, *stmt.body, isCoroutine, c, /*opensScope=*/true);
            C.writeLine(cpp, "aura_rt::gc_safepoint();");  // L2 safepoint
            C.out.indentLevel_--;
            cpp << C.indentStr() << "}\n";
            if (!isIdent) { C.out.indentLevel_--; cpp << C.indentStr() << "}\n"; }
            cleanupChanElem();
            return;
        }
        // 协程路径：区分 coroutine channel（co_await receive）与 sync.ThreadChannel（阻塞 receive）
        // sync.ThreadChannel 的 receive() 返回 Optional<T>*（同步阻塞），非协程 awaitable。
        // bug-22：isSyncChannel 主判定改查 iterable inferredType（Sema 填充不受
        // IterVarGuard 屏蔽）；C.syms.gcRootTypes_ 查 "ThreadChannel" 仅作兜底（inferredType
        // 缺失时）——与 ExprMethodCall.cpp genMethodCall 共享 isSyncChannelType。
        // A2（unused-but-set-variable）：isSyncChannel 仅作判据，不落变量名。
        if (C.exprs->isSyncChannelType(stmt.iterable->inferredType, varName)) {
            cpp << C.indentStr() << "while (true) {\n";
            C.out.indentLevel_++;
            C.writeLine(cpp, "auto _opt = " + chName + "->receive();");
            C.writeLine(cpp, "if (_opt->is_none()) break;");
            emitRecvDecl("_opt->unwrap()");
            if (stmt.body) genBlock(cpp, *stmt.body, isCoroutine, c, /*opensScope=*/true);
            C.writeLine(cpp, "aura_rt::gc_safepoint();");  // L2 safepoint
            C.out.indentLevel_--;
            cpp << C.indentStr() << "}\n";
            if (!isIdent) { C.out.indentLevel_--; cpp << C.indentStr() << "}\n"; }
            cleanupChanElem();
            return;
        }
        // 协程 channel<T>（N-26）：receive() 返回 Optional<T>（co_await 后为 Optional<T>*）——
        //   与 sync.Channel 分支同构：none ⇒ break；some ⇒ unwrap() 取元素。
        //   `_opt` 只用于 is_none()/unwrap() 两步（两步之间与之后不插 GC 点/挂起）；接口视图元素
        //   沿用 emitRecvDecl 的 var_raw + ViewRoot（N-08 成立）；非视图元素在循环体内的根化是
        //   N-26 前既有缺口，本批不扩展（见 plan §2.8）。
        cpp << C.indentStr() << "while (true) {\n";
        C.out.indentLevel_++;
        C.writeLine(cpp, "auto _opt = co_await " + chName + "->receive();");
        C.writeLine(cpp, "if (_opt->is_none()) break;");
        emitRecvDecl("_opt->unwrap()");
        if (stmt.body) genBlock(cpp, *stmt.body, isCoroutine, c, /*opensScope=*/true);
        C.writeLine(cpp, "aura_rt::gc_safepoint();");  // L2 safepoint
        C.out.indentLevel_--;
        cpp << C.indentStr() << "}\n";
        if (!isIdent) { C.out.indentLevel_--; cpp << C.indentStr() << "}\n"; }
        cleanupChanElem();
        return;
    }

    // ============================================================
    // bug-163（2026-12-13，外审 BUG-E）：`for ch in s`（字符串的字符级遍历）
    //
    // 现象：`READMEs/08-control-flow.md` §8.2 承诺「for-in — 字符串遍历（字符级）」，
    //   但 string 此前落进下方「容器 range-for」兜底 ⇒ 发 `for (auto ch : *(s.get()))`，
    //   而 GcString 没有 begin/end ⇒ g++ `'begin' was not declared in this scope`。
    // 口径（Lead 裁定）：按 **UTF-8 码点**遍历，`ch` 是 `string`（每个码点的 UTF-8 子串）：
    //   `"你好"` ⇒ 2 次（不是 6 次）、`"Aura"` ⇒ 4 次。
    // ❌ 不给 GcString 加 begin/end 让 range-for 按字节跑（与「字符级」语义不符）。
    //
    // GC 安全（本分支的 `ch` 与默认分支不同——它是**每轮新分配**的对象，没有容器持有它）：
    //   1. `_s_raw` 帧槽 root（与 channel 分支同款）：compact 会移动 GcString，每轮经
    //      帧槽句柄重取基址；
    //   2. `ch` **先在块外层声明 + 单次帧槽登记**，每轮赋值 —— 只登记一个槽；
    //      （若每轮 `auto ch = ...` 再 add，则 N 轮登记 N 个槽，只在块退出才清）
    //   3. 码点字节**先 memcpy 到栈缓冲** `_cbuf` 再 `GcString::make`：make 内部 alloc
    //      可能触发 GC 移动 `_s_raw`，裸指针 `_sp` 在 alloc 之后不可信；
    //   4. `len()` 缓存为 `_slen`（int32_t 值，不受 GC 影响）。
    // `data()` 对 Rope 走 flatten（内部有 GcCompactSuspendGuard + flat_cache_ 写屏障），
    //   对 Slice 递归加 offset，因此必须用 `data()` 而不是 `raw_data()`。
    // ============================================================
    if (stmt.iterable->inferredType) {
        if (auto* primIter = dynamic_cast<const PrimSemType*>(stmt.iterable->inferredType);
            primIter && primIter->kind == PrimSemType::String) {
            const std::string var = meta::AuraNames::safeName(stmt.itemName);
            const std::string rf = "_rf_" + std::to_string(C.fn.currentFrameId_);
            cpp << C.indentStr() << "{\n";
            C.out.indentLevel_++;
            C.writeLine(cpp, "auto _s_raw = " + C.exprs->genExpr(*stmt.iterable, isCoroutine, c) + ";");
            C.writeLine(cpp, rf + ".add((aura_rt::GcObject**)&_s_raw);");
            C.writeLine(cpp, "int32_t _slen = _s_raw->len();");
            C.writeLine(cpp, "aura_rt::GcString* " + var + " = nullptr;");
            C.writeLine(cpp, rf + ".add((aura_rt::GcObject**)&" + var + ");");
            C.writeLine(cpp, "int32_t _si = 0;");
            cpp << C.indentStr() << "while (_si < _slen) {\n";
            C.out.indentLevel_++;
            C.writeLine(cpp, "const char* _sp = _s_raw->data() + _si;");
            C.writeLine(cpp, "int32_t _sn = (int32_t)aura_rt::utf8CodepointLen(_sp, (size_t)(_slen - _si));");
            C.writeLine(cpp, "char _cbuf[4] = { 0, 0, 0, 0 };");
            C.writeLine(cpp, "for (int32_t _k = 0; _k < _sn; ++_k) _cbuf[_k] = _sp[_k];");
            C.writeLine(cpp, var + " = aura_rt::GcString::make(_cbuf, (size_t)_sn);");
            C.writeLine(cpp, "_si += _sn;");
            if (stmt.body) genBlock(cpp, *stmt.body, isCoroutine, c, /*opensScope=*/true);
            C.writeLine(cpp, "aura_rt::gc_safepoint();");  // L2 safepoint
            C.out.indentLevel_--;
            cpp << C.indentStr() << "}\n";
            C.out.indentLevel_--;
            cpp << C.indentStr() << "}\n";
            return;
        }
    }

    // 默认：数组/列表遍历
    std::string iter = C.exprs->genExpr(*stmt.iterable, isCoroutine, c);
    // feature-06（B3a）：列表元素为函数值（CallableObj）时注册元素名为函数值变量
    // ——循环体内 t(...) 调用生成 invoke 接线（元素是裸 CallableObj 指针，非根）。
    bool elemIsFun = false;
    if (stmt.iterable->inferredType) {
        if (auto* ls = dynamic_cast<const ListSemType*>(stmt.iterable->inferredType))
            elemIsFun = ls->elementType
                && dynamic_cast<const FuncSemType*>(ls->elementType.get());
    }
    std::string itemVar = meta::AuraNames::safeName(stmt.itemName);
    bool savedElemIsFun = elemIsFun;
    if (elemIsFun) C.syms.callableObjVars_.insert(itemVar);
    // ============================================================
    // feature-21 P8 阶段 3：**值语义元素**的 for-in 变量登记
    //
    // 缺口实测：`for v in reflect.type("Color").unwrap().variants() { v.name() }` 旧产物
    //   `v->name()`（`_h.get()->name()`）⇒ g++ `base operand of '->' has non-pointer type
    //   'aura_rt::reflect::VariantSpec'`。根因：`ForStmt` **没有 itemType 字段** ⇒ 循环变量
    //   的 Identifier 无 inferredType ⇒ genMethodCall 的 access 判定落到裸 Identifier 的
    //   `->` 兜底；1008 行的「接收者是否需要根」也会给值语义句柄包 GcRootHandle（假根）。
    //   修法：与 `let` 变量同款——元素类型是值语义（isValueSemType）时把 itemVar 登记进
    //   `C.types.valueTypeVarNames_`（块作用域，循环结束恢复；仅影响 `.`/`->` 与根化的判定）。
    // ============================================================
    bool elemIsValueSem = false;
    bool elemIsIfaceView = false;
    std::string elemViewCpp;
    if (stmt.iterable->inferredType) {
        if (auto* ls = dynamic_cast<const ListSemType*>(stmt.iterable->inferredType)) {
            elemIsValueSem = CgExprEmitter::isValueSemType(ls->elementType.get());
            // 批 E（E1，BUG-2 连带，2026-12-15）：接口视图元素（[Shape] / [Stringer] /
            //   [Comparable<T>]…）的读取侧同样缺接口视图绑定：旧产物 `for (auto x : ...)`
            //   是视图值拷贝，循环变量无 inferredType ⇒ 方法调用落 `->` 兜底
            //   （实测 `x->area()` 坏 C++）；且 self 裸指针跨 GC 不更新。修法对齐 StmtLet
            //   的接口视图 let 绑定：`x_raw` 循环变量 + `ViewRoot<视图>` + 两张名字表。
            if (ls->elementType
                && dynamic_cast<const InterfaceSemType*>(ls->elementType.get())) {
                const std::string etCpp = C.typeSys->mapSemType(*ls->elementType);
                if (C.typeSys->isIfaceViewTypeName(etCpp)) {
                    elemIsIfaceView = true;
                    elemViewCpp = etCpp;
                }
            }
        }
    }
    const bool savedValueSem = C.types.valueTypeVarNames_.contains(itemVar);
    const bool savedForElem = C.types.forElemValueVars_.contains(itemVar);
    const bool savedViewRoot = C.syms.viewRootVarNames_.contains(itemVar);
    std::string savedViewRootType;
    if (savedViewRoot) savedViewRootType = C.syms.viewRootTypes_[itemVar];
    if (elemIsValueSem) {
        C.types.valueTypeVarNames_.insert(itemVar);   // access 判据（`.`）
        C.types.forElemValueVars_.insert(itemVar);    // 「接收者不包 GC 根」判据（表达式方法调用的根化）
    }
    if (elemIsIfaceView) {
        C.types.valueTypeVarNames_.insert(itemVar);   // 视图是值类型 ⇒ `.` 访问
        C.types.forElemValueVars_.insert(itemVar);    // 视图接收者不包 GcRootHandle（假根）
        C.syms.viewRootVarNames_.insert(itemVar);    // genIdentifier → itemVar.get()（self 跨 GC 更新）
        C.syms.viewRootTypes_[itemVar] = elemViewCpp;
    }
    if (elemIsIfaceView) {
        // 视图元素：loop 变量是 view 值（含 self）→ 用 ViewRoot 包一层（self 经
        // GcRootHandle 随 compact 更新；视图重建由 .get() 完成），与 let 视图绑定同构。
        cpp << C.indentStr() << "for (auto " << itemVar << "_raw : *" << iter << ") {\n";
        C.writeLine(cpp, "aura_rt::ViewRoot<" + elemViewCpp + "> " + itemVar
                          + "(" + itemVar + "_raw);");
    } else {
        cpp << C.indentStr() << "for (auto " << itemVar
            << " : *" << iter << ") {\n";
    }
    if (stmt.body) genBlock(cpp, *stmt.body, isCoroutine, c, /*opensScope=*/true);
    C.writeLine(cpp, "aura_rt::gc_safepoint();");  // L2 safepoint
    cpp << C.indentStr() << "}\n";
    if (!savedValueSem) C.types.valueTypeVarNames_.erase(itemVar);
    if (!savedForElem) C.types.forElemValueVars_.erase(itemVar);
    if (elemIsIfaceView) {
        if (savedViewRoot) C.syms.viewRootTypes_[itemVar] = savedViewRootType;
        else { C.syms.viewRootVarNames_.erase(itemVar); C.syms.viewRootTypes_.erase(itemVar); }
    }
    if (savedElemIsFun) C.syms.callableObjVars_.erase(itemVar);
}

void CgStmtEmitter::genLoopStmt(std::ostream& cpp, const LoopStmt& stmt,
                                 bool isCoroutine, FunctionGenContext& c) {
    cpp << C.indentStr() << "while (true) {\n";
    if (stmt.body) genBlock(cpp, *stmt.body, isCoroutine, c, /*opensScope=*/true);
    C.writeLine(cpp, "aura_rt::gc_safepoint();");  // L2 safepoint
    cpp << C.indentStr() << "}\n";
}

void CgStmtEmitter::genBreakStmt(std::ostream& cpp) {
    C.writeLine(cpp, "break;");
}

void CgStmtEmitter::genContinueStmt(std::ostream& cpp) {
    C.writeLine(cpp, "continue;");
}

} // namespace Aura
