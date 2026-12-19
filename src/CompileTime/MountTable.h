// ============================================================
// feature-21 Phase 4a · 编译期挂载表 MountTable（header）
//
// 权威：change.md §2.3（`change.md:145-190`）、§2.4（`:192-214`）
// 简报：scripts/s4_p4a_impl_brief.md（任务 #3）
//
// 职责：`EvalPass` B 阶段把「声明 + `#X{...}` 前缀」收集成 `MountRecord`
//   （字段值已求值）；`main` 持有全局表；Sema 只读消费做字段类型校验；
//   4b 的 `#reflect.collect` 按 `#type` 名查询。
// ============================================================

#pragma once
#include <cstddef>
#include <string>
#include <vector>

#include "Value.h"

namespace Aura {
struct ASTNode;
struct Decl;
struct MetaTypeDecl;
} // namespace Aura

namespace Aura::ct {

struct MountField {
    std::string name;
    Value value;              // 已求值（缺省字段用 defaultExpr 求值后的值）
};

// feature-21 Phase 5c（§4/F5）：`by #f` 谓词在 B 阶段末尾（`collectMounts` 之后）
// 的求值结果。只记录、不报错；诊断由 Sema 在 5c-4 统一出。
struct ByResult {
    std::size_t itemIndex = 0;              // where.items 下标
    std::vector<std::size_t> packPath;      // Pack 内路径（空 = 顶层界）
    std::string funName;                    // `#f` 名（无 `#`）
    bool passed = false;
    std::string error;                      // F5：非空 = 查找/签名/求值错误；空 ⇒ 看 passed
};

struct MountRecord {
    const Decl* decl = nullptr;
    const MetaTypeDecl* meta = nullptr;
    const ASTNode* at = nullptr;   // Phase 5：前缀节点（第 18 条 B，报错锚点）
    std::string modulePath;
    // feature-24 批 8（D1 残余）：`#type` 元数据声明所在模块 sourcePath（EvalPass 从
    //   MetaTypeInfo::modulePath 填；跨模块 `#mod.T{...}` 时诊断归属依赖模块）。
    std::string metaModulePath;
    std::vector<MountField> fields;
    std::vector<ByResult> byResults;   // P5-5c：B 阶段末尾求值的结果
    int order = 0;            // 同一声明内：0 = 最近
    [[nodiscard]] const Value* field(const std::string& n) const {
        for (const auto& [name, value] : fields)
            if (name == n) return &value;
        return nullptr;
    }
};

class MountTable {
public:
    void add(MountRecord r) { records_.push_back(std::move(r)); }
    [[nodiscard]] const std::vector<MountRecord>& records() const { return records_; }
    // feature-21 Phase 5c（§4/N4）：两段式求值——B 阶段末尾把 `byResults`
    // 写回**已收集**的记录，故需要可变视图。
    std::vector<MountRecord>& recordsMutable() { return records_; }
    [[nodiscard]] std::vector<const MountRecord*> byAnnotator(const std::string& typeName) const;

private:
    std::vector<MountRecord> records_;
};

} // namespace Aura::ct
