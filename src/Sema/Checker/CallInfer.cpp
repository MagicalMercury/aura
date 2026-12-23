#include "Sema/SemAnalyzer.h"
#include "Sema/BuiltinRegistry.h"

#include <algorithm>

namespace Aura {

namespace {
// 形参类型能否承载 record 字面量实参：可承载时匿名 record 能按该类型推断 + canonicalName
// 传播（RecordSemType / OptionalSemType / UnionSemType / GenericSemType——未绑定由 #1
// 决策 A 干净报错、已物化经符号表解析回 record）；不可承载（int/float/bool/string/None/
// Error/函数类型等）时仍把该类型作期望传给 record 推断会"推断成功"但
// propagateCanonicalName 对 Prim 等不写 canonicalName → genRecordExpr 退化为
// designated init 坏 C++（problem.txt 条目 B）。
static bool canCarryRecordLiteral(const SemType& t) {
    return dynamic_cast<const RecordSemType*>(&t)
        || dynamic_cast<const OptionalSemType*>(&t)
        || dynamic_cast<const UnionSemType*>(&t)
        || dynamic_cast<const GenericSemType*>(&t);
}

// feature-21 Phase 7（S4）：返回边界挂接——把声明侧的 `where` 约束挂到返回的闭包类型上。
// 只在结果是 FuncSemType 时挂（ErrorSemType / record / 接口等 dynamic_cast 自然跳过）；
// 列表/元组内部的闭包不递归（与 change.md §2.5.3 的边界一致）。
static void attachWhere(std::unique_ptr<SemType>& ret, const WhereClause* where) {
    if (!where || !ret) return;
    if (auto* f = dynamic_cast<FuncSemType*>(ret.get())) f->where = where;
}
} // namespace

std::unique_ptr<SemType> SemAnalyzer::inferCall(const CallExpr& e,
                                                const SemType* expected) {
    auto* callee = dynamic_cast<const Identifier*>(e.callee.get());
    if (!callee) {
        // 非标识符调用（如闭包调用）— 推断 callee 类型
        // 尽力模式防御：parsePrimary 失败使 callee 为 null（parseCall L190 不检查）→
        // 干净报错而非 inferExpr(*e.callee) 空指针崩溃
        if (!e.callee) {
            error(e, "expected function expression before call arguments");
            return ErrorSemType::make();
        }
        auto calleeType = inferExpr(*e.callee);
        if (auto* fst = dynamic_cast<const FuncSemType*>(calleeType.get())) {
            // 暂不检查参数/返回值（跳过）
            return fst->returnType ? fst->returnType->clone() : NoneSemType::make();
        }
        // feature-06（阶段 C）：非标识符 Callable 值调用（all[0](1) 等）——三态派生
        if (auto* cs = dynamic_cast<const CallableSemType*>(calleeType.get()))
            return inferCallableCall(e, *cs, expected, "<callable>");
        // C4d：非标识符 functor record 值调用（数组元素等）→ invoke 方法降级
        if (auto* rs = dynamic_cast<const RecordSemType*>(calleeType.get())) {
            if (findRecordMethod(rs->canonicalName, "invoke"))
                return inferFunctorCall(e, *rs, "<callable>");
        }
        error(*e.callee, "callee is not a function type");
        return ErrorSemType::make();
    }
    auto* sym = symtab_.lookup(callee->name);
    if (!sym) {
        // 不在符号表中 → 查 BuiltinRegistry 全局函数
        if (auto* fn = BuiltinRegistry::get().findFunction(callee->name, (int)e.args.size())) {
            // FC4-7b（N-16）：`int`/`float` 新增数值转换重载（int(float) / float(int)，不 throws）。
            //   判据须按实参类型（见下方 numericConversion），而 findFunction 只按名字+实参个数
            //   选第一个注册条目（仍是 string 重载，throws=true）⇒ 这里把 throws 检查推迟到实参
            //   推断之后做，避免把数值转换误报为「cannot call throwing function」。
            const bool numericConvArity = (fn->name == "int" || fn->name == "float")
                && e.args.size() == 1 && e.args[0];
            if (!numericConvArity)
                checkThrowsContext(e, callee->name, fn->throws);
            // #1（决策 A）：some(record) 的 record 实参需期望类型才能解析。从 some()
            // 的 expected（OptionalSemType / GenericSemType{Optional}）提取元素类型
            // 传为期望，否则匿名 record 无上下文报错（let o: Optional<Point> =
            // some({..}) 场景）。非 some 函数保持无期望推断。
            // #6：some([record, record]) 的 ListExpr 实参同样需要——元素类型
            // （ListSemType，经 elemTypeOf 从 Optional 元素提取）传为列表期望，
            // inferListExpr 再逐元素下钻，否则列表元素 record 无上下文退化为
            // designated init。
            // Phase 2-③ 根因 B：嵌套 some(some(record)) / some(none()) 的实参是
            // CallExpr（callee 为 some/none）——同样需从 expected 提取 elemExpected
            // 传给内层：内层 some 自底向上再提取元素类型、内层 none() 从 elemExpected
            // 反推元素类型，否则内层 record 无上下文报 cannot infer、none() 元素类型
            // 不可反推（Optional<Optional<Point>> = some(some({..})) 场景）。
            const SemType* elemExpected = nullptr;
            std::unique_ptr<SemType> elemOwned;  // 保活 elemTypeOf 返回的临时对象
            bool someArgNeedsExpected = fn->name == "some" && e.args.size() == 1 && e.args[0];
            if (someArgNeedsExpected) {
                const ASTNode* arg0 = e.args[0].get();
                bool argSimple = dynamic_cast<const RecordExpr*>(arg0)
                    || dynamic_cast<const ListExpr*>(arg0);
                if (!argSimple) {
                    if (auto* call = dynamic_cast<const CallExpr*>(arg0)) {
                        auto* cid = dynamic_cast<const Identifier*>(call->callee.get());
                        argSimple = cid && (cid->name == "some" || cid->name == "none");
                    }
                }
                if (argSimple) {
                    if (auto* oe = dynamic_cast<const OptionalSemType*>(expected))
                        elemExpected = oe->elementType.get();
                    else if (auto* g = dynamic_cast<const GenericSemType*>(expected);
                             g && g->name == "Optional") {
                        elemOwned = elemTypeOf(expected);
                        if (!dynamic_cast<const ErrorSemType*>(elemOwned.get()))
                            elemExpected = elemOwned.get();
                    }
                }
            }
            // 与 inferMethodCall 对齐：推断参数类型（CodeGen GcRootHandle 依赖 inferredType）
            for (auto& arg : e.args) if (arg) (void)inferExpr(*arg, elemExpected);
            // FC4-7b（N-16）：数值转换重载判定 —— int(float) / float(int) 不 throws；
            //   字符串解析重载保持既有 throws 语义（见 builtins/builtin.aurai）。
            bool numericConversion = false;
            if (numericConvArity && e.args[0]->inferredType) {
                if (auto* p = dynamic_cast<const PrimSemType*>(e.args[0]->inferredType)) {
                    numericConversion = (fn->name == "int" && p->kind == PrimSemType::Float)
                                     || (fn->name == "float" && p->kind == PrimSemType::Int);
                }
            }
            if (numericConvArity)
                checkThrowsContext(e, callee->name, numericConversion ? false : fn->throws);
            // ============================================================
            // bug-119（B2）：`str(x)` 实参白名单校验（否则静默输出 `true`）
            // ------------------------------------------------------------
            // 前提（实测，勿改）：
            //   · `str` 在 `builtins/builtin.aurai:18-21` 声明为 **4 个重载**
            //     （int/float/bool/string，均 `...` C++ 桥接）；同名 `define` 只保留第一个
            //     ⇒ `symtab_.lookup("str")` **查不到**，调用点走本 BuiltinRegistry 分支，
            //     `findFunction("str", 1)` 命中第一个重载 `str(x: int)`；
            //   · 本分支**原本完全不做实参类型检查**（只推断实参 + 返回类型）⇒
            //     `str([1,2,3])` / `str(record)` / `str(Optional<T>)` 全部零诊断通过，
            //     CodeGen 生成 `aura_rt::string_of(ptr)`，g++ 经 `GcObject* → bool`
            //     隐式转换命中 `string_of(bool)` ⇒ **静默得到 "true"**。
            // 判据：可字符串化 = 标量（int/float/bool）/ `string` / **实现 `Stringer` 的
            //   record**（CodeGen 已有 to_string 分派；实测 `str(P impl Stringer)` 输出
            //   正确，不走 string_of）/**enum 值**。ErrorSemType 放行（已有诊断不叠加）。
            // 注意：不放行 接口视图 / Optional / 容器 / 函数值 / `Any` —— 它们
            //   同样会落到 `string_of(bool)`。匿名 record（canonicalName 空）无法查 impl
            //   ⇒ 拒绝（用户可先绑定到有 impl 的具体 record 变量）。
            // 批 F（F6 / CT_R3 §9.12）：enum 放行 —— CodeGen 走内建分支生成裸变体名
            //   （`str(Color.Red)` ⇒ `"Red"`，与 match 裸名规则一致；形态 1/2 同款），
            //   不依赖用户 `impl Stringer`（E5 已把 enum impl 限制为仅内置 Stringer 可声明）。
            // ============================================================
            if (fn->name == "str" && e.args.size() == 1 && e.args[0]
                && e.args[0]->inferredType) {
                const SemType* argT = e.args[0]->inferredType;
                auto stringifiable = [this](const SemType* t) -> bool {
                    if (!t) return true;                                   // 防御：无类型信息
                    if (dynamic_cast<const ErrorSemType*>(t)) return true; // 已有诊断不叠加
                    if (auto* p = dynamic_cast<const PrimSemType*>(t)) {
                        switch (p->kind) {
                            case PrimSemType::Int:
                            case PrimSemType::Float:
                            case PrimSemType::Bool:
                            case PrimSemType::String: return true;
                        }
                        return false;
                    }
                    // 未绑定的泛型形参（泛型函数/方法体内的 `self.v` 类型 T）：实例化后
                    // 才知具体类型 ⇒ 放行（宁漏勿误；实测 test_codegen_coro 的
                    // `fun (self Box<T>) runGen(io: Io) { io.println(str(self.v)) }` 必须绿）。
                    // 已物化泛型（resolvedName 非空，如 `Optional<int>`）不放行。
                    if (auto* g = dynamic_cast<const GenericSemType*>(t))
                        return g->resolvedName.empty();
                    // 批 F（F6）：enum（形态 1/2）⇒ CodeGen 内建裸变体名分支
                    if (dynamic_cast<const EnumSemType*>(t)) return true;
                    // FC4-5（N-32）：联合类型（`str(id(u))`，u: int | string）——全部变体为
                    //   标量/string 时走 CodeGen 的 Variant/ValueVariant 运行期分派串化。
                    if (auto* u = dynamic_cast<const UnionSemType*>(t)) {
                        if (u->variants.empty()) return false;
                        for (const auto& v : u->variants)
                            if (!v || !dynamic_cast<const PrimSemType*>(v.get())) return false;
                        return true;
                    }
                    if (auto* r = dynamic_cast<const RecordSemType*>(t))
                        return !r->canonicalName.empty()
                            && hasIface(r->canonicalName, "Stringer");
                    return false;
                };
                if (!stringifiable(argT)) {
                    error(*e.args[0],
                          "'str' expects a scalar, 'string', or a type implementing "
                          "'Stringer' (got '" + argT->toString() + "')");
                }
            }
            // ============================================================
            // 批 B（B2，2026-12-14）+ FC4-7b（N-16）：`int()` / `float()` 实参白名单。
            // ------------------------------------------------------------
            // 此前本分支对内置函数**零实参类型校验** ⇒ `int(42)` 零诊断通过，
            // CodeGen 发 `aura_rt::string_to_int(42, 10)` ⇒ **g++ 坏 C++**
            // （不是运行期错）：`invalid conversion from 'int' to 'GcString*'`。
            // 形参（builtins/builtin.aurai）：
            //   int(s: string, base: int = 10) throws -> int
            //   float(s: string) throws -> float
            //   int(x: float) -> int / float(x: int) -> float      （FC4-7b 数值转换重载）
            // 放行清单（与 str 校验同口径，防误伤泛型体）：
            //   · ErrorSemType —— 已有诊断不叠加
            //   · 无 inferredType —— 防御（推断失败不级联）
            //   · 未绑定 GenericSemType{resolvedName=""} —— 泛型体内的 T 实例化后才知
            //   · int(float) / float(int)：仅单参形态（args.size()==1；带 base 的 int
            //     只能接字符串）；CodeGen 侧按同一实参类型分派生成 static_cast
            // `int(s, base)` 的 **base 位（args[1]）不查**：那是进制，不是被转换值。
            // ============================================================
            if ((fn->name == "int" || fn->name == "float") && !e.args.empty() && e.args[0]
                && e.args[0]->inferredType) {
                const SemType* argT = e.args[0]->inferredType;
                bool accepts = false;
                if (dynamic_cast<const ErrorSemType*>(argT)) {
                    accepts = true;
                } else if (auto* p = dynamic_cast<const PrimSemType*>(argT)) {
                    const bool numericArg =
                        e.args.size() == 1
                        && ((fn->name == "int" && p->kind == PrimSemType::Float)
                            || (fn->name == "float" && p->kind == PrimSemType::Int));
                    accepts = (p->kind == PrimSemType::String) || numericArg;
                } else if (auto* g = dynamic_cast<const GenericSemType*>(argT)) {
                    accepts = g->resolvedName.empty();
                }
                if (!accepts) {
                    error(*e.args[0],
                          "'" + fn->name + "' expects a 'string'"
                              + (fn->name == "int" ? " or 'float'" : " or 'int'")
                              + " argument (got '" + argT->toString() + "')");
                }
            }
            // some(v)/none()：Optional 构造（T 从实参 / 未知，返回 Optional）
            if (fn->name == "some") {
                auto ot = OptionalSemType::make(
                    e.args.empty() || !e.args[0] || !e.args[0]->inferredType
                        ? ErrorSemType::make() : e.args[0]->inferredType->clone());
                typeStore_.push_back(std::move(ot));
                return typeStore_.back()->clone();
            }
            if (fn->name == "none") {
                // none()：元素类型可从期望 Optional 反推（如 let x: Optional<int> = none()）；
                // 无期望 → Optional<error>，交由 let/const/return/赋值提交点拦截
                const SemType* elemTy = nullptr;
                std::unique_ptr<SemType> genericElem;  // 保活 elemTypeOf 返回的临时对象
                if (auto* oe = dynamic_cast<const OptionalSemType*>(expected))
                    elemTy = oe->elementType.get();
                else if (auto* g = dynamic_cast<const GenericSemType*>(expected)) {
                    // `-> Optional<int>` 等注解物化为 GenericSemType{name="Optional",
                    // resolvedName="aura_rt::Optional<int32_t>"}：经 elemTypeOf 从
                    // resolvedName 提取 `<...>` 内元素类型，避免 containsErrorElement 误报
                    if (g->name == "Optional") {
                        genericElem = elemTypeOf(expected);
                        if (!dynamic_cast<const ErrorSemType*>(genericElem.get()))
                            elemTy = genericElem.get();
                    }
                }
                // `T | None` 联合期望：none() 代表联合的 None 值，返回 NoneSemType
                // （不再生成 Optional<error> 泄漏）。isAssignable(Union, None) 由联合的
                // None 变体（u4 等）或 Optional 变体（u63: int | Optional<string>）判定；
                // 联合不含 None/Optional 变体（如 int|string）时由 isAssignable 报类型不匹配。
                if (dynamic_cast<const UnionSemType*>(expected))
                    return NoneSemType::make();
                auto ot = OptionalSemType::make(
                    elemTy ? elemTy->clone() : ErrorSemType::make());
                typeStore_.push_back(std::move(ot));
                return typeStore_.back()->clone();
            }
            return semTypeFromBuiltinReturn(fn->returns);
        }
        error(*e.callee, "undefined identifier '" + callee->name + "'");
        return ErrorSemType::make();
    }
    // 泛型变量映射表：形参中的泛型名 → 实参的具体类型
    std::map<std::string, std::unique_ptr<SemType>> genericMap;
    // 函数、方法、函数类型变量（let 绑定闭包）、函数类型参数
    if (sym->kind == SymKind::Function || sym->kind == SymKind::Method) {
        checkThrowsContext(e, callee->name, sym->throws);
        std::vector<const SemType*> formalTypes;
        for (auto& p : sym->params) formalTypes.push_back(p.type.get());
        size_t dc = 0;
        for (auto it = sym->params.rbegin(); it != sym->params.rend() && it->hasDefault; ++it) ++dc;
        // feature-21 Phase 3（L1）：调用位显式类型实参 `f<int>(...)` —— 先于 checkCallArgs
        // 按 sym->typeParams 位置绑定 genericMap（与构造器分支同款：使形参含 T 时 phase 2
        // 能用精确期望反推、返回类型能代换）。数量不符直接报错。
        // 旧式无显式 `<...>` 调用：e.typeArgs 为空 ⇒ 走原有推断，零行为变化。
        if (!e.typeArgs.empty()) {
            if (e.typeArgs.size() != sym->typeParams.size()) {
                error(*e.callee, "generic function '" + callee->name + "' expects "
                      + std::to_string(sym->typeParams.size()) + " type argument(s), got "
                      + std::to_string(e.typeArgs.size()));
            } else {
                for (size_t k = 0; k < e.typeArgs.size(); ++k) {
                    if (!e.typeArgs[k]) continue;
                    genericMap[sym->typeParams[k]] = resolveType(*e.typeArgs[k]);
                }
            }
        }
        checkCallArgs(e, callee->name, "function", formalTypes, e.args, genericMap, dc,
                      sym->where, sym->originModule);
        auto result = sym->type ? sym->type->clone() : ErrorSemType::make();
        auto applied = applyGenericMap(std::move(result), genericMap);
        // G4 修复 2：对列表实参的 inferredType 用 genericMap 代换（与返回类型同机制）。
        // 泛型闭包列表实参（compose([fun(int)->int..])）的 T 需从元素类型绑定到调用；
        // inferListExpr 已按首元素具体化后通常无未绑定残留，此代换为防御性兜底——
        // 元素类型仍含裸泛型变量且 genericMap 可代换时具体化，保证 CodeGen 拿到的
        // 实参 inferredType 不含未绑定 T（T10 已证可行）。
        for (auto& arg : e.args) {
            if (!arg) continue;
            auto* le = dynamic_cast<const ListExpr*>(arg.get());
            if (!le || !le->inferredType) continue;
            auto* lst = dynamic_cast<const ListSemType*>(le->inferredType);
            if (!lst || !lst->elementType) continue;
            if (!containsUnboundGenericParam(lst->elementType.get())) continue;
            auto newElem = applyGenericMap(lst->elementType->clone(), genericMap);
            if (containsUnboundGenericParam(newElem.get())) continue;   // 仍无法代换 → 留给守卫报错
            auto newList = std::make_unique<ListSemType>();
            newList->elementType = std::move(newElem);
            typeStore_.push_back(std::move(newList));
            const_cast<ListExpr&>(*le).inferredType = typeStore_.back().get();
        }
        if (containsUnresolvedGeneric(applied.get())) {
            // G4 修正：返回类型含未绑定 T 时——
            //   ① T 在形参中（如 compose 的 [Transform<T>]），调用点应绑定而未能
            //      绑定（compose([])）→ 报错；
            //   ② 返回类型非函数类型（如 make_fs3() -> [Transform<T>] 列表），未绑定
            //      T 无法多态绑定 → 报错（防坏 C++ Array<std::function<T(T)>*>）；
            //   ③ 返回类型本身是泛型闭包（顶层 FuncSemType，T 仅在返回类型、不在
            //      形参，如 make_mapper() -> Mapper<T,U>，由闭包后续调用绑定，
            //      plan12 多态）→ 合法，不报错。
            bool isFnReturn = dynamic_cast<const FuncSemType*>(applied.get()) != nullptr;
            std::vector<std::string> formalG, appliedG;
            for (auto& ft : formalTypes) collectGenericNames(ft, formalG);
            collectGenericNames(applied.get(), appliedG);
            bool unboundFromFormal = false;
            for (auto& n : appliedG)
                if (std::find(formalG.begin(), formalG.end(), n) != formalG.end()) {
                    unboundFromFormal = true; break;
                }
            if (unboundFromFormal || !isFnReturn) {
                error(e, "cannot infer type parameter(s) in call to '" + callee->name
                      + "'; bind them via concrete arguments or explicit type arguments");
            }
        }
        attachWhere(applied, sym ? sym->where : nullptr);   // S4：闭包带出声明侧约束
        return applied;
    }
    // TypeAlias 有显式构造函数（fun (self T) T(...)）→ 作为构造函数调用
    // 用 ctorDeclared 判断（ctorParams 为空 = 无参构造函数，!empty() 会误判）
    if (sym->kind == SymKind::TypeAlias && sym->ctorDeclared) {
        std::vector<const SemType*> formalTypes;
        for (auto& p : sym->ctorParams) formalTypes.push_back(p.type.get());
        size_t dc = 0;
        for (auto it = sym->ctorParams.rbegin(); it != sym->ctorParams.rend() && it->hasDefault; ++it) ++dc;
        // N2：调用点显式类型实参 B<int>(...) —— 按 receiver 泛型形参位置绑定 genericMap
        // （先于 checkCallArgs，使形参含 T 时 phase 2 能用精确期望反推、返回类型能
        // 代换；显式实参与实参推导冲突时由 collectGenericMapping 报 conflicting）。
        // 数量不足（部分显式）时缺失泛型仍由实参推导；多余实参忽略。
        if (!e.typeArgs.empty()) {
            for (size_t k = 0; k < e.typeArgs.size() && k < sym->typeParams.size(); ++k) {
                if (!e.typeArgs[k]) continue;
                genericMap[sym->typeParams[k]] = resolveType(*e.typeArgs[k]);
            }
        }
        // feature-24 批 3（B13）：构造器自己的 where 优先（导入投影字段 ctorWhere）；
        //   缺省（本地无自己的 where / 导入构造器无 where）回退类型 where —— 旧行为保留。
        checkCallArgs(e, callee->name, "constructor", formalTypes, e.args, genericMap, dc,
                      sym->ctorWhere ? sym->ctorWhere : sym->where, sym->originModule);
        // 泛型 record 构造调用点 receiver 泛型 T 无法从形参推导时的干净报错。
        // 泛型 record B<T> 的 ctor 形参若不含 T（如 B(f: Transform<int>)），
        // collectMethodTParams 仍按 receiverTypeArgs 模板化 B_ctor → C++ 函数模板
        // 无法从形参/返回值推导 T，只能靠调用点期望类型（let b: B<int> = B(...)）
        // 或形参引用 T 提供；两者皆无（无标注且形参不含 T）→ 干净报错，避免
        // g++ couldn't deduce（坏 C++）。有标注（expected 非空，含 `B<T>` 泛型上下文
        // 由外层函数模板绑定）或形参含 T（t9b）均不触发。
        if (!sym->typeParams.empty() && !diag_.hasErrors() && !expected) {
            std::vector<std::string> unboundFromFormal;
            for (auto& tp : sym->typeParams)
                // 干净报错判定按「genericMap 实际绑定」而非「形参提及（formalG）」
                // （bug-19）：Union(T|int) 形参的变体泛型 T ∈ formalG（collectGenericNames
                // 递归收集）但 collectGenericMapping 无 Union 分支绑不上 → 旧判定放行
                // → 坏 C++。改为只要未被实参绑定即计入未绑定 → 报 cannot infer。
                // 纯 T 形参由 case 1 绑定、[T]/fun(T) 由 case 2/3 绑定、N2 显式实参
                // B<int>(...) 在上方预绑定 → 均不误报；零参外层泛型栈走下方逃生舱。
                if (genericMap.find(tp) == genericMap.end())
                    unboundFromFormal.push_back(tp);
            if (!unboundFromFormal.empty()) {
                // 零参构造 + receiver 泛型在当前函数/闭包泛型栈中（如泛型函数内
                // Box()，CodeGen 用 currentTParams_ 生成 Box_ctor<T>）→ 可推导，放行
                bool providedByOuterFn = !e.args.empty() ? false : true;
                if (providedByOuterFn) {
                    for (auto& tp : unboundFromFormal) {
                        bool inStack = false;
                        for (auto& layer : fnGenericStack_)
                            if (std::find(layer.begin(), layer.end(), tp) != layer.end()) {
                                inStack = true; break;
                            }
                        if (!inStack) { providedByOuterFn = false; break; }
                    }
                }
                if (!providedByOuterFn) {
                    std::string tps;
                    for (size_t i = 0; i < unboundFromFormal.size(); ++i) {
                        if (i > 0) tps += ", ";
                        tps += unboundFromFormal[i];
                    }
                    error(e, "cannot infer type parameter(s) '" + tps
                          + "' of constructor for record '" + callee->name
                          + "'; add a type annotation (e.g. let x: " + callee->name
                          + "<int> = " + callee->name + "(...)) or reference the type parameter(s) in constructor parameters");
                }
            }
        }
        // #50：标注形态 expected 反哺 genericMap——形参不含 receiver 泛型 T 时
        // checkCallArgs 无绑定、genericMap 空，但 let 标注 expected（Box<int32_t>
        // 实例化 RecordSemType）已给出泛型实参；反哺后 applyGenericMap 才能代换
        // 返回类型（否则 {val:<T>} 未代换 → StmtChecker L133 type mismatch）。
        // N2 显式实参（上方已绑）优先，此处仅补缺不覆写。
        if (expected && !sym->typeParams.empty() && !diag_.hasErrors()) {
            bool anyUnbound = false;
            for (auto& tp : sym->typeParams)
                if (genericMap.find(tp) == genericMap.end()) { anyUnbound = true; break; }
            if (anyUnbound) {
                // 三重守卫防误伤：expected 必须为本 record 实例化形态
                // （RecordSemType + canonicalName 含 '<' + lookup 基名 == callee 符号）
                if (auto* rec = dynamic_cast<const RecordSemType*>(expected)) {
                    // feature-24 批 3.5（裁定 ②）：本地符号查表 / 导入别名与非别名 canonicalName
                    //   形态统一由 expectedIsCtorRecordInstance 判定。
                    if (expectedIsCtorRecordInstance(*rec, *sym)) {
                        auto typeArgs = extractTypeArgsFromCanonicalName(rec->canonicalName);
                        for (size_t k = 0; k < sym->typeParams.size() && k < typeArgs.size(); ++k) {
                            if (!typeArgs[k]) continue;
                            if (dynamic_cast<const ErrorSemType*>(typeArgs[k].get())) continue;
                            if (genericMap.find(sym->typeParams[k]) == genericMap.end())
                                genericMap[sym->typeParams[k]] = typeArgs[k]->clone();
                        }
                    }
                }
            }
        }
        // 与 Function 分支对称：构造调用点用 checkCallArgs 填充的 genericMap 代换返回
        // 类型（泛型 ctor 形参含 T 时 T→int），否则标注 let 的返回类型字段仍含未绑定 T
        // → Sema 误报 cannot assign。非泛型 record 与形参不含 T 的泛型 ctor（genericMap
        // 空）不受影响。
        auto result = sym->type ? sym->type->clone() : ErrorSemType::make();
        auto applied = applyGenericMap(std::move(result), genericMap);
        // feature-24 批 3.5（裁定 ②，根因修复）：泛型 record 构造器返回类型的 canonicalName
        //   从未带模板实参（`Box` / `lib::Box`）——本地标注遮住（decl.type）、本地无标注靠
        //   CodeGen `auto` 兜底（typeAliasTemplateParams_ 含本地 Box）；导入无标注/别名就走
        //   `recordCppName(canonicalName)+"*"` ⇒ `aura_mod_lib::Box*` 缺模板实参（坏 C++）。
        //   ⇒ 物化为 `Box<int32_t>` / `lib::Box<int32_t>`（非别名导入同修）。
        applied = materializeCtorRecordType(*applied, sym->typeParams, genericMap);
        attachWhere(applied, sym ? sym->where : nullptr);   // S4：构造器闭包约束
        return applied;
    }
    // Variable / Parameter 但类型是函数类型 → 可作为函数调用
    if (sym->kind == SymKind::Variable || sym->kind == SymKind::Parameter) {
        // feature-06（阶段 C）：Callable 变量调用（c(1)）——三态派生 + 期望回流。
        // callee->inferredType 挂 CallableSemType（CodeGen erased 调用信号/拆箱依据）
        if (auto* cs = dynamic_cast<const CallableSemType*>(sym->type.get())) {
            typeStore_.push_back(sym->type->clone());
            const_cast<Identifier&>(*callee).inferredType = typeStore_.back().get();
            return inferCallableCall(e, *cs, expected, callee->name);
        }
        // C4d：functor record 变量调用（a(5) → invoke 方法降级；inferredType 供 CodeGen）
        if (auto* rs = dynamic_cast<const RecordSemType*>(sym->type.get())) {
            if (findRecordMethod(rs->canonicalName, "invoke")) {
                typeStore_.push_back(sym->type->clone());
                const_cast<Identifier&>(*callee).inferredType = typeStore_.back().get();
                return inferFunctorCall(e, *rs, callee->name);
            }
        }
        if (auto* fst = dynamic_cast<const FuncSemType*>(sym->type.get())) {
            checkThrowsContext(e, callee->name, fst->throws);
            std::vector<const SemType*> formalTypes;
            for (auto& pt : fst->paramTypes) formalTypes.push_back(pt.get());
            // feature-21 Phase 7（S4 / R-S4-4）：B″ 的**真实消费端**在此——变量类型是带
            // where 的 FuncSemType（`Callable` 标注形态会被 callableOriginsFromType 按
            // 「含未绑定泛型」剔除，进不到 inferCallableCall）。
            checkCallArgs(e, callee->name, "function", formalTypes, e.args, genericMap, 0,
                          sym->where ? sym->where : fst->where);
            auto result = fst->returnType ? fst->returnType->clone() : NoneSemType::make();
            auto applied = applyGenericMap(std::move(result), genericMap);
            if (containsUnresolvedGeneric(applied.get())) {
                // G4 修正：同 Function 分支——未绑定 T 仅在返回类型且返回类型是泛型
                // 闭包（顶层 FuncSemType）时合法；T 在形参中却未绑定 / 返回类型非
                // 函数类型时才报错。
                bool isFnReturn = dynamic_cast<const FuncSemType*>(applied.get()) != nullptr;
                std::vector<std::string> formalG, appliedG;
                for (auto& ft : formalTypes) collectGenericNames(ft, formalG);
                collectGenericNames(applied.get(), appliedG);
                bool unboundFromFormal = false;
                for (auto& n : appliedG)
                    if (std::find(formalG.begin(), formalG.end(), n) != formalG.end()) {
                        unboundFromFormal = true; break;
                    }
                if (unboundFromFormal || !isFnReturn) {
                    error(e, "cannot infer type parameter(s) in call to '" + callee->name
                          + "'; bind them via concrete arguments or explicit type arguments");
                }
            }
            return applied;
        }
    }

    error(*e.callee, "undefined function '" + callee->name + "'");
    return ErrorSemType::make();
}

std::unique_ptr<SemType> SemAnalyzer::inferCallableCall(
    const CallExpr& e, const CallableSemType& cs,
    const SemType* expected, const std::string& calleeName) {
    // erased（无溯源）：期望回流（动态性封闭在单次调用内——运行时 adapt 校验兜底）
    if (cs.erased()) {
        if (!expected) {
            // feature-21 P8 收口（s6-fix3 T2/T3）：多态函数值存入 `Callable` 已在**声明点**
            // 报编译期错误（rejectPolymorphicCallableInit）⇒ 该变量符号退化为 erased，
            // 此处的「无法推断 erased 调用结果」只是级联噪音（实测 W15b 变 2 条错误，
            // 破坏「恰好 1 条」契约）。沿用本仓全局惯例「已有诊断时不叠加」：
            // 仅在没有前置错误时报本诊断（无前置错误时它是用户唯一提示，照旧报）。
            if (!diag_.hasErrors()) {
                error(e, "cannot infer result of erased 'Callable' call; "
                         "annotate the variable or use a 'fun(A)->R' signature");
            }
            return ErrorSemType::make();
        }
        // 实参类型推断（CodeGen GcRootHandle/CallArg 打包依赖 inferredType）
        for (auto& arg : e.args) if (arg) (void)inferExpr(*arg);
        return expected->clone();
    }
    if (cs.origins.size() == 1) {
        // 单一签名：完全静态（参数逐个检查——checkCallArgs 复用）
        const FuncSemType& sig = *cs.origins[0];
        checkThrowsContext(e, calleeName, sig.throws);
        std::vector<const SemType*> formalTypes;
        for (auto& pt : sig.paramTypes) formalTypes.push_back(pt.get());
        std::map<std::string, std::unique_ptr<SemType>> genericMap;
        // R-S4-1：该作用域没有 symWhere ⇒ checkCallArgs 保持传 nullptr，where 在下方
        // 手动求值（避免 checkCallArgs 内部 + 此处各求一次导致重复报错）。
        checkCallArgs(e, calleeName, "callable", formalTypes, e.args, genericMap, 0, nullptr);
        // feature-21 Phase 7（S4）：闭包调用点的隐式约束。
        // R-S4-1：checkCallArgs 保持传 nullptr（它内部已会 evaluateWhere，传 sig.where 会求值
        //         两次 → 重复报错）；此处手动求值，genericMap 已由上面的调用填充。
        // R-S4-2：checkCallArgs 报错时 genericMap 可能不完整 → 不再求值（避免级联误报，
        //         与 checkCallArgs 内 `diag_.hasErrors()` 同口径）。
        if (!diag_.hasErrors() && sig.where) evaluateWhere(*sig.where, genericMap, e);
        // s6-fix2：返回类型必须用 genericMap 实例化（T/U → 实参推断出的具体类型）——
        // 否则 `c(xs, f)` 的 `[U]` 原样泄漏到 CodeGen：mapSemType 对裸泛型产出
        // `aura_rt::Array<auto>*` / `CallableObj<auto, ...>` ⇒ 坏 C++（实测 p_pos 探针）。
        // 与 imported 函数调用点（`applyGenericMap(result, genericMap)`）同口径。
        auto result = sig.returnType ? sig.returnType->clone() : NoneSemType::make();
        return applyGenericMap(std::move(result), genericMap);
    }
    // union：实参须与某签名兼容（编译期），返回类型并集去重
    for (auto& arg : e.args) if (arg) (void)inferExpr(*arg);
    std::vector<std::unique_ptr<SemType>> rets;
    bool anyOk = false;
    bool whereRejected = false;   // 曾有「实参兼容但 where 不满足」的候选（供报错文案区分）
    std::string cands;
    for (size_t k = 0; k < cs.origins.size(); ++k) {
        auto& os = cs.origins[k];
        if (!os) continue;
        if (k > 0) cands += " | ";
        cands += os->toString();
        const FuncSemType& sig = *os;
        if (e.args.size() != sig.paramTypes.size()) continue;
        bool ok = true;
        for (size_t i = 0; i < e.args.size() && ok; ++i) {
            // record 字面量实参需带期望反推（无精确签名上下文）→ 不参与静态匹配
            if (!e.args[i] || !e.args[i]->inferredType || isRecordLiteralArg(*e.args[i])) {
                ok = false; break;
            }
            if (!isAssignable(*sig.paramTypes[i], *e.args[i]->inferredType)) ok = false;
        }
        if (!ok) continue;
        // ============================================================
        // 批 8 T3（L2）：多签名 `Callable` 的 `Any` 形参 ⇒ **调用点**诊断。
        //   背景：批 5（bug-172）给 genErasedInvoke 加了 `calleeSig`，让「形参是 Any」的
        //   实参按**形参**类型打包（先装箱成 Any 值）；但 4 处调用点都有
        //   `origins.size() == 1` 守卫（ExprAccess.cpp / ExprCall.cpp / StmtLet.cpp ×2）
        //   ⇒ 多签名不传签名 ⇒ 实参退回按**自身**类型打包。若被调 origin 的某个形参是
        //   动态 `Any`，实参打包出的 CallArg 标签就是具体类型（如 int），运行期 adapt
        //   校验必然失配：
        //     `callable expects (...Any...), got mismatched arguments`
        //   ⇒ 在调用点静态拦截，别把它留给运行期。
        //
        //   ⚠️ 判据**必须收窄到调用点**：只判「本实参列表匹配成功的那个 origin」。
        //      按「任一 origin 含 Any」统一报会误伤——同一个 `Callable` 在**另一处**
        //      用别的实参调用（匹配的是无形参 Any 的 origin）是完全合法的。
        //   ⚠️ 实参本身就是**动态 Any 值**时不报：按自身类型打包出的标签就是 Any，能匹配上
        //      （这正是「按自身类型打包」在多签名下唯一还工作的形态）。
        //   ⚠️ 单签名路径（上面 origins.size()==1 分支）不受影响：它传了 calleeSig，
        //      装/拆箱由 genErasedInvoke 按形参类型正确完成。
        // ============================================================
        for (size_t i = 0; i < sig.paramTypes.size() && i < e.args.size(); ++i) {
            const auto* pa = dynamic_cast<const AnySemType*>(sig.paramTypes[i].get());
            if (!pa || pa->inner) continue;   // 非 Any / Any{inner} （后者 C++ 侧就是 inner，不需装箱）
            const SemType* at = e.args[i] ? e.args[i]->inferredType : nullptr;
            const auto* aa = dynamic_cast<const AnySemType*>(at);
            if (aa && !aa->inner) continue;   // 实参已是动态 Any ⇒ 打包标签即 Any
            error(e, "ambiguous callable with 'Any' parameters; narrow the callable explicitly "
                     "(variant '" + sig.toString() + "' takes 'Any' at argument "
                     + std::to_string(i + 1) + ", which cannot be packed for a multi-signature call)");
            return ErrorSemType::make();
        }
        // feature-21 P8 阶段 6 补批（B4/F27）：多签名候选必须逐个绑定 genericMap 并判定
        // `sig.where`。`isAssignable` 对未绑定泛型形参是宽容的（具体类型 → T 放行），
        // 只做实参检查会让约束**静默放行**。绑定口径直接复用 checkCallArgs 的
        // collectGenericMapping（同一套，不另写）；`evaluateWhere(..., quiet=true)` 失败
        // 只排除该候选、不产生诊断。
        // s6-fix3（P8 收口，方案 B）保留本判定：对无 where 的签名是 no-op；
        // **Callable 场景已无法构造带 where 的 origin**（`let c: Callable = make_mapper()`
        // 被 rejectPolymorphicCallableInit 编译期拒绝）⇒ 此判定为将来「多态擦除」预留。
        std::map<std::string, std::unique_ptr<SemType>> gmap;
        bool conflict = false;
        for (size_t i = 0; i < sig.paramTypes.size(); ++i) {
            if (!sig.paramTypes[i] || !e.args[i] || !e.args[i]->inferredType) continue;
            collectGenericMapping(*sig.paramTypes[i], *e.args[i]->inferredType, gmap, conflict);
        }
        if (conflict) continue;   // 同一泛型参数被绑定为不同类型 ⇒ 该候选不成立
        if (sig.where && !evaluateWhere(*sig.where, gmap, e, /*quiet=*/true)) {
            whereRejected = true;
            continue;
        }
        anyOk = true;
        if (sig.returnType) {
            // s6-fix2：多签名候选的返回类型同样用该候选的 gmap 实例化（与单签名分支
            // 同口径）——未实例化的 `[U]` 会让 CodeGen 生成 `aura_rt::Array<auto>*`。
            auto inst = applyGenericMap(sig.returnType->clone(), gmap);
            bool dup = false;
            for (auto& r : rets)
                if (r && r->equals(*inst)) { dup = true; break; }
            if (!dup) rets.push_back(std::move(inst));
        }
    }
    if (!anyOk) {
        if (whereRejected) {
            error(e, "callable holds one of [" + cands
                     + "]; no variant satisfies its 'where' constraints for the given arguments");
        } else {
            error(e, "callable holds one of [" + cands
                     + "]; no variant accepts the given arguments");
        }
        return ErrorSemType::make();
    }
    if (rets.empty()) return NoneSemType::make();
    if (rets.size() == 1) return std::move(rets[0]);
    // 多返回类型无法静态拆箱（erased 边界运行时只返回单一 CallArg）
    error(e, "callable union call may return multiple distinct types; "
             "narrow to a single 'fun(A)->R' signature");
    return ErrorSemType::make();
}

std::unique_ptr<SemType> SemAnalyzer::inferFunctorCall(
    const CallExpr& e, const RecordSemType& rec, const std::string& calleeName) {
    auto* m = findRecordMethod(rec.canonicalName, "invoke");
    if (!m) {
        error(e, "record type '" + rec.toString() + "' has no callable 'invoke' method");
        return ErrorSemType::make();
    }
    checkThrowsContext(e, calleeName, m->throws);
    std::vector<const SemType*> formalTypes;
    for (auto& pt : m->paramTypes) formalTypes.push_back(pt.get());
    std::map<std::string, std::unique_ptr<SemType>> genericMap;
    checkCallArgs(e, calleeName, "function", formalTypes, e.args, genericMap, 0, m->where);
    auto result = m->returnType ? m->returnType->clone() : NoneSemType::make();
    // 泛型 record 实例（canonicalName 含 '<'）：返回类型中 receiver 泛型实参代换
    //（对齐 inferMethodCall record 分支 L595-599）
    auto lt = rec.canonicalName.find('<');
    if (lt != std::string::npos) {
        auto recTypeArgs = extractTypeArgsFromCanonicalName(rec.canonicalName);
        // A8：本地/别名/`lib::Stack` 写法统一经身份键取 receiver 泛型形参表
        const std::vector<std::string> recTypeParams = receiverTypeParamsOf(rec.canonicalName);
        for (size_t k = 0; k < recTypeParams.size() && k < recTypeArgs.size(); ++k)
            if (recTypeArgs[k])
                result = substitute(*result, recTypeParams[k], *recTypeArgs[k]);
    }
    attachWhere(result, m->where);   // S4：functor 调用点的隐式约束（R-S4-3）
    return result;
}

std::unique_ptr<SemType> SemAnalyzer::inferMethodCall(const MethodCallExpr& e,
                                                      const SemType* expected) {
    // Phase A: import 命名空间调用（如 math.Point(3, 4), math.zip(1, "x")）
    if (auto* id = dynamic_cast<const Identifier*>(e.object.get())) {
        auto* objSym = symtab_.lookup(id->name);
        if (objSym && !objSym->belongsToModule.empty()) {
            auto* imported = symtab_.lookupGlobal(id->name + "." + e.method);
            if (imported && (imported->kind == SymKind::Function || imported->kind == SymKind::TypeAlias)) {
                // 类型构造函数调用 → 返回该类型
                if (imported->kind == SymKind::TypeAlias) {
                    // feature-24 批 3.5（裁定 ②）：非构造器 TypeAlias 命名空间调用保持旧行为；
                    //   构造器（ctorDeclared）照抄本地构造器分支完整流程（实参校验 / genericMap /
                    //   显式类型实参 / expected 反哺 / 未绑定干净报错 / 返回类型代换 + canonicalName
                    //   物化）——修 `lib.Box(7)` 别名命名空间泛型构造器。
                    if (!imported->ctorDeclared)
                        return imported->type ? imported->type->clone() : ErrorSemType::make();
                    const std::string ctorName = e.method;
                    std::vector<const SemType*> formalTypes;
                    for (auto& p : imported->ctorParams) formalTypes.push_back(p.type.get());
                    size_t dc = 0;
                    for (auto it = imported->ctorParams.rbegin();
                         it != imported->ctorParams.rend() && it->hasDefault; ++it) ++dc;
                    std::map<std::string, std::unique_ptr<SemType>> genericMap;
                    // 注：MethodCallExpr 无边语法类型实参（`lib.Box<int>(7)` 当前语法不支持）；
                    //   显式类型实参仅 CallExpr 本地分支有（N2），此处与观测语法一致省略。
                    const WhereClause* ctorWhere = imported->ctorWhere
                        ? imported->ctorWhere : imported->where;
                    checkCallArgs(e, ctorName, "constructor", formalTypes, e.args,
                                  genericMap, dc, ctorWhere, imported->originModule);
                    // 未绑定泛型时与本地同款干净报错（不能留坏 C++）
                    if (!imported->typeParams.empty() && !diag_.hasErrors() && !expected) {
                        std::vector<std::string> unboundFromFormal;
                        for (auto& tp : imported->typeParams)
                            if (genericMap.find(tp) == genericMap.end())
                                unboundFromFormal.push_back(tp);
                        if (!unboundFromFormal.empty()) {
                            bool providedByOuterFn = !e.args.empty() ? false : true;
                            if (providedByOuterFn) {
                                for (auto& tp : unboundFromFormal) {
                                    bool inStack = false;
                                    for (auto& layer : fnGenericStack_)
                                        if (std::find(layer.begin(), layer.end(), tp) != layer.end()) {
                                            inStack = true; break;
                                        }
                                    if (!inStack) { providedByOuterFn = false; break; }
                                }
                            }
                            if (!providedByOuterFn) {
                                std::string tps;
                                for (size_t i = 0; i < unboundFromFormal.size(); ++i) {
                                    if (i > 0) tps += ", ";
                                    tps += unboundFromFormal[i];
                                }
                                error(e, "cannot infer type parameter(s) '" + tps
                                      + "' of constructor for record '" + ctorName
                                      + "'; add a type annotation (e.g. let x: " + ctorName
                                      + "<int> = " + ctorName + "(...)) or reference the type parameter(s) in constructor parameters");
                            }
                        }
                    }
                    // expected 反哺（标注为同一导入类型的实例化）：别名 canonicalName 是
                    //   `lib::Box<int>`、非别名是 `Box<int>` —— 与符号模板基名比较（不查符号表）
                    if (expected && !imported->typeParams.empty() && !diag_.hasErrors()) {
                        bool anyUnbound = false;
                        for (auto& tp : imported->typeParams)
                            if (genericMap.find(tp) == genericMap.end()) {
                                anyUnbound = true; break;
                            }
                        if (anyUnbound) {
                            if (auto* rec = dynamic_cast<const RecordSemType*>(expected)) {
                                if (expectedIsCtorRecordInstance(*rec, *imported)) {
                                    auto typeArgs = extractTypeArgsFromCanonicalName(rec->canonicalName);
                                    for (size_t k = 0; k < imported->typeParams.size()
                                                       && k < typeArgs.size(); ++k) {
                                        if (!typeArgs[k]) continue;
                                        if (dynamic_cast<const ErrorSemType*>(typeArgs[k].get())) continue;
                                        if (genericMap.find(imported->typeParams[k]) == genericMap.end())
                                            genericMap[imported->typeParams[k]] = typeArgs[k]->clone();
                                    }
                                }
                            }
                        }
                    }
                    // 返回类型来源与本地一致（sym->type clone）；物化 canonicalName（根因修复）
                    const SemType* tsrc = imported->type ? imported->type.get()
                                                         : imported->ctorReturnType.get();
                    auto result = tsrc ? tsrc->clone() : ErrorSemType::make();
                    auto applied = applyGenericMap(std::move(result), genericMap);
                    applied = materializeCtorRecordType(*applied, imported->typeParams, genericMap);
                    attachWhere(applied, ctorWhere);
                    return applied;
                }
                // 函数调用 — 复用 checkCallArgs 检查逻辑（泛型绑定：实参→形参映射用于实例化返回类型）
                checkThrowsContext(e, e.method, imported->throws);
                std::vector<const SemType*> formalTypes;
                for (auto& p : imported->params) formalTypes.push_back(p.type.get());
                std::map<std::string, std::unique_ptr<SemType>> genericMap;
                size_t dc = 0;
                for (auto it = imported->params.rbegin(); it != imported->params.rend() && it->hasDefault; ++it) ++dc;
                checkCallArgs(e, e.method, "function", formalTypes, e.args, genericMap, dc,
                              imported->where);
                auto result = imported->type ? imported->type->clone() : NoneSemType::make();
                auto applied = applyGenericMap(std::move(result), genericMap);
                // S4：跨模块函数返回闭包时带出 FuncExport.where（importFuncSymbol 已搬到
                // Symbol::where，此处只需挂到返回的 FuncSemType 上）
                attachWhere(applied, imported->where);
                return applied;
            }
            error(e, "module '" + id->name + "' has no exported symbol '" + e.method + "'");
            return ErrorSemType::make();
        }
    }

    // 内置模块函数调用（如 path.new(...), path.join(...)）
    // 这些函数的对象是内置模块名，不在符号表中，直接查 BuiltinRegistry。
    if (auto* id = dynamic_cast<const Identifier*>(e.object.get())) {
        // feature-13 C0-5 (2026-09-17): builtin import alias support.
        // `import path as p` records "p" -> "path"; translate the receiver
        // before the BuiltinRegistry lookup so `p.new(...)` hits "path.new".
        // Empty lookup (no aliased builtin import) keeps the raw name.
        std::string moduleName = id->name;
        bool isAliasedBuiltin = false;
        if (auto aliasIt = builtinModuleAliases_.find(id->name);
            aliasIt != builtinModuleAliases_.end()) {
            moduleName = aliasIt->second;
            isAliasedBuiltin = true;
        }
        std::string fqName = moduleName + "." + e.method;
        // bug-213：内置模块函数实参必须带**期望形参类型**推断并做实参类型校验
        //（与跨模块导入函数/用户函数的 checkCallArgs 同口径）。此前只
        // `inferExpr(*arg)` ⇒ `reflect.call("", "missing", [])` 的空列表推成
        // List<Error>、Sema 零诊断 ⇒ CodeGen 报 unresolved 'error_type'。
        //   重载感知（bug-162 方法面同型）：`path.join` 有 (Path,string)/(Path,Path)
        //   两个同实参数重载，findFunction 只返回注册序第一个 ⇒ 收集全部按实参数
        //   适配的候选、判「存在某候选全部实参可赋值」；期望类型取首个候选。
        std::vector<const BuiltinGlobalFn*> fnCands;
        for (auto* cand : BuiltinRegistry::get().listFunctions(fqName)) {
            if (!cand) continue;
            const int total = (int)cand->params.size();
            if ((int)e.args.size() >= total - cand->defaultCount
                && (int)e.args.size() <= total)
                fnCands.push_back(cand);
        }
        if (!fnCands.empty()) {
            checkThrowsContext(e, e.method, fnCands.front()->throws);
            // 形参 SemType 由注册的 typeName 解析（"string"/"[Any]"/"Path"…；
            // 解析不出的位为 nullptr ⇒ 该位跳过期望/校验，保持旧语义）
            std::vector<std::unique_ptr<SemType>> firstFormals;
            for (auto& p : fnCands.front()->params)
                firstFormals.push_back(semTypeFromBuiltinParam(p.typeName, nullptr));
            for (size_t ai = 0; ai < e.args.size(); ++ai) {
                if (!e.args[ai]) continue;
                const SemType* formal =
                    ai < firstFormals.size() ? firstFormals[ai].get() : nullptr;
                (void)inferExpr(*e.args[ai], formal);
            }
            // 校验：存在某候选使全部实参可赋值（predicate/文案与 checkCallArgs 同源）
            bool anyOk = false;
            bool haveBad = false;
            size_t badIdx = 0;
            std::string badExpected, badActual;
            for (auto* cand : fnCands) {
                bool allOk = true;
                size_t badHereIdx = 0;
                std::string badHereExpected, badHereActual;
                for (size_t ai = 0; ai < e.args.size() && allOk; ++ai) {
                    const ASTNode* argNode = e.args[ai].get();
                    if (!argNode || !argNode->inferredType) continue;   // 推断失败 ⇒ 已有诊断
                    if (ai >= cand->params.size()) continue;
                    auto formal = semTypeFromBuiltinParam(cand->params[ai].typeName, nullptr);
                    if (!formal) continue;                              // 形参不可解析 ⇒ 跳过
                    if (!isAssignable(*formal, *argNode->inferredType)) {
                        allOk = false;
                        badHereIdx = ai;
                        badHereExpected = formal->toString();
                        badHereActual = argNode->inferredType->toString();
                    }
                }
                if (allOk) { anyOk = true; break; }
                if (!haveBad && !badHereExpected.empty()) {
                    haveBad = true;
                    badIdx = badHereIdx;
                    badExpected = badHereExpected;
                    badActual = badHereActual;
                }
            }
            if (!anyOk && haveBad) {
                error(*e.args[badIdx], "argument type mismatch: expected '" +
                      badExpected + "', got '" + badActual + "'");
            }
            return semTypeFromBuiltinReturn(fnCands.front()->returns);
        }
        // feature-13 C0-5 (2026-09-17): the receiver was a recognised builtin
        // import alias but the module exposes no such symbol. Report it against
        // the module rather than falling through to the generic
        // "undefined identifier '<alias>'" - an unaliased call never produces
        // that error either, since the module name is not a symbol.
        if (isAliasedBuiltin) {
            error(e, "module '" + moduleName + "' has no exported symbol '"
                     + e.method + "'");
            return ErrorSemType::make();
        }
    }

    // Iterator.from(...) 静态调用：receiver 是内置类型名（非符号表条目）
    // 返回 Iterator<T>，T 从闭包返回类型 Optional<T> 提取
    if (auto* id = dynamic_cast<const Identifier*>(e.object.get())) {
        if (id->name == "Iterator" && e.method == "from") {
            for (auto& arg : e.args) if (arg) (void)inferExpr(*arg);
            if (!e.args.empty() && e.args[0] && e.args[0]->inferredType) {
                if (auto* ft = dynamic_cast<const FuncSemType*>(e.args[0]->inferredType)) {
                    // A2：返回类型 `-> Optional<string>` 显式注解物化为
                    // GenericSemType{name=="Optional"}（非 OptionalSemType，见
                    // DeclChecker materializeCanonicalName）；统一经 elemTypeOf 提取
                    // 已知元素。真未知（Optional<error>）→ 干净报错引导标注，
                    // 不再静默退 int32_t。
                    auto* retTy = ft->returnType.get();
                    bool retIsOptional = dynamic_cast<const OptionalSemType*>(retTy)
                        || (dynamic_cast<const GenericSemType*>(retTy)
                            && static_cast<const GenericSemType*>(retTy)->name == "Optional");
                    if (retIsOptional) {
                        auto elem = elemTypeOf(retTy);
                        if (dynamic_cast<const ErrorSemType*>(elem.get())) {
                            error(e, "cannot infer element type of closure return for "
                                     "'Iterator.from'; annotate the return type "
                                     "(e.g. fun () -> Optional<string>)");
                            return ErrorSemType::make();
                        }
                        auto g = std::make_unique<GenericSemType>();
                        g->name = "Iterator";
                        g->resolvedName = "aura_rt::Iterator<"
                            + semTypeToCppName(*elem) + ">";
                        typeStore_.push_back(std::move(g));
                        return typeStore_.back()->clone();
                    }
                }
            }
            auto g = std::make_unique<GenericSemType>();
            g->name = "Iterator";
            g->resolvedName = "aura_rt::Iterator<int32_t>";
            typeStore_.push_back(std::move(g));
            return typeStore_.back()->clone();
        }
    }

    // 尽力模式防御：`().foo()` 等 object 解析失败（parsePrimary 括号分支返回 null 后
    // parseCall 仍消费 `.` 构造 MethodCallExpr）→ 干净报错而非空指针崩溃
    if (!e.object) {
        error(e, "expected expression before method call");
        return ErrorSemType::make();
    }
    auto objType = inferExpr(*e.object);

    // P4：联合接收者动态分派——在变体集合上查找方法（至少一个变体支持 → 通过）
    // 返回类型合并：全部相同 → 单类型；否则 → UnionSemType（各返回类型并集）
    if (auto* u = dynamic_cast<const UnionSemType*>(objType.get())) {
        std::vector<std::unique_ptr<SemType>> retTypes;
        std::vector<bool> supported(u->variants.size(), false);
        for (size_t k = 0; k < u->variants.size(); ++k) {
            if (!u->variants[k]) continue;
            if (dynamic_cast<const NoneSemType*>(u->variants[k].get())) continue;  // None 无方法
            auto ret = inferMethodCallOnVariant(*u->variants[k], e);
            if (ret) { supported[k] = true; retTypes.push_back(std::move(ret)); }
        }
        bool any = false;
        for (bool s : supported) any = any || s;
        if (!any) {
            error(e, "no variant of union type '" + u->toString() +
                  "' supports method '" + e.method + "'");
            return ErrorSemType::make();
        }
        // 参数类型推断（CodeGen GcRootHandle 依赖 inferredType）
        for (auto& arg : e.args) if (arg) (void)inferExpr(*arg);
        if (retTypes.empty()) return ErrorSemType::make();
        // 合并返回类型
        bool allSame = true;
        for (size_t k = 1; k < retTypes.size(); ++k)
            if (!retTypes[k]->equals(*retTypes[0])) { allSame = false; break; }
        if (allSame) return retTypes[0]->clone();
        // 多返回类型 → UnionSemType 并集（去重）
        auto ures = std::make_unique<UnionSemType>();
        auto pushVariant = [&](std::unique_ptr<SemType>&& t) {
            for (auto& v : ures->variants)
                if (v && v->equals(*t)) return;
            ures->variants.push_back(std::move(t));
        };
        for (auto& t : retTypes) pushVariant(std::move(t));
        return ures;
    }

    // 接口类型 receiver（接口默认方法体内 self.method(...) 调用）：
    // 在接口方法集中查找，返回声明返回类型（参数逐个校验 v1 简化，由接口定义保证）
    if (auto* iface = dynamic_cast<const InterfaceSemType*>(objType.get())) {
        for (auto& m : iface->methods) {
            if (m.name == e.method) {
                checkThrowsContext(e, e.method, m.throws);
                // ============================================================
                // 批 E（E7，2026-12-15 / CT_R3 §8.12，Lead 裁定方案 ③(a)）：
                //   **接口方法含「自由泛型」时，不能在接口值上调用**。
                //   判据与 CodeGen `ifaceMethodHasFreeGeneric`（DeclGen.cpp:208-217）同源：
                //   收集方法签名（paramTypes + returnType）里的裸泛型名（`collectGenericNames`，
                //   自动跳过内置具体类型 Path/Io 等），减去接口 `typeParams`，剩下的即「自由
                //   泛型」（接口无此形参，C++ 视图里也无从表达）。
                //   病因：接口视图是 `{ Fn 指针…, self }` 值视图，Fn 签名固定，无法承载调用点
                //   才确定的 U（object-safety；CodeGen 在 `ifaceMethodHasFreeGeneric` 处跳过
                //   该方法的 Fn 字段/转发成员，DeclGen.cpp:309-310/323-324/802-806）。修前：
                //     · e7a `io.println(m.map(closure))` ⇒ 返回类型漏出裸 `<U>`，报
                //       `argument type mismatch: expected 'string', got '<U>'`（指不到病因）；
                //     · e7c `str(m.map(closure))` 反而 Sema 放行，漏到 g++
                //       `'struct Mapper' has no member named 'map'`。
                //   本诊断只拦「经接口值调用」这条修前必坏的路：
                //     · record 直调自由泛型方法（e7d / SemaFunType.GenericFunTypeParamIfaceMethod）
                //       不走本分支（record 分支有 genericMap 推断）⇒ 不受影响；
                //     · Stringer / Comparable 方法无自由泛型、泛型接口 `Cmp<T>` 的 T 在
                //       interface typeParams 内 ⇒ 不误伤；
                //     · 内置 `Iterator<T>` 是 GenericSemType 载体，不走本 InterfaceSemType 分支。
                // ============================================================
                {
                    std::vector<std::string> sigGen;
                    for (auto& pt : m.paramTypes) collectGenericNames(pt.get(), sigGen);
                    collectGenericNames(m.returnType.get(), sigGen);
                    // 批 11-FIX：接口名可能带模块前缀（非别名导入投影 `aura_mod_x.Shape`）⇒
                    // 泛型形参表走 ifaceTypeParamsOfName（符号表命不中时回退 summary）。
                    const std::vector<std::string> ifaceParamsFree = ifaceTypeParamsOfName(iface->name);
                    std::vector<std::string> freeGen;
                    for (const auto& g : sigGen) {
                        const bool inIfaceParams =
                            std::find(ifaceParamsFree.begin(), ifaceParamsFree.end(), g)
                                != ifaceParamsFree.end();
                        if (!inIfaceParams) freeGen.push_back(g);
                    }
                    if (!freeGen.empty()) {
                        std::string genList;
                        for (size_t gi = 0; gi < freeGen.size(); ++gi) {
                            if (gi) genList += ", ";
                            genList += "'" + freeGen[gi] + "'";
                        }
                        error(e, "cannot call interface method '" + m.name + "' with free "
                                 "type parameter " + genList + " on an interface value; "
                                 "declare the type parameter on the interface type instead, "
                                 "or call the method on a concrete value");
                        return ErrorSemType::make();
                    }
                }
                // #1（决策 A）：接口方法实参——record 字面量按形参类型带期望推断 +
                // canonicalName 传播（否则匿名 record 无上下文报错 / 退化为 designated init）
                for (size_t ai = 0; ai < e.args.size(); ++ai) {
                    if (!e.args[ai]) continue;
                    const SemType* formal = ai < m.paramTypes.size() ? m.paramTypes[ai].get() : nullptr;
                    // 泛型接口（Cmp<Point>）：方法形参是未绑定 T（resolvedName 空），须先用
                    // 接收者 typeArgs 代换（T→Point）得到具体形参。record 字面量分支用它作匿名
                    // record 的期望（否则 #1 决策 A 报 cannot infer），非 record 分支用它做
                    // isAssignable 校验（否则 a.cmp(5) 等任意类型实参仍被放行）——两分支共用。
                    std::unique_ptr<SemType> substituted;
                    const SemType* checkFormal = formal;
                    if (formal && !iface->typeArgs.empty()) {
                        // 批 11-FIX：接口名可能带模块前缀（非别名导入投影）⇒ 经 helper 取形参表
                        const std::vector<std::string> ifaceParamsSub = ifaceTypeParamsOfName(iface->name);
                        if (!ifaceParamsSub.empty()) {
                            substituted = formal->clone();
                            for (size_t k = 0; k < ifaceParamsSub.size()
                                 && k < iface->typeArgs.size(); ++k)
                                if (iface->typeArgs[k])
                                    substituted = substitute(*substituted,
                                                             ifaceParamsSub[k],
                                                             *iface->typeArgs[k]);
                            checkFormal = substituted.get();
                        }
                    }
                    if (formal && isRecordLiteralArg(*e.args[ai])) {
                        // 条目 B（problem.txt）：代换后形参不可承载 record（int / 接口视图 /
                        // None / 函数类型等）时，仍把该类型作期望传给 record 推断会"推断成功"
                        // 但 propagateCanonicalName 对 Prim 等不写 canonicalName →
                        // genRecordExpr 退化为 designated init 坏 C++。此时改用带期望推断 +
                        // isAssignable 校验（对齐下方非 record 分支）报干净 argument mismatch。
                        if (!canCarryRecordLiteral(*checkFormal)) {
                            auto argTy = inferExpr(*e.args[ai], checkFormal);
                            if (argTy && !isAssignable(*checkFormal, *argTy)) {
                                error(*e.args[ai], "argument type mismatch: expected '" +
                                      checkFormal->toString() + "', got '" + argTy->toString() + "'");
                            }
                            continue;
                        }
                        typeStore_.push_back(checkFormal->clone());
                        (void)inferExpr(*e.args[ai], typeStore_.back().get());
                        // inferExpr 内部会 push 结果使 typeStore_.back() 改变，propagate 前
                        // 重新保活形参类型（否则 canonicalName 写不进去 → 退化为 designated init）
                        typeStore_.push_back(checkFormal->clone());
                        propagateCanonicalName(*e.args[ai], typeStore_.back().get());
                    } else {
                        auto argTy = inferExpr(*e.args[ai], formal);
                        // Phase 1-④：接口方法非 record 字面量实参补 isAssignable 校验——视图调用
                        // 接口方法时实参可为任意类型（a.cmp(5) / a.cmp(b)），此前从不校验 → Sema
                        // 放行 + CodeGen 生成坏 C++。record 字面量实参保持现状不校验（匿名 record
                        // 需带期望推断 + canonicalName 传播，避免字段集误伤）。
                        if (checkFormal && argTy && !isAssignable(*checkFormal, *argTy)) {
                            error(*e.args[ai], "argument type mismatch: expected '" +
                                  checkFormal->toString() + "', got '" + argTy->toString() + "'");
                        }
                    }
                }
            if (!m.returnType) return NoneSemType::make();
            // 返回类型须用 receiver typeArgs 代换（与形参面 Phase 1-④ 对称）：泛型接口
            // Box<T> 方法返回 Optional<T> 时 T 须在调用点替换为实参（如 Point*），否则
            // 有标注 isAssignable 误报 / 无标注 CodeGen 泄漏 Optional<T>。
            auto retType = m.returnType->clone();
            if (!iface->typeArgs.empty()) {
                // 批 11-FIX：接口名可能带模块前缀（非别名导入投影）⇒ 经 helper 取形参表
                const std::vector<std::string> ifaceParamsRet = ifaceTypeParamsOfName(iface->name);
                if (!ifaceParamsRet.empty()) {
                    for (size_t k = 0; k < ifaceParamsRet.size()
                         && k < iface->typeArgs.size(); ++k)
                        if (iface->typeArgs[k])
                            retType = substitute(*retType,
                                                 ifaceParamsRet[k],
                                                 *iface->typeArgs[k]);
                }
            }
            attachWhere(retType, m.where);   // S4：接口方法返回闭包带出约束
            return retType;
            }
        }
        error(e, "interface '" + iface->name + "' has no method '" + e.method + "'");
        return ErrorSemType::make();
    }

    // enum 接收者方法调用（Color.to_hex() / ErrorCode.code_of()）：键通路与 record 相同
    // （键由 recordTypeKey 提供，见 §4.4-④ 改动 5）。enum 无字段 ⇒ 无需字段回退。
    // ⚠️ 本分支【独立复制】call 校验逻辑，不改动下面 record 分支（后者耦合字段回退 + E013 文案）
    if (auto* en = dynamic_cast<const EnumSemType*>(objType.get())) {
        // feature-24 批 3（A7/A8/A14）：方法表查找按接收者 SymbolKey ——
        //   枚举身份 = {目标模块, 本地名}；导入 enum 的 declModule 是别名（非别名留空），
        //   经 resolveTypeKey（别名/裸名/模块名皆可）归一；本地 enum 直接本地键。
        std::optional<meta::SymbolKey> enKey;
        if (!en->declModule.empty())
            enKey = resolveTypeKey(en->declModule + "::" + en->name);
        if (!enKey) enKey = resolveTypeKey(en->name.empty() ? en->canonicalName : en->name);
        const std::vector<InterfaceSemType::MethodSig>* methods =
            enKey ? findMethodsByReceiver(*enKey) : nullptr;
        if (!methods) {
            // 兼容回退：旧字符串键（本地 typeMethods_ / canonicalName）。
            //   批 11-FIX：本地 enum（declModule 空）用裸 canonicalName；导入 enum 的本地补方法键
            //   带 declModule 限定（与 buildTypeMethods / recordTypeKey 同源）⇒ 用限定键查，
            //   避免本地同名 enum 的方法按裸名串到导入值上。
            if (en->declModule.empty()) {
                if (auto it = typeMethods_.find(en->canonicalName); it != typeMethods_.end())
                    methods = &it->second;
            } else if (auto it = typeMethods_.find(en->declModule + "::" + en->canonicalName);
                       it != typeMethods_.end()) {
                methods = &it->second;
            }
        }
        if (methods) {
            for (auto& m : *methods) {
                if (m.name != e.method) continue;
                checkThrowsContext(e, e.method, m.throws);
                std::vector<const SemType*> formalTypes;
                for (auto& pt : m.paramTypes) formalTypes.push_back(pt.get());
                std::map<std::string, std::unique_ptr<SemType>> genericMap;
                checkCallArgs(e, e.method, "method", formalTypes, e.args, genericMap, m.defaultCount,
                              m.where);
                auto result = m.returnType ? m.returnType->clone() : NoneSemType::make();
                auto applied = applyGenericMap(std::move(result), genericMap);
                attachWhere(applied, m.where);   // S4：enum 方法返回闭包带出约束
                return applied;
            }
        }
        std::string hint;
        if (methods && !methods->empty()) {
            hint = "valid methods: ";
            for (size_t i = 0; i < methods->size(); ++i) {
                if (i > 0) hint += ", ";
                hint += (*methods)[i].name;
            }
            hint += "; or declare 'fun (self " + en->name + ") " + e.method + "(...)'";
        } else {
            hint = "declare 'fun (self " + en->name + ") " + e.method + "(...)'";
        }
        error(e, DiagCode::E013_MethodNotFound,
              "enum type '" + en->name + "' has no method '" + e.method + "'", hint);
        return ErrorSemType::make();
    }

    // record 接收者方法调用（如 p.offset(3) / p.offset(3,4)）：
    // 在 typeMethods_（buildTypeMethods 构建，key=canonicalName）中按方法名匹配，
    // 返回声明返回类型；参数用 checkCallArgs 校验（含尾部默认参数计数）。
    // 未命中方法时不再静默放行（bug-01/bug-13 统一修复点）：先回退查字段
    // （闭包字段按调用处理，见 L548 下方），字段也未命中 → 报 E013 干净报错，
    // 阻断坏 C++/G4 误导（原"由 C++ 编译器兜底"设计意图已被本修复推翻）。
    if (auto* rec = dynamic_cast<const RecordSemType*>(objType.get())) {
        // 方法查找（feature-24 批 3）：按接收者 SymbolKey —— 本地 typeMethods_ 按
        //   key.name（规范名/基名）；跨模块查 importedMethods_[key]（A8：lib::Stack /
        //   lib.Stack 经 resolveTypeName 归一，不再用 substr 查 symtab_）。
        std::optional<meta::SymbolKey> recIdent = resolveTypeKey(rec->canonicalName);
        const std::vector<InterfaceSemType::MethodSig>* methods =
            recIdent ? findMethodsByReceiver(*recIdent) : nullptr;
        if (!methods) {
            // 兼容回退：旧字符串键（本地 typeMethods_ 全名/泛型基名）
            if (auto it = typeMethods_.find(rec->canonicalName); it != typeMethods_.end())
                methods = &it->second;
            if (!methods) {
                auto lt = rec->canonicalName.find('<');
                if (lt != std::string::npos) {
                    if (auto it = typeMethods_.find(rec->canonicalName.substr(0, lt));
                        it != typeMethods_.end())
                        methods = &it->second;
                }
            }
        }
        if (methods) {
            for (auto& m : *methods) {
                if (m.name == e.method) {
                    checkThrowsContext(e, e.method, m.throws);
                    // #49：形参面 receiver 泛型实例化（与返回面对称，参照接口分支
                    // L433-445）——否则 record 字面量实参的期望 canonicalName 泄漏裸 T
                    // （propagateCanonicalName 用未代换形参）→ genRecordExpr 生成
                    // gc_alloc<T> 坏 C++。recTypeArgs/recSym 提取一次，形参面与返回面共用。
                    std::vector<std::unique_ptr<SemType>> ownedFormals;   // 保活 substitute 产物
                    std::vector<const SemType*> formalTypes;
                    for (auto& pt : m.paramTypes) formalTypes.push_back(pt.get());
                    auto recLt = rec->canonicalName.find('<');
                    std::vector<std::unique_ptr<SemType>> recTypeArgs;
                    std::vector<std::string> recTypeParams;
                    if (recLt != std::string::npos) {
                        recTypeArgs = extractTypeArgsFromCanonicalName(rec->canonicalName);
                        // A8：receiver 泛型形参来源 —— 本地 symtab_ / 导入 summary 的
                        //   TypeFact::typeParams（经 resolveTypeKey 归一 lib::Stack /
                        //   lib.Stack）；取不到再回退旧 symtab_ 子串查找。
                        recTypeParams = receiverTypeParamsOf(rec->canonicalName);
                        if (!recTypeParams.empty()) {
                            for (size_t i = 0; i < formalTypes.size(); ++i) {
                                if (!formalTypes[i]) continue;
                                auto inst = formalTypes[i]->clone();
                                for (size_t k = 0; k < recTypeParams.size() && k < recTypeArgs.size(); ++k)
                                    if (recTypeArgs[k])
                                        inst = substitute(*inst, recTypeParams[k], *recTypeArgs[k]);
                                ownedFormals.push_back(std::move(inst));
                                formalTypes[i] = ownedFormals.back().get();
                            }
                        }
                    }
                    std::map<std::string, std::unique_ptr<SemType>> genericMap;
                    checkCallArgs(e, e.method, "method", formalTypes, e.args, genericMap, m.defaultCount,
                                  m.where);
                    auto result = m.returnType ? m.returnType->clone() : NoneSemType::make();
                    result = applyGenericMap(std::move(result), genericMap);
                    attachWhere(result, m.where);   // S4：record 方法返回闭包带出约束
                    // 泛型 record：返回类型可引用 receiver 类型参数 T（如
                    // getTransforms() -> [Transform<T>]）。genericMap 只含实参推导的
                    // 绑定，不含 receiver 泛型实参（Runner<int> 的 int）；canonicalName
                    // 已物化（"Runner<int32_t>"），提取 <...> 内实参按符号表 typeParams
                    // 逐个 substitute（参照接口视图分支形参面模式），否则 T 泄漏 →
                    // 有标注 isAssignable 误报 / 无标注 G4 兜底 auto → 坏 C++。
                    if (!recTypeParams.empty() && recLt != std::string::npos) {
                        for (size_t k = 0; k < recTypeParams.size() && k < recTypeArgs.size(); ++k)
                            if (recTypeArgs[k])
                                result = substitute(*result, recTypeParams[k], *recTypeArgs[k]);
                    }
                    return result;
                }
            }
        }
        // FC4-5（N-27）：record 显式 impl 内置 Iterator → 桥接方法（collect/map/filter）
        //   视为可用（它们在接口上是默认/C++ 桥接方法，不在 record 自身方法表）。
        //   元素类型取 Iterator impl 实参（`impl Iterator<int>` → int）；CodeGen 侧先把
        //   record 转成 Iterator 视图再调用 runtime 桥接入口（与 for-in record impl 同源）。
        if (hasIface(rec->canonicalName, "Iterator")
            && (e.method == "collect" || e.method == "map" || e.method == "filter")) {
            std::unique_ptr<SemType> elem = ErrorSemType::make();
            if (const auto* refs = implsOf(rec->canonicalName)) {
                auto iterKey = resolveTypeKey("Iterator");
                for (const ImplRef& r : *refs) {
                    if (!(iterKey && r.iface == *iterKey) || !r.implDecl) continue;
                    if (!r.implDecl->implTypeArgs.empty() && r.implDecl->implTypeArgs[0])
                        elem = resolveType(*r.implDecl->implTypeArgs[0]);
                    break;
                }
            }
            checkThrowsContext(e, e.method, false);
            for (auto& arg : e.args) if (arg) (void)inferExpr(*arg);
            if (auto bridge = inferIteratorBridgeMethod(e, std::move(elem)))
                return bridge;
        }
        // 未匹配到方法 → 先回退查字段（bug-01/bug-13 统一修复点，顺序必须「先字段后 E013」）：
        //   1) 字段命中且为 FuncSemType → 按闭包调用处理（bug-13：b.f(10) 方法形态）
        //   2) 字段命中但非闭包 → 报 field not callable（审查验证项 3，v1 仅 FuncSemType 直命中）
        //   3) 字段未命中 → 报 E013（不再放行；bug-01：record 直调未注册方法不再坏 C++/G4）
        for (auto& f : rec->fields) {
            if (f.name != e.method) continue;
            if (auto* ft = dynamic_cast<const FuncSemType*>(f.type.get())) {
                // 字段为闭包 → 按闭包调用处理（对齐 inferCall 函数调用形态）：checkThrowsContext +
                // checkCallArgs（校验数量/类型 + inferExpr 实参设置 inferredType → 连带修复实参
                // GC 保护缺口）+ 返回类型 applyGenericMap（泛型 record 字段经 substitute 已物化）
                checkThrowsContext(e, e.method, ft->throws);
                std::vector<const SemType*> formalTypes;
                for (auto& pt : ft->paramTypes) formalTypes.push_back(pt.get());
                std::map<std::string, std::unique_ptr<SemType>> genericMap;
                // 字段闭包的 FuncSemType 无 where 字段（S4 才有）⇒ S2 传 nullptr
                checkCallArgs(e, e.method, "method", formalTypes, e.args, genericMap, 0, nullptr);
                auto result = ft->returnType ? ft->returnType->clone() : NoneSemType::make();
                return applyGenericMap(std::move(result), genericMap);
            }
            // 字段存在但非闭包（Optional<闭包>/接口视图/普通字段等）→ 报 field not callable
            error(e, "field '" + e.method + "' of record type '" + rec->toString()
                 + "' is not callable");
            return ErrorSemType::make();
        }
        // 字段也未命中 → 报 E013（对齐内置分支 L704-707 格式），不再静默放行
        std::string recName = rec->canonicalName.empty() ? rec->toString() : rec->canonicalName;
        std::string hint;
        if (methods && !methods->empty()) {
            // 仿内置 listMethodNames 列出该 record 已声明方法名 + 提示正确用法
            hint = "valid methods: ";
            for (size_t i = 0; i < methods->size(); ++i) {
                if (i > 0) hint += ", ";
                hint += (*methods)[i].name;
            }
            hint += "; or implement '" + std::string(e.method) + "'";
        } else {
            hint = "implement '" + std::string(e.method) +
                   "', or convert the value to an Iterator view first "
                   "(e.g. let it: Iterator<" + recName + "> = p) then call next()";
        }
        error(e, DiagCode::E013_MethodNotFound,
              "record type '" + recName + "' has no method '" + e.method + "'",
              hint);
        return ErrorSemType::make();
    }

    // Iterator 桥接方法特判（map/filter/collect 为 C++ 桥接，返回类型调用点推导）
    // 覆盖：range/map/filter/from 返回值（GenericSemType name="Iterator"）
    if (isIteratorType(objType.get())) {
        auto elem = elemTypeOf(objType.get());   // 元素类型（Error = 未知，兜底 int32_t）
        for (auto& arg : e.args) if (arg) (void)inferExpr(*arg);
        if (auto bridge = inferIteratorBridgeMethod(e, elem ? elem->clone() : nullptr))
            return bridge;
        if (e.method == "next") {
            // Iterator 视图直接调用 next()：返回 Optional<elem>。next() 是 Iterator
            // 接口核心纯虚方法（interfaces.aurai L27），for-in 的 CodeGen 即直连
            // 视图 .next()（StmtGen genForStmt），此处补 Sema 方法查找缺口
            // （GenericSemType{name=Iterator} 走 BuiltinRegistry 查表无 next）。
            // 元素不可知（裸 Iterator 无类型实参）→ 报错引导显式标注（仿 filter A5）。
            if (dynamic_cast<const ErrorSemType*>(elem.get())) {
                error(e, "cannot infer element type of next input; "
                         "add explicit type annotation (e.g. Iterator<int>)");
                return ErrorSemType::make();
            }
            typeStore_.push_back(OptionalSemType::make(elem->clone()));
            return typeStore_.back()->clone();
        }
        // v1：record receiver 直接调 map/filter/collect → 报错（适配器为栈对象，悬垂）
        if (dynamic_cast<const RecordSemType*>(objType.get())) {
            error(e, "call '" + std::string(e.method) +
                  "' on record directly is not supported in v1; pass it through an Iterator interface first");
            return ErrorSemType::make();
        }
    }

    // 查 BuiltinRegistry：若对象类型匹配已知内置类型，
    // 返回注册的返回类型。
    std::string typeKey;
    if (auto* p = dynamic_cast<const PrimSemType*>(objType.get())) {
        // bug-08：int/float/bool 也设 typeKey → 进 BuiltinRegistry 查表 →
        // 注册表无基元方法 → 报 E013（type 'int' has no method ...），
        // 不再静默放行生成 `x->to_string()` 坏 C++ / G4 误导。
        switch (p->kind) {
            case PrimSemType::String: typeKey = "string"; break;
            case PrimSemType::Int:    typeKey = "int";    break;
            case PrimSemType::Float:  typeKey = "float";  break;
            case PrimSemType::Bool:   typeKey = "bool";   break;
        }
    } else if (dynamic_cast<const ListSemType*>(objType.get())) {
        typeKey = "[T]";
    } else if (dynamic_cast<const OptionalSemType*>(objType.get())) {
        // Optional<T> 方法表（unwrap / is_none）：返回 Generic(0,"T") 走
        // semTypeFromBuiltinReturn "T" 分支 → elemTypeOf(objType) 提取元素类型
        typeKey = "Optional";
    } else if (auto* g = dynamic_cast<const GenericSemType*>(objType.get())) {
        // Io / Path 等内置非基础类型（Phase 4）
        if (BuiltinRegistry::get().findType(g->name))
            typeKey = g->name;
    } else if (dynamic_cast<const AnySemType*>(objType.get())) {
        // ============================================================
        // feature-21 P8 阶段 2 补批 2（T3，缺口 C）：`Any` 接收者的方法解析。
        // 缺口实测：`fun take(x: Any) -> int { return x.as_int(); }` 报
        //   `cannot infer return value type`。根因：builtins/reflect.aurai:26-33
        //   已把 `fun (self Any) as_int() -> int ...` 等按 receiverType=="Any"
        //   登记进 BuiltinRegistry（doLoadAurai，BuiltinRegistry.h:225-237），
        //   但本函数的 typeKey 判定链只认 Prim/List/Optional/Generic ⇒ Any 落
        //   末尾「不在表中 → 放行」返回 ErrorSemType，返回语句因此推断失败。
        // 键 = .aurai 的 receiverType 原文 "Any"（与登记侧同源，不另造名字）。
        // ============================================================
        typeKey = "Any";
    }

    if (!typeKey.empty()) {
        auto* entry = BuiltinRegistry::get().findMethod(typeKey, e.method, (int)e.args.size());
        // 对参数进行类型推断，设置 args 的 inferredType
        // （CodeGen 依赖此信息判断是否需要 GcRootHandle 包装）
        // #1（决策 A）：record 字面量实参（如 [Point].append({..})）按形参类型带期望
        // 推断 + canonicalName 传播，否则匿名 record 无上下文报错 / 退化为 designated init。
        // 形参类型从 BuiltinMethod::params 的 typeName 解析（"T" → objType 元素类型）。
        for (size_t ai = 0; ai < e.args.size(); ++ai) {
            if (!e.args[ai]) continue;
            std::unique_ptr<SemType> formalOwned;
            const SemType* formal = nullptr;
            if (entry && ai < entry->params.size())
                formal = (formalOwned =
                    semTypeFromBuiltinParam(entry->params[ai].typeName, objType.get())).get();
            if (formal && isRecordLiteralArg(*e.args[ai])) {
                typeStore_.push_back(formal->clone());
                (void)inferExpr(*e.args[ai], typeStore_.back().get());
                // inferExpr 内部会 push 结果使 typeStore_.back() 改变，propagate 前
                // 重新保活形参类型（否则 canonicalName 写不进去 → 退化为 designated init）
                typeStore_.push_back(formal->clone());
                propagateCanonicalName(*e.args[ai], typeStore_.back().get());
            } else {
                (void)inferExpr(*e.args[ai], formal);
            }
        }
        // ============================================================
        // bug-162（2026-12-13，外审 BUG-F）：内置桥接方法的实参类型校验
        //
        // 现象：`builtins/*.aurai` 的 `...` 体方法（`fun (self Io) println(msg: string) ...`）
        //   此前**只**用形参做期望推断、**从不**比对实参类型 ⇒ `io.println(5)` 一路到
        //   g++ 才报 `invalid conversion from 'int' to 'aura_rt::GcString*'`。
        // 修法（Lead 裁定）：复用**同一段**比对（isAssignable），不另写判据、不在 CodeGen
        //   补检查（那是第二份判据）。文案与 checkCallArgs 逐字同源。
        //
        // ⚠️ 必须**重载感知**：`findMethod` 只返回注册顺序第一个候选，而 `string.append`
        //   有 4 个重载（GcString* / int / float / bool）⇒ 单候选校验会把合法的
        //   `s.append(7)` 误判成 expected 'string', got 'int'（本次实测踩到）。
        //   正确语义 =「存在某个候选使其实参全部可赋值」。
        // ⚠️ 形参不可解析（`"T"` 提取不到元素 / 未知类型名）⇒ 该位跳过，保持既往
        //   「无标注即跳过」语义 ⇒ 不误伤泛型容器方法。
        // ⚠️ 实参推断失败（inferredType 为空）⇒ 已有诊断，跳过不级联。
        // Any 实参语义（plan/reflect-any-design.md §1.2）由 Assignability.cpp:23-25 的
        //   inner 规则承载：`let a: Any = "x"; println(a)` 按 inner=string 通过；
        //   `let b: Any = 5; println(b)` 按 inner=int 报错。
        // ============================================================
        {
            std::vector<const BuiltinMethod*> candidates;
            for (auto* m : BuiltinRegistry::get().listMethods(typeKey)) {
                if (!m || m->methodName != e.method) continue;
                const int argc  = static_cast<int>(e.args.size());
                const int total = static_cast<int>(m->params.size());
                if (argc >= total - m->defaultCount && argc <= total) candidates.push_back(m);
            }
            if (candidates.empty() && entry) candidates.push_back(entry);
            if (!candidates.empty()) {
                bool anyOk = false;
                bool haveBad = false;
                size_t badIdx = 0;
                std::string badExpected, badActual;
                for (auto* cand : candidates) {
                    bool allOk = true;
                    size_t badHereIdx = 0;
                    std::string badHereExpected, badHereActual;
                    for (size_t ai = 0; ai < e.args.size() && allOk; ++ai) {
                        const ASTNode* argNode = e.args[ai].get();
                        if (!argNode || !argNode->inferredType) continue;   // 推断失败 ⇒ 已有诊断
                        if (ai >= cand->params.size()) continue;
                        auto formal = semTypeFromBuiltinParam(cand->params[ai].typeName,
                                                              objType.get());
                        if (!formal) continue;                              // 形参不可解析 ⇒ 跳过
                        if (!isAssignable(*formal, *argNode->inferredType)) {
                            allOk = false;
                            badHereIdx = ai;
                            badHereExpected = formal->toString();
                            badHereActual = argNode->inferredType->toString();
                        }
                    }
                    if (allOk) { anyOk = true; break; }
                    if (!haveBad && !badHereExpected.empty()) {
                        haveBad = true;
                        badIdx = badHereIdx;
                        badExpected = badHereExpected;
                        badActual = badHereActual;
                    }
                }
                if (!anyOk && haveBad) {
                    error(*e.args[badIdx], "argument type mismatch: expected '" +
                          badExpected + "', got '" + badActual + "'");
                }
            }
        }
        if (entry) {
            checkThrowsContext(e, e.method, entry->throws);
            auto& ret = entry->returns;
            // 返回形状依赖元素类型的调用（Optional<T> / Generic("channel")）：
            // 元素类型不可知 → 报错引导显式类型标注（不改返回 fallback，仅诊断）
            // feature-21 P8 阶段 3（VariantSpec::value）：`Optional(<具体名>)`（如 `Optional<Any>`）
            //   **不需要**从 objType 提取元素 —— semTypeFromBuiltinReturn 的 Optional 分支
            //   在 `ret.typeName != "T"` 时直接按名解析（SemTypeUtils.cpp:527-531）。
            //   旧式无条件 needsElem 会把 `VariantSpec` 当容器 ⇒ 误报
            //   `cannot infer element type of 'VariantSpec'`（实测：`v.value()` / `variants()[0].value()`）。
            //   占位 "T"（sync.Channel<T>.receive）与空名仍走 objType 提取。
            bool needsElem = (ret.kind == ReturnTypeInfo::Kind::Optional
                              && (ret.typeName.empty() || ret.typeName == "T"))
                || (ret.kind == ReturnTypeInfo::Kind::Generic
                    && ret.typeName != "[T]" && ret.typeName != "string");
            // A4：无标注 channel（元素不可知）的 send 也与 receive 对齐报错——
            // channel/sync.Channel 是模板类型，send 实参类型依赖元素类型，未标注时
            // 生成裸 Channel* → C++ 模板错误，须在 Sema 层干净拦截
            if (!needsElem && e.method == "send"
                && (typeKey == "channel" || typeKey == "sync.Channel"))
                needsElem = true;
            if (needsElem) {
                auto elem = elemTypeOf(objType.get());
                if (dynamic_cast<const ErrorSemType*>(elem.get())) {
                    error(e, "cannot infer element type of '" + typeKey
                           + "'; add explicit type annotation (e.g. " + typeKey + "<int>)");
                }
            }
            return semTypeFromBuiltinReturn(ret, objType.get());
        }
        // 内置类型查表失败 → 报错（"[T]" 显示为 array，其余保持原名）
        std::string typeName = (typeKey == "[T]") ? "array" : typeKey;
        // 检查方法名是否存在（不考虑参数数量），给出更有用的错误提示
        std::string hint;
        if (BuiltinRegistry::get().hasMethodName(typeKey, e.method)) {
            // 方法存在但参数数量不匹配 — 列出该方法的所有重载
            hint = "check argument count";
        } else {
            // 方法不存在 — 列出所有可用方法
            auto names = BuiltinRegistry::get().listMethodNames(typeKey);
            hint = "valid methods: ";
            for (size_t i = 0; i < names.size(); ++i) {
                if (i > 0) hint += ", ";
                hint += names[i];
            }
        }
        error(e, DiagCode::E013_MethodNotFound,
              "type '" + typeName + "' has no method '" + std::string(e.method) + "'",
              hint);
        return ErrorSemType::make();
    }

    // ============================================================
    // feature-24 批 3.6：泛型形参接收者 + 当前声明 `where` 界 的接口方法推断
    // ------------------------------------------------------------
    // 缺口：`fun areaOf(v: <T>) -> int where { T impl lib.Shape } { return v.area() }`
    //   —— 接收者 T 是未绑定 GenericSemType，不在 BuiltinRegistry ⇒ typeKey 为空 ⇒
    //   落到函数末尾放行返回 ErrorSemType ⇒ StmtFlow 的 return 检查报
    //   `cannot infer the type of the returned expression`。
    // 方案：仅当接收者是**未绑定泛型形参**（resolvedName 空、非 BuiltinRegistry 内置具体
    //   类型）且当前声明有 `where`（currentDeclWhere_，checkFunBody/checkMethodBody 设置）时，
    //   按出现顺序遍历与 T 同名的 WhereItem 的 bound（Impl / Pack 递归），取第一个
    //   「接口存在且含 e.method」的界，用接口方法签名（接口形参用 bound.implArgs 代入）
    //   做返回类型推断 + 实参期望推断 + isAssignable 校验（与 InterfaceSemType 接收者
    //   分支 CallInfer.cpp:1025-1035 同源判据/文案）。
    //   未命中任何界 ⇒ 不新增诊断，继续原兜底路径（下方 return ErrorSemType）。
    // ============================================================
    if (auto* g = dynamic_cast<const GenericSemType*>(objType.get())) {
        if (g->resolvedName.empty() && !g->name.empty()
            && !BuiltinRegistry::get().findType(g->name)
            && currentDeclWhere_) {
            WhereBoundMethod hit = findWhereBoundMethod(g->name, e.method);
            if (hit.found && hit.method) {
                const InterfaceSemType::MethodSig* hitMethod = hit.method;
                checkThrowsContext(e, e.method, hitMethod->throws);
                for (size_t ai = 0; ai < e.args.size(); ++ai) {
                    if (!e.args[ai]) continue;
                    const SemType* formalRaw = ai < hitMethod->paramTypes.size()
                        ? hitMethod->paramTypes[ai].get() : nullptr;
                    std::unique_ptr<SemType> substituted;
                    const SemType* formal = formalRaw;
                    if (formalRaw) {
                        substituted = substWhereMethodType(hit.typeParamNames, hit.typeArgs, *formalRaw);
                        formal = substituted.get();
                        // 形参类型无法解析（Error / 未绑定泛型）⇒ 该位跳过期望与校验，不误报
                        if (dynamic_cast<const ErrorSemType*>(formal)
                            || containsUnboundGenericParam(formal))
                            formal = nullptr;
                    }
                    if (!formal) {
                        (void)inferExpr(*e.args[ai]);
                        continue;
                    }
                    if (isRecordLiteralArg(*e.args[ai]) && canCarryRecordLiteral(*formal)) {
                        // 与接口接收者分支同款：匿名 record 实参带期望推断 + canonicalName 传播
                        typeStore_.push_back(formal->clone());
                        (void)inferExpr(*e.args[ai], typeStore_.back().get());
                        // inferExpr 内部会 push 结果使 typeStore_.back() 改变，传播前重新保活
                        typeStore_.push_back(formal->clone());
                        propagateCanonicalName(*e.args[ai], typeStore_.back().get());
                    } else {
                        auto argTy = inferExpr(*e.args[ai], formal);
                        if (argTy && !isAssignable(*formal, *argTy)) {
                            error(*e.args[ai], "argument type mismatch: expected '"
                                  + formal->toString() + "', got '" + argTy->toString() + "'");
                        }
                    }
                }
                if (!hitMethod->returnType) return NoneSemType::make();
                auto retType = substWhereMethodType(hit.typeParamNames, hit.typeArgs,
                                                     *hitMethod->returnType);
                attachWhere(retType, hitMethod->where);   // 接口方法返回闭包带出约束
                return retType;
            }
        }
    }

    // 不在表中 → 放行，由 C++ 编译器验证方法存在性
    return ErrorSemType::make();
}

// ============================================================
// FC4-5（G1）：where 能力查询（统一层）——inferMethodCall / checkForStmt 共用。
// ============================================================
std::vector<SemAnalyzer::WhereBoundIface>
SemAnalyzer::whereImplBounds(const std::string& typeParam) {
    std::vector<WhereBoundIface> out;
    if (!currentDeclWhere_ || typeParam.empty()) return out;
    std::function<void(const Bound&)> walk = [&](const Bound& b) {
        if (b.kind == Bound::Kind::Impl) {
            WhereBoundIface w;
            w.bound = &b;
            w.ifaceType = resolveNamedType(b.name);
            w.iface = dynamic_cast<const InterfaceSemType*>(w.ifaceType.get());
            w.typeParamNames = ifaceTypeParamsOfName(b.name);
            for (const auto& ta : b.implArgs)
                w.typeArgs.push_back(ta ? resolveType(*ta) : nullptr);
            out.push_back(std::move(w));
            return;
        }
        if (b.kind == Bound::Kind::Pack)
            for (const auto& sub : b.pack) walk(sub);
    };
    for (const auto& item : currentDeclWhere_->items) {
        if (item.target != typeParam || !item.hasBound) continue;
        walk(item.bound);
    }
    return out;
}

SemAnalyzer::WhereBoundMethod
SemAnalyzer::findWhereBoundMethod(const std::string& typeParam, const std::string& method) {
    WhereBoundMethod out;
    for (auto& wb : whereImplBounds(typeParam)) {
        if (!wb.iface) continue;
        for (const auto& m : wb.iface->methods) {
            if (m.name != method) continue;
            out.found = true;
            out.bound = wb.bound;
            out.ifaceType = std::move(wb.ifaceType);   // 保活：method 指针指向其内部
            out.method = &m;
            out.typeParamNames = std::move(wb.typeParamNames);
            out.typeArgs = std::move(wb.typeArgs);
            return out;
        }
    }
    return out;
}

std::unique_ptr<SemType> SemAnalyzer::substWhereMethodType(
        const std::vector<std::string>& typeParamNames,
        const std::vector<std::unique_ptr<SemType>>& typeArgs,
        const SemType& type) {
    auto t = type.clone();
    for (size_t k = 0; k < typeParamNames.size() && k < typeArgs.size(); ++k)
        if (typeArgs[k]) t = substitute(*t, typeParamNames[k], *typeArgs[k]);
    return t;
}

std::unique_ptr<SemType> SemAnalyzer::inferIteratorBridgeMethod(
        const MethodCallExpr& e, std::unique_ptr<SemType> elem) {
    if (e.method == "collect") {
        auto lt = std::make_unique<ListSemType>();
        lt->elementType = elem ? elem->clone() : ErrorSemType::make();
        typeStore_.push_back(std::move(lt));
        return typeStore_.back()->clone();
    }
    if (e.method == "map" && !e.args.empty() && e.args[0] && e.args[0]->inferredType) {
        // map 结果元素类型 = 闭包/函数实参的返回类型：
        //   - 闭包：FuncSemType.returnType
        //   - 顶层函数名：Symbol.type 即返回类型（既有约定，inferIdentifier 返回它）
        // 已知 → Iterator<retTy>；不可知 → 报干净错误（A5，不再静默退 int32_t）
        const SemType* retTy = nullptr;
        if (auto* ft = dynamic_cast<const FuncSemType*>(e.args[0]->inferredType)) {
            if (ft->returnType) retTy = ft->returnType.get();
        } else if (auto* id = dynamic_cast<const Identifier*>(e.args[0].get())) {
            auto* sym = symtab_.lookup(id->name);
            if (sym && (sym->kind == SymKind::Function || sym->kind == SymKind::Method)
                && sym->type)
                retTy = sym->type.get();
        }
        if (retTy && !dynamic_cast<const ErrorSemType*>(retTy)) {
            auto g = std::make_unique<GenericSemType>();
            g->name = "Iterator";
            g->resolvedName = "aura_rt::Iterator<"
                              + semTypeToCppName(*retTy) + ">";
            typeStore_.push_back(std::move(g));
            return typeStore_.back()->clone();
        }
        // A5：闭包/函数返回类型不可知 → 报干净错误而非静默退化为 Iterator<int32_t>，
        // 防未来回归（未知元素不伪装成 int）
        error(e, "cannot infer element type of map result; annotate the closure return type (e.g. fun(x: int) -> int)");
        return ErrorSemType::make();
    }
    if (e.method == "filter") {
        if (!elem || dynamic_cast<const ErrorSemType*>(elem.get())) {
            // A5：元素类型不可知（裸 Iterator 无类型实参）→ 报错引导显式标注（参照 receive 风格）
            error(e, "cannot infer element type of filter input; add explicit type annotation (e.g. filter on Iterator<int>)");
            return ErrorSemType::make();
        }
        auto g = std::make_unique<GenericSemType>();
        g->name = "Iterator";
        g->resolvedName = "aura_rt::Iterator<" + semTypeToCppName(*elem) + ">";
        typeStore_.push_back(std::move(g));
        return typeStore_.back()->clone();
    }
    return nullptr;
}

// P4：在单个变体类型上推断方法调用返回类型（联合动态分派用）
// 该变体不支持该调用时返回 nullptr
std::unique_ptr<SemType> SemAnalyzer::inferMethodCallOnVariant(
    const SemType& variantType, const MethodCallExpr& e) {
    // 接口变体：在接口方法集中查找
    if (auto* iface = dynamic_cast<const InterfaceSemType*>(&variantType)) {
        for (auto& m : iface->methods)
            if (m.name == e.method)
                return m.returnType ? m.returnType->clone() : NoneSemType::make();
        return nullptr;
    }
    // 内置类型变体（string / [T] / 内置泛型 / Any）
    std::string typeKey;
    if (auto* p = dynamic_cast<const PrimSemType*>(&variantType)) {
        if (p->kind == PrimSemType::String) typeKey = "string";
    } else if (dynamic_cast<const ListSemType*>(&variantType)) {
        typeKey = "[T]";
    } else if (auto* g = dynamic_cast<const GenericSemType*>(&variantType)) {
        if (BuiltinRegistry::get().findType(g->name)) typeKey = g->name;
    } else if (dynamic_cast<const AnySemType*>(&variantType)) {
        // T3 同源：联合变体里的 Any 也要能查到读取面方法（与 inferMethodCall 的
        // typeKey=="Any" 分支逐字同键）
        typeKey = "Any";
    }
    if (!typeKey.empty()) {
        if (auto* entry = BuiltinRegistry::get().findMethod(typeKey, e.method, (int)e.args.size()))
            return semTypeFromBuiltinReturn(entry->returns, &variantType);
        return nullptr;
    }
    // record / None / Optional / 嵌套联合：保守按不支持（无法静态判定方法集，
    // 参数兼容过滤的语义——无法兼容的变体排除出支持集合）
    return nullptr;
}

} // namespace Aura
