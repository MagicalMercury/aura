// ============================================================
// feature-21 Phase 4a · 元数据挂载校验 MetaMountChecker（实现）
//
// 权威：change.md §5.1（`change.md:689-824`）
// 简报：scripts/s4_p4a_impl_brief.md（任务 #11）
//
// 职责：Sema 侧只读消费 `EvalPass` B 阶段产出的挂载表 ——
//   · 只处理本模块记录（多文件：每模块一个 SemAnalyzer，同一张全局表）；
//   · 带 `#where` 的 `#type` ⇒ Phase 5 五界校验（checkWhere/checkBound；interface/泛型
//     目标报专门诊断 M2/M7）；
//   · 字段值层精确匹配（`Value` ↔ 声明类型 `SemType`）；
//   · 泛型参数 `T` 跳过（本阶段无实例化，P4-2）；
//   · 未解析类型单独报 `cannot resolve`（区分 `Unsupported`）。
// 本文件同时提供 `SemAnalyzer::setMetaContext`（与校验逻辑同源，便于对照）。
// ============================================================

#include "Sema/SemAnalyzer.h"
#include "Sema/BuiltinRegistry.h"     // feature-24 批 5：内置 Io MetaTypeDecl（同一指针识别）
#include "Metadata/CrossModuleContext.h"   // feature-24 批 8（D1 残余）：跨模块 #type 来源归属
#include "Metadata/MetadataDiag.h"         // reportOrigin
#include "CompileTime/MountTable.h"   // ct::MountRecord
#include "CompileTime/MountTarget.h"  // feature-21 P5c（F10）：四界目标单一来源
#include "CompileTime/Value.h"        // ct::Value
#include <functional>                 // bug-190：界树递归扫描（std::function）
#include <map>
#include <set>
#include <string_view>                // bug-190：valueTypeNameForInfer 的 Code 哨兵比较
#include <utility>

