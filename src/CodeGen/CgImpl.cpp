// src/CodeGen/CgImpl.cpp — feature-24 批 10-B（P5-2）：CodeGenerator 薄门面实现 + Impl 构造/析构
//   · `CodeGenerator` ctor/dtor/move/assign 定义在此（`Impl` 完整类型可见的 TU）；
//   · 公开 API 转发到 `impl_`（generate/closureBodyIsCoro/errors/setThrowSiteModuleIdx）；
//   · 静态 `safeName`/`escapeStringLiteral` 转发到 `meta::AuraNames`（唯一实现）。
#include "CgImpl.h"
#include "../Diag/DiagnosticEngine.h"
#include "../Metadata/AuraNames.h"

namespace Aura {

// ============================================================
// CodeGenerator 薄门面（pimpl；完整类型 `Impl` 见 CgImpl.h）
// ============================================================

CodeGenerator::CodeGenerator(DiagnosticEngine& diag)
    : impl_(std::make_unique<Impl>(diag)) {}

CodeGenerator::~CodeGenerator() = default;

CodeGenerator::CodeGenerator(CodeGenerator&& o) noexcept = default;

CodeGenerator& CodeGenerator::operator=(CodeGenerator&& o) noexcept = default;

CompileUnit CodeGenerator::generate(const Program& program, const GenerateOptions& opts) {
    return impl_->generate(program, opts);
}

bool CodeGenerator::closureBodyIsCoro(const BlockStmt& body) const {
    return impl_->C.exprs->closureBodyIsCoro(body);
}

const std::vector<std::string>& CodeGenerator::errors() const {
    return impl_->C.diag.errorMessages();
}

void CodeGenerator::setThrowSiteModuleIdx(uint32_t idx) {
    impl_->C.fn.throwSiteModuleIdx_ = idx;
}

std::string CodeGenerator::safeName(const std::string& name) {
    return meta::AuraNames::safeName(name);
}

std::string CodeGenerator::escapeStringLiteral(const std::string& s) {
    return meta::AuraNames::escapeStringLiteral(s);
}

// ============================================================
// Impl：成员顺序 C → env → 5 子系统；子系统 ctor 只存 CgContext&（不调用），
//   C.<子系统指针> 接线在构造体一次性完成。
// ============================================================

CodeGenerator::Impl::Impl(DiagnosticEngine& d)
    : C(d), env(), typeSys(C), nameScopes(C), decls(C), stmts(C), exprs(C) {
    C.env = &env; C.typeSys = &typeSys; C.nameScopes = &nameScopes;
    C.decls = &decls; C.stmts = &stmts; C.exprs = &exprs;
}

CodeGenerator::Impl::~Impl() = default;

} // namespace Aura
