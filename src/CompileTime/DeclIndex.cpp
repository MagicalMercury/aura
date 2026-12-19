// ============================================================
// feature-21 Phase 3 · S2：DeclIndex 实现
//
// 权威：change.md §4.5（`change.md:525-691`）
// 简报：scripts/f21_p3_s2_brief.md
//
// S1 ⚠️7 修正：文档版 `collectTypeParamsFromType` 只覆盖 4 种 TypeExpr，
// 会漏掉出现在函数签名 `(int)->int` / 匿名 record / 元组 / enum 绑定类型里的泛型名。
// 此处按 `src/AST/Type.h` 真实字段补齐 4 个分支（不修改 AST）：
//   FunctionType  { paramTypes, returnType }
//   RecordType    { fields[].type }
//   TupleTypeExpr { elementTypes }
//   EnumTypeExpr  { bindingTypes }
// 与 Sema 侧 `forEachGenericRef`（DeclChecker.cpp:59-78）的覆盖面保持一致。
//
// feature-24 批 7（D2/D3）：可见性收口 —— 旧「扫 funs_/methods_ 按 isPublic 判跨模块」的
//   循环已删除，统一走 CrossModuleContext::visibleDecls/resolveAll（唯一实现）。
// ============================================================

#include "DeclIndex.h"
#include "../Metadata/CrossModuleContext.h"

#include <algorithm>
#include <set>

namespace Aura::ct {

namespace {

std::string baseTypeName(const std::string& t) {
    const auto lt = t.find('<');
    return lt == std::string::npos ? t : t.substr(0, lt);
}

// feature-21 P8：接收者类型名归一化 —— 剥 `#` 与 `\x1fmeta.` 两种哨兵前缀。
//   实测依据：`MethodDecl::receiverType` 是源码字符串（`Stmt.h:661`），解析器对 `#X` 接收者
//   保留 `#`（`DeclParser.cpp:943`，探针实测 `receiverType='#Command'`）；
//   而编译期构造值 `Value::s` 是 `\x1fmeta.Command`（`Evaluator.cpp:276`）。
//   本函数对两种形态都归一，从而**不依赖**具体来源 —— 索引侧与调用侧共用同一归一、幂等。
std::string normalizeReceiverKey(const std::string& t) {
    std::string s = t;
    if (s.rfind("\x1fmeta.", 0) == 0) s = s.substr(6);
    if (!s.empty() && s[0] == '#') s = s.substr(1);
    return s;
}

void collectTypeParamsFromType(const TypeExpr* t, std::vector<std::string>& out) {
    if (!t) return;
    if (auto* g = dynamic_cast<const GenericTypeRef*>(t)) {
        if (std::ranges::find(out, g->name) == out.end())
            out.push_back(g->name);
        return;
    }
    if (auto* n = dynamic_cast<const NamedType*>(t)) {
        for (const auto& a : n->typeArgs) collectTypeParamsFromType(a.get(), out);
        return;
    }
    if (auto* l = dynamic_cast<const ListType*>(t)) {
        collectTypeParamsFromType(l->elementType.get(), out);
        return;
    }
    if (auto* u = dynamic_cast<const UnionType*>(t)) {
        for (const auto& a : u->types) collectTypeParamsFromType(a.get(), out);
        return;
    }
    // ——— S1 ⚠️7 补充分支 ———
    if (auto* ft = dynamic_cast<const FunctionType*>(t)) {
        for (const auto& p : ft->paramTypes) collectTypeParamsFromType(p.get(), out);
        collectTypeParamsFromType(ft->returnType.get(), out);
        return;
    }
    if (auto* rt = dynamic_cast<const RecordType*>(t)) {
        for (const auto& [name, type] : rt->fields) collectTypeParamsFromType(type.get(), out);
        return;
    }
    if (auto* tt = dynamic_cast<const TupleTypeExpr*>(t)) {
        for (const auto& e : tt->elementTypes) collectTypeParamsFromType(e.get(), out);
        return;
    }
    if (auto* et = dynamic_cast<const EnumTypeExpr*>(t)) {
        for (const auto& b : et->bindingTypes) collectTypeParamsFromType(b.get(), out);
        return;
    }
}

std::vector<std::string> typeParamsOf(const FunDecl& f) {
    if (!f.typeParams.empty()) return f.typeParams;
    std::vector<std::string> out;
    for (const auto& p : f.params) collectTypeParamsFromType(p.type.get(), out);
    collectTypeParamsFromType(f.returnType.get(), out);
    return out;
}

std::vector<std::string> typeParamsOf(const MethodDecl& m) {
    std::vector<std::string> out = m.receiverTypeArgs;
    for (const auto& p : m.params) collectTypeParamsFromType(p.type.get(), out);
    collectTypeParamsFromType(m.returnType.get(), out);
    return out;
}

} // namespace

void DeclIndex::registerFun(const std::string& modulePath, const FunDecl* f) {
    if (!f) return;
    if (funByDecl_.count(f)) return;
    auto info = std::make_unique<FunInfo>(FunInfo{
        .decl = f, .typeParams = typeParamsOf(*f), .isComptime = f->isComptime,
        .modulePath = modulePath, .isPublic = f->isPublic});
    funByDecl_[f] = info.get();
    funs_.push_back(std::move(info));
}

void DeclIndex::registerMethod(const std::string& modulePath, const MethodDecl* m) {
    if (!m) return;
    if (m->isConstructor) return;   // 构造器不进索引（既有口径）
    if (methodByDecl_.count(m)) return;
    auto info = std::make_unique<MethodInfo>(MethodInfo{
        .decl = m, .typeParams = typeParamsOf(*m),
        .modulePath = modulePath, .isPublic = m->isPublic,
        .isComptime = isComptimeMethod(*m)});
    methodByDecl_[m] = info.get();
    methods_.push_back(std::move(info));
}

void DeclIndex::addModule(const std::string& modulePath, const Program& program) {
    for (const auto& d : program.decls) {
        if (!d) continue;
        if (auto* f = dynamic_cast<const FunDecl*>(d.get())) {
            registerFun(modulePath, f);
            continue;
        }
        if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
            // feature-21 P8（F17）：`#X` 接收者的编译期方法**进索引**；构造器仍排除。
            registerMethod(modulePath, m);
            continue;
        }
    }
}

