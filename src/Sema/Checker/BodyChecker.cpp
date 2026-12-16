#include <algorithm>

#include "Sema/SemAnalyzer.h"

namespace Aura {

// ============================================================
// 函数体/方法体检查入口
// ============================================================

// 默认参数声明规则：尾部连续、类型可赋值、泛型参数拒绝（C3.1）
void SemAnalyzer::checkDefaultArgRules(const ASTNode& declNode,
                                       const std::vector<Param>& params) {
    bool seenDefault = false;
    for (const auto& [name, type, defaultExpr] : params) {
        if (!defaultExpr) {
            if (seenDefault)
                error(declNode, "parameter '" + name
                      + "': default argument must be trailing");
            continue;
        }
        seenDefault = true;
        // v1 限制：泛型参数不支持默认值（isAssignable 对未绑定 T 语义未定义）
        if (type && dynamic_cast<const GenericTypeRef*>(type.get())) {
            error(declNode, "parameter '" + name
                  + "': default argument not supported on generic parameter");
        }
        // 默认值表达式声明处求值检查（inferExpr 写入 defaultExpr->inferredType，C5 复用）。
        // 带参数类型作为期望（P1-1）：`x: Optional<float> = none()` 的默认 none() 需形参
        // Optional<float> 反推元素，否则推断为 Optional<error> → CodeGen none() 分支报错
        std::unique_ptr<SemType> pt;
        if (type) pt = resolveType(*type);
        auto dt = inferExpr(*defaultExpr, pt ? pt.get() : nullptr);
        if (dynamic_cast<const ErrorSemType*>(dt.get())) {
            error(*defaultExpr, "invalid default argument for parameter '" + name + "'");
            continue;
        }
        if (type) {
            if (!isAssignable(*pt, *dt))
                error(*defaultExpr, "default argument type mismatch for parameter '"
                      + name + "': expected '" + pt->toString() + "', got '"
                      + dt->toString() + "'");
        }
    }
}

// ============================================================
// 辅助：漏 return 检查（非 None 返回类型函数必须所有路径显式 return）
// 递归判断语句是否在所有路径上以 return/throw 终结（终结后语句不可达）
// ============================================================
bool SemAnalyzer::blockAllPathsReturn(const BlockStmt& block) {
    return std::ranges::any_of(block.stmts, [](const auto& s) {
        return s && stmtAllPathsReturn(*s);
    });
}

bool SemAnalyzer::stmtAllPathsReturn(const Stmt& stmt) {
    // return / throw 均为终结语句
    if (dynamic_cast<const ReturnStmt*>(&stmt)) return true;
    if (dynamic_cast<const ThrowStmt*>(&stmt)) return true;
    if (auto* blk = dynamic_cast<const BlockStmt*>(&stmt))
        return blockAllPathsReturn(*blk);
    if (auto* iff = dynamic_cast<const IfStmt*>(&stmt)) {
        if (!iff->elseBranch) return false;   // 无 else：条件为假时落入函数尾
        if (!blockAllPathsReturn(*iff->thenBranch)) return false;
        for (auto& ei : iff->elseIfs) {
            if (!blockAllPathsReturn(*ei.body)) return false;
        }
        return blockAllPathsReturn(*iff->elseBranch);
    }
    if (auto* tc = dynamic_cast<const TryCatchStmt*>(&stmt)) {
        // try 全路径 return → 安全；否则 try 落入函数尾的路径必须被 catch 兜住
        return tc->tryBody && tc->catchBody
            && blockAllPathsReturn(*tc->tryBody)
            && blockAllPathsReturn(*tc->catchBody);
    }
    if (auto* m = dynamic_cast<const MatchStmt*>(&stmt)) {
        if (m->cases.empty()) return false;
        return std::ranges::all_of(m->cases, [](const auto& mc) {
            if (!mc.body) return false;

            auto* blk = dynamic_cast<const BlockStmt*>(mc.body.get());
            // 如果 blk 为空（转换失败），直接返回 false (对应原代码的 else 分支)
            // 如果 blk 不为空，则判断 blockAllPathsReturn
            return blk && blockAllPathsReturn(*blk);
        });
    }
    // 循环（while/loop/for/sync for）可能执行 0 次 → 视为可落入函数尾
    // lock/sync/spawn/表达式/声明等 → 保守不返回
    return false;
}

void SemAnalyzer::checkFunBody(const FunDecl& decl) {
    loopDepth_ = 0;
    syncBoundaryStack_.clear();
    tryEntrySyncDepth_.clear();   // bug-201：与 syncBoundaryStack_ 同步复位

    symtab_.enterScope(ScopeKind::Function);

    // 1. 先注册泛型参数（后续类型解析需要能查到 T）
    for (auto& p : decl.params) {
        if (p.type) registerTypeGenerics(symtab_, *p.type);
        // bug-07：参数直接写泛型函数类型（`f: fun(U) -> U`）时 U 是裸 NamedType，
        // registerTypeGenerics 不收集；仿返回侧提前注册（仅顶层 FunctionType）
        if (p.type) registerFuncTypeGenerics(symtab_, *p.type);
    }
    if (decl.returnType) registerTypeGenerics(symtab_, *decl.returnType);
    // M5：返回类型直接写泛型函数类型（`-> fun(U) -> U`）时，U 是裸 NamedType，
    // registerTypeGenerics 不收集；此处仿其提前注册，使返回类型解析不报 undefined
    if (decl.returnType) registerFuncTypeGenerics(symtab_, *decl.returnType);

    // 2. 注册参数（此时泛型已可解析）
    // G4：同时从解析后的参数类型收集"裸泛型变量"名（含类型别名实例化泄漏的 T，
    // 如 Transform<T>），用于构建当前函数的泛型参数集合
    std::vector<std::string> fnGenerics;
    // bug-35：main 参数形态校验要复用本循环的解析结果（避免 resolveType 二次解析把
    //   「undefined type」之类的诊断重复报两遍）。无类型标注时留 nullptr 以示区别。
    std::unique_ptr<SemType> mainParam0Type;
    size_t paramIdx = 0;
    for (auto& p : decl.params) {
        auto resolved = p.type ? resolveType(*p.type) : ErrorSemType::make();
        if (decl.name == "main" && paramIdx == 0 && p.type) mainParam0Type = resolved->clone();
        collectGenericNames(resolved.get(), fnGenerics);
        Symbol sym;
        sym.kind = SymKind::Parameter;
        sym.name = p.name;
        sym.type = std::move(resolved);
        symtab_.define(std::move(sym));
        ++paramIdx;
    }

    // 3. 解析返回类型（泛型已注册，T 可正确解析为 GenericSemType）
    //    用 FnCtxGuard 保存/恢复外层上下文（支持闭包体嵌套检查）
    auto retType = decl.returnType ? resolveType(*decl.returnType) : nullptr;
    // bug-28：main 入口禁止声明非 None 返回类型。genMainEntry（DeclFun.cpp）异步分支恒走
    // `auto t = ::aura_main(io); run_event_loop(t);`，而 run_event_loop 只接受 task<void>&
    // （task.h/event_loop.h/task.cpp 非模板）→ int/task<int> 均无法绑定 → g++ 坏 C++。
    // 无标注（retType=null）与 `-> None`（NoneSemType）放行；ErrorSemType 跳过防级联。
    if (decl.name == "main" && retType
        && !dynamic_cast<const NoneSemType*>(retType.get())
        && !dynamic_cast<const ErrorSemType*>(retType.get())) {
        error(decl, "entry function 'main' must not declare a return type (expected None)");
    }
    // bug-35：main 入口**参数形态**校验（与上面 bug-28 的返回类型判定同位点）。
    //   genMainEntry（DeclFun.cpp）恒生成 `::aura_main(io)` 单实参调用，而 funSignature
    //   按**实际形参**生成 aura_main 签名 ⇒ 无参 / 多参 / 非 Io 单参都会拼出参数不匹配的
    //   坏 C++（bug-28 只锁了返回类型，参数侧一直空缺）。本处只做 Sema 拦截，不改 CodeGen。
    //   放行条件：恰好 1 个参数且其类型解析为 Io —— semTypeFromAuraName 对内置类型给
    //   `GenericSemType{name="Io"}`（见 SemTypeUtils.cpp:114-118），类型别名 `type MyIo = Io`
    //   解析后拿到的仍是同一个 name，故按 SemType 判定即可覆盖别名。
    //   无类型标注（mainParam0Type == nullptr）⇒ 报错（CodeGen 无从补一个 io 实参）；
    //   类型解析失败（ErrorSemType，resolveType 已报过 undefined type）⇒ 不重复报，防级联双诊断。
    if (decl.name == "main") {
        const bool oneParam = (decl.params.size() == 1);
        bool isIo = false;
        bool unresolved = false;
        if (oneParam && mainParam0Type) {
            if (auto* g = dynamic_cast<const GenericSemType*>(mainParam0Type.get()))
                isIo = (g->name == "Io");
            unresolved = dynamic_cast<const ErrorSemType*>(mainParam0Type.get()) != nullptr;
        }
        if (!oneParam || (!isIo && !unresolved)) {
            error(decl, "entry function 'main' must take a single 'io: Io' parameter");
        }
    }
    // P1-2：保存解析后的返回类型到 returnType->inferredType（typeStore_ 保活），
    // 供 CodeGen funSignature 读取（currentReturnVariantCppTypes_ / HasNoneVariant_ 装箱）
    if (retType && decl.returnType) {
        typeStore_.push_back(retType->clone());
        const_cast<TypeExpr*>(decl.returnType.get())->inferredType = typeStore_.back().get();
    }
    collectGenericNames(retType.get(), fnGenerics);
    // G4：压入泛型函数栈（函数体/闭包体检查期间 containsUnresolvedGeneric 据此
    // 判定签名引用的泛型参数可引用），退出函数体时恢复
    fnGenericStack_.push_back(std::move(fnGenerics));
    [[maybe_unused]] FnCtxGuard fc(*this, retType ? retType->clone() : nullptr, decl.throws);
    // feature-24 批 3.6：当前声明的 `where`（泛型形参 T 的 impl/Pack 界 → 接口方法推断）。
    //   RAII 析构恢复（覆盖所有退出路径）；闭包体检查（FnCtxGuard）**不**重置本成员 ⇒ 继承外层。
    [[maybe_unused]] ScopedValue<const WhereClause*> declWhereGuard(currentDeclWhere_, decl.where.get());

    // 默认参数声明规则检查（尾部连续、类型可赋值、泛型参数拒绝）
    checkDefaultArgRules(decl, decl.params);

    if (decl.body) {
        checkBlock(*decl.body);
        // 漏 return 检查：非 None 返回类型必须所有路径显式 return
        // 避免 CodeGen 生成缺 return 的 C++ 函数导致 g++ 编译错误
        if (retType && !dynamic_cast<const NoneSemType*>(retType.get())
            && !dynamic_cast<const ErrorSemType*>(retType.get())
            && !blockAllPathsReturn(*decl.body)) {
            error(decl, "function '" + decl.name
                  + "' must return a value on all paths (missing explicit return)");
        }
    }
    // bug-173：A1 返回位特化 —— 把 return 检查期间累积的 Any inner 落到 AST 节点上
    //   （必须早于 FnCtxGuard 析构，故放在函数体末尾而非 return 之后）。
    applyAnyReturnInner(decl.returnType.get(), decl.name);
    fnGenericStack_.pop_back();
    symtab_.exitScope();
}

void SemAnalyzer::checkMethodBody(const MethodDecl& decl) {
    loopDepth_ = 0;
    syncBoundaryStack_.clear();
    tryEntrySyncDepth_.clear();   // bug-201：与 syncBoundaryStack_ 同步复位

    symtab_.enterScope(ScopeKind::Function);

    // 1. 先注册接收者泛型参数
    for (auto& ta : decl.receiverTypeArgs) {
        Symbol tpSym;
        tpSym.kind = SymKind::GenericParam;
        tpSym.name = ta;
        symtab_.define(std::move(tpSym));
    }

    // 2. 注册参数泛型 + 返回类型泛型
    for (auto& p : decl.params) {
        if (p.type) registerTypeGenerics(symtab_, *p.type);
        // bug-07：方法参数直接写泛型函数类型（`f: fun(U) -> U`）时 U 是裸 NamedType，
        // registerTypeGenerics 不收集；仿返回侧提前注册（仅顶层 FunctionType）
        if (p.type) registerFuncTypeGenerics(symtab_, *p.type);
    }
    if (decl.returnType) registerTypeGenerics(symtab_, *decl.returnType);
    // M5：返回类型直接写泛型函数类型（`-> fun(U,T) throws -> U`）时，U/T 是裸
    // NamedType，registerTypeGenerics 不收集；此处仿其提前注册，使返回类型解析不报 undefined
    if (decl.returnType) registerFuncTypeGenerics(symtab_, *decl.returnType);

    // 3. 注册接收者 self
    {
        Symbol sym;
        sym.kind = SymKind::Parameter;
        sym.name = decl.receiverName;
        sym.type = resolveNamedType(decl.receiverType);
        symtab_.define(std::move(sym));
    }

    // 4. 注册参数（泛型已就绪）
    // G4：同时从解析后的参数类型收集"裸泛型变量"名（含类型别名实例化泄漏的 T）
    std::vector<std::string> fnGenerics;
    for (auto& ta : decl.receiverTypeArgs) fnGenerics.push_back(ta);
    for (auto& p : decl.params) {
        auto resolved = p.type ? resolveType(*p.type) : ErrorSemType::make();
        collectGenericNames(resolved.get(), fnGenerics);
        Symbol sym;
        sym.kind = SymKind::Parameter;
        sym.name = p.name;
        sym.type = std::move(resolved);
        symtab_.define(std::move(sym));
    }

    // 5. 解析返回类型（用 FnCtxGuard 保存/恢复外层上下文）
    auto retType = decl.returnType ? resolveType(*decl.returnType) : nullptr;
    // P1-2：保存解析后的返回类型到 returnType->inferredType（typeStore_ 保活），
    // 供 CodeGen genMethodDecl 读取（currentReturnVariantCppTypes_ / HasNoneVariant_ 装箱）
    if (retType && decl.returnType) {
        typeStore_.push_back(retType->clone());
        const_cast<TypeExpr*>(decl.returnType.get())->inferredType = typeStore_.back().get();
    }
    collectGenericNames(retType.get(), fnGenerics);
    // G4：压入泛型函数栈（方法体/闭包体检查期间 containsUnresolvedGeneric 据此
    // 判定签名引用的泛型参数可引用），退出方法体时恢复
    fnGenericStack_.push_back(std::move(fnGenerics));
    [[maybe_unused]] FnCtxGuard fc(*this, retType ? retType->clone() : nullptr, decl.throws);
    // feature-24 批 3.6：当前方法声明的 `where`（同 checkFunBody；RAII 恢复、闭包继承外层）。
    [[maybe_unused]] ScopedValue<const WhereClause*> declWhereGuard(currentDeclWhere_, decl.where.get());

    // 默认参数声明规则检查（尾部连续、类型可赋值、泛型参数拒绝）
    checkDefaultArgRules(decl, decl.params);

    if (decl.body) {
        checkBlock(*decl.body);
        // 漏 return 检查：非 None 返回类型方法必须所有路径显式 return
        if (retType && !dynamic_cast<const NoneSemType*>(retType.get())
            && !dynamic_cast<const ErrorSemType*>(retType.get())
            && !blockAllPathsReturn(*decl.body)) {
            error(decl, "method '" + decl.name
                  + "' must return a value on all paths (missing explicit return)");
        }
    }
    // bug-173：A1 返回位特化**只在顶层函数位落地**（见 checkFunBody）。
    //   方法位暂不做：方法符号在符号表里是另一套键（receiver 区分同名方法），
    //   与其声明侧（genMethodDecl / 接口适配器）的一致性需要单独设计；
    //   半同步会造成「定义 int32_t get()、调用点仍按 Any 定型」的坏 C++。
    //   ⇒ 方法 `-> Any` 保持动态 Any（与改造前逐字一致，无回归）。见 issues/bugs/bug-173。
    fnGenericStack_.pop_back();
    symtab_.exitScope();

    // impl 接口一致性验证
    if (!decl.implInterface.empty()) {
        // bug-07：impl 一致性校验下方 resolveType(参数/返回类型) 需要方法自身裸泛型 U
        // 在作用域（方法体 scope 已在 L241 退出）。临时 Function scope + 注册（仅顶层
        // FunctionType 内部裸泛型），使 `fun (self Box impl Getter) getU() -> fun(U)->U`
        // 的签名解析不报 undefined type 'U'。
        symtab_.enterScope(ScopeKind::Function);
        for (auto& p : decl.params)
            if (p.type) registerFuncTypeGenerics(symtab_, *p.type);
        if (decl.returnType) registerFuncTypeGenerics(symtab_, *decl.returnType);
        // 泛型 record 实现接口 → v1 报错（适配器类型名无法对应，见 C3.2）
        if (!decl.receiverTypeArgs.empty()) {
            error(decl, "generic type '" + decl.receiverType
                  + "' cannot implement interface in v1 (adapter generation unsupported)");
        }
        auto* ifaceSym = symtab_.lookup(decl.implInterface);
        if (!ifaceSym || ifaceSym->kind != SymKind::Interface) {
            error(decl, "interface '" + decl.implInterface + "' not found");
        } else {
            // ============================================================
            // E5（批 E / CT_R3 §5.5，Lead 裁定方案 B）：**enum 不能实现接口（内置 Stringer 除外）**。
            //   病因：接口值/传参的构造只支持 `RecordSemType`（Assignability.cpp:318-338：
            //   接口目标 `hasIface(rec->canonicalName, iface)`）⇒ enum 无论如何都构造不出
            //   接口视图，`impl` 声明被接受却永不可用（`let d: I = Color.Green` 报
            //   `type mismatch: cannot assign 'enum Color' to 'interface I'`）。
            //   裁定：按 §10「拒绝不误伤，排除内置 Stringer（否则与 F6 `str(enum)` 冲突）」：
            //     · 除内置 `Stringer` 外一律拒绝 —— 含用户接口 + 其它内置接口
            //       （Comparable / Iterator 等）：它们的自动能力在 enum 上也被 v1 限制
            //       （`<` ⇒ `enum values support only '==' and '!=' in v1`；
            //        for-in ⇒ `'for' expects an iterable value (got 'enum Color')`），
            //       放行同样是「impl 被接受但接口不可用」的死胡同。
            //     · 只对 enum receiver 生效（符号 type 是 EnumSemType；本地 enum、本地类型
            //       别名指向 enum、导入 enum 都覆盖）；record impl 接口不受影响。
            //     · **只报诊断、不移除方法表**（checkMethodBody 在 buildTypeMethods 之后）⇒
            //       直调点（`Color.Red.describe()/cmp()/next()/to_string()`）不产生 E013 级联。
            //     · 同一 (enum, interface) 只报一条（多方法接口不重复刷屏，去重表
            //       enumImplIfaceRejected_，键 = enum canonicalName + "\x1f" + iface）。
            //     · 落点与「generic type ... cannot implement interface in v1」同位（声明期）。
            // ============================================================
            if (decl.implInterface != "Stringer") {
                const Symbol* recvSym = symtab_.lookup(decl.receiverType);
                const auto* en = (recvSym && recvSym->kind == SymKind::TypeAlias
                                  && recvSym->type)
                    ? dynamic_cast<const EnumSemType*>(recvSym->type.get())
                    : nullptr;
                if (en) {
                    // bug-212（E5 收尾）：**导入 enum** 的 impl 方法已由 E3 判据拒绝（DeclChecker
                    //   buildTypeMethods 的 importedReceiverDefName，文案 `cannot define a method
                    //   on an imported type 'Color'; ...`）⇒ 这里跳过，避免同一方法两条诊断
                    //   （e5l 实测要求只报 1 条 E3 文案）。本地 enum（含本地别名指向本地 enum）
                    //   importedReceiverDefName 为空 ⇒ 仍由 E5 判据报告。
                    if (importedReceiverDefName(decl.receiverType).empty()) {
                        const std::string dedupKey = en->canonicalName + "\x1f" + decl.implInterface;
                        if (enumImplIfaceRejected_.insert(dedupKey).second) {
                            error(decl, "enum type '" + en->name
                                      + "' cannot implement interface '" + decl.implInterface
                                      + "'; enum types cannot be used as interface values in v1");
                        }
                    }
                }
            }
            // 泛型接口：implTypeArgs ↔ typeParams 数量校验（substitute 前置条件）
            if (!ifaceSym->typeParams.empty() && decl.implTypeArgs.size() != ifaceSym->typeParams.size()) {
                error(decl, "interface '" + decl.implInterface + "' expects " +
                      std::to_string(ifaceSym->typeParams.size()) + " type argument(s), got " +
                      std::to_string(decl.implTypeArgs.size()));
            } else if (ifaceSym->typeParams.empty() && !decl.implTypeArgs.empty()) {
                error(decl, "interface '" + decl.implInterface + "' is not generic");
            }
            // 接口签名代换：将接口方法签名中的泛型形参（T/U...）替换为 impl 类型实参
            // （如 Comparable<T> 的 cmp(other: T) 在 impl Comparable<Point> 下为 cmp(other: Point)）
            auto substIface = [&](const SemType& t) -> std::unique_ptr<SemType> {
                std::unique_ptr<SemType> cur = t.clone();
                for (size_t k = 0; k < ifaceSym->typeParams.size()
                                  && k < decl.implTypeArgs.size(); ++k) {
                    auto concrete = resolveType(*decl.implTypeArgs[k]);
                    cur = substitute(*cur, ifaceSym->typeParams[k], *concrete);
                }
                return cur;
            };
            bool found = false;
            for (auto& m : ifaceSym->interfaceMethods) {
                if (m.name == decl.name) {
                    found = true;
                    if (decl.params.size() != m.paramTypes.size()) {
                        error(decl, "impl method '" + decl.name + "' expects " +
                              std::to_string(m.paramTypes.size()) + " parameter(s), got " +
                              std::to_string(decl.params.size()));
                    }
                    for (size_t i = 0; i < decl.params.size() && i < m.paramTypes.size(); ++i) {
                        if (decl.params[i].type && m.paramTypes[i]) {
                            auto ifaceParamTy = substIface(*m.paramTypes[i]);
                            auto implParamTy = resolveType(*decl.params[i].type);
                            if (!isAssignable(*ifaceParamTy, *implParamTy)) {
                                error(*decl.params[i].type,
                                      "impl method '" + decl.name + "' parameter " +
                                      std::to_string(i + 1) + " type mismatch: expected '" +
                                      ifaceParamTy->toString() + "', got '" +
                                      implParamTy->toString() + "'");
                            }
                        }
                    }
                    if (decl.returnType && m.returnType) {
                        auto ifaceRetTy = substIface(*m.returnType);
                        auto implRetTy = resolveType(*decl.returnType);
                        if (!isAssignable(*ifaceRetTy, *implRetTy)) {
                            error(*decl.returnType,
                                  "impl method '" + decl.name + "' return type mismatch: expected '" +
                                  ifaceRetTy->toString() + "', got '" +
                                  implRetTy->toString() + "'");
                        }
                    }
                    if (decl.throws != m.throws) {
                        error(decl, "impl method '" + decl.name + "' throws mismatch: interface " +
                              (m.throws ? "requires" : "does not require") + " 'throws'");
                    }
                    break;
                }
            }
            if (!found) {
                error(decl, "interface '" + decl.implInterface +
                      "' has no method '" + decl.name + "'");
            }
        }
        symtab_.exitScope();
    }
}

} // namespace Aura
