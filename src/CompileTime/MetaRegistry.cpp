// ============================================================
// feature-21 Phase 4a · 编译期类型登记表 MetaRegistry（实现）
//
// 权威：change.md §2.2（`change.md:93-143`）
// 简报：scripts/s4_p4a_impl_brief.md（任务 #2）
// ============================================================

#include "MetaRegistry.h"
#include "AST/Stmt.h"
#include "../Sema/BuiltinRegistry.h"

namespace Aura::ct {

void MetaRegistry::addModule(const std::string& modulePath, const Program& prog,
                             std::vector<std::string>& errors) {
    for (const auto& d : prog.decls) {
        auto* md = dynamic_cast<const MetaTypeDecl*>(d.get());
        if (!md) continue;
        auto& bucket = byName_[md->name];
        bool dup = false;
        for (const auto& existing : bucket)
            if (existing.modulePath == modulePath) { dup = true; break; }
        if (dup) {
            errors.push_back("duplicate compile-time type '" + md->name + "' in the same module");
            continue;                                  // 不 push（审查 🟡-8 v3）
        }
        bucket.push_back(MetaTypeInfo{md, modulePath, md->isPublic});
    }
}

const MetaTypeInfo* MetaRegistry::find(const std::string& name,
                                       const std::string& fromModule,
                                       bool* ambiguous) const {
    if (ambiguous) *ambiguous = false;
    const auto it = byName_.find(name);
    if (it == byName_.end()) {
        // feature-24 批 5：用户模块（本地/直接 pub）均无同名 `#type` ⇒ 回退内置 `.aurai`
        //   的 `#type`（如 io.aurai 的 `Io`）。用户一旦定义了同名 `#type`（无论可见性/
        //   是否 pub），名字就在 byName_ 里 ⇒ 不回退 —— 内置只作缺省，用户定义优先。
        if (const MetaTypeDecl* b = BuiltinRegistry::get().auraiMetaType(name)) {
            auto [cit, inserted] = builtinInfos_.try_emplace(
                name, MetaTypeInfo{b, std::string("builtin:aurai"), true});
            (void)inserted;
            return &cit->second;
        }
        return nullptr;
    }

    for (const auto& info : it->second)
        if (info.modulePath == fromModule) return &info;

    const MetaTypeInfo* found = nullptr;
    int pubCount = 0;
    for (const auto& info : it->second) {
        if (!info.isPublic) continue;
        found = &info;
        ++pubCount;
    }
    if (pubCount > 1) {
        if (ambiguous) *ambiguous = true;
        return nullptr;
    }
    return found;
}

} // namespace Aura::ct
