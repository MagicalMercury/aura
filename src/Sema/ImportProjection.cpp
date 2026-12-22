// ============================================================
// ImportProjection.cpp — Sema 侧跨模块导入投影（feature-24 批 3，plan §4.1/§4.2）
//
// 职责：
//   · installImports / projectModule：从 CrossModuleContext 的 ModuleSummary 投影
//     类型/接口/构造器/函数/方法/impl/别名占位符（取代旧 importExports）
//   · 身份键解析 resolveTypeKey 与两张身份表的读写（hasIface / implsOf）
//   · 裁定 ①：非别名同名导入报错（先到先得仅作错误后的兼容占位）
//   · 旧 CodeGen 导出拼写 displayTypeKey（extractExports 用）
//
// 本地键规则（关键）：analyze 期间本模块 summary 尚未发布 ⇒ ctx.resolveTypeName
//   对本地名会失败。本模块类型/接口一律直接构造 {modulePath_, 本地名}；导入类型经
//   ctx.resolveTypeName；内置接口统一键 {"builtin:interfaces", name}。
// ============================================================
#include "SemAnalyzer.h"

#include "../Metadata/CrossModuleContext.h"
#include "../Metadata/ModuleSummary.h"
#include "../Metadata/TypeIdentity.h"
#include "../Metadata/TypeProjector.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Aura {

namespace {

// 去首尾空白、剥掉顶层类型实参后缀（第一个 '<' 起）、去尾部 '*'（可多次）。
std::string stripTypeSpelling(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    if (const std::size_t lt = s.find('<'); lt != std::string_view::npos) s = s.substr(0, lt);
    while (!s.empty() && s.back() == '*') s.remove_suffix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return std::string(s);
}

} // namespace

// ============================================================
// 身份键工具
// ============================================================

bool SemAnalyzer::isBuiltinIfaceName(std::string_view name) const {
    for (const auto& bi : BuiltinRegistry::get().auraiInterfaces())
        if (bi && bi->name == name) return true;
    return false;
}

std::optional<meta::SymbolKey> SemAnalyzer::resolveTypeKey(std::string_view spelling) const {
    const std::string base = stripTypeSpelling(spelling);
    if (base.empty()) return std::nullopt;
    // 拆前缀（最后一个 '.' 或 "::"）
    std::string prefix;
    std::string local = base;
    const std::size_t dotPos = base.rfind('.');
    const std::size_t colonPos = base.rfind("::");
    std::size_t sepPos = std::string::npos;
    std::size_t sepLen = 0;
    if (dotPos != std::string::npos) { sepPos = dotPos; sepLen = 1; }
    if (colonPos != std::string::npos && (sepPos == std::string::npos || colonPos > sepPos)) {
        sepPos = colonPos;
        sepLen = 2;
    }
    if (sepPos != std::string::npos) {
        prefix = base.substr(0, sepPos);
        local = base.substr(sepPos + sepLen);
    }
    if (local.empty()) return std::nullopt;

    if (prefix.empty()) {
        // 内置接口：统一伪模块键（批 7 builtin 条目将用同一路径）
        if (isBuiltinIfaceName(local))
            return meta::SymbolKey{"builtin:interfaces", local};
        // 本地类型/接口：先看本地 TypeDecl 名（覆盖「本地遮蔽同名导入」的 e3j 形态），
        // 再看符号表里非 imported 的 TypeAlias/Interface（覆盖本地 InterfaceDecl）。
        if (localTypeDeclNames_.contains(local))
            return meta::SymbolKey{modulePath_, local};
        if (const Symbol* s = symtab_.lookupGlobal(local);
            s && !s->isImported
            && (s->kind == SymKind::TypeAlias || s->kind == SymKind::Interface)) {
            return meta::SymbolKey{modulePath_, local};
        }
    }
    if (xmod_) {
        // G3（FC4-4）：用户类型解析统一走 CrossModuleContext 入口（含内置接口/内置类型统一键）；
        //   分析期本模块 summary 尚未发布，本地类型已在上方本地表命中。
        if (auto k = meta::resolveTypeIdentity(*xmod_, modulePath_, base)) return k;
    } else if (auto b = meta::builtinTypeIdentity(base)) {
        return b;
    }
    return std::nullopt;
}

