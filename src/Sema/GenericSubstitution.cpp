#include "SemAnalyzer.h"

namespace Aura {

namespace {
// 将 canonicalName（如 "Pair<A, B>"）模板参数列表中名为 name 的形参替换为 cppName
std::string replaceCanonicalArg(const std::string& canonicalName,
                                const std::string& name,
                                const std::string& cppName) {
    auto lt = canonicalName.find('<');
    auto rt = canonicalName.rfind('>');
    if (lt == std::string::npos || rt == std::string::npos || rt < lt)
        return canonicalName;
    std::string head = canonicalName.substr(0, lt + 1);  // 含 '<'
    std::string tail = canonicalName.substr(rt);         // 含 '>'
    std::string args = canonicalName.substr(lt + 1, rt - lt - 1);
    // 按逗号（括号深度 0）分割，支持嵌套泛型如 Pair<Stack<int>, B>
    std::vector<std::string> parts;
    std::string cur;
    int depth = 0;
    for (char c : args) {
        if (c == '<') ++depth;
        else if (c == '>') --depth;
        if (c == ',' && depth == 0) {
            parts.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    parts.push_back(cur);
    std::string joined;
    // joined 约等于 args 的字符总量，预留容量避免循环内多次重分配
    joined.reserve(args.size());
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) joined += ", ";
        auto b = parts[i].find_first_not_of(" \t");
        auto e = parts[i].find_last_not_of(" \t");
        std::string tok = (b == std::string::npos)
            ? "" : parts[i].substr(b, e - b + 1);
        joined += (tok == name) ? cppName : parts[i];
    }
    return head + joined + tail;
}

// 实参推断是否"需要期望类型"才能得到精确类型：
//   FunExpr  —— 无标注参数需从形参函数类型反推（缺口 1）
//   ListExpr —— 空列表元素类型需从形参列表类型反推（缺口 3）；非空也可透传期望
//   none()   —— 无期望 → Optional<error>（元素推不出）；传参形态 take(none())
//               （形参 Optional<T>）需期望反推元素，CodeGen 才能生成 make_none<T>
static bool needsExpectedType(const ASTNode& arg) {
    if (dynamic_cast<const FunExpr*>(&arg)) return true;
    if (dynamic_cast<const ListExpr*>(&arg)) return true;
    if (auto* ce = dynamic_cast<const CallExpr*>(&arg)) {
        if (auto* id = dynamic_cast<const Identifier*>(ce->callee.get()))
            return id->name == "none" && ce->args.empty();
    }
    return false;
}

// FC4-5（N-32）：裸泛型形参绑定 `none()`（Optional<error>）时的最小占位类型。
//   把类型里的 ErrorSemType 递归替换为 int（C++ 侧 make_none<int32_t> 一致），
//   其余容器结构保持。只用于调用点实参绑定，不改变 let/赋值处的清 error 诊断。
static std::unique_ptr<SemType> fc4PlaceholderError(const SemType& t) {
    if (dynamic_cast<const ErrorSemType*>(&t)) return intType();
    if (auto* o = dynamic_cast<const OptionalSemType*>(&t)) {
        if (!o->elementType) return t.clone();
        return OptionalSemType::make(fc4PlaceholderError(*o->elementType));
    }
    if (auto* l = dynamic_cast<const ListSemType*>(&t)) {
        auto n = std::make_unique<ListSemType>();
        if (l->elementType) n->elementType = fc4PlaceholderError(*l->elementType);
        return n;
    }
    if (auto* u = dynamic_cast<const UnionSemType*>(&t)) {
        auto n = std::make_unique<UnionSemType>();
        for (const auto& v : u->variants)
            n->variants.push_back(v ? fc4PlaceholderError(*v) : ErrorSemType::make());
        return n;
    }
    return t.clone();
}
} // namespace

std::unique_ptr<SemType> SemAnalyzer::substitute(
    const SemType& type, const std::string& genericName, const SemType& concrete) {
    // feature-21 P8：Any 的 inner 递归替换（applyGenericMap 经本函数实现 2.7 的要求）
    if (auto* a = dynamic_cast<const AnySemType*>(&type)) {
        auto n = std::make_unique<AnySemType>();
        if (a->inner) n->inner = substitute(*a->inner, genericName, concrete);
        return n;
    }
    // GenericSemType(name) → concrete；否则深拷贝
    if (auto* g = dynamic_cast<const GenericSemType*>(&type)) {
        if (g->name == genericName) return concrete.clone();
        // 已物化的内置泛型（如 Optional<T> → resolvedName="aura_rt::Optional<T>"）：
        // 形参名嵌在 resolvedName 内，须同步替换（复用 RecordSemType canonicalName 的
        // replaceCanonicalArg），否则接口签名代换失效 → Optional<T> ≠ Optional<int> 误报
        if (!g->resolvedName.empty()) {
            std::string newName = replaceCanonicalArg(g->resolvedName, genericName,
                                                      semTypeToCppName(concrete));
            if (newName != g->resolvedName) {
                auto n = std::make_unique<GenericSemType>();
                n->name = g->name;
                n->resolvedName = newName;
                return n;
            }
        }
    }
    // 复合类型递归替换
    if (auto* f = dynamic_cast<const FuncSemType*>(&type)) {
        auto n = std::make_unique<FuncSemType>();
        for (auto& p : f->paramTypes)
            n->paramTypes.push_back(p ? substitute(*p, genericName, concrete) : nullptr);
        n->returnType = f->returnType ? substitute(*f->returnType, genericName, concrete) : nullptr;
        n->throws = f->throws;
        return n;
    }
    if (auto* r = dynamic_cast<const RecordSemType*>(&type)) {
        auto n = std::make_unique<RecordSemType>();
        n->isTuple = r->isTuple;   // 元组标志随泛型实例化保留（canonicalName 为空，replaceCanonicalArg 空操作）
        // 泛型 record 的 canonicalName（如 "Pair<A, B>"）同步实例化：
        // 将形参名替换为绑定的具体 C++ 类型名（"Pair<int32_t, aura_rt::GcString*>"）
        n->canonicalName = replaceCanonicalArg(r->canonicalName, genericName, semTypeToCppName(concrete));
        for (auto& fld : r->fields) {
            n->fields.push_back({fld.name, fld.type ? substitute(*fld.type, genericName, concrete) : nullptr});
        }
        return n;
    }
    if (auto* u = dynamic_cast<const UnionSemType*>(&type)) {
        auto n = std::make_unique<UnionSemType>();
        for (auto& v : u->variants)
            n->variants.push_back(v ? substitute(*v, genericName, concrete) : nullptr);
        // P3c：泛型实例化二次检查——替换后无 GenericSemType 残留时，与声明期 P0
        // 同判定（variantStorageUnsafe，TypeResolver.cpp UnionType 分支 / DeclChecker.cpp）：
        // 仅 function / 嵌套 union 变体无法存入 Variant storage_ 而报错；其余含堆变体
        // （record/string/list/optional/接口视图）已由 aura_rt::Variant descForI 按
        // 运行时 index 追踪（variant.h L57-74）GC 安全 → 放行。
        // 不得复用折叠判定 unionVariantGcUnsafe（凡堆变体判 unsafe，bug-65 误伤
        // Union(Point|T) 实例化——非泛型等价形态声明期 P0 放行，行为须一致）。
        bool hasGeneric = false;
        for (auto& v : n->variants)
            if (v && dynamic_cast<const GenericSemType*>(v.get())) { hasGeneric = true; break; }
        if (!hasGeneric) {
            for (auto& v : n->variants)
                if (v && variantStorageUnsafe(*v)) {
                    error(0, 0, "generic instantiation: union variant '" +
                          v->toString() + "' is not supported in a union; "
                          "function/interface/nested-union variants cannot be stored safely");
                    break;
                }
        }
        return n;
    }
    if (auto* l = dynamic_cast<const ListSemType*>(&type)) {
        auto n = std::make_unique<ListSemType>();
        n->elementType = l->elementType ? substitute(*l->elementType, genericName, concrete) : nullptr;
        return n;
    }
    if (auto* is = dynamic_cast<const InterfaceSemType*>(&type)) {
        // 接口视图递归代换（typeArgs + 方法签名）：泛型接口方法返回泛型接口自身/其它
        // 泛型接口（如 Box<T>::next() -> Box<T>）时，返回类型的 typeArgs 须随调用点
        // 实参代换（T→int），否则 CodeGen 生成 Box<auto> 坏 C++（bug-20 暴露的独立
        // 缺陷，Sema 修复前该形态被 has no method 阻断）。方法克隆结构与
        // resolveNamedType 接口分支一致；视图深度有界（resolveInterfaceMethods 每轮
        // 产生有限深克隆），递归可终止。
        auto n = std::make_unique<InterfaceSemType>();
        n->name = is->name;
        for (auto& ta : is->typeArgs)
            n->typeArgs.push_back(ta ? substitute(*ta, genericName, concrete) : nullptr);
        for (auto& m : is->methods) {
            InterfaceSemType::MethodSig ms;
            ms.name = m.name;
            for (auto& pt : m.paramTypes)
                ms.paramTypes.push_back(pt ? substitute(*pt, genericName, concrete) : nullptr);
            ms.returnType = m.returnType ? substitute(*m.returnType, genericName, concrete) : nullptr;
            ms.throws = m.throws;
            ms.hasDefault = m.hasDefault;
            ms.hasCppImpl = m.hasCppImpl;
            ms.where = m.where;   // feature-21 Phase 7：约束随深拷贝带走
            n->methods.push_back(std::move(ms));
        }
        return n;
    }
    return type.clone();
}

// ============================================================
// 调用参数检查辅助（inferCall / inferMethodCall 复用）
// ============================================================

void SemAnalyzer::checkThrowsContext(
    const ASTNode& callNode, const std::string& calleeName, bool calleeThrows) {
    if (!currentFunctionThrows_ && insideTry_ == 0 && calleeThrows) {
        error(callNode, DiagCode::E016_ThrowsViolation,
              "cannot call throwing function '" + calleeName + "' from non-throwing context",
              "add 'throws' to the function signature or wrap in 'try { ... }' catch");
    }
}

void SemAnalyzer::checkCallArgs(
    const ASTNode& callNode,
    const std::string& calleeName,
    const std::string& role,
    const std::vector<const SemType*>& formalTypes,
    const std::vector<std::unique_ptr<ASTNode>>& args,
    std::map<std::string, std::unique_ptr<SemType>>& genericMap,
    size_t defaultCount,
    const WhereClause* where,
    std::string_view whereModule) {
    // 参数数量检查（支持默认参数：实参数量在 [min, total] 内合法）
    size_t total = formalTypes.size();
    size_t min   = total - defaultCount;
    if (args.size() < min || args.size() > total) {
        std::string expected = (min == total) ? std::to_string(total)
                                              : (std::to_string(min) + "~" + std::to_string(total));
        error(callNode, role + " '" + calleeName + "' expects " + expected +
              " arguments, got " + std::to_string(args.size()));
    }
    // 两阶段参数检查 + 泛型映射收集：
    //   阶段一：非"需期望"实参 —— 纯自底向上收集泛型映射（普通表达式 / 非空列表）
    //   阶段二：需期望实参（FunExpr / ListExpr）—— 先代换已绑定泛型，再带期望推断，
    //           使泛型闭包实参（apply(fun(n){...}, 5)）能在 T 绑定后反推参数类型
    bool conflict = false;
    for (int phase = 1; phase <= 2; ++phase) {
        for (size_t i = 0; i < args.size() && i < formalTypes.size(); ++i) {
            // 尽力模式防御：`f(match 5)` 等实参 parseExpr 失败 → 实参为 null
            // （parseCall 已跳过部分，此处兜底）→ 干净跳过而非 *args[i] 空指针崩溃
            if (!args[i]) continue;
            bool needs = needsExpectedType(*args[i]);
            if (phase == 1 && needs) continue;   // 推迟到阶段二
            if (phase == 2 && !needs) continue;  // 阶段一已处理
            std::unique_ptr<SemType> argTy;
            if (phase == 2 && formalTypes[i]) {
                // 用已绑定的泛型映射代换形参，得到精确期望类型
                std::unique_ptr<SemType> substituted = formalTypes[i]->clone();
                for (auto& [name, concrete] : genericMap)
                    substituted = substitute(*substituted, name, *concrete);
                argTy = inferExpr(*args[i], substituted.get());
            } else if (formalTypes[i] && isRecordLiteralArg(*args[i])) {
                // #1：record 字面量实参（{..} / some({..})）——匿名 record 需期望类型
                // 才能解析（决策 A）。阶段一也带期望推断（直接用形参类型；不做
                // genericMap 代换——collectGenericMapping 会把已物化的内置泛型
                // （Optional<Point>）误绑为泛型变量，代换后期望类型被匿名 record
                // 覆盖）。否则 inferRecordExpr 无期望报错、CodeGen 退化为 designated init。
                argTy = inferExpr(*args[i], formalTypes[i]);
            } else {
                argTy = inferExpr(*args[i]);
            }
            // FC4-5（N-32）：调用点泛型实参绑定——裸泛型形参 `T` 可绑定任意具体 SemType
            //   （含 `Optional<X>` / union / `none()`）。`isAssignable` 对未绑定 T 的容器源
            //   窄拦截（#42/#53）是**模板体内赋值**语义（`T` 已固定），不适用于调用点
            //   形参绑定（此处 T 是被调声明的泛型形参，由下方 collectGenericMapping 绑定）。
            const bool bareTypeParamFormal = [&] {
                if (auto* gf = dynamic_cast<const GenericSemType*>(formalTypes[i]))
                    return gf->resolvedName.empty();
                return false;
            }();
            if (bareTypeParamFormal && argTy && containsErrorElement(argTy.get())) {
                // N-32：`id(none())` 的实参推断是 `Optional<error>`（元素真未知）——
                //   对裸泛型形参做最小占位（error→int），同步回写实参节点 inferredType，
                //   使返回 `T` 的后续 `.is_none()` 与 CodeGen 占位一致（不泄漏 error_type）。
                argTy = fc4PlaceholderError(*argTy);
                typeStore_.push_back(argTy->clone());
                args[i]->inferredType = typeStore_.back().get();
            }
            if (formalTypes[i] && !bareTypeParamFormal
                && !isAssignable(*formalTypes[i], *argTy)) {
                error(*args[i], "argument type mismatch: expected '" +
                      formalTypes[i]->toString() + "', got '" + argTy->toString() + "'");
            }
            if (formalTypes[i])
                collectGenericMapping(*formalTypes[i], *argTy, genericMap, conflict);
        }
    }
    // P2-2: 泛型绑定冲突从静默忽略改为报错
    if (conflict) {
        error(callNode, "conflicting type arguments for generic parameter(s) in call to '" + calleeName + "'");
    }
    // feature-21 Phase 7：泛型约束的实例化检查（参数位）
    // 审查 1.2：Sema 没有 ok_ 成员 ⇒ 用 diag_ 的错误状态跳过，避免级联误报
    if (diag_.hasErrors()) return;
    if (where) evaluateWhere(*where, genericMap, callNode, /*quiet=*/false, whereModule);
    // #1：record 字面量实参 canonicalName 传播——inferRecordExpr 只按期望反推字段、
    // 不写 canonicalName；必须由 propagateCanonicalName 写入（含 GenericSemType{Optional}
    // / OptionalSemType / UnionSemType 分支对 some(record) 实参的下钻），否则
    // genRecordExpr 读不到具体类型退化为 designated init（函数/方法/构造函数实参）。
    // 直接用形参类型传播（不做 genericMap 代换——collectGenericMapping 会把已物化的
    // 内置泛型（Optional<Point>）误绑为泛型变量，代换后期望类型被匿名 record 覆盖，
    // canonicalName 无法写入）；泛型变量形参（resolvedName 空）本就无法解析（决策 A 报错）。
    for (size_t i = 0; i < args.size() && i < formalTypes.size(); ++i) {
        if (!args[i] || !formalTypes[i] || !isRecordLiteralArg(*args[i])) continue;
        typeStore_.push_back(formalTypes[i]->clone());
        propagateCanonicalName(*args[i], typeStore_.back().get());
    }
}

std::unique_ptr<SemType> SemAnalyzer::applyGenericMap(
    std::unique_ptr<SemType> result,
    const std::map<std::string, std::unique_ptr<SemType>>& genericMap) {
    for (auto& [name, concrete] : genericMap) {
        result = substitute(*result, name, *concrete);
    }
    return result;
}

// ============================================================
// feature-24 批 3.5（裁定 ②）：构造器调用结果物化 + expected 反哺判据
// ============================================================

std::unique_ptr<SemType> SemAnalyzer::materializeCtorRecordType(
    const SemType& templateType, const std::vector<std::string>& typeParams,
    const std::map<std::string, std::unique_ptr<SemType>>& genericMap) const {
    std::unique_ptr<SemType> out = templateType.clone();
    auto* rec = out ? dynamic_cast<RecordSemType*>(out.get()) : nullptr;
    if (!rec || typeParams.empty()) return out;
    if (rec->canonicalName.empty() || rec->canonicalName.find('<') != std::string::npos)
        return out;
    // 全部形参已绑定才物化；未全绑定保留模板名（由未绑定泛型干净报错 / auto 兜底处理）
    std::string args;
    for (std::size_t i = 0; i < typeParams.size(); ++i) {
        auto it = genericMap.find(typeParams[i]);
        if (it == genericMap.end() || !it->second) return out;
        if (i > 0) args += ", ";
        args += semTypeToCppName(*it->second);
    }
    rec->canonicalName += "<" + args + ">";
    return out;
}

bool SemAnalyzer::expectedIsCtorRecordInstance(const RecordSemType& exp,
                                               const Symbol& sym) const {
    const auto lt = exp.canonicalName.find('<');
    if (lt == std::string::npos) return false;
    const std::string base = exp.canonicalName.substr(0, lt);
    if (base.empty()) return false;
    // 本地：canonicalName 基名经符号表解析回同一符号（旧判据保持）
    if (symtab_.lookup(base) == &sym) return true;
    // 导入（别名 `lib::Box` / 非别名 `Box`）：expected 基名 == 符号模板 record 基名
    //   （symtab 里别名符号名是 `lib.Box`、非别名是 `Box`，不能只靠基名查符号表）
    const auto* tmpl = sym.type ? dynamic_cast<const RecordSemType*>(sym.type.get()) : nullptr;
    if (!tmpl || tmpl->canonicalName.empty()) return false;
    std::string tmplBase = tmpl->canonicalName;
    if (const auto tlt = tmplBase.find('<'); tlt != std::string::npos)
        tmplBase = tmplBase.substr(0, tlt);
    return tmplBase == base;
}

// ============================================================
// collectGenericMapping — 递归匹配形参/实参，收集泛型→具体映射
// ============================================================

void SemAnalyzer::collectGenericMapping(
    const SemType& formal, const SemType& actual,
    std::map<std::string, std::unique_ptr<SemType>>& map,
    bool& conflict) const
{
    // case 0: formal 是 Optional 容器（物化 GenericSemType{Optional} / OptionalSemType）
    // bug-18：泛型 ctor/方法/函数形参为 Optional<T> 时物化为 GenericSemType{name=="Optional",
    // resolvedName="aura_rt::Optional<T>"}，case 1 因 resolvedName 非空直接 return → T 永远
    // 无法从实参绑定。此处剥 Optional 层后对元素递归匹配，使 (Optional<T>, int) → (T, int)
    // → T=int。actual 侧对称剥壳：formal 剥一层 Optional 后 actual 亦为 Optional
    // （OptionalSemType=some() 结构化推断 / 物化 GenericSemType{Optional}=Optional<int> 变量）
    // 时同样取元素类型再递归——否则 Box(some(9)) 的 (Optional<T>, Optional<int>) 会把 T
    // 误绑为 Optional<int> 而非 int（审查点 1 硬性）；actual 为裸值（Box(9)）才直接递归。
    // 嵌套 Optional<Optional<T>> 经递归多层同步剥壳（与 Assignability.cpp 同步剥层循环同构）。
    // UnionSemType 变体泛型无法从实参可靠唯一绑定 → 不绑（bug-19「genericMap 实际绑定」
    // 判定干净报错兜底，已落地）。
    if (auto* gF = dynamic_cast<const GenericSemType*>(&formal);
        gF && gF->name == "Optional" && !gF->resolvedName.empty()) {
        auto fElem = elemTypeOf(&formal);
        if (!dynamic_cast<const ErrorSemType*>(fElem.get())) {
            if (auto* oA = dynamic_cast<const OptionalSemType*>(&actual)) {
                if (oA->elementType)
                    collectGenericMapping(*fElem, *oA->elementType, map, conflict);
            } else if (auto* gA = dynamic_cast<const GenericSemType*>(&actual);
                       gA && gA->name == "Optional" && !gA->resolvedName.empty()) {
                auto aElem = elemTypeOf(&actual);
                if (!dynamic_cast<const ErrorSemType*>(aElem.get()))
                    collectGenericMapping(*fElem, *aElem, map, conflict);
            } else {
                collectGenericMapping(*fElem, actual, map, conflict);
            }
        }
        return;
    }
    if (auto* oF = dynamic_cast<const OptionalSemType*>(&formal)) {
        if (oF->elementType) {
            if (auto* oA = dynamic_cast<const OptionalSemType*>(&actual)) {
                if (oA->elementType)
                    collectGenericMapping(*oF->elementType, *oA->elementType, map, conflict);
            } else if (auto* gA = dynamic_cast<const GenericSemType*>(&actual);
                       gA && gA->name == "Optional" && !gA->resolvedName.empty()) {
                auto aElem = elemTypeOf(&actual);
                if (!dynamic_cast<const ErrorSemType*>(aElem.get()))
                    collectGenericMapping(*oF->elementType, *aElem, map, conflict);
            } else {
                collectGenericMapping(*oF->elementType, actual, map, conflict);
            }
        }
        return;
    }

    // case 1: formal 是泛型变量 <T> → actual 就是 T 的具体绑定
    if (auto* gf = dynamic_cast<const GenericSemType*>(&formal)) {
        // G2-A：已物化的内置泛型（resolvedName 非空，如 Optional<Point> →
        // "aura_rt::Optional<Point*>"）不是泛型变量 <T>，不得当泛型变量绑定——
        // 否则显式 `Optional<X>`/`Iterator<X>`/`channel<X>` 注解被误绑，多实参同族
        // 泛型元素类型不同（Optional<Point> + Optional<int>）时误报 conflicting
        // type arguments。真正的泛型变量 T（GenericTypeRef / 泛型参数符号经
        // resolveType / resolveNamedType 产生）resolvedName 恒为空；用户泛型 type
        // 实例化（Pair<int>）是 RecordSemType / InterfaceSemType，不落入本分支。
        // 故 resolvedName 非空即跳过（不绑、不查冲突）。
        if (!gf->resolvedName.empty()) return;
        auto it = map.find(gf->name);
        if (it != map.end()) {
            // 已绑定 → 检查一致性（同一个泛型变量被推导为不同类型则冲突）
            if (!isAssignable(*it->second, actual)) {
                conflict = true;  // 保留第一个绑定，调用方负责报错
            }
        } else {
            map[gf->name] = actual.clone();
        }
        return;
    }

    // case 2: formal 和 actual 都是 List → 递归匹配元素类型
    //         如 [T] vs [int] → T=int
    if (auto* lf = dynamic_cast<const ListSemType*>(&formal)) {
        if (auto* la = dynamic_cast<const ListSemType*>(&actual)) {
            if (lf->elementType && la->elementType)
                collectGenericMapping(*lf->elementType, *la->elementType, map, conflict);
        }
        return;
    }

    // case 3: formal 和 actual 都是函数类型 → 递归匹配参数和返回类型
    //         如 fun(T)→U vs fun(int)→int → T=int, U=int
    if (auto* ff = dynamic_cast<const FuncSemType*>(&formal)) {
        if (auto* fa = dynamic_cast<const FuncSemType*>(&actual)) {
            for (size_t i = 0; i < ff->paramTypes.size() && i < fa->paramTypes.size(); ++i) {
                if (ff->paramTypes[i] && fa->paramTypes[i])
                    collectGenericMapping(*ff->paramTypes[i], *fa->paramTypes[i], map, conflict);
            }
            if (ff->returnType && fa->returnType)
                collectGenericMapping(*ff->returnType, *fa->returnType, map, conflict);
        }
        return;
    }
}

} // namespace Aura
