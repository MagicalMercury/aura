#include "CgModuleEnv.h"
#include "CodeGen.h"
#include "CgTypeSystem.h"
#include "CgDeclEmitter.h"
#include "../AST/Stmt.h"
#include "../AST/Type.h"
#include "../Sema/BuiltinRegistry.h"

#include <algorithm>
#include <map>
#include <set>

namespace Aura {

namespace {

using namespace Aura::meta;

// 旧导出表条目判据（`exports->types` 里存的是 SemType）的 summary 等价形态：
// interface 条目 summary 的 `type` 恒空（B11，方法事实走 methods）⇒ kind 也要认。
bool isInterfaceFact(const TypeFact& tf) {
    if (tf.kind == TypeFact::Kind::Interface) return true;
    return tf.type && dynamic_cast<const InterfaceSemType*>(tf.type.get()) != nullptr;
}
bool isEnumFact(const TypeFact& tf) {
    if (tf.kind == TypeFact::Kind::Enum) return true;
    return tf.type && dynamic_cast<const EnumSemType*>(tf.type.get()) != nullptr;
}
std::vector<const ASTNode*> paramDefaultsOf(const CallableFact& sig) {
    std::vector<const ASTNode*> out;
    out.reserve(sig.params.size());
    for (const auto& p : sig.params) out.push_back(p.defaultExpr);
    return out;
}

} // namespace

// ============================================================
// 只读查询（全部转发 ModuleView）
// ============================================================

bool CgModuleEnv::isCoroutineFn(const std::string& name) const {
    return view_ ? view_->isCoroutineFunc(name) : false;
}

bool CgModuleEnv::isCoroutineMethod(const std::string& recvSpelling,
                                    const std::string& method) const {
    return view_ ? view_->isCoroutineMethod(recvSpelling, method) : false;
}

bool CgModuleEnv::isKnownTypeName(const std::string& name) const {
    return view_ ? view_->isKnownTypeName(name) : false;
}

const MethodFact* CgModuleEnv::method(const std::string& recvSpelling,
                                      const std::string& name) const {
    return view_ ? view_->method(recvSpelling, name) : nullptr;
}

std::vector<const ASTNode*> CgModuleEnv::defaultsOf(const std::string& callee) const {
    if (!view_) return {};
    // 函数优先；同名构造器（类型名）次之（与 plan §5.2 一致）
    if (const FuncFact* f = view_->funcFact(callee)) return paramDefaultsOf(f->sig);
    return view_->defaultsOfCtor(callee);
}

std::vector<const ASTNode*> CgModuleEnv::defaultsOfMethod(const std::string& recvSpelling,
                                                          const std::string& method) const {
    return view_ ? view_->defaultsOfMethod(recvSpelling, method)
                 : std::vector<const ASTNode*>{};
}

const TypeFact* CgModuleEnv::typeFact(const std::string& spelling) const {
    return view_ ? view_->typeFact(spelling) : nullptr;
}

bool CgModuleEnv::isGcUClosureReturning(const std::string& fn) const {
    const FuncFact* f = view_ ? view_->funcFact(fn) : nullptr;
    return f && f->closureReturn == ClosureReturnKind::GcUClosure;
}

bool CgModuleEnv::isAliasRetTransparent(const std::string& fn) const {
    const FuncFact* f = view_ ? view_->funcFact(fn) : nullptr;
    return f && f->closureReturn == ClosureReturnKind::AliasTransparent;
}

std::string CgModuleEnv::cppNameOf(const SymbolKey& key) const {
    return view_ ? view_->cppName(key) : std::string();
}

std::string CgModuleEnv::adapterCppName(const SymbolKey& rec, const SymbolKey& iface,
                                        const std::string& method, bool wantImpl) const {
    return view_ ? view_->adapterCppName(rec, iface, method, wantImpl) : std::string();
}

bool CgModuleEnv::adapterOwnedHere(const SymbolKey& rec, const SymbolKey& iface) const {
    return view_ ? view_->adapterOwnedHere(rec, iface) : false;
}

const ModuleSummary* CgModuleEnv::summaryOfPath(const std::string& path) const {
    if (!view_) return nullptr;
    return view_->summaryOf(SymbolKey{path, std::string()});
}

const FuncFact* CgModuleEnv::funcFact(const std::string& spelling) const {
    return view_ ? view_->funcFact(spelling) : nullptr;
}

std::vector<const ASTNode*> CgModuleEnv::defaultsOfFunc(const std::string& callee) const {
    return view_ ? view_->defaultsOfFunc(callee) : std::vector<const ASTNode*>{};
}

std::vector<const ASTNode*> CgModuleEnv::defaultsOfCtor(const std::string& typeSpelling) const {
    return view_ ? view_->defaultsOfCtor(typeSpelling) : std::vector<const ASTNode*>{};
}

// ---- feature-24 批 5（A3/A4/B8）：形参事实统一查询 ----

std::vector<std::string> CgModuleEnv::paramCppTypesOf(const CallableFact& sig) const {
    std::vector<std::string> out;
    out.reserve(sig.params.size());
    for (const auto& p : sig.params)
        out.push_back(p.typeAst && C_ ? C_->typeSys->mapType(*p.typeAst) : std::string());
    return out;
}

std::vector<std::string> CgModuleEnv::funcParamCppTypes(const std::string& callee) const {
    if (!view_) return {};
    if (const FuncFact* f = view_->funcFact(callee)) return paramCppTypesOf(f->sig);
    if (const MethodFact* c = view_->ctor(callee)) return paramCppTypesOf(c->sig);
    return {};
}

std::vector<std::string> CgModuleEnv::ctorParamCppTypes(const std::string& typeSpelling) const {
    if (!view_) return {};
    if (const MethodFact* c = view_->ctor(typeSpelling)) return paramCppTypesOf(c->sig);
    return {};
}

std::vector<std::string> CgModuleEnv::methodParamCppTypes(const std::string& recvSpelling,
                                                          const std::string& method) const {
    if (!view_) return {};
    if (const MethodFact* mf = view_->method(recvSpelling, method))
        return paramCppTypesOf(mf->sig);
    // 内置接口（interfaces.aurai：Iterator/Stringer/Comparable）不在 summary（批 5 仍
    //   从 BuiltinRegistry 补；与批 4 旧表派生同口径）。
    for (const auto& ai : BuiltinRegistry::get().auraiInterfaces()) {
        if (!ai || ai->name != recvSpelling) continue;
        for (const auto& m : ai->methods) {
            if (m.name != method) continue;
            std::vector<std::string> ptys;
            ptys.reserve(m.params.size());
            for (const auto& p : m.params)
                ptys.push_back(p.type && C_ ? C_->typeSys->mapType(*p.type) : std::string());
            return ptys;
        }
    }
    return {};
}

std::vector<std::pair<size_t, std::string>>
CgModuleEnv::ifaceParamsOf(const CallableFact& sig) const {
    std::vector<std::pair<size_t, std::string>> out;
    for (size_t i = 0; i < sig.params.size(); ++i) {
        const ParamFact& p = sig.params[i];
        // ① 正常接口形参：ParamFact::ifaceSpelling（本地/导入接口的 InterfaceSemType 投影）
        if (!p.ifaceSpelling.empty()) {
            out.emplace_back(i, p.ifaceSpelling);
            continue;
        }
        // ② 回退（批 4 教训）：内置泛型接口（Iterator<int>/Comparable<T>）的 SemType 是
        //   GenericSemType ⇒ ifaceSpelling 为空；按旧 AST 判据（typeAst NamedType 名 ∈
        //   本地接口 / 内置接口）记 (idx, 裸名)，维持既有装箱/视图转换行为。
        const auto* nt = p.typeAst ? dynamic_cast<const NamedType*>(p.typeAst) : nullptr;
        if (!nt) continue;
        bool builtinIface = false;
        for (const auto& ai : BuiltinRegistry::get().auraiInterfaces())
            if (ai && ai->name == nt->name) { builtinIface = true; break; }
        if ((C_ && C_->types.interfaceNames_.contains(nt->name)) || builtinIface)
            out.emplace_back(i, nt->name);
    }
    return out;
}

std::vector<std::pair<size_t, std::string>>
CgModuleEnv::funcIfaceParams(const std::string& callee) const {
    if (!view_) return {};
    if (const FuncFact* f = view_->funcFact(callee)) return ifaceParamsOf(f->sig);
    if (const MethodFact* c = view_->ctor(callee)) return ifaceParamsOf(c->sig);
    return {};
}

std::vector<std::pair<size_t, std::string>>
CgModuleEnv::methodIfaceParams(const std::string& recvSpelling,
                               const std::string& method) const {
    if (!view_) return {};
    if (const MethodFact* mf = view_->method(recvSpelling, method))
        return ifaceParamsOf(mf->sig);
    // 内置接口方法（同 methodParamCppTypes 的 BuiltinRegistry 回退）
    for (const auto& ai : BuiltinRegistry::get().auraiInterfaces()) {
        if (!ai || ai->name != recvSpelling) continue;
        for (const auto& m : ai->methods) {
            if (m.name != method) continue;
            std::vector<std::pair<size_t, std::string>> out;
            for (size_t i = 0; i < m.params.size(); ++i) {
                const auto* nt = m.params[i].type
                    ? dynamic_cast<const NamedType*>(m.params[i].type.get()) : nullptr;
                if (!nt) continue;
                bool builtinIface = false;
                for (const auto& ai2 : BuiltinRegistry::get().auraiInterfaces())
                    if (ai2 && ai2->name == nt->name) { builtinIface = true; break; }
                if ((C_ && C_->types.interfaceNames_.contains(nt->name)) || builtinIface)
                    out.emplace_back(i, nt->name);
            }
            return out;
        }
    }
    return {};
}

const TypeFact* CgModuleEnv::exportedTypeFromPath(const std::string& path,
                                                  const std::string& local) const {
    const ModuleSummary* m = summaryOfPath(path);
    if (!m) return nullptr;
    const TypeFact* tf = m->type(local);
    if (!tf || !m->isExported(tf->isPublic)) return nullptr;
    return tf;
}

const FuncFact* CgModuleEnv::exportedFuncFromPath(const std::string& path,
                                                  const std::string& local) const {
    const ModuleSummary* m = summaryOfPath(path);
    if (!m) return nullptr;
    const FuncFact* f = m->func(local);
    if (!f || !m->isExported(f->isPublic)) return nullptr;
    return f;
}

bool CgModuleEnv::hasExportedCtorFromPath(const std::string& path,
                                          const std::string& typeLocal) const {
    const ModuleSummary* m = summaryOfPath(path);
    if (!m) return false;
    const TypeFact* tf = m->type(typeLocal);
    if (!tf || !m->isExported(tf->isPublic)) return false;
    const MethodFact* mf = m->method(SymbolKey{m->id.path, typeLocal}, typeLocal);
    return mf && mf->isConstructor;
}

bool CgModuleEnv::isExportedIfaceFromPath(const std::string& path,
                                          const std::string& local) const {
    const TypeFact* tf = exportedTypeFromPath(path, local);
    return tf && isInterfaceFact(*tf);
}

// bug-220（2026-12-20）：接口拼写 → 身份键（resolveAdapterKeys / ifaceIdentityKey /
//   ifaceTraitSegment 共用）。`a.Shape` / `aura_mod_a.Shape` / 本地裸名都经
//   ModuleView::resolveTypeName；内置接口（interfaces.aurai）不在 summary ⇒ 回退
//   `{"builtin:interfaces", bare}`（与 bug-215 ① 的适配器身份约定逐字同源）。
std::optional<SymbolKey> CgModuleEnv::resolveIfaceKey(const std::string& ifaceSpelling) const {
    if (!view_ || !xmod_) return std::nullopt;
    if (auto k = view_->resolveTypeName(ifaceSpelling)) return k;
    std::string bare = ifaceSpelling;
    if (const size_t lt = bare.find('<'); lt != std::string::npos) bare = bare.substr(0, lt);
    if (const size_t sc = bare.rfind("::"); sc != std::string::npos) bare = bare.substr(sc + 2);
    if (const size_t dot = bare.rfind('.'); dot != std::string::npos) bare = bare.substr(dot + 1);
    for (const auto& ai : BuiltinRegistry::get().auraiInterfaces())
        if (ai && ai->name == bare) return SymbolKey{"builtin:interfaces", bare};
    return std::nullopt;
}

std::optional<SymbolKey> CgModuleEnv::resolveTypeIdentity(const std::string& spelling) const {
    if (!view_) return std::nullopt;
    return view_->resolveTypeIdentity(spelling);
}

bool CgModuleEnv::resolveAdapterKeys(const std::string& recSpelling,
                                     const std::string& ifaceSpelling,
                                     std::optional<SymbolKey>& recKey,
                                     std::optional<SymbolKey>& ifaceKey) const {
    recKey.reset();
    ifaceKey.reset();
    if (!view_ || !xmod_) return false;
    recKey = view_->resolveTypeName(recSpelling);
    if (!recKey) { recKey.reset(); return false; }
    ifaceKey = resolveIfaceKey(ifaceSpelling);
    if (!ifaceKey) { recKey.reset(); return false; }
    return true;
}

// bug-220：AdapterRef trait 的接口身份键（needed/emitted 集合与「同裸名多身份」冲突判定）。
std::string CgModuleEnv::ifaceIdentityKey(const std::string& ifaceSpelling) const {
    if (const auto k = resolveIfaceKey(ifaceSpelling))
        return "id:" + k->modulePath + "\x1f" + k->name;
    return "sp:" + ifaceSpelling;
}

// bug-220：接口身份的模块消歧段（仅同裸名冲突时由 trait 命名 helper 追加）。
std::string CgModuleEnv::ifaceTraitSegment(const std::string& ifaceSpelling) const {
    if (!view_) return {};
    if (const auto k = resolveIfaceKey(ifaceSpelling))
        return view_->ifaceDisambigSegment(*k);
    return {};
}

CgModuleEnv::AdapterRef CgModuleEnv::adapterRef(const std::string& recSpelling,
                                                const std::string& ifaceSpelling,
                                                const std::string& method,
                                                bool wantImpl) const {
    AdapterRef out;
    if (!resolveAdapterKeys(recSpelling, ifaceSpelling, out.recKey, out.ifaceKey)) return out;
    out.resolved = true;
    const ModuleSummary* owner = xmod_->adapterOwner(*out.recKey, *out.ifaceKey);
    out.hasOwner = owner != nullptr;
    out.ownedHere = owner && owner->id.path == view_->selfPath();
    if (owner) {
        out.cppName = view_->adapterCppName(*out.recKey, *out.ifaceKey, method, wantImpl);
        out.disambigSuffix = view_->adapterDisambigSuffix(*out.recKey, *out.ifaceKey);
    }
    return out;
}

std::string CgModuleEnv::adapterCacheKey(const std::string& recSpelling,
                                         const std::string& ifaceSpelling) const {
    std::optional<SymbolKey> rk, ik;
    if (resolveAdapterKeys(recSpelling, ifaceSpelling, rk, ik) && rk && ik) {
        // bug-215 ①：含接口身份（模块路径 + 本地名），同裸名不同模块的接口不再互相吞掉
        return "id:" + rk->modulePath + "\x1f" + rk->name + "\x1f"
             + ik->modulePath + "\x1f" + ik->name;
    }
    return "sp:" + recSpelling + "\x1f" + ifaceSpelling;
}

std::string CgModuleEnv::adapterDisambigSuffix(const std::string& recSpelling,
                                               const std::string& ifaceSpelling) const {
    std::optional<SymbolKey> rk, ik;
    if (!resolveAdapterKeys(recSpelling, ifaceSpelling, rk, ik) || !rk || !ik) return {};
    return view_ ? view_->adapterDisambigSuffix(*rk, *ik) : std::string();
}

std::vector<std::string> CgModuleEnv::implTypeArgsOf(const std::string& recSpelling,
                                                     const std::string& ifaceSpelling) const {
    std::vector<std::string> out;
    if (!view_ || !xmod_) return out;
    const std::optional<SymbolKey> recKey = view_->resolveTypeName(recSpelling);
    if (!recKey) return out;
    std::optional<SymbolKey> ifaceKey = view_->resolveTypeName(ifaceSpelling);
    if (!ifaceKey) {
        std::string bare = ifaceSpelling;
        if (const size_t lt = bare.find('<'); lt != std::string::npos) bare = bare.substr(0, lt);
        if (const size_t sc = bare.rfind("::"); sc != std::string::npos) bare = bare.substr(sc + 2);
        if (const size_t dot = bare.rfind('.'); dot != std::string::npos) bare = bare.substr(dot + 1);
        for (const auto& ai : BuiltinRegistry::get().auraiInterfaces())
            if (ai && ai->name == bare) { ifaceKey = SymbolKey{"builtin:interfaces", bare}; break; }
    }
    if (!ifaceKey) return out;
    const ModuleSummary* owner = xmod_->adapterOwner(*recKey, *ifaceKey);
    if (!owner) return out;
    for (const ImplFact& im : owner->impls) {
        if (!(im.record == *recKey) || !(im.iface == *ifaceKey) || !im.implDecl) continue;
        for (auto& ta : im.implDecl->implTypeArgs)
            out.push_back(ta && C_ ? C_->typeSys->mapType(*ta) : "???");
        return out;
    }
    return out;
}

// ============================================================
// feature-24 批 6（D1）：原 CodeGenerator 9 个跨模块辅助迁入（单源；旧名已删）
//   逻辑与批 5 逐字同口径（输出零漂移），区别仅：本地状态经 friend 读 cg_ 现场值。
// ============================================================

std::vector<std::string> CgModuleEnv::adapterImplMethodsOf(const std::string& ifaceSpelling) const {
    std::vector<std::string> out;
    const auto ifaceKey = resolveIfaceKey(ifaceSpelling);
    if (!ifaceKey) return out;
    if (ifaceKey->modulePath == "builtin:interfaces") {
        for (const auto& ai : BuiltinRegistry::get().auraiInterfaces()) {
            const auto* i = ai.get();
            if (!i || i->name != ifaceKey->name) continue;
            for (const auto& m : i->methods) {
                if (m.defaultBody || m.bodyKind == InterfaceMethodSig::BodyKind::CppBridge)
                    continue;
                out.push_back(m.name);
            }
        }
        return out;
    }
    const ModuleSummary* dm = xmod_ ? xmod_->summary(ifaceKey->modulePath) : nullptr;
    if (!dm) return out;
    for (const MethodFact* mf : dm->methodsOf(*ifaceKey)) {
        if (!mf) continue;
        if (mf->hasDefaultBody || mf->hasCppImpl) continue;
        out.push_back(mf->sig.name);
    }
    return out;
}

std::string CgModuleEnv::bareSymbolNs(const std::string& name) const {
    if (name.empty() || !C_) return {};
    // ① 本模块优先（声明级符号名；与旧实现同序）
    if (C_->mod.declaredFunNames_.contains(name)) return {};
    if (C_->types.registeredTypes_.contains(name)) return {};
    if (C_->types.interfaceNames_.contains(name)) return {};
    if (C_->mod.importNsNames_.contains(name)) return {};
    // 本模块 let 绑定的可调用值（闭包 / 方法值 / 协程闭包）——可能是具名调用，不能加导入前缀
    if (C_->syms.closureTaskVars_.contains(name) || C_->syms.callableObjVars_.contains(name)
        || C_->syms.uClosureVars_.contains(name) || C_->syms.gcULetVarNames_.contains(name)
        || C_->syms.coroClosureNames_.contains(name))
        return {};
    // ③ 非别名 import：命中即归属其命名空间（取第一个匹配，与旧实现同序）
    for (const auto& imp : C_->mod.imports_) {
        if (imp.isBuiltin || !imp.alias.empty()) continue;
        if (exportedFuncFromPath(imp.path, name)) return imp.nsName;
        if (hasExportedCtorFromPath(imp.path, name)) return imp.nsName;
        if (exportedTypeFromPath(imp.path, name)) return imp.nsName;
    }
    return {};
}

std::string CgModuleEnv::bareCtorNs(const std::string& name) const {
    if (name.empty() || !C_) return {};
    if (C_->types.registeredTypes_.contains(name)) return {};   // 本模块 record 的构造优先
    if (C_->mod.declaredFunNames_.contains(name)) return {};  // 本模块函数名同形（防御）
    for (const auto& imp : C_->mod.imports_) {
        if (imp.isBuiltin || !imp.alias.empty()) continue;
        if (hasExportedCtorFromPath(imp.path, name)) return imp.nsName;
    }
    return {};
}

std::string CgModuleEnv::bareTypeCppName(const std::string& name) const {
    if (name.empty() || !C_) return {};
    if (C_->types.registeredTypes_.contains(name)) return {};   // 本模块类型优先
    if (C_->types.interfaceNames_.contains(name)) return {};
    for (const auto& imp : C_->mod.imports_) {
        if (imp.isBuiltin || !imp.alias.empty()) continue;
        const TypeFact* tf = exportedTypeFromPath(imp.path, name);
        if (!tf) continue;
        // 「值语义」导出类型：enum（壳 struct）、interface（视图/基类 struct）与
        //   类型别名（using 已含完整类型）都不补 `*`；只有 record（堆对象）补 `*`。
        const bool isValueLike = tf->kind != TypeFact::Kind::Record
            && !(tf->type && dynamic_cast<const RecordSemType*>(tf->type.get()) != nullptr);
        return imp.nsName + "::" + name + (isValueLike ? "" : "*");
    }
    return {};
}

std::string CgModuleEnv::recordNsOf(const std::string& recName) const {
    if (recName.empty() || !C_) return {};
    // 批 11-FIX：`::` 前缀只在模板实参之前切分（`aura_mod_x::Box<aura_mod_y::Pt>` 的
    //   前缀 = `aura_mod_x`，不是模板实参里的 `::`）。
    std::string prefix, bare = recName;
    const auto ltAll = recName.find('<');
    if (const auto pos = recName.find("::");
        pos != std::string::npos && (ltAll == std::string::npos || pos < ltAll)) {
        prefix = recName.substr(0, pos);
        bare = recName.substr(pos + 2);
    }
    // 泛型实例名（`Box<int32_t>`）在导出表里以基名登记
    std::string base = bare;
    if (const auto lt = base.find('<'); lt != std::string::npos) base = base.substr(0, lt);
    // 本模块类型优先——仅裸名（带前缀 = 导入限定名：`alias::` / 批 11-FIX 非别名 `nsName::`）
    if (prefix.empty()
        && (C_->types.registeredTypes_.contains(base) || C_->types.registeredTypes_.contains(bare)))
        return {};
    for (const auto& imp : C_->mod.imports_) {
        if (imp.isBuiltin) continue;
        if (prefix.empty()) {
            if (!imp.alias.empty()) continue;   // 裸名只匹配非别名 import
        } else if (!(imp.alias == prefix || imp.nsName == prefix || imp.modName == prefix)) {
            // 前缀：别名 / 目标 nsName（批 11-FIX 非别名投影）/ 模块名（与 CrossModuleContext::resolve 同口径）
            continue;
        }
        const TypeFact* tf = exportedTypeFromPath(imp.path, base);
        if (!tf) continue;
        const bool isRec = tf->kind == TypeFact::Kind::Record
            || (tf->type && dynamic_cast<const RecordSemType*>(tf->type.get()) != nullptr);
        if (!isRec) continue;
        return imp.nsName;
    }
    return {};
}

std::string CgModuleEnv::recordClassName(const std::string& canonicalName) const {
    if (canonicalName.empty()) return canonicalName;
    if (canonicalName.find("::") != std::string::npos) return canonicalName;
    if (std::string ns = recordNsOf(canonicalName); !ns.empty())
        return ns + "::" + canonicalName;
    return canonicalName;
}

std::string CgModuleEnv::enumNsOf(const std::string& enumName) const {
    if (enumName.empty() || !C_) return {};
    // 批 11-FIX：同 recordNsOf——前缀只在模板实参之前切分；带前缀（`alias::` / 非别名
    //   `nsName::`）时不做本模块 registeredTypes_ 早退，前缀匹配 alias/nsName/modName。
    std::string prefix, bare = enumName;
    const auto ltAll = enumName.find('<');
    if (const auto pos = enumName.find("::");
        pos != std::string::npos && (ltAll == std::string::npos || pos < ltAll)) {
        prefix = enumName.substr(0, pos);
        bare = enumName.substr(pos + 2);
    }
    std::string base = bare;
    if (const auto lt = base.find('<'); lt != std::string::npos) base = base.substr(0, lt);
    if (prefix.empty()
        && (C_->types.registeredTypes_.contains(base) || C_->types.registeredTypes_.contains(bare)))
        return {};
    for (const auto& imp : C_->mod.imports_) {
        if (imp.isBuiltin) continue;
        if (prefix.empty()) {
            if (!imp.alias.empty()) continue;   // 裸名只匹配非别名 import
        } else if (!(imp.alias == prefix || imp.nsName == prefix || imp.modName == prefix)) {
            continue;
        }
        const TypeFact* tf = exportedTypeFromPath(imp.path, base);
        if (!tf) continue;
        const bool isEnum = tf->kind == TypeFact::Kind::Enum
            || (tf->type && dynamic_cast<const EnumSemType*>(tf->type.get()) != nullptr);
        if (!isEnum) continue;
        return imp.nsName;
    }
    return {};
}

std::string CgModuleEnv::enumShellName(const EnumSemType& en) const {
    const std::string& shell = en.canonicalName.empty() ? en.name : en.canonicalName;
    if (shell.empty()) return {};
    const std::string safe = CodeGenerator::safeName(shell);
    // ① 别名 import：Sema 已把模块别名写进 declModule ⇒ 直接用。
    if (!en.declModule.empty()) return en.declModule + "::" + safe;
    // ② 非别名 import：declModule 恒空，查导入 summary 把裸名翻成 `aura_mod_x::`。
    if (const std::string ns = enumNsOf(shell); !ns.empty())
        return ns + "::" + safe;
    // ③ 本模块声明 ⇒ 裸名（产物逐字节不变）。
    return safe;
}

std::string CgModuleEnv::implAdapterFullName(const std::string& recordKey,
                                             const std::string& ifaceName) const {
    const std::string recNs = recordNsOf(recordKey);
    std::string recBare = recordKey;
    if (const auto sc = recBare.rfind("::"); sc != std::string::npos)
        recBare = recBare.substr(sc + 2);
    std::string ifaceBare = ifaceName;
    if (const auto dot = ifaceBare.rfind('.'); dot != std::string::npos)
        ifaceBare = ifaceBare.substr(dot + 1);
    // bug-215 ①：冲突消歧段（无冲突为空串，既有产物逐字节不变）
    const std::string bare = CodeGenerator::safeName(recBare) + ifaceBare
        + adapterDisambigSuffix(recordKey, ifaceName);
    return recNs.empty() ? bare : (recNs + "::" + bare);
}

CgModuleEnv::AdapterName CgModuleEnv::adapterNameFor(const std::string& recordKey,
                                                     const std::string& ifaceName) const {
    AdapterName out;
    // 接口名可能是别名限定形态 `lib.Shape` ⇒ 适配器 C++ 名的接口后缀恒为裸接口名
    std::string ifaceBare = ifaceName;
    if (const auto dot = ifaceBare.rfind('.'); dot != std::string::npos)
        ifaceBare = ifaceBare.substr(dot + 1);
    // bug-215 ①：冲突消歧段（无冲突为空串，既有产物逐字节不变）
    out.bare = CodeGenerator::safeName(recordKey) + ifaceBare
        + adapterDisambigSuffix(recordKey, ifaceName);
    if (!localRecordHasImpl(recordKey))
        out.ns = recordNsOf(recordKey);
    return out;
}

// ============================================================
// feature-24 批 6（D2）：6 张旧表的精确等价派生查询
// ============================================================

bool CgModuleEnv::isImportedEnumSpelling(const std::string& qualified) const {
    if (!view_ || qualified.empty()) return false;
    for (const auto& edge : view_->imports()) {
        if (edge.isBuiltin || edge.targetPath.empty()) continue;
        const ModuleSummary* dm = summaryOfPath(edge.targetPath);
        if (!dm) continue;
        for (const auto& [tname, tf] : dm->types) {
            if (!dm->isExported(tf.isPublic)) continue;
            if (!isEnumFact(tf)) continue;
            if (!edge.alias.empty() && qualified == edge.alias + "." + tname) return true;
            if (!dm->id.moduleName.empty() && qualified == dm->id.moduleName + "." + tname) return true;
            if (!edge.moduleName.empty() && qualified == edge.moduleName + "." + tname) return true;
        }
    }
    return false;
}

bool CgModuleEnv::hasLocalRecordMethod(const std::string& recvSpelling,
                                       const std::string& method) const {
    if (!view_) return false;
    for (const auto& mf : view_->self().methods) {
        if (!mf.decl) continue;
        const MethodDecl& md = *mf.decl;
        if (!md.isConstructor && !md.receiverType.empty()
            && md.receiverType == recvSpelling && md.name == method)
            return true;
    }
    return false;
}

bool CgModuleEnv::localRecordHasImpl(const std::string& recvSpelling) const {
    if (!view_) return false;
    for (const auto& mf : view_->self().methods) {
        if (!mf.decl) continue;
        const MethodDecl& md = *mf.decl;
        if (!md.implInterface.empty() && md.receiverTypeArgs.empty()
            && md.receiverType == recvSpelling)
            return true;
    }
    return false;
}

bool CgModuleEnv::adapterImplDeclaredFor(const std::string& recvDotMethodKey) const {
    if (!view_ || !C_) return false;
    const ModuleSummary& self = view_->self();
    const std::string& selfPath = self.id.path;
    for (const auto& im : self.impls) {
        if (!im.implDecl || im.ownerPath != selfPath) continue;
        const MethodDecl& md = *im.implDecl;
        if ((md.receiverType + "." + md.name) != recvDotMethodKey) continue;
        if (C_->decls->ifaceMethodHasAdapterImpl(md.implInterface, md.name)) return true;
    }
    return false;
}

std::optional<bool> CgModuleEnv::localFuncThrows(const std::string& name) const {
    if (!view_) return std::nullopt;
    const FuncFact* f = view_->self().func(name);
    if (!f) return std::nullopt;
    return f->sig.throws;
}

std::optional<bool> CgModuleEnv::localMethodThrows(const std::string& recvSpelling,
                                                   const std::string& method) const {
    if (!view_) return std::nullopt;
    const std::string want = recvSpelling + "." + method;
    std::optional<bool> out;
    for (const auto& mf : view_->self().methods) {
        if (!mf.decl) continue;
        const MethodDecl& md = *mf.decl;
        if (md.isConstructor) continue;
        if ((md.receiverType + "." + md.name) != want) continue;
        const bool v = out.value_or(false) || mf.sig.throws;
        out = v;
    }
    return out;
}

std::vector<CgModuleEnv::ImplEntry> CgModuleEnv::implEntries() const {
    std::vector<ImplEntry> flat;
    if (!view_) return flat;

    // 模块视角下的拼写（复刻旧 exports 的 displayTypeKey：本地/内置裸名；别名优先点号）
    auto displaySpelling = [&](const std::string& fromPath, const SymbolKey& key,
                               bool dotSep) -> std::string {
        if (key.modulePath == fromPath || key.modulePath == "builtin:interfaces")
            return key.name;
        if (xmod_) {
            const auto& edges = xmod_->importsOf(fromPath);
            for (const auto& edge : edges) {
                if (!edge.isBuiltin && edge.targetPath == key.modulePath && !edge.alias.empty())
                    return dotSep ? SymbolSpeller::dot(edge.alias, key.name)
                                  : SymbolSpeller::colon(edge.alias, key.name);
            }
            for (const auto& edge : edges) {
                if (!edge.isBuiltin && edge.targetPath == key.modulePath) return key.name;
            }
        }
        return key.name;
    };

    // 复刻旧 exports.impls 的记录键拼写（本模块记录裸名；导入记录按本模块 import 边还原
    //   alias::name / 裸 name，多别名各产一份，排序去重）。
    auto implRecordSpellings = [&](const ModuleSummary& dep,
                                   const SymbolKey& rec) -> std::vector<std::string> {
        std::vector<std::string> out;
        if (rec.modulePath == dep.id.path || rec.modulePath == "builtin:interfaces") {
            out.push_back(rec.name);
        } else {
            if (xmod_) {
                for (const auto& edge : xmod_->importsOf(dep.id.path)) {
                    if (edge.isBuiltin || edge.targetPath != rec.modulePath) continue;
                    out.push_back(SymbolSpeller::colon(edge.alias, rec.name));
                }
            }
            if (out.empty()) out.push_back(rec.name);
            std::sort(out.begin(), out.end());
            out.erase(std::unique(out.begin(), out.end()), out.end());
        }
        return out;
    };

    // 与旧 interfaceImplementations_ 同序同覆盖语义（std::map：rec 字典序 → iface 字典序）
    std::map<std::string, std::map<std::string, std::vector<std::string>>> table;
    auto put = [&](const std::string& recKey, const std::string& ifaceSpelling,
                   std::vector<std::string> argCpp) {
        table[recKey][ifaceSpelling] = std::move(argCpp);
    };

    // 本地收集（self.methods 中带 implInterface 且非泛型 receiver）
    for (const auto& mf : view_->self().methods) {
        if (!mf.decl) continue;
        const MethodDecl& md = *mf.decl;
        if (md.implInterface.empty() || !md.receiverTypeArgs.empty()) continue;
        std::vector<std::string> argCpp;
        for (auto& ta : md.implTypeArgs)
            argCpp.push_back(ta && C_ ? C_->typeSys->mapType(*ta) : "???");
        put(md.receiverType, md.implInterface, std::move(argCpp));
    }
    // 导入收集（view.imports() 顺序；summary ImplFact）
    for (const auto& edge : view_->imports()) {
        if (edge.isBuiltin || edge.targetPath.empty()) continue;
        const ModuleSummary* dm = summaryOfPath(edge.targetPath);
        if (!dm) continue;
        const std::string prefix = edge.alias.empty() ? std::string() : edge.alias + "::";
        for (const ImplFact& im : dm->impls) {
            if (!im.implDecl) continue;
            const std::string ifaceSpelling =
                displaySpelling(dm->id.path, im.iface, /*dotSep=*/true);
            if (ifaceSpelling.empty()) continue;
            std::vector<std::string> argCpp;
            for (auto& ta : im.implDecl->implTypeArgs)
                argCpp.push_back(ta && C_ ? C_->typeSys->mapType(*ta) : "???");
            const std::vector<std::string> recSpellings = implRecordSpellings(*dm, im.record);
            for (const std::string& rs : recSpellings)
                put(prefix + rs, ifaceSpelling, argCpp);
        }
    }

    for (const auto& [recKey, ifaces] : table) {
        for (const auto& [ifaceSpelling, argCpp] : ifaces)
            flat.push_back(ImplEntry{recKey, ifaceSpelling, argCpp});
    }
    return flat;
}

bool CgModuleEnv::implEntryExists(const std::string& recordKey,
                                  const std::string& ifaceSpelling) const {
    const auto entries = implEntries();
    for (const auto& e : entries)
        if (e.recordKey == recordKey && e.ifaceSpelling == ifaceSpelling) return true;
    // 批 11-FIX：导入 record 的 canonicalName 带模块前缀（`aura_mod_x::Fib`）与 implEntries
    //   的展示拼写（本模块/非别名导入裸名、别名 `alias::name`）字形不同 ⇒ 带前缀时按解析
    //   身份再比一次（裸名键的既有精确匹配行为不变）。
    if (view_ && recordKey.find("::") != std::string::npos) {
        const auto wantKey = view_->resolveTypeName(recordKey);
        if (wantKey) {
            for (const auto& e : entries) {
                if (e.ifaceSpelling != ifaceSpelling) continue;
                const auto ek = view_->resolveTypeName(e.recordKey);
                if (ek && *ek == *wantKey) return true;
            }
        }
    }
    return false;
}

// ============================================================
// 初始化（feature-24 批 6：旧表 1–18 删除后只剩视角绑定 + 生成期 C.mod.declaredFunNames_）
// ============================================================

void CgModuleEnv::initFromSummary(const ModuleView& view, CgContext& c) {
    view_ = &view;
    C_ = &c;
    xmod_ = c.mod.xmod_;

    // 生成期状态 C.mod.declaredFunNames_（保留项；由 self.funcs 派生，main → aura_main）
    c.mod.declaredFunNames_.clear();
    for (const auto& [name, f] : view.self().funcs) {
        (void)f;
        c.mod.declaredFunNames_.insert(name == "main" ? "aura_main" : name);
    }
}

} // namespace Aura
