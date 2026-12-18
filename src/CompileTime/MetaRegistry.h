// ============================================================
// feature-21 Phase 4a · 编译期类型登记表 MetaRegistry（header）
//
// 权威：change.md §2.1（`change.md:54-91`）、§2.2（`:93-143`）
// 简报：scripts/s4_p4a_impl_brief.md（任务 #1）
//
// 职责：登记每个模块的 `#type` 声明（`MetaTypeDecl`），供
//   `Evaluator::evalMetaConstruct`（编译期构造）与
//   `EvalPass::collectMounts`（挂载表）按名字解析。
// 可见性口径与 `DeclIndex` 一致：同模块优先（含私有）→ 跨模块仅 `pub`
//   → 多个 `pub` ⇒ ambiguous。
// ============================================================

#pragma once
#include <string>
#include <unordered_map>
#include <vector>

namespace Aura {
struct Program;
struct MetaTypeDecl;
} // namespace Aura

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

    // 可见性：同模块优先（含私有）→ 跨模块仅 pub → 多 pub ⇒ ambiguous。
    const MetaTypeInfo* find(const std::string& name,
                             const std::string& fromModule,
                             bool* ambiguous = nullptr) const;

private:
    std::unordered_map<std::string, std::vector<MetaTypeInfo>> byName_;
    // feature-24 批 5：内置 `.aurai` 的 `#type`（如 `Io`）回退信息的稳定缓存
    //   （decl 指针来自 BuiltinRegistry 的进程级克隆；用户同名 `#type` 优先，不回退）。
    mutable std::unordered_map<std::string, MetaTypeInfo> builtinInfos_;
};

} // namespace Aura::ct
