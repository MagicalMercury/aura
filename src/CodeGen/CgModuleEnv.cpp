#include "CgModuleEnv.h"
#include "CodeGen.h"
#include "../AST/Stmt.h"
#include "../AST/Type.h"
#include "../Sema/BuiltinRegistry.h"

#include <algorithm>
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
bool isRecordFact(const TypeFact& tf) {
    if (tf.kind == TypeFact::Kind::Record) return true;
    return tf.type && dynamic_cast<const RecordSemType*>(tf.type.get()) != nullptr;
}
bool isRecordOrEnumFact(const TypeFact& tf) { return isRecordFact(tf) || isEnumFact(tf); }

std::vector<const ASTNode*> paramDefaultsOf(const CallableFact& sig) {
    std::vector<const ASTNode*> out;
    out.reserve(sig.params.size());
    for (const auto& p : sig.params) out.push_back(p.defaultExpr);
    return out;
}

bool anyDefaultParam(const CallableFact& sig) {
    for (const auto& p : sig.params)
        if (p.defaultExpr) return true;
    return false;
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
        out.push_back(p.typeAst && cg_ ? cg_->mapType(*p.typeAst) : std::string());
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
                ptys.push_back(p.type && cg_ ? cg_->mapType(*p.type) : std::string());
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
        if ((cg_ && cg_->interfaceNames_.contains(nt->name)) || builtinIface)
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
                if ((cg_ && cg_->interfaceNames_.contains(nt->name)) || builtinIface)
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

CgModuleEnv::AdapterRef CgModuleEnv::adapterRef(const std::string& recSpelling,
                                                const std::string& ifaceSpelling,
                                                const std::string& method,
                                                bool wantImpl) const {
    AdapterRef out;
    if (!view_ || !xmod_) return out;
    const std::optional<SymbolKey> recKey = view_->resolveTypeName(recSpelling);
    if (!recKey) return out;
    std::optional<SymbolKey> ifaceKey = view_->resolveTypeName(ifaceSpelling);
    if (!ifaceKey) {
        // 内置接口（interfaces.aurai）不在 summary；身份键约定 {"builtin:interfaces", name}
        std::string bare = ifaceSpelling;
        if (const size_t lt = bare.find('<'); lt != std::string::npos) bare = bare.substr(0, lt);
        if (const size_t sc = bare.rfind("::"); sc != std::string::npos) bare = bare.substr(sc + 2);
        if (const size_t dot = bare.rfind('.'); dot != std::string::npos) bare = bare.substr(dot + 1);
        for (const auto& ai : BuiltinRegistry::get().auraiInterfaces())
            if (ai && ai->name == bare) {
                ifaceKey = SymbolKey{"builtin:interfaces", bare};
                break;
            }
    }
    if (!ifaceKey) return out;
    out.resolved = true;
    const ModuleSummary* owner = xmod_->adapterOwner(*recKey, *ifaceKey);
    out.hasOwner = owner != nullptr;
    out.ownedHere = owner && owner->id.path == view_->selfPath();
    if (owner) out.cppName = view_->adapterCppName(*recKey, *ifaceKey, method, wantImpl);
    return out;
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
            out.push_back(ta && cg_ ? cg_->mapType(*ta) : "???");
        return out;
    }
    return out;
}

// ============================================================
// 唯一派生点：ModuleView → 旧表 1–19（change.md §5.1.1）
// ============================================================

