// ============================================================
// feature-21 Phase 4a · 编译期类型登记表 MetaRegistry（实现）
//
// 权威：change.md §2.2（`change.md:93-143`）
// 简报：scripts/s4_p4a_impl_brief.md（任务 #2）
// ============================================================

#include "MetaRegistry.h"
#include "AST/Stmt.h"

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
    if (it == byName_.end()) return nullptr;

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