void DeclIndex::setContext(const meta::CrossModuleContext* ctx) {
    ctx_ = ctx;
    if (!ctx_) return;
    // 同步 xmod 全量声明级符号（含 builtin 伪模块）到本索引存储（按 decl 指针去重）。
    for (const meta::ModuleEntry& e : ctx_->entries()) {
        for (const meta::DeclSymbol& sym : e.decls) {
            if (!sym.decl) continue;
            switch (sym.kind) {
                case meta::DeclKind::Fun:
                case meta::DeclKind::CtFun:
                    if (auto* f = dynamic_cast<const FunDecl*>(sym.decl))
                        registerFun(sym.key.modulePath, f);
                    break;
                case meta::DeclKind::Method:
                case meta::DeclKind::CtMethod:
                    if (auto* m = dynamic_cast<const MethodDecl*>(sym.decl))
                        registerMethod(sym.key.modulePath, m);
                    break;
                default:
                    break;
            }
        }
    }
}

const FunInfo* DeclIndex::fun(const std::string& name,
                              const std::string& currentModule,
                              bool* ambiguous) const {
    if (ambiguous) *ambiguous = false;
    if (!ctx_) return nullptr;   // 未接统一 context：不退回旧扫描（D3）
    const std::vector<const meta::DeclSymbol*> syms = ctx_->resolveAll(
        currentModule, name, {meta::DeclKind::Fun, meta::DeclKind::CtFun}, true);
    const FunInfo* local = nullptr;
    const FunInfo* ext = nullptr;
    std::string extModule;
    bool multi = false;
    for (const meta::DeclSymbol* s : syms) {
        const auto it = funByDecl_.find(s->decl);
        if (it == funByDecl_.end()) continue;
        if (s->key.modulePath == currentModule) {
            if (!local) local = it->second;         // 同模块优先（含私有）
        } else if (!ext) {
            ext = it->second;
            extModule = s->key.modulePath;
        } else if (s->key.modulePath != extModule) {
            multi = true;   // 歧义 = 跨模块多个公开同名；同模块多个重载不算
        }
    }
    if (local) return local;
    if (multi) {
        if (ambiguous) *ambiguous = true;
        return nullptr;
    }
    return ext;
}

const MethodInfo* DeclIndex::method(const std::string& receiverType,
                                    const std::string& name,
                                    const std::string& currentModule,
                                    bool* ambiguous) const {
    if (ambiguous) *ambiguous = false;
    if (!ctx_) return nullptr;
    const std::string base = normalizeReceiverKey(baseTypeName(receiverType));
    const std::vector<const meta::DeclSymbol*> syms = ctx_->visibleDecls(
        currentModule, {meta::DeclKind::Method, meta::DeclKind::CtMethod}, true);
    const MethodInfo* local = nullptr;
    const MethodInfo* ext = nullptr;
    std::string extModule;
    bool multi = false;
    for (const meta::DeclSymbol* s : syms) {
        const auto it = methodByDecl_.find(s->decl);
        if (it == methodByDecl_.end()) continue;
        const MethodInfo* m = it->second;
        if (!m->decl || m->decl->name != name) continue;
        if (normalizeReceiverKey(baseTypeName(m->decl->receiverType)) != base) continue;
        if (m->modulePath == currentModule) {
            if (!local) local = m;
        } else if (!ext) {
            ext = m;
            extModule = m->modulePath;
        } else if (m->modulePath != extModule) {
            multi = true;   // 歧义 = 跨模块多个公开同名；同模块多个重载不算
        }
    }
    if (local) return local;
    if (multi) {
        if (ambiguous) *ambiguous = true;
        return nullptr;
    }
    return ext;
}

std::vector<const MethodInfo*> DeclIndex::methodsOf(const std::string& receiverType,
                                                    const std::string& currentModule) const {
    std::vector<const MethodInfo*> out;
    if (!ctx_) return out;
    std::set<std::string> seen;
    const std::string base = baseTypeName(receiverType);
    const std::vector<const meta::DeclSymbol*> syms = ctx_->visibleDecls(
        currentModule, {meta::DeclKind::Method, meta::DeclKind::CtMethod}, true);
    for (const meta::DeclSymbol* s : syms) {
        const auto it = methodByDecl_.find(s->decl);
        if (it == methodByDecl_.end()) continue;
        const MethodInfo* m = it->second;
        if (!m->decl) continue;
        if (baseTypeName(m->decl->receiverType) != base) continue;
        if (!seen.insert(m->decl->name).second) continue;   // 同名去重（本仓无重载）
        out.push_back(m);
    }
    return out;
}

const FunInfo* DeclIndex::findByKey(const meta::SymbolKey& key) const {
    for (const auto& f : funs_) {
        if (!f->decl) continue;
        if (f->modulePath == key.modulePath && f->decl->name == key.name) return f.get();
    }
    return nullptr;
}

const MethodInfo* DeclIndex::findMethodByKey(const meta::SymbolKey& key) const {
    for (const auto& m : methods_) {
        if (!m->decl) continue;
        if (m->modulePath == key.modulePath && m->decl->name == key.name) return m.get();
    }
    return nullptr;
}

} // namespace Aura::ct
