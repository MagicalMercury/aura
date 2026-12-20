#pragma once
// ============================================================
// CgContext.h — feature-24 批 9（S2，plan §6.4）：CodeGen 生成上下文
//               批 10-A（P5-2）：加 6 个子系统指针 + 输出/诊断辅助声明
//
// `CgContext` 持有诊断引擎引用 + 六组状态（CgState.h）+ 子系统指针（批 10-A）。
// `CodeGenerator::Impl` 以 `CgContext C;` 为成员（`C(diag)` 初始化；CgImpl.h），所有子系统
// 方法经 `C.<group>.field_` / `C.diag` 访问状态，跨子系统调用经 `C.<ptr>->`。
// ============================================================
#include "CgState.h"

#include <ostream>
#include <string>

namespace Aura {

class DiagnosticEngine;
struct ASTNode;

// feature-24 批 10-A（P5-2）：子系统前向声明（完整定义见 CgXxx.h）
class CgModuleEnv;
class CgTypeSystem;
class CgNameScopes;
class CgDeclEmitter;
class CgStmtEmitter;
class CgExprEmitter;

struct CgContext {
    explicit CgContext(DiagnosticEngine& d) : diag(d) {}
    DiagnosticEngine& diag;   // 原 `CodeGenerator::diag_`（全部成员经 `C.diag` 访问）
    CgOutputState out;
    CgModuleState mod;
    CgTypeState types;
    CgSymbolState syms;
    CgFuncState fn;
    CgNameState names;

    // feature-24 批 10-A（P5-2）：子系统指针（`CodeGenerator::Impl` 构造体接线；默认 nullptr）
    CgModuleEnv*   env = nullptr;
    CgTypeSystem*  typeSys = nullptr;
    CgNameScopes*  nameScopes = nullptr;
    CgDeclEmitter* decls = nullptr;
    CgStmtEmitter* stmts = nullptr;
    CgExprEmitter* exprs = nullptr;

    // feature-24 批 10-A（D4）：原 CodeGenerator 输出/诊断辅助（机械搬迁；语义逐字不变）
    void error(const ASTNode& node, const std::string& msg) const;   // diag.error(node, "codegen: " + msg)
    static void newline(std::ostream& os);
    void indent(std::ostream& os) const;
    static void dedent(std::ostream& os);
    void writeLine(std::ostream& os, const std::string& line);
    void flushHoistPrefix(std::ostream& os);
    void flushClosureHeader(std::ostream& header);
    std::string indentStr() const;
};

} // namespace Aura