void CgModuleEnv::initFromSummary(const ModuleView& view, CodeGenerator& cg) {
    view_ = &view;
    cg_ = &cg;
    xmod_ = cg.xmod_;

    // ---- 清空旧表 1–19（可重复初始化；生成期状态 fnCallbackParams_/allIfaces_/
    //      pendingMethods_/declaredFunRetTypes_ 等不动 —— 表 21–23 行）----
    cg.coroutineFunctions_.clear();
    cg.gcUClosureReturningFns_.clear();
    cg.aliasRetTransparentFns_.clear();
    cg.fnDefaultArgs_.clear();
    cg.methodDefaultArgs_.clear();
    cg.fnParamCppTypes_.clear();
    cg.methodParamCppTypes_.clear();
    cg.ctorTemplateParams_.clear();
    cg.fnInterfaceParams_.clear();
    cg.methodInterfaceParams_.clear();
    cg.recordMethods_.clear();
    cg.recordMethodIface_.clear();
    cg.interfaceImplementations_.clear();
    cg.adapterImplDeclared_.clear();
    cg.fnThrows_.clear();
    cg.declaredFunNames_.clear();
    cg.fnParamTypeExprs_.clear();
    cg.importedEnumNames_.clear();

    const ModuleSummary& self = view.self();
    const std::string& selfPath = self.id.path;

    // 本地函数/方法/构造器/接口方法的「接口形参表」（旧 genFunDecl/genMethodDecl/
    //   genInterfaceDecl 的口径：形参 AST 是 NamedType 且名字 ∈ 本地接口或内置接口，
    //   记 (idx, 裸名)）。⚠️ 不能用 ParamFact::ifaceSpelling：`Iterator<int>`/`Comparable<T>`
    //   在内置泛型白名单里解析成 GenericSemType（非 InterfaceSemType）⇒ ifaceSpelling 为空，
    //   而旧表（及打包/视图转换）按 AST NamedType 名 "Iterator" 登记。
    auto ifaceParamsFromTypeAst = [&](const CallableFact& sig)
        -> std::vector<std::pair<size_t, std::string>> {
        std::vector<std::pair<size_t, std::string>> out;
        for (size_t i = 0; i < sig.params.size(); ++i) {
            const auto* nt = sig.params[i].typeAst
                ? dynamic_cast<const NamedType*>(sig.params[i].typeAst) : nullptr;
            if (!nt) continue;
            bool builtinIface = false;
            for (const auto& ai : BuiltinRegistry::get().auraiInterfaces())
                if (ai && ai->name == nt->name) { builtinIface = true; break; }
            if (cg.interfaceNames_.contains(nt->name) || builtinIface)
                out.emplace_back(i, nt->name);
        }
        return out;
    };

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

    // 复刻 extractExports 的 exports.impls 记录键拼写（本模块记录裸名；导入记录按本模块
    //   自己的 import 边还原 alias::name / 裸 name，多别名各产一份，排序去重）。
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

    // ============================================================
    // 18. importedEnumNames_ ← ModuleView 导入 summary 的 Enum TypeFact 限定名
    //     （源码限定拼写 = alias.name；另补 moduleName.name 防非别名模块名限定形态）
    // ============================================================
    for (const auto& edge : view.imports()) {
        if (edge.isBuiltin || edge.targetPath.empty()) continue;
        const ModuleSummary* dm = summaryOfPath(edge.targetPath);
        if (!dm) continue;
        for (const auto& [tname, tf] : dm->types) {
            if (!dm->isExported(tf.isPublic)) continue;
            if (!isEnumFact(tf)) continue;
            if (!edge.alias.empty()) cg.importedEnumNames_.insert(edge.alias + "." + tname);
            if (!dm->id.moduleName.empty())
                cg.importedEnumNames_.insert(dm->id.moduleName + "." + tname);
            if (!edge.moduleName.empty())
                cg.importedEnumNames_.insert(edge.moduleName + "." + tname);
        }
    }

    // ============================================================
    // 内置接口（interfaces.aurai）的方法表（旧 genInterfaceDecl 的注册面）：
    //   builtin 接口不在 summary 里（批 4 无 builtin 伪模块）⇒ 从 BuiltinRegistry 补，
    //   与旧 A 遍 genInterfaceDecl 注册逐字同口径（先注册内置，本地接口随后覆盖）。
    // ============================================================
    for (const auto& ai : BuiltinRegistry::get().auraiInterfaces()) {
        if (!ai) continue;
        const std::string iname = ai->name;
        for (const auto& m : ai->methods) {
            const std::string key = iname + "." + m.name;
            std::vector<std::string> ptys;
            ptys.reserve(m.params.size());
            for (const auto& p : m.params) ptys.push_back(p.type ? cg.mapType(*p.type) : "");
            cg.methodParamCppTypes_[key] = std::move(ptys);
            cg.methodInterfaceParams_.erase(key);
            for (size_t i = 0; i < m.params.size(); ++i) {
                auto* nt = m.params[i].type
                    ? dynamic_cast<const NamedType*>(m.params[i].type.get()) : nullptr;
                if (!nt) continue;
                bool builtinIface = false;
                for (const auto& ai2 : BuiltinRegistry::get().auraiInterfaces())
                    if (ai2 && ai2->name == nt->name) { builtinIface = true; break; }
                if (cg.interfaceNames_.contains(nt->name) || builtinIface)
                    cg.methodInterfaceParams_[key].emplace_back(i, nt->name);
            }
        }
    }

    // ============================================================
    // 本地函数（row 1,2,3,4,6,9,15,16,17）
    // ============================================================
    for (const auto& [name, f] : self.funcs) {
        // 16. declaredFunNames_（main → aura_main）
        cg.declaredFunNames_.insert(name == "main" ? "aura_main" : name);
        // 1. coroutineFunctions_
        if (f.sig.isCoroutine) cg.coroutineFunctions_.insert(name);
        // 2/3. F 家族（closureReturn 分类）
        if (f.closureReturn == ClosureReturnKind::GcUClosure)
            cg.gcUClosureReturningFns_.insert(name);
        if (f.closureReturn == ClosureReturnKind::AliasTransparent)
            cg.aliasRetTransparentFns_.insert(name);
        // 4. fnDefaultArgs_（仅当有默认值才建键，与旧 DeclFun 同）
        if (anyDefaultParam(f.sig)) cg.fnDefaultArgs_[name] = paramDefaultsOf(f.sig);
        // 6. fnParamCppTypes_：用 ParamFact::typeAst + 既有 mapType（保持裸泛型名 T 等
        //    旧拼写；mapSemType 会把未绑定泛型折叠成 auto，不适用于旧表值）
        {
            std::vector<std::string> ptys;
            ptys.reserve(f.sig.params.size());
            for (const auto& p : f.sig.params)
                ptys.push_back(p.typeAst ? cg.mapType(*p.typeAst) : "");
            cg.fnParamCppTypes_[name] = std::move(ptys);
        }
        // 17. fnParamTypeExprs_
        {
            std::vector<const TypeExpr*> ptes;
            ptes.reserve(f.sig.params.size());
            for (const auto& p : f.sig.params) ptes.push_back(p.typeAst);
            cg.fnParamTypeExprs_[name] = std::move(ptes);
        }
        // 9. fnInterfaceParams_（函数；旧 AST 判据，含内置泛型接口 Iterator/Comparable）
        if (const auto ips = ifaceParamsFromTypeAst(f.sig); !ips.empty())
            cg.fnInterfaceParams_[name] = ips;
        // 15. fnThrows_（旧表对每个函数都建槽，值 = throws 的 OR）
        {
            bool& slot = cg.fnThrows_[name];
            slot = slot || f.sig.throws;
        }
    }

    // ============================================================
    // 本地方法 / 构造器 / 接口方法（row 1,5,7,10,11,12,13,14,15；接口方法另含 row 7/10）
    // ============================================================
    for (const auto& mf : self.methods) {
        if (mf.decl) {
            const MethodDecl& md = *mf.decl;
            // 1. 协程：旧固定点对所有 MethodDecl（含构造器）按 receiverType.name 登记
            if (mf.sig.isCoroutine)
                cg.coroutineFunctions_.insert(md.receiverType + "." + md.name);
            // 11. recordMethods_（非构造器；receiver 原文拼写 → 方法名）
            if (!md.isConstructor && !md.receiverType.empty())
                cg.recordMethods_[md.receiverType].insert(md.name);
            // 15. fnThrows_（构造器不入；旧表对每个非构造器方法建槽）
            if (!md.isConstructor) {
                bool& slot = cg.fnThrows_[md.receiverType + "." + md.name];
                slot = slot || mf.sig.throws;
            }
            // 5. methodDefaultArgs_（有默认值才建键；构造器键 = receiverType）
            if (anyDefaultParam(mf.sig)) {
                const std::string key = md.isConstructor
                    ? md.receiverType : (md.receiverType + "." + md.name);
                cg.methodDefaultArgs_[key] = paramDefaultsOf(mf.sig);
            }
            // 6/7. 形参 C++ 类型（构造器入 fnParamCppTypes_[receiverType]；方法入
            //      methodParamCppTypes_[receiverType.name]）
            std::vector<std::string> ptys;
            ptys.reserve(mf.sig.params.size());
            for (const auto& p : mf.sig.params)
                ptys.push_back(p.typeAst ? cg.mapType(*p.typeAst) : "");
            if (md.isConstructor) {
                cg.fnParamCppTypes_[md.receiverType] = ptys;
                // 8. ctorTemplateParams_
                cg.ctorTemplateParams_[md.receiverType] = mf.receiverTypeArgs;
                // 9. 构造器接口形参入 fnInterfaceParams_[receiverType]（旧 AST 判据）
                cg.fnInterfaceParams_.erase(md.receiverType);
                if (const auto ips = ifaceParamsFromTypeAst(mf.sig); !ips.empty())
                    cg.fnInterfaceParams_[md.receiverType] = ips;
            } else {
                const std::string key = md.receiverType + "." + md.name;
                cg.methodParamCppTypes_[key] = ptys;
                // 10. methodInterfaceParams_（旧 AST 判据，含内置泛型接口）
                cg.methodInterfaceParams_.erase(key);
                if (const auto ips = ifaceParamsFromTypeAst(mf.sig); !ips.empty())
                    cg.methodInterfaceParams_[key] = ips;
            }
            // 12/13. 显式 impl（本地收集）：非空 implInterface 且非泛型 receiver
            if (!md.implInterface.empty() && md.receiverTypeArgs.empty()) {
                std::vector<std::string> argCpp;
                for (auto& ta : md.implTypeArgs)
                    argCpp.push_back(ta ? cg.mapType(*ta) : "???");
                cg.interfaceImplementations_[md.receiverType][md.implInterface] = std::move(argCpp);
                cg.recordMethodIface_[md.receiverType][md.name] = md.implInterface;
            }
        } else if (mf.ifaceDefaultDecl) {
            // 接口方法（局部接口）：旧 genInterfaceDecl 对所有方法（纯虚/默认/CppBridge）
            //   注册 methodParamCppTypes_ / methodInterfaceParams_（键 接口名.方法名）。
            // 1. 接口默认方法协程
            if (mf.hasDefaultBody && mf.sig.isCoroutine)
                cg.coroutineFunctions_.insert(mf.receiverSpelling + "." + mf.sig.name);
            const std::string key = mf.receiverSpelling + "." + mf.sig.name;
            std::vector<std::string> ptys;
            ptys.reserve(mf.sig.params.size());
            for (const auto& p : mf.sig.params)
                ptys.push_back(p.typeAst ? cg.mapType(*p.typeAst) : "");
            cg.methodParamCppTypes_[key] = std::move(ptys);
            cg.methodInterfaceParams_.erase(key);
            if (const auto ips = ifaceParamsFromTypeAst(mf.sig); !ips.empty())
                cg.methodInterfaceParams_[key] = ips;
        }
    }

    // 14. adapterImplDeclared_（仅本地 owner：self.impls 均为 ownerPath==self）
    for (const auto& im : self.impls) {
        if (!im.implDecl || im.ownerPath != selfPath) continue;
        const MethodDecl& md = *im.implDecl;
        if (cg.ifaceMethodHasAdapterImpl(md.implInterface, md.name))
            cg.adapterImplDeclared_.insert(md.receiverType + "." + md.name);
    }

    // 本地方法键集合（旧 collectImportedMethodIfaceParams 的 localMethods：
    //   程序里所有 MethodDecl 的 receiverType+"."+name —— 含构造器）
    std::set<std::string> localMethodKeys;
    for (const auto& mf : self.methods)
        if (mf.decl) localMethodKeys.insert(mf.decl->receiverType + "." + mf.decl->name);

    // ============================================================
    // 导入侧（row 9/10 导入合并、row 13 导入条目、row 19）
    // ============================================================
    for (const auto& edge : view.imports()) {
        if (edge.isBuiltin || edge.targetPath.empty()) continue;
        const ModuleSummary* dm = summaryOfPath(edge.targetPath);
        if (!dm) continue;
        const std::string prefix = edge.alias.empty() ? std::string() : edge.alias + "::";

        // 9. 导入函数接口形参（旧 collectImportedFnIfaceParams：只并非别名 import）
        if (edge.alias.empty()) {
            for (const auto& [fnName, ff] : dm->funcs) {
                if (!dm->isExported(ff.isPublic)) continue;
                if (cg.declaredFunNames_.contains(fnName)) continue;   // 本模块同名优先
                for (size_t i = 0; i < ff.sig.params.size(); ++i)
                    if (!ff.sig.params[i].ifaceSpelling.empty())
                        cg.fnInterfaceParams_[fnName].emplace_back(
                            i, ff.sig.params[i].ifaceSpelling);
            }
        }

        // 10. 导入方法接口形参（旧 collectImportedMethodIfaceParams：所有 import 带前缀）
        {
            std::set<std::string> seenCanon;   // 旧导出表按 canonicalName 去重（别名类型同一键）
            for (const auto& [tname, tf] : dm->types) {
                if (!dm->isExported(tf.isPublic)) continue;
                if (!isRecordOrEnumFact(tf)) continue;
                std::string canon = tname;
                if (tf.type) {
                    if (auto* r = dynamic_cast<const RecordSemType*>(tf.type.get());
                        r && !r->canonicalName.empty())
                        canon = r->canonicalName;
                    else if (auto* e = dynamic_cast<const EnumSemType*>(tf.type.get()))
                        canon = !e->canonicalName.empty() ? e->canonicalName : e->name;
                }
                if (!seenCanon.insert(canon).second) continue;
                for (const MethodFact* mfp :
                     dm->methodsOf(SymbolKey{dm->id.path, tname})) {
                    if (!mfp || mfp->isConstructor || mfp->hasDefaultBody || !mfp->decl) continue;
                    const std::string key = canon + "." + mfp->sig.name;
                    const std::string fullKey = prefix + key;
                    if (localMethodKeys.contains(fullKey) || localMethodKeys.contains(key))
                        continue;   // 本模块同名方法优先
                    for (size_t i = 0; i < mfp->sig.params.size(); ++i)
                        if (!mfp->sig.params[i].ifaceSpelling.empty())
                            cg.methodInterfaceParams_[fullKey].emplace_back(
                                i, mfp->sig.params[i].ifaceSpelling);
                }
            }
        }

        // 13（导入条目）/ 19. importedImplMethodIface_ + importedImplAdapters_
        for (const ImplFact& im : dm->impls) {
            if (!im.implDecl) continue;
            const std::string ifaceSpelling =
                displaySpelling(dm->id.path, im.iface, /*dotSep=*/true);
            if (ifaceSpelling.empty()) continue;
            std::vector<std::string> argCpp;
            for (auto& ta : im.implDecl->implTypeArgs)
                argCpp.push_back(ta ? cg.mapType(*ta) : "???");
            const std::vector<std::string> recSpellings = implRecordSpellings(*dm, im.record);
            for (const std::string& rs : recSpellings) {
                const std::string recKey = prefix + rs;
                cg.interfaceImplementations_[recKey][ifaceSpelling] = argCpp;
                // feature-24 批 5：importedImplMethodIface_/importedImplAdapters_ 已删除
                //   （消费点改走 summary MethodFact::implIface + env_.adapterRef）。
            }
        }
    }
}

} // namespace Aura
