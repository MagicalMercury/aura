#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgStmtEmitter.h"
#include "CgExprEmitter.h"
#include "../Sema/BuiltinRegistry.h"
#include <set>
#include <sstream>

namespace Aura {

// ============================================================
// 泛型模板参数收集
// ============================================================

void CgTypeSystem::collectTParams(const TypeExpr& type, std::set<std::string>& out) const {
    if (auto* g = dynamic_cast<const GenericTypeRef*>(&type)) {
        out.insert(g->name);
        return;
    }
    if (auto* n = dynamic_cast<const NamedType*>(&type)) {
        // 🔴 批 6（B2）：该标注已被 Sema 回填 `EnumSemType` ⇒ **已知 enum 值类型**，与
        //   本地 enum 同路径（本地 enum 由下方 L57 的 `C.types.registeredTypes_.contains(n->name)`
        //   排除；导入 enum 不在 `C.types.registeredTypes_` 里，故必须在此显式排除）。
        //   漏掉 ⇒ 标注被当**泛型形参**，产出虚假模板头
        //   （实测 `template<typename Color> … use(a::Color* c_raw);`）。
        //   v1 enum 无泛型实参 ⇒ 直接返回（不递归 typeArgs）。
        // 批 B（B1，2026-12-14）：除 enum 外，**Record / Interface** 也认 `inferredType`
        //   —— 导入的 record/interface 不在本模块的 `C.types.registeredTypes_`/`C.types.interfaceNames_`
        //   里（两者只收本模块），漏掉会把签名里的它们当泛型形参（实测伪
        //   `template<class Ifacy, class Rec>`）。`TypeResolver.cpp` 已把回填推广到这两类。
        //   真泛型 `GenericTypeRef` 走上面的早返回分支，不经过这里（无 inferredType）。
        if (dynamic_cast<const EnumSemType*>(n->inferredType)
            || dynamic_cast<const RecordSemType*>(n->inferredType)
            || dynamic_cast<const InterfaceSemType*>(n->inferredType)) return;
        // 先递归收集 typeArgs 中的泛型变量（这些变量会原样出现在 C++ 形参类型中，
        // 需作为函数/方法模板参数；如 Transform<T> 的 T、Pair<A,B> 的 A/B）。先收集
        // 到独立集合 argGen 供下方「typeArgs 是否含泛型」判定复用（含嵌套，如
        // Transform<[T]> 的 argGen={T}）。
        std::set<std::string> argGen;
        for (auto& a : n->typeArgs)
            if (a) collectTParams(*a, argGen);
        for (auto& g : argGen) out.insert(g);
        // 若该名称是模板类型别名，添加其模板参数——但仅当 typeArgs 含泛型变量且该
        // 类型非已实例化 record（恒堆）时：
        // - Transform<int>（typeArgs 全具体）→ C++ 形参 std::function<int(int)> 不含
        //   T，收集 T 使函数/方法模板化但 T 不在形参 → 调用点无法推导（g++ no
        //   matching / couldn't deduce template parameter）；
        // - Transform<T>（typeArgs 含泛型 T）→ C++ 形参 std::function<T(T)> 含 T，
        //   需收集（根因 A 修复后 t3/t4 由根因 B 的 std::function 包装推导）；
        // - Pair<T,int>（已实例化 record）→ 其声明形参 A/B 不直接出现在 C++ 形参
        //   （Pair<T,int>*），收集 A/B 造成方法模板参数冗余 Runner<A,B,T>（t13）。
        if (const auto aliasIt = C.types.typeAliasTemplateParams_.find(n->name); aliasIt != C.types.typeAliasTemplateParams_.end()) {
            const auto rit = C.types.registeredTypes_.find(n->name);
            if (const bool isRecord = rit != C.types.registeredTypes_.end() && rit->second; !isRecord && !argGen.empty()) {
                for (auto& tp : aliasIt->second) out.insert(tp);
            }
            return;
        }
        // 排除内置类型（int/float/bool/string/None 不是泛型参数，无需 template<...>）
        if (n->name == "int" || n->name == "float" || n->name == "bool"
            || n->name == "string" || n->name == "None")
            return;

        // 无 typeArgs + 非已知类型名 → 是泛型参数（如 Pair<A,B> 中的 A/B）
        // feature-24 批 5（A6）：已知性统一走 `C.env->isKnownTypeName`（self types +
        //   visible imported types + 内置类型 + 内置接口），替代 C.types.registeredTypes_/
        //   C.types.interfaceNames_/BuiltinRegistry 的手写组合；导入 record/interface 不再成为伪模板。
        if (n->typeArgs.empty() && !C.env->isKnownTypeName(n->name))
            out.insert(n->name);
        return;
    }
    if (auto* l = dynamic_cast<const ListType*>(&type)) {
        if (l->elementType) collectTParams(*l->elementType, out);
        return;
    }
    if (auto* r = dynamic_cast<const RecordType*>(&type)) {
        for (const auto& [name, t] : r->fields)
            if (t) collectTParams(*t, out);
        return;
    }
    if (auto* u = dynamic_cast<const UnionType*>(&type)) {
        for (auto& v : u->types)
            if (v) collectTParams(*v, out);
        return;
    }
    if (auto* fn = dynamic_cast<const FunctionType*>(&type)) {
        for (auto& p : fn->paramTypes)
            if (p) collectTParams(*p, out);
        if (fn->returnType) collectTParams(*fn->returnType, out);
        return;
    }
}


// feature-12 bug-82: 仅收集「形参类型本身是 FunctionType 时其内部 <> 引入的函数级泛型名」。
// 与 collectTParams 的区别：
//   make_adder(inc: <T>)                 -> 形参类型是【裸 GenericTypeRef】-> 不收集（闭包自身泛型）
//   make_tree_mapper(f: fun(<T>) -> <U>) -> 形参类型是【FunctionType】，其内部泛型 -> 收集
// 实现：仅当形参类型动态类型是 FunctionType 时，对其 paramTypes/returnType 跑 collectTParams。
// 注意：collectTParams 对 FunctionType 本身就会递归（L78-83），故此判定落在形参类型的
//       【动态类型】上，而不是 collectTParams 的递归里。
void CgTypeSystem::collectFnTypeNestedGenerics(
        const TypeExpr& type, std::set<std::string>& out) const {
    if (auto* fn = dynamic_cast<const FunctionType*>(&type)) {
        for (auto& p : fn->paramTypes)
            if (p) collectTParams(*p, out);
        if (fn->returnType) collectTParams(*fn->returnType, out);
    }
}

std::vector<std::string> CgTypeSystem::collectFunTParams(const FunDecl& decl) const {
    std::set<std::string> names;

    // plan12 统一方案：若返回泛型闭包，外层函数不模板化，泛型由闭包自身声明
    if (decl.returnType) {
        std::set<std::string> retGen;
        bool retIsGenericFunc = false;
        if (auto* ft = dynamic_cast<const FunctionType*>(decl.returnType.get())) {
            collectTParams(*ft, retGen);
            retIsGenericFunc = !retGen.empty();
        } else if (auto* nt = dynamic_cast<const NamedType*>(decl.returnType.get())) {
            // 仅函数式类型别名（如 Pipeline<T> = fun(T)->T，非堆类型）跳过模板化
            // 堆类型（如 Tree<T>）保持模板参数
            const auto it = C.types.registeredTypes_.find(nt->name);
            if (C.types.typeAliasTemplateParams_.contains(nt->name)
                && it != C.types.registeredTypes_.end() && !it->second)  // registered as non-heap
                return {};
        }
        // bug-82：返回泛型函数类型时，若这些泛型名由形参的【函数类型】内部 <> 引入
        // （函数级泛型）-> 必须模板化，不可早退。反之（闭包自身泛型，如 makeU /
        // make_adder 的形参顶层 <T>）-> 保持原早退行为。
        if (retIsGenericFunc) {
            std::set<std::string> fnNestedGen;
            for (auto& p : decl.params)
                if (p.type) collectFnTypeNestedGenerics(*p.type, fnNestedGen);
            bool needTemplatize = false;
            for (auto& g : retGen)
                if (fnNestedGen.contains(g)) { needTemplatize = true; break; }
            if (!needTemplatize) return {};   // 闭包自身泛型 -> 原行为
        }
    }

    for (auto& p : decl.params)
        if (p.type) collectTParams(*p.type, names);
    if (decl.returnType) collectTParams(*decl.returnType, names);
    return {names.begin(), names.end()};
}

bool CgTypeSystem::isFuncAliasRet(const TypeExpr* retType) const {
    if (!retType) return false;
    auto* nt = dynamic_cast<const NamedType*>(retType);
    if (!nt) return false;
    // feature-24 批 5（B7）：函数式别名种类读 `TypeFact::aliasIsFunc`（本地/导入统一；
    //   别名限定名按 `ns.Name` 拼回再经 ModuleView 解析）。不再靠本地表
    //   `C.types.registeredTypes_` + `C.types.typeAliasTemplateParams_` 的「非堆模板别名」组合。
    std::string fullName = nt->name;
    if (!nt->namespacePrefix.empty()) {
        std::string prefix;
        for (const auto& ns : nt->namespacePrefix) prefix += ns + ".";
        fullName = prefix + nt->name;
    }
    const meta::TypeFact* tf = C.env->typeFact(fullName);
    return tf && tf->aliasIsFunc;
}

bool CgTypeSystem::isFunctionTypedParam(const Param& p) const {
    const TypeExpr* pty = p.type.get();
    if (!pty) return false;
    if (dynamic_cast<const FunctionType*>(pty)) return true;
    if (pty->inferredType
        && dynamic_cast<const FuncSemType*>(pty->inferredType))
        return true;
    // NamedType 非堆注册类型别名（Transform<T>/Transform = 函数式别名；含非模板别名
    // type Transform = fun(int)->int）：Sema 对形参类型标注的 inferredType 可能为空
    //（未走表达式推断），按别名注册表兜底。非堆注册类型仅函数/联合值别名——联合
    // 形参不会作为 callee 直呼（Sema 拦截），注册无副作用（对照 C.syms.fnCallbackParams_
    // 的 NamedType 注册先例放开 C.types.typeAliasTemplateParams_ 限定，覆盖非模板别名）
    if (auto* nt = dynamic_cast<const NamedType*>(pty)) {
        const auto rit = C.types.registeredTypes_.find(nt->name);
        if (rit != C.types.registeredTypes_.end() && !rit->second) return true;
    }
    return false;
}

std::vector<std::string> CgTypeSystem::collectMethodTParams(const MethodDecl& decl) const {
    std::set<std::string> names;
    // 优先从 receiverTypeArgs（如 Stack<T> 中的 T）
    for (auto& ta : decl.receiverTypeArgs)
        names.insert(ta);
    // 从参数类型中收集
    for (auto& p : decl.params)
        if (p.type) collectTParams(*p.type, names);
    // 返回类型收集：函数式别名（Mapper<A,U>）不收集（闭包自身泛型 U 由闭包声明/调用点
    // 推断，对照 collectFunTParams 的 FunctionType 分支，M1）；直接写泛型函数类型
    // （fun(U,T)->U）仅在返回 FunctionType 含"未在 receiver/参数中出现的闭包自身新泛型"
    // 时不收集返回类型泛型——否则外层方法被迫模板化 + struct 内声明 'U' was not declared
    // （M5）；若返回泛型均在 receiver/参数中（如 Box<T>::identity() -> fun(T)->T 的 T），
    // 保持收集（方法模板化 + 显式 std::function<T(T)>，ClosureRefsOuterMethodTParamNoShadow）。
    if (decl.returnType && !isFuncAliasRet(decl.returnType.get())) {
        bool skipRetGen = false;
        if (auto* ft = dynamic_cast<const FunctionType*>(decl.returnType.get())) {
            std::set<std::string> retGen;
            collectTParams(*ft, retGen);
            for (auto& g : retGen)
                if (!names.contains(g)) { skipRetGen = true; break; }
        }
        if (!skipRetGen)
            collectTParams(*decl.returnType, names);
    }
    return {names.begin(), names.end()};
}

} // namespace Aura
