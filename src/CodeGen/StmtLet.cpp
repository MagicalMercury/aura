#include "CgStmtEmitter.h"
#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgExprEmitter.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"
#include <sstream>

namespace Aura {

// feature-06（递归闭包辅助）："aura_rt::CallableObj<R, P1, P2>*" →
// "std::function<R(P1, P2)>"（递归闭包旧路径 lambda 的 std::function 承载；
// 按顶层逗号分割，兼容内嵌模板逗号）
static std::string callableObjToStdFunction(const std::string& cbTy) {
    static const std::string prefix = "aura_rt::CallableObj<";
    if (cbTy.rfind(prefix, 0) != 0 || cbTy.size() <= prefix.size() + 2)
        return cbTy;
    const std::string inner = cbTy.substr(prefix.size(), cbTy.size() - prefix.size() - 2);
    std::vector<std::string> parts;
    std::string cur;
    int depth = 0;
    for (const char c : inner) {
        if (c == '<') ++depth;
        else if (c == '>') --depth;
        else if (c == ',' && depth == 0) { parts.push_back(cur); cur.clear(); continue; }
        cur += c;
    }
    if (!cur.empty()) parts.push_back(cur);
    if (parts.empty()) return cbTy;
    for (auto& p : parts) {
        const auto b = p.find_first_not_of(" \t");
        const auto en = p.find_last_not_of(" \t");
        p = (b == std::string::npos) ? "" : p.substr(b, en - b + 1);
    }
    const std::string ret = parts[0];
    std::string ps;
    for (size_t i = 1; i < parts.size(); ++i) {
        if (i > 1) ps += ", ";
        ps += parts[i];
    }
    return "std::function<" + ret + "(" + ps + ")>";
}

// bug-128（B3）：初始化器是「返回 **CallableObj 值** 的调用」的判定（let/const 共用）。
//   具名函数调用：声明侧返回类型（C.syms.declaredFunRetTypes_）以 "aura_rt::CallableObj<" 开头，
//     或该函数是「签名降 auto 的形参透传」函数（aliasRetTransparentFns_，产物实为形参
//     承载的 CallableObj 指针，feature-12 批次 1 缺陷 B 补判）。
//   方法调用（bug-128 本体）：`let f = h.make(1)` —— 声明侧返回类型由 genMethodDecl
//     的 **A 遍**登记进 C.syms.declaredMethodRetTypes_（键 = ReceiverType.methodName）。泛型
//     接收者（`Box<int>`）在声明侧键是基名（`Box`）⇒ 原键未命中且 recvTypeKey 含 '<'
//     时 fallback 截 '<' 前的基名（与 genMethodCall 查 methodParamCppTypes_ 同款归一化）。
// ⚠️ 判据只认「C++ 值就是 CallableObj<...>*」的调用：返回 auto 的泛型闭包工厂、
//    返回裸 Callable / 普通值的调用一律 false（保持 auto / 原类型，不得按 CallableObj
//    静态类型绑定，否则坏 C++）。
bool CgStmtEmitter::isCallableObjReturningCall(const ASTNode& init) const {
    static const std::string kObjPfx = "aura_rt::CallableObj<";
    if (auto* ce = dynamic_cast<const CallExpr*>(&init)) {
        auto* cid = dynamic_cast<const Identifier*>(ce->callee.get());
        if (!cid) {
            // FC4-2（N-22）：callee 为成员 / 下标形式的函数值调用（如 record 函数字段值
            //   调用或 `arr[0](...)` 走 CallExpr 而非 MethodCallExpr）：两类 callee 的
            //   C++ 值都是 CallableObj（ExprCall 的 isFunValueCall / calleeIsElementAccess
            //   已走 invoke 接线）⇒ 当 callee 与调用结果均为**具体函数类型**时，返回值就是
            //   `CallableObj<...>*`。含未绑定泛型的 GcU 形态由 semTypeIsConcrete 排除。
            auto* calleeTy = ce->callee ? dynamic_cast<const FuncSemType*>(ce->callee->inferredType) : nullptr;
            auto* resTy = dynamic_cast<const FuncSemType*>(init.inferredType);
            return calleeTy && resTy
                && CgExprEmitter::semTypeIsConcrete(calleeTy)
                && CgExprEmitter::semTypeIsConcrete(resTy);
        }
        if (auto rtIt = C.syms.declaredFunRetTypes_.find(cid->name);
            rtIt != C.syms.declaredFunRetTypes_.end()
            && rtIt->second.rfind(kObjPfx, 0) == 0)
            return true;
        // feature-24 批 5（B6）：F 家族事实来自 summary（ModuleView；本地/导入统一）。
        if (C.env->isAliasRetTransparent(cid->name)) return true;
        // FC4-2（N-22）：callee 是函数类型的**值**（闭包变量 / 函数值形参 / for-in 元素）
        //   且调用结果是具体函数类型 ⇒ C++ 值即 `CallableObj<...>*`（ExprCall 对函数值 callee
        //   生成 `_cb->invoke(_cb, args)`，返回 ReturnType 的 CallableObj 映射）——让
        //   `let f = add(5)` 按 decl.inferredType（FuncSemType）映射为带类型 FrameSlot，
        //   后续 `f(1)` 自然走 invoke。
        //   保留既有 auto 判据：具名函数 / 内置 / 协程闭包名、以及 GcU 泛型闭包变量
        //   （compose()/retry() 等 auto 工厂产物，operator() 为模板、返回 auto）不命中。
        const std::string cname = cid->name;
        const std::string sname = meta::AuraNames::safeName(cname);
        const bool namedFn = C.mod.declaredFunNames_.contains(cname)
            || BuiltinRegistry::get().hasFunctionName(cname)
            || C.syms.coroClosureNames_.contains(cname);
        if (!namedFn
            && !C.syms.uClosureVars_.contains(sname)
            && !C.syms.gcULetVarNames_.contains(sname)
            && !C.syms.gcULetDecltypeVars_.contains(sname)) {
            bool isCallableObjValue = C.syms.callableObjVars_.contains(sname);
            if (!isCallableObjValue) {
                if (auto it = C.syms.gcRootTypes_.find(sname);
                    it != C.syms.gcRootTypes_.end()
                    && it->second.rfind(kObjPfx, 0) == 0)
                    isCallableObjValue = true;
            }
            // callee 是已知 CallableObj 值（函数值变量 / 形参 / 元素）⇒ ExprCall 已走
            //   invoke 接线；只需结果类型为具体函数类型即可判定返回值为 `CallableObj<...>*`。
            //   （Identifier 的 inferredType 在 Sema 侧可能是空/符号类型，不能当判据。）
            auto* resTy = dynamic_cast<const FuncSemType*>(init.inferredType);
            if (isCallableObjValue && resTy && CgExprEmitter::semTypeIsConcrete(resTy))
                return true;
        }
        return false;
    }
    if (auto* mc = dynamic_cast<const MethodCallExpr*>(&init)) {
        auto* ro = mc->object && mc->object->inferredType
            ? dynamic_cast<const RecordSemType*>(mc->object->inferredType) : nullptr;
        if (!ro || ro->canonicalName.empty()) return false;
        const std::string recvKey = ro->canonicalName;
        auto it = C.syms.declaredMethodRetTypes_.find(recvKey + "." + mc->method);
        if (it == C.syms.declaredMethodRetTypes_.end() && recvKey.find('<') != std::string::npos) {
            const std::string defKey = recvKey.substr(0, recvKey.find('<'));
            it = C.syms.declaredMethodRetTypes_.find(defKey + "." + mc->method);
        }
        if (it == C.syms.declaredMethodRetTypes_.end()) {
            // FC4-2（N-22）：具名方法未登记时，检查 record **函数字段**调用（ExprMethodCall 的
            //   closureFieldCall：`obj->f->invoke(obj->f, args)`）——字段声明类型为具体
            //   FuncSemType 且调用结果为具体函数类型 ⇒ C++ 值即 `CallableObj<...>*`。
            auto* resTy = dynamic_cast<const FuncSemType*>(init.inferredType);
            if (resTy && CgExprEmitter::semTypeIsConcrete(resTy)) {
                for (const auto& [fname, ftype] : ro->fields) {
                    if (fname == mc->method && ftype
                        && dynamic_cast<const FuncSemType*>(ftype.get())
                        && CgExprEmitter::semTypeIsConcrete(ftype.get()))
                        return true;
                }
            }
            return false;
        }
        return it->second.rfind(kObjPfx, 0) == 0;
    }
    return false;
}

void CgStmtEmitter::genLetStmt(std::ostream& cpp, const LetDecl& decl, FunctionGenContext& c) {
    // 解构 let a, b = f()：临时元组成根后逐字段绑定（三形态分发与单名 let 一致）
    if (!decl.names.empty()) {
        auto* rs = dynamic_cast<const RecordSemType*>(decl.inferredType);
        if (!rs) { /* Sema 已报错，防御返回 */ return; }
        std::string tvar = "_tup_" + std::to_string(C.fn.recordAllocCounter_++);
        C.writeLine(cpp, "auto " + tvar + "_raw = "
                  + C.exprs->genExpr(*decl.initializer, c.isCoroutine, c) + ";");
        // feature-15 S7-B1（G2 A 类点 #31）：`_tup_N_raw` 已是裸变量 ⇒ 新分支只登记帧槽，
        //   `_tup_N` 句柄不再声明；getter 走 `_tup_N_raw->_i`（旧分支仍 `_tup_N.get()->_i`）。
        //   A 类为何可切：`_tup_N` 是**生成器内部名**（不进 genIdentifier / 名字集合），
        //   且解构 let 要么在函数体顶层（槽随 RootFrame 析构清）、要么在块内（块有 Scope）。
        const bool g2Tup = true;   // S9-C7: 旧轨已删，G2 恒生效
        if (g2Tup) {
            C.writeLine(cpp, "_rf_" + std::to_string(C.fn.currentFrameId_)
                      + ".add((aura_rt::GcObject**)&" + tvar + "_raw);");
        } else {
            C.writeLine(cpp, "aura_rt::GcRootHandle<decltype(" + tvar + "_raw)> "
                      + tvar + "(" + tvar + "_raw, aura_rt::GcRootScope::ThreadLocal);");
        }
        for (size_t i = 0; i < decl.names.size() && i < rs->fields.size(); ++i) {
            std::string varName = C.nameScopes->declareCgName(decl.names[i]);
            std::string fldType = rs->fields[i].type ? C.typeSys->mapSemType(*rs->fields[i].type) : "auto";
            std::string getter = (g2Tup ? tvar + "_raw->_" : tvar + ".get()->_")
                               + std::to_string(i);
            if (C.typeSys->isIfaceViewTypeName(fldType)
                || fldType.rfind("aura_rt::Iterator", 0) == 0) {
                C.writeLine(cpp, fldType + " " + varName + "_raw = " + getter + ";");
                C.writeLine(cpp, "aura_rt::ViewRoot<" + fldType + "> " + varName
                          + "(" + varName + "_raw);");
                C.syms.viewRootVarNames_.insert(varName);
                C.syms.viewRootTypes_[varName] = fldType;
                C.types.valueTypeVarNames_.insert(varName);
            } else if (CgTypeSystem::isGcPointerType(fldType)) {
                C.writeLine(cpp, fldType + " " + varName + "_raw = " + getter + ";");
                // feature-15 S7-B5（方案 E，G2 点 #33）：解构出的**源码名**字段变量 →
                //   帧槽薄句柄。与同循环已切的 #31（`_tup_N` 内部名，裸 add）不同，
                //   这里的 varName 是源码名 ⇒ 登记 `C.syms.gcRootTypes_`，
                //   仅把声明换成 FrameSlot ⇒ `varName.get()` 用法零改动。
                C.writeLine(cpp, rootHandleDeclText(fldType, varName, varName + "_raw") + ";");
                C.syms.gcRootTypes_[varName] = fldType;
            } else {
                C.writeLine(cpp, fldType + " " + varName + " = " + getter + ";");
            }
        }
        C.fn.currentLetName_.clear();
        C.fn.expectedTemplateArgs_.clear();
        return;
    }

    // P1：非空 = 视图 let（接口视图 / 迭代器视图）→ 值绑定 + ViewRoot 包裹
    // 视图含 GC 指针 self，compact 不重写栈上裸指针，必须注册 self 为 GcRootHandle
    std::string viewRootType;
    std::string type;
    bool genericListDecl = false;   // #55：未绑定泛型元素列表声明（走 auto + decltype 包装）
    // feature-14 P2（§3.5 隐式 future）：本 let 承载 lazy task → 走
    // auto raw + GcRootHandle<decltype(raw)> 根化（同 #55 / F 家族的 decltype 路）。
    bool taskLetDecltype = false;
    if (decl.type) {
        type = C.typeSys->mapType(*decl.type);
    } else {
        // 尝试从推断的 SemType 获取 C++ 类型（仅当可生产合法 C++ 类型时使用）
        type = "auto";
        if (auto* rs = dynamic_cast<const RecordSemType*>(decl.inferredType)) {
            std::string baseName = rs->canonicalName;
            if (size_t anglePos = baseName.find('<'); anglePos != std::string::npos)
                baseName = baseName.substr(0, anglePos);
            // #57：canonicalName 含 '<' = 已是可拼 C++ 类型串（bug-17 后合法）——
            // 具体实例化 "Tree<aura_rt::GcString*>"（main 内 let 主案）与泛型上下文
            // "Tree<T>"（模板形参保留，C++ template 上下文合法、实例化后恒 GC 对象）
            // 均放行 canonicalName + "*" → 命中 isGcPointerType → _raw + GcRootHandle
            // 包装。C.types.typeAliasTemplateParams_ 排除仅防无 '<' 裸名（"Tree*" 缺模板实参
            // 坏 C++，历史防御保留）。
            // bug-155：类名必须经 `recordCppName`（唯一加工点）—— 非别名 import 的
            //   canonicalName 是**裸名**（`Box`），直接 `+ "*"` 会生成 header/impl 都
            //   不可见的 `Box*`；本模块 record 与含 `::` 的别名形态原样返回 ⇒ 逐字节不变。
            if (!baseName.empty()
                && (rs->canonicalName.find('<') != std::string::npos
                    || !C.types.typeAliasTemplateParams_.contains(baseName)))
                type = C.env->recordClassName(rs->canonicalName) + "*";
        } else if (auto* gs = dynamic_cast<const GenericSemType*>(decl.inferredType)) {
            if (!gs->resolvedName.empty()) {
                // 内置 Iterator：resolvedName 即值视图类型（aura_rt::Iterator<T>，无 *）；
                // unwrap 兜底（2026-08-26）：resolvedName 已含 '*' 或为接口/Iterator
                // 值视图 → 不再追加 '*'（否则 Optional<接口/list> 的 unwrap 元素声明侧
                // 多补 '*'，与 TypeMap::mapSemType 的 GenericSemType 分支判定一致）
                const std::string& rn = gs->resolvedName;
                if (gs->name == "Optional") {
                    // #2：无标注 let 从函数返回类型（GenericSemType{name=="Optional"}）
                    // 取声明类型时，元素 C++ 名经 optionalElemCppName + finalizeCppElem
                    // 递归补全堆 record 的 '*'（含嵌套 [Point]/Iterator<Point> 内嵌
                    // record）；否则 Optional<Point> 的 record 元素缺 '*' →
                    // Optional<Point>* 与返回侧 Optional<Point*>* 不匹配。接口/Iterator
                    // 值视图元素不加 '*'。与初始化器侧（optionalElemCppName）判定一致。
                    std::string optElem = C.typeSys->optionalElemCppName(gs, c);
                    type = optElem.empty() ? rn + "*"
                                           : "aura_rt::Optional<" + optElem + ">*";
                } else if (gs->name == "Iterator" || (!rn.empty() && rn.back() == '*')
                           || C.typeSys->isIfaceViewTypeName(rn)) {
                    // #2：迭代器/接口视图/已带 '*' 的 GenericSemType 不再追加 '*'
                    // （否则 Optional<接口/list> 的 unwrap 元素声明侧多补 '*'）。
                    // 内嵌堆 record 元素仍要补 '*'（如 Iterator<Point> 的 unwrap 元素
                    // 声明 → Iterator<Point*>，与返回侧 mapType 一致），经
                    // finalizeCppElem 递归补全；值视图元素（int32_t 等）不受影响。
                    type = C.typeSys->finalizeCppElem(rn);
                } else {
                    type = rn + "*";
                }
                if (gs->name == "Iterator" || C.typeSys->isIfaceViewTypeName(rn))
                    viewRootType = type;   // P1：迭代器/接口视图 → ViewRoot
            } else if (auto* ti = BuiltinRegistry::get().findType(gs->name)) {
                // BuiltinPrim::Other 类型无显式类型标注时（如 let m = sync.Mutex()）
                // 用 BuiltinRegistry.cppType（如 "aura_rt::Mutex*"）
                // channel<T> 仍要求显式类型标注（需要模板参数）
                type = ti->cppType;
            }
        } else if (auto* ls = dynamic_cast<const ListSemType*>(decl.inferredType)) {
            type = C.typeSys->mapSemType(*ls);
            // #55：列表元素链含未绑定泛型（[T]、[[T]]）→ mapSemType 递归产
            // "Array<auto>*" / "Array<Array<auto>*>*"（auto 非法模板实参 → 坏 C++，
            // 且与 genListExpr IIFE 实际返回类型不一致）。标记声明类型为 auto，
            // 由下方 genericListDecl 分支生成 auto + GcRootHandle<decltype>。
            // 用递归判定（listContainsUnboundGeneric）覆盖嵌套 [[T]] 形态。
            if (ls->elementType && CgExprEmitter::listContainsUnboundGeneric(ls)) {
                type = "auto";
                genericListDecl = true;   // #55：触发下方 auto + GcRootHandle<decltype> 包装分支
            }
        } else if (auto* ps = dynamic_cast<const PrimSemType*>(decl.inferredType)) {
            type = C.typeSys->mapSemType(*ps);
        } else if (auto* os = dynamic_cast<const OptionalSemType*>(decl.inferredType)) {
            // Optional<T> 推断类型 → 映射为 aura_rt::Optional<T>*
            type = C.typeSys->mapSemType(*os);
        } else if (dynamic_cast<const CallableSemType*>(decl.inferredType)) {
            // feature-06（阶段 C）：无标注 Callable 值拷贝（let g = f）→
            // aura_rt::CallableErased*（GC 堆包装——isGcPointerType 根化存储）
            type = "aura_rt::CallableErased*";
        }
    }
    // ============================================================
    // feature-21 P8（2.8 A1/A2/A3）：Any 标注的声明点替换
    //   · Any{inner} ⇒ 直接用 inner 的 C++ 类型（A1，零成本）；同时登记装箱点（容器表生产者）
    //   · Any{}      ⇒ 运行期 aura_rt::reflect::Any（A2，首次定型）
    //   · [Any]/Optional<Any> 等容器 ⇒ mapSemType 展开（[2,"d"] ⇒ Array<Variant<int,string>*>*）
    // ============================================================
    if (decl.inferredType && CgExprEmitter::containsAnySemType(decl.inferredType)) {
        if (auto* anyT = dynamic_cast<const AnySemType*>(decl.inferredType)) {
            if (anyT->inner) {
                type = C.typeSys->mapSemType(*anyT->inner);
                C.exprs->registerAnyPackingSite(*anyT->inner);
            } else {
                type = "aura_rt::reflect::Any";
            }
        } else {
            type = C.typeSys->mapSemType(*decl.inferredType);
            C.exprs->registerAnyPackingSite(*decl.inferredType);
        }
    }
    // 提取类型标注中的模板参数（如 math.Pair<float, bool>），供 genMethodCall 用于跨模块构造
    C.fn.expectedTemplateArgs_.clear();
    if (decl.type) {
        if (auto* nt = dynamic_cast<const NamedType*>(decl.type.get())) {
            if (!nt->typeArgs.empty()) {
                for (auto& ta : nt->typeArgs)
                    C.fn.expectedTemplateArgs_.push_back(C.typeSys->mapType(*ta));
            }
        }
    }

    std::string init;
    ClosureProps cp;                      // feature-15 S2：闭包属性包（S2-1 只填充、S2-2 起消费）
    if (decl.initializer) {
        C.fn.currentLetName_ = meta::AuraNames::safeName(decl.name);

        // RecordExpr 作为 let 初始值 → gc_alloc + 字段赋值
        if (auto* rec = dynamic_cast<const RecordExpr*>(decl.initializer.get())) {
            // #2：判断目标是否为 Optional（折叠 union Point|None → OptionalSemType /
            // 显式 Optional<X> 注解 → GenericSemType{name=="Optional"} / C++ 类型前缀
            // aura_rt::Optional<）。目标为 Optional 时 record 字面量不应走 record 构造
            // （gc_alloc<Optional<...>> + ->field 非法），应作为 Optional 元素装箱：
            //   - OptionalSemType 目标 → 下方 OptionalSemType 分支的 make_optional IIFE
            //   - GenericSemType{name=="Optional"} 目标 → else 兜底前的显式装箱分支
            bool targetIsOptional = false;
            if (auto* os = dynamic_cast<const OptionalSemType*>(decl.inferredType)) {
                targetIsOptional = os->elementType != nullptr;
            } else if (auto* gs = dynamic_cast<const GenericSemType*>(decl.inferredType)) {
                targetIsOptional = gs->name == "Optional";
            }
            if (!targetIsOptional && decl.type
                && C.typeSys->mapType(*decl.type).find("aura_rt::Optional<") == 0) {
                targetIsOptional = true;
            }
            // 检查是否有可用的记录类型名（含 decl.type 或 inferredType 中的 canonicalName）
            bool hasRecordType = false;
            std::string recType;
            // P3b：目标为联合（decl.inferredType 是 UnionSemType）时不走 record 构造，
            // record 字面量应作为联合变体装箱（make_variant），由下方隐式装箱逻辑处理
            bool targetIsUnion = dynamic_cast<const UnionSemType*>(decl.inferredType) != nullptr;
            if (!targetIsUnion && !targetIsOptional && decl.type) {
                recType = C.typeSys->mapType(*decl.type);
                hasRecordType = true;
            } else if (!targetIsUnion && !targetIsOptional) {
                if (auto* rs = dynamic_cast<const RecordSemType*>(decl.inferredType)) {
                    if (!rs->canonicalName.empty()) {
                        recType = rs->canonicalName + "*";
                        hasRecordType = true;
                    }
                }
            }
            if (hasRecordType) {
                bool isPtr = recType.size() > 1 && recType.back() == '*';
                if (isPtr) recType.pop_back();
                if (isPtr) {
                    init = "aura_rt::gc_alloc<" + recType + ">(&" + recType + "::_desc)";
                    // bug-184：解构/record-init 的源码名变量走声明点分配（外层同名 ⇒ 改 `<名>_1`）。
                    std::string var = C.nameScopes->declareCgName(decl.name);
                    C.writeLine(cpp, type + " " + var + "_raw = " + init + ";");
                    // feature-15 S7-B5（方案 E，G2 点 #34）：record-init let 的**源码名变量**
                    //   改为帧槽薄句柄。旧轨 `GcRootHandle<type> var(var_raw, ThreadLocal)`
                    //   逐字保留；新轨 `FrameSlot<type> var(_rf_N, var_raw)` ⇒ 产物内所有
                    //   `var.get()` 用法（本段字段赋值 / genIdentifier / 捕获面 / spawn）零改动，
                    //   `C.syms.gcRootTypes_` 的登记也**保持不变**。
                    C.writeLine(cpp, rootHandleDeclText(type, var, var + "_raw") + ";");
                    C.syms.gcRootTypes_[var] = type;
                    int recIdx = C.fn.recordAllocCounter_++;
                    // feature-15 S7-B4（G2 点 #35/#36）：record 字段值的根化改走帧槽。
                    //   ⚠️ 本路径**不在 IIFE 内**（`let x: Rec = {…}` 是 gc_alloc + 字段直写，
                    //   writeLine 直发到所在块）⇒ 位置=语句级，由所在 genBlock 的 Scope /
                    //   函数级 RootFrame 兜底清槽（与 S7-B2 #18 同款先例）。
                    const bool g2Rec = true;   // S9-C7: 旧轨已删，G2 恒生效
                    // #10：字段声明类型来源（RecordSemType.fields 按字段名查声明类型装箱）；
                    // 优先 let 声明推断类型，否则 record 字面量自身推断类型
                    const SemType* fieldRecType = decl.inferredType;
                    if (!dynamic_cast<const RecordSemType*>(fieldRecType))
                        fieldRecType = rec->inferredType;
                    for (auto& f : rec->fields) {
                        // #3：接口视图字段（值类型）→ outViewValue 置 true，跳过 GcRootHandle
                        bool isViewField = false;
                        std::string fval = f.value
                            ? C.typeSys->genRecordFieldValue(fieldRecType, *f.value, f.name,
                                                  c.isCoroutine, c, &isViewField)
                            : "???";
                        // 堆类型字段值：预求值，防止后续字段求值期间 GC 导致裸指针悬垂
                        // 用 recIdx 后缀避免同一作用域内多个 RecordExpr 的 _fv_ 变量名冲突
                        // #30：未绑定泛型字段值 → if constexpr 延迟判定（T=值不包装 /
                        // T=堆仍保护），消除 GcRootHandle<int> 假根
                        bool isHeapF = f.value && C.exprs->isHeapSemType(f.value->inferredType, &c.tParams) && !isViewField;
                        bool deferredF = isHeapF && f.value
                            && C.exprs->isDeferredGcRoot(f.value->inferredType, &c.tParams);
                        if (isHeapF && !deferredF) {
                            std::string fv = "_fv_" + std::to_string(recIdx) + "_" + meta::AuraNames::safeName(f.name);
                            std::string fh = "_fh_" + std::to_string(recIdx) + "_" + meta::AuraNames::safeName(f.name);
                            C.writeLine(cpp, "auto " + fv + " = (" + fval + ");");
                            // #35 新分支：帧槽 + 裸名消费（不声明 `_fh_`）；旧轨逐字保留。
                            if (g2Rec) {
                                C.writeLine(cpp, "_rf_" + std::to_string(C.fn.currentFrameId_)
                                          + ".add((aura_rt::GcObject**)&" + fv + ");");
                                C.writeLine(cpp, var + ".get()->" + meta::AuraNames::safeName(f.name)
                                          + " = " + fv + ";");
                            } else {
                                C.writeLine(cpp, "aura_rt::GcRootHandle<decltype(" + fv
                                          + ")> " + fh + "(" + fv + ");");
                                C.writeLine(cpp, var + ".get()->" + meta::AuraNames::safeName(f.name)
                                          + " = " + fh + ".get();");
                            }
                        } else if (deferredF) {
                            std::string fv = "_fv_" + std::to_string(recIdx) + "_" + meta::AuraNames::safeName(f.name);
                            std::string fh = "_fh_" + std::to_string(recIdx) + "_" + meta::AuraNames::safeName(f.name);
                            C.writeLine(cpp, "auto " + fv + " = (" + fval + ");");
                            C.writeLine(cpp, "if constexpr (std::is_convertible_v<decltype(" + fv
                                      + "), aura_rt::GcObject*>) {");
                            // #36 新分支：保护分支内帧槽；`else` 不登记（消除假根）。
                            if (g2Rec) {
                                C.writeLine(cpp, "    _rf_" + std::to_string(C.fn.currentFrameId_)
                                          + ".add((aura_rt::GcObject**)&" + fv + ");");
                                C.writeLine(cpp, "    " + var + ".get()->" + meta::AuraNames::safeName(f.name)
                                          + " = " + fv + ";");
                            } else {
                                C.writeLine(cpp, "    aura_rt::GcRootHandle<decltype(" + fv + ")> "
                                          + fh + "(" + fv + ");");
                                C.writeLine(cpp, "    " + var + ".get()->" + meta::AuraNames::safeName(f.name)
                                          + " = " + fh + ".get();");
                            }
                            C.writeLine(cpp, "} else {");
                            C.writeLine(cpp, "    " + var + ".get()->" + meta::AuraNames::safeName(f.name)
                                      + " = " + fv + ";");
                            C.writeLine(cpp, "}");
                        } else {
                            C.writeLine(cpp, var + ".get()->" + meta::AuraNames::safeName(f.name) + " = " + fval + ";");
                        }
                    }
                    C.fn.currentLetName_.clear();
                    C.fn.expectedTemplateArgs_.clear();
                    return;
                }
            }
        }

        // P3b：目标为"含 None 变体的联合"（int | None）且初始化为 none() 时，
        // 生成 NoneType 值（aura_rt::None），而非 Optional 指针（make_none<T>）
        bool unionHasNone = false;
        if (auto* u = dynamic_cast<const UnionSemType*>(decl.inferredType)) {
            for (auto& v : u->variants)
                if (v && dynamic_cast<const NoneSemType*>(v.get())) { unionHasNone = true; break; }
        }
        if (unionHasNone && decl.initializer && isNoneCallExpr(*decl.initializer)) {
            // 含 None 联合 + none()：全值联合（std::variant 路径）→ NoneType 值直接赋；
            // 含堆联合（aura_rt::Variant*，如 Iterator<int> | None）→ genUnionBoxing
            // 装箱为 make_variant<..., NoneType>（NoneType 是 POD，直接 &_bx）
            std::string boxed;
            if (auto* u = dynamic_cast<const UnionSemType*>(decl.inferredType)) {
                bool hasHeap = false;
                for (auto& v : u->variants)
                    if (v && C.exprs->isUnionHeapVariant(v.get(), &c.tParams)) { hasHeap = true; break; }
                if (hasHeap)
                    boxed = C.typeSys->genUnionBoxing(*u, *decl.initializer, c.isCoroutine, c);
            }
            init = boxed.empty() ? "aura_rt::None" : boxed;
        } else {
            // P3b 隐式装箱：目标为含堆联合（Variant 指针）且初始值为非联合值
            // （int/string/record/list 字面量或表达式）→ 生成 make_variant<I> 装箱
            std::string boxed;
            if (auto* u = dynamic_cast<const UnionSemType*>(decl.inferredType)) {
                boxed = C.typeSys->genUnionBoxing(*u, *decl.initializer, c.isCoroutine, c);
            }
            if (!boxed.empty()) {
                init = boxed;
            } else if (auto* os = dynamic_cast<const OptionalSemType*>(decl.inferredType)) {
                // P3a 折叠（T | None → Optional<T>）的 let 初始化：
                //   none() → make_none<elem>；普通值 → make_optional<elem>(值)，
                //   堆值经 GcRootHandle 保护（make_optional 内 alloc 可能触发 GC）
                std::string elemCpp = os->elementType ? C.typeSys->mapSemType(*os->elementType) : "";
                // 初始值表达式自身产生 Optional<T> 值（变量引用 / 函数或方法调用返回
                // Optional，如 channel.receive()）→ 直接引用，避免二次装箱；
                // 字面量 / 数组 / record / none() 会被 Sema 目标类型传播为 OptionalSemType，
                // 不能当作"已是 Optional"（否则生成裸值，类型不匹配）
                // G1 条件分支死角：ConditionalExpr 不计入 initIsOptionalValue——顶层
                // inferredType 被 propagateCanonicalName 改写为 Optional，但分支可能为
                // 裸值需逐分支装箱（genOptionalTargetInit 处理，见下方 ConditionalExpr 特判）
                bool initIsOptionalValue = dynamic_cast<const Identifier*>(decl.initializer.get())
                    || dynamic_cast<const CallExpr*>(decl.initializer.get())
                    || dynamic_cast<const MethodCallExpr*>(decl.initializer.get())
                    || dynamic_cast<const IndexExpr*>(decl.initializer.get())
                    || dynamic_cast<const MemberAccessExpr*>(decl.initializer.get());
                // A9（bugprone-branch-clone）**有意保留**：本 if/else-if 链的 :422 支与末尾
                //   else 支都是 `init = genExpr(*decl.initializer, c.isCoroutine, c, &cp);`。
                //   不合并的理由：两者语义位置不同——:422 支是「初始值已是 Optional 值 ⇒
                //   **直接引用避免二次装箱**」，末尾 else 是「无需任何装箱的兜底」；中间夹着
                //   ConditionalExpr 逐分支装箱与 `!elemCpp.empty()` 装箱两支，合并必须把
                //   这两支下沉成嵌套 if，反而更难读。
                if (isNoneCallExpr(*decl.initializer)) {
                    init = "aura_rt::make_none<" + elemCpp + ">()";
                } else if (initIsOptionalValue
                           && decl.initializer->inferredType
                           && dynamic_cast<const OptionalSemType*>(
                               decl.initializer->inferredType)) {
                    init = C.exprs->genExpr(*decl.initializer, c.isCoroutine, c, &cp);
                } else if (dynamic_cast<const ConditionalExpr*>(decl.initializer.get())) {
                    // G1 条件分支死角：`let o: Point|None = flag ? {..} : {..}` ——
                    // 逐分支按目标元素装箱（genOptionalTargetInit 对 ConditionalExpr
                    // 逐分支 make_optional / 直通），否则直赋裸 Point* 三元编译失败。
                    init = C.typeSys->genOptionalTargetInit(*decl.initializer, elemCpp,
                                                 c.isCoroutine, c);
                } else if (!elemCpp.empty()) {
                    init = C.typeSys->genOptionalBoxIIFE(elemCpp, *decl.initializer, c.isCoroutine, c);
                } else {
                    init = C.exprs->genExpr(*decl.initializer, c.isCoroutine, c, &cp);
                }
            } else {
                // #1/#2：显式 Optional<X> 注解（GenericSemType{name=="Optional"} /
                // NamedType Optional）→ 按初始化器形态装箱：
                //   some(arg) / 裸值直赋 / record 字面量（make_optional<elem>(record)）
                //   / none()（make_none<elem>）；元素为接口视图 → record→view，
                //   元素为 std::function → 显式模板参数；已是 Optional 值不装箱
                std::string optElem;
                bool targetIsOptional = false;
                // 优先 decl.type 的 mapType（与声明 C++ 类型一致，接口元素不误加 *；
                //   optionalElemCppName 从 resolvedName 提取接口元素可能带错星号，
                //   如 Comparable<Point> → "Comparable<Point>*" 而非 "Comparable<Point*>"）
                if (decl.type) {
                    if (auto* nt = dynamic_cast<const NamedType*>(decl.type.get());
                        nt && nt->name == "Optional" && nt->typeArgs.size() == 1) {
                        targetIsOptional = true;
                        optElem = C.typeSys->mapType(*nt->typeArgs[0]);
                    }
                }
                if (!targetIsOptional) {
                    if (auto* gs = dynamic_cast<const GenericSemType*>(decl.inferredType);
                        gs && gs->name == "Optional") {
                        targetIsOptional = true;
                        optElem = C.typeSys->optionalElemCppName(decl.inferredType, c);
                    }
                }
                if (targetIsOptional && !optElem.empty())
                    init = C.typeSys->genOptionalTargetInit(*decl.initializer, optElem,
                                                 c.isCoroutine, c);
                else
                    init = C.exprs->genExpr(*decl.initializer, c.isCoroutine, c, &cp);
            }
        }
        // feature-15 S2-2：读**本表达式自身**的 cp（不再读「最近一次闭包生成」的成员信号——
        // 后者会把内含闭包的信号残留到外层 let ⇒ 定型污染）。cp 是值，无「清除」概念。
        if (cp.isCoro) {
            C.syms.coroClosureNames_.insert(meta::AuraNames::safeName(decl.name));
        }
        // feature-07 Step 4（C5）：新路径协程闭包（__invoke 返回 task<T>）——
        // 不进 C.syms.coroClosureNames_（会被 isFunValueCall 直呼排除误伤），改登记
        // C.syms.closureTaskVars_ 作为 needAwait 信号（ExprCall L467-471）。
        if (cp.isCoroTask) {
            C.syms.closureTaskVars_.insert(meta::AuraNames::safeName(decl.name));
        }
        // feature-12 批次 1（方案 F，GLM5.3 C′ 方案 2026-09-14）：GcUClosure 闭包
        // 变量登记——**判据改用 Sema 推断类型**（`funcTypeHasOwnUnboundGeneric`），
        // 与顺序无关（Sema 先于 CodeGen 全量完成）。
        //
        // 为什么杀掉原机制（gcUFnRetBases_ 表 + 「生成点回填的 F 实例化类型」信号）：
        //   表/信号都依赖「生成顺序」（登记在函数体输出之后、查表在 let 生成时），
        //   跨函数时被调函数可能尚未登记 → 编号错位/查不到。
        //   Sema 判据 by construction 无顺序依赖（feature-07 的 CallableObj 路径
        //   就是这个形态：mapSemType(inferredType)）。
        //
        // 判据可靠性：funcTypeHasOwnUnboundGeneric(inferredType) 为真 ⟺ 值是多态
        // 函数值 ⟹ 必然是 F 产物（现状下所有「inferredType 含自有未绑定泛型」的
        // 闭包都落泛型域 → genGcUClosure）。
        if (!decl.type && decl.inferredType && !init.empty()) {
            if (auto* fst = dynamic_cast<const FuncSemType*>(decl.inferredType);
                fst && C.exprs->funcTypeHasOwnUnboundGeneric(fst, &c.tParams)) {
                C.syms.uClosureVars_.insert(meta::AuraNames::safeName(decl.name));
                C.syms.gcULetVarNames_.insert(meta::AuraNames::safeName(decl.name));
            }
            // feature-12 批次 1（缺陷 B 修复，2026-09-14）：签名降 auto 的泛型闭包
            // 工厂调用（`let r = retry(...)` / `let w = wrap(...)`）——其 Sema
            // inferredType 泛型**已物化**（如 retry → `(int) -> int`），
            // funcTypeHasOwnUnboundGeneric 恒 false → 上方判据失明。
            // 按「被调函数是否产出 F 产物」补登记（表由 funSignature 在第三遍 A
            // 填充，零顺序依赖）。
            if (auto* ce = dynamic_cast<const CallExpr*>(decl.initializer.get()))
                if (auto* cid = dynamic_cast<const Identifier*>(ce->callee.get()))
                    if (C.env->isGcUClosureReturning(cid->name)) {   // 批 5（B6）：summary 事实
                        C.syms.uClosureVars_.insert(meta::AuraNames::safeName(decl.name));
                        C.syms.gcULetVarNames_.insert(meta::AuraNames::safeName(decl.name));
                    }
        }
        // ============================================================
        // feature-14 P2（§3.5 隐式 future）——**登记点**（change.md §3.3 落点修正：
        // 登记必须在 let 赋值点，ExprCall 不知道自己在不在 let 初始化位置）。
        //
        // 命中条件（全部满足）：
        //   ① 在 sync 系块内（ctx().insideSyncBlock）——块外保持「调用点立即 co_await」；
        //   ② 当前函数体是协程（ctx().isCoroutine）——否则没有 co_await；
        //   ③ 初始化器是「调用型」CoroutineCall：具名协程函数 / 协程闭包值 / 协程方法；
        //   ④ 该调用确实被延迟了（未生成 co_await 前缀）——防「判据命中但实际已经
        //      立即等待」的双源漂移（如 Io 异步方法 / channel 这类内建挂起点）。
        //
        // 效果：变量类型改为 task<T>*（承载 lazy task），并登记 ctx().futureVars，
        //       使它后续作为值消费时由 genExpr 收口处 co_await 兑现。
        // ============================================================
        bool initIsCoroCall = false;
        if (decl.initializer
            && dynamic_cast<const CallExpr*>(decl.initializer.get())) {
            auto* ce = dynamic_cast<const CallExpr*>(decl.initializer.get());
            std::string cName;
            if (auto* cid = dynamic_cast<const Identifier*>(ce->callee.get()))
                cName = cid->name;
            if (std::string cExpr = cName; !cName.empty()
                && (C.env->isCoroutineFn(cExpr)   // feature-24 批 5（A1）：summary 事实
                    || C.syms.coroClosureNames_.contains(cExpr)
                    || C.syms.closureTaskVars_.contains(cName)))
                initIsCoroCall = true;
        } else if (decl.initializer
                   && dynamic_cast<const MethodCallExpr*>(decl.initializer.get())) {
            if (auto* mc = dynamic_cast<const MethodCallExpr*>(decl.initializer.get()); mc->object && mc->object->inferredType) {
                std::string recvKey;
                if (auto* r = dynamic_cast<const RecordSemType*>(mc->object->inferredType)) {
                    recvKey = r->canonicalName;
                    size_t lt = recvKey.find('<');
                    if (lt != std::string::npos) recvKey = recvKey.substr(0, lt);
                } else if (auto* is = dynamic_cast<const InterfaceSemType*>(
                               mc->object->inferredType)) {
                    recvKey = is->name;
                }
                // 🔴 feature-20 批 3（报红 B3-5 第三处）：enum 接收者同款 —— 键 = enum 类型名
                //   （与声明侧 `coroutineFunctions_` 的 `receiverType.methodName` 同源）。
                //   漏掉 ⇒ sync 块内 `let b = c.slow_is_red(io)` **不登记为 lazy future**
                //   ⇒ 承载类型不换成 `task<T>`、块尾不驱动 ⇒ 产物 `bool b = <task<bool>>`
                //   （坏 C++，只有 `g++` 能抓；§4.7.5 验收对象 ⑦）。
                else if (auto* en = dynamic_cast<const EnumSemType*>(
                             mc->object->inferredType)) {
                    recvKey = en->name;
                }
                if (!recvKey.empty()
                    && C.env->isCoroutineMethod(recvKey, mc->method))   // 批 5（A1）
                    initIsCoroCall = true;
            }
        }
        // ④ 防御：初始化器确实是本次延迟的协程调用 —— 用 init 里是否已经出现
        //    co_await 前缀反证（延迟态生成的调用串不含 co_await）。
        if (initIsCoroCall && c.insideSyncBlock && c.isCoroutine
            && !init.empty()
            && init.find("co_await ") == std::string::npos) {
            std::string fvName = meta::AuraNames::safeName(decl.name);
            registerFutureVar(fvName, c);
            // feature-14 U5：同时登记到「本块声明过的 future」（块尾驱动用，
            // 与「此刻活跃」语义不同——见 CodeGen.h 的 C.fn.futureBlockStack_）。
            registerFutureForDrive(fvName);
            // 别名链：let t2 = t（t 是 future）→ t2 也是 future（§3.5-2）
            if (auto* aid = dynamic_cast<const Identifier*>(decl.initializer.get())) {
                std::string src = resolveFutureVar(meta::AuraNames::safeName(aid->name), c);
                if (!src.empty() && src != fvName)
                    c.futureAliasOf[fvName] = src;
            }
            // 承载类型：lazy task 的 C++ 类型是 task<T>，变量持有它（指针形态走
            // GcRootHandle 根化——task 帧在 GC 堆，compact 会搬运）。T 由 Sema
            // inferredType 映射（与 genMethodCall 协商好的 co_await 结果类型同源）。
            if (!decl.type && decl.inferredType) {
                std::string inner;
                if (auto* ps = dynamic_cast<const PrimSemType*>(decl.inferredType))
                    inner = C.typeSys->mapSemType(*ps);
                else if (auto* rs = dynamic_cast<const RecordSemType*>(decl.inferredType))
                    inner = rs->canonicalName.empty() ? "" : rs->canonicalName + "*";
                else if (dynamic_cast<const CallableSemType*>(decl.inferredType))
                    inner = "aura_rt::CallableErased*";
                else if (auto* ls = dynamic_cast<const ListSemType*>(decl.inferredType))
                    inner = C.typeSys->mapSemType(*ls);
                else if (auto* os = dynamic_cast<const OptionalSemType*>(decl.inferredType))
                    inner = C.typeSys->mapSemType(*os);
                // ⚠️ **不带 '*'**：aura_rt::task<T> 是**值类型**（唯一成员是协程
                //    句柄 handle_，task.h），不是 GC 堆指针——g++ 实测
                //    `task<int32_t>* a_raw = <返回 task<int32_t> 的表达式>` 直接
                //    "cannot convert 'task<int>' to 'task<int>*'"。
                //    故承载形态 = 值绑定 + 下方新增的 taskLetDecltype 分支
                //    （auto raw + GcRootHandle<decltype(raw)>）根化。
                // ⚠️ **不做变量级根化**（与其它 GC 堆类型不同）：
                //    ① task<T> 是 move-only（task.h:143 删除拷贝）→
                //       GcRootHandle<task<T>> 的按值构造直接 "use of deleted
                //       function task(const task&)"，实测编译失败；
                //    ② 也不带 '*'（task<T> 是值不是 GC 指针，见上一段注释）；
                //    ③ 不需要根化：协程帧内每个 GC 变量都有自己的 GcRootHandle
                //       挂 threadRootLists_（gc.h:80-82 / mark_sweep.cpp:80-97），
                //       变量级根化对「帧内引用」是冗余的（见 aura-language-dev 的
                //       gc-root-protection-map）。
                //    → 故走**普通值绑定**分支（type + " " + var + " = " + init）。
                if (!inner.empty())
                    type = "aura_rt::task<" + inner + ">";
                taskLetDecltype = false;
            }
            // 已有类型标注形态（let a: int = worker(io)）：标注是「消费后的值类型」，
            // 但变量现在承载 task → 不能直接用标注。此时不做类型改写（type 保持
            // 标注映射），由下方分支按原类型生成；语义上等价于「标注形态不延迟」
            // —— 见报告的未闭合项（标注形态 P2 未纳入隐式 future）。
            if (decl.type)
                clearFutureVar(meta::AuraNames::safeName(decl.name), c);
        }
        C.fn.currentLetName_.clear();
    }

    // 空列表 [] 修复：genListExpr 在泛型上下文中可能返回 nullptr（元素类型未知）或
    // "aura_rt::Array<X>::make(0)"（空列表生成，X 可能来自 ctx().tParams 兜底而非
    // let 目标元素类型）。用 let 声明中的类型标注精确纠正元素类型——触发条件不再硬编码
    // "Array<T>"/"Array<U>"（依赖具体泛型名，闭包内 [U] 兜底 Array<A> 时不命中，
    // bug-04 主线），改为「init 是空列表生成（含 ::make(0) 或 nullptr）且 decl.type 为
    // Array 标注」→ 用 decl.type 的 mapType 精确纠正（bug-04 let 主线）。
    // feature-06 修复：判定收紧为「整体形态匹配」——旧 find("nullptr")/find("::make(0)")
    // 子串匹配会误伤内部合法含 nullptr 的非空列表 IIFE（如 [Callable] 列表元素包装的
    // CallableObj 派生 desc 初始化串 TypeDescriptor{..., 0, nullptr}）→ 2 元素 IIFE
    // 被整体替换为 make(0) → 运行时下标越界。现在：① nullptr 形态须匹配空列表兜底
    // 注释前缀（genListExpr 空元素分支唯一产物）；② make(0) 形态须 init 整体即
    // "aura_rt::Array<...>::make(0)" 表达式（前缀 + 后缀），嵌套于 IIFE 内部的
    // make(0)/nullptr 不再触发。
    bool isEmptyListInit =
        init.find("/* empty list - element type unknown */ nullptr")
            != std::string::npos
        || (init.rfind("aura_rt::Array<", 0) == 0
            && init.size() >= 9
            && init.compare(init.size() - 9, 9, "::make(0)") == 0);
    if (decl.type && isEmptyListInit) {
        std::string arrType = C.typeSys->mapType(*decl.type);
        // arrType 形如 "aura_rt::Array<X>*"，取元素类型 X 并生成 make(0)
        if (arrType.find("aura_rt::Array<") == 0) {
            size_t start = arrType.find('<') + 1;
            size_t end = arrType.rfind('>');
            std::string elem = arrType.substr(start, end - start);
            init = "aura_rt::Array<" + elem + ">::make(0)";
        }
    }

    C.fn.expectedTemplateArgs_.clear();

    // feature-06（阶段 C）：
    // ① 标注裸 Callable 目标（C++ 类型 CallableErased*）→ init 包装为 Erased 值
    //    （函数形态 → genErasedWrap；Callable 值拷贝 → genErasedInitValue 内透传）。
    //    目标签名 sig 来自 decl.inferredType（CallableSemType.origins 单签名——
    //    Sema 传播点 1 已把 init 签名并入）。
    // ② 无标注函数形态引用（let f = double / let h = p.next / let k = Point）→
    //    init 包装为 CallableObj 值（第 2 层；与闭包 IIFE 同存储形态，下方
    //    funValue 特例按类型根化）。
    if (type == "aura_rt::CallableErased*" && decl.initializer) {
        const FuncSemType* sig = nullptr;
        if (auto* dct = dynamic_cast<const CallableSemType*>(decl.inferredType))
            if (dct->origins.size() == 1) sig = dct->origins[0].get();
        init = C.exprs->genErasedInitValue(*decl.initializer, sig, c);
    } else if (decl.initializer && !init.empty()
               && dynamic_cast<const FuncSemType*>(decl.inferredType)) {
        // bug-130 形态 4（B3）：**标注为具体函数类型**的 `let/const f: fun(int) -> string = single`
        // 旧守卫是 `!decl.type`（只处理无标注绑定）⇒ 标注形态下具名函数名原样透传，
        // 产物 `CallableObj<...>* f_raw = single;`（函数指针 → 对象指针）坏 C++。
        // 去掉守卫后与无标注路径共用同一入口：genFnRefCallableObjValue 只对
        // 「具名函数名 / 方法值 / 构造器引用」返回包装 IIFE（闭包字面量 / 函数值变量 /
        // 普通调用返回空串 ⇒ 保持原值透传），不会再写第三份包装。
        // bug-186（批 7，bug-173 的回归）：目标 C++ 类型是 `CallableObj<...reflect::Any...>*`
        //   （用户写了 `fun() -> Any`）而 `f` 的返回位被 A1 特化成了 `int32_t`
        //   ⇒ 值化点按**声明类型**构造并在 thunk 内装箱。**不改特化本身**
        //   （直接调用仍 `int32_t f()`，bug-173 的零成本收益保住）。
        //   判据用**目标 C++ 类型串前缀**：`type` 已由上面的标注/推断算出，比回头
        //   解析 decl.type 更直接，且对「无标注但推断为 fun() -> Any」同样成立。
        const bool declaredAnyRet =
            type.rfind("aura_rt::CallableObj<aura_rt::reflect::Any", 0) == 0;
        std::string wrapped = C.exprs->genFnRefCallableObjValue(*decl.initializer, c, declaredAnyRet);
        if (!wrapped.empty()) init = wrapped;
    }

    // bug-184：let 声明点的 C++ 名分配 —— 外层已有同名 ⇒ `<名>_1`，无冲突恒等于原名。
    std::string varName = C.nameScopes->declareCgName(decl.name);

    // feature-06（阶段 B）：无标注 let 推断为函数类型（FuncSemType）→ 值是 GC 堆
    // CallableObj：按类型根化存储（GcRootHandle 包装——机制性消灭闭包手工包根
    // 缺陷族）。触发范围严格限定为"确为 CallableObj 产物的初始化器"：
    //   - 新路径闭包 IIFE（[&]() -> aura_rt::CallableObj<…>）
    //   - 已根化函数值变量的拷贝（.get() 尾缀）
    //   - record fun 字段读取（let back = box.f → 字段槽内 CallableObj 指针）
    // 其余形态（auto 泛型工厂调用 compose()/retry()/make_mapper() 返回模板 lambda、
    // 旧路径 lambda 产物等）保持 auto——值非 CallableObj，不得按 CallableObj 类型
    // 绑定（否则模板 lambda 无法向 CallableObj<…>* 转换，坏 C++）。
    // feature-12 批次 1（方案 F，C′ 2026-09-14）：泛型闭包（__GcUClosure_N）let
    // 根化第 6 路——判据改用 **Sema**（`C.syms.gcULetVarNames_`，由上方 Sema 判据登记），
    // **不再依赖生成顺序**。
    //
    // ⚠️ 类型串从此不需要：F 的值类型由 C++ 自行推导——生成
    //    auto g_raw = <init>;
    //    GcRootHandle<decltype(g_raw)> g(g_raw, ThreadLocal);
    // 而非显式写 `__GcUClosure_N<...>*`（后者需要跨函数传递类型串 = 顺序依赖之源）。
    if (C.syms.gcULetVarNames_.contains(meta::AuraNames::safeName(decl.name))
        && !decl.type && !init.empty()) {
        // 标记为「按 decltype 定型」——由下方统一生成（见 funValueLetDecltype 之后的尾段）
        // bug-184：本集合与下方 :862 的 `contains(varName)` 必须同一键 ⇒ 用 C++ 名登记
        //   （无冲突时 == safeName(decl.name)，行为不变）。
        C.syms.gcULetDecltypeVars_.insert(varName);
    } else if (cp.isGcU && !cp.gcUBase.empty() && !init.empty()
               && decl.initializer
               && dynamic_cast<const FunExpr*>(decl.initializer.get())) {
        // 字面量闭包（同函数内直接写 fun(...) {...}）：实例化类型已知，直接定型
        type = cp.gcUBase + "*";
        // ⚠️ cp 是值语义（本函数局部量），无需清除。
        //
        // feature-12 批次 2（2026-09-15，桥落地期暴露）：**必须加「init 是 FunExpr
        // 字面量」守卫** —— 原闭包信号族（feature-15 S2-3 已删除，现经 `ClosureProps`
        // 逐次内联传递）记录的是「**最近一次**闭包生成」的形态与实例化类型，只在
        // **函数入口**清零（DeclFun.cpp 的 funcGuard），函数体内不清。若 let 的 init 是
        // **内含闭包的调用**（如 `let r1 = b.useCb(5)`，方法默认参数闭包在 init 求值期
        // 生成并回填信号），该信号会**残留**到外层 let → 误把 `r1`（实际返回 int）定型为
        // `__GcUClosure_N*` → 生成 `__GcUClosure_1* r1_raw = ...(返回 int)` → 坏 C++。
        // 收紧后：仅当 init **本身**就是闭包字面量时才用该信号定型。
    }

    bool funValueLetDecltype = false;
    if (!decl.type && decl.inferredType && !init.empty()
        && dynamic_cast<const FuncSemType*>(decl.inferredType)) {
        auto* fst = dynamic_cast<const FuncSemType*>(decl.inferredType);
        // 顶层 CallableObj 闭包 IIFE 前缀（严格前缀——内嵌闭包 IIFE 的
        // "-> aura_rt::CallableObj<" 子串不得误判，防 compose 等包装 IIFE）
        static const std::string kClosurePfx = "[&]() -> aura_rt::CallableObj<";
        bool initIsNewClosure = init.rfind(kClosurePfx, 0) == 0;
        bool initIsRootedVarRef = init.size() >= 6
            && init.compare(init.size() - 6, 6, ".get()") == 0;
        // 具名函数调用返回 CallableObj（非 auto 泛型闭包工厂）→ 值即 CallableObj，
        // 按类型根化（与 make_multiplier()->fun(int)->int 形态；compose()/retry() 等
        // auto 工厂返回模板 lambda，不在 C.syms.declaredFunRetTypes_ 或返回 auto → 保持 auto）
        // bug-128（B3）：具名函数 / **方法**调用返回 CallableObj（非 auto 泛型闭包工厂）
        // → 值即 CallableObj，按类型根化（与 make_multiplier()->fun(int)->int 形态）；
        // compose()/retry() 等 auto 工厂返回模板 lambda ⇒ 判据 false 保持 auto。
        // 判定抽成共用入口 isCallableObjReturningCall（StmtLet.cpp 顶部；方法侧由
        // C.syms.declaredMethodRetTypes_ 的 A 遍登记支撑；feature-12 批次 1 的「签名降 auto 的
        // 形参透传函数」aliasRetTransparentFns_ 补判已并入该入口）。
        const bool initIsCallableObjFnCall =
            decl.initializer && isCallableObjReturningCall(*decl.initializer);
        // bug-219 追加（2026-12-20）：无标注函数值三元（`let c = flag ? p.to_string :
        //   p.to_string` ⇒ FuncSemType）——genConditionalExpr 已把两支生成为 CallableObj 值
        //   （三元结果即 CallableObj<sig>*），与闭包 IIFE / 字段读取同族：按静态类型根化 +
        //   登记 gcRootTypes_，后续 c() 的 calleeExpr 以 .get() 结尾 ⇒ isFunValueCall 走 invoke。
        const bool initIsConditionalFnValue =
            dynamic_cast<const ConditionalExpr*>(decl.initializer.get()) != nullptr;
        // record fun 字段读取（let back = box.f → box.get()->f）：值即字段槽内的
        // CallableObj 指针（record desc 追踪该槽，compact 会重写）——栈上副本须按
        // 静态类型根化（与显式标注 fun(int)->int 同语义），否则字段对象 compact
        // 搬移后裸指针悬垂、且调用点无 .get() 句柄可派发。record 方法值（p.next）
        // 已由上方 genFnRefCallableObjValue 包装为新 IIFE（initIsNewClosure 命中），
        // 此处仅剩"非方法的 fun 字段"（MemberAccess 目标对象为 record）。
        // bug-74：元素取出的函数值（let g = arr[0]）——初始化器为 IndexExpr（可嵌套
        // nested[0][0]），值即列表元素槽内的 CallableObj 指针，与「record fun 字段
        // 读取」同形态：栈上副本须按静态类型根化，否则 compact 搬移后裸指针悬垂，
        // 且调用点无 .get() 句柄可派发 → 直呼 g(x) 坏 C++。
        bool initIsElementFunValue = false;
        if (dynamic_cast<const IndexExpr*>(decl.initializer.get())
            && decl.initializer->inferredType
            && dynamic_cast<const FuncSemType*>(decl.initializer->inferredType))
            initIsElementFunValue = true;
        bool initIsFunFieldRead = false;
        if (auto* ma = dynamic_cast<const MemberAccessExpr*>(decl.initializer.get())) {
            auto* ro = ma->object && ma->object->inferredType
                ? dynamic_cast<const RecordSemType*>(ma->object->inferredType) : nullptr;
            if (ro) {
                std::string recKey = ro->canonicalName;
                size_t lt = recKey.find('<');
                if (lt != std::string::npos) recKey = recKey.substr(0, lt);
                // feature-24 批 5：方法存在性查 ModuleView（本地/导入统一；替代本地表 recordMethods_）
                if (!C.env->method(recKey, ma->member))
                    initIsFunFieldRead = true;
            }
        }
        if ((initIsNewClosure || initIsRootedVarRef || initIsCallableObjFnCall
             || initIsFunFieldRead || initIsElementFunValue || initIsConditionalFnValue)
            && !cp.isCoro && !C.exprs->funcTypeHasOwnUnboundGeneric(fst, &c.tParams)) {
            // feature-07 Step 4（C6/B2）：新路径闭包（initIsNewClosure 命中）的根化
            // 类型单源取 genFunExprCallableObj 回填的基类 C++ 类型（协程 =
            // CallableObj<task<T>, A...>，非协程 = 与 mapSemType 一致）——消除协程闭包
            // mapSemType(FuncSemType) 产出内层签名与对象基类不一致的双源漂移。
            if (cp.isGcU && !cp.gcUBase.empty()) {
                // feature-12 批次 1（F）：具名模板 struct 产物的 C++ 类型为
                // 「实例化后」的 __GcUClosure_N<槽型...>（非模板待推，同工具点回填）
                // ——单源取 cp.gcUBase，消除 mapSemType 与对象类型双源漂移。
                type = cp.gcUBase + "*";
            } else if (initIsNewClosure && cp.cppBaseIsCoro && !cp.cppBase.empty()) {
                type = cp.cppBase + "*";   // 协程形态：task 签名基类（唯一权威源）
            } else if (CgExprEmitter::semTypeIsConcrete(fst)) {
                type = C.typeSys->mapSemType(*fst);   // 具体签名 → 静态类型 → isGcPointerType 根化
            } else {
                type = "auto";
                funValueLetDecltype = true;   // 泛型上下文（U 由外层模板提供）→ decltype 根化
            }
        }
    }

    // feature-07 Step 4（C6 补充 —— 带类型标注形态）：协程闭包（__invoke 返回
    // task<T>）的根化类型必须与对象基类一致；标注形态 mapType(FunctionType)
    // 产出的是内层签名（CallableObj<R,A...>*）——与 IIFE 实际返回类型
    // CallableObj<task<R>,A...>* 不匹配（cannot convert）。故在初始化器为
    // 新路径协程闭包 IIFE 时统一改用 cp.cppBase（唯一权威源）。
    if (cp.cppBaseIsCoro && !cp.cppBase.empty()
        && decl.initializer
        && dynamic_cast<const FuncSemType*>(decl.inferredType))
        type = cp.cppBase + "*";

    // P1：接口视图类型 let 绑定（let s: Stringer = rec / let c: Comparable<Point> = p）
    // init 为 record 指针 → IIFE gcConstruct 适配器 + view()；
    // 接口变量透传（init 已是视图）→ 直接赋值，不包装
    if (decl.type && !init.empty()) {
        if (dynamic_cast<const NamedType*>(decl.type.get())) {
            if (C.typeSys->isIfaceViewTypeName(C.typeSys->mapType(*decl.type))) {
                if (decl.initializer
                    && dynamic_cast<const RecordSemType*>(decl.initializer->inferredType)) {
                    auto* rt = dynamic_cast<const RecordSemType*>(decl.initializer->inferredType);
                    // 复用提取出的公共方法（原内联 IIFE，行为一致）
                    init = C.typeSys->genRecordToViewIIFE(init, rt->canonicalName, C.typeSys->mapType(*decl.type));
                }
                // 接口视图变量：成员访问用 "."（.to_string()/.less() 等）
                C.types.valueTypeVarNames_.insert(varName);
                viewRootType = type;   // P1：接口视图 → ViewRoot 包裹（self 跨 GC 保护）
            }
        }
    }
    // 无类型标注的接口视图 let（let g = make_greeting()，inferredType 为 InterfaceSemType）：
    // 同样注册 C.types.valueTypeVarNames_，保证 g.greet() 用 "." 访问
    if (!decl.type && decl.inferredType) {
        if (auto* is = dynamic_cast<const InterfaceSemType*>(decl.inferredType)) {
            C.types.valueTypeVarNames_.insert(varName);
            // 接口视图 → ViewRoot 包裹。用 mapSemType（非裸 is->name）：泛型接口实例化
            // （Box<T> 自引用返回 Box<T>，bug-20 暴露的独立缺陷）时 typeArgs 须生成完整
            // C++ 名 Box<int32_t>，否则 ViewRoot<Box> 模板实参缺失坏 C++。
            viewRootType = C.typeSys->mapSemType(*is);
        }
    }

    // P1：视图 let（接口视图 / 迭代器视图）→ 值绑定 raw + ViewRoot 包裹
    // 视图含 self 裸指针，GC compact 不重写栈上指针，ViewRoot 内 GcRootHandle<GcObject*>
    // 在 GC 时被更新（updateAllReferences 步骤 1），get() 重建视图取最新 self
    // feature-06（递归闭包）：标注函数类型 + init 为旧路径 lambda 且自引用
    //（[&fact] 捕获自身）→ 值无法放入 CallableObj*（lambda 非 CallableObj），
    // 保持旧世界 std::function 两段式承载（先声明后赋值——自引用需变量先于
    // lambda 定义存在）。调用点直呼/自引用均经 std::function operator()。
    if (!viewRootType.empty() && !init.empty()) {
        C.writeLine(cpp, viewRootType + " " + varName + "_raw = " + init + ";");
        C.writeLine(cpp, "aura_rt::ViewRoot<" + viewRootType + "> " + varName + "(" + varName + "_raw);");
        C.syms.viewRootVarNames_.insert(varName);
        C.syms.viewRootTypes_[varName] = viewRootType;   // P2b：闭包捕获转 Global ViewRoot 用
    } else if (!init.empty() && init[0] == '['
               && init.find("&" + varName) != std::string::npos
               && type.find("aura_rt::CallableObj<") == 0) {
        // 递归闭包（let 变量被自身闭包引用，旧 lambda 路径产物）
        std::string sf = callableObjToStdFunction(type);
        C.writeLine(cpp, sf + " " + varName + ";");
        C.writeLine(cpp, varName + " = " + init + ";");
    } else if ((genericListDecl || funValueLetDecltype || taskLetDecltype
                || C.syms.gcULetDecltypeVars_.contains(varName)) && !init.empty()) {
        // #55：未绑定泛型元素列表 → auto 声明 + GcRootHandle<decltype> 包装。
        // decltype(arr_raw) 在 T 实例化后为 Array<X>*（继承 GcObject），模板实参合法、
        // 无假根；C.syms.gcRootTypes_ 用 decltype 形态与 DeclFun.cpp:55 / StmtMatch.cpp:186 先例一致。
        // feature-06：泛型上下文函数值 let（CallableObj<U,U>* 模板参数形态）同款——
        // decltype(raw) 为 CallableObj<U,U>*（恒 GcObject 派生指针），无假根。
        // feature-12（方案 F，C′）：F 家族多态闭包 let（__GcUClosure_N<...>*）同款——
        // **defer 到 C++ 自行推导类型**，根化不依赖任何跨函数类型串（顺序无关）。
        C.writeLine(cpp, "auto " + varName + "_raw = " + init + ";");
        // feature-15 S7-B5（方案 E，G2 点 #38）：decltype 形态句柄 → 帧槽薄句柄。
        //   ⚠️ 模板实参仍是 `decltype(<varName>_raw)`（裸名，声明照旧保留）——不能换成
        //   源码名（否则 decltype 引用不存在的变量 ⇒ 坏 C++，且捕获槽类型串同步失效）。
        C.writeLine(cpp, rootHandleDeclText("decltype(" + varName + "_raw)", varName,
                                          varName + "_raw") + ";");
        C.syms.gcRootTypes_[varName] = "decltype(" + varName + "_raw)";
    } else if (CgTypeSystem::isGcPointerType(type) && !init.empty()) {
        C.writeLine(cpp, type + " " + varName + "_raw = " + init + ";");
        // feature-15 S7-B5（方案 E，G2 点 #39）：类型化句柄 → 帧槽薄句柄。
        //   类型串本就登记具体 C++ 类型（如 `aura_rt::GcString*`），捕获槽类型零变化。
        C.writeLine(cpp, rootHandleDeclText(type, varName, varName + "_raw") + ";");
        C.syms.gcRootTypes_[varName] = type;
    } else {
        C.writeLine(cpp, type + " " + varName +
                  (init.empty() ? ";" : " = " + init + ";"));
    }

    // feature-21 P8（2.8 / P0-2 第三路径）：静态类型 Any 的局部变量 —— `v.p` 是 GC 指针，
    //   声明后立刻发 Ref 模式根（gc.h:92 `GcRootHandle(T& ref)`；ptr_ref_ 指向 Any::v.p 的
    //   地址 ⇒ 之后 `a = <新 Any>` 改同一地址，GC 读到新值）。
    //   A1 已替换成具体类型的场景不产生 Any ⇒ 本处只在真出现 Any 时发。
    // ⚠️ 落点 = 五分支链**之后**（不是分支内部）：Any 走的是上面的 else 值声明分支。
    if (!init.empty() && type == "aura_rt::reflect::Any") {
        // feature-15 S7-B1（G2 A 类点 #40）：`_any_h_N` 是**生成器内部名**（不进任何名字集合），
        //   直接对 `Any::v.p` 的地址登记帧槽 —— 与旧 Ref 模式语义等价
        //   （都指向同一地址，`a = <新 Any>` 赋值后 GC 读到新值）。
        //   S9-C7：旧轨分支已删除；`anyH` 仍计算以保持 C.fn.recordAllocCounter_ 编号不变。
        const std::string anyH = "_any_h_" + std::to_string(C.fn.recordAllocCounter_++);
        (void)anyH;
        C.writeLine(cpp, "_rf_" + std::to_string(C.fn.currentFrameId_)
                  + ".add((aura_rt::GcObject**)&" + varName + ".v.p);");
        // D13：登记 Any 变量名 —— 闭包捕获时 desc 走 anySlotOffsets（kind-aware）
        C.syms.anyValueVarNames_.insert(varName);
    }

    // 跟踪字符串变量（用于后续 string + T 拼接检测 / s = s + x → append 优化）
    // 匹配 make_string / concat / intern_string 三种 string 生成路径
    // Bug 修复：IIFE 包裹的复杂 init（如 let i = float("Infinity")! 生成的
    //   [&]() -> auto { ...intern_string("Infinity")... }()）内部含 intern_string
    //   子串但结果不是 string → 排除 IIFE 顶层 substring 匹配
    //   （IIFE 结果类型由下方 Sema inferredType 判定，string 场景仍会被标记）
    if (!init.empty() && !(init.size() > 4 && init.compare(0, 4, "[&](") == 0) &&
        (init.find("aura_rt::make_string") != std::string::npos ||
         init.find("aura_rt::concat") != std::string::npos ||
         init.find("aura_rt::intern_string") != std::string::npos ||
         init.find("aura_rt::string_of") != std::string::npos)) {
        C.syms.stringVarNames_.insert(varName);
    }
    // Sema 推断类型为 string → 标记（覆盖 IIFE / 复杂表达式返回 string 的场景）
    if (decl.inferredType) {
        if (auto* p = dynamic_cast<const PrimSemType*>(decl.inferredType)) {
            if (p->kind == PrimSemType::String)
                C.syms.stringVarNames_.insert(varName);
        }
    }

    // 跟踪值类型变量（如 Path，用 . 而非 ->）
    // 排除 GC 堆指针类型：content=io.read_file(...) 的 init 是 IIFE 包装，
    // 内部可能包含 path::new_(...)，但不能因此把 GcString* 类型的 content 误判为值类型
    if (C.syms.gcRootTypes_.count(varName) == 0 && !init.empty() && (
        init.find("path::") != std::string::npos ||
        init.find("Path(") != std::string::npos)) {
        C.types.valueTypeVarNames_.insert(varName);
    }
    if (decl.type) {
        if (auto* nt = dynamic_cast<const NamedType*>(decl.type.get())) {
            if (nt->name == "Path" || (!nt->namespacePrefix.empty() && nt->namespacePrefix[0] == "path"))
                C.types.valueTypeVarNames_.insert(varName);
        }
    }
    // Phase 4: 通过 Sema 推断类型识别值类型（Io/Path 等）
    if (decl.inferredType) {
        if (auto* g = dynamic_cast<const GenericSemType*>(decl.inferredType)) {
            if (auto* ti = BuiltinRegistry::get().findType(g->name)) {
                if (!ti->isHeap)
                    C.types.valueTypeVarNames_.insert(varName);
            }
        }
    }
    // Phase 4 fallback: 通过初始化代码模式检测 Path 值类型
    if (!init.empty()) {
        if (init.find("io.cwd()") != std::string::npos ||
            init.find("io.file_exists") != std::string::npos) {
            C.types.valueTypeVarNames_.insert(varName);
        }
    }

    // 跟踪 channel 类型变量（用于后续 method call co_await 判定和 for-in-channel 展开）
    if (!init.empty() && init.find("Channel<") != std::string::npos) {
        C.syms.channelVarNames_.insert(varName);
    }

    // feature-15 S2：原「单点清除闭包 F 信号」已删除——消费侧改读 cp（值语义，
    // 无成员状态可清）。S2-3 已把该信号族成员整体移除。
    C.syms.gcULetDecltypeVars_.clear();
}

void CgStmtEmitter::genConstStmt(std::ostream& cpp, const ConstDecl& decl, FunctionGenContext& c) {
    std::string type = decl.type
        ? C.typeSys->mapType(*decl.type) : "auto";

    C.fn.expectedTemplateArgs_.clear();
    if (decl.type) {
        if (auto* nt = dynamic_cast<const NamedType*>(decl.type.get())) {
            if (!nt->typeArgs.empty()) {
                for (auto& ta : nt->typeArgs)
                    C.fn.expectedTemplateArgs_.push_back(C.typeSys->mapType(*ta));
            }
        }
    }

    // P3b：目标为"含 None 变体的联合"且初始化为 none() 时生成 NoneType 值
    std::string init;
    ClosureProps cp;                      // feature-15 S2：闭包属性包（S2-1 只填充、S2-2 起消费）
    if (decl.initializer) {
        bool unionHasNone = false;
        if (auto* u = dynamic_cast<const UnionSemType*>(decl.inferredType)) {
            for (auto& v : u->variants)
                if (v && dynamic_cast<const NoneSemType*>(v.get())) { unionHasNone = true; break; }
        }
        if (unionHasNone && isNoneCallExpr(*decl.initializer)) {
            init = "aura_rt::None";
        } else {
            // P3b 隐式装箱：目标为含堆联合（Variant 指针）且初始值为非联合值 → make_variant
            std::string boxed;
            if (auto* u = dynamic_cast<const UnionSemType*>(decl.inferredType)) {
                boxed = C.typeSys->genUnionBoxing(*u, *decl.initializer, c.isCoroutine, c);
            }
            if (!boxed.empty())
                init = boxed;
            else
                init = C.exprs->genExpr(*decl.initializer, c.isCoroutine, c, &cp);
        }
    }

    // bug-133：const 绑定的协程闭包同样需要 needAwait 登记 —— 与 genLetStmt（`:432-440`）对齐。
    // 原仅 genLetStmt 登记 C.syms.closureTaskVars_ ⇒ const 协程闭包的**调用点**缺 co_await，
    // 生成 `<R>* t_raw = ...->invoke(...)`（invoke 实返 task<R>）⇒ cannot convert。
    if (cp.isCoroTask)
        C.syms.closureTaskVars_.insert(meta::AuraNames::safeName(decl.name));

    C.fn.expectedTemplateArgs_.clear();

    // feature-06（阶段 C）：标注裸 Callable 目标 → init 包装为 Erased 值；
    // 无标注函数形态引用 → CallableObj 值包装（同 genLetStmt）
    if (type == "aura_rt::CallableErased*" && decl.initializer) {
        const FuncSemType* sig = nullptr;
        if (auto* dct = dynamic_cast<const CallableSemType*>(decl.inferredType))
            if (dct->origins.size() == 1) sig = dct->origins[0].get();
        init = C.exprs->genErasedInitValue(*decl.initializer, sig, c);
    } else if (decl.initializer && !init.empty()
               && dynamic_cast<const FuncSemType*>(decl.inferredType)) {
        // bug-130 形态 4（B3）：**标注为具体函数类型**的 `let/const f: fun(int) -> string = single`
        // 旧守卫是 `!decl.type`（只处理无标注绑定）⇒ 标注形态下具名函数名原样透传，
        // 产物 `CallableObj<...>* f_raw = single;`（函数指针 → 对象指针）坏 C++。
        // 去掉守卫后与无标注路径共用同一入口：genFnRefCallableObjValue 只对
        // 「具名函数名 / 方法值 / 构造器引用」返回包装 IIFE（闭包字面量 / 函数值变量 /
        // 普通调用返回空串 ⇒ 保持原值透传），不会再写第三份包装。
        // bug-186（批 7，bug-173 的回归）：目标 C++ 类型是 `CallableObj<...reflect::Any...>*`
        //   （用户写了 `fun() -> Any`）而 `f` 的返回位被 A1 特化成了 `int32_t`
        //   ⇒ 值化点按**声明类型**构造并在 thunk 内装箱。**不改特化本身**
        //   （直接调用仍 `int32_t f()`，bug-173 的零成本收益保住）。
        //   判据用**目标 C++ 类型串前缀**：`type` 已由上面的标注/推断算出，比回头
        //   解析 decl.type 更直接，且对「无标注但推断为 fun() -> Any」同样成立。
        const bool declaredAnyRet =
            type.rfind("aura_rt::CallableObj<aura_rt::reflect::Any", 0) == 0;
        std::string wrapped = C.exprs->genFnRefCallableObjValue(*decl.initializer, c, declaredAnyRet);
        if (!wrapped.empty()) init = wrapped;
    } else if (!decl.type && decl.initializer
               && dynamic_cast<const CallableSemType*>(decl.inferredType)) {
        // 无标注 Callable 值拷贝 → CallableErased*（根化）
        type = "aura_rt::CallableErased*";
    }

    // bug-184：const 声明点的 C++ 名分配（同 genLetStmt）。
    std::string varName = C.nameScopes->declareCgName(decl.name);

    // feature-06（阶段 B）：无标注 const 推断为函数类型（具体 FuncSemType）→
    // CallableObj 值按静态类型根化（与 genLetStmt 同机制；旧 lambda 产物保持 auto）。
    if (!decl.type && decl.inferredType && !init.empty()
        && dynamic_cast<const FuncSemType*>(decl.inferredType)) {
        auto* fst = dynamic_cast<const FuncSemType*>(decl.inferredType);
        static const std::string kClosurePfx = "[&]() -> aura_rt::CallableObj<";
        const bool initIsNewClosure = init.rfind(kClosurePfx, 0) == 0;
        // FC4-2（N-22）：函数值调用（`let/const f = add(5)`）的调用点守卫 IIFE 也以 `[&]`
        //   开头（`[&](auto&&... _as) -> auto { auto* _cb… }(...)`，ExprCall 的 callee guard），
        //   不是内层刻意保留的旧路径递归 lambda（`[&fact](...)`）；不得按 initIsOldLambda
        //   排除，否则 const 形态落回 `const auto f`、后续 f(1) 裸调用坏 C++。
        const bool initIsInvokeGuardIIFE =
            init.rfind("[&](auto&&... _as) -> auto { auto* _cb", 0) == 0;
        const bool initIsOldLambda = init[0] == '[' && !initIsNewClosure && !initIsInvokeGuardIIFE;
        // bug-128（B3）：与 genLetStmt 共用同一入口（具名函数 / 方法调用返回 CallableObj）。
        const bool initIsCallableObjFnCall =
            decl.initializer && isCallableObjReturningCall(*decl.initializer);
        // bug-219 追加（2026-12-20）：无标注函数值三元（const 版与 genLetStmt 同机制）。
        const bool initIsConditionalFnValue =
            dynamic_cast<const ConditionalExpr*>(decl.initializer.get()) != nullptr;
        // record fun 字段读取（const back = box.f）：与 genLetStmt 同——字段槽内
        // CallableObj 指针须按静态类型根化（compact 搬移后调用点 .get() 取新址）
        // bug-74：元素取出的函数值（const g = arr[0]）——与 genLetStmt 同（元素槽内
        // CallableObj 指针须按静态类型根化，compact 搬移后调用点 .get() 取新址）
        bool initIsElementFunValue = false;
        if (dynamic_cast<const IndexExpr*>(decl.initializer.get())
            && decl.initializer->inferredType
            && dynamic_cast<const FuncSemType*>(decl.initializer->inferredType))
            initIsElementFunValue = true;
        bool initIsFunFieldRead = false;
        if (auto* ma = dynamic_cast<const MemberAccessExpr*>(decl.initializer.get())) {
            auto* ro = ma->object && ma->object->inferredType
                ? dynamic_cast<const RecordSemType*>(ma->object->inferredType) : nullptr;
            if (ro) {
                std::string recKey = ro->canonicalName;
                if (const size_t lt = recKey.find('<'); lt != std::string::npos) recKey = recKey.substr(0, lt);
                if (!C.env->hasLocalRecordMethod(recKey, ma->member))
                    initIsFunFieldRead = true;
            }
        }
        // feature-07 Step 4（C7/B2）：与 C6 平行——新路径闭包根化类型单源取
        // cp.cppBase（协程 = CallableObj<task<T>, A...>）；非新闭包保持原路径。
        if (!initIsOldLambda && !cp.isCoro
            && (initIsNewClosure || initIsCallableObjFnCall || initIsFunFieldRead
                || initIsElementFunValue || initIsConditionalFnValue)) {
            if (initIsNewClosure && cp.cppBaseIsCoro && !cp.cppBase.empty())
                type = cp.cppBase + "*";   // 协程形态（同 C6）
            else if (CgExprEmitter::semTypeIsConcrete(fst))
                type = C.typeSys->mapSemType(*fst);
        }
    }

    // bug-132：带类型标注的 const 协程闭包补偿 —— 与 genLetStmt 同款。
    // genConstStmt 原缺这段 ⇒ mapType(FunctionType) 产出内层签名
    // CallableObj<R,A...>*，而 IIFE 实际返回 CallableObj<task<R>,A...>* ⇒ cannot convert。
    if (cp.cppBaseIsCoro && !cp.cppBase.empty()
        && decl.initializer
        && dynamic_cast<const FuncSemType*>(decl.inferredType))
        type = cp.cppBase + "*";

    // GC 指针类型 const 变量 → 包装为 GcRootHandle
    if (CgTypeSystem::isGcPointerType(type) && !init.empty()) {
        C.writeLine(cpp, "const " + type + " " + varName + "_raw = " + init + ";");
        // feature-15 S7-B5（方案 E，G2 点 #41）：const GC 变量 → 帧槽薄句柄。
        //   const 处理与旧轨**同款**：调用侧 `const_cast<T&>(<varName>_raw)` 得到非 const
        //   指针值，FrameSlot 的 `T` 恒为非 const 指针类型（`FrameSlot` 自身不做 const_cast）。
        //   旧轨 `GcRootHandle<T> name(const_cast<T&>(raw), ThreadLocal)` 逐字保留。
        C.writeLine(cpp, rootHandleDeclText(type, varName,
                                          "const_cast<" + type + "&>(" + varName + "_raw)") + ";");
        C.syms.gcRootTypes_[varName] = type;
    } else {
        C.writeLine(cpp, "const " + type + " " + varName +
                  (init.empty() ? ";" : " = " + init + ";"));
    }
}

} // namespace Aura
