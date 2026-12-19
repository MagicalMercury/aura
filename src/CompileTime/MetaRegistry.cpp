// ============================================================
// feature-21 Phase 4a · 编译期类型登记表 MetaRegistry（实现）
//
// 权威：change.md §2.2（`change.md:93-143`）
// 简报：scripts/s4_p4a_impl_brief.md（任务 #2）
//
// feature-24 批 7（D2/D4）：可见性统一走 CrossModuleContext::resolveAll；删除
//   `BuiltinRegistry::get().auraiMetaType` 回退（`#type Io` 改由 builtin:io 伪模块提供，
//   仅直接 `import io` 可见 —— plan §7.6）。
// ============================================================

#include "MetaRegistry.h"
#include "AST/Stmt.h"
#include "../Metadata/CrossModuleContext.h"

namespace Aura::ct {

namespace {

MetaTypeInfo* registerInfo(std::vector<std::unique_ptr<MetaTypeInfo>>& infos,
                           std::unordered_map<std::string, std::vector<const MetaTypeInfo*>>& byName,
                           std::unordered_map<const Decl*, const MetaTypeInfo*>& byDecl,
                           const MetaTypeDecl* md, const std::string& modulePath) {
    auto it = byDecl.find(md);
    if (it != byDecl.end()) return const_cast<MetaTypeInfo*>(it->second);
    auto info = std::make_unique<MetaTypeInfo>(MetaTypeInfo{md, modulePath, md->isPublic});
    MetaTypeInfo* raw = info.get();
    byDecl[md] = raw;
    byName[md->name].push_back(raw);
    infos.push_back(std::move(info));
    return raw;
}

} // namespace

void MetaRegistry::addModule(const std::string& modulePath, const Program& prog,
                             std::vector<std::string>& errors) {
    for (const auto& d : prog.decls) {
        auto* md = dynamic_cast<const MetaTypeDecl*>(d.get());
        if (!md) continue;
        const auto& bucket = byName_[md->name];
        bool dup = false;
        for (const MetaTypeInfo* existing : bucket)
            if (existing->modulePath == modulePath && addRegistered_.count(existing->decl)) {
                dup = true; break;
            }
        if (dup) {
            errors.push_back("duplicate compile-time type '" + md->name + "' in the same module");
            continue;                                  // 不 push（审查 🟡-8 v3）
        }
        registerInfo(infos_, byName_, byDecl_, md, modulePath);
        addRegistered_.insert(md);
    }
}

void MetaRegistry::setContext(const meta::CrossModuleContext* ctx) {
    ctx_ = ctx;
    if (!ctx_) return;
    // 同步 xmod 全部 `#type` 声明级符号（含 builtin 伪模块的 `#type`）。
    for (const meta::ModuleEntry& e : ctx_->entries()) {
        for (const meta::DeclSymbol& sym : e.decls) {
            if (sym.kind != meta::DeclKind::CtType || !sym.decl) continue;
            if (auto* md = dynamic_cast<const MetaTypeDecl*>(sym.decl))
                registerInfo(infos_, byName_, byDecl_, md, sym.key.modulePath);
        }
    }
}

const MetaTypeInfo* MetaRegistry::find(const std::string& name,
                                       const std::string& fromModule,
                                       bool* ambiguous) const {
    if (ambiguous) *ambiguous = false;
    if (!ctx_) return nullptr;   // 未接统一 context：不退回旧扫描（D3）
    const std::vector<const meta::DeclSymbol*> syms = ctx_->resolveAll(
        fromModule, name, {meta::DeclKind::CtType}, true);
    const MetaTypeInfo* local = nullptr;
    const MetaTypeInfo* ext = nullptr;
    bool multi = false;
    for (const meta::DeclSymbol* s : syms) {
        const auto it = byDecl_.find(s->decl);
        if (it == byDecl_.end()) continue;
        if (s->key.modulePath == fromModule) {
            if (!local) local = it->second;         // 同模块优先（含私有）
        } else if (!ext) {
            ext = it->second;
        } else if (ext != it->second) {
            multi = true;
        }
    }
    if (local) return local;
    if (multi) {
        if (ambiguous) *ambiguous = true;
        return nullptr;
    }
    return ext;
}

const MetaTypeInfo* MetaRegistry::findByKey(const meta::SymbolKey& key) const {
    const auto it = byName_.find(key.name);
    if (it == byName_.end()) return nullptr;
    for (const MetaTypeInfo* info : it->second)
        if (info->modulePath == key.modulePath) return info;
    return nullptr;
}

} // namespace Aura::ct
