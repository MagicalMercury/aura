#include "ModuleView.h"
#include "AuraNames.h"
#include "TypeIdentity.h"
#include "../Sema/BuiltinRegistry.h"

#include <cctype>

namespace Aura::meta {

namespace {

// P3 旧路径：内置类型名 = BuiltinRegistry 的注册类型 或 .aurai 接口。
// （plan §3.7：P4 后走 ctx 的 builtin 条目；本批不建 builtin 伪模块。）
bool isBuiltinTypeName(const std::string& name) {
    if (BuiltinRegistry::get().findType(name) != nullptr) return true;
    for (const auto& iface : BuiltinRegistry::get().auraiInterfaces()) {
        if (iface && iface->name == name) return true;
    }
    return false;
}

// bug-215 ①：消歧段的模块身份（C++ 合法、确定、无歧义）。优先真实 nsName（跨模块
//   前缀照旧用它）；内置伪模块（nsName/moduleName 均空）退到净化后的模块路径。
std::string adapterModuleSegment(const ModuleEntry* e, const SymbolKey& iface) {
    if (e) {
        if (!e->id.nsName.empty()) return AuraNames::safeName(e->id.nsName);
        if (!e->id.moduleName.empty()) return AuraNames::safeName(e->id.moduleName);
    }
    const std::string& raw = e ? e->id.path : iface.modulePath;
    std::string clean;
    clean.reserve(raw.size());
    for (unsigned char c : raw)
        clean += (std::isalnum(c) || c == '_') ? static_cast<char>(c) : '_';
    if (clean.empty()) clean = "mod";
    return AuraNames::safeName(clean);
}

} // namespace

ModuleView::ModuleView(const CrossModuleContext& ctx, std::string selfPath)
    : ctx_(&ctx), selfPath_(std::move(selfPath)) {}

const ModuleSummary& ModuleView::self() const {
    return *ctx_->summary(selfPath_);
}

const ModuleEntry& ModuleView::selfEntry() const {
    return *ctx_->entry(selfPath_);
}

std::optional<CrossModuleContext::Resolved>
ModuleView::resolve(std::string_view name, CrossModuleContext::Space space) const {
    return ctx_->resolve(selfPath_, name, space);
}

std::optional<SymbolKey> ModuleView::resolveTypeName(std::string_view typeName) const {
    return ctx_->resolveTypeName(selfPath_, typeName);
}

std::optional<SymbolKey> ModuleView::resolveTypeIdentity(std::string_view spelling) const {
    return ::Aura::meta::resolveTypeIdentity(*ctx_, selfPath_, spelling);
}

bool ModuleView::visible(const SymbolKey& key, bool comptime) const {
    return ctx_->visible(selfPath_, key, comptime);
}

bool ModuleView::visibleMethod(const std::string& ownerPath, const SymbolKey& recv,
                               const std::string& method) const {
    return ctx_->visibleMethod(selfPath_, ownerPath, recv, method);
}

std::string ModuleView::cppName(const SymbolKey& key) const {
    return ctx_->cppName(selfPath_, key);
}

const ModuleSummary* ModuleView::summaryOf(const SymbolKey& key) const {
    return ctx_->summary(key.modulePath);
}

const TypeFact* ModuleView::typeFact(std::string_view name) const {
    auto r = resolve(name, CrossModuleContext::Space::Type);
    return (r && r->module) ? r->module->type(r->key.name) : nullptr;
}

const FuncFact* ModuleView::funcFact(std::string_view name) const {
    auto r = resolve(name, CrossModuleContext::Space::Value);
    return (r && r->module) ? r->module->func(r->key.name) : nullptr;
}

bool ModuleView::isKnownTypeName(std::string_view name) const {
    const std::string bare(stripTypeArgsAndPtr(name));   // "Stack<int>*" → "Stack"
    if (self().types.contains(bare)) return true;
    if (resolve(bare, CrossModuleContext::Space::Type)) return true;
    return isBuiltinTypeName(bare);
}

const MethodFact* ModuleView::method(std::string_view recvSpelling,
                                     const std::string& methodName) const {
    auto rk = resolveTypeName(recvSpelling);              // receiver 拼写 → 类型 SymbolKey
    if (!rk) return nullptr;
    auto lookup = [&](const ModuleSummary& m) -> const MethodFact* {
        const auto it = m.methodsByReceiver.find(*rk);    // P1-8 静态索引，O(1)
        if (it == m.methodsByReceiver.end()) return nullptr;
        for (const MethodFact* mf : it->second)
            if (mf && mf->sig.name == methodName) return mf;
        return nullptr;
    };
    // 次序：本模块（本地扩展/impl）→ receiver 声明模块 → 直接 import 的模块（import 声明序）
    if (const MethodFact* mf = lookup(self())) return mf;
    if (const ModuleSummary* rm = ctx_->summary(rk->modulePath)) {
        if (const MethodFact* mf = lookup(*rm);
            mf && visibleMethod(rm->id.path, *rk, methodName)) return mf;
    }
    for (const auto& e : selfEntry().imports) {
        if (e.isBuiltin) continue;
        const ModuleSummary* m = ctx_->summary(e.targetPath);
        if (!m) continue;
        if (const MethodFact* mf = lookup(*m);
            mf && visibleMethod(m->id.path, *rk, methodName)) return mf;
    }
    return nullptr;
}

const MethodFact* ModuleView::ctor(std::string_view typeSpelling) const {
    auto tk = resolveTypeName(typeSpelling);
    if (!tk) return nullptr;
    const ModuleSummary* m = ctx_->summary(tk->modulePath);
    if (!m) return nullptr;
    const auto it = m->methodsByReceiver.find(*tk);
    if (it == m->methodsByReceiver.end()) return nullptr;
    for (const MethodFact* mf : it->second) {
        if (!mf || !mf->isConstructor || mf->sig.name != tk->name) continue;
        if (m->id.path == selfPath_ || visibleMethod(m->id.path, *tk, mf->sig.name)) return mf;
    }
    return nullptr;
}

std::vector<const ASTNode*> ModuleView::defaultsOfFunc(std::string_view callee) const {
    const FuncFact* f = funcFact(callee);
    std::vector<const ASTNode*> out;
    if (!f) return out;
    out.reserve(f->sig.params.size());
    for (const auto& p : f->sig.params) out.push_back(p.defaultExpr);
    return out;
}

std::vector<const ASTNode*> ModuleView::defaultsOfCtor(std::string_view callee) const {
    const MethodFact* c = ctor(callee);
    std::vector<const ASTNode*> out;
    if (!c) return out;
    out.reserve(c->sig.params.size());
    for (const auto& p : c->sig.params) out.push_back(p.defaultExpr);
    return out;
}

std::vector<const ASTNode*> ModuleView::defaultsOfMethod(std::string_view recv,
                                                         const std::string& method) const {
    const MethodFact* mf = this->method(recv, method);
    std::vector<const ASTNode*> out;
    if (!mf) return out;
    out.reserve(mf->sig.params.size());
    for (const auto& p : mf->sig.params) out.push_back(p.defaultExpr);
    return out;
}

bool ModuleView::isCoroutineFunc(std::string_view callee) const {
    auto r = resolve(callee, CrossModuleContext::Space::Value);
    if (!r || !r->module) return false;
    const FuncFact* f = r->module->func(r->key.name);
    return f && f->sig.isCoroutine;
}

bool ModuleView::isCoroutineMethod(std::string_view recvSpelling,
                                   const std::string& methodName) const {
    const MethodFact* mf = method(recvSpelling, methodName);
    return mf && mf->sig.isCoroutine;
}

const ModuleSummary* ModuleView::adapterOwner(const SymbolKey& rec,
                                              const SymbolKey& iface) const {
    return ctx_->adapterOwner(rec, iface);
}

bool ModuleView::adapterOwnedHere(const SymbolKey& rec, const SymbolKey& iface) const {
    const ModuleSummary* owner = ctx_->adapterOwner(rec, iface);
    return owner && owner->id.path == selfPath_;
}

std::string ModuleView::adapterDisambigSuffix(const SymbolKey& rec,
                                              const SymbolKey& iface) const {
    const ModuleSummary* owner = ctx_->adapterOwner(rec, iface);
    if (!owner) return {};
    // 冲突判据：**同一个 owner** 声明的、同一 record 的 impl 里，存在裸名相同但身份不同的
    //   接口（`a.Shape` vs `b.Shape` / 本地 `Shape` vs `lib.Shape` / 内置 `Stringer` vs
    //   同名用户接口）。owner 自身之外的 impl 属于别的模块命名空间，不与本模块适配器撞名。
    const std::string ifaceSafe = AuraNames::safeName(iface.name);
    for (const ImplFact& im : owner->impls) {
        if (!(im.record == rec) || im.iface == iface) continue;
        if (AuraNames::safeName(im.iface.name) != ifaceSafe) continue;
        const ModuleEntry* e = ctx_->entry(iface.modulePath);
        return "__" + adapterModuleSegment(e, iface);
    }
    return {};
}

// bug-220：接口身份的模块消歧段（与 impl 适配器 adapterDisambigSuffix 的 `__<mod>` 同源）。
std::string ModuleView::ifaceDisambigSegment(const SymbolKey& iface) const {
    const ModuleEntry* e = ctx_->entry(iface.modulePath);
    return "__" + adapterModuleSegment(e, iface);
}

std::string ModuleView::adapterCppName(const SymbolKey& rec, const SymbolKey& iface,
                                       const std::string& method, bool wantImpl) const {
    const ModuleSummary* owner = ctx_->adapterOwner(rec, iface);
    if (!owner) return {};                                // 0 或多个：调用方报内部错误
    const std::string bare = AuraNames::safeName(rec.name) + AuraNames::safeName(iface.name)
        + adapterDisambigSuffix(rec, iface);
    // 跨模块 owner：前缀用真实 nsName（`aura_mod_x::`，既有产物口径；别名 `a::` 形态
    //   仅 str/Comparable 等旧路径用 `safeName(canonicalName)` 拼，见 ExprCall/ExprBinary）。
    const std::string full = owner->id.path == selfPath_
        ? bare : SymbolSpeller::cpp(owner->id.nsName, bare);
    return wantImpl ? (full + "::" + AuraNames::safeName(method) + "Impl") : full;
}

} // namespace Aura::meta