std::vector<std::string>
SemAnalyzer::ifaceTypeParamsOfName(const std::string& ifaceName) const {
    if (ifaceName.empty()) return {};
    // 符号表命中优先（本地接口裸名 / 别名 `alias.Shape` / 内置接口）
    if (const Symbol* s = symtab_.lookup(ifaceName); s && !s->typeParams.empty())
        return s->typeParams;
    // 批 11-FIX：非别名导入接口的投影名带 nsName 前缀（`aura_mod_x.Shape`）——符号表键是
    //   裸名（或已被本地同名遮蔽）⇒ 经身份键回退 summary 的 TypeFact::typeParams。
    if (xmod_) {
        if (auto key = resolveTypeKey(ifaceName)) {
            if (key->modulePath == modulePath_) {
                if (const Symbol* s = symtab_.lookupGlobal(key->name)) return s->typeParams;
            } else if (const meta::ModuleSummary* sum = xmod_->summary(key->modulePath)) {
                if (const meta::TypeFact* tf = sum->type(key->name)) return tf->typeParams;
            }
        }
    }
    return {};
}

std::optional<meta::SymbolKey>
SemAnalyzer::resolveImplRecordKey(const std::string& typeName) const {
    if (typeName.empty()) return std::nullopt;
    // 先按 receiverType 规范名归一（本地别名 → 底层 Record/Enum canonicalName）
    const std::string canonical = recordTypeKey(typeName);
    if (!canonical.empty()) {
        if (auto k = resolveTypeKey(canonical)) return k;
    }
    // 导入 canonicalName 带 alias 前缀（`a::B`）或 base 名时 recordTypeKey 查不到
    return resolveTypeKey(typeName);
}

const std::vector<InterfaceSemType::MethodSig>*
SemAnalyzer::findMethodsByReceiver(const meta::SymbolKey& key) const {
    if (key.modulePath == modulePath_) {
        auto it = typeMethods_.find(key.name);
        if (it != typeMethods_.end()) return &it->second;
        return nullptr;
    }
    auto it = importedMethods_.find(key);
    return it != importedMethods_.end() ? &it->second : nullptr;
}

std::vector<std::string> SemAnalyzer::receiverTypeParamsOf(const std::string& canonicalName) const {
    const auto lt = canonicalName.find('<');
    if (lt == std::string::npos) return {};
    const std::string base = canonicalName.substr(0, lt);
    auto rk = resolveTypeKey(canonicalName);
    if (rk) {
        if (rk->modulePath == modulePath_) {
            if (Symbol* s = symtab_.lookup(rk->name))
                if (!s->typeParams.empty()) return s->typeParams;
        } else if (xmod_) {
            if (const auto* sum = xmod_->summary(rk->modulePath))
                if (const auto* tf = sum->type(rk->name))
                    if (!tf->typeParams.empty()) return tf->typeParams;
        }
    }
    if (Symbol* so = symtab_.lookup(base)) return so->typeParams;
    return {};
}

std::string SemAnalyzer::displayTypeKey(const meta::SymbolKey& key, bool dotSep) const {
    auto join = [&](const std::string& alias, const std::string& name) {
        return dotSep ? meta::SymbolSpeller::dot(alias, name)
                      : meta::SymbolSpeller::colon(alias, name);
    };
    if (key.modulePath == modulePath_ || key.modulePath == "builtin:interfaces")
        return key.name;
    if (xmod_) {
        // 优先带别名的直接 import 边（旧 importExports 的 qkey / iface 拼写形态）
        for (const auto& edge : xmod_->importsOf(modulePath_)) {
            if (!edge.isBuiltin && edge.targetPath == key.modulePath && !edge.alias.empty())
                return join(edge.alias, key.name);
        }
        for (const auto& edge : xmod_->importsOf(modulePath_)) {
            if (!edge.isBuiltin && edge.targetPath == key.modulePath)
                return key.name;   // 非别名
        }
    }
    return key.name;
}

