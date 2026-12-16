#pragma once
// ============================================================
// TypeProjector — 导入投影的 SemType 深拷贝 + 按导入绑定限定（feature-24 批 3，B9）
//
// 取代旧 SemAnalyzer::qualifyRecordTypes（字符串前缀启发式），覆盖全部 SemType 具体类型：
//   Record / Enum(declModule + bindingType + variants.valueType；valueExpr 一律清空)
//   Union / Optional / List / Iter
//   Func(paramTypes / returnType；where 指针保留)
//   Interface(name + typeArgs + methods)
//   Any::inner
//   Callable::origins（每个 FuncSemType 深拷贝并限定）
//   Generic::resolvedName（含泛型别名的内嵌名）
//   Error / Prim / None 等 clone 原样。
// ============================================================
#include "SymbolKey.h"

#include <memory>

namespace Aura {
struct SemType;
}

namespace Aura::meta {

class CrossModuleContext;

struct TypeProjector {
    // 深拷贝 + 按导入绑定限定。不修改原类型。
    static std::unique_ptr<SemType> project(const SemType& t, const ImportBinding& bind,
                                            const CrossModuleContext& ctx);
    // 就地归一（builder 端用；本批无消费者，按「owner 模块自身前缀 → 本地形态」口径实现）：
    //   Record.canonicalName / Interface.name / Enum.declModule / Generic.resolvedName 中
    //   指向 owner 模块自身（ownerModule.nsName 或 moduleName 前缀）的模块段被剥掉，
    //   还原为模块内本地拼写；其余拼写保持不动。
    static void normalize(SemType& t, const ModuleId& ownerModule);
};

} // namespace Aura::meta
