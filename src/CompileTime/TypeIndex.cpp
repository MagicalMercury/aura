#include "TypeIndex.h"
#include "AST/Stmt.h"
#include "AST/Type.h"
#include "../Metadata/CrossModuleContext.h"

#include <algorithm>

namespace Aura::ct {

namespace {

// 类型类 Decl → DeclKind（非类型类返回假）；与 DeclSymbols 分类口径一致。
bool declKindOf(const Decl* d, meta::DeclKind& kind) {
    if (!d) return false;
    if (auto* md = dynamic_cast<const MetaTypeDecl*>(d)) {
        (void)md; kind = meta::DeclKind::CtType; return true;
    }
    if (dynamic_cast<const InterfaceDecl*>(d)) { kind = meta::DeclKind::Interface; return true; }
    if (auto* td = dynamic_cast<const TypeDecl*>(d)) {
        const bool isEnum = td->type && dynamic_cast<const EnumTypeExpr*>(td->type.get()) != nullptr;
        kind = isEnum ? meta::DeclKind::Enum : meta::DeclKind::Type;
        return true;
    }
    return false;
}

} // namespace

void TypeIndex::registerEntry(const std::string& modulePath, const Decl* decl,
                              const std::string& name, bool isMeta) {
    if (!decl || name.empty()) return;
    if (byDecl_.count(decl)) return;
    meta::DeclKind kind = meta::DeclKind::Type;
    if (!declKindOf(decl, kind)) return;
    auto entry = std::make_unique<TypeEntry>(TypeEntry{
        name, decl, modulePath, decl->isPublic, isMeta,
        ctx_ ? ctx_->typeId(meta::SymbolKey{modulePath, name}, kind) : 0u});
    byDecl_[decl] = entry.get();
    byName_[name].push_back(entry.get());
    entries_.push_back(std::move(entry));
}

void TypeIndex::addModule(const std::string& modulePath, const Program& prog) {
    for (const auto& d : prog.decls) {
        std::string name;
        bool isMeta = false;
        if (auto* t = dynamic_cast<const TypeDecl*>(d.get()))            name = t->name;   // enum 也是 TypeDecl
        else if (auto* i = dynamic_cast<const InterfaceDecl*>(d.get()))  name = i->name;
        else if (auto* m = dynamic_cast<const MetaTypeDecl*>(d.get())) { name = m->name; isMeta = true; }
        if (name.empty()) continue;
        registerEntry(modulePath, d.get(), name, isMeta);
    }
}

void TypeIndex::setContext(const meta::CrossModuleContext* ctx) {
    ctx_ = ctx;
    if (!ctx_) return;
    // 同步 xmod 全部类型类声明级符号（含 builtin 伪模块）；id 一律取 ctx.typeId。
    for (const meta::ModuleEntry& e : ctx_->entries()) {
        for (const meta::DeclSymbol& sym : e.decls) {
            if (!sym.decl) continue;
            switch (sym.kind) {
                case meta::DeclKind::Type:
                case meta::DeclKind::Enum:
                case meta::DeclKind::Interface:
                case meta::DeclKind::CtType:
                    registerEntry(sym.key.modulePath, sym.decl, sym.key.name,
                                  sym.kind == meta::DeclKind::CtType);
                    break;
                default:
                    break;
            }
        }
    }
}

const TypeEntry* TypeIndex::find(const std::string& name, const std::string& fromModule,
                                 bool* ambiguous) const {
    if (ambiguous) *ambiguous = false;
    if (!ctx_) return nullptr;   // 未接统一 context：不退回旧扫描（D3）
    const std::vector<const meta::DeclSymbol*> syms = ctx_->resolveAll(
        fromModule, name,
        {meta::DeclKind::Type, meta::DeclKind::Enum,
         meta::DeclKind::Interface, meta::DeclKind::CtType}, true);
    const TypeEntry* localMeta = nullptr;
    const TypeEntry* local = nullptr;
    std::vector<const TypeEntry*> extMeta;   // 跨模块 `#type` 候选（D31 优先）
    std::vector<const TypeEntry*> extOther;  // 跨模块普通类型候选
    for (const meta::DeclSymbol* s : syms) {
        const auto it = byDecl_.find(s->decl);
        if (it == byDecl_.end()) continue;
        const TypeEntry* e = it->second;
        const bool isMeta = s->kind == meta::DeclKind::CtType;
        if (s->key.modulePath == fromModule) {
            if (isMeta) { if (!localMeta) localMeta = e; }       // D31：#type 优先
            else if (!local) local = e;
        } else if (isMeta) {
            if (std::find(extMeta.begin(), extMeta.end(), e) == extMeta.end()) extMeta.push_back(e);
        } else {
            if (std::find(extOther.begin(), extOther.end(), e) == extOther.end()) extOther.push_back(e);
        }
    }
    if (localMeta) return localMeta;
    if (local) return local;
    // 跨模块：`#type` 优先（与 D31/运行期 typeByName 的 CompileTime 优先级一致；
    //   builtin:io 同时带 `#type Io` 与 `type Io`，`#reflect.type(#Io)` 必须取 `#type` 那一项）。
    if (!extMeta.empty()) {
        if (extMeta.size() > 1) {
            if (ambiguous) *ambiguous = true;
            return nullptr;
        }
        return extMeta.front();
    }
    if (extOther.size() > 1) {
        if (ambiguous) *ambiguous = true;
        return nullptr;
    }
    return extOther.empty() ? nullptr : extOther.front();
}

const TypeEntry* TypeIndex::findByKey(const meta::SymbolKey& key) const {
    const auto it = byName_.find(key.name);
    if (it == byName_.end()) return nullptr;
    const TypeEntry* first = nullptr;
    for (const TypeEntry* e : it->second) {
        if (e->modulePath != key.modulePath) continue;
        if (e->isMeta) return e;         // D31：#type 优先
        if (!first) first = e;
    }
    return first;
}

} // namespace Aura::ct