namespace Aura {

using ct::MountRecord;
using ct::Value;

void SemAnalyzer::setMetaContext(const ct::MetaRegistry* reg, const ct::MountTable* mounts,
                                 std::string modulePath) {
    metaRegistry_ = reg;
    metaMounts_ = mounts;
    modulePath_ = std::move(modulePath);
}

namespace {

const char* valueKindName(const Value& v) {
    switch (v.kind) {
        case Value::Kind::Int:      return "int";
        case Value::Kind::Float:    return "float";
        case Value::Kind::Bool:     return "bool";
        case Value::Kind::String:   return "string";
        case Value::Kind::None:     return "None";
        case Value::Kind::List:     return "list";
        case Value::Kind::Record:   return "record";
        case Value::Kind::Enum:     return "enum";
        case Value::Kind::Optional: return "Optional";
        case Value::Kind::Union:    return "union";
    }
    return "unknown";
}

bool isMountableDecl(const Decl& d) {
    return dynamic_cast<const FunDecl*>(&d) || dynamic_cast<const MethodDecl*>(&d)
        || dynamic_cast<const TypeDecl*>(&d) || dynamic_cast<const InterfaceDecl*>(&d);
}

// feature-21 Phase 5c（F10）：`#where` 的四界目标白名单与声明类别匹配已收敛到
// `CompileTime/MountTarget.h`（`ct::mountTargets()` / `ct::mountTargetMatches`），
// 本文件不再保留本地副本（Sema 与 EvalPass 共用同一来源，禁止分叉）。

// 方法接收者类型名（MethodDecl::receiverType 是 std::string，审查 🔴-4）
std::string receiverTypeName(const MethodDecl& m) { return m.receiverType; }

// 字段类型匹配（§4.7 表；TypeExpr 侧的简单名字判定）
enum class FieldMatch { Ok, Mismatch, Unsupported };

FieldMatch matchDeclaredType(const SemType& declared, const Value& v) {
    std::string vs = v.s;
    if (vs.rfind("\x1fmeta.", 0) == 0) vs = vs.substr(6);
    if (auto* r = dynamic_cast<const RecordSemType*>(&declared)) {
        if (v.kind != Value::Kind::Record) return FieldMatch::Mismatch;
        return (r->canonicalName.empty() || vs == r->canonicalName)
                   ? FieldMatch::Ok : FieldMatch::Mismatch;
    }
    if (dynamic_cast<const UnionSemType*>(&declared)) return FieldMatch::Unsupported;  // 🟡-5 v3
    std::string n = declared.toString();
    if (!n.empty() && n[0] == '#') return FieldMatch::Unsupported;                    // 🟡-9 v3
    if (n == "int")    return v.kind == Value::Kind::Int ? FieldMatch::Ok : FieldMatch::Mismatch;
    if (n == "float")  return (v.kind == Value::Kind::Float || v.kind == Value::Kind::Int)
                                  ? FieldMatch::Ok : FieldMatch::Mismatch;
    if (n == "bool")   return v.kind == Value::Kind::Bool ? FieldMatch::Ok : FieldMatch::Mismatch;
    if (n == "string") return v.kind == Value::Kind::String ? FieldMatch::Ok : FieldMatch::Mismatch;
    if (n == "None")   return v.kind == Value::Kind::None ? FieldMatch::Ok : FieldMatch::Mismatch;
    if (n.rfind("Array<", 0) == 0 || n.rfind("[", 0) == 0)
        return v.kind == Value::Kind::List ? FieldMatch::Ok : FieldMatch::Mismatch;
    if (n.rfind("Optional<", 0) == 0)
        return (v.kind == Value::Kind::Optional || v.kind == Value::Kind::None)
                   ? FieldMatch::Ok : FieldMatch::Mismatch;
    if (v.kind == Value::Kind::Enum) return n == vs ? FieldMatch::Ok : FieldMatch::Mismatch;
    return FieldMatch::Unsupported;
}

// feature-21 Phase 7（Q1-C′）：内置标量视为 Comparable（string 另加 Stringer）
// 审查 P2-2：内置名与 BuiltinRegistry（int/float/bool/string）对齐，不写 int64/double
static bool builtinImpl(const std::string& typeName, const std::string& iface) {
    static const std::map<std::string, std::set<std::string>> kBuiltin = {
        {"int",    {"Comparable"}},
        {"float",  {"Comparable"}},
        {"bool",   {"Comparable"}},
        {"string", {"Comparable", "Stringer"}},
    };
    auto it = kBuiltin.find(typeName);
    return it != kBuiltin.end() && it->second.count(iface) > 0;
}

// bug-190（批 14）· 推断路径：从**已求值**的字段值反推类型名（推不出 ⇒ 返回空）。
// ⚠️ 不能依赖 `ct::Value::type`：它只在部分求值路径被填（`Evaluator.cpp:570/585/610/…`），
//   而字面量走 `evalExpr` 的早退分支（`Evaluator.cpp:197-201`，`Value::makeInt` 等）⇒ `type`
//   恒为 nullptr，实测确认（这正是本批最需要调研的点）。故只覆盖「类型名可由 kind 直接
//   确定」的形态：标量 / record / enum。
// ⚠️ List / Optional / Union 的元素类型不可得（`[1, 2]` 的 T 应为 `Array<int>`）⇒ 放弃推断，
//   由调用方「宁漏勿误报」放行（边界见 bug-190 笔记 §7）。
std::string valueTypeNameForInfer(const Value& v) {
    switch (v.kind) {
        case Value::Kind::Int:    return "int";
        case Value::Kind::Float:  return "float";
        case Value::Kind::Bool:   return "bool";
        case Value::Kind::String: return "string";
        case Value::Kind::None:   return "None";
        case Value::Kind::Record:
        case Value::Kind::Enum: {
            std::string s = v.s;
            if (s.rfind("\x1fmeta.", 0) == 0) s = s.substr(6);     // 与 matchDeclaredType 同款哨兵
            if (s.empty() || std::string_view(s) == ct::kCodePrefix) return {};  // Code 值：类型不可得
            return s;                                              // record / enum 用类型名
        }
        case Value::Kind::List:
        case Value::Kind::Optional:
        case Value::Kind::Union:  return {};
    }
    return {};
}

} // namespace

// ============================================================
// feature-21 Phase 5（change.md §4.2）：`#where` 五界校验
// ============================================================

// feature-21 P8（B8）：**精确比较**接口泛型实参。
//   · `implArgs == nullptr` 或 `empty()` 都视为「调用方未约束实参」⇒ 同名接口唯一实现才命中；
//     多份实现时不猜（返回 false，宁可报错）。
//   · 有实参时现场解析 `implDecl->implTypeArgs`（容器保活，照抄 evaluateBound 的 resolved 模式）。
bool SemAnalyzer::implHas(const std::string& typeName, const std::string& iface,
                          const std::vector<const SemType*>* implArgs) {
    // feature-24 批 3（A14 / bug-215）：记录/接口两侧都经身份键归一 ——
    //   · 记录：先 recordTypeKey 取底层规范名再 resolveTypeKey（本地/本地别名/导入别名/裸名/
    //     导入 canonicalName `a::B`）；
    //   · 接口：resolveTypeKey（本地 key / 导入目标 key / 内置 {"builtin:interfaces",name}）。
    //   导入 record 的 impl 记录（summary 投影）与本地 `impl lib.Shape` 都按同一键比较，
    //   因此 `where { T impl lib.Shape }` 对两种形态都能命中（bug-215 ② 根治）。
    if (auto recKey = resolveImplRecordKey(typeName)) {
        auto ifaceKey = resolveTypeKey(iface);
        if (!ifaceKey) return builtinImpl(typeName, iface);  // 接口名解析失败 → 旧 fallback
        auto it = recordImplIfaces_.find(*recKey);
        if (it != recordImplIfaces_.end()) {
            // FC4-5（N-05）：按 distinct impl 声明/目标去重，不再按方法条数计数。
            //   记录侧 `recordImplIfaces_` 每个 impl 方法一条（`fun (self C impl Two) a()`
            //   与 `b()` 各一条），多方法接口 `where { T impl Two }` 会误判 matchCount>1。
            //   同一次 impl 目标 = 同接收者 + 同接口拼写 + 同实参个数；导入投影 implDecl
            //   为空（全部方法共享一条）⇒ 同一接口只计一个目标。
            const ImplRef* match = nullptr;
            std::set<std::string> implTargets;
            for (const ImplRef& r : it->second) {
                if (!(r.iface == *ifaceKey)) continue;
                std::string targetKey;
                if (r.implDecl) {
                    targetKey = r.implDecl->receiverType + "\x1f" + r.implDecl->implInterface
                        + "\x1f" + std::to_string(r.implDecl->implTypeArgs.size());
                } else {
                    targetKey = "<imported>";
                }
                if (implTargets.insert(targetKey).second) match = &r;
            }
            const int matchCount = static_cast<int>(implTargets.size());
            if (matchCount == 0) return builtinImpl(typeName, iface);       // 内置 fallback（D9）
            if (!implArgs || implArgs->empty() || matchCount > 1) {
                // 调用方没给实参（或给不出）：同名接口**唯一**实现才命中，多份不猜（P1-2 定案）
                // P1-6：**空 vector 也视为「未约束实参」**（`impl Iterator` 这种裸接口约束的常态）
                return matchCount == 1;
            }
            // 精确比较：现场解析 implDecl->implTypeArgs（容器保活到函数返回）
            if (!match->implDecl) return false;
            const std::vector<std::unique_ptr<TypeExpr>>& src = match->implDecl->implTypeArgs;
            if (src.size() != implArgs->size()) return false;
            std::vector<std::unique_ptr<SemType>> resolved;
            resolved.reserve(src.size());
            for (const auto& ta : src) resolved.push_back(ta ? resolveType(*ta) : nullptr);
            for (size_t k = 0; k < src.size(); ++k) {
                const SemType* a = resolved[k].get();
                const SemType* b = (*implArgs)[k];
                if (!a || !b) return false;
                if (!a->equals(*b)) return false;
            }
            return true;
        }
    }
    return builtinImpl(typeName, iface);                                 // 内置 fallback（S2b）
}

// feature-21 Phase 8：SemType 版本 —— 把 implArgs 真正传下去（内置 fallback 由 string 版统一负责）。
bool SemAnalyzer::implHas(const SemType& concrete, const std::string& iface,
                          const std::vector<const SemType*>& implArgs) {
    return implHas(semTypeDisplayName(concrete), iface, &implArgs);
}

bool SemAnalyzer::checkBound(const ct::MountRecord& rec, const Decl& decl, const Bound& b,
                             const std::string& target, std::size_t itemIndex,
                             std::vector<std::size_t>& packPath) {
    switch (b.kind) {
        case Bound::Kind::Throws:
            if (auto* f = dynamic_cast<const FunDecl*>(&decl))    return f->throws;
            if (auto* m = dynamic_cast<const MethodDecl*>(&decl)) return m->throws;
            error(decl, "'throws' bound is not defined for '" + target + "' targets");   // 第 5 条 A
            lastMountFail_ = "'throws' bound is not satisfied";                          // F7：覆盖写
            return false;
        case Bound::Kind::Impl: {
            // feature-21 P8（B8）：界里的接口实参现解析 —— 保活容器必须活到 implHas 返回之后
            //   （Bound 结构不改：`implArgs` 是 vector<shared_ptr<TypeExpr>>，值语义、3 处
            //    WhereClause 拷贝依赖它，见 Stmt.h:380-384）。
            std::vector<std::unique_ptr<SemType>> keepAlive;
            std::vector<const SemType*> boundArgPtrs;
            keepAlive.reserve(b.implArgs.size());
            for (const auto& te : b.implArgs) {
                keepAlive.push_back(te ? resolveType(*te) : nullptr);
                boundArgPtrs.push_back(keepAlive.back().get());
            }
            if (b.selfTarget) {                                              // 审查 🔴-5
                if (target != "method") {
                    error(decl, "'Self impl' is only valid for 'method'");
                    lastMountFail_ = "'Self impl' is only valid for 'method'";           // F7
                    return false;
                }
                auto* m = dynamic_cast<const MethodDecl*>(&decl);
                const bool ok = m && implHas(receiverTypeName(*m), b.name, &boundArgPtrs);
                if (!ok) lastMountFail_ = "'Self impl " + b.name + "' is not satisfied";  // F7
                return ok;
            }
            if (target == "method") {
                auto* m = dynamic_cast<const MethodDecl*>(&decl);
                const bool ok = m && implHas(receiverTypeName(*m), b.name, &boundArgPtrs);  // 第 3 条 A
                if (!ok) lastMountFail_ = "'impl " + b.name + "' is not satisfied";       // F7
                return ok;
            }
            if (target == "type") {
                auto* t = dynamic_cast<const TypeDecl*>(&decl);
                const bool ok = t && implHas(t->name, b.name, &boundArgPtrs);
                if (!ok) lastMountFail_ = "'impl " + b.name + "' is not satisfied";       // F7
                return ok;
            }
            error(decl, "'impl' bound is not defined for '" + target + "' targets");     // 第 4 条 A
            lastMountFail_ = "'impl' bound is not satisfied";                            // F7
            return false;
        }
        case Bound::Kind::By: {
            // feature-21 Phase 5c（5c-4）：消费 EvalPass 写回的 `byResults`（B 阶段末尾求值）。
            // 只读；不再报占位错误——诊断由 checkMetaMounts 统一拼一条（B2）。
            const ct::ByResult* br = findByResult(rec, itemIndex, packPath, b.name);     // M5/N10
            if (!br) {
                lastMountFail_ = "'by #" + b.name + "' predicate has no evaluated result";  // F7
                return false;
            }
            if (!br->error.empty()) {
                lastMountFail_ = br->error;                                             // 出错（F1）
                return false;
            }
            if (!br->passed) {
                lastMountFail_ = "'by #" + b.name + "' predicate returned false";       // F7
                return false;
            }
            return true;
        }
        case Bound::Kind::Pack:
            for (std::size_t k = 0; k < b.pack.size(); ++k) {               // N10：路径 push/pop
                packPath.push_back(k);
                const bool ok = checkBound(rec, decl, b.pack[k], target, itemIndex, packPath);
                packPath.pop_back();
                if (!ok) return false;                                      // Pack = AND
            }
            return true;
    }
    return false;
}

// feature-21 Phase 5c（5c-4）：按 `(itemIndex, packPath, funName)` 取 EvalPass 的求值结果。
// `byResults` 是纯读视图（rec 来自 `MountTable::records()`），无副作用。
const ct::ByResult* SemAnalyzer::findByResult(const ct::MountRecord& rec, std::size_t itemIndex,
                                              const std::vector<std::size_t>& packPath,
                                              const std::string& funName) const {
    for (const auto& r : rec.byResults)
        if (r.itemIndex == itemIndex && r.packPath == packPath && r.funName == funName)
            return &r;
    return nullptr;
}

bool SemAnalyzer::checkWhere(const ct::MountRecord& rec, const Decl& decl, const WhereClause& where) {
    // M7/K4：挂载目标只支持四界；其它一切（`T`/`U`/任意标识符）**推迟到后续批次**。
    // ⚠️ 必须在 `ct::mountTargetMatches` **之前**判定，否则泛型目标会落进下面的「cannot be mounted here」误报。
    // ⚠️ `Self` 不作为 target —— 它只出现在 `Self impl I` 的 bound 内（selfTarget=true）。
    // feature-21 P5c（F10）：白名单来自 `CompileTime/MountTarget.h`（与 EvalPass 同源）。
    // feature-21 P5c（5c-4/N8/N10）：失败原因写 `lastMountFail_` 而不自行 error（B2 一条诊断）；
    //   用**下标**循环——`byResults` 的 `itemIndex` 就是这里的 `i`。
    lastMountFail_.clear();                                // N8：每次进入清空
    for (std::size_t i = 0; i < where.items.size(); ++i) { // #where：顶层 OR
        const WhereItem& item = where.items[i];
        if (!ct::mountTargets().contains(item.target)) {
            lastMountFail_ = "mount target '" + item.target
                           + "' is not supported in Phase 5 (generic targets deferred to a later phase)";  // F7
            return false;
        }
        if (!ct::mountTargetMatches(decl, item.target)) continue;
        if (!item.hasBound) return true;                   // 只写目标 = 无界
        std::vector<std::size_t> path;
        if (checkBound(rec, decl, item.bound, item.target, i, path)) return true;
        // F7：失败原因由 checkBound 覆盖写（保留最后一个失败项）
    }
    return false;
}

bool SemAnalyzer::checkMetaTypeWhere(const ct::MountRecord& rec, const ASTNode& at) {
    if (!rec.meta || !rec.meta->where) return true;    // 无泛型约束 ⇒ 零改动（既有 #type 用例全在此列）
    if (rec.meta->typeParams.empty()) return true;      // 防御：无类型参数却写 where（checkWhereTargets 已拦）
    const WhereClause& where = *rec.meta->where;

    // 前置门（bug-190 实测修正）：界里若引用了**不存在的接口名**，声明期已由
    // `checkWhereTargets` 报 `unknown interface '<X>' in 'where'`（本文件同源判据 `isInterfaceName`）。
    // 此时再求值只会补一条「'int' does not implement '<X>'」的**噪音**（实测：u_b3_where_probe
    // 从 1 条变 2 条）⇒ 直接放行，让声明期那条唯一负责（「宁漏勿误报」）。
    {
        bool unknownIface = false;
        std::function<void(const Bound&)> scan = [&](const Bound& b) {
            if (b.kind == Bound::Kind::Impl && !isInterfaceName(b.name)) unknownIface = true;
            if (b.kind == Bound::Kind::Pack)
                for (const auto& sub : b.pack) scan(sub);
        };
        for (const auto& item : where.items)
            if (item.hasBound) scan(item.bound);
        if (unknownIface) return true;
    }

    std::map<std::string, std::unique_ptr<SemType>> gmap;

    // ── ① 显式路径：`#Container<int>{ ... }` ──────────────────────────
    // 实参在 `MetaConstructExpr::typeArgs`（bug-185 加的载体，`Expr.h:126`）；
    // `MountRecord::at` 就是该前缀节点（`EvalPass.cpp:216` 的 `rec.at = mc`）。
    // 个数不匹配已在 `EvalPass.cpp:197-204` 报过 ⇒ 此处等长才配对，**不重复报**。
    if (const auto* mc = dynamic_cast<const MetaConstructExpr*>(rec.at)) {
        if (mc->typeArgs.size() == rec.meta->typeParams.size()) {
            for (std::size_t k = 0; k < mc->typeArgs.size(); ++k) {
                const TypeExpr* te = mc->typeArgs[k].get();
                if (!te) continue;
                auto st = resolveType(*te);
                // 解析失败（含跨模块不可见）⇒ 不填充：宁漏勿误报，由既有 undefined type 诊断负责
                if (!st || dynamic_cast<const ErrorSemType*>(st.get())) continue;
                gmap[rec.meta->typeParams[k]] = std::move(st);
            }
        }
    }

    // ── ② 推断路径：`#Container{ value = 5 }` ─────────────────────────
    // 只补显式没给的 typeParam（显式优先）。字段「类型是 typeParam」是 `MetaMountChecker`
    // 字段校验里 `continue` 跳过的那一支（本文件 `:324` 附近）—— 那条 `continue` 保留不动：
    // 字段**值 ↔ 类型**的匹配对未物化的 T 仍无意义，这里只做「T ↦ 实参」的绑定。
    for (const auto& fld : rec.meta->fields) {
        if (!fld.type) continue;
        const auto* nt = dynamic_cast<const NamedType*>(fld.type.get());
        if (!nt) continue;
        bool isTypeParam = false;
        for (const auto& tp : rec.meta->typeParams)
            if (tp == nt->name) { isTypeParam = true; break; }
        if (!isTypeParam) continue;
        if (gmap.count(nt->name)) continue;                     // 显式已给 ⇒ 以显式为准
        const Value* v = rec.field(fld.name);
        if (!v) continue;                                       // 字段未提供 ⇒ 推不出
        const std::string tn = valueTypeNameForInfer(*v);
        if (tn.empty()) continue;                               // 形态不可推（List/Optional/Union/Code）
        NamedType namedOf;
        namedOf.name = tn;
        auto st = resolveType(namedOf);
        if (!st || dynamic_cast<const ErrorSemType*>(st.get())) continue;
        gmap[nt->name] = std::move(st);
    }

    if (gmap.empty()) return true;    // 一个类型参数都定不下来 ⇒ 静默放行（宁漏勿误报，见笔记 §7）

    // ── ③ 判定：完全复用 `evaluateWhere`（§5.3 的 impl / by #f / 多界包全形态）────
    // 先 quiet 整体探测（筛选语义的唯一来源：目标未绑定 / 未物化泛型变量都跳过）。
    // feature-24 批 8（D1 残余）：`#type` 的 where 约束 AST 来源 = rec.metaModulePath。
    if (evaluateWhere(where, gmap, at, /*quiet=*/true, rec.metaModulePath)) return true;

    // 失败 ⇒ 用 quiet=false **只重放第一个**失败界 ⇒ 同一实例化点恰好一条诊断（红线 #2）。
    // 文案沿用 evaluateBound 既有款式：`'int' does not implement 'Named' (required by 'where { T ... }')`。
    // ⚠️ Pack（多界包）内部必须**递归下潜到第一个失败的叶子**：`evaluateBound` 的 Pack 分支
    //   不短路（`ok = f(sub) && ok`，逐个求值）⇒ 整包 quiet=false 重放会一包报多条
    //   （实测：`T : {impl Named, by #is_named}` 对 int 报 2 条）。
    for (const auto& item : where.items) {
        auto it = gmap.find(item.target);
        if (it == gmap.end() || !it->second) continue;          // 与 evaluateWhere 同款筛选
        if (auto* g = dynamic_cast<const GenericSemType*>(it->second.get());
            g && g->resolvedName.empty()) continue;
        if (!item.hasBound) continue;
        if (evaluateBound(item.bound, *it->second, item.target, at, &gmap, /*quiet=*/true,
                          rec.metaModulePath)) continue;
        // 已确认「整体不满足」⇒ 找到第一个失败叶界并让它出**唯一**一条诊断
        std::function<bool(const Bound&)> replayFirstFailed = [&](const Bound& b) -> bool {
            if (b.kind == Bound::Kind::Pack) {
                for (const auto& sub : b.pack)
                    if (replayFirstFailed(sub)) return true;
                return false;
            }
            if (evaluateBound(b, *it->second, item.target, at, &gmap, /*quiet=*/true,
                              rec.metaModulePath)) return false;
            evaluateBound(b, *it->second, item.target, at, &gmap, /*quiet=*/false, rec.metaModulePath);
            return true;
        };
        replayFirstFailed(item.bound);
        return false;
    }
    return false;   // 整体失败但定位不到具体界（不应发生）：不额外报，避免噪音
}

void SemAnalyzer::checkMetaMounts() {
    for (const auto& rec : metaMounts_->records()) {
        if (rec.modulePath != modulePath_) continue;             // 多文件：只处理本模块
        // feature-21 P8（B4）：`#type` 元数据自身 `#where` 声明的目标集合限制「能不能贴在本声明类别上」。
        //   与下面 `if (rec.meta->mountWhere)` 的「被挂载声明的 #where 校验」是两件事，顺序不能换：
        //   先判「本类别是否在元数据允许的目标内」，越界 ⇒ 精确文案 + 短路（不再走 checkWhere，
        //   否则只会得到泛化的 "cannot be mounted here"）。四界白名单来自 ct::mountTargets()，
        //   此处只消费声明 → 目标名映射（ct::declMountTarget）。
        const std::string declTarget = ct::declMountTarget(*rec.decl);
        if (rec.meta && !declTarget.empty()
            && !ct::annotatorAllowsTarget(rec.meta->mountWhere.get(), declTarget)) {
            const ASTNode& at = rec.at ? *rec.at : *rec.decl;      // 前缀锚点（第 18 条 B）
            error(at, "metadata '" + rec.meta->name + "' cannot be mounted on '" + declTarget
                      + "' (its '#where' restricts targets)");
            continue;
        }
        // ============================================================
        // bug-178（2026-12-13，外审 BUG-T）：interface 挂载**无条件**报诊断。
        //   修前这段检查嵌在下面 `if (rec.meta->mountWhere)` 里 ⇒ 只有带 `#where`
        //   声明的元数据才会走到 ⇒
        //     `#type Mark = { tag: string = "x" }` + `#Mark{}` + `interface BadI { m() -> int }`
        //   编译通过，但 `reflect.collect("Mark")` 返回 0 条 —— **既不报错也不生效**，
        //   是静默 no-op。文档 §17.6.4 / §17.7 明确「interface 不是运行期元数据目标」。
        //   ⇒ 移出 `#where` 守卫：任何元数据挂到 interface 上都报，不依赖 `#where`。
        //   ⚠️ 运行期侧无需处理：interface 不进 kTypeTable，挂载到不了运行期（§8.3）。
        //   ⚠️ `#where { interface }` 是**注解器**的筛选目标，与「把元数据挂到 interface」
        //      是两件事 —— 本诊断只拦后者（`rec.decl` 自身是 InterfaceDecl）。
        // ============================================================
        if (rec.meta && dynamic_cast<const InterfaceDecl*>(rec.decl)) {
            const ASTNode& at = rec.at ? *rec.at : *rec.decl;      // 前缀锚点（第 18 条 B）
            error(at, "annotating an interface is not supported (interfaces are not runtime "
                      "metadata targets; '#where { interface }' selects annotators, it does not "
                      "make interfaces mountable)");
            continue;
        }
        if (rec.meta->mountWhere) {
            const ASTNode& at = rec.at ? *rec.at : *rec.decl;            // 前缀锚点（第 18 条 B）
            if (!checkWhere(rec, *rec.decl, *rec.meta->mountWhere)) {
                // B2（5c-4）：`cannot be mounted here` 仍是**唯一**一条诊断；原因经
                // `lastMountFail_` 拼接（F7 覆盖写后保留最后一个失败项），不另发 error，
                // 也不让 EvalPass 报错（谓词结果只写 `byResults`）。
                error(at, "metadata '" + rec.meta->name + "' cannot be mounted here"
                          + (lastMountFail_.empty() ? "" : ": " + lastMountFail_));   // 前缀锚点
                lastMountFail_.clear();
                continue;
            }
        }
        // feature-24 批 5：内置 Io 元数据（`#Io{ sync = true }`）—— 函数级 io 同步事实。
        //   唯一识别点：`rec.meta` 与 BuiltinRegistry 的 Io MetaTypeDecl **同一指针**
        //   （用户同名 `#type Io` 的 MetaTypeDecl 不同址 ⇒ 不当作内置配置）。之后只走
        //   ModuleSummary 的 `CallableFact::ioSync`；CoroAnalysis/CodeGen 不读挂载表。
        //   位置在 `#where` 目标校验之后：挂到非 fun/method 的目标已被上面拒掉并 continue。
        if (rec.meta && rec.meta == BuiltinRegistry::get().auraiMetaType("Io")) {
            if (const Value* v = rec.field("sync"); v && v->kind == Value::Kind::Bool && v->b)
                ioSyncDecls_.insert(rec.decl);
        }
        // bug-190（批 14）：`#type` 的**泛型** `where`（继承自 `Decl` 的 AND 约束）实例化校验。
        //   与上面 `#where`（`mountWhere`，OR）是**两个不同子句**：前者约束类型参数，后者约束挂载点。
        //   需求依据：plan/done/question.txt §5.1（:258，`#type` 在可挂列表）+ §5.6（:313，实例化时检查）。
        //   失败时 continue ⇒ 同一实例化点只保留一条诊断（红线 #2）。
        {
            const ASTNode& at = rec.at ? *rec.at : *rec.decl;            // 前缀锚点（第 18 条 B）
            if (!checkMetaTypeWhere(rec, at)) continue;
        }
        for (const auto& fld : rec.meta->fields) {
            // 泛型 T：本阶段不实例化 ⇒ 跳过（plan §4.7；审查 🔴-1 终审）
            if (fld.type) {
                if (auto* nt = dynamic_cast<const NamedType*>(fld.type.get())) {
                    bool isTypeParam = false;
                    for (const auto& tp : rec.meta->typeParams)
                        if (tp == nt->name) { isTypeParam = true; break; }
                    if (isTypeParam) continue;
                }
            }
            const Value* v = rec.field(fld.name);
            if (!v || !fld.type) continue;
            // feature-24 批 8（D1 残余）：跨模块 `#type`（`#mod.T{...}`）的字段类型 AST 属于
            //   依赖模块 ⇒ 该子树解析诊断按 reportOrigin 归属依赖模块；字段类型无法解析时
            //   外层诊断也归属 `#type` 声明处（不编造行号：用 rec.meta 的声明行列）。
            //   本地 `#type` 保持原样（error(*rec.decl, ...)）。
            // ⚠️ 无跨模块上下文（xmod_ == nullptr，如部分单模块测试 driver）时退回本地诊断，
            //   不调用 reportOrigin（否则解引用空指针）。
            const bool crossMeta = xmod_ && !rec.metaModulePath.empty()
                && rec.metaModulePath != modulePath_;
            std::unique_ptr<SemType> declared;
            if (crossMeta) {
                ErrorOriginScope originScope(*this, rec.metaModulePath);
                declared = resolveType(*fld.type);
            } else {
                declared = resolveType(*fld.type);
            }
            if (!declared) {
                if (crossMeta)
                    meta::reportOrigin(diag_, *xmod_,
                                       meta::Origin{rec.metaModulePath, rec.meta->line, rec.meta->col},
                                       "cannot resolve type of metadata field '" + fld.name + "'");
                else
                    error(*rec.decl, "cannot resolve type of metadata field '" + fld.name + "'");
                continue;
            }
            if (dynamic_cast<const ErrorSemType*>(declared.get())) {   // 审查 🟡-4 终审
                if (crossMeta)
                    meta::reportOrigin(diag_, *xmod_,
                                       meta::Origin{rec.metaModulePath, rec.meta->line, rec.meta->col},
                                       "cannot resolve type of metadata field '" + fld.name + "'");
                else
                    error(*rec.decl, "cannot resolve type of metadata field '" + fld.name + "'");
                continue;
            }
            switch (matchDeclaredType(*declared, *v)) {
                case FieldMatch::Ok:
                    break;
                case FieldMatch::Mismatch:
                    error(*rec.decl, "field '" + fld.name + "' type mismatch: expected '"
                          + declared->toString() + "', got '" + valueKindName(*v) + "'");
                    break;
                case FieldMatch::Unsupported:
                    error(*rec.decl, "unsupported metadata field type '"
                          + declared->toString() + "'");
                    break;
            }
        }
        if (!isMountableDecl(*rec.decl))
            error(*rec.decl, "metadata cannot be mounted on this declaration");
    }
}

} // namespace Aura
