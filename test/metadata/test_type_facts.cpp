// ============================================================
// test_type_facts.cpp — TypeFacts 单测（P2-1 影子）
//
// 覆盖：isPortableDefault（字面量/折叠运算/自包含闭包/非法形态）、
//       classifyClosureReturn（None / GcUClosure / AliasTransparent）、
//       aliasTemplateParamsOf / isFuncAliasType / collectFunTParamsForClassify。
// 仅依赖 Parser（parseSource）+ 手工提供的 alias/registered 表，不跑 Sema。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include "Metadata/ModuleSummary.h"
#include "Metadata/TypeFacts.h"
#include "AST/Stmt.h"
#include "AST/Expr.h"
#include "AST/Type.h"
#include "Sema/SemType.h"

#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

using namespace aura_test;
using namespace Aura;
using namespace Aura::meta;

namespace {

const FunDecl* funByName(const Program& p, const std::string& name) {
    for (const auto& d : p.decls)
        if (auto* f = dynamic_cast<const FunDecl*>(d.get()))
            if (f->name == name) return f;
    return nullptr;
}

const TypeDecl* typeByName(const Program& p, const std::string& name) {
    for (const auto& d : p.decls)
        if (auto* t = dynamic_cast<const TypeDecl*>(d.get()))
            if (t->name == name) return t;
    return nullptr;
}

std::string allErrors(const DiagnosticEngine& diag) {
    std::string s;
    for (const auto& m : diag.errorMessages()) s += m + " | ";
    return s.empty() ? std::string("(no diagnostics)") : s;
}

} // namespace

// ============================================================
// isPortableDefault：字面量 / 折叠运算 → true
// ============================================================
TEST(TypeFacts, PortableLiteralsAndFoldedOps) {
    DiagnosticEngine diag;
    auto program = parseSource(
        "fun f(a: int = 1, b: float = -2.5, c: bool = true, d: string = \"s\",\n"
        "      e: int = 1 + 2 * 3, g: int = (1 > 0 ? 1 : 2), h: int = (1 + 2) * 3) -> int {\n"
        "    return 0\n"
        "}\n", diag);
    ASSERT_TRUE(program != nullptr);
    const FunDecl* fd = funByName(*program, "f");
    ASSERT_TRUE(fd != nullptr);
    ASSERT_EQ(fd->params.size(), 7u);
    std::set<std::string> none;
    for (const auto& p : fd->params) {
        ASSERT_TRUE(p.defaultExpr != nullptr);
        EXPECT_TRUE(isPortableDefault(*p.defaultExpr, none));
    }
}

// ============================================================
// isPortableDefault：自包含闭包（含参数/局部/enclosingTypeParams/调自身形参）→ true
// ============================================================
TEST(TypeFacts, PortableSelfContainedClosures) {
    DiagnosticEngine diag;
    auto program = parseSource(
        "fun f1(cb: fun(int) -> int = fun(x: int) -> int { return x + 1 }) -> int { return 0 }\n"
        "fun f2(cb: fun(int) -> int = fun(x: int) -> int { let z = x * 2; return z }) -> int { return 0 }\n"
        "fun f3(a: <T>, cb: fun(T) -> T = fun(x: T) -> T { return x }) -> T { return cb(a) }\n"
        "fun f4(g: fun(int) -> int = fun(h: fun(int) -> int) -> int { return h(1) }) -> int { return 0 }\n",
        diag);
    ASSERT_TRUE(program != nullptr);
    std::set<std::string> none;
    for (const char* fn : {"f1", "f2", "f4"}) {
        const FunDecl* fd = funByName(*program, fn);
        ASSERT_TRUE(fd != nullptr);
        ASSERT_EQ(fd->params.size(), 1u);
        ASSERT_TRUE(fd->params[0].defaultExpr != nullptr);
        EXPECT_TRUE(isPortableDefault(*fd->params[0].defaultExpr, none));
    }
    {
        const FunDecl* fd = funByName(*program, "f3");
        ASSERT_TRUE(fd != nullptr);
        ASSERT_EQ(fd->params.size(), 2u);
        ASSERT_TRUE(fd->params[1].defaultExpr != nullptr);
        const std::set<std::string> enclosing = {"T"};
        EXPECT_TRUE(isPortableDefault(*fd->params[1].defaultExpr, enclosing));
    }
}

