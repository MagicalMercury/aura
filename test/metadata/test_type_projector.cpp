// ============================================================
// test_type_projector.cpp — feature-24 批 3（B9）：TypeProjector
//
// 覆盖：
//   · project：Record/Enum/Union/Optional/List/Iter/Func/Interface + B9 四类内层
//     （Any::inner / Callable::origins / Generic::resolvedName / Enum bindingType 等）；
//   · 枚举 variants 的 valueExpr 对投影一律清空（B12），原类型不被修改（深拷贝）；
//   · 别名 import 加限定、非别名 import 保留裸名；
//   · normalize：owner 模块自身前缀 → 本地形态（本批无消费者，按口径实现并测）。
// ============================================================
#include "framework/test_framework.h"

#include "Metadata/CrossModuleContext.h"
#include "Metadata/ModuleSummary.h"
#include "Metadata/TypeProjector.h"
#include "Sema/SemType.h"

#include <memory>
#include <string>
#include <vector>

using namespace Aura;

namespace {

// 只是「非空指针」哨兵：TypeProjector 只把它置 nullptr，不解引用
const ASTNode* dummyNode() {
    return reinterpret_cast<const ASTNode*>(static_cast<std::uintptr_t>(0x1000));
}
const WhereClause* dummyWhere() {
    return reinterpret_cast<const WhereClause*>(static_cast<std::uintptr_t>(0x2000));
}

std::unique_ptr<RecordSemType> mkRecord(const std::string& name) {
    auto r = std::make_unique<RecordSemType>();
    r->canonicalName = name;
    return r;
}

} // namespace

