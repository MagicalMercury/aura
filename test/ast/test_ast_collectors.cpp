// ============================================================
// test_ast_collectors.cpp — N3：Aura::IdRefCollector / Aura::DeclaredCollector
// 提升到 src/AST/AstWalk.h 后的行为单测（不经 Sema / CodeGen）
//
// 覆盖：
//   · IdRefCollector：Let/Return/Binary/MethodCall/MemberAccess/FunExpr 嵌套里的
//     Identifier 收集（含嵌套闭包体）；不含字段名/方法名/声明名/闭包参数名。
//   · DeclaredCollector：Let/Const/For/SyncFor/TryCatch catchVar/Match TypePattern
//     varName/FunExpr 参数与体内声明；深入 FunExpr（内层闭包参数名入 declared）。
// ============================================================
#include "framework/test_framework.h"

#include "AST/AstWalk.h"

#include <memory>
#include <set>
#include <string>

using namespace aura_test;
using namespace Aura;

namespace {

std::unique_ptr<Identifier> ident(const std::string& name) {
    auto p = std::make_unique<Identifier>();
    p->name = name;
    return p;
}

std::unique_ptr<LetDecl> letDecl(const std::string& name,
                                 std::unique_ptr<ASTNode> init = nullptr) {
    auto d = std::make_unique<LetDecl>();
    d->name = name;
    d->initializer = std::move(init);
    return d;
}

} // namespace

// ============================================================
// IdRefCollector：嵌套引用收集（含嵌套闭包体），不含字段名
// ============================================================
TEST(AstCollectors, IdRefCollectorCollectsNestedRefs) {
    auto block = std::make_unique<BlockStmt>();

    // let x = a
    block->stmts.push_back(letDecl("x", ident("a")));

    // return b + c
    {
        auto ret = std::make_unique<ReturnStmt>();
        auto bin = std::make_unique<BinaryExpr>();
        bin->op = "+";
        bin->left = ident("b");
        bin->right = ident("c");
        ret->expr = std::move(bin);
        block->stmts.push_back(std::move(ret));
    }

    // obj.foo(arg) —— 方法名 foo 不是 Identifier 引用
    {
        auto mc = std::make_unique<MethodCallExpr>();
        mc->object = ident("obj");
        mc->method = "foo";
        mc->args.push_back(ident("arg"));
        auto es = std::make_unique<ExprStmt>();
        es->expr = std::move(mc);
        block->stmts.push_back(std::move(es));
    }

    // mobj.field —— 成员名 field 不收集，只收 object
    {
        auto ma = std::make_unique<MemberAccessExpr>();
        ma->object = ident("mobj");
        ma->member = "field";
        auto es = std::make_unique<ExprStmt>();
        es->expr = std::move(ma);
        block->stmts.push_back(std::move(es));
    }

    // let f = fun(p) { return innerRef } —— 嵌套闭包体要深入
    {
        auto fe = std::make_unique<FunExpr>();
        Param p;
        p.name = "p";
        fe->params.push_back(std::move(p));
        auto fb = std::make_unique<BlockStmt>();
        auto fret = std::make_unique<ReturnStmt>();
        fret->expr = ident("innerRef");
        fb->stmts.push_back(std::move(fret));
        fe->body = std::move(fb);
        block->stmts.push_back(letDecl("f", std::move(fe)));
    }

    std::set<std::string> ids;
    IdRefCollector col(ids);
    EXPECT_FALSE(col.collectStmt(*block));

    EXPECT_EQ(ids.count("a"), 1u);
    EXPECT_EQ(ids.count("b"), 1u);
    EXPECT_EQ(ids.count("c"), 1u);
    EXPECT_EQ(ids.count("obj"), 1u);
    EXPECT_EQ(ids.count("arg"), 1u);
    EXPECT_EQ(ids.count("mobj"), 1u);
    EXPECT_EQ(ids.count("innerRef"), 1u);
    // 方法名 / 成员名 / 声明名 / 闭包参数名都不是引用
    EXPECT_EQ(ids.count("foo"), 0u);
    EXPECT_EQ(ids.count("field"), 0u);
    EXPECT_EQ(ids.count("x"), 0u);
    EXPECT_EQ(ids.count("p"), 0u);
    EXPECT_EQ(ids.size(), 7u);
}

TEST(AstCollectors, IdRefCollectorCollectExpr) {
    auto bin = std::make_unique<BinaryExpr>();
    bin->op = "*";
    auto left = std::make_unique<BinaryExpr>();
    left->op = "+";
    left->left = ident("l1");
    left->right = ident("l2");
    bin->left = std::move(left);
    bin->right = ident("r");

    std::set<std::string> ids;
    IdRefCollector col(ids);
    EXPECT_FALSE(col.collectExpr(*bin));
    EXPECT_EQ(ids.count("l1"), 1u);
    EXPECT_EQ(ids.count("l2"), 1u);
    EXPECT_EQ(ids.count("r"), 1u);
    EXPECT_EQ(ids.size(), 3u);
}

