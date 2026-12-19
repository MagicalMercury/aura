#pragma once
// ============================================================
// CgContext.h — feature-24 批 9（S2，plan §6.4）：CodeGen 生成上下文
//
// `CgContext` 持有诊断引擎引用 + 六组状态（CgState.h）。本批（S2）**不**加子系统指针；
// `CodeGenerator` 以 `CgContext C;` 为成员（`C(diag)` 初始化），所有成员方法经
// `C.<group>.field_` / `C.diag` 访问状态。
// 注：`CgModuleEnv env_` 与 `const meta::CrossModuleContext* xmod_` 按 Lead 裁定（D3）
//   仍是 `CodeGenerator` 直接成员，不放本结构（批 10 再移入 Impl/CgContext）。
// ============================================================
#include "CgState.h"

namespace Aura {

class DiagnosticEngine;

struct CgContext {
    explicit CgContext(DiagnosticEngine& d) : diag(d) {}
    DiagnosticEngine& diag;   // 原 `CodeGenerator::diag_`（全部成员经 `C.diag` 访问）
    CgOutputState out;
    CgModuleState mod;
    CgTypeState types;
    CgSymbolState syms;
    CgFuncState fn;
    CgNameState names;
};

} // namespace Aura
