#include "CgExprEmitter.h"
#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgStmtEmitter.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"
#include <sstream>

namespace Aura {

std::string CgExprEmitter::genMemberAccess(const MemberAccessExpr& e, FunctionGenContext& c) {
    // enum 变体访问（Color.Red / ErrorCode.not_found）→ **壳的静态变体单例** `Enum::Variant`
    // 🔴 定死（§4.4-⑨ 改动 4）：形态 1/2 都产出静态单例 ⇒ 一条分支通吃两形态，
    //    且与形态 1 的 `_Tag _tag;` 表示一致（单例值 = tag）。
    // 🔴 E-1：判据是【Sema 写进 AST 的标记】`e.enumVariantAccess`，不是「名字在某个 enum
    //    名字集合里」——纯名字判据在影子变量（内层 `let Color = ...`）下会误判 ⇒ 静默生成
    //    `Color::x`。标记由 SemAnalyzer::inferMemberAccess 在【符号表解析为类型】时置位
    //    （§4.4-④ 改动 8），CodeGen 只读。
    if (e.enumVariantAccess && e.object) {
        if (auto* id = dynamic_cast<const Identifier*>(e.object.get())) {
            // 批 5（T1）第 ③ 处：单例名走 `enumVariantCppName`（与 DeclEnum.cpp 的壳内声明 /
            //   类外定义**同源**）。Aura 侧写法 `Foo.Foo` 不变；`enum type Foo = { Foo }` ⇒
            //   C++ 名 `Foo::Foo_v`（C++ 禁止静态成员与类同名）。
            // bug-151：壳名要补**非别名 import** 的模块前缀 —— 裸 `Color::Red` 在本单元
            //   命名空间里不可见（`aura_mod_lib::Color` 才是真名）。`importedTypeCppName`
            //   对跨模块 enum 不补 `*`（壳是值类型），本模块类型返回空串 ⇒ 逐字节不变。
            const std::string shellNs = C.env->bareTypeCppName(id->name);
            const std::string shell = shellNs.empty() ? meta::AuraNames::safeName(id->name) : shellNs;
            return shell + "::" + CgDeclEmitter::enumVariantCppName(id->name, e.member);
        }
        if (auto* ma = dynamic_cast<const MemberAccessExpr*>(e.object.get())) {
            // bug-151：**别名** import 的限定名形态 `lib.Color.Red` —— object 是
            //   `MemberAccess(lib.Color)`。Sema 侧的变体分支已按「别名 + 导入 enum 类型」
            //   解析并置位本标记（ExprInferMisc.cpp 的二级路径），这里只需拼 C++ 名：
            //   `lib::Color::Red`（`lib` 是 .cpp 顶部的 `namespace lib = aura_mod_x;`，
            //   变体访问只可能出现在函数体 ⇒ 恒在 impl 侧，header 不需要该别名）。
            //   变体名仍走 `enumVariantCppName`（撞壳名 ⇒ `_v` 后缀，与壳内声明同源）。
            if (auto* aid = dynamic_cast<const Identifier*>(ma->object.get())) {
                return meta::AuraNames::safeName(aid->name) + "::" + meta::AuraNames::safeName(ma->member)
                     + "::" + CgDeclEmitter::enumVariantCppName(ma->member, e.member);
            }
        }
    }

    // feature-06（阶段 C）：方法值（p.next——record 方法在取值位置）→ __mv_N 包装
    //（CallableObj 值，cap_recv 槽承载 receiver）。判定：Sema 推断为 FuncSemType
    //（方法值）+ `isRecordMethodValue`（本模块方法 / 跨模块方法 / 字段排除）。
    // 字段访问（含闭包字段值）保持 obj->field 原路径。
    // bug-153：判据从「recordMethods_ 查表」换成共用的 `isRecordMethodValue` ——
    //   `recordMethods_` 只登记本模块方法 ⇒ 跨模块 `p.get` 恒 miss（生成 `p.get()->get`）。
    if (e.object && e.object->inferredType && e.inferredType
        && dynamic_cast<const FuncSemType*>(e.inferredType)) {
        if (auto* ro = dynamic_cast<const RecordSemType*>(e.object->inferredType)) {
            if (C.typeSys->isRecordMethodValue(*ro, e.member)) {
                if (std::string w = genFnRefCallableObjValue(e, c); !w.empty()) return w;
            }
        }
    }
    // bug-68：Union receiver 字段直访（h.v.x，v: int | Point）→ 逐变体 get-if 分派
    //（镜像 ExprMethodCall.cpp genUnionDispatch：按 active index 取具体变体字段；
    // 含该字段的变体 → 具体类型 .field；其余 → default 抛 type_error）。
    // 表示形态：有堆变体 → aura_rt::Variant<...>*（->index()/->get<I>()）；
    // 全值 → aura_rt::ValueVariant<...>（.index()/.get<I>()），与 StmtMatch 一致。
    // Sema inferMemberAccess 已按「任一 record 变体含该字段」前置校验。
    if (e.object && e.object->inferredType) {
        if (auto* u = dynamic_cast<const UnionSemType*>(e.object->inferredType)) {
            std::vector<size_t> hit;
            std::vector<std::string> varCpp;
            const SemType* fieldType = nullptr;
            bool hasHeap = false;
            for (size_t k = 0; k < u->variants.size(); ++k) {
                auto& v = u->variants[k];
                varCpp.push_back(v ? C.typeSys->mapSemType(*v) : "void");
                if (v && isUnionHeapVariant(v.get(), &c.tParams)) hasHeap = true;
                auto* rec = v ? dynamic_cast<const RecordSemType*>(v.get()) : nullptr;
                if (!rec) continue;
                for (const auto& [name, st] : rec->fields) {
                    if (name == e.member) {
                        hit.push_back(k);
                        if (!fieldType) fieldType = st.get();
                        break;
                    }
                }
            }
            std::string retType = fieldType ? C.typeSys->mapSemType(*fieldType) : "void";
            std::ostringstream uout;
            uout << "[&]() -> " << retType << " {\n";
            C.out.indentLevel_++;
            // S7-B0：联合字段访问 IIFE 的清理守卫（旧轨返回空串 ⇒ 产物逐字不变）
            uout << iifeScopeGuardStmt(C.indentStr());
            std::string objExpr = genExpr(*e.object, false, c);
            uout << C.indentStr() << "auto _fa_v = (" << objExpr << ");\n";
            if (hasHeap) {
                // feature-15 S7-B4（G2 点 #6）：`_fa_v` 的根化改走帧槽（IIFE 自带 Scope）。
                //   本句柄是**纯 RAII 根**（0 个消费点：下方访问全走裸变量 `_fa_v`）
                //   ⇒ 只 add、不声明 `_fa_rh`。S9-C7：旧轨分支已删除。
                uout << C.indentStr() << "_rf_" << C.fn.currentFrameId_
                     << ".add((aura_rt::GcObject**)&_fa_v);\n";
            }
            std::string acc = hasHeap ? "->" : ".";
            if (hit.empty()) {
                // 防御：正常编译产物不可达（Sema 已拦截无字段联合）
                uout << C.indentStr() << "throw aura_rt::make_type_error(\"TypeError: variant has no field '"
                     << e.member << "'\");\n";
            } else if (hit.size() == 1) {
                size_t I = hit[0];
                uout << C.indentStr() << "if (_fa_v" << acc << "index() != " << I
                     << ") throw aura_rt::make_type_error(\"TypeError: union ("
                     << u->toString() << ") active variant has no field '" << e.member << "'\");\n";
                uout << C.indentStr() << "return _fa_v" << acc << "get<" << I << ">()"
                     << (!varCpp[I].empty() && varCpp[I][varCpp[I].size()-1] == '*' ? "->" : ".")
                     << meta::AuraNames::safeName(e.member) << ";\n";
            } else {
                uout << C.indentStr() << "switch (_fa_v" << acc << "index()) {\n";
                C.out.indentLevel_++;
                for (size_t I : hit) {
                    uout << C.indentStr() << "case " << I << ": return _fa_v" << acc
                         << "get<" << I << ">()"
                         << (!varCpp[I].empty() && varCpp[I][varCpp[I].size()-1] == '*' ? "->" : ".")
                         << meta::AuraNames::safeName(e.member) << ";\n";
                }
                uout << C.indentStr() << "default: throw aura_rt::make_type_error(\"TypeError: union ("
                     << u->toString() << ") active variant has no field '" << e.member << "'\");\n";
                C.out.indentLevel_--;
                uout << C.indentStr() << "}\n";
            }
            C.out.indentLevel_--;
            uout << C.indentStr() << "}()";
            return uout.str();
        }
    }
    std::string obj = genExpr(*e.object, false, c);
    bool isPointer = true;
    if (auto* id = dynamic_cast<const Identifier*>(e.object.get())) {
        if (C.types.valueTypeVarNames_.contains(id->name)) {
            isPointer = false;
        }
    }
    std::string access = isPointer ? "->" : ".";
    return obj + access + meta::AuraNames::safeName(e.member);
}

// ============================================================
// P4：联合接收者动态分派（方法调用）
// 生成运行时类型判定：单支持变体 → 检查 index 后直调；多变体 → switch 分派。
// 激活变体不支持该调用时抛 TypeError（make_type_error）。
// 注：IIFE 内不能含 co_await（C++ 限制），参数含 co_await 的联合分派 v1 不支持。
// ============================================================
std::string CgExprEmitter::genUnionDispatch(const MethodCallExpr& e,
                                            const UnionSemType& u,
                                            bool isCoroutine, FunctionGenContext& c) {
    // 支持变体判定（镜像 Sema inferMethodCallOnVariant）：
    //   - 接口变体：方法在接口方法集中
    //   - 内置类型变体（string / [T] / 内置泛型）：BuiltinRegistry 有该方法
    //   - record / None / Optional / 嵌套联合：不支持（无法静态判定，参数兼容过滤语义）
    std::vector<size_t> sups;
    for (size_t k = 0; k < u.variants.size(); ++k) {
        auto& v = u.variants[k];
        if (!v) continue;
        if (dynamic_cast<const NoneSemType*>(v.get())) continue;
        if (auto* iface = dynamic_cast<const InterfaceSemType*>(v.get())) {
            for (auto& m : iface->methods)
                if (m.name == e.method) { sups.push_back(k); break; }
            continue;
        }
        std::string typeKey;
        if (auto* p = dynamic_cast<const PrimSemType*>(v.get()))
            if (p->kind == PrimSemType::String) typeKey = "string";
        if (dynamic_cast<const ListSemType*>(v.get())) typeKey = "[T]";
        if (auto* g = dynamic_cast<const GenericSemType*>(v.get()))
            if (BuiltinRegistry::get().findType(g->name)) typeKey = g->name;
        if (typeKey.empty()) continue;
        if (BuiltinRegistry::get().findMethod(typeKey, e.method, static_cast<int>(e.args.size())))
            sups.push_back(k);
    }
    if (sups.empty()) {
        // Sema 已静态拦截；防御：运行时 TypeError（正常编译产物不可达）
        return "([]{ throw aura_rt::make_type_error(\"TypeError: variant has no method '"
               + e.method + "'\"); })()";
    }

    const std::string obj = genExpr(*e.object, isCoroutine, c);
    std::vector<std::string> argExprs;
    for (const auto & arg : e.args)
        argExprs.push_back(arg ? genExpr(*arg, isCoroutine, c) : "???");

    // 返回类型：Sema 合并结果（合并为联合时 v1 用 auto 推导，用户需保证各变体返回一致）
    std::string retType = "auto";
    if (e.inferredType && !dynamic_cast<const UnionSemType*>(e.inferredType))
        retType = C.typeSys->mapSemType(*e.inferredType);
    // NoneType 返回（如 append）→ IIFE 返回 void，调用点不 return 值
    const bool retIsVoid = retType == "aura_rt::NoneType";
    if (retIsVoid) retType = "void";

    std::ostringstream out;
    // bug-77: method-call receiver evaluation window (union dispatch path).
    // C++17 [expr.call]/8: the postfix-expression (the receiver) is evaluated
    // BEFORE the arguments. The old form bound a raw receiver reference first
    // and then evaluated the arguments; that reference is a PLAIN pointer with
    // no root, so an argument triggering GC (intern_string / concat / gc_force)
    // could compact the object and leave it dangling -> UAF.
    // Hardening (same shape as G6, see ExprCall.cpp:721-779): pass arguments as
    // a parameter pack, so they are evaluated AT THE CALL SITE (before the
    // receiver); bind the receiver inside the lambda body and root it via
    // GcRootHandle so compact rewrites it. All access goes through the handle
    // (one pack expansion only, matching G6 fixed form). co_await arguments
    // stay at the call site: C++20 forbids co_await in a deduced-return lambda.
    const int dspHid = C.fn.unionDispatchCounter_++;
    out << "[&](auto&&... _as) -> " << retType << " {\n";
    C.out.indentLevel_++;
    // S7-B0：联合分派 IIFE（实参包）的清理守卫（旧轨返回空串 ⇒ 产物逐字不变）
    out << iifeScopeGuardStmt(C.indentStr());
    out << C.indentStr() << "auto&& _dsp_v" << dspHid << " = (" << obj << ");\n";
    // feature-15 S7-B4（G2 点 #7）：`_dsp_v{id}` 的根化改走帧槽（IIFE 自带 Scope）。
    //   4 个消费点（下方 `.get()->index()` / `.get()->get<I>()`）统一经 `dspHandle` 收口：
    //   新 = 裸名 `_dsp_v{id}`，旧 = `_dsp_h{id}.get()`。两种形态取的是同一地址
    //   （旧轨 Ref 模式 ptr_ref_ = &_dsp_v{id}）。旧轨逐字保留句柄声明。
    const bool g2 = true;   // S9-C7: 旧轨已删，G2 恒生效
    const std::string dspHandle = g2 ? ("_dsp_v" + std::to_string(dspHid))
                                     : ("_dsp_h" + std::to_string(dspHid) + ".get()");
    if (g2)
        out << C.indentStr() << "_rf_" << C.fn.currentFrameId_
            << ".add((aura_rt::GcObject**)&_dsp_v" << dspHid << ");\n";
    else
        out << C.indentStr() << "aura_rt::GcRootHandle<std::remove_reference_t<decltype(_dsp_v"
            << dspHid << ")>> _dsp_h" << dspHid << "(_dsp_v" << dspHid
            << ", aura_rt::GcRootScope::ThreadLocal);\n";
    // 单包展开的实参传递（经 _as 包，与 G6 一致：只有一个 \...\）
    // arguments are injected through the _as pack (single ... expansion, same as G6)
    std::string argCallArgs;   // args injected via the _as pack (single ... expansion, same as G6)
    if (!argExprs.empty())
        argCallArgs = "static_cast<decltype(_as)>(_as)...";
    if (sups.size() == 1) {
        // 单支持变体：运行时类型检查 + 直调
        size_t I = sups[0];
        out << C.indentStr() << "if (" << dspHandle << "->index() != " << I
            << ") throw aura_rt::make_type_error(\"TypeError: variant active variant has no method '"
            << e.method << "'\");\n";
        out << C.indentStr();
        if (!retIsVoid) out << "return ";
        // #3：接口视图变体是值类型（Stringer），用 . 访问；其余变体用 ->
        out << dspHandle << "->get<" << I << ">()"
            << (isIfaceView(u.variants[I].get()) ? "." : "->")
            << meta::AuraNames::safeName(e.method) << "(" << argCallArgs << ")";
        if (retIsVoid)
            out << "; return;\n";
        else
            out << ";\n";
    } else {
        // 多变体：switch 分派，default 抛 TypeError
        out << C.indentStr() << "switch (" << dspHandle << "->index()) {\n";
        C.out.indentLevel_++;
        for (size_t k : sups) {
            out << C.indentStr() << "case " << k << ": ";
            if (!retIsVoid) out << "return ";
            out << dspHandle << "->get<" << k << ">()"
                << (isIfaceView(u.variants[k].get()) ? "." : "->")
                << meta::AuraNames::safeName(e.method) << "(" << argCallArgs << ")";
            if (retIsVoid)
                out << "; return;\n";
            else
                out << ";\n";
        }
        out << C.indentStr() << "default: throw aura_rt::make_type_error(\"TypeError: variant ("
            << u.toString() << ") active variant has no method '" << e.method << "'\");\n";
        C.out.indentLevel_--;
        out << C.indentStr() << "}\n";
    }
    C.out.indentLevel_--;
    out << C.indentStr() << "}(";
    for (size_t i = 0; i < argExprs.size(); ++i) {
        if (i > 0) out << ", ";
        out << argExprs[i];
    }
    out << ")";
    return out.str();
}

// ============================================================
// P4：联合索引分派（v[i]）
// 支持变体判定：仅数组变体（ListSemType）。生成方式同 genUnionDispatch。
// ============================================================
std::string CgExprEmitter::genUnionIndexDispatch(const IndexExpr& e,
                                                 const UnionSemType& u,
                                                 bool isCoroutine, FunctionGenContext& c) {
    std::string obj = genExpr(*e.object, isCoroutine, c);
    std::string idx = genExpr(*e.index, isCoroutine, c);

    std::vector<size_t> sups;
    for (size_t k = 0; k < u.variants.size(); ++k) {
        auto& v = u.variants[k];
        if (v && dynamic_cast<const ListSemType*>(v.get())) sups.push_back(k);
    }
    if (sups.empty()) {
        return "([]{ throw aura_rt::make_type_error(\"TypeError: variant has no index operator\"); })()";
    }

    std::string retType = "auto";
    if (e.inferredType && !dynamic_cast<const UnionSemType*>(e.inferredType))
        retType = C.typeSys->mapSemType(*e.inferredType);

    std::ostringstream out;
    out << "[&]() -> " << retType << " {\n";
    C.out.indentLevel_++;
    out << C.indentStr() << "auto&& _dsp_v = (" << obj << ");\n";
    if (sups.size() == 1) {
        size_t I = sups[0];
        out << C.indentStr() << "if (_dsp_v->index() != " << I
            << ") throw aura_rt::make_type_error(\"TypeError: variant active variant has no index operator\");\n";
        out << C.indentStr() << "return (*_dsp_v->get<" << I << ">())["
            << idx << "];\n";
    } else {
        out << C.indentStr() << "switch (_dsp_v->index()) {\n";
        C.out.indentLevel_++;
        for (size_t k : sups) {
            out << C.indentStr() << "case " << k << ": return (*_dsp_v->get<" << k << ">())["
                << idx << "];\n";
        }
        out << C.indentStr() << "default: throw aura_rt::make_type_error(\"TypeError: variant active variant has no index operator\");\n";
        C.out.indentLevel_--;
        out << C.indentStr() << "}\n";
    }
    C.out.indentLevel_--;
    out << C.indentStr() << "}()";
    return out.str();
}

std::string CgExprEmitter::genIndexExpr(const IndexExpr& e, bool isCoroutine, FunctionGenContext& c) {
    // P4：联合索引分派
    if (e.object && e.object->inferredType) {
        if (auto* u = dynamic_cast<const UnionSemType*>(e.object->inferredType))
            return genUnionIndexDispatch(e, *u, isCoroutine, c);
    }
    std::string obj   = genExpr(*e.object, false, c);
    std::string idx   = genExpr(*e.index, isCoroutine, c);
    return "(*" + obj + ")[" + idx + "]";
}

// ============================================================
// 赋值
// ============================================================

std::string CgExprEmitter::genAssignExpr(const AssignExpr& e, bool isCoroutine, FunctionGenContext& c) {
    std::string target = genExpr(*e.target, isCoroutine, c);
    // feature-06（阶段 C）：Callable 目标（CallableSemType 变量/字段/元素）重赋值 →
    // 值包装为 CallableErased（函数形态包装；Callable 值拷贝透传）。目标签名取
    // target->inferredType 的 origins（Sema 赋值传播点 3 已 join 本次签名）。
    const FuncSemType* erasedSig = nullptr;
    if (e.target && e.target->inferredType) {
        // s6-fix2：**value 自身带签名**（FuncSemType / Callable 值）时以 value 为准 ——
        // target 的 origins 是**赋值前**的类型（可能来自另一个签名：实测
        // `let c: Callable = make_mapper(); c = single;` 里 target 仍是 make_mapper 的
        // 泛型签名 `([T], fun(T)->U)->[U]`），用它生成包装会产出
        // `CallableObj<Array<auto>*, ...>` 坏 C++ + 错误 adapt（把 single 当 2 参调用）。
        // sig 仅用于 value 自身无签名可取的形态（functor record 构造）。
        const bool valueHasSig = e.value && e.value->inferredType
            && (dynamic_cast<const FuncSemType*>(e.value->inferredType)
                || dynamic_cast<const CallableSemType*>(e.value->inferredType));
        if (!valueHasSig) {
            if (auto* ctgt = dynamic_cast<const CallableSemType*>(e.target->inferredType))
                if (ctgt->origins.size() == 1) erasedSig = ctgt->origins[0].get();
        }
    }
    // P3b：目标为"含 None 变体的联合"且赋 none() 时，生成 NoneType 值而非 Optional 指针
    std::string value;
    if (CgStmtEmitter::isNoneCallExpr(*e.value)) {
        bool unionHasNone = false;
        if (auto* u = dynamic_cast<const UnionSemType*>(e.inferredType)) {
            for (auto& v : u->variants)
                if (v && dynamic_cast<const NoneSemType*>(v.get())) { unionHasNone = true; break; }
        }
        value = unionHasNone ? "aura_rt::None" : genExpr(*e.value, isCoroutine, c);
    } else {
        // P3b 隐式装箱：目标为含堆联合（Variant 指针）且赋非联合值 → make_variant<I>
        // G1 延伸：目标为 Optional（OptionalSemType / GenericSemType{name=="Optional"}）
        // 且赋裸值（record/值/列表，如 o = {..} / arr[0] = {..}）→ make_optional 装箱
        std::string boxed;
        if (e.target && e.target->inferredType) {
            if (dynamic_cast<const CallableSemType*>(e.target->inferredType)) {
                // feature-06（阶段 C）：Callable 目标 → 函数形态值包装为 CallableErased
                boxed = genErasedInitValue(*e.value, erasedSig, c);
            } else if (dynamic_cast<const AnySemType*>(e.target->inferredType)
                       && !isGcFieldAssignment(target)) {
                // feature-21 P8 补批（s6-fix2 T2）：`Any` **变量/形参**再赋值位装箱。
                // ⚠️ 字段位（target 含 `->`）由下方 475 行的字段赋值路径（写屏障 +
                // 结构体赋值）独占处理——若在此也装箱会**双重装箱**（value 已装箱后
                // 字段路径再 genAnyBoxing 一次）⇒ 必须排除。
                // 缺陷实测：`fun put(x: Any) { x = "s" }` 产物 `x = aura_rt::intern_string("s");`
                // ⇒ g++ `no match for 'operator=' (Any vs GcString*)`。本链此前只覆盖
                // Callable / Union / Optional / Generic{Optional}，Any 漏了（补批 2 只修了
                // Any **字段**赋值，见下方 isGcFieldAssignment 分支）。
                // 语义与 `genAnyParamBoxing` 同构（**复用它**，不写第二份装箱逻辑）：
                //   · target 的 C++ 形态由声明位决定（mapSemType）：inner 非空 = A1 声明点
                //     替换 ⇒ C++ 已是 inner 类型 ⇒ 直赋（不装箱）；
                //   · inner 空 ⇒ C++ 是 `aura_rt::reflect::Any` **值** ⇒ 按右值真实类型
                //     装箱；右值本身是动态 Any 值 ⇒ 透传（防双层装箱）；inferredType
                //     缺失 ⇒ 透传（防御）。
                // 惰性求值：只有「确实要装箱」时才调 genExpr（否则下方透传路径会再生成
                // 一次，推进 C.fn.erasedCounter_/C.fn.awaitHoistCounter_ 等计数器、污染既有产物）。
                if (C.typeSys->mapSemType(*e.target->inferredType) == "aura_rt::reflect::Any") {
                    const SemType* inner = e.value->inferredType;
                    while (auto* ai = dynamic_cast<const AnySemType*>(inner))
                        inner = ai->inner.get();
                    if (inner)   // 剥任意层 Any 后仍有具体类型 ⇒ genAnyBoxing 必非空
                        boxed = genAnyParamBoxing("aura_rt::reflect::Any", *e.value,
                                                  genExpr(*e.value, isCoroutine, c), c);
                    // A3 说明：变量位是 `Any` 结构体整体赋值（type_/kind/v.p 一起换），
                    // 运行期 kind 与静态类型不一致时由 rt 的 Any 赋值语义兜底；本批不改
                    // 成 any_store（那要求运行时槽位协议，超出本批范围）。
                }
            } else if (auto* u = dynamic_cast<const UnionSemType*>(e.target->inferredType))
                boxed = C.typeSys->genUnionBoxing(*u, *e.value, isCoroutine, c);
            else if (auto* os = dynamic_cast<const OptionalSemType*>(e.target->inferredType)) {
                std::string elem = os->elementType ? C.typeSys->mapSemType(*os->elementType) : "";
                if (!elem.empty())
                    boxed = C.typeSys->genOptionalTargetInit(*e.value, elem, isCoroutine, c);
            } else if (auto* gs = dynamic_cast<const GenericSemType*>(e.target->inferredType);
                       gs && gs->name == "Optional") {
                std::string elem = C.typeSys->optionalElemCppName(gs, c);
                if (!elem.empty())
                    boxed = C.typeSys->genOptionalTargetInit(*e.value, elem, isCoroutine, c);
            }
        }
        if (!boxed.empty())
            value = boxed;
        else
            value = genExpr(*e.value, isCoroutine, c);
    }

    // stripGet 辅助：去掉 GcRootHandle 变量的 ".get()" 后缀，返回裸变量名
    auto stripGet = [](const std::string& s) -> std::string {
        if (s.size() > 6 && s.substr(s.size() - 6) == ".get()")
            return s.substr(0, s.size() - 6);
        return s;
    };

    // s = s + x 优化：若变量是 string 且赋值为自身 + 单元素，改写为 append
    // 如 s = s + "x" → s.get()->append(make_string("x"))
    // append 在容量足够时原地修改，避免 concat 每次创建新对象的开销
    if (auto* targetId = dynamic_cast<const Identifier*>(e.target.get())) {
        if (auto* binExpr = dynamic_cast<const BinaryExpr*>(e.value.get())) {
            if (binExpr->op == "+") {
                if (auto* leftId = dynamic_cast<const Identifier*>(binExpr->left.get())) {
                    // bug-184：本段以 **C++ 名** 比较与查表（`C.syms.stringVarNames_` 在声明点由
                    //   `varName`＝cppName 登记）。直接取 `targetId->name`（Aura 原名）在
                    //   内层遮蔽改名后会生成 `s.get() = ...`，而真实声明是 `s_2`
                    //   ⇒ g++ `'s' is not captured`（used/4 实测）。
                    std::string targetBase = stripGet(C.nameScopes->resolveCgName(targetId->name));
                    if (std::string leftBase = stripGet(C.nameScopes->resolveCgName(leftId->name));
                        targetBase == leftBase && C.syms.stringVarNames_.contains(targetBase)) {
                        std::string rightExpr = genExpr(*binExpr->right, isCoroutine, c);
                        // 用 GcRootHandle 保护 rightExpr 求值期间 targetBase.get() 的裸指针
                        std::vector<std::pair<std::string, const SemType*>> gcArgs;
                        gcArgs.emplace_back(rightExpr, binExpr->right->inferredType);
                        // 修复 append 返回值丢弃 bug：
                        // append 容量不足时返回新分配的 GcString*，必须赋回 targetBase.get()
                        // 否则 s 永远不增长且每次迭代都从同一小基址 realloc
                        // GcRootHandle::get() 非 const 版本返回 T&（GcString*&），可作赋值左侧
                        return targetBase + ".get() = " + genGcRootedArgs(gcArgs,
                            targetBase + ".get()->append({0})", isCoroutine, c);
                    }
                }
            }
        }
    }

    // 如果目标变量是字符串类型且值使用了 concat，更新追踪
    // Bug 修复：stripGet 后再查/插，保持 C.syms.stringVarNames_ 的 key 一致（裸变量名）
    std::string targetBase = stripGet(target);
    if (C.syms.stringVarNames_.contains(targetBase)) {
        if (value.find("aura_rt::concat") == std::string::npos &&
            value.find("aura_rt::make_string") == std::string::npos &&
            value.find("aura_rt::intern_string") == std::string::npos) {
            // 不再从 make_string/concat/intern_string 赋值 — 移除字符串追踪
            // (但保守起见保留 — 可能是 string + int 产生的 concat 还没替换)
        }
    }
    // 如果值包含 concat/make_string/intern_string，标记目标为字符串变量
    // Bug 修复（同 StmtGen genLetStmt）：排除 IIFE 顶层——如 `x = float("1")!`
    // 生成的 [&]() -> auto { ...intern_string... }() 内部含 intern_string 但结果是 float；
    // 结果类型由下方 Sema inferredType 判定覆盖
    if (!value.empty() && !(value.size() > 4 && value.compare(0, 4, "[&](") == 0) &&
        (value.find("aura_rt::concat") != std::string::npos ||
         value.find("aura_rt::make_string") != std::string::npos ||
         value.find("aura_rt::intern_string") != std::string::npos ||
         value.find("aura_rt::string_of") != std::string::npos)) {
        C.syms.stringVarNames_.insert(targetBase);
    }
    if (e.value->inferredType) {
        if (auto* p = dynamic_cast<const PrimSemType*>(e.value->inferredType)) {
            if (p->kind == PrimSemType::String)
                C.syms.stringVarNames_.insert(targetBase);
        }
    }

    // ============================================================
    // feature-21 P8 阶段 2 补批 2（T2，缺口 B）：`Any` 字段赋值路径
    // ------------------------------------------------------------
    // 缺口实测：`fun setA(self: ABox, x: Any) { self.a = x; }` 旧产物
    //   `static_cast<aura_rt::GcObject*>(x)`（x 是 `aura_rt::reflect::Any` 值）⇒ 坏 C++；
    //   `ab.a = 42` 则完全没有装箱（int 直赋 Any 字段）⇒ 同样坏 C++。
    // 判据：目标字段声明类型 == AnySemType（inferMemberAccess 返回字段声明类型，
    //   ExprInferMisc.cpp:37-41）+ 是 GC 对象字段（target 含 `->`，isGcFieldAssignment）。
    // 生成三件事：
    //   1) 右值装箱：与 T1/补批 1 同一条 P0-8 通道（genAnyBoxing）——
    //      Any 值（inner 空）透传防双层；Any{inner 非空}（A1 局部）按 inner 装；
    //      其余类型按值自身类型装；推断缺失透传（防御）。
    //   2) 写屏障**先于**结构体赋值（runtime 的规范顺序，见 array.tcc:83-86：
    //      `barrier(...); field = v;`——SATB 必须读到**被覆盖的旧值**）：
    //      · 父对象 = decomposeFieldAccess 拆出的 record 指针（`self` / `ab.get()`）；
    //      · 字段地址 = `&lhs->a.v.p`（Any 的 GC 指针子槽；record desc 也按
    //        `offsetof(Rec,a)+offsetof(Any,v.p)` 登记，DeclGen.cpp:109-112 /
    //        TypeMap.cpp:723-738——同源偏移，屏障与扫描对齐）；
    //      · 旧值 kind 非 Ptr 时 v.p 是 int/double 的位模式，**不能**当指针读——
    //        fieldAddr 传 nullptr（GcHeap::writeBarrier 的 SATB 分支按
    //        `markingInProgress_ && fieldAddr` 跳过，safepoint.cpp:55），
    //        记忆集分支照常按新指针记录（parent 老/新值年轻）；
    //      · 新值 kind 非 Ptr 时 newVal 传 nullptr（记忆集/ SATB 都不需要指针）。
    //   3) `lhs->a = _anyv;` 结构体赋值（type_/kind/v.p 三字段一起换，Any 值语义）。
    // 根：字段在 record 内存中（desc 追踪 v.p），**不加** GcRootHandle（红线 3）。
    // ============================================================
    if (isGcFieldAssignment(target) && e.target && e.target->inferredType
        && dynamic_cast<const AnySemType*>(e.target->inferredType)) {
        const SemType* valueTy = e.value->inferredType;
        std::string anyVal;
        if (!valueTy) {
            anyVal = value;                       // 推断缺失 ⇒ 透传（防御，不臆测）
        } else {
            const SemType* inner = valueTy;
            bool passThrough = false;
            if (dynamic_cast<const AnySemType*>(valueTy)) {
                inner = static_cast<const AnySemType*>(valueTy)->inner.get();
                while (auto* ai = dynamic_cast<const AnySemType*>(inner))
                    inner = ai->inner.get();
                passThrough = (inner == nullptr);  // 动态 Any 值 ⇒ 透传（防双层装箱）
            }
            anyVal = passThrough ? value : genAnyBoxing(*inner, value, c);
        }
        const int aid = C.fn.anyAssignCounter_++;
        const std::string nv = "_anyv_" + std::to_string(aid);
        const std::string nf = "_anyf_" + std::to_string(aid);
        const std::string np = "_anyp_" + std::to_string(aid);
        auto [parentObj, fieldAddr] = decomposeFieldAccess(target);
        (void)fieldAddr;   // 屏障用的字段地址是 `&lhs->a.v.p`（子槽），不是字段首地址
        std::ostringstream oss;
        oss << "auto " << nv << " = (" << anyVal << ");\n" << C.indentStr();
        oss << "auto& " << nf << " = " << target << ";\n" << C.indentStr();
        oss << "aura_rt::GcObject* " << np << " = (" << nv
            << ".kind == aura_rt::reflect::Any::Kind::Ptr) ? " << nv << ".v.p : nullptr;\n"
            << C.indentStr();
        oss << "aura_rt::gc_write_barrier(" << parentObj << ", ("
            << nf << ".kind == aura_rt::reflect::Any::Kind::Ptr) ? static_cast<void*>(&"
            << nf << ".v.p) : nullptr, " << np << ");\n" << C.indentStr();
        oss << nf << " = " << nv;
        return oss.str();
    }

    // 写屏障：GC 对象字段赋值（如 obj.field = newVal）时，
    // 记录 old→young 跨代引用到记忆集
    if (isGcFieldAssignment(target) && isHeapSemType(e.value->inferredType, &c.tParams)) {
        auto [parentObj, fieldAddr] = decomposeFieldAccess(target);
        // 泛型上下文：值类型是未实例化的模板参数（GenericSemType）时，
        // 编译期无法判断实例化后是标量还是 GC 指针，改用模板辅助函数
        // （实例化为标量时跳过写屏障，static_cast<GcObject*>(int) 非法）
        if (auto* gs = dynamic_cast<const GenericSemType*>(e.value->inferredType)) {
            if (gs->resolvedName.empty()) {
                return target + " = " + value + ";\n" + C.indentStr()
                     + "aura_rt::gc_write_barrier_generic(" + parentObj
                     + ", " + fieldAddr + ", " + value + ")";
            }
        }
        // G3：接口视图值（InterfaceSemType，isIfaceView）是值类型 {方法Fn, self}
        // 非指针 → static_cast<GcObject*>(value) 编译失败（方法体/构造体
        // `self.s = s`，s: Stringer/Greetable 视图）。视图的 GC 引用在 self 成员
        // （desc 已按 offsetof(Box,s)+offsetof(Stringer,self) 注册 self 子偏移）→
        // 写屏障取 fieldAddr.self / value.self。值本身是指针（如
        // Optional<Stringer>*）时 isIfaceView=false 走下方 static_cast 不变。
        // 仅当目标字段未被装箱成指针（union/Optional 目标已把视图 make_variant/
        // make_optional 成 Variant/Optional 指针，value 非视图，.self 对指针非法）
        // 时取 .self；目标类型缺失时视图值必非指针，.self 安全。
        if (isIfaceView(e.value->inferredType)) {
            bool boxedToPointer = false;
            if (e.target && e.target->inferredType) {
                // A9（bugprone-branch-clone）：union / Optional / 泛型 Optional 三个判据
                // 落到同一个动作（「目标已装箱成指针 ⇒ 不取 .self」）⇒ 一次性求值成一条
                // 布尔式（原为三个同体分支）。`gs` 先绑定仅为少一次 dynamic_cast。
                const SemType* tt = e.target->inferredType;
                auto* gs = dynamic_cast<const GenericSemType*>(tt);
                boxedToPointer = dynamic_cast<const UnionSemType*>(tt)
                              || dynamic_cast<const OptionalSemType*>(tt)
                              || (gs && gs->name == "Optional");
            }
            if (!boxedToPointer) {
                return target + " = " + value + ";\n" + C.indentStr()
                     + "aura_rt::gc_write_barrier(" + parentObj
                     + ", &(" + target + ".self)"
                     + ", (" + value + ").self)";
            }
        }
        return target + " = " + value + ";\n" + C.indentStr()
             + "aura_rt::gc_write_barrier(" + parentObj
             + ", " + fieldAddr
             + ", static_cast<aura_rt::GcObject*>(" + value + "))";
    }

    return target + " = " + value;
}

// ============================================================
// 写屏障辅助方法
// ============================================================

bool CgExprEmitter::isGcFieldAssignment(const std::string& target) const {
    // GC 对象字段访问使用 ->（如 obj.get()->field 或 this->field）
    // 局部变量和值类型访问使用 . 或不含 ->，不需要写屏障
    return target.find("->") != std::string::npos;
}

std::pair<std::string, std::string>
CgExprEmitter::decomposeFieldAccess(const std::string& target) const {
    auto arrowPos = target.rfind("->");
    if (arrowPos == std::string::npos) {
        return {target, "&(" + target + ")"};
    }
    std::string parentObj = target.substr(0, arrowPos);
    std::string fieldAddr = "&(" + target + ")";
    return {parentObj, fieldAddr};
}

// ============================================================
// 错误传播 !  / 管道 |>
// ============================================================

std::string CgExprEmitter::genErrorPropagation(const ErrorPropagationExpr& e,
                                                bool isCoroutine, FunctionGenContext& c) {
    // plan §4.6: ! 操作符不生成额外代码
    // 异常自然传播，C++ 异常机制自动处理
    if (!e.expr) return "/* error propagation: missing operand */";
    // 批 F（F5 / bug-202）：`!` 的直接操作数是协程调用时，调用形态不应因 sync 块而改变
    //   —— `let r = coro(io)!` 期望在调用点立即等待（co_await）并把错误就地抛出。
    //   旧行为：sync 块内走「延迟成隐式 future」⇒ 生成 `<IIFE 返回 task<T>>` 赋给 T
    //   （`int32_t r = [&]()->auto{...return coroRisky(io);}()`）⇒ g++ 坏 C++。
    //   仅对直接 CallExpr/MethodCallExpr 置位（不波及实参里的其它调用）。
    const bool directCall = dynamic_cast<const CallExpr*>(e.expr.get()) != nullptr
                         || dynamic_cast<const MethodCallExpr*>(e.expr.get()) != nullptr;
    const bool savedForce = C.fn.forceCoroAwaitOnErrorProp_;
    if (directCall) C.fn.forceCoroAwaitOnErrorProp_ = true;
    std::string result = genExpr(*e.expr, isCoroutine, c);
    C.fn.forceCoroAwaitOnErrorProp_ = savedForce;
    return result;
}

std::string CgExprEmitter::genPipeExpr(const PipeExpr& e, bool isCoroutine) {
    // x |> f(y) → f(x, y) 或 f(x)
    // 简化：暂不支持，直接展开
    (void)e; (void)isCoroutine;
    return "/* pipe_expr */";
}

std::string CgExprEmitter::genConditionalExpr(const ConditionalExpr& e, bool isCoroutine,
                                              FunctionGenContext& c) {
    // 直接映射 C++ 三元：只求值选中的分支，整体为单表达式右值。
    // GC 安全：分配发生在选中分支内，外层由既有 let/实参/赋值上下文成根保护。
    //
    // bug-219 追加（2026-12-20）：三元整体目标为 **Callable**（`let c: Callable = flag ? a : b`；
    //   Sema propagateCanonicalName 把 ConditionalExpr.inferredType 设为 CallableSemType 并把
    //   期望下钻到两分支）⇒ 两支都按 Callable 目标包装为 CallableErased*
    //   （genErasedInitValue：函数形态引用包装 / Callable 值透传），结果
    //   `cond ? <erased> : <erased>`；旧实现两支各 genExpr ⇒ CallableObj* 三元赋 CallableErased*。
    if (const auto* cs = dynamic_cast<const CallableSemType*>(e.inferredType)) {
        const FuncSemType* sig = cs->origins.size() == 1 ? cs->origins[0].get() : nullptr;
        return "(" + genExpr(*e.cond, isCoroutine, c) + " ? "
                   + genErasedInitValue(*e.thenBranch, sig, c) + " : "
                   + genErasedInitValue(*e.elseBranch, sig, c) + ")";
    }
    // bug-219 追加：三元整体是**具体函数类型**（无标注 `let c = flag ? p.to_string :
    //   p.to_string` 经 inferConditional 推断为 FuncSemType）⇒ 两支生成 CallableObj 值
    //   （函数形态引用经 genFnRefCallableObjValue 包装；闭包字面量 / 函数值变量 / 返回函数值
    //   的调用保持 genExpr），三元结果类型 CallableObj<sig>*，与 let 位对无标注函数值三元
    //   的静态类型根化/登记（StmtLet 的 initIsConditionalFnValue）配对，后续 c() 走 invoke。
    if (dynamic_cast<const FuncSemType*>(e.inferredType)) {
        auto branchObj = [&](const ASTNode& br) -> std::string {
            if (std::string wrapped = genFnRefCallableObjValue(br, c); !wrapped.empty())
                return wrapped;
            return genExpr(br, isCoroutine, c);
        };
        return "(" + genExpr(*e.cond, isCoroutine, c) + " ? "
                   + branchObj(*e.thenBranch) + " : " + branchObj(*e.elseBranch) + ")";
    }
    //
    // P1-1 回归：三元内单分支 none() 的 inferredType 为 Optional<error>（无期望，
    // 元素推不出），其元素由另一分支统一（如 `true ? some(7) : none()` → Optional<int>，
    // Sema 经 isAssignable 兼容放行、不报错）。生成时用另一分支的 Optional 元素
    // 填充 ctx().ret.elem（feature-15 S3a-1：原成员），供 none() 分支回退取用，避免防御性报错误触发。
    std::string savedReturnElem = c.ret.elem;
    const ASTNode* other = nullptr;
    if (CgStmtEmitter::isNoneCallExpr(*e.thenBranch)) other = e.elseBranch.get();
    else if (CgStmtEmitter::isNoneCallExpr(*e.elseBranch)) other = e.thenBranch.get();
    if (other && other->inferredType) {
        std::string elem = C.typeSys->optionalElemCppName(other->inferredType, c);
        if (!elem.empty()) c.ret.elem = elem;
    }
    std::string result = "(" + genExpr(*e.cond, isCoroutine, c) + " ? "
               + genExpr(*e.thenBranch, isCoroutine, c) + " : "
               + genExpr(*e.elseBranch, isCoroutine, c) + ")";
    c.ret.elem = savedReturnElem;
    return result;
}

} // namespace Aura