// ============================================================
// DeclaredCollector：Let/Const/For/SyncFor/TryCatch/Match TypePattern/FunExpr
// ============================================================
TEST(AstCollectors, DeclaredCollectorCollectsDeclarations) {
    auto blk = std::make_unique<BlockStmt>();

    // Let / Const（初始值里的引用不算声明）
    blk->stmts.push_back(letDecl("lv", ident("initRef")));
    {
        auto c = std::make_unique<ConstDecl>();
        c->name = "cv";
        blk->stmts.push_back(std::move(c));
    }

    // for fi in xs { let fl = ... }
    {
        auto f = std::make_unique<ForStmt>();
        f->itemName = "fi";
        f->iterable = ident("xs");
        auto fb = std::make_unique<BlockStmt>();
        fb->stmts.push_back(letDecl("fl"));
        f->body = std::move(fb);
        blk->stmts.push_back(std::move(f));
    }

    // sync for si in ys { let sl = ... }
    {
        auto s = std::make_unique<SyncForStmt>();
        s->itemName = "si";
        s->iterable = ident("ys");
        auto sb = std::make_unique<BlockStmt>();
        sb->stmts.push_back(letDecl("sl"));
        s->body = std::move(sb);
        blk->stmts.push_back(std::move(s));
    }

    // try { let tl = ... } catch e { let cl = ... }
    {
        auto t = std::make_unique<TryCatchStmt>();
        t->catchVar = "e";
        auto tb = std::make_unique<BlockStmt>();
        tb->stmts.push_back(letDecl("tl"));
        t->tryBody = std::move(tb);
        auto cb = std::make_unique<BlockStmt>();
        cb->stmts.push_back(letDecl("cl"));
        t->catchBody = std::move(cb);
        blk->stmts.push_back(std::move(t));
    }

    // match scrut { Color mv => ... } —— TypePattern.varName
    {
        auto m = std::make_unique<MatchStmt>();
        m->expr = ident("scrut");
        MatchCase mc;
        auto tp = std::make_unique<TypePattern>();
        tp->typeName = "Color";
        tp->varName = "mv";
        mc.pattern = std::move(tp);
        m->cases.push_back(std::move(mc));
        blk->stmts.push_back(std::move(m));
    }

    // let fe = fun(p) { let innerLocal = p; }
    {
        auto fe = std::make_unique<FunExpr>();
        Param p;
        p.name = "p";
        fe->params.push_back(std::move(p));
        auto fb = std::make_unique<BlockStmt>();
        fb->stmts.push_back(letDecl("innerLocal", ident("p")));
        fe->body = std::move(fb);
        blk->stmts.push_back(letDecl("fe", std::move(fe)));
    }

    std::set<std::string> declared;
    DeclaredCollector col(declared);
    EXPECT_FALSE(col.collectStmt(*blk));

    for (const char* n : {"lv", "cv", "fi", "fl", "si", "sl", "e", "tl", "cl",
                          "mv", "fe", "p", "innerLocal"}) {
        EXPECT_EQ(declared.count(n), 1u);
    }
    // 初始值/可迭代表达式里的引用不是声明
    EXPECT_EQ(declared.count("initRef"), 0u);
    EXPECT_EQ(declared.count("xs"), 0u);
    EXPECT_EQ(declared.count("ys"), 0u);
    EXPECT_EQ(declared.count("scrut"), 0u);
    EXPECT_EQ(declared.size(), 13u);
}

// ============================================================
// DeclaredCollector 深入 FunExpr（内层闭包参数名 + 体内声明）
// ============================================================
TEST(AstCollectors, DeclaredCollectorDescendsIntoFunExpr) {
    auto fe = std::make_unique<FunExpr>();
    Param p;
    p.name = "innerParam";
    fe->params.push_back(std::move(p));
    auto body = std::make_unique<BlockStmt>();
    body->stmts.push_back(letDecl("innerDecl", ident("innerParam")));
    fe->body = std::move(body);

    std::set<std::string> declared;
    DeclaredCollector col(declared);
    EXPECT_FALSE(col.collectExpr(*fe));

    EXPECT_EQ(declared.count("innerParam"), 1u);
    EXPECT_EQ(declared.count("innerDecl"), 1u);
    EXPECT_EQ(declared.count("outer"), 0u);
    EXPECT_EQ(declared.size(), 2u);
}
