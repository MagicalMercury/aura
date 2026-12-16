#pragma once
// ============================================================
// ModuleSummaryBuilder — 从 SemAnalyzer + Program 构建 ModuleSummary（plan §3.5）
// 只在模块 Sema 成功后调用（依赖模块 summary 均已发布）。只读 SemAnalyzer 私有态
// （SemAnalyzer 声明 friend class meta::ModuleSummaryBuilder）。
// ============================================================
#include "ModuleSummary.h"
#include <memory>

namespace Aura {
class SemAnalyzer;
struct Program;
}
namespace Aura::meta {
class CrossModuleContext;

class ModuleSummaryBuilder {
public:
    // 在模块 Sema 成功后调用（批 2 由主线程在层 join 后调用）。依赖模块的 summary
    // 均已发布（拓扑层保证）。
    static std::unique_ptr<ModuleSummary> build(const SemAnalyzer& sema,
                                                const Program& program,
                                                const ModuleId& id,
                                                const CrossModuleContext& ctx);
};
} // namespace Aura::meta