bool SemAnalyzer::hasIface(std::string_view recKey, std::string_view iface) const {
    if (recKey.empty() || iface.empty()) return false;
    auto rk = resolveTypeKey(recKey);
    if (!rk) return false;
    auto ik = resolveTypeKey(iface);
    if (!ik) return false;
    auto it = recordImplIfaces_.find(*rk);
    if (it == recordImplIfaces_.end()) return false;
    for (const ImplRef& r : it->second)
        if (r.iface == *ik) return true;
    return false;
}

const std::vector<ImplRef>* SemAnalyzer::implsOf(std::string_view recKey) const {
    auto rk = resolveTypeKey(recKey);
    if (!rk) return nullptr;
    auto it = recordImplIfaces_.find(*rk);
    return it == recordImplIfaces_.end() ? nullptr : &it->second;
}

// ============================================================
// 裁定 ①：非别名同名导入冲突
// ============================================================

std::string SemAnalyzer::targetModuleName(const meta::ImportBinding& bind) const {
    if (xmod_) {
        if (const meta::ModuleEntry* e = xmod_->entry(bind.targetPath))
            return e->id.moduleName;
    }
    return bind.targetPath;
}

bool SemAnalyzer::importNameAllowed(const std::string& name, const meta::ImportBinding& bind) {
    if (!bind.alias.empty()) return true;   // 别名导入不参与裁定 ①
    const std::string curMod = targetModuleName(bind);
    const Symbol* ex = symtab_.lookupGlobal(name);
    if (ex && ex->isImported) {
        auto it = importNameOrigin_.find(name);
        if (it != importNameOrigin_.end() && it->second != curMod) {
            const std::string msg = "'" + name + "' is imported from both '" + it->second
                                  + "' and '" + curMod + "' in the same scope";
            if (currentImportNode_) error(*currentImportNode_, msg);
            else error(0, 0, msg);
            return false;   // 先到先得：已存在的符号不覆盖、继续
        }
    }
    // 记录来源（同模块重复 import 不报错：map 覆盖为同值）
    importNameOrigin_[name] = curMod;
    return true;
}

// ============================================================
// 导入投影
// ============================================================

void SemAnalyzer::installImports() {
    if (!xmod_) return;
    const auto& edges = xmod_->importsOf(modulePath_);
    std::size_t idx = 0;
    for (const meta::ImportEdge& e : edges) {
        const ImportDecl* node = idx < importDecls_.size() ? importDecls_[idx] : nullptr;
        currentImportNode_ = node;
        ++idx;
        if (e.isBuiltin) continue;   // 内置别名由 registerBuiltinImportAliases 处理
        const meta::ModuleSummary* src = xmod_->summary(e.targetPath);
        if (!src) continue;          // 依赖未发布（A15 下不应发生；防御跳过）
        meta::ImportBinding bind;
        bind.alias = e.alias;
        bind.targetPath = e.targetPath;
        bind.isBuiltin = false;
        projectModule(*src, bind);
    }
    currentImportNode_ = nullptr;
}

void SemAnalyzer::importFuncSymbol(const std::string& name, const meta::CallableFact& f,
                                   const meta::ImportBinding& bind) {
    Symbol sym;
    sym.kind = SymKind::Function;
    sym.name = name;
    sym.isImported = true;
    for (const meta::ParamFact& p : f.params) {
        SymParam sp;
        sp.name = p.name;
        sp.type = p.type ? meta::TypeProjector::project(*p.type, bind, *xmod_) : nullptr;
        if (p.defaultExpr) { sp.defaultExpr = p.defaultExpr->clone(); sp.hasDefault = true; }
        sym.params.push_back(std::move(sp));
    }
    sym.type = f.returnType ? meta::TypeProjector::project(*f.returnType, bind, *xmod_) : nullptr;
    sym.throws = f.throws;
    sym.where = f.where;   // 跨模块泛型约束（指针指向依赖模块 AST，常驻）
    // feature-24 批 8（D1 残余）：where AST 来源模块（诊断归属用；origin 缺失时回落 import 目标路径）
    sym.originModule = !f.origin.file.empty() ? f.origin.file : bind.targetPath;
    if (!importNameAllowed(name, bind)) return;   // 裁定 ①
    symtab_.defineGlobal(std::move(sym));
}

