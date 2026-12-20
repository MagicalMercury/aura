#include "TypeProjector.h"
#include "CrossModuleContext.h"

#include "../Sema/SemType.h"

#include <string>
#include <vector>

namespace Aura::meta {

namespace {

bool hasModuleQualifier(const std::string& s) {
    return s.find("::") != std::string::npos || s.find('.') != std::string::npos;
}

// B9：GenericSemType::resolvedName 的内嵌名补前缀。
//   resolvedName 可能已被旧路径写成 C++ 名（如 "aura_rt::Iterator<int32_t>"）或内建类型名
//   （"int32_t" / "aura_rt::GcString*"），这些不能乱加前缀；只有「未限定 + 目标模块确有该类型」
//   的内嵌名（典型：自引用泛型 record 的 `Box<T>`）才补 `alias::`。
void projectGenericResolvedName(GenericSemType& g, const ImportBinding& bind,
                                const CrossModuleContext& ctx) {
    if (bind.alias.empty() || g.resolvedName.empty()) return;
    const std::string& rn = g.resolvedName;
    std::size_t end = rn.find('<');
    std::string head = end == std::string::npos ? rn : rn.substr(0, end);
    while (!head.empty() && head.back() == '*') head.pop_back();
    while (!head.empty() && (head.back() == ' ' || head.back() == '\t')) head.pop_back();
    while (!head.empty() && (head.front() == ' ' || head.front() == '\t')) head.erase(head.begin());
    if (head.empty() || hasModuleQualifier(head)) return;
    const ModuleSummary* sum = ctx.summary(bind.targetPath);
    if (!sum || !sum->type(head)) return;   // 基础/内建/类型形参 → 保留
    g.resolvedName = bind.alias + "::" + rn;
}

// feature-24 批 11-FIX（探针 p5，A7/A8 闭环）：导入投影的模块限定前缀。
//   · 别名 import → 别名（既有形态 `alias::Pt` / `alias.Shape` / declModule=alias）；
//   · 非别名 import → 目标模块的 nsName（`aura_mod_x::Pt` / `aura_mod_x.Shape` /
//     declModule=`aura_mod_x`）。非别名同样必须带前缀：裸名会让导入类型在 importer 本地
//     同名类型遮蔽符号表时被 `resolveTypeKey` 解析回本地类型（方法表/impl/接口身份错位）。
//     nsName 前缀被 `CrossModuleContext::resolve` 按 ImportEdge::nsName 认回目标模块，
//     且 C++ 侧合法（header 不为非别名 import 发 `namespace <modName>` 别名行）。
std::string moduleQualifier(const ImportBinding& bind, const CrossModuleContext& ctx) {
    if (!bind.alias.empty()) return bind.alias;
    const ModuleSummary* sum = ctx.summary(bind.targetPath);
    return sum ? sum->id.nsName : std::string();
}

void projectInPlace(SemType& t, const ImportBinding& bind, const CrossModuleContext& ctx) {
    // 批 11-FIX：非别名 import 也以目标 nsName 作限定前缀（见 moduleQualifier）。
    const std::string qualifier = moduleQualifier(bind, ctx);
    if (auto* rec = dynamic_cast<RecordSemType*>(&t)) {
        if (!rec->canonicalName.empty()
            && rec->canonicalName.find("::") == std::string::npos
            && !qualifier.empty()) {
            rec->canonicalName = qualifier + "::" + rec->canonicalName;
        }
        for (auto& f : rec->fields)
            if (f.type) projectInPlace(*f.type, bind, ctx);
        return;
    }
    if (auto* en = dynamic_cast<EnumSemType*>(&t)) {
        // B12/F-1：限定名只落 declModule，不动 canonicalName
        if (en->declModule.empty() && !qualifier.empty()) en->declModule = qualifier;
        if (en->bindingType) projectInPlace(*en->bindingType, bind, ctx);
        for (auto& v : en->variants) {
            if (v.valueType) projectInPlace(*v.valueType, bind, ctx);
            // B12：非声明模块投影一律清 valueExpr（值 AST 属于声明模块，调用方无法消费）
            v.valueExpr = nullptr;
        }
        return;
    }
    if (auto* u = dynamic_cast<UnionSemType*>(&t)) {
        for (auto& v : u->variants)
            if (v) projectInPlace(*v, bind, ctx);
        return;
    }
    if (auto* o = dynamic_cast<OptionalSemType*>(&t)) {
        if (o->elementType) projectInPlace(*o->elementType, bind, ctx);
        return;
    }
    if (auto* l = dynamic_cast<ListSemType*>(&t)) {
        if (l->elementType) projectInPlace(*l->elementType, bind, ctx);
        return;
    }
    if (auto* it = dynamic_cast<IterSemType*>(&t)) {
        if (it->elementType) projectInPlace(*it->elementType, bind, ctx);
        return;
    }
    if (auto* f = dynamic_cast<FuncSemType*>(&t)) {
        for (auto& p : f->paramTypes)
            if (p) projectInPlace(*p, bind, ctx);
        if (f->returnType) projectInPlace(*f->returnType, bind, ctx);
        return;   // where 指针保留（AST 常驻，不改）
    }
    if (auto* i = dynamic_cast<InterfaceSemType*>(&t)) {
        if (!i->name.empty() && !hasModuleQualifier(i->name) && !qualifier.empty())
            i->name = qualifier + "." + i->name;
        for (auto& a : i->typeArgs)
            if (a) projectInPlace(*a, bind, ctx);
        for (auto& m : i->methods) {
            for (auto& p : m.paramTypes)
                if (p) projectInPlace(*p, bind, ctx);
            if (m.returnType) projectInPlace(*m.returnType, bind, ctx);
        }
        return;
    }
    if (auto* a = dynamic_cast<AnySemType*>(&t)) {
        if (a->inner) projectInPlace(*a->inner, bind, ctx);
        return;
    }
    if (auto* c = dynamic_cast<CallableSemType*>(&t)) {
        // origins 是不可变 shared_ptr 签名集 ⇒ 逐条深拷贝成新的 FuncSemType 再限定
        std::vector<std::shared_ptr<const FuncSemType>> next;
        next.reserve(c->origins.size());
        for (const auto& o : c->origins) {
            if (!o) continue;
            std::unique_ptr<SemType> cp = o->clone();
            projectInPlace(*cp, bind, ctx);
            auto* fp = dynamic_cast<FuncSemType*>(cp.get());
            if (!fp) continue;
            cp.release();
            next.push_back(std::shared_ptr<const FuncSemType>(fp));
        }
        c->origins = std::move(next);
        return;
    }
    if (auto* g = dynamic_cast<GenericSemType*>(&t)) {
        projectGenericResolvedName(*g, bind, ctx);
        return;
    }
    // Error / Prim / None 等：clone 原样
}

void normalizeInPlace(SemType& t, const ModuleId& owner) {
    auto stripOwnerPrefix = [&](std::string& s, const std::string& sep) {
        if (s.empty()) return;
        for (const std::string* pfx : {&owner.nsName, &owner.moduleName}) {
            if (pfx->empty()) continue;
            const std::string p = *pfx + sep;
            if (s.rfind(p, 0) == 0) {
                s = s.substr(p.size());
                return;
            }
        }
    };
    if (auto* rec = dynamic_cast<RecordSemType*>(&t)) {
        stripOwnerPrefix(rec->canonicalName, "::");
        for (auto& f : rec->fields)
            if (f.type) normalizeInPlace(*f.type, owner);
        return;
    }
    if (auto* en = dynamic_cast<EnumSemType*>(&t)) {
        if (!en->declModule.empty()
            && (en->declModule == owner.moduleName || en->declModule == owner.nsName))
            en->declModule.clear();
        if (en->bindingType) normalizeInPlace(*en->bindingType, owner);
        for (auto& v : en->variants)
            if (v.valueType) normalizeInPlace(*v.valueType, owner);
        return;
    }
    if (auto* u = dynamic_cast<UnionSemType*>(&t)) {
        for (auto& v : u->variants)
            if (v) normalizeInPlace(*v, owner);
        return;
    }
    if (auto* o = dynamic_cast<OptionalSemType*>(&t)) {
        if (o->elementType) normalizeInPlace(*o->elementType, owner);
        return;
    }
    if (auto* l = dynamic_cast<ListSemType*>(&t)) {
        if (l->elementType) normalizeInPlace(*l->elementType, owner);
        return;
    }
    if (auto* it = dynamic_cast<IterSemType*>(&t)) {
        if (it->elementType) normalizeInPlace(*it->elementType, owner);
        return;
    }
    if (auto* f = dynamic_cast<FuncSemType*>(&t)) {
        for (auto& p : f->paramTypes)
            if (p) normalizeInPlace(*p, owner);
        if (f->returnType) normalizeInPlace(*f->returnType, owner);
        return;
    }
    if (auto* i = dynamic_cast<InterfaceSemType*>(&t)) {
        stripOwnerPrefix(i->name, ".");
        for (auto& a : i->typeArgs)
            if (a) normalizeInPlace(*a, owner);
        for (auto& m : i->methods) {
            for (auto& p : m.paramTypes)
                if (p) normalizeInPlace(*p, owner);
            if (m.returnType) normalizeInPlace(*m.returnType, owner);
        }
        return;
    }
    if (auto* a = dynamic_cast<AnySemType*>(&t)) {
        if (a->inner) normalizeInPlace(*a->inner, owner);
        return;
    }
    if (auto* c = dynamic_cast<CallableSemType*>(&t)) {
        std::vector<std::shared_ptr<const FuncSemType>> next;
        next.reserve(c->origins.size());
        for (const auto& o : c->origins) {
            if (!o) continue;
            std::unique_ptr<SemType> cp = o->clone();
            normalizeInPlace(*cp, owner);
            auto* fp = dynamic_cast<FuncSemType*>(cp.get());
            if (!fp) continue;
            cp.release();
            next.push_back(std::shared_ptr<const FuncSemType>(fp));
        }
        c->origins = std::move(next);
        return;
    }
    if (auto* g = dynamic_cast<GenericSemType*>(&t)) {
        stripOwnerPrefix(g->resolvedName, "::");
        return;
    }
}

} // namespace

std::unique_ptr<SemType> TypeProjector::project(const SemType& t, const ImportBinding& bind,
                                                const CrossModuleContext& ctx) {
    std::unique_ptr<SemType> out = t.clone();
    if (out) projectInPlace(*out, bind, ctx);
    return out;
}

void TypeProjector::normalize(SemType& t, const ModuleId& ownerModule) {
    normalizeInPlace(t, ownerModule);
}

} // namespace Aura::meta
