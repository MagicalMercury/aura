#include "DeclSymbols.h"

#include "../AST/Stmt.h"
#include "../AST/Type.h"

namespace Aura::meta {

std::vector<DeclSymbol> collectDeclSymbolsFromDecls(const ModuleId& id,
                                                    const std::vector<const Decl*>& decls) {
    std::vector<DeclSymbol> out;
    out.reserve(decls.size());
    auto emit = [&](const std::string& name, DeclKind kind, const Decl& decl) {
        DeclSymbol s;
        s.key = SymbolKey{id.path, name};
        s.kind = kind;
        s.isPublic = decl.isPublic;
        s.decl = &decl;
        s.origin.file = id.path;
        s.origin.line = decl.line;
        s.origin.col = decl.col;
        out.push_back(std::move(s));
    };
    for (const Decl* dp : decls) {
        if (!dp) continue;
        const Decl* d = dp;
        if (auto* t = dynamic_cast<const TypeDecl*>(d)) {
            const bool isEnum = t->type
                && dynamic_cast<const EnumTypeExpr*>(t->type.get()) != nullptr;
            emit(t->name, isEnum ? DeclKind::Enum : DeclKind::Type, *d);
            continue;
        }
        if (auto* i = dynamic_cast<const InterfaceDecl*>(d)) {
            emit(i->name, DeclKind::Interface, *d);
            continue;
        }
        if (auto* mt = dynamic_cast<const MetaTypeDecl*>(d)) {
            emit(mt->name, DeclKind::CtType, *d);
            continue;
        }
        if (auto* f = dynamic_cast<const FunDecl*>(d)) {
            emit(f->name, f->isComptime ? DeclKind::CtFun : DeclKind::Fun, *d);
            continue;
        }
        if (auto* m = dynamic_cast<const MethodDecl*>(d)) {
            if (m->isConstructor) continue;   // 构造器不入（DeclIndex 既有口径）
            emit(m->name, isComptimeMethod(*m) ? DeclKind::CtMethod : DeclKind::Method, *d);
            continue;
        }
        if (auto* c = dynamic_cast<const HashConstDecl*>(d)) {
            emit(c->name, DeclKind::CtConst, *d);
            continue;
        }
    }
    return out;
}

std::vector<DeclSymbol> collectDeclSymbols(const ModuleId& id, const Program& program) {
    std::vector<const Decl*> decls;
    decls.reserve(program.decls.size());
    for (const auto& d : program.decls) decls.push_back(d.get());
    return collectDeclSymbolsFromDecls(id, decls);
}

} // namespace Aura::meta