void SemAnalyzer::projectModule(const meta::ModuleSummary& src, const meta::ImportBinding& bind) {
    // 本 bind 因裁定 ① 被拒的符号名（避免 ctor/func 兼容路径绕过冲突再次定义）
    std::set<std::string> rejectedNames;

    // ---- types（按 src.isExported 过滤；B10 方法面在下面 methods 段）----
    for (const auto& [local, tf] : src.types) {
        if (!src.isExported(tf.isPublic)) continue;
        Symbol sym;
        sym.name = meta::SymbolSpeller::dot(bind.alias, local);
        if (tf.kind == meta::TypeFact::Kind::Interface) {
            sym.kind = SymKind::Interface;
            // 接口方法签名从 summary.methods（receiver = 摘要自己的接口键）现造
            // MethodSig；不得再依赖旧导出表的现造 InterfaceSemType（B11）
            const meta::SymbolKey ifaceKey{src.id.path, local};
            for (const meta::MethodFact* mf : src.methodsOf(ifaceKey)) {
                if (!mf) continue;
                InterfaceSemType::MethodSig ms;
                ms.name = mf->sig.name;
                ms.throws = mf->sig.throws;
                for (const meta::ParamFact& pf : mf->sig.params)
                    ms.paramTypes.push_back(pf.type
                        ? meta::TypeProjector::project(*pf.type, bind, *xmod_) : nullptr);
                ms.returnType = mf->sig.returnType
                    ? meta::TypeProjector::project(*mf->sig.returnType, bind, *xmod_) : nullptr;
                ms.hasDefault = mf->hasDefaultBody;
                ms.hasCppImpl = mf->hasCppImpl;
                ms.defaultCount = mf->defaultCount;
                ms.where = nullptr;   // 接口方法 where 恒 nullptr（约束在接口/默认方法自身）
                sym.interfaceMethods.push_back(std::move(ms));
            }
        } else {
            sym.kind = SymKind::TypeAlias;
            sym.type = tf.type ? meta::TypeProjector::project(*tf.type, bind, *xmod_)
                               : ErrorSemType::make();
        }
        sym.where = tf.where;
        // feature-24 批 8（D1 残余）：where AST 来源模块（诊断归属用；origin 缺失时回落 summary 路径）
        sym.originModule = !tf.origin.file.empty() ? tf.origin.file : src.id.path;
        sym.typeParams = tf.typeParams;
        sym.isImported = true;
        if (!importNameAllowed(sym.name, bind)) {
            rejectedNames.insert(sym.name);
            continue;
        }
        symtab_.defineGlobal(std::move(sym));
    }

    // ---- 构造器：合并进同名 TypeAlias（bug-146/152 规则；two forms 共用）----
    for (const meta::MethodFact& mf : src.methods) {
        if (!mf.isConstructor || !mf.receiver) continue;
        if (mf.receiver->modulePath != src.id.path) continue;   // ctor receiver = 导出类型自身
        const std::string& local = mf.receiver->name;
        const meta::TypeFact* tf = src.type(local);
        if (!tf || !src.isExported(tf->isPublic)) continue;
        const std::string ctorSymName = meta::SymbolSpeller::dot(bind.alias, local);
        if (rejectedNames.contains(ctorSymName)) continue;
        if (Symbol* tsym = symtab_.lookupGlobal(ctorSymName);
            tsym && tsym->kind == SymKind::TypeAlias) {
            tsym->ctorParams.clear();
            for (const meta::ParamFact& p : mf.sig.params) {
                SymParam sp;
                sp.name = p.name;
                sp.type = p.type ? meta::TypeProjector::project(*p.type, bind, *xmod_) : nullptr;
                if (p.defaultExpr) {
                    sp.defaultExpr = p.defaultExpr->clone();
                    sp.hasDefault = true;
                }
                tsym->ctorParams.push_back(std::move(sp));
            }
            tsym->ctorReturnType = mf.sig.returnType
                ? meta::TypeProjector::project(*mf.sig.returnType, bind, *xmod_) : nullptr;
            tsym->throws = mf.sig.throws;
            // B13：构造器自己的 where 存独立字段（不覆盖类型自身 where —— 类型 where
            //   仍供 applyTypeArgs 的跨模块泛型约束检查）
            tsym->ctorWhere = mf.sig.where;
            tsym->ctorDeclared = true;   // 无参构造函数 params 为空，须独立标志
            continue;
        }
        // 符号不存在（非别名/别名都应有 TypeAlias）→ importFuncSymbol 兼容路径（旧逻辑保留）
        importFuncSymbol(ctorSymName, mf.sig, bind);
    }

    // ---- funcs ----
    for (const auto& [name, ff] : src.funcs) {
        if (!src.isExported(ff.isPublic)) continue;
        importFuncSymbol(meta::SymbolSpeller::dot(bind.alias, name), ff.sig, bind);
    }

    // ---- methods：键 = 接收者 SymbolKey（不拼 alias 字符串）----
    for (const meta::MethodFact& mf : src.methods) {
        if (!mf.receiver) continue;
        const meta::TypeFact* recvType = src.type(mf.receiver->name);
        if (mf.receiver->modulePath == src.id.path) {
            // 方法随其接收者类型公开（README §12.5 规则 2）：按接收者类型导出判定
            if (!recvType || !src.isExported(recvType->isPublic)) continue;
        } else {
            // 扩展方法 / impl 形态（裁定 ③）：必须 implIface 存在且方法 isPublic 导出
            if (!mf.implIface.has_value() || !src.isExported(mf.sig.isPublic)) continue;
        }
        InterfaceSemType::MethodSig sig;
        sig.name = mf.sig.name;
        for (const meta::ParamFact& p : mf.sig.params)
            sig.paramTypes.push_back(p.type
                ? meta::TypeProjector::project(*p.type, bind, *xmod_) : nullptr);
        sig.returnType = mf.sig.returnType
            ? meta::TypeProjector::project(*mf.sig.returnType, bind, *xmod_) : nullptr;
        sig.throws = mf.sig.throws;
        sig.hasDefault = mf.hasDefaultBody;
        sig.hasCppImpl = mf.hasCppImpl;
        sig.defaultCount = mf.defaultCount;
        sig.where = mf.sig.where;
        // A9 多别名：同一 summary 被投影多次 → 同 key 同方法只保留一份（按方法名去重；
        //   先投影的别名拼写保留，首个 bind 的 alias 形态用于类型拼写）
        auto& dst = importedMethods_[*mf.receiver];
        bool dup = false;
        for (const auto& existing : dst)
            if (existing.name == sig.name) { dup = true; break; }
        if (!dup) dst.push_back(std::move(sig));
        // bug-194：导入方法名参与「同一 receiver 上同名方法」查重（键 = 接收者本地名，
        //   不含 alias，与 buildTypeMethods 的 recordTypeKey 同源）。接口方法不登记。
        if (mf.receiver->modulePath == src.id.path && recvType
            && recvType->kind != meta::TypeFact::Kind::Interface) {
            recordMethodNames_[mf.receiver->name].insert(mf.sig.name);
        }
    }

    // ---- impls：{recordKey, ifaceKey} 入表；implDecl 为 AST 指针（可空）----
    //   A9 多别名：同一 summary 被同一依赖的两个别名各投影一次 ⇒ 同 {record, iface, implDecl}
    //   只保留一份（否则 implHas 的 matchCount 会因重复条目误判「多实现不猜」）。
    for (const meta::ImplFact& im : src.impls) {
        auto& refs = recordImplIfaces_[im.record];
        bool dup = false;
        for (const ImplRef& r : refs)
            if (r.iface == im.iface && r.implDecl == im.implDecl) { dup = true; break; }
        if (!dup) refs.push_back(ImplRef{im.iface, im.implDecl});
        importedImplKeys_.insert(im.record);   // 借来的 impl：完整性由依赖模块验
    }

    // ---- 别名占位符（belongsToModule；供 inferMethodCall 检测命名空间调用）----
    if (!bind.alias.empty()) {
        Symbol aliasSym;
        aliasSym.kind = SymKind::Variable;
        aliasSym.name = bind.alias;
        aliasSym.belongsToModule = bind.alias;
        aliasSym.type = ErrorSemType::make();
        aliasSym.isImported = true;          // bug-166：别名占位符号同样不透传
        symtab_.defineGlobal(std::move(aliasSym));
    }
}

} // namespace Aura
