#include "CrossModuleContext.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>

namespace Aura::meta {

// ============================================================
// 构建（顺序固定，单线程写）
// ============================================================

void CrossModuleContext::buildDecls(std::vector<ModuleEntry> entries) {
    entries_ = std::move(entries);
    index_.clear();
    for (size_t i = 0; i < entries_.size(); ++i) index_[entries_[i].id.path] = i;
    // feature-24 批 7（D5）：typeId 单一分配点 —— entries_ 序（builtin 固定序在前 → 用户
    //   orderedModules 序）× 模块内 program.decls 声明序；覆盖 Type/Enum/Interface/CtType。
    typeIds_.clear();
    typeIdsByKind_.clear();
    uint32_t nextId = 1;
    for (const auto& e : entries_) {
        for (const auto& sym : e.decls) {
            const bool isTypeKind = sym.kind == DeclKind::Type || sym.kind == DeclKind::Enum
                || sym.kind == DeclKind::Interface || sym.kind == DeclKind::CtType;
            if (!isTypeKind) continue;
            const std::string base = e.id.path + "\x1f" + sym.key.name;
            const std::string byKind =
                base + "\x1f" + (sym.kind == DeclKind::CtType ? "ct" : "rt");
            typeIdsByKind_[byKind] = nextId;
            if (!typeIds_.count(base)) typeIds_[base] = nextId;
            ++nextId;
        }
    }
}

const ModuleSummary* CrossModuleContext::publish(std::unique_ptr<ModuleSummary> summary) {
    if (!summary) return nullptr;
    const auto it = index_.find(summary->id.path);
    if (it == index_.end()) return nullptr;
    entries_[it->second].summary = std::move(summary);
    return entries_[it->second].summary.get();
}

// ============================================================
// 只读查询
// ============================================================

const ModuleEntry* CrossModuleContext::entry(const std::string& path) const {
    const auto it = index_.find(path);
    return it != index_.end() ? &entries_[it->second] : nullptr;
}

const ModuleSummary* CrossModuleContext::summary(const std::string& path) const {
    const ModuleEntry* e = entry(path);
    return e ? e->summary.get() : nullptr;
}

const std::vector<ImportEdge>& CrossModuleContext::importsOf(const std::string& path) const {
    static const std::vector<ImportEdge> kEmpty;
    const ModuleEntry* e = entry(path);
    return e ? e->imports : kEmpty;
}

const std::string* CrossModuleContext::sourceOf(const std::string& path) const {
    const ModuleEntry* e = entry(path);
    return e ? &e->source : nullptr;
}

const std::vector<DeclSymbol>& CrossModuleContext::declsOf(const std::string& path) const {
    static const std::vector<DeclSymbol> kEmpty;
    const ModuleEntry* e = entry(path);
    return e ? e->decls : kEmpty;
}

const DeclSymbol* CrossModuleContext::findDecl(const std::string& path, const std::string& name,
                                               std::initializer_list<DeclKind> kinds) const {
    const std::vector<DeclSymbol>& decls = declsOf(path);
    for (const auto& sym : decls) {
        if (sym.key.name != name) continue;
        for (const DeclKind k : kinds)
            if (sym.kind == k) return &sym;
    }
    return nullptr;
}

// ============================================================
// 可见性
// ============================================================

bool CrossModuleContext::isBuiltinPath(const std::string& path) const {
    return path == "builtin:interfaces" || path == "builtin:builtin" || path == "builtin:io";
}

bool CrossModuleContext::builtinAccessible(const std::string& fromPath,
                                           const std::string& modulePath) const {
    if (modulePath == "builtin:interfaces" || modulePath == "builtin:builtin") return true;
    if (modulePath != "builtin:io") return false;
    if (fromPath == modulePath) return true;
    const ModuleEntry* from = entry(fromPath);
    if (!from) return false;
    for (const auto& e : from->imports)
        if (e.isBuiltin && e.builtinName == "io") return true;
    return false;
}

bool CrossModuleContext::declAccessible(const std::string& fromPath, const ModuleEntry& e,
                                        const DeclSymbol& sym, bool comptime,
                                        bool runtimePolicy) const {
    if (sym.key.modulePath == fromPath) return true;                 // 本模块（含私有）
    if (isBuiltinPath(sym.key.modulePath))
        return builtinAccessible(fromPath, sym.key.modulePath);     // D4 builtin 规则
    const ModuleEntry* from = entry(fromPath);
    if (!from) return false;
    bool direct = false;
    for (const auto& imp : from->imports) {
        if (!imp.isBuiltin && imp.targetPath == sym.key.modulePath) { direct = true; break; }
    }
    if (!direct) return false;                                       // import 不透传
    if (comptime) return sym.isPublic;                               // # 家族：直接 import + pub
    if (runtimePolicy) {
        if (sym.isPublic) return true;
        const ModuleSummary* m = e.summary.get();
        return m && !m->anyPublic;                                   // 无 pub 模块整体导出
    }
    return sym.isPublic;
}

bool CrossModuleContext::visible(const std::string& fromPath,
                                 const SymbolKey& key, bool comptime) const {
    if (key.modulePath == fromPath) return true;          // 本模块（含私有）
    if (comptime) {
        // D2：comptime 可见性 = 本模块全部 DeclSymbol ∪ 直接 import 的 public DeclSymbol
        //   （builtin 按 D4 规则；传递依赖不可见）。唯一实现。
        const ModuleEntry* target = entry(key.modulePath);
        if (!target) return false;
        for (const auto& sym : target->decls) {
            if (sym.key.name != key.name) continue;
            if (declAccessible(fromPath, *target, sym, true, false)) return true;
        }
        return false;
    }
    // runtime：保留旧语义（summary 类型/函数导出策略；方法走 visibleMethod）
    const ModuleEntry* from = entry(fromPath);
    if (!from) return false;
    bool directImport = false;
    for (const auto& e : from->imports) {
        if (!e.isBuiltin && e.targetPath == key.modulePath) { directImport = true; break; }
    }
    if (!directImport) return false;
    const ModuleSummary* m = summary(key.modulePath);
    if (!m) return false;
    if (const TypeFact* t = m->type(key.name)) return m->isExported(t->isPublic);
    if (const FuncFact* f = m->func(key.name)) return m->isExported(f->isPublic);
    return false;
}

std::vector<const DeclSymbol*> CrossModuleContext::visibleDecls(
        const std::string& fromPath, std::initializer_list<DeclKind> kinds, bool comptime) const {
    std::vector<const DeclSymbol*> out;
    for (const auto& e : entries_) {
        for (const auto& sym : e.decls) {
            bool kindOk = false;
            for (const DeclKind k : kinds)
                if (sym.kind == k) { kindOk = true; break; }
            if (!kindOk) continue;
            if (declAccessible(fromPath, e, sym, comptime, !comptime)) out.push_back(&sym);
        }
    }
    return out;
}

std::vector<const DeclSymbol*> CrossModuleContext::resolveAll(
        const std::string& fromPath, const std::string& name,
        std::initializer_list<DeclKind> kinds, bool comptime) const {
    std::vector<const DeclSymbol*> out;
    for (const DeclSymbol* sym : visibleDecls(fromPath, kinds, comptime))
        if (sym->key.name == name) out.push_back(sym);
    return out;
}

bool CrossModuleContext::visibleMethod(const std::string& fromPath,
                                       const std::string& ownerPath,
                                       const SymbolKey& receiver,
                                       const std::string& method) const {
    if (ownerPath == fromPath) return true;
    const ModuleEntry* from = entry(fromPath);
    if (!from) return false;
    bool direct = false;
    for (const auto& e : from->imports)
        if (!e.isBuiltin && e.targetPath == ownerPath) { direct = true; break; }
    if (!direct) return false;                            // import 不透传
    const ModuleSummary* owner = summary(ownerPath);
    if (!owner) return false;
    const auto it = owner->methodsByReceiver.find(receiver);   // P1-8：静态索引
    if (it == owner->methodsByReceiver.end()) return false;
    const MethodFact* found = nullptr;
    for (const MethodFact* mf : it->second) {
        if (mf && mf->sig.name == method) { found = mf; break; }
    }
    if (!found) return false;
    // 方法随其接收者类型公开（README §12.5 规则 2）：receiver 是 owner 自己声明的类型
    //   ⇒ 看该类型是否导出（不再单独看方法 isPublic）；否则是扩展方法 ⇒ 必须 impl 形态
    //   （implIface 有值，裁定 ③），按模块导出策略看方法 isPublic。
    if (receiver.modulePath == ownerPath) {
        if (const TypeFact* tf = owner->type(receiver.name))
            return owner->isExported(tf->isPublic);
    }
    return found->implIface.has_value() && owner->isExported(found->sig.isPublic);
}

bool CrossModuleContext::isLocal(const std::string& fromPath, const SymbolKey& key) {
    return key.modulePath == fromPath;
}

std::optional<std::string>
CrossModuleContext::importedUserModulePath(const std::string& fromPath,
                                           const std::string& base) const {
    if (base.empty()) return std::nullopt;
    const ModuleEntry* from = entry(fromPath);
    if (!from) return std::nullopt;
    // 1) alias 命中（按 import 声明序首个）
    for (const auto& e : from->imports) {
        if (e.isBuiltin) continue;
        if (!e.alias.empty() && e.alias == base) return e.targetPath;
    }
    // 2) 非别名 import 的 moduleName 命中（按声明序首个）
    for (const auto& e : from->imports) {
        if (e.isBuiltin) continue;
        if (e.alias.empty() && !e.moduleName.empty() && e.moduleName == base)
            return e.targetPath;
    }
    return std::nullopt;
}

// ============================================================
// 源码名解析
// ============================================================

std::optional<CrossModuleContext::Resolved>
CrossModuleContext::resolve(const std::string& fromPath,
                            std::string_view sourceName,
                            Space space) const {
    const std::string_view base = stripTypeArgsAndPtr(sourceName);
    if (base.empty()) return std::nullopt;

    // 前缀切分：从 base 找最后一个 '.' 或 "::"
    std::string_view prefix;
    std::string_view local = base;
    const std::size_t dotPos = base.rfind('.');
    const std::size_t colonPos = base.rfind("::");
    std::size_t sepPos = std::string_view::npos;
    std::size_t sepLen = 0;
    if (dotPos != std::string_view::npos) { sepPos = dotPos; sepLen = 1; }
    if (colonPos != std::string_view::npos &&
        (sepPos == std::string_view::npos || colonPos > sepPos)) {
        sepPos = colonPos; sepLen = 2;
    }
    if (sepPos != std::string_view::npos) {
        prefix = base.substr(0, sepPos);
        local = base.substr(sepPos + sepLen);
    }
    if (local.empty()) return std::nullopt;

    const std::string localName(local);

    // 在目标 summary 里按 Space 找 local：同一目标内先查 type，再查 func
    auto lookupIn = [&](const ModuleSummary& m) -> std::optional<SymbolKind> {
        if (space != Space::Value) {
            if (m.type(localName)) return SymbolKind::Type;
        }
        if (space != Space::Type) {
            if (m.func(localName)) return SymbolKind::Value;
        }
        return std::nullopt;
    };

    auto build = [&](const ModuleSummary& target, SymbolKind kind,
                     std::string cppName) -> Resolved {
        Resolved r;
        r.key = SymbolKey{target.id.path, localName};
        r.kind = kind;
        r.module = &target;
        r.cppName = std::move(cppName);
        r.isLocal = (r.key.modulePath == fromPath);
        r.sourceName = r.isLocal
            ? localName
            : SymbolSpeller::diagnostic(target.id.moduleName, localName);
        return r;
    };

    // ---- prefix 非空：必须在 from 的 import 表里命中；否则不把 prefix 当本模块类型 ----
    if (!prefix.empty()) {
        const ModuleEntry* from = entry(fromPath);
        if (!from) return std::nullopt;
        const std::string prefixStr(prefix);
        const ImportEdge* matched = nullptr;
        bool viaAlias = false;
        for (const auto& e : from->imports) {
            if (!e.alias.empty() && e.alias == prefixStr) { matched = &e; viaAlias = true; break; }
            if (!e.isBuiltin && !e.moduleName.empty() && e.moduleName == prefixStr) {
                matched = &e; viaAlias = false; break;
            }
            if (!e.isBuiltin && !e.nsName.empty() && e.nsName == prefixStr) {
                matched = &e; viaAlias = false; break;
            }
        }
        if (!matched) return std::nullopt;
        const ModuleSummary* target = summary(matched->targetPath);
        if (!target) return std::nullopt;
        const auto kind = lookupIn(*target);
        if (!kind) return std::nullopt;
        const std::string cpp = viaAlias
            ? SymbolSpeller::colon(matched->alias, localName)
            : SymbolSpeller::cpp(target->id.nsName, localName);
        return build(*target, *kind, cpp);
    }

    // ---- 裸名：先本模块 summary，再按 import 声明序逐个（跳过 builtin，要求导出）----
    const ModuleSummary* self = summary(fromPath);
    if (self) {
        if (const auto kind = lookupIn(*self)) return build(*self, *kind, localName);
    }
    const ModuleEntry* from = entry(fromPath);
    if (!from) return std::nullopt;
    for (const auto& e : from->imports) {
        if (e.isBuiltin) continue;
        const ModuleSummary* target = summary(e.targetPath);
        if (!target) continue;
        if (space != Space::Value) {
            if (const TypeFact* tf = target->type(localName);
                tf && target->isExported(tf->isPublic)) {
                return build(*target, SymbolKind::Type,
                             SymbolSpeller::cpp(target->id.nsName, localName));
            }
        }
        if (space != Space::Type) {
            if (const FuncFact* ff = target->func(localName);
                ff && target->isExported(ff->isPublic)) {
                return build(*target, SymbolKind::Value,
                             SymbolSpeller::cpp(target->id.nsName, localName));
            }
        }
    }
    return std::nullopt;
}

std::optional<SymbolKey>
CrossModuleContext::resolveTypeName(const std::string& fromPath,
                                    std::string_view typeName) const {
    const std::string_view base = stripTypeArgsAndPtr(typeName);
    if (base.empty()) return std::nullopt;
    const auto r = resolve(fromPath, base, Space::Type);
    if (!r) return std::nullopt;
    return r->key;
}

// ============================================================
// C++ 拼写
// ============================================================

std::string CrossModuleContext::cppName(const std::string& fromPath,
                                        const SymbolKey& key) const {
    if (key.modulePath == fromPath) return key.name;
    const ModuleEntry* from = entry(fromPath);
    if (!from) return key.name;
    // 1) 直接 import 的别名：保持既有产物形态（alias::Name；namespace alias 在 header 已发）
    for (const auto& e : from->imports) {
        if (!e.isBuiltin && !e.alias.empty() && e.targetPath == key.modulePath)
            return e.alias + "::" + key.name;
    }
    // 2) 非别名直接 import / 经依赖签名传递来的类型：目标真实命名空间
    //    （目标头一定被直接依赖的头 #include 过；nsName 全局可见）
    const ModuleEntry* tgt = entry(key.modulePath);
    return tgt ? SymbolSpeller::cpp(tgt->id.nsName, key.name) : key.name;
}

// ============================================================
// 适配器归属与重复 impl
// ============================================================

const ModuleSummary* CrossModuleContext::adapterOwner(const SymbolKey& rec,
                                                      const SymbolKey& iface) const {
    std::string owner;
    bool haveOwner = false;
    bool conflict = false;
    for (const auto& e : entries_) {
        if (!e.summary) continue;
        for (const ImplFact& im : e.summary->impls) {
            if (!(im.record == rec) || !(im.iface == iface)) continue;
            if (!haveOwner) { owner = im.ownerPath; haveOwner = true; }
            else if (owner != im.ownerPath) conflict = true;
        }
    }
    if (conflict || !haveOwner) return nullptr;
    return summary(owner);
}

std::vector<CrossModuleContext::ImplConflict>
CrossModuleContext::findImplConflicts() const {
    std::map<std::pair<std::string, std::string>, std::vector<const ImplFact*>> byPair;
    for (const auto& e : entries_) {
        if (!e.summary) continue;
        for (const ImplFact& im : e.summary->impls)
            byPair[{im.record.modulePath + "\x1f" + im.record.name,
                    im.iface.modulePath + "\x1f" + im.iface.name}].push_back(&im);
    }
    std::vector<ImplConflict> out;
    for (const auto& [k, facts] : byPair) {
        std::set<std::string> owners;
        for (const ImplFact* f : facts) owners.insert(f->ownerPath);
        if (owners.size() <= 1) continue;
        ImplConflict c;
        if (!facts.empty()) {
            c.record = facts.front()->record;
            c.iface = facts.front()->iface;
        }
        for (const ImplFact* f : facts) c.origins.push_back(f->origin);
        out.push_back(std::move(c));
    }
    return out;
}

// ============================================================
// typeId
// ============================================================

uint32_t CrossModuleContext::typeId(const SymbolKey& key) const {
    const auto it = typeIds_.find(key.modulePath + "\x1f" + key.name);
    return it != typeIds_.end() ? it->second : 0;
}

uint32_t CrossModuleContext::typeId(const SymbolKey& key, DeclKind kind) const {
    const std::string base = key.modulePath + "\x1f" + key.name;
    const std::string byKind =
        base + "\x1f" + (kind == DeclKind::CtType ? "ct" : "rt");
    const auto it = typeIdsByKind_.find(byKind);
    if (it != typeIdsByKind_.end()) return it->second;
    const auto itBase = typeIds_.find(base);
    return itBase != typeIds_.end() ? itBase->second : 0;
}

} // namespace Aura::meta
