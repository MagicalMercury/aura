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

bool SemAnalyzer::implHas(const std::string& typeName, const std::string& iface) const {
    // recordImplIfaces_ 的键来自 recordTypeKey（DeclChecker.cpp:172），统一走同函数（审查 🔴-4）
    auto it = recordImplIfaces_.find(recordTypeKey(typeName));
    if (it != recordImplIfaces_.end() && it->second.count(iface) > 0) return true;   // 用户显式 impl 优先
    return builtinImpl(typeName, iface);                                             // 内置 fallback（S2b）
}

// feature-21 Phase 7：SemType 版本。
// 审查 P1-2.4：recordImplIfaces_ 是 map<string, set<string>>（只存**裸接口名**）
// ⇒ 本阶段 **忽略 implArgs、按裸名匹配**（不写误导性的半截分支）；精确实参比较留 Phase 8。
// 该降级同时写进 change.md §5 边界 10 与 W13b 用例。
bool SemAnalyzer::implHas(const SemType& concrete, const std::string& iface,
                          const std::vector<const SemType*>& /*implArgs*/) const {
    return implHas(semTypeDisplayName(concrete), iface);   // 复用旧重载（含 S2b 的内置 fallback）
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
            if (b.selfTarget) {                                              // 审查 🔴-5
                if (target != "method") {
                    error(decl, "'Self impl' is only valid for 'method'");
                    lastMountFail_ = "'Self impl' is only valid for 'method'";           // F7
                    return false;
                }
                auto* m = dynamic_cast<const MethodDecl*>(&decl);
                const bool ok = m && implHas(receiverTypeName(*m), b.name);
                if (!ok) lastMountFail_ = "'Self impl " + b.name + "' is not satisfied";  // F7
                return ok;
            }
            if (target == "method") {
                auto* m = dynamic_cast<const MethodDecl*>(&decl);
                const bool ok = m && implHas(receiverTypeName(*m), b.name);              // 第 3 条 A
                if (!ok) lastMountFail_ = "'impl " + b.name + "' is not satisfied";       // F7
                return ok;
            }
            if (target == "type") {
                auto* t = dynamic_cast<const TypeDecl*>(&decl);
                const bool ok = t && implHas(t->name, b.name);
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
        if (rec.meta->mountWhere) {
            const ASTNode& at = rec.at ? *rec.at : *rec.decl;            // 前缀锚点（第 18 条 B）
            // M2/K5：interface 挂载**本轮不做**（D18 记录缺口）——Sema 报专门诊断，不静默丢失；
            // 运行期侧无需处理（interface 不进 kTypeTable，挂载到不了运行期，见 §8.3）
            if (dynamic_cast<const InterfaceDecl*>(rec.decl)) {
                error(at, "annotating an interface is not supported in Phase 5 (recorded gap D18)");
                continue;
            }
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
