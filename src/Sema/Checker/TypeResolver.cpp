#include "Sema/SemAnalyzer.h"

namespace Aura {

// ============================================================
// bug-129（B2）：**真泛型**内置容器的白名单（带类型实参合法）
// ------------------------------------------------------------
// 背景：`semTypeFromAuraName` 对 `Callable`/`Any` 特判（CallableSemType / AnySemType），
//   对其余内置类型（含 `Type/Field/Method/Entry/Config/VariantSpec`）**一律**返回
//   `GenericSemType{name}`（`SemTypeUtils.cpp:114-118`）——而真泛型容器（Optional /
//   Iterator / channel / sync.Channel）也是同一表示 ⇒ **不能**用「result 是否
//   GenericSemType」当放行判据（那会把 `Type<int>` 一起放行）。
// 事实来源（BuiltinRegistry types_ 表 + 全仓 Aura 源码扫描）：Aura 侧用 `<...>` 实参的
//   内置容器只有这四个；数组是 `[T]` 语法、不入表。
// ============================================================
namespace {
const std::set<std::string> kGenericBuiltinTypes = {
    "Optional", "Iterator", "channel", "sync.Channel",
};
} // namespace

// ============================================================
// AST 类型 → 语义类型
// ============================================================

std::unique_ptr<SemType> SemAnalyzer::resolveType(const TypeExpr& astType) {
    if (auto* n = dynamic_cast<const NamedType*>(&astType)) {
        std::string fullName = n->name;
        if (!n->namespacePrefix.empty())
            fullName = n->namespacePrefix[0] + "." + n->name;
        auto result = resolveNamedType(fullName);
        // sync 命名空间限定的内置类型（如 sync.Mutex）：
        // BuiltinRegistry 中只注册 "Mutex"，需用 n->name 再查一次
        if (dynamic_cast<const ErrorSemType*>(result.get()) &&
            n->namespacePrefix.size() == 1 && n->namespacePrefix[0] == "sync") {
            result = resolveNamedType(n->name);
        }
        // 未找到类型 → 报错。
        // 基础类型（int/float/bool/string/None）与内置具体类型（registry 的
        // `BuiltinPrim::Other`：Io / Path / Mutex / VariantSpec …）都会被
        // `resolveNamedType` 命中（`SemTypeUtils.cpp:429-432` 的 registry 优先），
        // 正常到不了这里；下面的排除只是兜底。
        // bug-136 收口：`Io`/`Path` 的手写排除改走**单点谓词**（BuiltinRegistry.h），
        // 不再维护第二份内置类型名单。
        if (dynamic_cast<const ErrorSemType*>(result.get()) &&
            fullName != "None" && fullName != "int" && fullName != "float" &&
            fullName != "bool" && fullName != "string" &&
            !isBuiltinConcreteTypeName(fullName)) {
            error(n->line, n->col, "undefined type '" + fullName + "'");
        }
        // 若有名称类型且有泛型实参（如 Tree<int>），用 substitute 将泛型形参替换为实参
        if (!n->typeArgs.empty()) {
            auto* sym = symtab_.lookup(fullName);
            // feature-21 Phase 7：interface 实例化的 where 检查（`Box<Point>` 且 Point 未实现界）
            if (sym && sym->kind == SymKind::Interface && sym->where && !n->typeArgs.empty()) {
                std::map<std::string, std::unique_ptr<SemType>> map;
                for (size_t k = 0; k < sym->typeParams.size() && k < n->typeArgs.size(); ++k) {
                    if (!n->typeArgs[k]) continue;
                    if (dynamic_cast<const GenericTypeRef*>(n->typeArgs[k].get())) continue;
                    map[sym->typeParams[k]] = resolveType(*n->typeArgs[k]);
                }
                if (!map.empty())
                    evaluateWhere(*sym->where, map, *n, /*quiet=*/false, sym->originModule);   // NamedType : TypeExpr : ASTNode ✓
            }
            if (sym && sym->kind == SymKind::TypeAlias && !sym->typeParams.empty()) {
                // 泛型实参数必须与声明一致（缺省/多余均报错，D4）
                if (n->typeArgs.size() != sym->typeParams.size()) {
                    error(*n, "type '" + n->name + "' expects "
                          + std::to_string(sym->typeParams.size())
                          + " type argument(s), got " + std::to_string(n->typeArgs.size()));
                }
                // 用户自定义泛型：applyTypeArgs 替换形参为实参 + materializeCanonicalName
                result = applyTypeArgs(std::move(result), *sym, n->typeArgs);
                materializeCanonicalName(result, *n);
            } else if (auto* is = dynamic_cast<InterfaceSemType*>(result.get())) {
                // 泛型接口实例化（如 Comparable<Point>）：resolveNamedType 返回
                // InterfaceSemType（name 仅基名），此处填充 typeArgs 供 CodeGen
                // mapSemType 生成完整 C++ 类型名（Comparable<Point*>）。
                // 实参数与接口 typeParams 一致性由 DeclChecker 接口声明阶段检查。
                for (auto& a : n->typeArgs)
                    is->typeArgs.push_back(a ? resolveType(*a) : ErrorSemType::make());
            } else if (kGenericBuiltinTypes.contains(fullName)) {
                // 内置泛型（如 sync.Channel<int> / channel<int> / Optional<T> / Iterator<T>）：
                // result 为 GenericSemType 无 typeParams 可替换，仅设置 resolvedName 供
                // CodeGen / for-in 提取元素类型
                materializeCanonicalName(result, *n);
            } else if (BuiltinRegistry::get().findType(fullName)
                       || BuiltinRegistry::get().findType(n->name)) {
                // ============================================================
                // bug-129（B2）：内置**非泛型**类型带类型实参 ⇒ 编译期报错。
                // ------------------------------------------------------------
                // 修前：`Callable<int>` 的 `<int>` 被 `semTypeFromAuraName` 静默丢弃
                //   （`SemTypeUtils.cpp:98-101` 对名字 "Callable" 无条件返回 CallableSemType），
                //   `Type<int>`/`Field<int>` 等则走 materializeCanonicalName 拼出
                //   `aura_rt::reflect::Type<int>` —— 二者都产出**坏 C++ 或错语义**且零诊断
                //   （s6-fix3 实测：`Callable<int>` 产物 `CallableErased<int32_t>*` ⇒ g++
                //   `error: 'aura_rt::CallableErased' is not a template`）。
                // 判据：命中 BuiltinRegistry 且**不在** kGenericBuiltinTypes 白名单 ⇒
                //   该内置类型不接受类型实参。真泛型容器走上一分支（白名单），
                //   用户泛型 record/别名与泛型接口走上方 TypeAlias / InterfaceSemType 分支。
                // 位置指向类型标注节点（用户写法），文案给出实参个数。
                // 去重：同一 NamedType 节点在声明期会被 resolveType 多次
                //（占位符号 / 初始化器推断 / 声明类型解析）⇒ 只报一次
                //（与 p0ReportedVariants_ 同款；否则实测同位置 2 条）
                // ============================================================
                if (reportedBuiltinTypeArgs_.insert(static_cast<const TypeExpr*>(n)).second) {
                    error(*n, "'" + n->name + "' expects 0 type arguments (got "
                          + std::to_string(n->typeArgs.size()) + ")");
                }
            } else {
                // 其余（未命中 registry 的自定义类型/未解析类型）：保持既有兜底行为
                // （ErrorSemType / 其它形态在 materializeCanonicalName 内自然跳过）
                materializeCanonicalName(result, *n);
            }
        }
        // 🔴 批 6（B2）跨模块（导入）enum 的 SemType **传递**（change.md §4.9.4-L18）：
        //   把 enum 的 `EnumSemType`（**符号表持有的对象**，与 `Symbol::type` 同一身份）
        //   回填到**类型标注节点**上 —— 与 `TypeDecl::inferredType`（`declareEnumDecl`，
        //   DeclChecker.cpp:517-529）完全同款的一跳，供 CodeGen 认出「该标注是 enum ⇒ 值类型」。
        //   为什么必须回填（实读依据）：导入 enum 的 `TypeDecl` **不在**本单元的 AST 里
        //   （`importExports` 只注入符号：SemAnalyzer.cpp:249-257 `symtab_.defineGlobal`，
        //    `program.decls` 无依赖模块声明）⇒ CodeGen 第一遍扫 `TypeDecl` **看不到**它；
        //   本单元里唯一承载「该 enum」身份的 AST 位置就是这些类型标注节点。
        //   ⚠️ 窄守卫：**只**回填 enum（其它类型零行为变化；已有读取点
        //      `DeclFun.cpp:154` 读形参标注的 `inferredType`）。
        //   ⚠️ 只写符号表持有的指针（`sym->type.get()`）：`result` 是 caller 拥有的克隆，
        //      写它会在 CodeGen 期悬垂（`TypeDecl::inferredType` 的先例同理，写 `existing->type`）。
        // 批 B（B1，2026-12-14）：回填**推广到「导入」Record / Interface**。
        //   导入的 record / interface 不在本单元的 `program.decls` 里 ⇒ CodeGen 的
        //   `registeredTypes_` / `interfaceNames_`（只收本模块）判断不到 ⇒
        //   `DeclTParams.cpp` 会把签名里的它们当**泛型形参**（实测伪
        //   `template<class Ifacy, class Rec> use(...)`）。
        //   回填后 DeclTParams 的 `dynamic_cast<RecordSemType/InterfaceSemType>(inferredType)`
        //   能认出「这是已知类型、不是形参」。
        //   ⚠️ 只写符号表持有的指针（同下方 enum 的注释：写 `result` 克隆会悬垂）。
        //   🔴 收窄（Lead 复核，2026-12-14）：**仅导入符号回填**（`esym->isImported`）——
        //      本地类型零行为变化（因形参 inferredType 会进入 metadata 物化判定：
        //      `CodeGen.cpp:1001-1005` 的既有契约是「Sema 不把**形参** TypeExpr 的解析结果
        //      写回 inferredType」；本地 record（`esym->type` 非空、`isImported==false`）
        //      回填后 `semTypeOfDeclType` 物化成功 ⇒ prune 护栏前提被破坏 ⇒
        //      `CodeGenMeta.PruneDropsSymbolWithoutThunk` / `Meta.PruneKeepsFrameNumbering`
        //      转红）。本地 record/interface 在 `DeclTParams.cpp:69` 已由
        //      `registeredTypes_` / `interfaceNames_` 排除，本就不需要这半边回填。
        //      enum 分支保持历史行为（本地/导入都回填，**不动**）。
        const bool resultIsEnum = dynamic_cast<const EnumSemType*>(result.get()) != nullptr;
        if (resultIsEnum
            || dynamic_cast<const RecordSemType*>(result.get())
            || dynamic_cast<const InterfaceSemType*>(result.get())) {
            auto* esym = symtab_.lookup(fullName);
            const bool importedOnly = !resultIsEnum && esym && esym->isImported;
            if (esym && esym->type && (resultIsEnum || importedOnly)) {
                const SemType* src = esym->type.get();
                const bool sameKind = resultIsEnum
                    ? dynamic_cast<const EnumSemType*>(src) != nullptr
                    : (dynamic_cast<const RecordSemType*>(src) != nullptr
                       || dynamic_cast<const InterfaceSemType*>(src) != nullptr);
                if (sameKind)
                    const_cast<NamedType*>(n)->inferredType = src;
            } else if (importedOnly && esym->kind == SymKind::Interface) {
                // 批 B（B1，2026-12-14）：**interface 符号的 `type` 恒为空**（bug-147 约定：
                //   接口由 resolveNamedType 现场构造 InterfaceSemType，不挂在符号上；
                //   SemAnalyzer.cpp:325 / SemAnalyzer.cpp:521 两条注释明确此约定）⇒
                //   上面的 `esym->type` 分支对 interface 永远落空，`inferredType` 回填失败，
                //   DeclTParams 仍把签名里的导入 interface 当泛型形参
                //   （实测 `template<class Ifacy> use(Rec*, Ifacy)`）。
                //   这里用既有保活容器 `typeStore_` 存一份 clone 并回填指针（与 BodyChecker
                //   P1-2 的 returnType->inferredType 同款保活口径；不写 result 克隆本身，
                //   它随后会被 move 走）。`importedOnly` 保证**只动导入的** interface。
                typeStore_.push_back(result->clone());
                const_cast<NamedType*>(n)->inferredType = typeStore_.back().get();
            }
        }
        return result;
    }
    if (auto* l = dynamic_cast<const ListType*>(&astType)) {
        auto t = std::make_unique<ListSemType>();
        t->elementType = l->elementType ? resolveType(*l->elementType) : ErrorSemType::make();
        return t;
    }
    if (auto* r = dynamic_cast<const RecordType*>(&astType)) {
        auto t = std::make_unique<RecordSemType>();
        for (auto& f : r->fields) {
            t->fields.push_back({f.name, f.type ? resolveType(*f.type) : ErrorSemType::make()});
        }
        return t;
    }
    if (auto* tp = dynamic_cast<const TupleTypeExpr*>(&astType)) {
        // 防御性报错：Tuple2~Tuple8 上限 8（§5 风险表已承诺）
        if (tp->elementTypes.size() > 8) {
            error(astType, "tuple type supports at most 8 elements, got " +
                  std::to_string(tp->elementTypes.size()));
        }
        auto t = std::make_unique<RecordSemType>();
        t->isTuple = true;
        for (size_t i = 0; i < tp->elementTypes.size(); ++i) {
            t->fields.push_back({"_" + std::to_string(i),
                tp->elementTypes[i] ? resolveType(*tp->elementTypes[i]) : ErrorSemType::make()});
        }
        return t;
    }
    if (auto* u = dynamic_cast<const UnionType*>(&astType)) {
        // 批 C（C3，2026-12-14）：**先解析 + 按 equals 去重**（`int | int` ⇒ `int`）——
        //   原实现把 AST 的 u->types 原样展开 ⇒ `UnionSemType{int, int}` ⇒
        //   `let u: int | int = 1` 生成 `aura_rt::ValueVariant<int, int>`（g++ 坏 C++：
        //   `conversion from 'int' to non-scalar type 'ValueVariant<int, int>' required`）。
        //   表达式路径（mergeAnyListElem，ExprInfer.cpp:75-87）早已「去重 + 折叠单成员」，
        //   类型标注路径缺。去重后：
        //     · 单成员 ⇒ 归一化为该类型本身（`int | int` ≡ `int`，非 union/非 Optional）；
        //     · 多成员 ⇒ 以去重后的列表继续既有流程（None 折叠 / P0 校验 / 构造 UnionSemType）。
        //   `uniqAst` 与 `uniq` 平行：供 P0 报错定位（原用 AST TypeExpr 指针）+
        //   `p0ReportedVariants_` 的 AST 节点去重 key（同节点多次 resolve 只报一次）。
        std::vector<std::unique_ptr<SemType>> uniq;
        std::vector<const TypeExpr*> uniqAst;
        for (auto& v : u->types) {
            auto vt = v ? resolveType(*v) : ErrorSemType::make();
            bool dup = false;
            for (auto& w : uniq) if (w && vt && w->equals(*vt)) { dup = true; break; }
            if (dup) continue;
            uniq.push_back(std::move(vt));
            uniqAst.push_back(v.get());
        }
        if (uniq.size() == 1 && uniq[0]) return std::move(uniq[0]);
        // P3a：`T | None`（恰 2 变体、其一为 None、另一为堆类型）折叠为 Optional<T>
        // （顺序无关：None 在前/在后均折叠；全值联合如 int | None 不折叠，保持 std::variant）
        // None 判定：原用 AST NamedType `name=="None"`；此处用 SemType 形态（NoneSemType
        //   —— resolveType("None") 即 NoneSemType），等价且兼容去重后的列表。
        if (uniq.size() == 2) {
            bool aIsNone = dynamic_cast<const NoneSemType*>(uniq[0].get()) != nullptr;
            bool bIsNone = dynamic_cast<const NoneSemType*>(uniq[1].get()) != nullptr;
            if (aIsNone != bIsNone) {  // 恰一个为 None
                const size_t otherIdx = aIsNone ? 1 : 0;
                auto& other = uniq[otherIdx];
                if (other) {
                    auto* ot = other.get();
                    // 🔴 I-1：enum 不得与 None 组成联合 —— 会被折叠成 Optional（语义漂移：
                    //    形态 1 是整数 tag，Optional 是堆指针装箱），且现状**无任何诊断**。
                    //    拦截并报错，且不折叠（落到下方通用 UnionSemType 构造路径）。
                    if (dynamic_cast<const EnumSemType*>(ot)) {
                        // 🔴 feature-20 批 3（C13 / D-B2-3 主 Agent 裁定）：**接同一去重表** ——
                        //    该类型标注在 Sema 里会被解析两次（占位符号 + 显式标注）⇒ 不接去重时
                        //    同一错误报两条（批 2 实测 `Compilation failed with 2 error(s)`，
                        //    两条消息完全相同）。去重机制 = P0 路径既有的 `p0ReportedVariants_`
                        //    （AST 节点集，见本文件下方 P0 分支）⇒ 保持既有「一错一条」纪律。
                        if (p0ReportedVariants_.insert(uniqAst[otherIdx]).second)
                            error(*uniqAst[otherIdx], "enum type '" + ot->toString() +
                                  "' cannot form a union with 'None' (it would be silently "
                                  "collapsed to Optional); use an explicit enum variant for "
                                  "the empty case instead");
                    } else if (unionVariantGcUnsafe(*ot)) {
                        return OptionalSemType::make(std::move(other));
                    }
                }
            }
        }
        // P0 防崩（P3b 后收窄）：仅拦截 Variant 存储不支持的类型（function/接口/嵌套联合）；
        // 其余含堆变体（string/record/list）已由 aura_rt::Variant<T...> GC 封装放行（P1/P3b）
        auto t = std::make_unique<UnionSemType>();
        for (size_t i = 0; i < uniq.size(); ++i) {
            auto& vt = uniq[i];
            const TypeExpr* astV = uniqAst[i];
            // P0 去重：同一变体 AST 节点被多次 resolve（如 checkLetDecl 占位 + 显式类型）
            // 时只报一次错（C3 去重后同一语义变体只留首个，报错随之每语义一份）
            if (vt && variantStorageUnsafe(*vt) && astV &&
                p0ReportedVariants_.insert(astV).second)
                error(*astV, "union variant '" + vt->toString() +
                    "' is not supported in a union; "
                    "function/interface/nested-union variants cannot be stored safely "
                    "(Variant<T...> supports single-pointer and POD variants)");
            t->variants.push_back(std::move(vt));
        }
        return t;
    }
    if (auto* fn = dynamic_cast<const FunctionType*>(&astType)) {
        auto t = std::make_unique<FuncSemType>();
        for (auto& p : fn->paramTypes) {
            t->paramTypes.push_back(p ? resolveType(*p) : ErrorSemType::make());
        }
        t->returnType = fn->returnType ? resolveType(*fn->returnType) : nullptr;
        t->throws = fn->throws;
        return t;
    }
    if (auto* g = dynamic_cast<const GenericTypeRef*>(&astType)) {
        auto t = std::make_unique<GenericSemType>();
        t->name = g->name;
        return t;
    }
    return ErrorSemType::make();
}

// ============================================================
// bug-09 止血：语句树内 TypeExpr 收集遍历器
//
// forEachIfaceNamedRef 是 TypeExpr 树遍历器（只认 NamedType/ListType/RecordType/
// UnionType/FunctionType/TupleTypeExpr 六种），不接受 BlockStmt——接口默认方法体是
// 语句/表达式树，类型引用藏在 LetStmt 类型标注等处。止血须先收集语句树内所有
// TypeExpr 出现点，再逐个调 forEachIfaceNamedRef。
//
// 收集点清单（语句/表达式树中 TypeExpr 的出现位置）：
//   ① LetDecl.type（let b: B = ...）
//   ② ConstDecl.type（const c: B = ...）
//   ③ FunExpr.params[i].type / FunExpr.returnType（闭包参数/返回类型标注）
//   ④ SpawnStmt.params[i].type（spawn 闭包参数标注）
//   ⑤ CallExpr.typeArgs（调用点显式泛型实参，如 foo<B>(...)）
//   内嵌块（if/while/for/loop/try/sync/sync-for/lock/match）递归进入其条件与体。
//
// 「非类型位置的接口名不拦」边界（防过度拦截）：方法体内接口方法名调用（x.foo() 的
// foo）、普通标识符、record 字面量字段名等不是类型引用——本遍历器只处理上述类型
// 位置，表达式中的 Identifier/方法名（callee/member/method 名）不视为类型引用；
// 接口不能构造，B(...) 构造调用（B 出现在 callee 位置）不在收集点内，可豁免。
// ============================================================
namespace {

void collectTypeExprsInStmt(const Stmt& stmt,
                            const std::function<void(const TypeExpr&)>& fn);
void collectTypeExprsInExpr(const ASTNode& expr,
                            const std::function<void(const TypeExpr&)>& fn);

void collectTypeExprsInStmt(const Stmt& stmt,
                            const std::function<void(const TypeExpr&)>& fn) {
    if (auto* b = dynamic_cast<const BlockStmt*>(&stmt)) {
        for (auto& s : b->stmts) if (s) collectTypeExprsInStmt(*s, fn);
        return;
    }
    // ① LetDecl.type / ② ConstDecl.type：类型标注
    if (auto* l = dynamic_cast<const LetDecl*>(&stmt)) {
        if (l->type) fn(*l->type);
        if (l->initializer) collectTypeExprsInExpr(*l->initializer, fn);
        return;
    }
    if (auto* c = dynamic_cast<const ConstDecl*>(&stmt)) {
        if (c->type) fn(*c->type);
        if (c->initializer) collectTypeExprsInExpr(*c->initializer, fn);
        return;
    }
    if (auto* r = dynamic_cast<const ReturnStmt*>(&stmt)) {
        if (r->expr) collectTypeExprsInExpr(*r->expr, fn);
        return;
    }
    if (auto* t = dynamic_cast<const ThrowStmt*>(&stmt)) {
        if (t->expr) collectTypeExprsInExpr(*t->expr, fn);
        return;
    }
    if (auto* e = dynamic_cast<const ExprStmt*>(&stmt)) {
        if (e->expr) collectTypeExprsInExpr(*e->expr, fn);
        return;
    }
    if (auto* i = dynamic_cast<const IfStmt*>(&stmt)) {
        if (i->condition) collectTypeExprsInExpr(*i->condition, fn);
        if (i->thenBranch) collectTypeExprsInStmt(*i->thenBranch, fn);
        for (auto& ei : i->elseIfs) {
            if (ei.condition) collectTypeExprsInExpr(*ei.condition, fn);
            if (ei.body) collectTypeExprsInStmt(*ei.body, fn);
        }
        if (i->elseBranch) collectTypeExprsInStmt(*i->elseBranch, fn);
        return;
    }
    if (auto* w = dynamic_cast<const WhileStmt*>(&stmt)) {
        if (w->condition) collectTypeExprsInExpr(*w->condition, fn);
        if (w->body) collectTypeExprsInStmt(*w->body, fn);
        return;
    }
    if (auto* f = dynamic_cast<const ForStmt*>(&stmt)) {
        if (f->iterable) collectTypeExprsInExpr(*f->iterable, fn);
        if (f->body) collectTypeExprsInStmt(*f->body, fn);
        return;
    }
    if (auto* o = dynamic_cast<const LoopStmt*>(&stmt)) {
        if (o->body) collectTypeExprsInStmt(*o->body, fn);
        return;
    }
    if (auto* t = dynamic_cast<const TryCatchStmt*>(&stmt)) {
        if (t->tryBody) collectTypeExprsInStmt(*t->tryBody, fn);
        if (t->catchBody) collectTypeExprsInStmt(*t->catchBody, fn);
        return;
    }
    if (auto* s = dynamic_cast<const SyncStmt*>(&stmt)) {
        if (s->body) collectTypeExprsInStmt(*s->body, fn);
        return;
    }
    if (auto* sf = dynamic_cast<const SyncForStmt*>(&stmt)) {
        if (sf->iterable) collectTypeExprsInExpr(*sf->iterable, fn);
        if (sf->body) collectTypeExprsInStmt(*sf->body, fn);
        return;
    }
    if (auto* sp = dynamic_cast<const SpawnStmt*>(&stmt)) {
        // ④ spawn 闭包参数标注
        for (auto& p : sp->params) if (p.type) fn(*p.type);
        if (sp->callExpr) collectTypeExprsInExpr(*sp->callExpr, fn);
        for (auto& sb : sp->body) if (sb) collectTypeExprsInStmt(*sb, fn);
        return;
    }
    if (auto* lk = dynamic_cast<const LockStmt*>(&stmt)) {
        for (auto& le : lk->lockExprs) if (le) collectTypeExprsInExpr(*le, fn);
        if (lk->body) collectTypeExprsInStmt(*lk->body, fn);
        return;
    }
    if (auto* m = dynamic_cast<const MatchStmt*>(&stmt)) {
        if (m->expr) collectTypeExprsInExpr(*m->expr, fn);
        for (auto& c : m->cases) {
            if (!c.body) continue;
            if (auto* cb = dynamic_cast<const BlockStmt*>(c.body.get()))
                collectTypeExprsInStmt(*cb, fn);
            else
                collectTypeExprsInExpr(*c.body, fn);
        }
        return;
    }
    // Break/Continue：无 TypeExpr 出现点
}

void collectTypeExprsInExpr(const ASTNode& expr,
                            const std::function<void(const TypeExpr&)>& fn) {
    // 闭包：参数/返回类型标注 + 体内部语句（递归）
    if (auto* fe = dynamic_cast<const FunExpr*>(&expr)) {
        // ③ 闭包参数/返回类型标注
        for (auto& p : fe->params) if (p.type) fn(*p.type);
        if (fe->returnType) fn(*fe->returnType);
        if (fe->body)
            for (auto& s : fe->body->stmts)
                if (s) collectTypeExprsInStmt(*s, fn);
        return;
    }
    if (auto* c = dynamic_cast<const CallExpr*>(&expr)) {
        // ⑤ 调用点显式泛型实参（类型位置；callee 名不视为类型引用——接口不能构造，B(...) 豁免）
        for (auto& ta : c->typeArgs) if (ta) fn(*ta);
        if (c->callee) collectTypeExprsInExpr(*c->callee, fn);
        for (auto& a : c->args) if (a) collectTypeExprsInExpr(*a, fn);
        return;
    }
    if (auto* b = dynamic_cast<const BinaryExpr*>(&expr)) {
        if (b->left) collectTypeExprsInExpr(*b->left, fn);
        if (b->right) collectTypeExprsInExpr(*b->right, fn);
        return;
    }
    if (auto* u = dynamic_cast<const UnaryExpr*>(&expr)) {
        if (u->operand) collectTypeExprsInExpr(*u->operand, fn);
        return;
    }
    if (auto* m = dynamic_cast<const MethodCallExpr*>(&expr)) {
        if (m->object) collectTypeExprsInExpr(*m->object, fn);
        for (auto& a : m->args) if (a) collectTypeExprsInExpr(*a, fn);
        return;
    }
    if (auto* ma = dynamic_cast<const MemberAccessExpr*>(&expr)) {
        if (ma->object) collectTypeExprsInExpr(*ma->object, fn);
        return;
    }
    if (auto* ix = dynamic_cast<const IndexExpr*>(&expr)) {
        if (ix->object) collectTypeExprsInExpr(*ix->object, fn);
        if (ix->index) collectTypeExprsInExpr(*ix->index, fn);
        return;
    }
    if (auto* as = dynamic_cast<const AssignExpr*>(&expr)) {
        if (as->target) collectTypeExprsInExpr(*as->target, fn);
        if (as->value) collectTypeExprsInExpr(*as->value, fn);
        return;
    }
    if (auto* e = dynamic_cast<const ErrorPropagationExpr*>(&expr)) {
        if (e->expr) collectTypeExprsInExpr(*e->expr, fn);
        return;
    }
    if (auto* p = dynamic_cast<const PipeExpr*>(&expr)) {
        if (p->left) collectTypeExprsInExpr(*p->left, fn);
        if (p->right) collectTypeExprsInExpr(*p->right, fn);
        return;
    }
    if (auto* cd = dynamic_cast<const ConditionalExpr*>(&expr)) {
        if (cd->cond) collectTypeExprsInExpr(*cd->cond, fn);
        if (cd->thenBranch) collectTypeExprsInExpr(*cd->thenBranch, fn);
        if (cd->elseBranch) collectTypeExprsInExpr(*cd->elseBranch, fn);
        return;
    }
    if (auto* l = dynamic_cast<const ListExpr*>(&expr)) {
        for (auto& e : l->elements) if (e) collectTypeExprsInExpr(*e, fn);
        return;
    }
    if (auto* r = dynamic_cast<const RecordExpr*>(&expr)) {
        for (auto& f : r->fields) if (f.value) collectTypeExprsInExpr(*f.value, fn);
        return;
    }
    // 字面量/Identifier：无 TypeExpr 出现点（非类型位置，不拦）
}

} // namespace

// ============================================================
// 接口符号注册（用户接口 + 内置 .aurai 接口共用）
//
// 声明顺序问题（problem.txt「接口声明中引用后置类型」）：接口方法签名引用声明在
// 其后的 record/类型别名/泛型 record（如 interface Getter { get() -> Wrapper } 且
// Wrapper 后置）时，被引用类型尚未 declareDecl 注册 → resolveType 报 undefined type。
// 对照 record 分支（TypeDecl，DeclChecker.cpp）先 defineGlobal 前向占位符再 resolveType，
// 接口无此前向机制（不对称）。修复：
//   1) 先注册接口符号（空方法集）——使方法签名可引用接口自身（接口自引用）；
//   2) 解析签名前对引用的未注册用户类型名前向占位注册（TypeAlias + resolvingTypes_，
//      仿 TypeDecl 前向占位）——resolveType 返回 GenericSemType 占位而非报 undefined；
//   3) declareTopLevel 末尾 finalizeInterfaceSignatures 二次解析所有接口方法签名，
//      此时后置类型已声明，占位 → 完整类型；未被真实声明覆盖的（真 undefined）
//      在 finalize 中报错。
// ============================================================
void SemAnalyzer::declareInterface(const InterfaceDecl& i) {
    Symbol sym;
    sym.kind = SymKind::Interface;
    sym.name = i.name;
    sym.isPublic = i.isPublic;  // Phase B
    sym.typeParams = i.typeParams;  // 泛型参数名（checkMethodBody substitute 用）
    // feature-21 Phase 7：interface 的泛型约束
    sym.where = i.where.get();
    // 先注册接口符号（空方法集）：使方法签名可引用接口自身（接口自引用，如
    // interface Node { next() -> Node }）——否则 resolveNamedType 在符号注册前
    // 查不到自身名 → 误报 undefined type。同名前向占位符（本接口方法签名引用后置
    // 类型时前向注册的 TypeAlias）在此被覆盖为 Interface。
    auto* existing = symtab_.lookupGlobal(i.name);
    if (existing) {
        bool isFwdPlaceholder = false;
        if (existing->kind == SymKind::TypeAlias && existing->type) {
            if (auto* g = dynamic_cast<const GenericSemType*>(existing->type.get()))
                isFwdPlaceholder = (g->name == i.name);
        }
        // 批 11-FIX：导入符号（非别名 import 同名）被本地 interface 遮蔽时整体替换为本地符号
        //   （isImported=false）——否则 summary builder 会跳过该符号（本地接口身份丢失/漏导出）。
        if (isFwdPlaceholder || existing->isImported) *existing = std::move(sym);   // 覆盖前向占位符/导入占位
        else                  (void)symtab_.defineGlobal(std::move(sym));  // 同名冲突：忽略（现状一致）
    } else {
        (void)symtab_.defineGlobal(std::move(sym));
    }
    // 解析方法签名并填充符号（allowForward=true：签名引用的未注册用户类型名
    // 做前向占位注册，declareTopLevel 末尾 finalize 二次解析为完整类型）
    resolveInterfaceMethods(i, true);
}

void SemAnalyzer::resolveInterfaceMethods(const InterfaceDecl& i, bool allowForward) {
    auto* sym = symtab_.lookupGlobal(i.name);
    if (!sym || sym->kind != SymKind::Interface) return;

    // 泛型参数先注册（方法签名可能引用 T，如 cmp(other: T)）
    symtab_.enterScope(ScopeKind::Function);
    for (auto& tp : i.typeParams) {
        Symbol tpSym;
        tpSym.kind = SymKind::GenericParam;
        tpSym.name = tp;
        symtab_.define(std::move(tpSym));
    }
    // bug-07：接口方法参数/返回直接写泛型函数类型（`f: fun(U)->U` / `-> fun(U)->U`）时，
    // 裸 U 须在 forEachIfaceNamedRef 前向占位之前注册为 GenericParam——否则
    // forwardRegisterIfaceType 把 U 占位为 TypeAlias（symtab 查无 → 占位），registerFuncType
    // Generics 对 TypeAlias 跳过（幂等）→ finalize 检查 ifaceFwdRefs_ 判定 U 为真 undefined
    // 误报。仅顶层 FunctionType 内部裸泛型；已注册接口泛型 T 跳过（幂等，不遮蔽）。
    // 非 FunctionType 顶层裸 NamedType（如 `f: U`）不注册 → 仍走前向占位 + finalize 报错
    //（保持「非 FunctionType 参数 undefined 报错」语义）。
    for (auto& m : i.methods) {
        if (m.bodyKind == InterfaceMethodSig::BodyKind::CppBridge) continue;
        for (auto& p : m.params)
            if (p.type) registerFuncTypeGenerics(symtab_, *p.type);
        if (m.returnType) registerFuncTypeGenerics(symtab_, *m.returnType);
    }
    if (allowForward) {
        // 前向注册：方法签名引用的未注册用户类型名 → TypeAlias 占位 + resolvingTypes_，
        // 使 resolveType 返回 GenericSemType 占位而非 ErrorSemType（不报 undefined type）。
        // 泛型形参 T 已在 Function scope 注册（GenericParam），不会被误注册。
        for (auto& m : i.methods) {
            if (m.bodyKind == InterfaceMethodSig::BodyKind::CppBridge) continue;
            for (auto& p : m.params)
                if (p.type) forEachIfaceNamedRef(*p.type, [&](const NamedType& n) {
                    forwardRegisterIfaceType(n); });
            if (m.returnType) forEachIfaceNamedRef(*m.returnType, [&](const NamedType& n) {
                forwardRegisterIfaceType(n); });
            // bug-09 止血：默认方法体（BlockStmt）是语句/表达式树，须用语句树 TypeExpr
            // 收集遍历器找出其中所有类型标注位置的 NamedType，再同样前向占位注册 →
            // finalizeInterfaceSignatures 二次解析残留占位 → 干净报错（含来源方法名）。
            // 只扫类型位置（LetStmt/ConstDecl/闭包参数等），方法名调用/普通标识符不拦。
            if (m.defaultBody) {
                collectTypeExprsInStmt(*m.defaultBody, [&](const TypeExpr& te) {
                    forEachIfaceNamedRef(te, [&](const NamedType& n) {
                        forwardRegisterIfaceType(n, m.name); });
                });
            }
        }
    }
    sym->interfaceMethods.clear();
    // 第一遍：先 push 占位 sig（仅 name/throws/hasDefault/hasCppImpl，CppBridge 同占位）
    // → 后续 resolveType 复制到的 interfaceMethods 至少含全部方法名。否则接口自引用方法
    // 返回自身时（如 next() -> Node），解析返回类型时后续方法尚未 push → resolveNamedType
    // 复制出空/不完整方法集视图 → 调用点链式 nd.next().val() 报 has no method（bug-20）。
    for (auto& m : i.methods) {
        InterfaceSemType::MethodSig sig;
        sig.name   = m.name;
        sig.throws = m.throws;
        sig.hasDefault = m.defaultBody != nullptr;   // Aura 默认方法豁免结构匹配
        sig.hasCppImpl = m.bodyKind == InterfaceMethodSig::BodyKind::CppBridge;
        sig.where = nullptr;   // feature-21 Phase 7：接口方法的 where 范围外（约束在接口上）
        sym->interfaceMethods.push_back(std::move(sig));
    }
    // 第二/三遍：按索引就地覆写 paramTypes/returnType（禁止每轮 clear 后重新 push——
    // 否则第三遍解析返回类型时后声明方法再次缺失，静默退回原缺陷）。第二遍存储的返回
    // 类型克隆含占位 sig（returnType 空）属预期中间态，由第三遍消除；第三遍时全部方法
    // 签名已完整，resolveNamedType 复制到完整视图（含自身与后续方法）。CppBridge 不解析
    // 参数/返回类型（同原逻辑：调用点 CodeGen 直转 runtime，仅 hasCppImpl 供豁免）。
    for (int pass = 0; pass < 2; ++pass) {
        for (size_t idx = 0; idx < i.methods.size(); ++idx) {
            auto& m = i.methods[idx];
            if (m.bodyKind == InterfaceMethodSig::BodyKind::CppBridge) continue;
            auto& sig = sym->interfaceMethods[idx];
            sig.paramTypes.clear();
            for (auto& p : m.params) {
                // bug-07：接口方法参数直接写泛型函数类型（`f: fun(U) -> U`）时 U 是裸
                // NamedType 未注册（⑥ 缺口）；M5 返回侧同样未覆盖接口路径，一并补齐。
                // 仅顶层 FunctionType 注册内部裸泛型；对已注册接口泛型 T（本 scope
                // 已有 i.typeParams）跳过（幂等，不遮蔽）——`fun(T)->T` 复用接口泛型
                // 形态保持同一 GenericParam 符号，不误报。
                if (p.type) registerFuncTypeGenerics(symtab_, *p.type);
                sig.paramTypes.push_back(p.type ? resolveType(*p.type) : ErrorSemType::make());
            }
            if (m.returnType) registerFuncTypeGenerics(symtab_, *m.returnType);
            sig.returnType = m.returnType ? resolveType(*m.returnType) : nullptr;
        }
    }
    symtab_.exitScope();
}

// 遍历 TypeExpr 树，对每个 NamedType 引用回调 fn（含内置泛型实参内，如
// Optional<Point> 的 Point——P4-8 关联形态，与 forEachGenericRef 同构）
void SemAnalyzer::forEachIfaceNamedRef(const TypeExpr& type,
                                       const std::function<void(const NamedType&)>& fn) {
    if (auto* n = dynamic_cast<const NamedType*>(&type)) {
        fn(*n);
        for (auto& a : n->typeArgs)
            if (a) forEachIfaceNamedRef(*a, fn);
        return;
    }
    if (auto* l = dynamic_cast<const ListType*>(&type)) {
        if (l->elementType) forEachIfaceNamedRef(*l->elementType, fn);
        return;
    }
    if (auto* r = dynamic_cast<const RecordType*>(&type)) {
        for (auto& f : r->fields)
            if (f.type) forEachIfaceNamedRef(*f.type, fn);
        return;
    }
    if (auto* u = dynamic_cast<const UnionType*>(&type)) {
        for (auto& v : u->types)
            if (v) forEachIfaceNamedRef(*v, fn);
        return;
    }
    if (auto* fnT = dynamic_cast<const FunctionType*>(&type)) {
        for (auto& p : fnT->paramTypes)
            if (p) forEachIfaceNamedRef(*p, fn);
        if (fnT->returnType) forEachIfaceNamedRef(*fnT->returnType, fn);
        return;
    }
    if (auto* tp = dynamic_cast<const TupleTypeExpr*>(&type)) {
        for (auto& e : tp->elementTypes)
            if (e) forEachIfaceNamedRef(*e, fn);
    }
}

// 前向注册接口方法签名引用的未注册用户类型名（仿 TypeDecl 前向占位，DeclChecker.cpp）：
// TypeAlias 占位符 + resolvingTypes_ 标记，使 resolveNamedType 返回 GenericSemType
// 占位而非 ErrorSemType（resolveType 不报 undefined type）；declareTopLevel 末尾
// finalizeInterfaceSignatures 二次解析覆盖为完整类型，未被真实声明覆盖的（真
// undefined）在 finalize 中报错。
void SemAnalyzer::forwardRegisterIfaceType(const NamedType& n, const std::string& sourceMethod) {
    std::string full = n.namespacePrefix.empty() ? n.name : n.namespacePrefix[0] + "." + n.name;
    // 内置类型（int/string/Optional/Iterator/...）非用户类型，无需前向
    if (BuiltinRegistry::get().findType(full)) return;
    // 已注册（前置 record/接口/泛型形参）→ 无需前向
    if (symtab_.lookup(full)) return;
    Symbol fwd;
    fwd.kind = SymKind::TypeAlias;
    fwd.name = full;
    auto g = std::make_unique<GenericSemType>();
    g->name = full;
    fwd.type = std::move(g);
    symtab_.defineGlobal(std::move(fwd));
    resolvingTypes_.insert(full);
    ifaceFwdRefs_.push_back({full, &n, sourceMethod});
}

// declareTopLevel 末尾：二次解析所有接口方法签名 + 校验前向引用是否为真 undefined。
// 此时后置 record/别名/泛型 record 已声明注册，前向占位 → 完整类型（签名引用后置
// 类型不再报 undefined type）；未被任何真实类型声明覆盖的占位名（真 undefined）
// 在此报干净错误。
void SemAnalyzer::finalizeInterfaceSignatures(const Program& program) {
    for (auto& i : BuiltinRegistry::get().auraiInterfaces())
        resolveInterfaceMethods(*i, false);
    for (auto& d : program.decls) {
        if (auto* i = dynamic_cast<const InterfaceDecl*>(d.get()))
            resolveInterfaceMethods(*i, false);
    }
    for (auto& fr : ifaceFwdRefs_) {
        auto* sym = symtab_.lookupGlobal(fr.name);
        // 前向占位名被真实声明覆盖为接口（接口方法签名引用了声明在其后的接口）：
        // CodeGen 的接口视图结构体/闭包适配器要求被引用接口先定义（函数指针字段
        // `B (*getFn)` 与 `std::function<B()>` 需完整类型，前向声明不足）→ 报干净
        // 错误而非半支持状态（Sema 放行但 g++ 坏 C++）。接口自引用不受影响（自身名
        // 在 declareInterface 先注册，不走前向占位）。
        if (sym && sym->kind == SymKind::Interface) {
            if (fr.node) {
                if (!fr.sourceMethod.empty())
                    // bug-09：默认方法体引用后置接口——报错注明来源方法名（finalize 在接口
                    // 声明远处，距方法体较远，注明方法名提升诊断体验）
                    error(*fr.node, "interface '" + fr.name + "' is declared after this interface method "
                          "signature references it; default method '" + fr.sourceMethod +
                          "' references it; declare it before this interface");
                else
                    error(*fr.node, "interface '" + fr.name + "' is declared after this interface method "
                          "signature references it; declare it before this interface");
            } else {
                if (!fr.sourceMethod.empty())
                    error(0, 0, "interface '" + fr.name + "' is declared after this interface method "
                          "signature references it; default method '" + fr.sourceMethod +
                          "' references it; declare it before this interface");
                else
                    error(0, 0, "interface '" + fr.name + "' is declared after this interface method "
                          "signature references it; declare it before this interface");
            }
            resolvingTypes_.erase(fr.name);
            continue;
        }
        bool stillPlaceholder = false;
        if (sym && sym->kind == SymKind::TypeAlias && sym->type) {
            if (auto* g = dynamic_cast<const GenericSemType*>(sym->type.get()))
                stillPlaceholder = (g->name == fr.name);
        }
        if (stillPlaceholder) {
            if (fr.node) error(*fr.node, "undefined type '" + fr.name + "'");
            else         error(0, 0, "undefined type '" + fr.name + "'");
            // 占位符改为 ErrorSemType：第 2 遍（函数体）引用该名时继续干净报错
            if (sym) sym->type = ErrorSemType::make();
        }
        // 清理 resolvingTypes_ 残留（已声明的由 TypeDecl 分支 erase，未声明的在此清）
        resolvingTypes_.erase(fr.name);
    }
    ifaceFwdRefs_.clear();
}

} // namespace Aura
