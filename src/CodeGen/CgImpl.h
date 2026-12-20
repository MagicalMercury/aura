#pragma once
// ============================================================
// CgImpl.h — feature-24 批 10-B（P5-2，plan §6.4）：CodeGenerator::Impl 定义
//
// `CodeGenerator`（CodeGen.h）退为薄门面：只持 `std::unique_ptr<Impl>`；本头定义
// `CodeGenerator::Impl`：生成上下文 `CgContext C` + `CgModuleEnv env` + 5 子系统实例。
//   · 成员声明顺序 `C → env → 5 子系统`：`C` 先构造；子系统只存 `CgContext&`（构造期不调用），
//     `C.env`/`C.typeSys`/... 指针接线在 `Impl` 构造体完成（实现见 CgImpl.cpp）。
//   · `generate()` 管线编排实现见 CgPipeline.cpp；ctor/dtor/move/公开 API 转发见 CgImpl.cpp。
// ============================================================
#include "CodeGen.h"
#include "CgContext.h"
#include "CgModuleEnv.h"
#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgStmtEmitter.h"
#include "CgExprEmitter.h"

namespace Aura {

struct CodeGenerator::Impl {
    explicit Impl(DiagnosticEngine& d);
    ~Impl();
    CgContext C;
    CgModuleEnv env;
    CgTypeSystem typeSys;
    CgNameScopes nameScopes;
    CgDeclEmitter decls;
    CgStmtEmitter stmts;
    CgExprEmitter exprs;
    [[nodiscard]] CompileUnit generate(const Program& program, const GenerateOptions& opts);
};

} // namespace Aura