// ============================================================
// isPortableDefault：顶层非法形态 → false
// ============================================================
TEST(TypeFacts, NonPortableTopLevelForms) {
    DiagnosticEngine diag;
    auto program = parseSource(
        "fun fIdent(x: int, y: int = x) -> int { return 0 }\n"
        "fun fConst(y: int = MOD_CONST) -> int { return 0 }\n"
        "fun fCall(y: int = helper(1)) -> int { return 0 }\n"
        "fun fMember(y: int = obj.field) -> int { return 0 }\n"
        "fun fList(y: [int] = [1, 2]) -> int { return 0 }\n"
        "type Pt = { v: int }\n"
        "fun fRecord(y: Pt = { v = 1 }) -> int { return 0 }\n", diag);
    ASSERT_TRUE(program != nullptr);
    // 若 Parser 报错则不继续（仅验证解析成功场景）
    if (diag.hasErrors()) {
        aura_test::fail(__FILE__, __LINE__,
                        std::string("unexpected parse errors: ") + allErrors(diag));
        return;
    }
    std::set<std::string> none;
    for (const char* fn : {"fConst", "fCall", "fMember", "fList", "fRecord"}) {
        const FunDecl* fd = funByName(*program, fn);
        ASSERT_TRUE(fd != nullptr);
        ASSERT_EQ(fd->params.size(), 1u);
        ASSERT_TRUE(fd->params[0].defaultExpr != nullptr);
        EXPECT_FALSE(isPortableDefault(*fd->params[0].defaultExpr, none));
    }
    {
        const FunDecl* fd = funByName(*program, "fIdent");
        ASSERT_TRUE(fd != nullptr);
        ASSERT_EQ(fd->params.size(), 2u);
        ASSERT_TRUE(fd->params[1].defaultExpr != nullptr);
        EXPECT_FALSE(isPortableDefault(*fd->params[1].defaultExpr, none));
    }
}

// ============================================================
// isPortableDefault：闭包体内非法形态 → false
// ============================================================
TEST(TypeFacts, NonPortableInsideClosure) {
    DiagnosticEngine diag;
    auto program = parseSource(
        // 引用外层形参
        "fun g1(x: int, cb: fun(int) -> int = fun(y: int) -> int { return y + x }) -> int { return 0 }\n"
        // 调用模块函数（非自身形参）
        "fun g2(cb: fun(int) -> int = fun(y: int) -> int { return helper(y) }) -> int { return 0 }\n"
        // 成员访问（即便在自身形参上）
        "type Pt = { v: int }\n"
        "fun g3(cb: fun(Pt) -> int = fun(p: Pt) -> int { return p.v }) -> int { return 0 }\n"
        // 闭包返回类型标注引用模块类型名
        "fun g4(cb: fun(int) -> int = fun(y: int) -> Pt { return y }) -> int { return 0 }\n"
        // 闭包体内 record 字面量
        "fun g5(cb: fun(int) -> int = fun(y: int) -> int { let p = { v = 1 }; return y }) -> int { return 0 }\n"
        // 闭包体内 list 字面量
        "fun g6(cb: fun(int) -> int = fun(y: int) -> int { let xs = [1, 2]; return y }) -> int { return 0 }\n",
        diag);
    ASSERT_TRUE(program != nullptr);
    if (diag.hasErrors()) {
        aura_test::fail(__FILE__, __LINE__,
                        std::string("unexpected parse errors: ") + allErrors(diag));
        return;
    }
    std::set<std::string> none;
    {
        const FunDecl* fd = funByName(*program, "g1");
        ASSERT_TRUE(fd != nullptr);
        ASSERT_EQ(fd->params.size(), 2u);
        ASSERT_TRUE(fd->params[1].defaultExpr != nullptr);
        EXPECT_FALSE(isPortableDefault(*fd->params[1].defaultExpr, none));
    }
    for (const char* fn : {"g2", "g3", "g4", "g5", "g6"}) {
        const FunDecl* fd = funByName(*program, fn);
        ASSERT_TRUE(fd != nullptr);
        ASSERT_EQ(fd->params.size(), 1u);
        ASSERT_TRUE(fd->params[0].defaultExpr != nullptr);
        EXPECT_FALSE(isPortableDefault(*fd->params[0].defaultExpr, none));
    }
}

