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
#include "CompileTime/MountTable.h"   // ct::MountRecord
#include "CompileTime/MountTarget.h"  // feature-21 P5c（F10）：四界目标单一来源
#include "CompileTime/Value.h"        // ct::Value
#include <map>
#include <set>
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
    // recordImplIfaces_ 的键来自 recordTypeKey（DeclChecker.cpp:172），统一走同函数（审查 🔴-4）
    // feature-21 P8：跨模块 SemType 的 canonicalName 形如 `a::B`（qualifyRecordTypes 产物），
    //   它不是符号名 ⇒ recordTypeKey 查不到；此时直接用规范名作键（导入 impls 表即按此键合并）。
    std::string key = recordTypeKey(typeName);
    if (key.empty() && typeName.find("::") != std::string::npos) key = typeName;
    if (const std::vector<ImplRec>* recs = implsOf(key)) {
        const ImplRec* match = nullptr;
        int matchCount = 0;
        for (const ImplRec& r : *recs) {
            if (r.iface != iface) continue;
            match = &r; ++matchCount;
        }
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
            auto declared = resolveType(*fld.type);
            if (!declared) {
                error(*rec.decl, "cannot resolve type of metadata field '" + fld.name + "'");
                continue;
            }
            if (dynamic_cast<const ErrorSemType*>(declared.get())) {   // 审查 🟡-4 终审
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
