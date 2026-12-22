#include "SemAnalyzer.h"

namespace Aura {

// ============================================================
// canonicalName 传播（RecordSemType → 嵌套 RecordExpr AST）
// ============================================================

bool SemAnalyzer::isRecordLiteralArg(const ASTNode& arg) {
    // 决策 A：表达式上下文（函数/方法/接口实参、赋值、条件分支等）中，匿名 record
    // 字面量需要期望类型才能解析。判断表达式是否含匿名 record（RecordExpr /
    // some(RecordExpr) / 列表元素含 record）——propagateCanonicalName 的 ListExpr
    // 分支会逐元素下钻，故列表实参（take_list([{..}])）也需命中。
    if (dynamic_cast<const RecordExpr*>(&arg)) return true;
    if (auto* call = dynamic_cast<const CallExpr*>(&arg)) {
        // #6：some(ListExpr) 也需命中——列表实参（take_list([{..}])）本身已由下方
        // ListExpr 分支命中；但 some([{..}]) 的 ListExpr 在 CallExpr 内部，必须先在此
        // 解出再按列表元素判定（含空列表：仍返回 true 以便带期望推断元素类型）。
        if (call->args.size() == 1 && call->args[0]
            && (dynamic_cast<const RecordExpr*>(call->args[0].get())
                || (dynamic_cast<const ListExpr*>(call->args[0].get())))) {
            if (auto* id = dynamic_cast<const Identifier*>(call->callee.get()))
                return id->name == "some";
        }
        return false;
    }
    if (auto* list = dynamic_cast<const ListExpr*>(&arg)) {
        for (auto& el : list->elements)
            if (el && isRecordLiteralArg(*el)) return true;
    }
    return false;
}

std::unique_ptr<SemType> SemAnalyzer::semTypeFromBuiltinParam(
    const std::string& typeName, const SemType* objType) {
    // 内置方法形参类型名 → SemType：
    //   - "T"：元素类型占位（如 [T].append(T)），从 objType 元素类型提取
    //   - 基础/内置类型名（"string"/"int" 等）：直接映射
    //   - 其余（不可解析）：返回 nullptr（调用点不传期望）
    if (typeName == "T") {
        if (!objType) return nullptr;
        auto elem = elemTypeOf(objType);
        if (dynamic_cast<const ErrorSemType*>(elem.get())) return nullptr;
        return elem;
    }
    // bug-213：BuiltinRegistry 的列表形参 typeName 形如 "[Any]"（typeExprToName 的
    // ListType 拼法）——必须递归解析成 ListSemType，否则 `[Any]` 解析失败为 nullptr
    // ⇒ 实参拿不到期望类型、空列表 `[]` 退化成 List<Error> 泄漏到 CodeGen。
    if (typeName.size() >= 2 && typeName.front() == '[' && typeName.back() == ']') {
        auto elem = semTypeFromBuiltinParam(typeName.substr(1, typeName.size() - 2), objType);
        if (!elem) return nullptr;
        auto lt = std::make_unique<ListSemType>();
        lt->elementType = std::move(elem);
        return lt;
    }
    auto named = semTypeFromAuraName(typeName);
    if (dynamic_cast<const ErrorSemType*>(named.get())) return nullptr;
    return named;
}

// ============================================================
// propagateCanonicalName — 期望类型 canonicalName 下钻
// ============================================================

namespace {
// Phase 2-③：判断 some(...) 实参是否可下钻（canonicalName 传播）。
// 除 RecordExpr/ListExpr 外，嵌套 some(...) 调用同样可下钻——否则
// `Optional<Optional<Point>> = some(some({..}))` 的内层 record canonicalName 缺失，
// genRecordExpr 退化为 designated initializer（坏 C++）。递归下钻天然支持任意深度。
static bool isSomeDescendArg(const ASTNode* arg) {
    if (!arg) return false;
    if (dynamic_cast<const RecordExpr*>(arg) || dynamic_cast<const ListExpr*>(arg))
        return true;
    if (auto* call = dynamic_cast<const CallExpr*>(arg)) {
        auto* cid = dynamic_cast<const Identifier*>(call->callee.get());
        return cid && cid->name == "some";
    }
    return false;
}

// ============================================================
// FC4-2（G2）：record 类型身份与「具名 RecordExpr 真实类型由自身决定」判据
//
// 与 bug-219（MemberAccessExpr 函数形态引用）同族不变量：表达式真实类型由自身决定，
// 期望类型只做兼容检查 / 写符号表，**不覆盖节点 inferredType**。
//   · 具名 RecordExpr（typeName 非空）：inferNamedRecordExpr 已把 inferredType 定为
//     自身声明的 RecordSemType（canonicalName 已写）并下钻嵌套字段；后续期望类型
//     （未绑定泛型 T / 已解析泛型 / Union 变体 / Optional 元素 / RecordSemType）不得
//     把它覆盖成另一类型（否则 genRecordExpr.getCanonical() 取错类型或丢类型名）。
//   · 匿名 record（typeName 空）：保持既有「需要期望类型」逻辑（期望标注 + 字段下钻）。
//
// recordTypeIdentity：用户 record（含已物化泛型 `Box<int32_t>`）以
//   RecordSemType::canonicalName 为身份；自引用/已解析泛型（sealSelfRefs 写入的
//   GenericSemType::resolvedName，即完整 canonical 名，TypeResolution.cpp:213-233）
//   同串可比。无身份返回空串。
// ============================================================
static std::string recordTypeIdentity(const SemType* t) {
    if (!t) return {};
    if (auto* rs = dynamic_cast<const RecordSemType*>(t)) return rs->canonicalName;
    if (auto* gs = dynamic_cast<const GenericSemType*>(t)) return gs->resolvedName;
    return {};
}

static bool isNamedRecordExpr(const ASTNode& expr) {
    auto* rec = dynamic_cast<const RecordExpr*>(&expr);
    return rec && !rec->typeName.empty();
}

static std::string namedRecordExprIdentity(const ASTNode& expr) {
    auto* rec = dynamic_cast<const RecordExpr*>(&expr);
    if (!rec || rec->typeName.empty() || !rec->inferredType) return {};
    return recordTypeIdentity(rec->inferredType);
}
} // namespace

void SemAnalyzer::propagateCanonicalName(const ASTNode& expr, const SemType* type) {
    if (!type) return;

    // ============================================================
    // feature-21 P8 阶段 2 补批 2（T1 前置，缺口 A 的 Sema 侧根因）：
    //   **Any 期望位不得把值节点改写成裸 `Any{空}`**。
    // 实测（补批 2 复现）：`type ABox = { a: Any }` + `let ab: ABox = { a = 5 }`
    //   时本函数末尾的「叶节点」兜底（下方 L298）把 IntLiteral 的 inferredType
    //   写成裸 Any ⇒ CodeGen 的字段位**既**丢失值的内层类型（无法选
    //   of_int/of_float/of_ptr 装箱通道），**又**因 isHeapSemType(Any) 生成
    //   GcRootHandle<int> ⇒ g++ 报 `no match for 'operator='`（Any vs int）。
    // 设计口径（与 StmtChecker::bindAnyInnerInto 的 A1/A2 分工一致）：
    //   · Any 的 **C++ 形态由声明位决定**（记录字段 = `aura_rt::reflect::Any` 值 ⇒
    //     由 genRecordFieldValue 按字段声明类型装箱；let/形参的 A1 替换由
    //     bindAnyInnerInto 回填 inner），与「值节点」的类型无关；
    //   · 装箱点（记录字段 / 实参位 / return Any）要读的是**值自身的真实类型**，
    //     因此这里直接保留值节点原有的推断类型（inferExpr 已写入）。
    // 影响面：Any 期望位的 record 字段值 / 实参 / 初始化器全部保持真实类型；
    //   Identifier 本就保留（下方 L288），本分支把它们统一到同一口径。
    // ============================================================
    if (dynamic_cast<const AnySemType*>(type)) return;

    // GenericSemType：通过符号表解析回具体类型（如 Tree → RecordSemType）
    if (auto* gs = dynamic_cast<const GenericSemType*>(type)) {
        // 已解析的自引用（如 Tree<int32_t>）：用模板体逐字段传播到嵌套 RecordExpr
        if (!gs->resolvedName.empty()) {
            if (auto* recExpr = dynamic_cast<const RecordExpr*>(&expr)) {
                // FC4-2（G2/N-20）：具名 record 字面量的类型由自身决定 —— 只有自身
                //   record 身份 == 目标 resolvedName 时才按目标字段下钻；绝不覆盖
                //   inferredType；身份不一致直接返回不改写（交给 Sema 报类型错）。
                const bool namedRec = !recExpr->typeName.empty();
                if (namedRec) {
                    const std::string selfId = namedRecordExprIdentity(expr);
                    if (selfId.empty() || selfId != gs->resolvedName) return;
                }
                auto* sym = symtab_.lookup(gs->name);
                if (sym && sym->kind == SymKind::TypeAlias && sym->type) {
                    auto resolved = sym->type->clone();
                    // 对模板副本做 sealSelfRefs，用 resolvedName 标注所有自引用
                    sealSelfRefs(resolved, gs->name, gs->resolvedName);
                    if (auto* rs = dynamic_cast<RecordSemType*>(resolved.get())) {
                        rs->canonicalName = gs->resolvedName;
                        if (!namedRec)   // 匿名：沿用期望类型标注；具名保留自身推断类型
                            const_cast<RecordExpr*>(recExpr)->inferredType = rs;
                        for (auto& f : recExpr->fields) {
                            for (auto& ft : rs->fields) {
                                if (f.name == ft.name && f.value && ft.type) {
                                    propagateCanonicalName(*f.value, ft.type.get());
                                    break;
                                }
                            }
                        }
                        typeStore_.push_back(std::move(resolved));
                        return;
                    }
                }
                if (namedRec) return;   // 无法按键解析出 record 字段：不改写节点
            }
            // #1：显式 Optional<X> 注解的 some(record) 实参下钻（与 OptionalSemType
            // 分支对齐）：否则 some({...}) 的 record 字面量实参 canonicalName
            // 不传播，genRecordExpr 退化为 designated initializer。从 resolvedName
            // 提取元素类型（RecordSemType/GenericSemType 均可经符号表解析）下钻。
            // #6：some(ListExpr) 同样下钻（elemTy 为 ListSemType，复用 ListExpr 分支
            // 逐元素传播），否则 `Optional<[Point]> = some([{..}])` 列表元素 canonicalName
            // 缺失。
            // Phase 2-③：some(some(...)) 嵌套同样下钻（isSomeDescendArg）——否则内层
            // record canonicalName 缺失，genRecordExpr 退化为 designated init。
            if (gs->name == "Optional") {
                if (auto* call = dynamic_cast<const CallExpr*>(&expr);
                    call && call->args.size() == 1 && call->args[0]
                    && isSomeDescendArg(call->args[0].get())) {
                    if (auto* id = dynamic_cast<const Identifier*>(call->callee.get());
                        id && id->name == "some") {
                        auto elemTy = elemTypeOf(type);
                        if (!dynamic_cast<const ErrorSemType*>(elemTy.get())) {
                            // 保活后下钻：elemTy 是局部对象，其内部的递归传播
                            // （叶节点/ListExpr 分支）会把 type 指针裸存到 inferredType，
                            // 不保活则悬垂（2026-08-26 unwrap 修复后 RecordSemType 元素
                            // 使该路径暴露）
                            typeStore_.push_back(elemTy->clone());
                            propagateCanonicalName(*call->args[0], typeStore_.back().get());
                        }
                    }
                }
                // G1 现象 B：裸 ListExpr 直接下钻（显式 `Optional<[Point]>` 目标的列表
                // 实参/初始化器，如 take_opt_list([{..}]) / let o: Optional<[Point]> =
                // [{..}]）——否则 ListExpr.inferredType 被改写为 GenericSemType{Optional}，
                // genListExpr 读不到 ListSemType、列表元素 canonicalName 缺失退化为
                // designated init。与 OptionalSemType 分支（L1237-1240）对齐：把
                // ListExpr 下钻到元素类型（ListSemType，其 ListExpr 分支逐元素传播）。
                if (auto* listExpr = dynamic_cast<const ListExpr*>(&expr)) {
                    auto elemTy = elemTypeOf(type);
                    if (!dynamic_cast<const ErrorSemType*>(elemTy.get())) {
                        typeStore_.push_back(elemTy->clone());
                        propagateCanonicalName(*listExpr, typeStore_.back().get());
                    }
                    return;
                }
            }
            // #1：Identifier 保留自身类型（符号表类型），不被 GenericSemType{Optional}
            // 覆盖——否则 `Optional<X> = p`（p 为 Point）与 `Optional<X> = x`
            // （x 为 Optional 变量）的 p/x 推断类型被改写成相同的 GenericSemType{Optional}，
            // CodeGen 无法区分「record→view/裸值装箱」与「已是 Optional 值防二次装箱」。
            // 与 OptionalSemType 分支（L986-987）/ 叶节点（L1023）的 Identifier 保留一致。
            // IndexExpr / MemberAccessExpr 同样保留真实元素/字段类型（inferIndexExpr /
            // inferMemberAccess 结果，即 CodeGen 求值结果 C++ 类型）——被 Optional 目标
            // 改写会掩盖「a[i] / h.opt 求值结果已是 Optional 或仍是裸 X」的事实，使
            // CodeGen isAlreadyOptionalValue 对非 Optional 元素下标误判"已是 Optional"
            // 直通裸 X*（防二次装箱判定依赖该真实类型）。
            if (!dynamic_cast<const Identifier*>(&expr)
                && !dynamic_cast<const IndexExpr*>(&expr)
                && !dynamic_cast<const MemberAccessExpr*>(&expr)
                && !isNamedRecordExpr(expr))
                const_cast<ASTNode&>(expr).inferredType = type;
            return;
        }
        auto* sym = symtab_.lookup(gs->name);
        if (sym && sym->kind == SymKind::TypeAlias && sym->type) {
            propagateCanonicalName(expr, sym->type.get());
            return;
        }
        // FC4-2（G2/N-20）：具名 RecordExpr 保留自身 inferredType（不被未绑定泛型形参 T
        //   覆盖）；匿名 record 保持原有期望标注。
        if (!isNamedRecordExpr(expr))
            const_cast<ASTNode&>(expr).inferredType = type;
        return;
    }

    // UnionSemType：试每个变体，取第一个形态可匹配的（如 children: [Tree<T>] | T）
    // 只传播与表达式形态匹配的变体：RecordExpr 匹配 record/泛型变体，ListExpr 匹配 list 变体；
    // 其他表达式（int/string 字面量等）不改写 inferredType——否则 int | [int] 中 [1,2]
    // 会被错误标注为 int 变体，导致 CodeGen 隐式装箱选错变体索引
    if (auto* us = dynamic_cast<const UnionSemType*>(type)) {
        // #4：联合含 None 变体时，none()（CallExpr）→ 标注 NoneSemType——否则字段
        // none() 推断保持 Optional<error>，CodeGen genUnionBoxing 的
        // mapSemType(OptionalSemType{Error}) 报 error_type（形态 B：Node|None /
        // channel<int>|None 等不折叠 UnionSemType 字段）。与 isAssignable 对
        // Union+None 的放行（SemAnalyzer.cpp:589-595）对齐。
        if (auto* call = dynamic_cast<const CallExpr*>(&expr);
            call && call->args.empty()) {
            if (auto* id = dynamic_cast<const Identifier*>(call->callee.get());
                id && id->name == "none") {
                for (auto& v : us->variants) {
                    if (v && dynamic_cast<const NoneSemType*>(v.get())) {
                        const_cast<ASTNode&>(expr).inferredType = v.get();
                        return;
                    }
                }
            }
        }
        // FC4-2（G2/N-10、N-23）：具名 RecordExpr 不再取「第一个 shape 匹配变体」——
        //   按自身 record 身份（canonicalName / resolvedName 判等）在变体中找匹配；
        //   匹配后仅按该变体下钻字段（RecordExpr / GenericSemType 分支均不改写节点
        //   inferredType）；找不到匹配也不改写，交给 Sema 报类型不匹配。
        //   匿名 record（typeName 空）保持原「首 shape 匹配」逻辑。
        const bool namedRec = isNamedRecordExpr(expr);
        const std::string selfId = namedRec ? namedRecordExprIdentity(expr) : std::string();
        for (auto& v : us->variants) {
            if (!v) continue;
            bool shapeMatch =
                (dynamic_cast<const RecordExpr*>(&expr) &&
                 (dynamic_cast<const RecordSemType*>(v.get()) ||
                  dynamic_cast<const GenericSemType*>(v.get())))
                || (dynamic_cast<const ListExpr*>(&expr) &&
                    dynamic_cast<const ListSemType*>(v.get()));
            if (shapeMatch) {
                if (namedRec && dynamic_cast<const RecordExpr*>(&expr)) {
                    const std::string vid = recordTypeIdentity(v.get());
                    if (selfId.empty() || vid.empty() || selfId != vid) continue;
                }
                propagateCanonicalName(expr, v.get());
                return;
            }
        }
        return;
    }

    // OptionalSemType（T | None 折叠 / Optional<T> 上下文）：record 字面量下钻
    // elementType 传播 canonicalName（否则被覆盖为 OptionalSemType，genRecordExpr
    // 取不到具体类型退化为 designated initializer）；some(record) 实参同样下钻；
    // Identifier 保持原样（类型来自符号表），其余表达式保持 OptionalSemType 标注
    if (auto* os = dynamic_cast<const OptionalSemType*>(type)) {
        if (os->elementType) {
            if (auto* recExpr = dynamic_cast<const RecordExpr*>(&expr)) {
                // FC4-2（G2，Optional 同类加固）：具名 record 仅自身身份与 elementType
                //   identity 一致时下钻字段；不改写节点 inferredType；不一致直接返回
                //   （Sema 提交点报类型错）。匿名 record 保持原逻辑。
                if (!recExpr->typeName.empty()) {
                    const std::string selfId = namedRecordExprIdentity(expr);
                    const std::string elemId = recordTypeIdentity(os->elementType.get());
                    if (selfId.empty() || elemId.empty() || selfId != elemId) return;
                }
                propagateCanonicalName(expr, os->elementType.get());
                return;
            }
            // #6：some(record)/some(list) 实参下钻——some(ListExpr) 时 os->elementType
            // 为 ListSemType，复用 ListExpr 分支逐元素传播
            // Phase 2-③：some(some(...)) 嵌套同样下钻（isSomeDescendArg）
            if (auto* call = dynamic_cast<const CallExpr*>(&expr);
                call && call->args.size() == 1 && call->args[0]
                && isSomeDescendArg(call->args[0].get())) {
                if (auto* id = dynamic_cast<const Identifier*>(call->callee.get());
                    id && id->name == "some") {
                    propagateCanonicalName(*call->args[0], os->elementType.get());
                }
            }
            // #6（C10/C13）：`[Point]|None = [{..},{..}]` 折叠为 Optional<[Point]>，
            // ListExpr 直接（非 some 包裹）下钻到列表逐元素；否则 inferredType 被
            // 覆盖为 OptionalSemType、元素 canonicalName 缺失 → genListExpr 读不到
            // 列表类型退化为 designated init。
            if (auto* listExpr = dynamic_cast<const ListExpr*>(&expr)) {
                propagateCanonicalName(*listExpr, os->elementType.get());
                return;
            }
        }
        // IndexExpr / MemberAccessExpr 保留真实元素/字段类型（同 GenericSemType 分支），
        // 不被 Optional 目标改写——否则 `o: Point|None = a[i]`（a: [Point]）的 a[i] 被
        // 改写为 OptionalSemType，CodeGen 误判"已是 Optional"直通裸 Point*。
        if (!dynamic_cast<const Identifier*>(&expr)
            && !dynamic_cast<const IndexExpr*>(&expr)
            && !dynamic_cast<const MemberAccessExpr*>(&expr))
            const_cast<ASTNode&>(expr).inferredType = type;
        return;
    }

    // ConditionalExpr：分支下钻（#1，决策 A）——`let p: Point = flag ? {..} : {..}`
    // 等场景：期望类型传播到两分支的匿名 record（inferConditional 推断期已带期望，
    // 此处是提交点/下钻路径再次写入 canonicalName 的兜底），并把整体标注为期望类型
    if (auto* cond = dynamic_cast<const ConditionalExpr*>(&expr)) {
        if (cond->thenBranch) propagateCanonicalName(*cond->thenBranch, type);
        if (cond->elseBranch) propagateCanonicalName(*cond->elseBranch, type);
        const_cast<ASTNode&>(expr).inferredType = type;
        return;
    }

    // RecordExpr 匹配 RecordSemType ↔ 标注 + 传播到字段
    if (auto* recExpr = dynamic_cast<const RecordExpr*>(&expr)) {
        if (auto* rs = dynamic_cast<const RecordSemType*>(type)) {
            if (!recExpr->typeName.empty()) {
                // FC4-2（G2）：具名 record 字面量的真实类型由自身决定，绝不改写 inferredType；
                //   仅当自身身份 == 目标 record 身份时按目标字段下钻嵌套字段（Sema 另行
                //   在提交点做类型兼容检查，不一致不改写节点）。
                const std::string selfId = namedRecordExprIdentity(expr);
                if (selfId.empty() || rs->canonicalName.empty()
                    || selfId != rs->canonicalName)
                    return;
                for (auto& f : recExpr->fields) {
                    for (auto& ft : rs->fields) {
                        if (f.name == ft.name && f.value) {
                            if (ft.type)
                                propagateCanonicalName(*f.value, ft.type.get());
                            break;
                        }
                    }
                }
                return;
            }
            // 匿名 record：保持既有「期望类型标注 + 字段下钻」逻辑。
            if (!rs->canonicalName.empty()) {
                // 保活后再写入 inferredType：type 可能来自调用方局部对象
                // （如 elemTypeOf 的返回值，仅临时持有），裸存会悬垂
                typeStore_.push_back(rs->clone());
                const_cast<RecordExpr*>(recExpr)->inferredType = typeStore_.back().get();
            }
            for (auto& f : recExpr->fields) {
                for (auto& ft : rs->fields) {
                    if (f.name == ft.name && f.value) {
                        if (ft.type)
                            propagateCanonicalName(*f.value, ft.type.get());
                        break;
                    }
                }
            }
        }
        return;
    }

    // ListExpr 匹配 ListSemType ↔ 传播到每个元素
    if (auto* listExpr = dynamic_cast<const ListExpr*>(&expr)) {
        const_cast<ListExpr*>(listExpr)->inferredType = type;
        if (auto* ls = dynamic_cast<const ListSemType*>(type)) {
            for (auto& elem : listExpr->elements) {
                if (elem) propagateCanonicalName(*elem, ls->elementType.get());
            }
        }
        return;
    }

    // 叶节点：仅标注 inferredType（Identifier 除外——其类型来自符号表，
    // 若被声明类型改写会丢失 record 具体类型；CodeGen 接口视图绑定
    // （genLetStmt §3.10）依赖 initializer 保持 RecordSemType 以识别 record 指针）
    if (dynamic_cast<const Identifier*>(&expr)) return;
    // feature-06（阶段 C）：目标为裸 Callable（CallableSemType）时，闭包字面量
    // （FunExpr）叶节点保留自身推断的 FuncSemType——闭包的"值形态"由自身结构决定
    //（genExpr 产 CallableObj 派生指针），不能被改写为 CallableSemType：否则
    // CodeGen genErasedInitValue 见 CallableSemType 走"erased 值拷贝透传"分支，
    // 闭包字面量缺 CallableErased 包装（CallableObj* 赋 CallableErased* 坏 C++）。
    // 与 Identifier/IndexExpr/MemberAccessExpr 同族：表达式真实类型由自身决定，
    // 期望类型的宽化（origins）只写符号表（checkLetDecl 传播点 1），不改写节点。
    // bug-219（2026-12-20）：**MemberAccessExpr 同族豁免也要落地**——原先只豁免
    // FunExpr，`let c: Callable = p.to_string` / `= lib.inc` / `= math.sqrt` /
    // `= lib.Pair` 等「函数形态引用」（方法值 / 别名命名空间函数值 / 构造器值 /
    // 内置模块成员值）的 inferredType 被覆盖成 CallableSemType，丢掉真实 FuncSemType
    // ⇒ CodeGen `genErasedInitValue` 进「erased 值拷贝透传」分支，生成裸成员指针 /
    // `lib->inc` 坏 C++（`CallableErased* = p.get()->to_string`）。保留表达式自身的
    // FuncSemType（期望类型宽化仍只写符号表/目标位），CodeGen 才能识别形态并包装。
    // 仅限 MemberAccessExpr：Identifier 已有自身豁免（上文）、FunExpr 已豁免；
    // IndexExpr / 其它叶节点保持既有行为（不属本缺陷形态，零回归）。
    if (dynamic_cast<const CallableSemType*>(type)
        && (dynamic_cast<const FunExpr*>(&expr) || dynamic_cast<const MemberAccessExpr*>(&expr)))
        return;
    const_cast<ASTNode&>(expr).inferredType = type;
}

} // namespace Aura
