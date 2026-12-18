#include "ModuleSummaryBuilder.h"
#include "CoroAnalysis.h"
#include "CrossModuleContext.h"
#include "TypeFacts.h"

#include "../Sema/SemAnalyzer.h"

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Aura::meta {

namespace {

// 剥掉泛型实参后缀与 `alias::` / `alias.` 前缀（仅用于 resolve 失败时的本地回退键）
std::string stripPrefixAndGenerics(const std::string& spelling) {
    std::string base = spelling;
    if (const auto lt = base.find('<'); lt != std::string::npos) base = base.substr(0, lt);
    std::size_t pos = 0;
    if (const auto sc = base.rfind("::"); sc != std::string::npos) pos = sc + 2;
    if (const auto dot = base.rfind('.'); dot != std::string::npos && dot + 1 > pos) pos = dot + 1;
    return base.substr(pos);
}

// 从 TypeDecl 递归收集 GenericTypeRef 名（MethodDecl 无 typeParams 字段时用）
std::size_t countDefaultParams(const std::vector<Param>& params) {
    std::size_t n = 0;
    for (const auto& p : params)
        if (p.defaultExpr) ++n;
    return n;
}

} // namespace

std::unique_ptr<ModuleSummary> ModuleSummaryBuilder::build(const SemAnalyzer& sema,
                                                           const Program& program,
                                                           const ModuleId& id,
                                                           const CrossModuleContext& ctx) {
    auto out = std::make_unique<ModuleSummary>();
    out->id = id;
    out->anyPublic = sema.hasAnyPub_;
    const std::string modPath = id.path;

    using AliasMap = std::unordered_map<std::string, std::vector<std::string>>;
    using RegMap = std::unordered_map<std::string, bool>;

    // ------------------------------------------------------------
    // 前置：Program AST 索引 + CodeGen 旧表模拟
    // ------------------------------------------------------------
    std::unordered_map<std::string, const FunDecl*> funDecls;
    std::unordered_map<std::string, const TypeDecl*> typeDecls;
    std::unordered_map<std::string, const InterfaceDecl*> ifaceDeclsByName;
    std::unordered_map<std::string, const MethodDecl*> ctorDeclByType;
    std::unordered_set<const MethodDecl*> localMethodDecls;
    std::vector<const MethodDecl*> methodDecls;      // 声明序（非 comptime）
    std::vector<const InterfaceDecl*> ifaceDecls;    // 声明序

    for (const auto& d : program.decls) {
        if (!d) continue;
        if (auto* f = dynamic_cast<const FunDecl*>(d.get())) {
            if (!f->isComptime) funDecls.emplace(f->name, f);
        } else if (auto* t = dynamic_cast<const TypeDecl*>(d.get())) {
            typeDecls.emplace(t->name, t);
        } else if (auto* i = dynamic_cast<const InterfaceDecl*>(d.get())) {
            ifaceDecls.push_back(i);
            ifaceDeclsByName.emplace(i->name, i);
        } else if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
            if (isComptimeMethod(*m)) continue;
            methodDecls.push_back(m);
            localMethodDecls.insert(m);
            if (m->isConstructor) {
                const std::string recvBase = stripPrefixAndGenerics(m->receiverType);
                if (m->name == recvBase)
                    ctorDeclByType.emplace(recvBase, m);
            }
        }
    }

    // registeredTypes / aliasTemplateParams：模拟 CodeGen 的 registeredTypes_ 与
    // typeAliasTemplateParams_（CodeGen.cpp:662-718 + DeclGen.cpp:30-64）。
    //   registeredTypes value = 是否堆类型；接口名也以 false 放入（等价于旧
    //   interfaceNames_ 在 collectTParams 中的排除）；函数名按旧表也登记 false。
    AliasMap aliasTemplateParams;
    RegMap registeredTypes;
    for (const auto& d : program.decls) {
        if (!d || isComptimeDecl(*d)) continue;
        if (auto* t = dynamic_cast<const TypeDecl*>(d.get())) {
            const bool isEnum = dynamic_cast<const EnumTypeExpr*>(t->type.get()) != nullptr;
            registeredTypes[t->name] = !isEnum;
        } else if (auto* i = dynamic_cast<const InterfaceDecl*>(d.get())) {
            registeredTypes[i->name] = false;
        } else if (auto* f = dynamic_cast<const FunDecl*>(d.get())) {
            registeredTypes[f->name] = false;
        }
    }
    // 按声明序：genTypeDecl 的非记录/非枚举别名先 registerTypeName(name,false)，
    // 再算 typeAliasTemplateParams_（Record/Enum 不进入别名表）。
    for (const auto& d : program.decls) {
        if (!d || isComptimeDecl(*d)) continue;
        auto* t = dynamic_cast<const TypeDecl*>(d.get());
        if (!t || !t->type) continue;
        if (dynamic_cast<const EnumTypeExpr*>(t->type.get())) {
            registeredTypes[t->name] = false;
            continue;
        }
        if (!dynamic_cast<const RecordType*>(t->type.get()))
            registeredTypes[t->name] = false;   // 其它类型别名 → 非堆
        auto tparams = aliasTemplateParamsOf(*t, aliasTemplateParams, registeredTypes);
        if (!tparams.empty()) aliasTemplateParams[t->name] = std::move(tparams);
    }

    const Scope* globalScope = nullptr;
    for (auto& scope : sema.symtab_.allScopes()) {
        if (scope->kind() == ScopeKind::Global) { globalScope = scope.get(); break; }
    }
    if (!globalScope) return out;

    // 内置 .aurai 接口（Stringer/Comparable/Iterator）由 declareTopLevel 也注册进
    // Global scope（未标 isImported）——它们不是本模块声明的类型，builder 要排除。
    auto isBuiltinAuraiIface = [](const std::string& n) {
        for (const auto& ai : BuiltinRegistry::get().auraiInterfaces())
            if (ai && ai->name == n) return true;
        return false;
    };

    // ------------------------------------------------------------
    // buildTypes：Global scope 非 imported 的 TypeAlias / Interface
    // ------------------------------------------------------------
    globalScope->forEach([&](const std::string& name, const Symbol& sym) {
        if (sym.isImported) return;
        if (sym.kind == SymKind::TypeAlias) {
            TypeFact tf;
            tf.name = name;
            if (dynamic_cast<const RecordSemType*>(sym.type.get()))
                tf.kind = TypeFact::Kind::Record;
            else if (dynamic_cast<const EnumSemType*>(sym.type.get()))
                tf.kind = TypeFact::Kind::Enum;
            else
                tf.kind = TypeFact::Kind::Alias;
            tf.type = sym.type ? sym.type->clone() : nullptr;
            tf.typeParams = sym.typeParams;
            tf.where = sym.where;
            tf.isPublic = sym.isPublic;
            tf.aliasIsFunc = (tf.kind == TypeFact::Kind::Alias)
                          && isFuncAliasType(sym.type.get());
            if (const auto at = aliasTemplateParams.find(name);
                at != aliasTemplateParams.end())
                tf.aliasTemplateParams = at->second;
            const TypeDecl* td = nullptr;
            if (const auto it = typeDecls.find(name); it != typeDecls.end())
                td = it->second;
            tf.origin = Origin{modPath, td ? td->line : 0, td ? td->col : 0};
            out->types.emplace(name, std::move(tf));
        } else if (sym.kind == SymKind::Interface) {
            if (isBuiltinAuraiIface(name)) return;
            TypeFact tf;
            tf.name = name;
            tf.kind = TypeFact::Kind::Interface;
            tf.type = nullptr;           // B11：接口 type 恒空（方法事实走 methods）
            tf.typeParams = sym.typeParams;
            tf.where = sym.where;
            tf.isPublic = sym.isPublic;
            const InterfaceDecl* idc = nullptr;
            if (const auto it = ifaceDeclsByName.find(name);
                it != ifaceDeclsByName.end())
                idc = it->second;
            tf.origin = Origin{modPath, idc ? idc->line : 0, idc ? idc->col : 0};
            out->types.emplace(name, std::move(tf));
        }
    });

    // 本模块类型拼写 → SymbolKey：本模块 summary 尚未 publish，ctx.resolveTypeName
    // 拿不到本模块 summary ⇒ 本地类型先直接构造 {modPath, 本地名}，否则走 ctx。
    // feature-24 批 5：内置接口（interfaces.aurai：Stringer/Comparable/Iterator）统一键
    //   {"builtin:interfaces", name}（与 Sema resolveTypeKey 同口径）——否则
    //   `MethodFact::implIface` 对内置接口 impl 恒空（A2/A5 的 adapterOwner 依赖它）。
    auto resolveTypeKey = [&](const std::string& spelling) -> std::optional<SymbolKey> {
        if (spelling.empty()) return std::nullopt;
        const std::string base(stripTypeArgsAndPtr(spelling));
        if (!base.empty() && out->types.contains(base))
            return SymbolKey{modPath, base};
        for (const auto& ai : BuiltinRegistry::get().auraiInterfaces())
            if (ai && ai->name == base)
                return SymbolKey{"builtin:interfaces", base};
        return ctx.resolveTypeName(modPath, spelling);
    };

    auto fillParamIface = [&](ParamFact& pf, const SemType* t) {
        if (auto* it = dynamic_cast<const InterfaceSemType*>(t)) {
            pf.ifaceSpelling = it->name;
            pf.ifaceKey = resolveTypeKey(it->name);
        }
    };

    // 方法/构造器的「外层可调用对象类型参数」集合（receiverTypeArgs ∪ 方法显式
    // typeParams ∪ 签名里收集的泛型名）——用于 ParamFact::portableDefault 的
    // enclosingTypeParams（brief：receiver 泛型参数由调用方并入）。
    auto methodEnclosingTypeParams = [&](const MethodDecl& m) {
        std::set<std::string> s;
        for (auto& a : m.receiverTypeArgs) s.insert(a);
        for (auto& a : m.typeParams) s.insert(a);
        for (auto& p : m.params)
            if (p.type)
                collectTParamsForClassify(*p.type, s, aliasTemplateParams, registeredTypes);
        if (m.returnType)
            collectTParamsForClassify(*m.returnType, s, aliasTemplateParams, registeredTypes);
        return s;
    };

    auto makeParamFact = [&](const std::string& name,
                             std::unique_ptr<SemType> semType,
                             const TypeExpr* typeAst,
                             const ASTNode* defaultExpr,
                             bool hasDefault,
                             const std::set<std::string>& enclosing) {
        ParamFact pf;
        pf.name = name;
        pf.type = std::move(semType);
        pf.typeAst = typeAst;
        pf.defaultExpr = defaultExpr;
        pf.hasDefault = hasDefault;
        fillParamIface(pf, pf.type.get());
        pf.portableDefault = pf.defaultExpr
            ? isPortableDefault(*pf.defaultExpr, enclosing) : true;
        return pf;
    };

    // ------------------------------------------------------------
    // buildFuncs：Global scope 非 imported 的 Function 符号
    // ------------------------------------------------------------
    globalScope->forEach([&](const std::string& name, const Symbol& sym) {
        if (sym.isImported || sym.kind != SymKind::Function) return;
        const FunDecl* fd = nullptr;
        if (const auto it = funDecls.find(name); it != funDecls.end()) fd = it->second;

        FuncFact ff;
        ff.sig.name = name;
        std::vector<std::string> tparams;
        std::set<std::string> enclosing;
        if (fd) {
            tparams = collectFunTParamsForClassify(*fd, aliasTemplateParams, registeredTypes);
            enclosing.insert(tparams.begin(), tparams.end());
            ff.closureReturn =
                classifyClosureReturn(*fd, tparams, aliasTemplateParams, registeredTypes);
        } else {
            ff.closureReturn = ClosureReturnKind::None;
        }

        for (size_t i = 0; i < sym.params.size(); ++i) {
            const SymParam& sp = sym.params[i];
            std::unique_ptr<SemType> ptype = sp.type ? sp.type->clone() : ErrorSemType::make();
            const TypeExpr* typeAst = nullptr;
            const ASTNode* defaultExpr = nullptr;
            bool hasDefault = sp.hasDefault;
            if (fd && i < fd->params.size()) {
                const Param& ap = fd->params[i];
                typeAst = ap.type.get();
                defaultExpr = ap.defaultExpr.get();
                hasDefault = defaultExpr != nullptr;
            }
            ParamFact pf = makeParamFact(sp.name, std::move(ptype), typeAst,
                                         defaultExpr, hasDefault, enclosing);
            ff.sig.params.push_back(std::move(pf));
        }
        ff.sig.returnType = sym.type ? sym.type->clone() : ErrorSemType::make();
        ff.sig.throws = sym.throws;
        ff.sig.where = sym.where;
        ff.sig.isPublic = sym.isPublic;
        ff.sig.isCoroutine = false;
        // feature-24 批 5：`#Io{ sync = true }` 函数级事实（Sema 元数据挂载分析写入的声明集合）
        ff.sig.ioSync = fd && sema.ioSyncDecls_.contains(fd);
        ff.sig.origin = Origin{modPath, fd ? fd->line : 0, fd ? fd->col : 0};
        ff.isPublic = sym.isPublic;
        out->funcs.emplace(name, std::move(ff));
    });

    // ------------------------------------------------------------
    // buildCtors：带 ctorDeclared 的本地 TypeAlias 符号
    // ------------------------------------------------------------
    globalScope->forEach([&](const std::string& name, const Symbol& sym) {
        if (sym.isImported) return;
        if (sym.kind != SymKind::TypeAlias || !sym.ctorDeclared) return;
        const MethodDecl* md = nullptr;
        if (const auto it = ctorDeclByType.find(name); it != ctorDeclByType.end())
            md = it->second;

        MethodFact mf;
        mf.isConstructor = true;
        mf.receiver = SymbolKey{modPath, name};
        mf.receiverSpelling = name;
        if (md) mf.receiverTypeArgs = md->receiverTypeArgs;
        mf.sig.name = name;

        std::set<std::string> enclosing;
        if (md) enclosing = methodEnclosingTypeParams(*md);

        for (size_t i = 0; i < sym.ctorParams.size(); ++i) {
            const SymParam& sp = sym.ctorParams[i];
            std::unique_ptr<SemType> ptype = sp.type ? sp.type->clone() : ErrorSemType::make();
            const TypeExpr* typeAst = nullptr;
            const ASTNode* defaultExpr = nullptr;
            bool hasDefault = sp.hasDefault;
            if (md && i < md->params.size()) {
                const Param& ap = md->params[i];
                typeAst = ap.type.get();
                defaultExpr = ap.defaultExpr.get();
                hasDefault = defaultExpr != nullptr;
            }
            ParamFact pf = makeParamFact(sp.name, std::move(ptype), typeAst,
                                         defaultExpr, hasDefault, enclosing);
            mf.sig.params.push_back(std::move(pf));
        }
        // 防御：AST 参数比符号表多（正常不应发生）则补齐名字/默认值
        if (md && md->params.size() > sym.ctorParams.size()) {
            for (size_t i = sym.ctorParams.size(); i < md->params.size(); ++i) {
                const Param& ap = md->params[i];
                ParamFact pf = makeParamFact(ap.name, nullptr, ap.type.get(),
                                             ap.defaultExpr.get(),
                                             ap.defaultExpr != nullptr, enclosing);
                mf.sig.params.push_back(std::move(pf));
            }
        }
        const SemType* ctorRet = sym.ctorReturnType ? sym.ctorReturnType.get()
                                                    : sym.type.get();
        mf.sig.returnType = ctorRet ? ctorRet->clone() : ErrorSemType::make();
        mf.sig.throws = sym.throws;
        mf.sig.where = md ? md->where.get() : nullptr;   // B13：MethodDecl 自己的 where
        mf.sig.isPublic = sym.isPublic;
        mf.sig.isCoroutine = false;
        mf.sig.ioSync = md && sema.ioSyncDecls_.contains(md);   // 批 5：#Io{ sync = true }
        mf.sig.origin = Origin{modPath, md ? md->line : 0, md ? md->col : 0};
        mf.isConstructor = true;
        mf.hasDefaultBody = false;
        mf.hasCppImpl = md ? md->hasCppImpl : false;
        mf.defaultCount = static_cast<size_t>(
            std::count_if(mf.sig.params.begin(), mf.sig.params.end(),
                          [](const ParamFact& p) { return p.hasDefault; }));
        if (md && !md->implInterface.empty()) {
            mf.implIface = resolveTypeKey(md->implInterface);
            mf.implIfaceSpelling = md->implInterface;
        }
        mf.decl = md;
        mf.ifaceDefaultDecl = nullptr;
        out->methods.push_back(std::move(mf));
    });

    // ------------------------------------------------------------
    // buildMethods：普通方法（Program MethodDecl 声明序）
    // ------------------------------------------------------------
    for (const MethodDecl* m : methodDecls) {
        if (!m || m->isConstructor) continue;

        const InterfaceSemType::MethodSig* sig = nullptr;
        const std::string recvCanon = sema.recordTypeKey(m->receiverType);
        if (!recvCanon.empty()) {
            const auto tmIt = sema.typeMethods_.find(recvCanon);
            if (tmIt != sema.typeMethods_.end()) {
                for (const auto& s : tmIt->second) {
                    if (s.name == m->name) { sig = &s; break; }
                }
            }
        }

        MethodFact mf;
        mf.receiver = resolveTypeKey(m->receiverType);
        mf.receiverSpelling = m->receiverType;
        mf.receiverTypeArgs = m->receiverTypeArgs;
        mf.sig.name = m->name;

        std::set<std::string> enclosing = methodEnclosingTypeParams(*m);
        for (size_t i = 0; i < m->params.size(); ++i) {
            const Param& ap = m->params[i];
            std::unique_ptr<SemType> ptype;
            if (sig && i < sig->paramTypes.size() && sig->paramTypes[i])
                ptype = sig->paramTypes[i]->clone();
            ParamFact pf = makeParamFact(ap.name, std::move(ptype), ap.type.get(),
                                         ap.defaultExpr.get(),
                                         ap.defaultExpr != nullptr, enclosing);
            mf.sig.params.push_back(std::move(pf));
        }
        if (sig && sig->returnType)
            mf.sig.returnType = sig->returnType->clone();
        mf.sig.throws = sig ? sig->throws : m->throws;
        // where 来源：MethodDecl::where 优先，空则回退 MethodSig::where（Sema 同源回填）
        mf.sig.where = m->where ? m->where.get() : (sig ? sig->where : nullptr);
        mf.sig.isPublic = m->isPublic;
        mf.sig.isCoroutine = false;
        mf.sig.ioSync = sema.ioSyncDecls_.contains(m);          // 批 5：#Io{ sync = true }
        mf.sig.origin = Origin{modPath, m->line, m->col};
        mf.isConstructor = false;
        mf.hasDefaultBody = false;
        mf.hasCppImpl = m->hasCppImpl;
        mf.defaultCount = sig ? sig->defaultCount : countDefaultParams(m->params);
        if (!m->implInterface.empty()) {
            mf.implIface = resolveTypeKey(m->implInterface);
            mf.implIfaceSpelling = m->implInterface;
        }
        mf.decl = m;
        mf.ifaceDefaultDecl = nullptr;
        out->methods.push_back(std::move(mf));
    }

    // ------------------------------------------------------------
    // buildMethods：接口方法（全部入表：Pure / DefaultAura / CppBridge；P0-1）
    // ------------------------------------------------------------
    for (const InterfaceDecl* iface : ifaceDecls) {
        if (!iface) continue;
        const Symbol* isym = sema.symtab_.lookupGlobal(iface->name);
        const SymbolKey ifaceKey{modPath, iface->name};
        std::set<std::string> enclosing(iface->typeParams.begin(), iface->typeParams.end());
        for (size_t i = 0; i < iface->methods.size(); ++i) {
            const InterfaceMethodSig& im = iface->methods[i];
            const InterfaceSemType::MethodSig* isig = nullptr;
            if (isym && isym->kind == SymKind::Interface && i < isym->interfaceMethods.size())
                isig = &isym->interfaceMethods[i];

            MethodFact mf;
            mf.receiver = ifaceKey;
            mf.receiverSpelling = iface->name;
            mf.sig.name = im.name;
            for (size_t k = 0; k < im.params.size(); ++k) {
                const Param& ap = im.params[k];
                std::unique_ptr<SemType> ptype;
                if (isig && k < isig->paramTypes.size() && isig->paramTypes[k])
                    ptype = isig->paramTypes[k]->clone();
                ParamFact pf = makeParamFact(ap.name, std::move(ptype), ap.type.get(),
                                             ap.defaultExpr.get(),
                                             ap.defaultExpr != nullptr, enclosing);
                mf.sig.params.push_back(std::move(pf));
            }
            if (isig && isig->returnType)
                mf.sig.returnType = isig->returnType->clone();
            mf.sig.throws = im.throws;
            mf.sig.where = nullptr;   // plan：接口方法 where 恒 nullptr（约束在接口上）
            mf.sig.isPublic = iface->isPublic;
            mf.sig.isCoroutine = false;
            mf.sig.origin = Origin{modPath, iface->line, iface->col};
            mf.isConstructor = false;
            mf.hasDefaultBody = im.defaultBody != nullptr;
            mf.hasCppImpl = im.bodyKind == InterfaceMethodSig::BodyKind::CppBridge;
            mf.defaultCount = static_cast<size_t>(
                std::count_if(mf.sig.params.begin(), mf.sig.params.end(),
                              [](const ParamFact& p) { return p.hasDefault; }));
            mf.ifaceDefaultDecl = &im;   // P0-1：绝不强转成 MethodDecl*
            mf.decl = nullptr;
            out->methods.push_back(std::move(mf));
        }
    }

    // ------------------------------------------------------------
    // buildImpls：recordImplIfaces_ 里由本 Program 声明的 impl 方法
    //   （feature-24 批 3：Sema 表已迁为 map<SymbolKey, vector<ImplRef>>，记录/接口
    //    身份键直接用；仍只收 implDecl 属于本 Program 的 MethodDecl 指针集合的条目 ——
    //    跳过投影注入的借用 impl，否则 ownerPath 会被错标为本模块）
    // ------------------------------------------------------------
    for (const auto& [recKey, refs] : sema.recordImplIfaces_) {
        for (const ImplRef& imp : refs) {
            if (!imp.implDecl) continue;
            if (!localMethodDecls.contains(imp.implDecl)) continue;
            ImplFact im;
            im.record = recKey;
            im.iface = imp.iface;
            im.methodName = imp.implDecl->name;
            im.ownerPath = modPath;
            im.implDecl = imp.implDecl;
            im.origin = Origin{modPath, imp.implDecl->line, imp.implDecl->col};
            out->impls.push_back(std::move(im));
        }
    }

    // ------------------------------------------------------------
    // buildCtFacts：Program 顶层 #fun / #type / #const（声明序）
    // ------------------------------------------------------------
    for (const auto& d : program.decls) {
        if (!d) continue;
        if (auto* f = dynamic_cast<const FunDecl*>(d.get())) {
            if (!f->isComptime) continue;
            out->ctFacts.push_back(CtFact{CtFact::Kind::Fun, f->name, f->isPublic,
                                          Origin{modPath, f->line, f->col}});
        } else if (auto* mt = dynamic_cast<const MetaTypeDecl*>(d.get())) {
            out->ctFacts.push_back(CtFact{CtFact::Kind::Type, mt->name, mt->isPublic,
                                          Origin{modPath, mt->line, mt->col}});
        } else if (auto* hc = dynamic_cast<const HashConstDecl*>(d.get())) {
            out->ctFacts.push_back(CtFact{CtFact::Kind::Const, hc->name, hc->isPublic,
                                          Origin{modPath, hc->line, hc->col}});
        }
    }

    // ------------------------------------------------------------
    // 收尾：先建 methodsByReceiver（CoroAnalysis 的 methodIsCoro 要查索引），
    // 再跑模块内协程固定点（只写 sig.isCoroutine）。
    // ------------------------------------------------------------
    out->finalizeIndexes();
    CoroAnalysis::run(*out, program, ctx);   // 批 5：每函数读 sig.ioSync（不再传模块级开关）
    return out;
}

} // namespace Aura::meta
