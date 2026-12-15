#include "Sema/SemAnalyzer.h"

namespace Aura {

// feature-21 P8（A1/A2/A3）：把初始化器的推断类型按**位置**回填进 `Any` 标注的 inner。
//   · `let a: Any = 5`           ⇒ Any.inner = int（A1：CodeGen 直接替换成 int32_t）
//   · `let a: [Any] = [2, "d"]`  ⇒ 元素 Any.inner = int | string（A3 允许的联合推断）
//   · `fun f<T>(x: Any) { let a: Any = x }`（T 未绑定）⇒ inner 保持空（动态 Any，A2）
// 只回填 inner，不做可赋值性判定（那是 checkLetDecl 的既有 isAssignable）。
// `inferredHasUnbound` = 初始化器类型整体含未绑定泛型 ⇒ 任何位置的 Any 都置空（D1.1 铁律）。
static void bindAnyInnerInto(SemType& declared, const SemType& inferred,
                             bool inferredHasUnbound) {
    if (auto* a = dynamic_cast<AnySemType*>(&declared)) {
        if (a->inner) return;                                    // 已静态推导，不覆盖
        if (inferredHasUnbound) return;                          // 动态 Any（首次定型）
        if (dynamic_cast<const ErrorSemType*>(&inferred)) return; // 错误类型不落 inner
        if (auto* ia = dynamic_cast<const AnySemType*>(&inferred)) {
            if (ia->inner) a->inner = ia->inner->clone();
            return;
        }
        a->inner = inferred.clone();
        return;
    }
    if (auto* dl = dynamic_cast<ListSemType*>(&declared)) {
        if (auto* il = dynamic_cast<const ListSemType*>(&inferred))
            if (dl->elementType && il->elementType)
                bindAnyInnerInto(*dl->elementType, *il->elementType, inferredHasUnbound);
        return;
    }
    if (auto* dopt = dynamic_cast<OptionalSemType*>(&declared)) {
        if (auto* iopt = dynamic_cast<const OptionalSemType*>(&inferred))
            if (dopt->elementType && iopt->elementType)
                bindAnyInnerInto(*dopt->elementType, *iopt->elementType, inferredHasUnbound);
        return;
    }
    // 联合：仅当两侧变体数一致时逐位回填（顺序不同则宁可留空 = 动态 Any）
    if (auto* du = dynamic_cast<UnionSemType*>(&declared)) {
        if (auto* iu = dynamic_cast<const UnionSemType*>(&inferred))
            if (du->variants.size() == iu->variants.size())
                for (size_t i = 0; i < du->variants.size(); ++i)
                    if (du->variants[i] && iu->variants[i])
                        bindAnyInnerInto(*du->variants[i], *iu->variants[i], inferredHasUnbound);
        return;
    }
}


// bug-123：元素类型不可知的提交点提示。最外层是 Optional（`none()` 无上下文 /
// `some(none())`）时给 Optional 专用文案；其余（空列表 []、嵌套列表等）保持列表文案。
// 批 D（D1，2026-12-14）：**顶层就是 ErrorSemType**（表达式类型本身推断失败，不是容器
//   元素不可知）⇒ 给通用「无法推断表达式类型」文案。原实现落末尾列表文案
//   （`cannot infer element type from initializer; ... (e.g. let x: [int] = [])`）会误导
//   用户去加列表标注——实测 `let x = a.apply(k)`（`where { T impl Calc }`）与
//   嵌套块遮蔽 `let x = x + 1` 都走这里，而它们跟列表毫无关系。
//   Optional 嵌套 error（`some(none())` 赋给 `X | None`）不进本分支（外层是 Optional，
//   元素是 Optional 而非 Error）⇒ 仍保留列表文案（test_sema_optional.cpp:222 锁定）。
static std::string elementTypeHint(const SemType* t) {
    if (auto* o = dynamic_cast<const OptionalSemType*>(t)) {
        if (o->elementType && dynamic_cast<const ErrorSemType*>(o->elementType.get()))
            return "cannot infer element type of 'Optional'; add explicit type annotation "
                   "(e.g. let a: Optional<int> = none())";
    }
    if (dynamic_cast<const ErrorSemType*>(t))
        return "cannot infer expression type; add an explicit type annotation for the binding "
               "(the expression's type could not be determined)";
    return "cannot infer element type from initializer; add explicit type annotation "
           "(e.g. let x: [int] = [])";
}
// 递归检测类型中是否含"不可解析"的 error 元素（空列表 [] / none() 无上下文 → 元素类型不可知）
// 覆盖 List / Optional / Union / Record 的任意嵌套组合（[]、[[]]、[none()]、{ x = [] } 等）。
// 仅在无期望类型上下文（未标注声明 / 无法从赋值目标反推）时这些 error 元素才会残留，
// 因此在 let/const/return/赋值 的"提交点"调用可安全拦截，避免 error_type 泄漏到 CodeGen。
bool SemAnalyzer::containsErrorElement(const SemType* t) {
    if (!t) return true;                                        // 缺失类型视为不可解析
    if (dynamic_cast<const ErrorSemType*>(t)) return true;
    if (auto* l = dynamic_cast<const ListSemType*>(t))
        return containsErrorElement(l->elementType.get());
    if (auto* o = dynamic_cast<const OptionalSemType*>(t))
        return containsErrorElement(o->elementType.get());
    if (auto* u = dynamic_cast<const UnionSemType*>(t)) {
        for (auto& v : u->variants)
            if (containsErrorElement(v.get())) return true;
        return false;
    }
    if (auto* r = dynamic_cast<const RecordSemType*>(t)) {
        for (auto& fld : r->fields)
            if (containsErrorElement(fld.type.get())) return true;
        return false;
    }
    return false;
}

// ============================================================
// 块 & 语句检查
// ============================================================

void SemAnalyzer::checkBlock(const BlockStmt& stmt) {
    symtab_.enterScope();
    for (auto& s : stmt.stmts) {
        if (s) checkStmt(*s);
    }
    symtab_.exitScope();
}

// None 不能作为独立类型标注（E017）—— let/const 复用
bool SemAnalyzer::rejectStandaloneNone(const Decl& decl, const TypeExpr* type) {
    if (type) {
        if (auto* nt = dynamic_cast<const NamedType*>(type)) {
            if (nt->name == "None") {
                error(decl, DiagCode::E017_NoneStandalone,
                      "None cannot be used as a standalone type; use a union type (e.g. 'int | None')");
                return true;
            }
        }
    }
    return false;
}

// bug-63/bug-66：初始值是否为"显式 None 值"（none() 调用 / none 字面量）——仅这类表达式有
// 可绑定的 NoneType 值。函数/方法返回 None（`-> None`）是 void 语义、无运行时可绑定
// 值，出现在值上下文应拒绝；同一 NoneSemType 推断来源不同，需按 initializer 形态区分。
// （静态成员：let/const 声明、record 字段（ExprInfer.cpp）、赋值（ExprInferMisc.cpp）
// 提交点共用；定义提升自 bug-63 的 file-static 版本，bug-66 扩展使用范围）
bool SemAnalyzer::isNoneValueInitializer(const ASTNode* init) {
    if (!init) return false;
    if (dynamic_cast<const NoneLiteral*>(init)) return true;
    if (auto* ce = dynamic_cast<const CallExpr*>(init)) {
        if (auto* id = dynamic_cast<const Identifier*>(ce->callee.get()))
            return id->name == "none";
    }
    return false;
}

// sync 系 max 表达式类型检查（"sync" / "sync thread" / "sync for" 复用）
void SemAnalyzer::checkSyncMax(const ASTNode& maxExpr, const std::string& kindName) {
    auto maxTy = inferExpr(maxExpr);
    if (!isAssignable(*intType(), *maxTy)) {
        error(maxExpr, kindName + " max must be int, got '" + maxTy->toString() + "'");
    }
}

void SemAnalyzer::checkLetDecl(const LetDecl& decl) {
    // 解构 let a, b = f()：字段类型取自初始值推断（元组/record 语法糖）
    if (!decl.names.empty()) {
        if (rejectStandaloneNone(decl, decl.type.get())) return;
        auto inferred = decl.initializer ? inferExpr(*decl.initializer) : ErrorSemType::make();
        auto* rs = dynamic_cast<const RecordSemType*>(inferred.get());
        if (!rs) {
            error(decl, "destructuring requires a tuple/record value, got '"
                  + inferred->toString() + "'");
            return;
        }
        if (rs->fields.size() != decl.names.size()) {
            error(decl, "destructuring arity mismatch: expected " +
                  std::to_string(rs->fields.size()) + " names, got " +
                  std::to_string(decl.names.size()));
            return;
        }
        typeStore_.push_back(inferred->clone());
        const_cast<LetDecl&>(decl).inferredType = typeStore_.back().get();
        for (size_t i = 0; i < decl.names.size(); ++i) {
            Symbol sym;
            sym.kind = SymKind::Variable;
            sym.name = decl.names[i];
            sym.type = rs->fields[i].type ? rs->fields[i].type->clone()
                                          : ErrorSemType::make();
            // bug-177：解构绑定的每个名字同样要在本作用域去重
            // （`let a, a = f()` / 与本作用域既有变量重名）
            //   ⚠️ 只在**引述展开**产物上报：语言允许用户手写同作用域 shadowing
            //   （test/sema/test_sema_types.cpp 的 SemaTypes.ShadowingAllowed 锁定）。
            if (!symtab_.define(std::move(sym)))
                error(decl, "duplicate declaration of '" + decl.names[i]
                      + "' in the same scope; rename one of them");
        }
        return;
    }
    // None 不能作为独立变量类型
    if (rejectStandaloneNone(decl, decl.type.get())) return;

    // bug-208：占位符号**只在初始化器是闭包字面量（FunExpr）时**提前注册。
    //   占位符的唯一用途是「递归闭包自引用」（`let fact: fun(int)->int = fun(n) { ... fact(n-1) }`）。
    //   普通表达式若也提前 define，嵌套块里 `let x = x + 1`（初始化器引用**外层**同名绑定）
    //   的 x 会命中刚定义的本层占位符（ErrorSemType / 未初始化标注类型）而不是外层 x ⇒
    //   报「无法推断」或读到未初始化自身。非闭包初始化器改为推断完再 define（见函数尾）。
    const bool selfRefClosure = decl.initializer
        && dynamic_cast<const FunExpr*>(decl.initializer.get()) != nullptr;
    if (selfRefClosure) {
        Symbol placeholder;
        placeholder.kind = SymKind::Variable;
        placeholder.name = decl.name;
        placeholder.type = decl.type ? resolveType(*decl.type) : ErrorSemType::make();
        // bug-177：同作用域**重复声明**必须在此报诊断。
        //   根因：`Scope::define` 对重复名返回 false，但**所有调用方都忽略了返回值**
        //   ⇒ 两条 `let y` 都进 CodeGen ⇒ g++ `redeclaration of 'int32_t y'`。
        //   引述展开（`#Q = Aura{ let y = 1 }`）把 `let y` 直接拼进当前块 ⇒ 走的是
        //   同一条 checkLetDecl ⇒ 此处一并覆盖（不是 ExpandConst 的独立缺口）。
        //   ⚠️ 作用域天然隔离：for/if/while 体各有块作用域，`#Q` 在循环体内展开时
        //     每轮/每次都是**新 scope**（Sema 只静态检查一次）⇒ 不会误杀。
        //   ⚠️ bug-182（业主裁定 (a)）：**同层**重声明一律报错（不再只限引述产物）——
        //     跨作用域遮蔽仍允许：`Scope::define` 本来就只查当前这一层。
        if (!symtab_.define(std::move(placeholder)))
            error(decl, "duplicate declaration of '" + decl.name
                  + "' in the same scope; rename one of them");
    }

    // 期望类型：提前解析声明类型并保活（生命周期需覆盖 inferExpr 及其内部闭包 checkBlock）
    std::unique_ptr<SemType> declaredType;
    if (decl.type) declaredType = resolveType(*decl.type);

    auto inferredType = decl.initializer
        ? inferExpr(*decl.initializer, declaredType ? declaredType.get() : nullptr)
        : ErrorSemType::make();
    if (decl.type) {
        // bug-63：有标注但初始推断为纯 None（`let z: int | None = r.clean()`，方法/函数
        // 返回 None = void 语义无值可绑）→ 拒绝。显式 none()/none 是 NoneType 值语义，
        // 在含 None 联合标注下可绑（放行）；真正返回 int|None 的调用推断为 UnionSemType
        // 不落入。None 返回与 `= none()` 同为 NoneSemType 推断，须按 initializer 形态区分。
        if (!isNoneValueInitializer(decl.initializer.get())
            && dynamic_cast<const NoneSemType*>(inferredType.get())) {
            error(decl, "cannot bind 'None' return value to a variable; use a union annotation like 'int | None'");
        } else if (!isAssignable(*declaredType, *inferredType)) {
            // UX（bug-80 结案）：联合类型（如 h.w）不能隐式收窄为其中某一变体。
            // 报错文本两侧常"看起来同名/同形"（'int | {..} | {..}' 收窄到 'int'），
            // 易被误读为"编译器同类却不判等价"。目标非联合而来源是联合时，追加
            // match 提取指引；普通不匹配（'string' to 'int'）保持原样不加提示，避免噪音。
            // 注意：本分支只影响诊断文本，isAssignable 的判定语义零改动。
            if (dynamic_cast<const UnionSemType*>(inferredType.get())) {
                error(decl, "type mismatch: cannot assign '" + inferredType->toString() + "' to '" + declaredType->toString() + "'",
                      "the value has a union type; extract the desired variant first with a 'match' expression");
            } else {
                error(decl, "type mismatch: cannot assign '" + inferredType->toString() + "' to '" + declaredType->toString() + "'");
            }
        } else if (!diag_.hasErrors() && decl.initializer
                   && rejectPolymorphicCallableInit(*declaredType, *inferredType,
                                                   *decl.initializer)) {
            // feature-21 P8 收口（s6-fix3 T2，方案 B）：多态函数值（含自由泛型）不能
            // 擦除进 `Callable` —— 编译期拒绝（文案/判据见 rejectPolymorphicCallableInit）。
            // 本分支恒已报错，不再叠加下方其它诊断。
        } else if (!diag_.hasErrors()
                   && decl.initializer
                   && dynamic_cast<const CallExpr*>(decl.initializer.get())
                   && containsErrorElement(inferredType.get())) {
            // 有标注但初始值为函数调用（如 `X | None` 期望下 some(none()) 的内层
            // none() 无上下文、标注无法反推其元素）→ 干净报错，避免 error_type 泄漏。
            // 仅拦截 CallExpr：record 字面量（RecordExpr）字段内空列表元素由字段类型
            // 决定，语义合法，不能误报（used/1.aura Tree<int> 用例）
            error(decl, elementTypeHint(inferredType.get()));
        }
        // feature-06（阶段 C）传播点 1：标注 Callable → 符号携带溯源签名集。
        // init 为函数签名/函数值/方法值/ctor 引用 → origins={该签名}；Callable 值
        // 拷贝 → 沿用其 origins（erased 保持 erased）。调用点 c(1) 静态检查与
        // CodeGen erased 包装（adapt 签名）都依赖此 origins。
        if (!diag_.hasErrors()
            && dynamic_cast<const CallableSemType*>(declaredType.get())) {
            auto eff = std::make_unique<CallableSemType>();
            eff->origins = callableOriginsFromType(*inferredType);
            declaredType = std::move(eff);
        }
        // feature-21 P8（A1/A2/A3）：Any 标注的 inner 回填（含 [Any]/Optional<Any> 等容器位置）。
        // 时机 = 可赋值性检查之后（inner 的静态类型只影响 CodeGen 替换，不改变本处诊断）。
        // D1.1：初始化器含未绑定泛型 ⇒ inner 必须置空（否则 anyTypeNameOf 得到 "T"）。
        bindAnyInnerInto(*declaredType, *inferredType,
                         containsUnboundGenericParam(inferredType.get()));
        inferredType = std::move(declaredType);
    } else if (!diag_.hasErrors() && containsErrorElement(inferredType.get())) {
        // 无标注且初始值元素类型不可解析（[] / none() 无上下文）→ 干净报错，
        // 避免 error_type 泄漏到 CodeGen 变成 C++ 模板错误
        // （!diag_.hasErrors() 守卫：初始值自身已报错（如 s.length 报无成员）时
        //   不再叠加本错误，compile 已被主流程 hasErrors 阻断，不会泄漏）
        error(decl, elementTypeHint(inferredType.get()));
    } else if (!diag_.hasErrors()) {
        // A4：无标注 channel 构造（channel(10) / sync.Channel(10)）→ 元素类型不可知，
        // 与 receive/send/for-in 对齐报干净错误引导显式类型标注（避免裸 Channel* → C++ 模板错误）
        if (auto* g = dynamic_cast<const GenericSemType*>(inferredType.get())) {
            if ((g->name == "channel" || g->name == "sync.Channel") && g->resolvedName.empty()) {
                error(decl, "cannot infer element type of '" + g->name
                      + "'; add explicit type annotation (e.g. " + g->name + "<int>)");
            }
        }
    }
    // #33 配套：无标注绑定推断为纯 None（如 `let x = f()`，f 返回 None——接口/record
    // 方法 None 返回值出现在值上下文）。None 是 void 语义的类型标记，绑定到变量无意义，
    // 且修复 #33 后 CodeGen 侧 void 赋 auto 会坏 C++ → 干净报错引导联合标注
    // （int | None）。不区分来源：普通函数/方法返回 None 同被拒（行为统一）；
    // 无标注的显式 none() 推断为 Optional<error> 走上方 containsErrorElement 拦截。
    // 有标注的 None 返回拒绝在标注分支内（bug-63，见上）。
    if (!decl.type && !diag_.hasErrors()
        && dynamic_cast<const NoneSemType*>(inferredType.get())) {
        error(decl, "cannot bind 'None' return value to a variable; use a union annotation like 'int | None'");
    }
    // 存入 typeStore_ 保持稳定（decl.inferredType 不能指向 sym->type.get()，
    // 否则后续若 sym->type 被替换会成为悬垂指针）
    typeStore_.push_back(inferredType->clone());
    const_cast<LetDecl&>(decl).inferredType = typeStore_.back().get();
    // 更新符号类型为推断后的精确类型
    Symbol* sym = nullptr;
    if (selfRefClosure) {
        // 闭包字面量：占位符已在推断前注册（递归自引用），类型补成推断后的精确类型
        sym = symtab_.lookup(decl.name);
        if (sym) sym->type = inferredType->clone();
    } else {
        // bug-208：普通初始化器**推断完再定义**本层绑定（推断时同名 `x` 已解析到外层绑定，
        // 不再命中自己）；同作用域重声明仍由 define 返回 false 报 bug-177/182 文案。
        Symbol s;
        s.kind = SymKind::Variable;
        s.name = decl.name;
        s.type = inferredType->clone();
        if (symtab_.define(std::move(s))) {
            sym = symtab_.lookup(decl.name);
        } else {
            error(decl, "duplicate declaration of '" + decl.name
                  + "' in the same scope; rename one of them");
        }
    }
    if (sym && decl.initializer) {
        // 标注初始值表达式类型，传播 canonicalName 到嵌套记录
        propagateCanonicalName(*decl.initializer, sym->type.get());
        // enum 深只读传播（§4.4-⑥）：初始值来源是 enum 变体值（含 `p.inventory` 这类
        // 从 enum 值出发的取字段）⇒ 该绑定标记 readOnly。别名逃逸（let q = p.inventory）
        // 通过在【根 Identifier】上判定而自动覆盖
        if (enumValueRootOf(decl.initializer.get())) sym->readOnly = true;
    }
}    

void SemAnalyzer::checkConstDecl(const ConstDecl& decl) {
    // 解构 const a, b = f()：与 let 同型（isConst 标志置位）
    if (!decl.names.empty()) {
        if (rejectStandaloneNone(decl, decl.type.get())) return;
        auto inferred = decl.initializer ? inferExpr(*decl.initializer) : ErrorSemType::make();
        auto* rs = dynamic_cast<const RecordSemType*>(inferred.get());
        if (!rs) {
            error(decl, "destructuring requires a tuple/record value, got '"
                  + inferred->toString() + "'");
            return;
        }
        if (rs->fields.size() != decl.names.size()) {
            error(decl, "destructuring arity mismatch: expected " +
                  std::to_string(rs->fields.size()) + " names, got " +
                  std::to_string(decl.names.size()));
            return;
        }
        typeStore_.push_back(inferred->clone());
        const_cast<ConstDecl&>(decl).inferredType = typeStore_.back().get();
        for (size_t i = 0; i < decl.names.size(); ++i) {
            Symbol sym;
            sym.kind = SymKind::Variable;
            sym.isConst = true;
            sym.name = decl.names[i];
            sym.type = rs->fields[i].type ? rs->fields[i].type->clone()
                                          : ErrorSemType::make();
            // bug-177：与 checkLetDecl 的解构位同款去重（仅引述展开产物）
            if (!symtab_.define(std::move(sym)))
                error(decl, "duplicate declaration of '" + decl.names[i]
                      + "' in the same scope; rename one of them");
        }
        return;
    }
    // None 不能作为独立变量类型
    if (rejectStandaloneNone(decl, decl.type.get())) return;

    std::unique_ptr<SemType> declaredType;
    if (decl.type) declaredType = resolveType(*decl.type);

    auto inferredType = decl.initializer
        ? inferExpr(*decl.initializer, declaredType ? declaredType.get() : nullptr)
        : ErrorSemType::make();
    if (decl.type) {
        // bug-63：与 checkLetDecl 同——有标注但初始推断为纯 None（None 返回的调用 =
        // void 语义无值可绑）→ 拒绝；显式 none()/none 值在联合标注下放行。
        if (!isNoneValueInitializer(decl.initializer.get())
            && dynamic_cast<const NoneSemType*>(inferredType.get())) {
            error(decl, "cannot bind 'None' return value to a variable; use a union annotation like 'int | None'");
        } else if (!isAssignable(*declaredType, *inferredType)) {
            // UX（bug-80 结案）：同 checkLetDecl——联合类型不能隐式收窄为单变体，
            // 追加 match 提取指引；非联合不匹配保持原样。仅改诊断文本，判定不动。
            if (dynamic_cast<const UnionSemType*>(inferredType.get())) {
                error(decl, "type mismatch in const: expected '" + declaredType->toString() + "', got '" + inferredType->toString() + "'",
                      "the value has a union type; extract the desired variant first with a 'match' expression");
            } else {
                error(decl, "type mismatch in const: expected '" + declaredType->toString() + "', got '" + inferredType->toString() + "'");
            }
        } else if (!diag_.hasErrors() && decl.initializer
                   && rejectPolymorphicCallableInit(*declaredType, *inferredType,
                                                   *decl.initializer)) {
            // 与 checkLetDecl 同（s6-fix3 T2）：const 标注裸 Callable + 多态函数值 →
            // 编译期拒绝
        } else if (!diag_.hasErrors()
                   && decl.initializer
                   && dynamic_cast<const CallExpr*>(decl.initializer.get())
                   && containsErrorElement(inferredType.get())) {
            // 与 checkLetDecl 同：仅拦截 CallExpr 初始值（record 字面量字段空列表不误报）
            error(decl, elementTypeHint(inferredType.get()));
        }
        // feature-06（阶段 C）传播点 1（const）：同 checkLetDecl——标注 Callable →
        // 符号携带溯源签名集（调用点静态检查与 CodeGen erased 包装依赖）
        if (!diag_.hasErrors()
            && dynamic_cast<const CallableSemType*>(declaredType.get())) {
            auto eff = std::make_unique<CallableSemType>();
            eff->origins = callableOriginsFromType(*inferredType);
            declaredType = std::move(eff);
        }
        // feature-21 P8（A1/A2/A3）：Any 标注的 inner 回填（含 [Any]/Optional<Any> 等容器位置）。
        // 时机 = 可赋值性检查之后（inner 的静态类型只影响 CodeGen 替换，不改变本处诊断）。
        // D1.1：初始化器含未绑定泛型 ⇒ inner 必须置空（否则 anyTypeNameOf 得到 "T"）。
        bindAnyInnerInto(*declaredType, *inferredType,
                         containsUnboundGenericParam(inferredType.get()));
        inferredType = std::move(declaredType);
    } else if (!diag_.hasErrors() && containsErrorElement(inferredType.get())) {
        // 与 checkLetDecl 同：已有诊断时不再叠加（如 initializer 报无成员错误）
        error(decl, elementTypeHint(inferredType.get()));
    } else if (!diag_.hasErrors()) {
        // A4：与 checkLetDecl 同——无标注 channel 构造（channel(10) / sync.Channel(10)）
        // 元素类型不可知 → 报干净错误引导显式类型标注
        if (auto* g = dynamic_cast<const GenericSemType*>(inferredType.get())) {
            if ((g->name == "channel" || g->name == "sync.Channel") && g->resolvedName.empty()) {
                error(decl, "cannot infer element type of '" + g->name
                      + "'; add explicit type annotation (e.g. " + g->name + "<int>)");
            }
        }
    }
    // #33 配套：与 checkLetDecl 同——无标注 const 绑定推断为纯 None → 干净报错
    // 引导联合标注（int | None），防 void 值绑定泄漏坏 C++。
    if (!decl.type && !diag_.hasErrors()
        && dynamic_cast<const NoneSemType*>(inferredType.get())) {
        error(decl, "cannot bind 'None' return value to a variable; use a union annotation like 'int | None'");
    }
    Symbol sym;
    sym.kind = SymKind::Variable;
    sym.isConst = true;
    sym.name = decl.name;
    sym.type = inferredType->clone();
    if (decl.initializer && enumValueRootOf(decl.initializer.get())) sym.readOnly = true;
    // bug-177/182：同作用域重复声明 ⇒ 报诊断（`define` 的 false 返回值此前被忽略）。
    //   bug-182 起**不再**只限引述产物：业主裁定「同作用域重声明报错、跨作用域遮蔽允许」，
    //   判据由 `Scope::define` 的「只查当前一层」天然给出。
    if (!symtab_.define(std::move(sym)))
        error(decl, "duplicate declaration of '" + decl.name
              + "' in the same scope; rename one of them");
    auto* stored = symtab_.lookup(decl.name);
    if (stored) {
        const_cast<ConstDecl&>(decl).inferredType = stored->type.get();
    }
}

// ============================================================
// feature-21 P8 收口（s6-fix3，T2，方案 B）：多态函数值（含自由泛型）→ `Callable`
// 的**编译期**拒绝
// ------------------------------------------------------------
// 为什么必须编译期拒绝（而不是运行时兜底）：
//   `Callable` 是**类型擦除的单一签名容器**——C++ 侧 `aura_rt::CallableErased*`，
//   仅携带「调用适配器 + 参数包打包器」，没有 rank-2 多态的重新实例化能力。
//   含**自由泛型**的函数值（如 `fun([T], fun(T)->U) -> [U]` 的 T/U 不属于任何模板
//   上下文）无法擦除：参数/返回类型在 C++ 侧只能写 `auto`
//   （`CallableObj<Array<auto>*, ...>`），g++ 直接拒绝；运行时亦无契约可依。
//   ⇒ 主人裁定（2026-12-04）走「Sema 编译期报错」（方案 B）；「编译过、运行抛
//   runtime_error」的占位属静默降级，已在 s6-fix3 T1 从 CodeGen 撤掉。
//
// 判据（三连，缺一不可——任一放宽都会误伤）：
//   ① target 是**裸 Callable**（`CallableSemType`）。`Callable<int>` 等带参形态是
//      `GenericSemType`，不在本判据内（沿用既有路径，零回归）。
//   ② init 是 `FuncSemType`。具体签名（`let c: Callable = single`）、Callable 值拷贝
//      （`let c2: Callable = c1`，源为 CallableSemType）、functor record
//      （`let c: Callable = Adder(10)`，源为 RecordSemType）都**不命中**。
//   ③ init 含**自由泛型** = `containsUnresolvedGeneric`：当前 `fnGenericStack_` 里的
//      模板参数视为可绑定（泛型函数体内的 `T` 不是自由泛型），`Type/Field/Any/...`
//      内置非泛型类型视为已解析（s2-fix3 修复同源）。不用字面版
//      `containsUnboundGenericParam`——它会把泛型函数体内的同名模板参数误判为未绑定。
//
// 诊断：主文案逐字（fix3 简报 §二.3），位置指向**初始化器/右值表达式**（不是声明名）；
//   hint 附该值的具体类型串（含未绑定泛型名），便于用户对照报错与声明。
// 调用点：checkLetDecl / checkConstDecl（标注分支）+ inferAssign（Callable 变量重赋值）。
// ============================================================
bool SemAnalyzer::rejectPolymorphicCallableInit(const SemType& target,
                                                const SemType& init,
                                                const ASTNode& at) {
    if (!dynamic_cast<const CallableSemType*>(&target)) return false;
    if (!dynamic_cast<const FuncSemType*>(&init)) return false;
    if (!containsUnresolvedGeneric(&init)) return false;
    error(at,
          "polymorphic function value (with unbound type parameters) cannot be stored in "
          "'Callable'; use an unannotated 'let' instead (e.g. 'let m = make_mapper()')",
          "the value's type is '" + init.toString()
              + "'; unbound type parameter(s) cannot be erased into a single-signature "
                "'Callable' value");
    return true;
}

} // namespace Aura
