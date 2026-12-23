#include "SemAnalyzer.h"
#include "BuiltinRegistry.h"
#include <algorithm>

namespace Aura {

namespace {
// 将 Aura 类型名映射为 C++ 类型名（未注册的类型保持原名）
std::string cppNameOf(const std::string& auraName) {
    if (auto* ti = BuiltinRegistry::get().findType(auraName))
        return ti->cppType;
    return auraName;
}

// 提取 "Prefix<Inner...>" 的 Inner（嵌套尖括号用末个 '>' 定位；尾部 '*' 不影响）。
// 如 "aura_rt::Array<aura_rt::Array<int32_t>*>*" → "aura_rt::Array<int32_t>*"
std::string templateInner(const std::string& s) {
    auto lt = s.find('<');
    auto rt = s.rfind('>');
    if (lt == std::string::npos || rt == std::string::npos || rt < lt)
        return "";
    return s.substr(lt + 1, rt - lt - 1);
}

// 按顶层逗号分割（尖括号/圆括号深度 0）并去空白；解析 std::function<R(A1, A2, ...)>
// 的参数列表时使用（参数可含嵌套模板如 aura_rt::Array<int32_t>*）
std::vector<std::string> splitTopLevelArgs(const std::string& s) {
    std::vector<std::string> parts;
    std::string cur;
    int depth = 0;
    for (char c : s) {
        if (c == '<' || c == '(') ++depth;
        else if (c == '>' || c == ')') --depth;
        else if (c == ',' && depth == 0) {
            parts.push_back(cur);
            cur.clear();
            continue;
        }
        cur += c;
    }
    parts.push_back(cur);
    for (auto& p : parts) {
        auto b = p.find_first_not_of(" \t");
        auto e = p.find_last_not_of(" \t");
        p = (b == std::string::npos) ? "" : p.substr(b, e - b + 1);
    }
    return parts;
}

// 在类型树中把名为 name 的未解析 GenericSemType（泛型形参）替换为 concrete。
// 供 instantiateUserRecordFromCppName 展开用户泛型 record 定义时替换形参（仿
// substitute 的结构递归，但不触发 Union 变体 GC 检查 / 不改写 canonicalName——
// canonicalName 由调用方统一设为实例化后的完整名）。仅结构替换，无副作用。
std::unique_ptr<SemType> replaceGenericRef(const SemType& type,
                                           const std::string& name,
                                           const SemType& concrete) {
    if (auto* g = dynamic_cast<const GenericSemType*>(&type)) {
        if (g->name == name) return concrete.clone();
        return type.clone();
    }
    if (auto* f = dynamic_cast<const FuncSemType*>(&type)) {
        auto n = std::make_unique<FuncSemType>();
        for (auto& p : f->paramTypes)
            n->paramTypes.push_back(p ? replaceGenericRef(*p, name, concrete) : nullptr);
        n->returnType = f->returnType ? replaceGenericRef(*f->returnType, name, concrete) : nullptr;
        n->throws = f->throws;
        return n;
    }
    if (auto* r = dynamic_cast<const RecordSemType*>(&type)) {
        auto n = std::make_unique<RecordSemType>();
        n->isTuple = r->isTuple;
        n->canonicalName = r->canonicalName;
        for (auto& fld : r->fields)
            n->fields.push_back({fld.name,
                fld.type ? replaceGenericRef(*fld.type, name, concrete) : nullptr});
        return n;
    }
    if (auto* u = dynamic_cast<const UnionSemType*>(&type)) {
        auto n = std::make_unique<UnionSemType>();
        for (auto& v : u->variants)
            n->variants.push_back(v ? replaceGenericRef(*v, name, concrete) : nullptr);
        return n;
    }
    if (auto* l = dynamic_cast<const ListSemType*>(&type)) {
        auto n = std::make_unique<ListSemType>();
        n->elementType = l->elementType ? replaceGenericRef(*l->elementType, name, concrete) : nullptr;
        return n;
    }
    if (auto* o = dynamic_cast<const OptionalSemType*>(&type)) {
        return OptionalSemType::make(o->elementType
            ? replaceGenericRef(*o->elementType, name, concrete) : nullptr);
    }
    return type.clone();
}
} // namespace

std::unique_ptr<SemType> SemAnalyzer::semTypeFromAuraName(const std::string& name) const {
    // feature-06（阶段 C）：裸 Callable 标注 → CallableSemType（erased 契约——标注即
    // 擦除，origins 由赋值/传播点维护）。先于 BuiltinRegistry 通用 GenericSemType
    // 占位路径（registry 条目仍用于 CodeGen mapNamedType 输出 C++ 名 CallableErased*）。
    if (name == "Callable") return std::make_unique<CallableSemType>();
    // feature-21 P8（A1/A2）：`Any` 标注 → AnySemType（inner 由标注点按初始化器/实参回填；
    // 此处只造动态形态）。BuiltinRegistry 的 "Any" 条目仍用于 CodeGen 的 C++ 名映射
    // （aura_rt::reflect::Any），两者分工同 "Callable"（:290-295）。
    if (name == "Any") return std::make_unique<AnySemType>();
    // 先查 BuiltinRegistry：基础类型 → Prim；其他内置类型 → GenericSemType 占位
    if (auto* ti = BuiltinRegistry::get().findType(name)) {
        switch (ti->primKind) {
            case BuiltinPrim::Int:    return intType();
            case BuiltinPrim::Float:  return floatType();
            case BuiltinPrim::Bool:   return boolType();
            case BuiltinPrim::String: return stringType();
            case BuiltinPrim::None_:  return ErrorSemType::make(); // None 不能独立使用
            case BuiltinPrim::Other: {
                auto t = std::make_unique<GenericSemType>();
                t->name = name;
                // bug-136 根治：**唯一**置位处（本分支只在 findType(name) 命中时进入 ⇒
                // 无条件 true 是安全的）。其余 15 个创建点保持默认 false。
                t->isBuiltinConcrete = true;
                return t;
            }
        }
    }
    return ErrorSemType::make();
}

std::unique_ptr<SemType> SemAnalyzer::semTypeFromCppName(const std::string& cppName) const {
    // 反向映射：C++ 类型名 → Aura 类型名 → SemType（如 "int32_t" → intType）
    if (auto* ti = BuiltinRegistry::get().findByCppType(cppName)) {
        auto t = semTypeFromAuraName(ti->name);
        if (!dynamic_cast<const ErrorSemType*>(t.get()))
            return t;
    }

    // 语义化还原（unwrap 消费方向元素推断，2026-08-26）：
    // 原实现仅基础类型可还原，其余一律 GenericSemType{name=原始 C++ 名}（有损），
    // 使显式 Optional<接口/list/显式 Iterator/std::function/record> 的 unwrap 元素
    // 类型错误（CodeGen 多补 '*' / Sema isAssignable、typeKey 不命中）。逐形态还原：
    // 1) aura_rt::Array<X>* → ListSemType{ X }（元素递归还原，如 Optional<[int]> 的 unwrap）
    if (cppName.rfind("aura_rt::Array<", 0) == 0
        && !cppName.empty() && cppName.back() == '*') {
        auto lt = std::make_unique<ListSemType>();
        lt->elementType = semTypeFromCppName(templateInner(cppName));
        return lt;
    }
    // 2) aura_rt::Iterator<X> → GenericSemType{name=="Iterator"}（触发既有 Iterator 特判）
    if (cppName.rfind("aura_rt::Iterator<", 0) == 0
        && !cppName.empty() && cppName.back() == '>') {
        auto g = std::make_unique<GenericSemType>();
        g->name = "Iterator";
        g->resolvedName = cppName;
        return g;
    }
    // 3) aura_rt::Optional<X> / aura_rt::Optional<X>* → GenericSemType{name=="Optional"}
    //    （修嵌套 unwrap：元素仍是 Optional 时再 .unwrap() 可命中 Optional 方法表）
    if (cppName.rfind("aura_rt::Optional<", 0) == 0) {
        auto g = std::make_unique<GenericSemType>();
        g->name = "Optional";
        g->resolvedName = cppName;
        return g;
    }
    // 4) std::function<R(A1, A2, ...)> → FuncSemType（函数值是值类型，非指针）
    if (cppName.rfind("std::function<", 0) == 0
        && !cppName.empty() && cppName.back() == '>') {
        std::string inner = templateInner(cppName);   // "R(A1, A2, ...)"
        auto lp = inner.find('(');
        auto rp = inner.rfind(')');
        if (lp != std::string::npos && rp != std::string::npos && rp > lp) {
            auto f = std::make_unique<FuncSemType>();
            std::string ret = inner.substr(0, lp);
            auto rb = ret.find_first_not_of(" \t");
            auto re = ret.find_last_not_of(" \t");
            ret = (rb == std::string::npos) ? "" : ret.substr(rb, re - rb + 1);
            if (!ret.empty() && ret != "void")
                f->returnType = semTypeFromCppName(ret);
            std::string params = inner.substr(lp + 1, rp - lp - 1);
            if (!params.empty()) {
                for (auto& p : splitTopLevelArgs(params)) {
                    if (p.empty() || p == "void") continue;   // void() = 无参数
                    f->paramTypes.push_back(semTypeFromCppName(p));
                }
            }
            return f;
        }
        // 解析失败：落入下方 GenericSemType 占位（保持原行为）
    }

    // 5) 裸 C++ 名（可能带 record 指针 '*' 后缀）：经符号表解析用户类型
    //    （接口→InterfaceSemType、类型别名/record→类型 clone、泛型参数→GenericSemType）
    std::string bare = cppName;
    if (!bare.empty() && bare.back() == '*') bare.pop_back();
    if (!bare.empty()) {
        // 6a) 内置接口 C++ 名反解（bug-85 B3 配套，2026-09-18）：
        //     B3 将 Stringer/Comparable 的 C++ 形态从产物裸名迁入 runtime
        //     公共头（带 aura_rt:: 命名空间）。反解方向若不同步，elemTypeOf 会将
        //     "aura_rt::Stringer" 误判为「未知 record 占位」GenericSemType →
        //     Assignability 的 tIsIface 为 false → 「匿名 record → Optional<视图>」
        //     本应报 type mismatch 的形态被放行（SemaOptional.*AnonRecord
        //     ToOptionalViewCleanError 群）。Comparable<T> 带实参：基名拿到 Interface
        //     SemType 后再递归反解 <...> 内实参（与 CodeGen mapSemType 的
        //     InterfaceSemType 分支同源）。内置 Iterator 走上方方案 2
        //     （GenericSemType{name=="Iterator"}），不在此列。
        {
            static const char* kBuiltinIfaces[] = { "Stringer", "Comparable" };
            for (const char* ifn : kBuiltinIfaces) {
                std::string pfx = std::string("aura_rt::") + ifn;
                if (bare.rfind(pfx, 0) != 0) continue;
                if (bare.size() != pfx.size() && bare[pfx.size()] != '<') continue;
                auto* isym = symtab_.lookup(ifn);
                if (!isym || isym->kind != SymKind::Interface) continue;
                auto t = std::make_unique<InterfaceSemType>();
                t->name = ifn;
                // ⚠️ bug-85 修复（2026-09-18）：必须填 methods（同本文件 L421-430
                // 的接口分支）。只设 name 会让 InterfaceSemType::methods 为空 →
                // 接口方法查找失败 → 误报 "interface 'Stringer' has no method
                // 'to_string'"（实测：DoubleBoxNestedOptionalView /
                // NoAnnotLetOptionalValueElemsStillOk 两例编译报错）。
                for (auto& m : isym->interfaceMethods) {
                    InterfaceSemType::MethodSig ms;
                    ms.name = m.name;
                    for (auto& pt : m.paramTypes)
                        ms.paramTypes.push_back(pt ? pt->clone() : nullptr);
                    ms.returnType = m.returnType ? m.returnType->clone() : nullptr;
                    ms.throws = m.throws;
                    ms.hasDefault = m.hasDefault;
                    ms.hasCppImpl = m.hasCppImpl;
                    ms.where = m.where;   // feature-21 Phase 7：约束随视图克隆带走
                    t->methods.push_back(std::move(ms));
                }
                auto lt = bare.find('<');
                auto rt = bare.rfind('>');
                if (lt != std::string::npos && rt != std::string::npos && rt > lt)
                    for (auto& a : splitTopLevelArgs(bare.substr(lt + 1, rt - lt - 1)))
                        t->typeArgs.push_back(semTypeFromCppName(a));
                return t;
            }
        }
        auto named = resolveNamedType(bare);
        if (!dynamic_cast<const ErrorSemType*>(named.get()))
            return named;
        // 6) 用户泛型 record 的 C++ 名（如 "Tree<int32_t>*"）：符号表键是基名 "Tree"，
        //    resolveNamedType("Tree<int32_t>") 查不到 → 反解基名 + 提取 <...> 实参 +
        //    替换形参实例化 → 返回实例化 RecordSemType（而非 GenericSemType 占位）。
        //    Optional<Tree<int>> = some({..}) 的 children 期望传播依赖此反解
        //    （problem.txt「Optional<用户泛型 record> = some({..})」条目）。
        if (auto inst = instantiateUserRecordFromCppName(bare))
            return inst;
    }

    // 未注册的 C++ 类型（record 指针 / Array<T>* 等）：作为堆对象占位
    auto g = std::make_unique<GenericSemType>();
    g->name = cppName;
    g->resolvedName = cppName;
    return g;
}

std::unique_ptr<RecordSemType> SemAnalyzer::instantiateUserRecordFromCppName(
    const std::string& rawName) const {
    std::string name = rawName;
    if (!name.empty() && name.back() == '*') name.pop_back();   // 剥 C++ 指针后缀
    if (name.empty()) return nullptr;
    auto lt = name.find('<');
    bool hasArgs = lt != std::string::npos;
    std::string base = hasArgs ? name.substr(0, lt) : name;      // 基名（符号表键）
    // 仅用户 TypeAlias→RecordSemType 可反解（内置泛型如 Optional/Iterator/channel 的
    // resolvedName 走 isAssignable 既有分支；接口符号返回 nullptr → 保持旧放行）
    auto* sym = symtab_.lookup(base);
    if (!sym || sym->kind != SymKind::TypeAlias || !sym->type) return nullptr;
    auto* rec = dynamic_cast<const RecordSemType*>(sym->type.get());
    if (!rec) return nullptr;
    // clone 原始定义后按 typeParams 位置替换形参（仿 applyTypeArgs；不触发 substitute
    // 的 Union GC 检查——record 定义内 `T | None` 已在 resolveType 折叠为 Optional<T>）
    auto inst = sym->type->clone();
    if (hasArgs && !sym->typeParams.empty()) {
        auto args = splitTopLevelArgs(templateInner(name));
        for (size_t i = 0; i < args.size() && i < sym->typeParams.size(); ++i) {
            if (args[i].empty()) continue;
            auto concrete = semTypeFromCppName(args[i]);   // 嵌套用户 record 递归反解
            if (dynamic_cast<const ErrorSemType*>(concrete.get())) continue;
            inst = replaceGenericRef(*inst, sym->typeParams[i], *concrete);
        }
    }
    auto* rinst = dynamic_cast<RecordSemType*>(inst.get());
    if (!rinst) return nullptr;
    // 实例化后的完整名（如 "Tree<int32_t>" / "Node"）——CodeGen / canonicalName 传播依据
    rinst->canonicalName = name;
    // sealSelfRefs：展开副本的 children 元素也标 resolvedName（如 "Tree<int32_t>"），
    // 深层递归 isAssignable 再走 L720 展开——否则 resolvedName 空落回 L662 多层漏检
    sealSelfRefs(inst, base, name);
    return std::unique_ptr<RecordSemType>(
        dynamic_cast<RecordSemType*>(inst.release()));
}

// SemType → C++ 类型名（提升自匿名命名空间，供 ExprInfer 的 Iterator 桥接方法推导复用）
std::string SemAnalyzer::semTypeToCppName(const SemType& t) const {
    if (auto* p = dynamic_cast<const PrimSemType*>(&t)) {
        switch (p->kind) {
            case PrimSemType::Int:    return "int32_t";
            case PrimSemType::Float:  return "double";
            case PrimSemType::Bool:   return "bool";
            case PrimSemType::String: return "aura_rt::GcString*";
        }
    }
    if (dynamic_cast<const NoneSemType*>(&t)) return "aura_rt::NoneType";
    // bug-127（B4）：`Any` 作为**泛型实参**（`Box<Any>` / `Pair<int, Any>`）时，
    // resolveType 给的是 AnySemType（TypeResolver 的 semTypeFromAuraName "Any" 特判），
    // 而本函数缺 AnySemType 分支 ⇒ 落到尾部 `return "auto";`
    // ⇒ materializeCanonicalName 拼出 canonicalName = `Box<auto>`
    // ⇒ 容器行名 / `__builtin_offsetof(Box<auto>, a)` / 局部变量类型全坏（g++ 编不过）。
    // 口径与 CodeGen `mapSemType(AnySemType)`（`TypeMap.cpp`）及 BuiltinRegistry 的
    // "Any" 条目（`BuiltinRegistry.h:302`，cppType = aura_rt::reflect::Any）一致：
    // Any 是**值类型**（无尾 `*`）。
    if (dynamic_cast<const AnySemType*>(&t)) return "aura_rt::reflect::Any";
    // feature-06（阶段 C）：CallableSemType → aura_rt::CallableErased*（与 CodeGen
    // mapSemType 分支一致；供嵌套容器 C++ 名拼接（如 [Callable] 列表元素/实参名））
    if (dynamic_cast<const CallableSemType*>(&t))
        return "aura_rt::CallableErased*";
    if (auto* l = dynamic_cast<const ListSemType*>(&t))
        return "aura_rt::Array<" + semTypeToCppName(*l->elementType) + ">*";
    // 函数值（std::function 值类型，无尾 *）：与 CodeGen mapSemType 的 FuncSemType
    // 分支一致。bug-17 引入 semTypeToCppName 作为 materializeCanonicalName 的实参
    // 拼接函数后，函数实参（Optional<fun(int) -> int> 的 fun(int) -> int）必须返回
    // std::function 名而非兜底 "auto"。
    if (auto* f = dynamic_cast<const FuncSemType*>(&t)) {
        std::string sig = "std::function<";
        sig += f->returnType ? semTypeToCppName(*f->returnType) : "void";
        sig += "(";
        for (size_t i = 0; i < f->paramTypes.size(); ++i) {
            if (i > 0) sig += ", ";
            sig += f->paramTypes[i] ? semTypeToCppName(*f->paramTypes[i]) : "auto";
        }
        sig += ")>";
        return sig;
    }
    if (auto* r = dynamic_cast<const RecordSemType*>(&t))
        return r->canonicalName + "*";
    // 接口视图（值类型，无尾 *）：与 CodeGen mapSemType 的 InterfaceSemType 分支一致。
    // bug-17 引入 semTypeToCppName 作为 materializeCanonicalName 的实参拼接函数后，
    // 接口实参（Optional<Stringer> 的 Stringer）必须返回视图名而非兜底 "auto"。
    if (auto* is = dynamic_cast<const InterfaceSemType*>(&t)) {
        // bug-85（方案 B3）：内置接口 Stringer/Comparable 的 C++ 形态移入
        // runtime 公共头（builtin/interfaces.h）→ 带 aura_rt:: 命名空间，与
        // CodeGen mapNamedType / mapSemType 的映射保持一致（不一致会让适配器
        // 模板实参与视图类型名失配）。
        // 注：Iterator 不在本处特判（其 C++ 名由调用方直接拼 "aura_rt::Iterator<...>"，
        // 见 CallInfer.cpp；本函数对 Iterator 维持原裸名行为，避免波及既有路径）。
        std::string baseName = is->name;
        if (baseName == "Stringer" || baseName == "Comparable")
            baseName = "aura_rt::" + baseName;
        if (is->typeArgs.empty()) return baseName;
        std::string result = baseName + "<";
        for (size_t i = 0; i < is->typeArgs.size(); ++i) {
            if (i > 0) result += ", ";
            result += is->typeArgs[i] ? semTypeToCppName(*is->typeArgs[i]) : "void";
        }
        return result + ">";
    }
    if (auto* g = dynamic_cast<const GenericSemType*>(&t)) {
        if (!g->resolvedName.empty()) {
            // bug-17：resolvedName（如 "aura_rt::Optional<int32_t>"）是堆泛型去尾 * 的
            // 基型。作为类型实参嵌入 canonicalName（Box2<Optional<int>> → 完整 C++
            // 名须为 Box2<aura_rt::Optional<int32_t>*>）时须补回堆指针 *，与声明侧
            // mapType（aura_rt::Optional<int32_t>*）及 CodeGen mapSemType
            // （TypeMap.cpp:527-531 finalizeCppElem + 尾 * 补全）一致。值视图
            // （Iterator，aura_rt::Iterator<...> 无尾 *）与已带 * 的 resolvedName 不追加。
            if (g->resolvedName.rfind("aura_rt::Iterator<", 0) == 0
                || (!g->resolvedName.empty() && g->resolvedName.back() == '*'))
                return g->resolvedName;
            return g->resolvedName + "*";
        }
        return cppNameOf(g->name);
    }
    if (auto* o = dynamic_cast<const OptionalSemType*>(&t)) {
        std::string elem = o->elementType ? semTypeToCppName(*o->elementType) : "int32_t";
        return "aura_rt::Optional<" + elem + ">*";
    }
    // N-13（FC4-6）：enum 作为泛型实参（`Optional<Color>`）时，resolvedName 的模板实参
    //   曾落到末尾 `return "auto"` ⇒ `str(a.unwrap())` 还原出 GenericSemType{"auto"}
    //   ⇒ 诊断 `got 'auto'`。C++ 壳名与 CodeGen enumShellName 同口径：
    //   本模块 = canonicalName；跨模块 = declModule（别名或目标 nsName）:: canonicalName。
    if (auto* e = dynamic_cast<const EnumSemType*>(&t))
        return e->declModule.empty() ? e->canonicalName
                                     : (e->declModule + "::" + e->canonicalName);
    // N-09（FC4-6）：union 作为泛型实参（`channel<int | string>`）时同样曾落到 `auto`
    //   ⇒ 容器元素类型无法还原、for-in 元素丢失 union 身份。形态与 CodeGen
    //   mapSemType(UnionSemType) 对齐：T|None 可折叠 → Optional；含堆变体 → Variant*；
    //   全值 → ValueVariant。
    if (auto* u = dynamic_cast<const UnionSemType*>(&t)) {
        if (u->variants.size() == 2) {
            const SemType* noneV = nullptr;
            const SemType* otherV = nullptr;
            for (auto& v : u->variants) {
                if (!v) continue;
                if (dynamic_cast<const NoneSemType*>(v.get())) noneV = v.get();
                else otherV = v.get();
            }
            bool otherFold = otherV
                && !dynamic_cast<const GenericSemType*>(otherV)
                && !dynamic_cast<const InterfaceSemType*>(otherV)
                && (dynamic_cast<const ListSemType*>(otherV)
                    || dynamic_cast<const OptionalSemType*>(otherV)
                    || dynamic_cast<const RecordSemType*>(otherV)
                    || dynamic_cast<const FuncSemType*>(otherV)
                    || (dynamic_cast<const PrimSemType*>(otherV)
                        && static_cast<const PrimSemType*>(otherV)->kind == PrimSemType::String));
            if (noneV && otherFold)
                return "aura_rt::Optional<" + semTypeToCppName(*otherV) + ">*";
        }
        auto variantCpp = [&](const SemType& v) -> std::string {
            return semTypeToCppName(v);
        };
        bool hasHeap = false;
        for (auto& v : u->variants) {
            if (!v) continue;
            // 判据对齐 CodeGen isUnionHeapVariant（isHeapSemType || isIfaceView）：
            //   标量 int/float/bool 与 None / Error / enum 壳是非堆值；其余（string、
            //   record、list、Optional、Fun、Any、接口视图、内置 Iterator 值视图、
            //   物化泛型、未绑定泛型 T）全部进 aura_rt::Variant<T...>*。
            if (auto* p = dynamic_cast<const PrimSemType*>(v.get())) {
                if (p->kind == PrimSemType::String) { hasHeap = true; break; }
                continue;
            }
            if (dynamic_cast<const NoneSemType*>(v.get())
                || dynamic_cast<const ErrorSemType*>(v.get())
                || dynamic_cast<const EnumSemType*>(v.get()))
                continue;
            hasHeap = true;
            break;
        }
        std::string result = hasHeap ? "aura_rt::Variant<" : "aura_rt::ValueVariant<";
        for (size_t i = 0; i < u->variants.size(); ++i) {
            if (i > 0) result += ", ";
            result += u->variants[i] ? variantCpp(*u->variants[i]) : "void";
        }
        result += hasHeap ? ">*" : ">";
        return result;
    }
    if (auto* it = dynamic_cast<const IterSemType*>(&t)) {
        std::string elem = it->elementType ? semTypeToCppName(*it->elementType) : "int32_t";
        return "aura_rt::Iterator<" + elem + ">";
    }
    return "auto";
}

bool SemAnalyzer::isIteratorType(const SemType* t) const {
    if (!t) return false;
    if (auto* g = dynamic_cast<const GenericSemType*>(t))
        return g->name == "Iterator" || g->resolvedName.find("Iterator") != std::string::npos;
    if (auto* is = dynamic_cast<const InterfaceSemType*>(t))
        return is->name == "Iterator";
    return false;
}

std::unique_ptr<SemType> SemAnalyzer::elemTypeOf(const SemType* iterType) const {
    if (!iterType) return ErrorSemType::make();
    // bug-163：`for ch in s`（字符串遍历）——元素类型是 **string**（每个 UTF-8 码点的子串）。
    // 口径与 CodeGen genForStmt 的 string 分支一致（码点口径，`"你好"` ⇒ 2 次）。
    // 修前无此分支 ⇒ 落到末尾 ErrorSemType ⇒ 循环变量 ch 无类型（`io.println(ch)` 只能
    // 靠 Error 短路放行，`.len()` 等也拿不到 string 方法表）。
    if (auto* primTy = dynamic_cast<const PrimSemType*>(iterType))
        if (primTy->kind == PrimSemType::String) return stringType();
    if (auto* listTy = dynamic_cast<const ListSemType*>(iterType))
        return listTy->elementType ? listTy->elementType->clone() : ErrorSemType::make();
    if (auto* iterTy = dynamic_cast<const IterSemType*>(iterType))
        return iterTy->elementType ? iterTy->elementType->clone() : ErrorSemType::make();
    if (auto* os = dynamic_cast<const OptionalSemType*>(iterType))
        return os->elementType ? os->elementType->clone() : ErrorSemType::make();
    if (auto* gs = dynamic_cast<const GenericSemType*>(iterType)) {
        // sync.Channel<int32_t> / channel<int32_t> 等泛型类型：从 resolvedName 提取 <...> 内元素
        if (!gs->resolvedName.empty()) {
            auto lt = gs->resolvedName.find('<');
            auto rt = gs->resolvedName.rfind('>');
            if (lt != std::string::npos && rt != std::string::npos && rt > lt) {
                const std::string inner = gs->resolvedName.substr(lt + 1, rt - lt - 1);
                // N-09（FC4-6）：channel<union> 的元素 C++ 名是 `aura_rt::Variant<...>*` ——
                //   还原为 UnionSemType（for-in 元素 / receive() 结果保持 union 身份，match
                //   走 Variant 分派）。仅收窄到 channel 元素面：不改变其它类型位对 C++ 名
                //   的既有还原（`Optional<Iterator|None>` 等既有形态零回归）。
                if (gs->name == "channel" || gs->name == "sync.Channel") {
                    if (auto u = variantUnionFromCppName(inner)) return u;
                }
                return semTypeFromCppName(inner);
            }
        }
    }
    return ErrorSemType::make();
}

std::vector<std::unique_ptr<SemType>>
SemAnalyzer::extractTypeArgsFromCanonicalName(const std::string& canonicalName) const {
    std::vector<std::unique_ptr<SemType>> result;
    auto lt = canonicalName.find('<');
    auto rt = canonicalName.rfind('>');
    if (lt == std::string::npos || rt == std::string::npos || rt < lt)
        return result;
    // 按顶层逗号分割（splitTopLevelArgs 支持嵌套如 "Pair<Stack<int>, B>"），
    // 每个实参经 semTypeFromCppName 还原为 SemType（"int32_t"→int、record 指针→RecordSemType）
    for (auto& arg : splitTopLevelArgs(canonicalName.substr(lt + 1, rt - lt - 1)))
        result.push_back(semTypeFromCppName(arg));
    return result;
}

// N-09（FC4-6）：`aura_rt::Variant<...>*` / `aura_rt::ValueVariant<...>` → UnionSemType
//   （按顶层逗号拆变体逐个经 semTypeFromCppName 还原）。非 Variant C++ 名返回 nullptr。
//   仅用于 channel<union> 的元素还原（elemTypeOf），不改变 semTypeFromCppName 既有面。
std::unique_ptr<SemType> SemAnalyzer::variantUnionFromCppName(const std::string& cppName) const {
    if (cppName.empty()) return nullptr;
    if (cppName.rfind("aura_rt::Variant<", 0) != 0
        && cppName.rfind("aura_rt::ValueVariant<", 0) != 0)
        return nullptr;
    if (cppName.back() != '*' && cppName.back() != '>') return nullptr;
    std::string core = cppName;
    if (core.back() == '*') core.pop_back();
    const auto lt = core.find('<');
    const auto rt = core.rfind('>');
    if (lt == std::string::npos || rt == std::string::npos || rt <= lt) return nullptr;
    auto u = std::make_unique<UnionSemType>();
    for (auto& a : splitTopLevelArgs(core.substr(lt + 1, rt - lt - 1)))
        u->variants.push_back(semTypeFromCppName(a));
    return u;
}

std::unique_ptr<SemType> SemAnalyzer::resolveNamedType(const std::string& name) const {
    // None 只能作为联合变体 / match 常量出现（E017 在 AST 层拦截独立标注）
    // semTypeFromAuraName 对 None_ 返回 ErrorSemType，此处先特判保证 `T | None` 变体正确
    if (name == "None") return NoneSemType::make();

    // 先查 BuiltinRegistry（int→intType、Io/Path→GenericSemType 占位等）
    auto builtin = semTypeFromAuraName(name);
    if (!dynamic_cast<const ErrorSemType*>(builtin.get()))
        return builtin;

    // 用户定义类型
    auto* sym = symtab_.lookup(name);
    if (sym && sym->kind == SymKind::TypeAlias) {
        // 自引用检测：该类型正在解析中（如 Tree<T> = {..., children: [Tree<T>]}）
        // FC4-7b（N-36）：前向引用占位（两遍类型收集）—— 被引用类型声明在其后，其符号
        //   由 declareTypeForwardDecls 预注册为 forwardPending 占位：返回 GenericSemType
        //   占位（不 clone 占位 ErrorSemType，不报 undefined type），并记录正在解析的
        //   TypeDecl 名供 resolveForwardTypeRefs 精确二次解析（字段类型补成完整类型）。
        if (resolvingTypes_.count(name) || sym->forwardPending) {
            if (!resolvingTypes_.count(name) && !currentDeclTypeName_.empty())
                forwardRefTypeDecls_.insert(currentDeclTypeName_);
            auto g = std::make_unique<GenericSemType>();
            g->name = name;
            return g;
        }
        return sym->type ? sym->type->clone() : ErrorSemType::make();
    }

    // 接口类型
    if (sym && sym->kind == SymKind::Interface) {
        auto t = std::make_unique<InterfaceSemType>();
        t->name = sym->name;
        for (auto& m : sym->interfaceMethods) {
            InterfaceSemType::MethodSig ms;
            ms.name = m.name;
            for (auto& pt : m.paramTypes)
                ms.paramTypes.push_back(pt ? pt->clone() : nullptr);
            ms.returnType = m.returnType ? m.returnType->clone() : nullptr;
            ms.throws = m.throws;
            ms.hasDefault = m.hasDefault;
            ms.hasCppImpl = m.hasCppImpl;
            ms.where = m.where;   // feature-21 Phase 7：约束随视图克隆带走
            t->methods.push_back(std::move(ms));
        }
        return t;
    }

    // 泛型参数引用（如裸 T，由 resolveType 上下文提供）
    if (sym && sym->kind == SymKind::GenericParam) {
        auto t = std::make_unique<GenericSemType>();
        t->name = name;
        return t;
    }

    // 未找到：返回 Error 类型（后续阶段会报错）
    return ErrorSemType::make();
}

bool SemAnalyzer::matchFuncSig(
    const std::vector<std::unique_ptr<SemType>>& aParams,
    const SemType* aReturn, bool aThrows,
    const std::vector<std::unique_ptr<SemType>>& bParams,
    const SemType* bReturn, bool bThrows) const {
    if (aThrows != bThrows) return false;
    if (aParams.size() != bParams.size()) return false;
    for (size_t i = 0; i < aParams.size(); ++i)
        if (!isAssignable(*aParams[i], *bParams[i])) return false;
    if (aReturn && bReturn)
        return isAssignable(*aReturn, *bReturn);
    return !aReturn && !bReturn;
}

std::unique_ptr<SemType> SemAnalyzer::semTypeFromBuiltinReturn(
    const ReturnTypeInfo& ret, const SemType* objType) {
    switch (ret.kind) {
        case ReturnTypeInfo::Kind::None:
            return NoneSemType::make();
        case ReturnTypeInfo::Kind::Named: {
            // 基础类型 / 内置类型 → 统一映射（int→intType、Io→GenericSemType 等）
            auto named = semTypeFromAuraName(ret.typeName);
            if (!dynamic_cast<const ErrorSemType*>(named.get()))
                return named;
            // [T] 列表类型：元素类型为注册的内置类型则映射为 GenericSemType
            if (ret.typeName.size() >= 2 && ret.typeName[0] == '[' && ret.typeName.back() == ']') {
                auto lt = std::make_unique<ListSemType>();
                std::string inner = ret.typeName.substr(1, ret.typeName.size() - 2);
                if (BuiltinRegistry::get().findType(inner)) {
                    auto g = std::make_unique<GenericSemType>();
                    g->name = inner;
                    lt->elementType = std::move(g);
                } else {
                    lt->elementType = ErrorSemType::make();
                }
                typeStore_.push_back(std::move(lt));
                return typeStore_.back()->clone();
            }
            return ErrorSemType::make();
        }
        case ReturnTypeInfo::Kind::Generator:
            return IterSemType::make(semTypeFromAuraName(ret.typeName));
        case ReturnTypeInfo::Kind::Iterator: {
            // Iterator(elemType)：如 range → Iterator<int>（元素类型固定，无需 objType）
            // 用 GenericSemType{name="Iterator", resolvedName} 表达：
            //   - CodeGen 特判 name=="Iterator"（C3.3 genMethodCall / C3.4 genForStmt）
            //   - mapSemType 映射 resolvedName + "*" → aura_rt::Iterator<int32_t>*
            auto g = std::make_unique<GenericSemType>();
            g->name = "Iterator";
            g->resolvedName = "aura_rt::Iterator<" + cppNameOf(ret.typeName) + ">";
            typeStore_.push_back(std::move(g));
            return typeStore_.back()->clone();
        }
        case ReturnTypeInfo::Kind::Optional: {
            // Optional<T>: 从 objType 提取元素类型构造 OptionalSemType
            // sync.Channel<T>.receive() 时 objType 应携带元素类型信息（resolvedName）
            // feature-21 Phase 5（P5-7）：aurai 的 `Optional<X>`（X 为具体类型名，如
            //   `reflect.type -> Optional<Type>`）在 extractReturnType 里已把元素名放进
            //   ret.typeName ⇒ 直接按名解析；"T"（泛型占位）仍走 objType 提取。
            if (!ret.typeName.empty() && ret.typeName != "T") {
                auto named = semTypeFromAuraName(ret.typeName);
                if (!dynamic_cast<const ErrorSemType*>(named.get()))
                    return OptionalSemType::make(std::move(named));
            }
            if (!objType) return ErrorSemType::make();
            auto elem = elemTypeOf(objType);
            if (dynamic_cast<const ErrorSemType*>(elem.get()))
                return OptionalSemType::make(intType());  // fallback: 无 resolvedName 时默认 int（保持原行为）
            return OptionalSemType::make(std::move(elem));
        }
        case ReturnTypeInfo::Kind::Generic: {
            // Generic(idx, fallback): 从 objType 提取第 idx 个类型参数
            // fallback 决定返回形状：
            //   "[T]"  → 返回与 objType 相同的列表类型（如 front/back/pop/remove/slice）
            //   "string" → 返回 string（如 concat）
            //   "channel" → 返回 channel 的元素类型（如 receive）
            if (!objType) return ErrorSemType::make();

            // fallback == "[T]" → 返回与 objType 相同的列表类型
            if (ret.typeName == "[T]") {
                if (auto* lt = dynamic_cast<const ListSemType*>(objType)) {
                    return lt->clone();
                }
                return ErrorSemType::make();
            }
            // fallback == "T" → 返回列表元素类型（front/back/pop/remove）
            if (ret.typeName == "T") {
                return elemTypeOf(objType);
            }
            // fallback == "string" → 返回 string
            if (ret.typeName == "string") {
                return stringType();
            }
            // fallback == "channel" → 返回 channel 的元素类型（D1 修复：原实现直接 return ErrorSemType）
            if (ret.typeName == "channel") {
                return elemTypeOf(objType);
            }
            return ErrorSemType::make();
        }
    }
    return ErrorSemType::make();
}

// ============================================================
// feature-06（阶段 C）：origins 溯源签名集辅助
// ============================================================
std::vector<std::shared_ptr<const FuncSemType>>
SemAnalyzer::originsOf(const SemType& t) {
    std::vector<std::shared_ptr<const FuncSemType>> r;
    if (auto* f = dynamic_cast<const FuncSemType*>(&t)) {
        // 函数签名值 → 单元素 origins（clone 自持——签名可能是临时推断类型）
        r.push_back(std::shared_ptr<const FuncSemType>(
            static_cast<const FuncSemType*>(f->clone().release())));
        return r;
    }
    if (auto* c = dynamic_cast<const CallableSemType*>(&t)) {
        r = c->origins;   // shared_ptr 拷贝（共享不可变签名）
        return r;
    }
    return r;   // 其余类型 → 空（非可调用值）
}

void SemAnalyzer::joinOrigins(
    std::vector<std::shared_ptr<const FuncSemType>>& dst,
    const std::vector<std::shared_ptr<const FuncSemType>>& src) {
    for (auto& o : src) {
        if (!o) continue;
        bool dup = false;
        for (auto it = dst.begin(); it != dst.end(); ++it) {
            if (!*it || !(*it)->equals(*o)) continue;
            dup = true;
            // feature-21 Phase 7（S4）：签名相等 ⇒ 保留一份，但若现有那份没带 `where`
            // 而新来的带 ⇒ 整体替换（元素是 shared_ptr<const FuncSemType>，不能对
            // get() 去 const 后改字段）。否则闭包传播途中约束会丢。
            if (!(*it)->where && o->where) *it = o;
            break;
        }
        if (!dup) dst.push_back(o);
    }
}

const InterfaceSemType::MethodSig* SemAnalyzer::findRecordMethod(
    const std::string& canonicalName, const std::string& methodName) const {
    // feature-24 批 3（A7/A8/A14）：canonicalName → SymbolKey → 本地 typeMethods_ 按
    //   key.name（底层规范名/泛型基名）或 importedMethods_[key]；不再按 alias 字符串匹配。
    const std::vector<InterfaceSemType::MethodSig>* methods = nullptr;
    if (auto key = resolveTypeKey(canonicalName)) {
        methods = findMethodsByReceiver(*key);
    }
    if (!methods) {
        // 兼容回退：旧字符串键（本地 typeMethods_ 全名/泛型基名）
        if (auto it = typeMethods_.find(canonicalName); it != typeMethods_.end())
            methods = &it->second;
        if (!methods) {
            auto lt = canonicalName.find('<');
            if (lt != std::string::npos) {
                if (auto it = typeMethods_.find(canonicalName.substr(0, lt));
                    it != typeMethods_.end())
                    methods = &it->second;
            }
        }
    }
    if (!methods) return nullptr;
    for (auto& m : *methods)
        if (m.name == methodName) return &m;
    return nullptr;
}

std::vector<std::shared_ptr<const FuncSemType>>
SemAnalyzer::callableOriginsFromType(const SemType& initTy) const {
    // 函数签名值 → 单签名
    if (dynamic_cast<const FuncSemType*>(&initTy)) {
        // feature-21 P8（F27）：含未绑定泛型的签名**保留** origins（调用点据此做约束检查）；
        //   擦除只发生在「生成 C++ 包装」侧（ExprClosure），不在 Sema 的 origins 面。
        return originsOf(initTy);
    }
    // Callable 值拷贝 → 沿用其 origins（erased 保持 erased）
    if (auto* c = dynamic_cast<const CallableSemType*>(&initTy)) {
        if (c->erased()) return {};
        std::vector<std::shared_ptr<const FuncSemType>> r;
        for (auto& o : c->origins)
            if (o && !containsUnboundGenericParam(o.get())) r.push_back(o);
        return r;
    }
    // functor record → invoke 方法签名（Assignability (d) 放行的可赋形态）
    if (auto* rs = dynamic_cast<const RecordSemType*>(&initTy)) {
        if (auto* m = findRecordMethod(rs->canonicalName, "invoke")) {
            auto fs = std::make_shared<FuncSemType>();
            for (auto& pt : m->paramTypes)
                fs->paramTypes.push_back(pt ? pt->clone() : nullptr);
            fs->returnType = m->returnType ? m->returnType->clone() : NoneSemType::make();
            fs->throws = m->throws;
            if (containsUnboundGenericParam(fs.get())) return {};   // 泛型 functor v1 不支持
            std::vector<std::shared_ptr<const FuncSemType>> r;
            r.push_back(std::move(fs));
            return r;
        }
        return {};
    }
    return {};
}

} // namespace Aura
