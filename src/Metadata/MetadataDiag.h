#pragma once
// ============================================================
// MetadataDiag — 元数据/跨模块诊断的来源归属（feature-24 批 3，D1）
//
// Origin 指向声明模块的绝对源文件（ModuleEntry::source 由 driver 在
// buildDecls 时用 readFile 填入）。reportOrigin 通过 DiagnosticEngine::reportAt
// 直接写入 file + 源码行快照，不触碰主引擎的当前 fileName_/source_。
// ============================================================
#include "../Diag/DiagnosticEngine.h"
#include "CrossModuleContext.h"

namespace Aura::meta {

inline void reportOrigin(DiagnosticEngine& diag, const CrossModuleContext& ctx,
                         const Origin& o, const std::string& msg,
                         const std::string& hint = "") {
    const std::string* src = ctx.sourceOf(o.file);
    diag.reportAt(DiagSeverity::Error, DiagCode::None, o.file, src ? *src : "",
                  o.line, o.col, msg, hint);
}

} // namespace Aura::meta
