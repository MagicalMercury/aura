#include "Sema/SemAnalyzer.h"
#include "Sema/BuiltinRegistry.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <string>

namespace Aura {

namespace {

// FC4-3（G4 比较矩阵）：`where` 约束查询 —— 某泛型形参是否带 Comparable 界。
//   复用 currentDeclWhere_（checkFunBody/checkMethodBody 已设置；与 CallInfer.cpp:1514-1544
//   的 where-bound 方法分派同一数据源），不新造平行表。支持 Impl（裸 Comparable /
//   导入限定 lib.Comparable）与 Pack 递归。
bool fc4BoundHasComparable(const Bound& b) {
    if (b.kind == Bound::Kind::Impl) {
        std::string name = b.name;
        const auto pos = name.find_last_of(".:");
        if (pos != std::string::npos) name = name.substr(pos + 1);
        return name == "Comparable";
    }
    if (b.kind == Bound::Kind::Pack) {
        for (const auto& sub : b.pack)
            if (fc4BoundHasComparable(sub)) return true;
    }
    return false;
}

bool fc4WhereHasComparable(const WhereClause* where, const std::string& typeParam) {
    if (!where || typeParam.empty()) return false;
    for (const auto& item : where->items) {
        if (item.target != typeParam || !item.hasBound) continue;
        if (fc4BoundHasComparable(item.bound)) return true;
    }
    return false;
}

// FC4-3：`none()` 调用在 Sema 里被推断为 `Optional<error>`（GenericSemType 载体）而非
//   NoneSemType；比较矩阵用 AST 形态识别裸 none()（0 参、callee=Identifier("none")），
//   与 CodeGen 的 CgStmtEmitter::isNoneCallExpr 同判据。
bool fc4IsNoneCall(const ASTNode* node) {
    auto* call = dynamic_cast<const CallExpr*>(node);
    if (!call || !call->args.empty()) return false;
    auto* id = dynamic_cast<const Identifier*>(call->callee.get());
    return id && id->name == "none";
}

} // namespace

// ============================================================
// bug-136 根治（③ 诊断层）：内置具体类型字段「漏置位」的 debug 体检
// ============================================================
// 用法：3 个消费点（containsUnresolvedGeneric / containsUnboundGenericParam /
//   collectGenericNames）在「名字命中 registry 的 `BuiltinPrim::Other` 条目 ⇒ 返回
//   false / 不收集」之前调用。命中谓词但字段没打勾 ⇒ 某创建点漏置位。
// 形式：**计数汇总**（进程退出时打印一行），不是每次命中打一行 ——
//   ① 防刷屏：同一次编译里同一名字可能被递归查上百次，逐次打印会淹没真正的编译错误；
//   ② 更稳健：单行汇总便于 harness 在 stderr 上 grep，也便于判断「一处漏置还是多处」。
//   计数用「函数内 static + 析构」而不是跨 TU 的 flush 钩子（SemAnalyzer::analyze() 在
//   SemAnalyzer.cpp，本 helper 在 ExprInfer.cpp，后者 flush 就得改 SemAnalyzer.h 接口）。
// ⚠️ 诊断是**启发式检查，不是绝对不变量**：命中不必然等于出错（例如未来某创建点故意造
//   同名占位）；按创建点核对后接受，不阻断实施。
// ⚠️ Release（NDEBUG）下退化为空 inline 函数 ⇒ 调用点无需条件编译、零开销、无未使用告警。
//   本机 build/CMakeCache.txt 为 `CMAKE_BUILD_TYPE=Debug` + `CMAKE_CXX_FLAGS_DEBUG=-g`
//   （无 -DNDEBUG）⇒ 现有构建里本诊断**实际生效**。
#ifdef NDEBUG
static inline void checkBuiltinConcreteMarked(const GenericSemType&) {}
#else
namespace {
struct BuiltinConcreteDiag {
    std::map<std::string, int> counts;   // name → 次数（std::map ⇒ 输出顺序稳定）
    ~BuiltinConcreteDiag() {
        if (counts.empty()) return;
        int total = 0;
        std::string detail;
        for (auto& [n, c] : counts) {
            total += c;
            if (!detail.empty()) detail += ", ";
            detail += n + "×" + std::to_string(c);
        }
        std::fprintf(stderr,
            "[BUG] 共 %d 次 GenericSemType 未打勾 isBuiltinConcrete：%s"
            "（SemTypeUtils.cpp 的 BuiltinPrim::Other 分支应打勾）\n",
            total, detail.c_str());
    }
};
BuiltinConcreteDiag& builtinConcreteDiag() {
    static BuiltinConcreteDiag d;
    return d;
}
} // namespace

static void checkBuiltinConcreteMarked(const GenericSemType& g) {
    if (!g.isBuiltinConcrete) ++builtinConcreteDiag().counts[g.name];
}
#endif

// feature-21 P8（A3）：`[Any]` 字面量的元素类型联合推断 —— `[2, "d"]` ⇒ int | string。
// 合并规则：相同类型去重；任一侧已是 Union 则并入其变体（保序、按 equals 去重）。
// 这不是「一个 Any 混两种类型」：每个元素位独立，联合是元素位的静态类型（design §1.3）。
static std::unique_ptr<SemType> mergeAnyListElem(std::unique_ptr<SemType> cur,
                                                 const SemType& add) {
    if (!cur) return add.clone();
    if (cur->equals(add)) return cur;
    std::vector<std::unique_ptr<SemType>> variants;
    auto addAll = [&](const SemType& t) {
        if (auto* u = dynamic_cast<const UnionSemType*>(&t)) {
            for (auto& v : u->variants) if (v) variants.push_back(v->clone());
        } else {
            variants.push_back(t.clone());
        }
    };
    addAll(*cur);
    addAll(add);
    std::vector<std::unique_ptr<SemType>> uniq;
    for (auto& v : variants) {
        bool dup = false;
        for (auto& w : uniq) if (w->equals(*v)) { dup = true; break; }
        if (!dup) uniq.push_back(std::move(v));
    }
    if (uniq.size() == 1) return std::move(uniq[0]);
    auto u = std::make_unique<UnionSemType>();
    u->variants = std::move(uniq);
    return u;
}

// ============================================================
// 表达式类型推断
// ============================================================

std::unique_ptr<SemType> SemAnalyzer::inferExpr(const ASTNode& expr,
                                                const SemType* expected) {
    std::unique_ptr<SemType> result;
    if (auto* e = dynamic_cast<const IntLiteral*>(&expr))          result = inferIntLiteral(*e);
    else if (auto* e = dynamic_cast<const FloatLiteral*>(&expr))        result = inferFloatLiteral(*e);
    else if (auto* e = dynamic_cast<const StringLiteral*>(&expr))       result = inferStringLiteral(*e);
    else if (auto* e = dynamic_cast<const BoolLiteral*>(&expr))         result = inferBoolLiteral(*e);
    else if (dynamic_cast<const NoneLiteral*>(&expr))                     result = NoneSemType::make();
    else if (auto* e = dynamic_cast<const Identifier*>(&expr))          result = inferIdentifier(*e);
    else if (auto* e = dynamic_cast<const ListExpr*>(&expr))            result = inferListExpr(*e, expected);
    else if (auto* e = dynamic_cast<const RecordExpr*>(&expr))          result = inferRecordExpr(*e, expected);
    else if (auto* e = dynamic_cast<const BinaryExpr*>(&expr))          result = inferBinaryExpr(*e);
    else if (auto* e = dynamic_cast<const UnaryExpr*>(&expr))           result = inferUnaryExpr(*e);
    else if (auto* e = dynamic_cast<const CallExpr*>(&expr))            result = inferCall(*e, expected);
    else if (auto* e = dynamic_cast<const MethodCallExpr*>(&expr))      result = inferMethodCall(*e, expected);
    else if (auto* e = dynamic_cast<const MemberAccessExpr*>(&expr))    result = inferMemberAccess(*e);
    else if (auto* e = dynamic_cast<const IndexExpr*>(&expr))           result = inferIndexExpr(*e);
    else if (auto* e = dynamic_cast<const AssignExpr*>(&expr))          result = inferAssign(*e);
    else if (auto* e = dynamic_cast<const ErrorPropagationExpr*>(&expr))result = inferErrorPropagation(*e);
    else if (auto* e = dynamic_cast<const PipeExpr*>(&expr))            result = inferPipe(*e);
    else if (auto* e = dynamic_cast<const ConditionalExpr*>(&expr))     result = inferConditional(*e, expected);
    else if (auto* e = dynamic_cast<const FunExpr*>(&expr))             result = inferFunExpr(*e, expected);
    else if (dynamic_cast<const MetaConstructExpr*>(&expr)
          || dynamic_cast<const EvalExpr*>(&expr)
          || dynamic_cast<const EvalBlockExpr*>(&expr)
          || dynamic_cast<const MetaValueRefExpr*>(&expr)
          || dynamic_cast<const MetaCallExpr*>(&expr)
          || dynamic_cast<const MetaMemberExpr*>(&expr)
          || dynamic_cast<const QuoteExpr*>(&expr)) {
        error(expr, "compile-time expression cannot be used in runtime code");
        return ErrorSemType::make();
    }
    else {
        error(expr, "internal error: unknown expression node in type inference");
        return ErrorSemType::make();
    }
    // 统一设置 inferredType：保存到 typeStore_ 延长生命周期
    // CodeGen 依赖 inferredType 判断是否需要 GcRootHandle 包装
    if (result) {
        typeStore_.push_back(result->clone());
        const_cast<ASTNode&>(expr).inferredType = typeStore_.back().get();
    }
    return result;
}

std::unique_ptr<SemType> SemAnalyzer::inferIntLiteral(const IntLiteral& e) {
    // FC4-3（N-19）：`int` 产物为 int32_t；整数字面量必须落在 [INT32_MIN, INT32_MAX]。
    //   `-2147483648` 的语法是 UnaryExpr('-', IntLiteral 2147483648) —— 由 inferUnaryExpr
    //   在负号处特判放行（不让 operand 先在这里报错）；其余（含 0x80000000 等 hex/bin）
    //   一律按值范围拒绝。
    constexpr int64_t kMin = static_cast<int64_t>(std::numeric_limits<int32_t>::min());
    constexpr int64_t kMax = static_cast<int64_t>(std::numeric_limits<int32_t>::max());
    if (e.value < kMin || e.value > kMax) {
        error(e, "integer literal " + std::to_string(e.value)
              + " out of range for 'int' (expected -2147483648..2147483647; integer overflow)");
    }
    return intType();
}

std::unique_ptr<SemType> SemAnalyzer::inferFloatLiteral(const FloatLiteral&) {
    return floatType();
}

std::unique_ptr<SemType> SemAnalyzer::inferStringLiteral(const StringLiteral&) {
    return stringType();
}

std::unique_ptr<SemType> SemAnalyzer::inferBoolLiteral(const BoolLiteral&) {
    return boolType();
}

std::unique_ptr<SemType> SemAnalyzer::inferNoneLiteral() {
    return NoneSemType::make();
}

std::unique_ptr<SemType> SemAnalyzer::inferIdentifier(const Identifier& e) {
    auto* sym = symtab_.lookup(e.name);
    if (!sym) {
        error(e, "undefined identifier '" + e.name + "'");
        return ErrorSemType::make();
    }
    // feature-06（阶段 C）：函数/方法名出现在值位置 → 函数签名 FuncSemType
    //（一等函数值：let f = double / 实参传函数名）。调用消费 double(...) 走
    // inferCall 的 Function 分支（直查符号表，不经本函数），零回归。
    if (sym->kind == SymKind::Function || sym->kind == SymKind::Method) {
        auto ft = std::make_unique<FuncSemType>();
        for (auto& p : sym->params)
            ft->paramTypes.push_back(p.type ? p.type->clone() : ErrorSemType::make());
        ft->returnType = sym->type ? sym->type->clone() : NoneSemType::make();
        ft->throws = sym->throws;
        return ft;
    }
    // 类型别名名在值位置被当值使用（`let p = Point` / 实参传类型名 / `Point {}` 空具名
    // 形态）：inferIdentifier 会返回展开后的 record 类型 → CodeGen 生成
    // `Point* p_raw = Point;` 坏 C++。此处干净报错——类型名只能用于类型位置（标注/
    // 别名声明/泛型实参）；构造调用 `Point(...)` 走 inferCall 处理，不经本函数，不受影响。
    if (sym->kind == SymKind::TypeAlias) {
        // feature-06（阶段 C）：构造器引用一等化——record 类型名（含显式 ctor）在值
        // 位置 → ctor 签名 FuncSemType{ctorParams → record}（let k = Point; k(1,2)）。
        // 无显式 ctor 的 record（字段构造形态）v1 不支持值引用 → 维持干净报错。
        if (sym->ctorDeclared && sym->type) {
            auto ft = std::make_unique<FuncSemType>();
            for (auto& p : sym->ctorParams)
                ft->paramTypes.push_back(p.type ? p.type->clone() : ErrorSemType::make());
            ft->returnType = sym->type->clone();
            return ft;
        }
        error(e, "cannot use type '" + e.name + "' as a value");
        return ErrorSemType::make();
    }
    return sym->type ? sym->type->clone() : ErrorSemType::make();
}

std::unique_ptr<SemType> SemAnalyzer::inferListExpr(const ListExpr& e,
                                                    const SemType* expected) {
    if (e.elements.empty()) {
        // G4：空列表期望元素类型含**未绑定**泛型（如 main 中 compose([]) 的
        // [Transform<T>]，T 不在当前泛型函数签名）→ 干净报错（不产出坏 C++
        // Array<std::function<auto(auto)>>）。用 containsUnresolvedGeneric（按
        // fnGenericStack_ 判定可引用）而非字面判定——泛型函数体内 `[Tree<U>] = []`
        //（U 在签名中可引用，由调用者绑定）是合法声明，不误报。
        if (auto* el = dynamic_cast<const ListSemType*>(expected); el && el->elementType
            && containsUnresolvedGeneric(el->elementType.get())) {
            error(e, "cannot infer type parameter(s) from empty list; "
                     "provide at least one element or a concrete element type");
            auto t = std::make_unique<ListSemType>();
            t->elementType = ErrorSemType::make();
            typeStore_.push_back(std::move(t));
            const_cast<ListExpr&>(e).inferredType = typeStore_.back().get();
            return typeStore_.back()->clone();
        }
        // 空列表：从期望 ListSemType / 含 List 变体的 UnionSemType 反推元素（缺口 3）；
        // 无期望 → List<error>，交由 let/const/return/赋值提交点拦截
        const SemType* elemExpected = nullptr;
        if (auto* el = dynamic_cast<const ListSemType*>(expected); el && el->elementType) {
            elemExpected = el->elementType.get();
        } else if (auto* os = dynamic_cast<const OptionalSemType*>(expected);
                   os && os->elementType) {
            // #6（C10 空列表变体）：`[Point] | None` 折叠为 Optional<[Point]>，
            // 解出 ListSemType 元素类型（原空列表分支漏处理 OptionalSemType）
            if (auto* lv = dynamic_cast<const ListSemType*>(os->elementType.get());
                lv && lv->elementType)
                elemExpected = lv->elementType.get();
        } else if (auto* u = dynamic_cast<const UnionSemType*>(expected)) {
            // `T | [E] | None` 联合期望：从 ListSemType 变体反推元素类型
            for (auto& v : u->variants) {
                if (auto* lv = dynamic_cast<const ListSemType*>(v.get());
                    lv && lv->elementType) {
                    elemExpected = lv->elementType.get();
                    break;
                }
            }
            if (!elemExpected) {
                // 联合无 List 变体（如 Iterator<int> | None / Optional<int> | None）：
                // `[]` 语义非法 → 干净报类型不匹配（不让 List<error> 绕过 isAssignable）
                error(e, "type mismatch: cannot assign empty list '[]' to '"
                         + expected->toString() + "'");
            }
        } else if (auto* gs = dynamic_cast<const GenericSemType*>(expected);
                   gs && gs->name == "Optional" && !gs->resolvedName.empty()) {
            // G1 现象 B：显式 `Optional<[Point]>` 注解（materializeCanonicalName 物化为
            // GenericSemType{name=="Optional", resolvedName}）作列表期望时，从 resolvedName
            // 解出 ListSemType 元素类型做基准——否则列表元素 record 无期望报
            // 「cannot infer type of record literal」。
            auto optElem = elemTypeOf(gs);
            if (auto* lv = dynamic_cast<const ListSemType*>(optElem.get());
                lv && lv->elementType) {
                typeStore_.push_back(std::move(optElem));   // 保活（elemExpected 裸存）
                auto* stored = dynamic_cast<const ListSemType*>(typeStore_.back().get());
                if (stored && stored->elementType)
                    elemExpected = stored->elementType.get();
            }
        }
        auto t = std::make_unique<ListSemType>();
        t->elementType = elemExpected ? elemExpected->clone() : ErrorSemType::make();
        typeStore_.push_back(std::move(t));
        const_cast<ListExpr&>(e).inferredType = typeStore_.back().get();
        return typeStore_.back()->clone();
    }
    // 非空列表：首元素可透传期望元素类型（f([fun(n){...}]) 场景）
    // #6（C10/C13）：期望为 OptionalSemType（`[Point]|None` 折叠）或 UnionSemType
    // 时，解出其 ListSemType 变体的元素类型做基准——否则列表元素 record 无期望
    // 退化为 designated init（与空列表分支 L78-96 的 Optional/Union 处理对齐）。
    const SemType* declaredElem = nullptr;
    if (auto* el = dynamic_cast<const ListSemType*>(expected); el && el->elementType)
        declaredElem = el->elementType.get();
    else if (auto* os = dynamic_cast<const OptionalSemType*>(expected);
             os && os->elementType) {
        if (auto* lv = dynamic_cast<const ListSemType*>(os->elementType.get());
            lv && lv->elementType)
            declaredElem = lv->elementType.get();
    } else if (auto* u = dynamic_cast<const UnionSemType*>(expected)) {
        for (auto& v : u->variants)
            if (auto* lv = dynamic_cast<const ListSemType*>(v.get());
                lv && lv->elementType) {
                declaredElem = lv->elementType.get();
                break;
            }
    } else if (auto* gs = dynamic_cast<const GenericSemType*>(expected);
               gs && gs->name == "Optional" && !gs->resolvedName.empty()) {
        // G1 现象 B：显式 `Optional<[Point]>` 注解（GenericSemType 物化）作列表期望时
        // 解出 ListSemType 元素类型——否则列表元素 record 无期望报错（与空列表分支对齐）。
        auto optElem = elemTypeOf(gs);
        if (auto* lv = dynamic_cast<const ListSemType*>(optElem.get());
            lv && lv->elementType) {
            typeStore_.push_back(std::move(optElem));   // 保活（declaredElem 裸存）
            auto* stored = dynamic_cast<const ListSemType*>(typeStore_.back().get());
            if (stored && stored->elementType)
                declaredElem = stored->elementType.get();
        }
    }
    const bool declaredElemIsDynamicAny =
        declaredElem && dynamic_cast<const AnySemType*>(declaredElem)
        && !static_cast<const AnySemType*>(declaredElem)->inner;
    // A3：`[Any]` 的元素位是**联合推断**——元素不传 Any 期望（否则字面量被推断成
    // `Any<int|string>`，装箱点定位不到具体变体）；元素按自身推断出具体类型，再合并。
    const SemType* firstExpected = declaredElemIsDynamicAny ? nullptr : declaredElem;
    auto firstInferred = e.elements[0] ? inferExpr(*e.elements[0], firstExpected) : ErrorSemType::make();
    auto elemType = firstInferred->clone();
    // #4：期望 ListSemType[R] 时用声明元素类型 R 做元素基准（而非首元素推断类型）——
    // 否则混合形态列表（[{p=record},{p=none()}]）首元素字段无期望退化为裸 record、
    // 后续元素字段 none() 退化为 Optional<error>，逐元素 isAssignable 对 R 误报。
    // 无期望列表元素（匿名 record 等）由 inferRecordExpr 无期望报错（决策 A，A3 已移除）。
    // G4：声明元素类型含未绑定泛型（如 [Transform<T>] 的 FuncSemType<T,T>，T 无
    // resolvedName 无法物化具体）时，不使用声明元素覆盖——保留首元素推断出的具体
    // 类型（compose([fun(x:int)->int..]) 元素具体化为 int），使 collectGenericMapping
    // 能从闭包元素绑定 T（与 compose2 第二实参绑定路径一致）。#4 覆盖机制只针对
    // record 混合列表，不适用于泛型元素。
    if (declaredElem && !declaredElemIsDynamicAny && !containsUnboundGenericParam(declaredElem)) {
        elemType = declaredElem->clone();
        // ⑩ 缺口：覆盖前首元素推断结果与声明元素类型从未 isAssignable——#4 把
        // elemType 换成声明元素类型后，下方校验循环从 i=1 起，首元素（i=0）漏检，
        // 单元素列表循环不进完全不校验（[Point]=[view]、[Optional<[Point]>]=[{..}]
        // 等任意 mismatch 被静默吞掉 → 坏 C++）。此处补 isAssignable(*elemType,
        // 首元素推断类型)，不通过即报「list element type mismatch」（与 i>=1 同文案）。
        if (e.elements[0] && !isAssignable(*elemType, *firstInferred)) {
            error(*e.elements[0], "list element type mismatch: expected '" + elemType->toString() + "', got '" + firstInferred->toString() + "'");
        }
    }
    for (size_t i = 1; i < e.elements.size(); ++i) {
        if (!e.elements[i]) continue;
        // #4：有声明元素类型时透传给后续元素（字段 none()/[] 可从 R 反推，避免
        // 依赖 error 元素静默放行）；泛型元素（未覆盖 declaredElem）时后续元素仍按
        // declaredElem 期望推断（闭包参数有标注可自行推断出具体类型，再由下方
        // isAssignable 对首元素具体类型做一致性校验）。
        auto ti = inferExpr(*e.elements[i], declaredElemIsDynamicAny ? nullptr : declaredElem);
        // feature-21 P8（A3）：`[Any]` 元素位 ⇒ 联合推断，不报元素 mismatch
        if (declaredElemIsDynamicAny) {
            elemType = mergeAnyListElem(std::move(elemType), *ti);
            continue;
        }
        // bug-58/bug-67：elemType 含未绑定泛型形参（泛型方法体内的 T，如顶层混合
        // [self.val, "str-elem"] 的 T 或嵌套混合 [[self.val], [self.s]] 的 [T]）时，
        // isAssignable 递归到未绑定泛型 target 恒 true（设计"实例化时再检查"但 Aura
        // 无实例化重校验）→ 混合放行 → 值类型实例化 append 类型不匹配坏 C++。
        // 方向 1 收紧（#58 顶层裸泛型 → bug-67 递归扩展至 elemType 含未绑定泛型的
        // 嵌套结构）：后续元素须与 elemType「结构同形 + 未绑定泛型位置同名」
        //（sameShapeWithUnbound；[[T],[T]] 同形放行、[[T],[string]] 拒），否则与非
        // 泛型 [1, "s"] 一致报 list element type mismatch；elemType 不含未绑定泛型
        //（具体类型嵌套 [[int],[int]] 等）走原 isAssignable，不受影响。
        bool mismatch = containsUnboundGenericParam(elemType.get())
            ? !sameShapeWithUnbound(elemType.get(), ti.get())
            : !isAssignable(*elemType, *ti);
        if (mismatch) {
            error(*e.elements[i], "list element type mismatch: expected '" + elemType->toString() + "', got '" + ti->toString() + "'");
        }
    }
    // feature-06（阶段 C）传播点 2：[Callable] 标注列表 → 元素溯源签名并集进元素
    // 类型（call all[0](1) 静态检查与 erased 调用拆箱依赖）。元素可为函数签名值/
    // 函数名/方法值/ctor 引用（FuncSemType）或 Callable 值（沿用 origins）；functor
    // record 元素 v1 不支持（CodeGen 无 invoke 签名通道）→ 干净报错。
    if (auto* lct = dynamic_cast<const CallableSemType*>(elemType.get())) {
        auto eff = std::make_unique<CallableSemType>();
        for (auto& el : e.elements) {
            if (!el || !el->inferredType) continue;
            if (dynamic_cast<const RecordSemType*>(el->inferredType)) {
                error(*el, "functor record cannot be stored in a '[Callable]' list in v1; "
                           "bind it to a 'Callable' variable first");
                continue;
            }
            auto os = callableOriginsFromType(*el->inferredType);
            joinOrigins(eff->origins, os);
        }
        elemType = std::move(eff);
    }
    // feature-21 P8（A3）：元素位是 Any ⇒ 把联合/首元素类型落进 AnySemType::inner
    //（A1 的声明点替换与 [Any] 的 C++ 形态都依赖它；Error 元素保留原样让提交点报错）
    if (declaredElemIsDynamicAny && !dynamic_cast<const ErrorSemType*>(elemType.get())) {
        auto anyElem = std::make_unique<AnySemType>();
        anyElem->inner = std::move(elemType);
        elemType = std::move(anyElem);
    }
    auto t = std::make_unique<ListSemType>();
    t->elementType = std::move(elemType);
    typeStore_.push_back(std::move(t));
    const_cast<ListExpr&>(e).inferredType = typeStore_.back().get();
    return typeStore_.back()->clone();
}

// #4：从期望类型中提取可用于字段反推的 record 形态
const RecordSemType* SemAnalyzer::recordTypeFromExpected(const SemType* expected) {
    if (!expected) return nullptr;
    if (auto* rs = dynamic_cast<const RecordSemType*>(expected)) return rs;
    // Optional（`Point|None` 折叠 / Optional<T>）：取元素 record
    if (auto* os = dynamic_cast<const OptionalSemType*>(expected)) {
        if (auto* ers = dynamic_cast<const RecordSemType*>(os->elementType.get())) return ers;
        return nullptr;
    }
    // Union：取第一个 record 变体（含经符号表解析的泛型变体，如递归 `Node|None`）
    if (auto* us = dynamic_cast<const UnionSemType*>(expected)) {
        for (auto& v : us->variants) {
            if (!v) continue;
            if (auto* rv = dynamic_cast<const RecordSemType*>(v.get())) return rv;
            if (auto* gv = dynamic_cast<const GenericSemType*>(v.get())) {
                auto* sym = symtab_.lookup(gv->name);
                if (sym && sym->kind == SymKind::TypeAlias && sym->type)
                    if (auto* r = dynamic_cast<const RecordSemType*>(sym->type.get())) return r;
            }
        }
        return nullptr;
    }
    // Generic（类型别名自身作期望）：解析为 record 类型别名
    if (auto* gs = dynamic_cast<const GenericSemType*>(expected)) {
        // resolvedName 非空（已实例化，如 Tree<int> → "Tree<int32_t>"）：反解并实例化
        // 原始定义，使 children 深层字段期望精确（value: T → int）——否则原始定义字段
        // 含未绑定泛型形参，内层 children 元素推断退化为 error/cannot infer
        // （problem.txt「Optional<用户泛型 record> = some({..})」配套）。
        if (!gs->resolvedName.empty()) {
            if (auto inst = instantiateUserRecordFromCppName(gs->resolvedName)) {
                typeStore_.push_back(std::move(inst));   // 保活（inst 是临时对象）
                return dynamic_cast<const RecordSemType*>(typeStore_.back().get());
            }
        }
        auto* sym = symtab_.lookup(gs->name);
        if (sym && sym->kind == SymKind::TypeAlias && sym->type)
            return dynamic_cast<const RecordSemType*>(sym->type.get());
    }
    return nullptr;
}

std::unique_ptr<SemType> SemAnalyzer::inferRecordExpr(const RecordExpr& e,
                                                      const SemType* expected) {
    // #5：具名 record 字面量 `Point { x = 1, y = 2 }`（typeName 非空）走独立路径——
    // 类型身份由 typeName 显式给出，不依赖期望类型（匿名 record 的决策 A 限制不适用）
    if (!e.typeName.empty()) return inferNamedRecordExpr(e, expected);

    // 决策 A（2026-08-26）：无上下文的匿名 record 字面量严格匿名——不与任何 type
    // 隐式匹配。有上下文（期望类型）由各提交点/表达式上下文传入 expected（let/return/
    // 字段/列表元素有标注、函数/方法/接口实参、赋值、条件分支）；expected==nullptr
    // 即真正无上下文 → 报干净错误，绝不产出退化 designated init 的 C++（#1 底线）。
    // 未绑定的泛型参数期望（fun f<T>(t: T) 传 {..}）同样无法解析 record → 报错。
    if (!expected) {
        error(e, "cannot infer type of record literal; add explicit type annotation");
    } else if (auto* g = dynamic_cast<const GenericSemType*>(expected);
               g && g->resolvedName.empty()) {
        error(e, "cannot infer type of record literal; add explicit type annotation");
    }
    auto t = std::make_unique<RecordSemType>();
    // #4：期望类型存在时按字段声明类型反推字段值（record 字面量自身期望为
    // RecordSemType / Optional / Union 时取 record 形态变体），使字段值
    // none()/空列表能从字段声明类型反推元素（而非退化为 Optional<error>/List<error>）。
    // 无期望（匿名 record）字段无期望推断（外层已报错，不再逐字段叠加）。
    const RecordSemType* recExpected = recordTypeFromExpected(expected);
    for (auto& f : e.fields) {
        const SemType* fieldExpected = nullptr;
        if (recExpected) {
            for (auto& rf : recExpected->fields) {
                if (rf.name == f.name && rf.type) { fieldExpected = rf.type.get(); break; }
            }
        }
        auto ft = f.value ? inferExpr(*f.value, fieldExpected) : ErrorSemType::make();
        // bug-66：record 字面量字段值（f: int|None 等含 None 目标经 isAssignable 放行
        // ——None 变体匹配）为 None 返回调用（推断纯 NoneSemType 且非显式 none()/None
        // 值）→ None 返回 = void 语义无值可绑 → 干净报错（与 #63 let/const 声明拒
        // 同源；字段目标不含 None 时 isAssignable false，由提交点 type mismatch 兜底，
        // 不在此拦截）。显式 none()/None（isNoneValueInitializer）仍放行。
        const bool noneReturnInit = !isNoneValueInitializer(f.value.get())
            && dynamic_cast<const NoneSemType*>(ft.get());
        if (fieldExpected && noneReturnInit && isAssignable(*fieldExpected, *ft)) {
            error(f.value ? static_cast<const ASTNode&>(*f.value) : static_cast<const ASTNode&>(e),
                  "cannot bind 'None' return value to field '" + f.name + "'; use a union annotation like 'int | None'");
        }
        t->fields.push_back({f.name, std::move(ft)});
    }
    typeStore_.push_back(std::move(t));
    const_cast<RecordExpr&>(e).inferredType = typeStore_.back().get();
    return typeStore_.back()->clone();
}

// #5：具名 record 字面量 `Point { x = 1, y = 2 }` 类型推断（README §3.4）。
// 类型身份由 typeName 显式给出，不依赖期望类型（匿名 record 的决策 A 限制不适用）——
// 字段值以声明字段类型反推，故 expected 在此路径无需参与（仅保留签名对称）。
std::unique_ptr<SemType> SemAnalyzer::inferNamedRecordExpr(const RecordExpr& e,
                                                           const SemType* expected) {
    (void)expected;
    // a) 符号表查找：未找到/非 TypeAlias → undefined type；Interface → not a record type
    auto* sym = symtab_.lookup(e.typeName);
    if (!sym || sym->kind != SymKind::TypeAlias) {
        if (sym && sym->kind == SymKind::Interface)
            error(e, "'" + e.typeName + "' is not a record type");
        else
            error(e, "undefined type '" + e.typeName + "'");
        return ErrorSemType::make();
    }
    // b) 泛型拦截/物化（bug-51 四象限：typeParams 空+args 非空 → expects 0 报错；
    // typeParams 非空+args 空 → requires 保留（裸 Box 无 typeArgs 的干净报错）；
    // typeParams 非空+args 非空 → arity 校验 + resolveType 物化）
    if (sym->typeParams.empty() && !e.typeArgs.empty()) {
        error(e, "type '" + e.typeName + "' expects 0 type argument(s), got "
              + std::to_string(e.typeArgs.size()));
        return ErrorSemType::make();
    }
    if (!sym->typeParams.empty() && e.typeArgs.empty()) {
        error(e, "generic type '" + e.typeName + "' requires type arguments");
        return ErrorSemType::make();
    }
    // c) sym->type 必须 RecordSemType（声明侧已写 canonicalName）；typeArgs 形态走
    // resolveType 物化（与类型标注 `let b: Box<int>` 同链：applyTypeArgs +
    // materializeCanonicalName），产出 RecordSemType{canonicalName="Box<int32_t>",
    // 字段=具体类型}——rec 现为具体物化副本，下方 (d) 字段校验 / (e) 字段反推 /
    // (f) typeStore push rec->clone + propagateCanonicalName 均基于实例化后字段类型。
    const RecordSemType* rec = nullptr;
    std::unique_ptr<SemType> materialized;   // typeArgs 路径保活（rec 指向其内部）
    if (!e.typeArgs.empty()) {
        if (e.typeArgs.size() != sym->typeParams.size()) {
            error(e, "type '" + e.typeName + "' expects "
                  + std::to_string(sym->typeParams.size())
                  + " type argument(s), got " + std::to_string(e.typeArgs.size()));
            return ErrorSemType::make();
        }
        NamedType nt;
        nt.name = e.typeName; nt.line = e.line; nt.col = e.col;
        for (auto& ta : e.typeArgs)
            nt.typeArgs.emplace_back(std::unique_ptr<TypeExpr>(
                static_cast<TypeExpr*>(ta->clone().release())));
        materialized = resolveType(nt);
        rec = dynamic_cast<const RecordSemType*>(materialized.get());
        if (!rec) {
            error(e, "'" + e.typeName + "' is not a record type");
            return ErrorSemType::make();
        }
    } else {
        rec = dynamic_cast<const RecordSemType*>(sym->type.get());
        if (!rec) {
            error(e, "'" + e.typeName + "' is not a record type");
            return ErrorSemType::make();
        }
    }
    // d) 字段校验：未知 / 重复 / 缺失（一次收集完；任一错误即不继续推断，避免级联）
    bool fieldError = false;
    for (auto& f : e.fields) {
        bool found = false;
        for (auto& rf : rec->fields) {
            if (rf.name == f.name) { found = true; break; }
        }
        if (!found) {
            error(f.value ? static_cast<const ASTNode&>(*f.value) : static_cast<const ASTNode&>(e),
                  "record type '" + e.typeName + "' has no field '" + f.name + "'");
            fieldError = true;
        }
    }
    for (size_t i = 0; i < e.fields.size(); ++i) {
        for (size_t j = 0; j < i; ++j) {
            if (e.fields[i].name == e.fields[j].name) {
                error(e.fields[i].value ? static_cast<const ASTNode&>(*e.fields[i].value)
                                        : static_cast<const ASTNode&>(e),
                      "duplicate field '" + e.fields[i].name + "' in record literal");
                fieldError = true;
                break;
            }
        }
    }
    for (auto& rf : rec->fields) {
        bool found = false;
        for (auto& f : e.fields) {
            if (f.name == rf.name) { found = true; break; }
        }
        if (!found) {
            error(e, "missing field '" + rf.name + "' in record literal of type '"
                  + e.typeName + "'");
            fieldError = true;
        }
    }
    if (fieldError) return ErrorSemType::make();
    // e) 字段值：按声明字段类型反推（同 inferRecordExpr 的期望反推）+ 显式
    // isAssignable 类型不匹配干净报错（无标注 let 场景无提交点兜底，必须在此拦）
    for (auto& f : e.fields) {
        const SemType* fieldExpected = nullptr;
        for (auto& rf : rec->fields) {
            if (rf.name == f.name) { fieldExpected = rf.type.get(); break; }
        }
        auto ft = f.value ? inferExpr(*f.value, fieldExpected) : ErrorSemType::make();
        // bug-66：字段目标含 None（int|None / Optional 等经 isAssignable 放行——None
        // 变体匹配）时，字段值为 None 返回调用（推断纯 NoneSemType 且非显式
        // none()/None 值）→ void 语义无值可绑 → 干净报错（与 #63 let/const 声明拒
        // 同源；目标不含 None 时 isAssignable false 走下方既有 type mismatch 不改变）。
        const bool noneReturnInit = !isNoneValueInitializer(f.value.get())
            && dynamic_cast<const NoneSemType*>(ft.get());
        if (fieldExpected && noneReturnInit && isAssignable(*fieldExpected, *ft)) {
            error(f.value ? static_cast<const ASTNode&>(*f.value) : static_cast<const ASTNode&>(e),
                  "cannot bind 'None' return value to field '" + f.name + "'; use a union annotation like 'int | None'");
        } else if (fieldExpected && !isAssignable(*fieldExpected, *ft)) {
            error(f.value ? static_cast<const ASTNode&>(*f.value) : static_cast<const ASTNode&>(e),
                  "field '" + f.name + "' type mismatch: expected '"
                  + fieldExpected->toString() + "', got '" + ft->toString() + "'");
        }
    }
    // f) 构造带 canonicalName 的 RecordSemType（clone 声明类型）→ CodeGen 走
    // gc_alloc<Point>（非 designated init）；propagateCanonicalName 按声明类型
    // 逐字段下钻嵌套匿名字段，防嵌套 record 退化为 designated init。
    // 注意：propagateCanonicalName 会向 typeStore_ 推入嵌套字段的保活副本，故
    // 返回值须在调用前从已保存的 rec clone 派生，不能依赖调用后的 back()
    typeStore_.push_back(rec->clone());
    auto* recStored = typeStore_.back().get();
    const_cast<RecordExpr&>(e).inferredType = recStored;
    propagateCanonicalName(e, rec);
    return recStored->clone();
}

std::unique_ptr<SemType> SemAnalyzer::inferBinaryExpr(const BinaryExpr& e) {
    auto lt = inferExpr(*e.left);
    auto rt = inferExpr(*e.right);
    const std::string& op = e.op;

    // bug-121：`===` 是**编译期专用**运算符（`#{}` / `#(...)` 内由 EvalPass 求值回写，
    // 不会到达 Sema）。运行期代码出现 `===` 一律干净报错，返回 bool 防止级联误报。
    // 位置：在下方 `==` / `!=` 判等块（以及 enum/record 判等分支）之前，保证任何
    // 操作数类型（int / list / record / enum…）都只报这一条文案。
    if (op == "===") {
        error(e, "'===' is compile-time only");
        return boolType();
    }

    // 字符串拼接：string + 任意类型 → string（runtime 端有 operator+ 重载 / concat）
    auto* ltPrim = dynamic_cast<PrimSemType*>(lt.get());
    auto* rtPrim = dynamic_cast<PrimSemType*>(rt.get());
    bool leftIsStr  = ltPrim && ltPrim->kind == PrimSemType::String;
    bool rightIsStr = rtPrim && rtPrim->kind == PrimSemType::String;
    if (op == "+" && (leftIsStr || rightIsStr)) {
        return stringType();
    }

    // 算术：int/float（字符串拼接已在上面 "+" 分支拦截）
    if (op == "+" || op == "-" || op == "*" || op == "/" || op == "%") {
        if (!isAssignable(*lt, *rt) && !isAssignable(*rt, *lt)) {
            error(e, "binary operator '" + op + "' type mismatch: " + lt->toString() + " vs " + rt->toString());
        }
        // 复用上方非 const dynamic_cast 结果（ltPrim/rtPrim），避免对同一对象重复 RTTI 查找
        PrimSemType* ltp = ltPrim;
        PrimSemType* rtp = rtPrim;
        bool lIsNum = ltp && (ltp->kind == PrimSemType::Int || ltp->kind == PrimSemType::Float);
        bool rIsNum = rtp && (rtp->kind == PrimSemType::Int || rtp->kind == PrimSemType::Float);
        if (lIsNum && rIsNum) {
            // % 保持纯整数（用户决策）：浮点取余报错；int % int → int
            if (op == "%") {
                if (ltp->kind == PrimSemType::Float || rtp->kind == PrimSemType::Float)
                    error(e, "operator '%' requires integer operands, got '" +
                          lt->toString() + "' and '" + rt->toString() + "'");
                return intType();
            }
            // 数值提升：任一操作数为 float → 结果 float；均为 int → int
            return (ltp->kind == PrimSemType::Float || rtp->kind == PrimSemType::Float)
                 ? floatType() : intType();
        }
        return lt->clone();   // 非数值基元（如 string 参与 -/* 等）：保持现有行为
    }
    // enum 身份判等（§4.4-⑦）：自动生成 `==` / `!=`，判据 = 同一 variant 的单例身份
    // ⇒ Sema 层只需保证「同 enum 类型才允许比较」；`<`/`>` 等有序比较 v1 不支持
    if (auto* ltE = dynamic_cast<const EnumSemType*>(lt.get())) {
        auto* rtE = dynamic_cast<const EnumSemType*>(rt.get());
        // F-1：判等必须走 EnumSemType::equals（**模块限定名 + 名字**）而非比 canonicalName，
        //      否则 `Color.Red == math.Color.Red`（同名不同模块的两个 enum）静默通过。
        if (!rtE || !ltE->equals(*rt)) {
            error(e, "cannot compare enum value of type '" + ltE->toString() + "' with '"
                  + rt->toString() + "'; enum values compare only with the same enum type");
            return boolType();
        }
        if (op != "==" && op != "!=") {
            error(e, "enum values support only '==' and '!=' in v1");
            return boolType();
        }
        return boolType();     // CodeGen 落裸运算符（形态 1: C++ enum class；形态 2: tag 比较）
    }
    // C5b: 比较符号 → Comparable 校验（左右均为 record 时）
    // 同类型 record：要求显式 impl Comparable（recordImplIfaces_ 判定）
    // 不同类型 record：显式报错（避免 C++ 指针比较静默通过）
    if (op == "<" || op == "<=" || op == ">" || op == ">=" || op == "==" || op == "!=") {
        auto* ltRec = dynamic_cast<const RecordSemType*>(lt.get());
        auto* rtRec = dynamic_cast<const RecordSemType*>(rt.get());
        if (ltRec && rtRec) {
            // bug-17 后：canonicalName 两生产路径（materializeCanonicalName /
            // substitute）形态统一（record 实参/内置堆泛型实参均带 *），故
            // substitute×materialize 混合来源的比较由「恒不等」翻转为「相等」——
            // 行为改善（修复潜在的不一致比较误判）；依赖「不等」的既有测试已由
            // used 全量回归确认。
            if (ltRec->canonicalName == rtRec->canonicalName) {
                const bool hasCmp = hasIface(ltRec->canonicalName, "Comparable");
                if (!hasCmp) {
                    error(e, "type '" + ltRec->canonicalName + "' does not implement Comparable, "
                          "cannot use operator '" + op + "' (declare impl Comparable<" + ltRec->canonicalName + "> and implement cmp())");
                }
            } else {
                error(e, "cannot compare '" + ltRec->canonicalName + "' and '"
                      + rtRec->canonicalName + "' (different types)");
            }
            return boolType();
        }
    }
    // feature-21 P8（B8，F27 的 union 消费面）：union 操作数的判等逐变体检查 Comparable（T48）。
    //   既有实现只在「左右两侧都是 record」时检查 ⇒ `v == v`（v 为 A | B）静默通过、
    //   CodeGen 落变体比较。这里按变体展开：record 变体必须显式 impl Comparable；
    //   非 record 变体（标量/Optional/None…）沿用既有放行语义。
    if (op == "==" || op == "!=") {
        const SemType* uop = dynamic_cast<const UnionSemType*>(lt.get()) ? lt.get()
                           : (dynamic_cast<const UnionSemType*>(rt.get()) ? rt.get() : nullptr);
        if (auto* u = dynamic_cast<const UnionSemType*>(uop)) {
            for (auto& v : u->variants) {
                auto* rec = dynamic_cast<const RecordSemType*>(v.get());
                if (!rec || rec->canonicalName.empty()) continue;
                if (!hasIface(rec->canonicalName, "Comparable")) {
                    error(e, "type '" + rec->canonicalName + "' does not implement Comparable, "
                          "cannot use operator '" + op + "' on union variant");
                }
            }
        }
    }
    // ============================================================
    // FC4-3（G4 比较矩阵，N-07/N-11/N-31）：所有比较运算符的统一判定。
    //   到此处的操作数已排除「任一侧 enum」（上方 enum 分支已返回）与「两侧同类 record」
    //   （上方 C5b 分支已返回）；union 的逐变体 Comparable 校验已在上面完成。
    //   规则矩阵：
    //     · int/float 数值互比：允许六种；
    //     · bool 仅与 bool，且只 == / !=（有序比较拒绝）；
    //     · string 仅与 string，且只 == / !=（==/!= 由 CodeGen 走 string_eq；有序比较拒绝，
    //       避免退化成裸 C++ 指针比较错值）；
    //     · Optional 仅与 none() 或同类型 Optional（==/!= 身份比较）；与具体值/不同
    //       Optional/有序比较拒绝（提示 is_none()/unwrap()/match）；
    //     · union 仅与同类型 union（==/!=）；与具体值/不同 union/有序比较拒绝（提示 match）；
    //     · 未绑定泛型 T：两侧同为当前声明作用域的类型参数 T 时，要求 where 约束含
    //       Comparable（否则诊断提示补 where { T impl Comparable<T> }）；泛型与具体值/
    //       不同泛型混比拒绝；
    //     · 接口视图：仅同类型 ==/!=（有序/跨类型拒绝）；
    //     · record 与非 record 混比拒绝（同类型 record 已在 C5b 检查 Comparable）。
    // ============================================================
    if (op == "<" || op == "<=" || op == ">" || op == ">=" || op == "==" || op == "!=") {
        const bool isEq = (op == "==" || op == "!=");
        auto primKindOf = [](const SemType* t) -> int {
            auto* p = dynamic_cast<const PrimSemType*>(t);
            return p ? static_cast<int>(p->kind) : -1;
        };
        const int lk = primKindOf(lt.get());
        const int rk = primKindOf(rt.get());
        auto isNumKind = [](int k) { return k == PrimSemType::Int || k == PrimSemType::Float; };

        // ① Optional / None（先于标量门禁：Optional/union 与具体值比较要给出 is_none()/match 提示）
        //   注：`Optional<int>` 在当前 Sema 里可能有两种载体——结构化 OptionalSemType 或
        //   GenericSemType{name="Optional", resolvedName="aura_rt::Optional<int32_t>"}
        //   （probe 11_o1 实测为后者）⇒ 两者都按 Optional 处理。
        auto isOptionalLike = [](const SemType* t) -> bool {
            if (dynamic_cast<const OptionalSemType*>(t)) return true;
            auto* g = dynamic_cast<const GenericSemType*>(t);
            if (!g) return false;
            return g->name == "Optional" || g->resolvedName.find("Optional<") != std::string::npos;
        };
        auto sameOptionalType = [](const SemType* a, const SemType* b) -> bool {
            auto* ao = dynamic_cast<const OptionalSemType*>(a);
            auto* bo = dynamic_cast<const OptionalSemType*>(b);
            if (ao && bo) return ao->equals(*b);
            // GenericSemType 载体：resolvedName（C++ 拼写）一致即同类型；两者都裸 Optional 也视为同类
            if (auto* ag = dynamic_cast<const GenericSemType*>(a))
                if (auto* bg = dynamic_cast<const GenericSemType*>(b)) {
                    if (!ag->resolvedName.empty() || !bg->resolvedName.empty())
                        return ag->resolvedName == bg->resolvedName;
                    return ag->name == bg->name;
                }
            return a->toString() == b->toString();
        };
        const bool lOptLike = isOptionalLike(lt.get());
        const bool rOptLike = isOptionalLike(rt.get());
        // none() 的推断类型是 Optional<error>（Generic 载体）⇒ 必须用 AST 形态识别为 None，
        // 否则会与具体 Optional 落到「不同类型 Optional」误报（GenericBodyNoneCmpMakeNoneT 实测）。
        const bool lNone = dynamic_cast<const NoneSemType*>(lt.get()) != nullptr || fc4IsNoneCall(e.left.get());
        const bool rNone = dynamic_cast<const NoneSemType*>(rt.get()) != nullptr || fc4IsNoneCall(e.right.get());
        if (lOptLike || rOptLike || lNone || rNone) {
            if ((lOptLike && rNone) || (rOptLike && lNone) || (lNone && rNone)) {
                if (!isEq)
                    error(e, "cannot order Optional/None values with '" + op
                          + "'; use '==' / '!=' with none()");
                return boolType();
            }
            if (lOptLike && rOptLike) {
                if (!sameOptionalType(lt.get(), rt.get())) {
                    error(e, "cannot compare " + lt->toString() + " with " + rt->toString()
                          + " (type mismatch): different Optional types");
                } else if (!isEq) {
                    error(e, "cannot order Optional values with '" + op
                          + "'; Optional supports only '==' and '!=' (use is_none()/unwrap()/match)");
                }
                return boolType();
            }
            error(e, "cannot compare " + lt->toString() + " with " + rt->toString()
                  + " (type mismatch): Optional compares only with none() or the same Optional type"
                  + " (use is_none()/unwrap()/match)");
            return boolType();
        }
        // ② union
        auto* lUn = dynamic_cast<const UnionSemType*>(lt.get());
        auto* rUn = dynamic_cast<const UnionSemType*>(rt.get());
        if (lUn || rUn) {
            if (lUn && rUn && lUn->equals(*rt)) {
                if (!isEq)
                    error(e, "cannot order union values with '" + op
                          + "'; union supports only '==' and '!=' (use match)");
                return boolType();
            }
            error(e, "cannot compare " + lt->toString() + " with " + rt->toString()
                  + " (type mismatch): union compares only with the same union type (use match)");
            return boolType();
        }
        // ③ bool：仅 bool-bool，且仅 == / !=（先于数值分支：bool 与 int/float 混比时
        //   报「bool 只能与 bool 比」，而不是误导性的 numeric 文案）
        if (lk == PrimSemType::Bool || rk == PrimSemType::Bool) {
            if (lk != PrimSemType::Bool || rk != PrimSemType::Bool) {
                error(e, "cannot compare " + lt->toString() + " with " + rt->toString()
                      + " (type mismatch): bool values compare only with bool");
            } else if (!isEq) {
                error(e, "cannot compare bool values with '" + op
                      + "'; bool supports only '==' and '!='");
            }
            return boolType();
        }
        // ④ string：仅 string-string，且仅 == / !=（CodeGen 走 string_eq）
        if (lk == PrimSemType::String || rk == PrimSemType::String) {
            if (lk != PrimSemType::String || rk != PrimSemType::String) {
                error(e, "cannot compare " + lt->toString() + " with " + rt->toString()
                      + " (type mismatch): string values compare only with string");
            } else if (!isEq) {
                error(e, "cannot compare string values with '" + op
                      + "'; string supports only '==' and '!='");
            }
            return boolType();
        }
        // ⑤ 数值标量（int/float 任意互比；bool/string 已在上面拦截 ⇒ 此处混比只有
        //   「数值 vs 非数值复合类型」，报 numeric 文案）
        if (isNumKind(lk) || isNumKind(rk)) {
            if (isNumKind(lk) && isNumKind(rk)) return boolType();
            error(e, "cannot compare " + lt->toString() + " with " + rt->toString()
                  + " (type mismatch): numeric values compare only with int/float");
            return boolType();
        }
        // ⑥ 未绑定泛型参数 T（当前声明 where 界查询复用 currentDeclWhere_）
        auto* lGen = dynamic_cast<const GenericSemType*>(lt.get());
        auto* rGen = dynamic_cast<const GenericSemType*>(rt.get());
        auto isUnboundGenericParam = [](const GenericSemType* g) {
            if (!g || !g->resolvedName.empty() || g->name.empty()) return false;
            if (g->isBuiltinConcrete) return false;
            if (BuiltinRegistry::get().findType(g->name)) return false;
            return true;
        };
        if (isUnboundGenericParam(lGen) || isUnboundGenericParam(rGen)) {
            if (isUnboundGenericParam(lGen) && isUnboundGenericParam(rGen)
                && lGen->name == rGen->name) {
                if (!fc4WhereHasComparable(currentDeclWhere_, lGen->name)) {
                    error(e, "type parameter '" + lGen->name + "' does not implement Comparable; "
                          "cannot use operator '" + op + "' on generic values"
                          " (add 'where { " + lGen->name + " impl Comparable<" + lGen->name + "> }')");
                }
                return boolType();
            }
            error(e, "cannot compare " + lt->toString() + " with " + rt->toString()
                  + " (type mismatch): generic parameter comparison requires the same constrained"
                  + " type parameter on both sides");
            return boolType();
        }
        // ⑦ 接口视图
        auto* lIface = dynamic_cast<const InterfaceSemType*>(lt.get());
        auto* rIface = dynamic_cast<const InterfaceSemType*>(rt.get());
        if (lIface || rIface) {
            if (lIface && rIface && lIface->equals(*rt)) {
                if (!isEq)
                    error(e, "cannot compare interface values with '" + op
                          + "'; interface views support only '==' and '!='");
                return boolType();
            }
            error(e, "cannot compare " + lt->toString() + " with " + rt->toString()
                  + " (type mismatch): interface views compare only with the same interface type");
            return boolType();
        }
        // ⑧ record 与非 record 混比（同类型 record 已在 C5b 处理）
        if (dynamic_cast<const RecordSemType*>(lt.get())
            || dynamic_cast<const RecordSemType*>(rt.get())) {
            error(e, "cannot compare " + lt->toString() + " with " + rt->toString()
                  + " (type mismatch)");
            return boolType();
        }
        // 其余复合类型（list / Any / 函数值等）：保持既有放行（不在本批矩阵范围内）
        return boolType();
    }
    // 逻辑 and / or：两边必须为 bool
    if (op == "and" || op == "or") {
        if (!isAssignable(*boolType(), *lt)) error(*e.left, "'" + op + "' requires bool, got " + lt->toString());
        if (!isAssignable(*boolType(), *rt)) error(*e.right, "'" + op + "' requires bool, got " + rt->toString());
        return boolType();
    }
    // 未知操作符：显式报错（替代静默返回左操作数类型）
    error(e, "unknown binary operator '" + op + "'");
    return ErrorSemType::make();
}

std::unique_ptr<SemType> SemAnalyzer::inferUnaryExpr(const UnaryExpr& e) {
    // 尽力模式防御：`- match 5` 等 operand parseExpr 失败（parseUnary L159/167 不检查
    // parseUnary 返回值）→ 干净报错而非 inferExpr(*e.operand) 空指针崩溃
    if (!e.operand) {
        error(e, "expected expression after '" + e.op + "'");
        return ErrorSemType::make();
    }
    // FC4-3（N-19）：`-2147483648`（INT32_MIN）合法——operand 字面量 2147483648 单独看
    //   超 INT32_MAX，但一元负号后恰为 INT32_MIN。在 inferExpr(operand) 之前特判放行，
    //   并给 operand 补齐 inferredType（CodeGen 仍生成 (-2147483648)）。
    if (e.op == "-") {
        if (auto* lit = dynamic_cast<const IntLiteral*>(e.operand.get());
            lit && lit->value == static_cast<int64_t>(std::numeric_limits<int32_t>::max()) + 1) {
            auto t = intType();
            typeStore_.push_back(t->clone());
            const_cast<ASTNode&>(*e.operand).inferredType = typeStore_.back().get();
            return intType();
        }
    }
    auto ot = inferExpr(*e.operand);
    if (e.op == "-") return ot->clone();
    if (e.op == "not") {
        if (!isAssignable(*boolType(), *ot))
            error(*e.operand, "'not' requires bool, got '" + ot->toString() + "'");
        return boolType();
    }
    return ErrorSemType::make();
}

// ============================================================
// containsUnresolvedGeneric — 类型中是否含"未绑定泛型变量"
// ============================================================
// 泛型函数调用点若未能把 <T> 绑定到具体类型（如 head(fun(xs){...}) 只从闭包自身
// 推导 T），未绑定 T 会泄漏到 CodeGen 生成 std::function<T(...)> / auto → C++ 编译错误。
// 当前泛型函数/闭包签名引用的泛型参数（fnGenericStack_）视为可引用，不视为未绑定。
bool SemAnalyzer::containsUnresolvedGeneric(const SemType* t) const {
    if (!t) return false;
    if (auto* g = dynamic_cast<const GenericSemType*>(t)) {
        if (!g->resolvedName.empty()) return false;   // 已实例化（Iterator<int32_t>）→ 具体
        // G4 掩盖因素修复：`type Transform<T>` 的泛型参数经 defineGlobal 注册进全局
        // （DeclChecker.cpp 类型别名参数泄漏），symtab lookup("T") 恒命中 GenericParam
        // → 守卫失效。改按 fnGenericStack_ 判定：T 在当前函数/闭包签名中引用（含闭包
        // 外层泛型函数）→ 可引用（如 compose 闭包内 t(current) 的 T，由外层调用者
        // 绑定 int）；否则视为未绑定（如 make_fs3() 无实参返回 [Transform<T>]）→
        // 干净报错而非坏 C++。
        for (auto& layer : fnGenericStack_)
            if (std::find(layer.begin(), layer.end(), g->name) != layer.end())
                return false;
        // 内置**具体**类型（`Io` / `Path` / `Mutex` / `VariantSpec` …，registry 的
        // `BuiltinPrim::Other` 条目）在 Sema 里同样是 `GenericSemType{name, resolvedName=""}`
        // —— 它们不是「未绑定泛型参数」：
        //   · feature-21 P8 s2-fix3：`fun takeT(x: Any) -> Type { return x.type(); }` 的返回
        //     类型 Type 被误判未绑定 ⇒ 调用 `takeT(5)` 误报 "cannot infer type parameter(s)"；
        //   · bug-136：同一判据对 `Path` / `Io` / `VariantSpec` 等 13 个同族类型全裸露
        //     （旧版这里硬编码 6 个名字的集合，且其中 "Any" 是死条目）。
        // ⇒ 改为调用**单点谓词**（BuiltinRegistry.h）。判据只认 registry 的
        //   `BuiltinPrim::Other`，新增内置类型自动生效，不再需要维护名单。
        // （放在 fnGenericStack_ 之后：用户显式泛型参数同名时仍按「可引用」处理。）
        // bug-136 根治：主判据改为**读字段**（类型自描述，O(1) 无查表）；
        //   名字查表降级为兜底（防漏置位），删兜底是后续独立 feature。
        if (g->isBuiltinConcrete) return false;
        if (isBuiltinConcreteTypeName(g->name)) {
            checkBuiltinConcreteMarked(*g);   // ③ debug 体检：命中兜底却没打勾 ⇒ 漏置位
            return false;
        }
        return true;
    }
    if (auto* l = dynamic_cast<const ListSemType*>(t))
        return containsUnresolvedGeneric(l->elementType.get());
    if (auto* o = dynamic_cast<const OptionalSemType*>(t))
        return containsUnresolvedGeneric(o->elementType.get());
    if (auto* u = dynamic_cast<const UnionSemType*>(t)) {
        for (auto& v : u->variants)
            if (containsUnresolvedGeneric(v.get())) return true;
        return false;
    }
    if (auto* f = dynamic_cast<const FuncSemType*>(t)) {
        if (containsUnresolvedGeneric(f->returnType.get())) return true;
        for (auto& p : f->paramTypes)
            if (containsUnresolvedGeneric(p.get())) return true;
        return false;
    }
    if (auto* r = dynamic_cast<const RecordSemType*>(t)) {
        for (auto& fld : r->fields)
            if (containsUnresolvedGeneric(fld.type.get())) return true;
        return false;
    }
    return false;
}

// ============================================================
// containsUnboundGenericParam — 类型中是否含"裸泛型变量"（字面判定）
// ============================================================
// 与 containsUnresolvedGeneric 不同：不做 symtab 判定（类型别名泛型参数全局注册使
// lookup 恒命中 GenericParam，掩盖因素）。仅按字面判定——GenericSemType 且 resolvedName
// 为空即视为裸泛型变量（无法物化具体类型）。供 inferListExpr 判定声明元素类型是否
// 含需用首元素具体类型替代的泛型变量（compose([fun(int)->int..]) 的 [Transform<T>]）。
bool SemAnalyzer::containsUnboundGenericParam(const SemType* t) const {
    if (!t) return false;
    // feature-21 P8：Any 的 inner 递归（空 inner = 动态 Any，不是未绑定泛型）
    if (auto* a = dynamic_cast<const AnySemType*>(t))
        return containsUnboundGenericParam(a->inner.get());
    if (auto* g = dynamic_cast<const GenericSemType*>(t)) {
        if (!g->resolvedName.empty()) return false;               // 已实例化
        // bug-136：内置具体类型（registry `BuiltinPrim::Other`，如 Path/Io/Mutex/VariantSpec）
        // 不是「裸泛型变量」——否则 `[Path]` 之类的声明元素类型会被当成需替换的泛型。
        // 判据走单点谓词，与 containsUnresolvedGeneric / collectGenericNames 同源。
        // bug-136 根治：先读字段，名字查表降级为兜底 + debug 诊断。
        // ⚠️ 本函数是**字面判定**（不做 symtab / fnGenericStack_ 判定，见函数头注释）
        //   —— 不得在此加 fnGenericStack_ 短路，否则裸 T 会被误判为已绑定。
        if (g->isBuiltinConcrete) return false;
        if (isBuiltinConcreteTypeName(g->name)) {
            checkBuiltinConcreteMarked(*g);
            return false;
        }
        return true;                                              // 裸泛型变量（无 resolvedName）→ 未绑定
    }
    if (auto* l = dynamic_cast<const ListSemType*>(t))
        return containsUnboundGenericParam(l->elementType.get());
    if (auto* o = dynamic_cast<const OptionalSemType*>(t))
        return containsUnboundGenericParam(o->elementType.get());
    if (auto* u = dynamic_cast<const UnionSemType*>(t)) {
        for (auto& v : u->variants)
            if (containsUnboundGenericParam(v.get())) return true;
        return false;
    }
    if (auto* f = dynamic_cast<const FuncSemType*>(t)) {
        for (auto& p : f->paramTypes)
            if (containsUnboundGenericParam(p.get())) return true;
        return containsUnboundGenericParam(f->returnType.get());
    }
    if (auto* r = dynamic_cast<const RecordSemType*>(t)) {
        for (auto& fld : r->fields)
            if (containsUnboundGenericParam(fld.type.get())) return true;
        return false;
    }
    return false;
}

// ============================================================
// sameShapeWithUnbound — 未绑定泛型位置的递归同形比较（bug-67）
// ============================================================
// 列表字面量 elemType 含未绑定泛型形参（泛型方法体 [self.val]/[[self.val]] 等推断）
// 时，isAssignable 递归到未绑定泛型 target 恒 true（Assignability.cpp L20-29）→
// 混合元素 [[T], [string]] 放行 → T=int 实例化坏 C++。#58 顶层裸泛型判定只覆盖
// elemType 为裸 GenericSemType，嵌套形态（elemType=[T]，ListSemType）漏网——此处
// 按「结构同形 + 未绑定泛型位置同名」递归收紧：target 子树不含未绑定泛型的位置
// 回退 isAssignable 原判定（不改变具体类型语义）；target 为未绑定泛型时要求 source
// 对应位置为同名未绑定泛型。Union/Record/Func 等其余容器未纳入（无登记形态，维持
// isAssignable 原判定防误伤）。
bool SemAnalyzer::sameShapeWithUnbound(const SemType* target, const SemType* source) const {
    if (!target || !source) return false;
    if (!containsUnboundGenericParam(target)) return isAssignable(*target, *source);
    // 裸泛型变量（resolvedName 空）：source 须为同名未绑定泛型（[T] vs [string] 的
    // T 位置不匹配 → false；[T] vs [T] 同名 → true）
    if (auto* g = dynamic_cast<const GenericSemType*>(target)) {
        auto* sg = dynamic_cast<const GenericSemType*>(source);
        return sg && sg->resolvedName.empty() && sg->name == g->name;
    }
    // 列表 / Optional：容器层一致后递归元素（Optional source 兼容结构化
    // OptionalSemType 与物化 GenericSemType{Optional,...} 两种历史表示）
    if (auto* l = dynamic_cast<const ListSemType*>(target)) {
        auto* sl = dynamic_cast<const ListSemType*>(source);
        return sl && sl->elementType && l->elementType
            && sameShapeWithUnbound(l->elementType.get(), sl->elementType.get());
    }
    if (auto* o = dynamic_cast<const OptionalSemType*>(target)) {
        if (!o->elementType) return false;
        const SemType* sElem = nullptr;
        std::unique_ptr<SemType> owned;
        if (auto* so = dynamic_cast<const OptionalSemType*>(source)) {
            sElem = so->elementType.get();
        } else if (auto* sg = dynamic_cast<const GenericSemType*>(source);
                   sg && sg->name == "Optional" && !sg->resolvedName.empty()) {
            owned = elemTypeOf(sg);
            sElem = owned.get();
        }
        return sElem && sameShapeWithUnbound(o->elementType.get(), sElem);
    }
    // 其余含未绑定泛型的容器（Union/Record/Func）：未纳入收紧，维持原判定
    return isAssignable(*target, *source);
}

// ============================================================
// collectGenericNames — 递归收集类型中所有"裸泛型变量"名（去重）
// ============================================================
// 供 checkFunBody/checkMethodBody/inferFunExpr 收集函数/闭包签名引用的泛型参数名
//（含类型别名实例化泄漏的 T，如 Transform<T>），压入 fnGenericStack_。
void SemAnalyzer::collectGenericNames(const SemType* t, std::vector<std::string>& out) {
    if (!t) return;
    if (auto* g = dynamic_cast<const GenericSemType*>(t)) {
        if (g->resolvedName.empty()) {
            // bug-136：内置具体类型（registry `BuiltinPrim::Other`，如 Path/Io/VariantSpec）
            // **不得**当泛型名收集 —— 否则它会被灌进 fnGenericStack_，让「签名里出现过该名字」
            // 变成「可引用泛型」的掩盖条件（v11 通过 / v12 报错即此因），并污染
            // CallInfer 的 unboundFromFormal 启发式。判据走单点谓词。
            // bug-136 根治：先读字段，名字查表降级为兜底 + debug 诊断。
            // ⚠️ 本函数是 fnGenericStack_ 的**生产者** —— 不得在此加该栈的短路判定。
            if (g->isBuiltinConcrete) return;
            if (isBuiltinConcreteTypeName(g->name)) {
                checkBuiltinConcreteMarked(*g);
                return;
            }
            if (std::find(out.begin(), out.end(), g->name) == out.end())
                out.push_back(g->name);
        }
        return;
    }
    if (auto* l = dynamic_cast<const ListSemType*>(t)) return collectGenericNames(l->elementType.get(), out);
    if (auto* o = dynamic_cast<const OptionalSemType*>(t)) return collectGenericNames(o->elementType.get(), out);
    if (auto* u = dynamic_cast<const UnionSemType*>(t)) {
        for (auto& v : u->variants) collectGenericNames(v.get(), out);
        return;
    }
    if (auto* f = dynamic_cast<const FuncSemType*>(t)) {
        for (auto& p : f->paramTypes) collectGenericNames(p.get(), out);
        collectGenericNames(f->returnType.get(), out);
        return;
    }
    if (auto* r = dynamic_cast<const RecordSemType*>(t)) {
        for (auto& fld : r->fields) collectGenericNames(fld.type.get(), out);
        return;
    }
}

} // namespace Aura