// ============================================================
// classifyClosureReturn / collectFunTParamsForClassify
// ============================================================
TEST(TypeFacts, ClassifyClosureReturn) {
    DiagnosticEngine diag;
    auto program = parseSource(
        "type Transform<T> = fun(T) -> T\n"
        "fun make_adder(inc: <T>) -> fun(T) -> T { return fun(x: T) -> T { return x + inc } }\n"
        "fun pass(f: Transform<T>) -> Transform<T> { return f }\n"
        "fun plain(a: int) -> int { return a }\n"
        "fun ident(a: <T>) -> T { return a }\n", diag);
    ASSERT_TRUE(program != nullptr);
    if (diag.hasErrors()) {
        aura_test::fail(__FILE__, __LINE__,
                        std::string("unexpected parse errors: ") + allErrors(diag));
        return;
    }
    std::unordered_map<std::string, std::vector<std::string>> aliasTemplateParams;
    aliasTemplateParams["Transform"] = {"T"};
    std::unordered_map<std::string, bool> registeredTypes;
    registeredTypes["Transform"] = false;

    {
        const FunDecl* fd = funByName(*program, "make_adder");
        ASSERT_TRUE(fd != nullptr);
        const auto tparams = collectFunTParamsForClassify(
            *fd, aliasTemplateParams, registeredTypes);
        EXPECT_TRUE(tparams.empty());   // 闭包自身泛型 → 外层不模板化
        EXPECT_TRUE(classifyClosureReturn(*fd, tparams, aliasTemplateParams, registeredTypes)
                    == ClosureReturnKind::GcUClosure);
    }
    {
        const FunDecl* fd = funByName(*program, "pass");
        ASSERT_TRUE(fd != nullptr);
        const auto tparams = collectFunTParamsForClassify(
            *fd, aliasTemplateParams, registeredTypes);
        EXPECT_TRUE(tparams.empty());
        EXPECT_TRUE(classifyClosureReturn(*fd, tparams, aliasTemplateParams, registeredTypes)
                    == ClosureReturnKind::AliasTransparent);
    }
    {
        const FunDecl* fd = funByName(*program, "plain");
        ASSERT_TRUE(fd != nullptr);
        const auto tparams = collectFunTParamsForClassify(
            *fd, aliasTemplateParams, registeredTypes);
        EXPECT_TRUE(tparams.empty());
        EXPECT_TRUE(classifyClosureReturn(*fd, tparams, aliasTemplateParams, registeredTypes)
                    == ClosureReturnKind::None);
    }
    {
        const FunDecl* fd = funByName(*program, "ident");
        ASSERT_TRUE(fd != nullptr);
        const auto tparams = collectFunTParamsForClassify(
            *fd, aliasTemplateParams, registeredTypes);
        ASSERT_EQ(tparams.size(), 1u);
        EXPECT_EQ(tparams[0], "T");
        EXPECT_TRUE(classifyClosureReturn(*fd, tparams, aliasTemplateParams, registeredTypes)
                    == ClosureReturnKind::None);
    }
}

// ============================================================
// aliasTemplateParamsOf / isFuncAliasType
// ============================================================
TEST(TypeFacts, AliasTemplateParamsAndFuncAlias) {
    DiagnosticEngine diag;
    auto program = parseSource(
        "type Pair<A, B> = { a: A, b: B }\n"
        "type Transform<T> = fun(T) -> T\n"
        "type Mapper = fun(int) -> int\n"
        "enum type Color = { Red, Blue }\n", diag);
    ASSERT_TRUE(program != nullptr);
    if (diag.hasErrors()) {
        aura_test::fail(__FILE__, __LINE__,
                        std::string("unexpected parse errors: ") + allErrors(diag));
        return;
    }
    std::unordered_map<std::string, std::vector<std::string>> aliasTemplateParams;
    std::unordered_map<std::string, bool> registeredTypes;
    registeredTypes["Pair"] = true;
    registeredTypes["Transform"] = false;
    registeredTypes["Mapper"] = false;
    registeredTypes["Color"] = false;

    {
        const TypeDecl* t = typeByName(*program, "Pair");
        ASSERT_TRUE(t != nullptr);
        const auto tp = aliasTemplateParamsOf(*t, aliasTemplateParams, registeredTypes);
        ASSERT_EQ(tp.size(), 2u);
        EXPECT_EQ(tp[0], "A");
        EXPECT_EQ(tp[1], "B");
    }
    {
        const TypeDecl* t = typeByName(*program, "Transform");
        ASSERT_TRUE(t != nullptr);
        const auto tp = aliasTemplateParamsOf(*t, aliasTemplateParams, registeredTypes);
        ASSERT_EQ(tp.size(), 1u);
        EXPECT_EQ(tp[0], "T");
    }
    {
        // 非泛型函数别名无模板参数（旧表只记非空 tparams）
        const TypeDecl* t = typeByName(*program, "Mapper");
        ASSERT_TRUE(t != nullptr);
        EXPECT_TRUE(aliasTemplateParamsOf(*t, aliasTemplateParams, registeredTypes).empty());
    }
    {
        // 枚举从不进入别名模板表
        const TypeDecl* t = typeByName(*program, "Color");
        ASSERT_TRUE(t != nullptr);
        EXPECT_TRUE(aliasTemplateParamsOf(*t, aliasTemplateParams, registeredTypes).empty());
    }

    // isFuncAliasType：FuncSemType → true；其它 → false
    auto fn = std::make_unique<FuncSemType>();
    EXPECT_TRUE(isFuncAliasType(fn.get()));
    auto prim = intType();
    EXPECT_FALSE(isFuncAliasType(prim.get()));
    EXPECT_FALSE(isFuncAliasType(nullptr));
}
