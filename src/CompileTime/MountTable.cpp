// ============================================================
// feature-21 Phase 4a · 编译期挂载表 MountTable（实现）
//
// 权威：change.md §2.4（`change.md:192-214`）
// 简报：scripts/s4_p4a_impl_brief.md（任务 #4）
// ============================================================

#include "MountTable.h"

#include <algorithm>

// change.md §2.4 未列此 include，但 `byAnnotator` 要读 `MetaTypeDecl::name`
// （`MountTable.h` 只有前置声明）⇒ 必须补完整定义。
#include "AST/Stmt.h"

namespace Aura::ct {

std::vector<const MountRecord*> MountTable::byAnnotator(const std::string& typeName) const {
    std::vector<const MountRecord*> out;
    for (const auto& r : records_)
        if (r.meta && r.meta->name == typeName) out.push_back(&r);
    std::ranges::stable_sort(out,
                             [](const MountRecord* a, const MountRecord* b) {
                                 if (a->modulePath != b->modulePath) return a->modulePath < b->modulePath;
                                 return a->order < b->order;
                             });
    return out;
}

} // namespace Aura::ct