TEST(TypeProjector, ProjectsRecordEnumInterfaceAndValueExpr) {
    const std::string libPath = "/mods/lib.aura";
    meta::CrossModuleContext ctx;
    {
        std::vector<meta::ModuleEntry> entries;
        meta::ModuleEntry e;
        e.id.path = libPath;
        e.id.moduleName = "lib";
        e.id.nsName = "aura_mod_lib";
        e.id.order = 0;
        entries.push_back(std::move(e));
        ctx.buildDecls(std::move(entries));
        auto s = std::make_unique<meta::ModuleSummary>();
        s->id.path = libPath;
        s->id.moduleName = "lib";
        s->id.nsName = "aura_mod_lib";
        meta::TypeFact tf;
        tf.name = "Box";
        tf.kind = meta::TypeFact::Kind::Record;
        s->types.emplace("Box", std::move(tf));
        ctx.publish(std::move(s));
    }
    const meta::ImportBinding bind{"lib", libPath, false, ""};

    // ---- Record：canonicalName 未含 :: ⇒ alias::；fields 递归；原类型不变 ----
    {
        auto rec = mkRecord("Box");
        RecordFieldSem f;
        f.name = "o";
        f.type = mkRecord("Other");
        rec->fields.push_back(std::move(f));
        auto proj = meta::TypeProjector::project(*rec, bind, ctx);
        auto* pr = dynamic_cast<RecordSemType*>(proj.get());
        EXPECT_TRUE(pr != nullptr);
        if (pr) {
            EXPECT_EQ(pr->canonicalName, "lib::Box");
            EXPECT_EQ(pr->fields.size(), 1u);
            if (!pr->fields.empty()) {
                auto* pf = dynamic_cast<RecordSemType*>(pr->fields[0].type.get());
                EXPECT_TRUE(pf != nullptr);
                if (pf) EXPECT_EQ(pf->canonicalName, "lib::Other");
            }
        }
        EXPECT_EQ(rec->canonicalName, "Box");   // 深拷贝：原类型不被修改
    }
    // 已含 :: 的 canonicalName 保留
    {
        auto rec = mkRecord("already::Named");
        auto proj = meta::TypeProjector::project(*rec, bind, ctx);
        auto* pr = dynamic_cast<RecordSemType*>(proj.get());
        EXPECT_TRUE(pr != nullptr);
        if (pr) EXPECT_EQ(pr->canonicalName, "already::Named");
    }
    // ---- Enum：declModule 别名；bindingType / variants.valueType 递归；valueExpr 清空 ----
    {
        EnumSemType en;
        en.name = "Color";
        en.canonicalName = "Color";
        en.declModule = "";
        EnumVariantSem v;
        v.name = "Red";
        v.valueExpr = dummyNode();
        auto vt = std::make_unique<ListSemType>();
        vt->elementType = mkRecord("Payload");
        v.valueType = std::move(vt);
        en.variants.push_back(std::move(v));
        en.bindingType = mkRecord("Payload");
        auto proj = meta::TypeProjector::project(en, bind, ctx);
        auto* pe = dynamic_cast<EnumSemType*>(proj.get());
        EXPECT_TRUE(pe != nullptr);
        if (pe) {
            EXPECT_EQ(pe->canonicalName, "Color");   // 不动 canonicalName
            EXPECT_EQ(pe->declModule, "lib");
            EXPECT_TRUE(pe->variants.size() == 1u);
            if (!pe->variants.empty()) {
                EXPECT_TRUE(pe->variants[0].valueExpr == nullptr);   // B12
                auto* lv = dynamic_cast<ListSemType*>(pe->variants[0].valueType.get());
                EXPECT_TRUE(lv != nullptr);
                if (lv) {
                    auto* elem = dynamic_cast<RecordSemType*>(lv->elementType.get());
                    EXPECT_TRUE(elem != nullptr);
                    if (elem) EXPECT_EQ(elem->canonicalName, "lib::Payload");
                }
            }
            auto* bt = dynamic_cast<RecordSemType*>(pe->bindingType.get());
            EXPECT_TRUE(bt != nullptr);
            if (bt) EXPECT_EQ(bt->canonicalName, "lib::Payload");
        }
        // 原类型不变（valueExpr 保留）
        EXPECT_TRUE(en.variants[0].valueExpr == dummyNode());
        EXPECT_TRUE(en.declModule.empty());
    }
    // ---- Interface：name alias.；typeArgs / methods 递归 ----
    {
        InterfaceSemType iface;
        iface.name = "Shape";
        iface.typeArgs.push_back(mkRecord("Pt"));
        InterfaceSemType::MethodSig ms;
        ms.name = "area";
        ms.paramTypes.push_back(mkRecord("Pt"));
        auto ret = std::make_unique<ListSemType>();
        ret->elementType = mkRecord("Pt");
        ms.returnType = std::move(ret);
        iface.methods.push_back(std::move(ms));
        auto proj = meta::TypeProjector::project(iface, bind, ctx);
        auto* pi = dynamic_cast<InterfaceSemType*>(proj.get());
        EXPECT_TRUE(pi != nullptr);
        if (pi) {
            EXPECT_EQ(pi->name, "lib.Shape");
            EXPECT_TRUE(pi->typeArgs.size() == 1u);
            if (!pi->typeArgs.empty()) {
                auto* ta = dynamic_cast<RecordSemType*>(pi->typeArgs[0].get());
                EXPECT_TRUE(ta != nullptr);
                if (ta) EXPECT_EQ(ta->canonicalName, "lib::Pt");
            }
            EXPECT_TRUE(pi->methods.size() == 1u);
            if (!pi->methods.empty()) {
                EXPECT_TRUE(pi->methods[0].paramTypes.size() == 1u);
                if (!pi->methods[0].paramTypes.empty()) {
                    auto* p0 = dynamic_cast<RecordSemType*>(pi->methods[0].paramTypes[0].get());
                    EXPECT_TRUE(p0 != nullptr);
                    if (p0) EXPECT_EQ(p0->canonicalName, "lib::Pt");
                }
                auto* rl = dynamic_cast<ListSemType*>(pi->methods[0].returnType.get());
                EXPECT_TRUE(rl != nullptr);
                if (rl) {
                    auto* re = dynamic_cast<RecordSemType*>(rl->elementType.get());
                    EXPECT_TRUE(re != nullptr);
                    if (re) EXPECT_EQ(re->canonicalName, "lib::Pt");
                }
            }
        }
    }
    // ---- Func / Union / Optional / List / Iter：全部递归；where 指针保留 ----
    {
        FuncSemType fn;
        fn.throws = true;
        fn.where = dummyWhere();
        fn.paramTypes.push_back(mkRecord("Pt"));
        fn.returnType = mkRecord("Pt");
        auto proj = meta::TypeProjector::project(fn, bind, ctx);
        auto* pf = dynamic_cast<FuncSemType*>(proj.get());
        EXPECT_TRUE(pf != nullptr);
        if (pf) {
            EXPECT_TRUE(pf->where == dummyWhere());
            EXPECT_TRUE(pf->throws);
            auto* p0 = dynamic_cast<RecordSemType*>(pf->paramTypes[0].get());
            EXPECT_TRUE(p0 != nullptr);
            if (p0) EXPECT_EQ(p0->canonicalName, "lib::Pt");
            auto* rt = dynamic_cast<RecordSemType*>(pf->returnType.get());
            EXPECT_TRUE(rt != nullptr);
            if (rt) EXPECT_EQ(rt->canonicalName, "lib::Pt");
        }

        UnionSemType un;
        un.variants.push_back(mkRecord("Pt"));
        auto opt = std::make_unique<OptionalSemType>();
        opt->elementType = mkRecord("Pt");
        un.variants.push_back(std::move(opt));
        auto projU = meta::TypeProjector::project(un, bind, ctx);
        auto* pu = dynamic_cast<UnionSemType*>(projU.get());
        EXPECT_TRUE(pu != nullptr);
        if (pu) {
            EXPECT_TRUE(pu->variants.size() == 2u);
            if (pu->variants.size() == 2) {
                auto* v0 = dynamic_cast<RecordSemType*>(pu->variants[0].get());
                EXPECT_TRUE(v0 != nullptr);
                if (v0) EXPECT_EQ(v0->canonicalName, "lib::Pt");
                auto* v1 = dynamic_cast<OptionalSemType*>(pu->variants[1].get());
                EXPECT_TRUE(v1 != nullptr);
                if (v1) {
                    auto* e1 = dynamic_cast<RecordSemType*>(v1->elementType.get());
                    EXPECT_TRUE(e1 != nullptr);
                    if (e1) EXPECT_EQ(e1->canonicalName, "lib::Pt");
                }
            }
        }
        IterSemType it;
        it.elementType = mkRecord("Pt");
        auto projI = meta::TypeProjector::project(it, bind, ctx);
        auto* piIt = dynamic_cast<IterSemType*>(projI.get());
        EXPECT_TRUE(piIt != nullptr);
        if (piIt) {
            auto* e = dynamic_cast<RecordSemType*>(piIt->elementType.get());
            EXPECT_TRUE(e != nullptr);
            if (e) EXPECT_EQ(e->canonicalName, "lib::Pt");
        }
    }
    // ---- B9 四类内层：Any::inner / Callable::origins / Generic::resolvedName ----
    {
        AnySemType any;
        any.inner = mkRecord("Pt");
        auto projA = meta::TypeProjector::project(any, bind, ctx);
        auto* pa = dynamic_cast<AnySemType*>(projA.get());
        EXPECT_TRUE(pa != nullptr);
        if (pa) {
            auto* e = dynamic_cast<RecordSemType*>(pa->inner.get());
            EXPECT_TRUE(e != nullptr);
            if (e) EXPECT_EQ(e->canonicalName, "lib::Pt");
        }
    }
    {
        CallableSemType cb;
        auto f = std::make_shared<FuncSemType>();
        f->paramTypes.push_back(mkRecord("Pt"));
        f->returnType = mkRecord("Pt");
        cb.origins.push_back(f);
        auto projC = meta::TypeProjector::project(cb, bind, ctx);
        auto* pc = dynamic_cast<CallableSemType*>(projC.get());
        EXPECT_TRUE(pc != nullptr);
        if (pc) {
            EXPECT_TRUE(pc->origins.size() == 1u);
            if (!pc->origins.empty() && pc->origins[0]) {
                auto* rt = dynamic_cast<RecordSemType*>(pc->origins[0]->returnType.get());
                EXPECT_TRUE(rt != nullptr);
                if (rt) EXPECT_EQ(rt->canonicalName, "lib::Pt");
            }
        }
        // 深拷贝：原 shared_ptr 签名不被改写
        auto* origRt = dynamic_cast<RecordSemType*>(f->returnType.get());
        EXPECT_TRUE(origRt != nullptr);
        if (origRt) EXPECT_EQ(origRt->canonicalName, "Pt");
    }
    {
        GenericSemType g;
        g.name = "Box";
        g.resolvedName = "Box<int32_t>";
        auto projG = meta::TypeProjector::project(g, bind, ctx);
        auto* pg = dynamic_cast<GenericSemType*>(projG.get());
        EXPECT_TRUE(pg != nullptr);
        if (pg) EXPECT_EQ(pg->resolvedName, "lib::Box<int32_t>");

        GenericSemType gBuiltin;
        gBuiltin.name = "Iterator";
        gBuiltin.resolvedName = "aura_rt::Iterator<int32_t>";
        auto projB = meta::TypeProjector::project(gBuiltin, bind, ctx);
        auto* pb = dynamic_cast<GenericSemType*>(projB.get());
        EXPECT_TRUE(pb != nullptr);
        if (pb) EXPECT_EQ(pb->resolvedName, "aura_rt::Iterator<int32_t>");

        GenericSemType gPrim;
        gPrim.name = "int";
        gPrim.resolvedName = "int32_t";
        auto projP = meta::TypeProjector::project(gPrim, bind, ctx);
        auto* pp = dynamic_cast<GenericSemType*>(projP.get());
        EXPECT_TRUE(pp != nullptr);
        if (pp) EXPECT_EQ(pp->resolvedName, "int32_t");
    }
    // ---- 非别名 import（alias 空）：同样带目标模块 nsName 前缀（feature-24 批 11-FIX）----
    //   修前保留裸名 ⇒ importer 本地同名类型遮蔽符号表时导入类型身份丢失（探针 p5）。
    {
        const meta::ImportBinding plain{"", libPath, false, ""};
        auto rec = mkRecord("Box");
        auto proj = meta::TypeProjector::project(*rec, plain, ctx);
        auto* pr = dynamic_cast<RecordSemType*>(proj.get());
        EXPECT_TRUE(pr != nullptr);
        if (pr) EXPECT_EQ(pr->canonicalName, "aura_mod_lib::Box");

        EnumSemType en;
        en.name = "Color";
        en.canonicalName = "Color";
        auto projE = meta::TypeProjector::project(en, plain, ctx);
        auto* pe = dynamic_cast<EnumSemType*>(projE.get());
        EXPECT_TRUE(pe != nullptr);
        if (pe) EXPECT_EQ(pe->declModule, "aura_mod_lib");

        InterfaceSemType iface;
        iface.name = "Shape";
        auto projI = meta::TypeProjector::project(iface, plain, ctx);
        auto* pi = dynamic_cast<InterfaceSemType*>(projI.get());
        EXPECT_TRUE(pi != nullptr);
        if (pi) EXPECT_EQ(pi->name, "aura_mod_lib.Shape");

        GenericSemType g;
        g.name = "Box";
        g.resolvedName = "Box<int32_t>";
        auto projG = meta::TypeProjector::project(g, plain, ctx);
        auto* pg = dynamic_cast<GenericSemType*>(projG.get());
        EXPECT_TRUE(pg != nullptr);
        if (pg) EXPECT_EQ(pg->resolvedName, "Box<int32_t>");
    }
}

TEST(TypeProjector, NormalizeStripsOwnerModulePrefixes) {
    const meta::ModuleId owner{"/mods/m.aura", "m", "aura_mod_m", 0};

    auto rec = mkRecord("aura_mod_m::Box");
    meta::TypeProjector::normalize(*rec, owner);
    EXPECT_EQ(rec->canonicalName, "Box");

    EnumSemType en;
    en.name = "Color";
    en.canonicalName = "Color";
    en.declModule = "m";
    meta::TypeProjector::normalize(en, owner);
    EXPECT_TRUE(en.declModule.empty());

    InterfaceSemType iface;
    iface.name = "aura_mod_m.Shape";
    meta::TypeProjector::normalize(iface, owner);
    EXPECT_EQ(iface.name, "Shape");

    GenericSemType g;
    g.name = "Box";
    g.resolvedName = "aura_mod_m::Box<int32_t>";
    meta::TypeProjector::normalize(g, owner);
    EXPECT_EQ(g.resolvedName, "Box<int32_t>");

    // 其它模块的前缀保持不动（只归一 owner 自身）
    auto recOther = mkRecord("other::Box");
    meta::TypeProjector::normalize(*recOther, owner);
    EXPECT_EQ(recOther->canonicalName, "other::Box");
}
