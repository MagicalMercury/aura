// ============================================================
// feature-21 Phase 4a · 编译期类型登记表 MetaRegistry（header）
//
// 权威：change.md §2.1（`change.md:54-91`）、§2.2（`:93-143`）
// 简报：scripts/s4_p4a_impl_brief.md（任务 #1）
//
// 职责：登记每个模块的 `#type` 声明（`MetaTypeDecl`），供
//   `Evaluator::evalMetaConstruct`（编译期构造）与
//   `EvalPass::collectMounts`（挂载表）按名字解析。
// 可见性（feature-24 批 7 / D2 起）：**唯一实现** = CrossModuleContext::resolveAll
//   （同模块优先（含私有）→ 直接 import 的 public `#type` / builtin 按 D4；多候选 ⇒ ambiguous）。
//   feature-24 批 5 的 `auraiMetaType` 回退已删除（由 builtin:io 伪模块取代）。
// ============================================================

#pragma once
#include "../Metadata/DeclSymbols.h"
#include "../Metadata/SymbolKey.h"
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Aura {
struct Program;
struct MetaTypeDecl;
} // namespace Aura

namespace Aura::meta { class CrossModuleContext; }

namespace Aura::ct {

struct MetaTypeInfo {
    const MetaTypeDecl* decl = nullptr;
    std::string modulePath;
    bool isPublic = false;
};

class MetaRegistry {
public:
    // 登记一个模块的 #type；同模块同名 ⇒ 追加错误到 errors（不抛）。
    void addModule(const std::string& modulePath, const Program& prog,
                   std::vector<std::string>& errors);

    // feature-24 批 7（D3）：统一可见性/身份上下文（必须接线；未接时 find 一律 nullptr）。
    void setContext(const meta::CrossModuleContext* ctx);

    // 可见性：同模块优先（含私有）→ 跨模块按统一可见性 → 多候选 ⇒ ambiguous。
    const MetaTypeInfo* find(const std::string& name,
                             const std::string& fromModule,
                             bool* ambiguous = nullptr) const;
    // 按 key（modulePath + name）精确查找，**不经过可见性**。
    const MetaTypeInfo* findByKey(const meta::SymbolKey& key) const;

private:
    const meta::CrossModuleContext* ctx_ = nullptr;
    std::vector<std::unique_ptr<MetaTypeInfo>> infos_;
    std::unordered_map<std::string, std::vector<const MetaTypeInfo*>> byName_;
    std::unordered_map<const Decl*, const MetaTypeInfo*> byDecl_;
    // addModule 登记过的声明（同模块重名诊断只看它们；setContext 同步的不参与）
    std::unordered_set<const Decl*> addRegistered_;
};

} // namespace Aura::ct
