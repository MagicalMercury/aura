// ============================================================
// test_eval.cpp — feature-21 Phase 3 · S6：编译期 Value / DeclIndex / EvalPass
//
// 权威：change.md §4.4（Value）/ §4.5（DeclIndex）/ §4.7–§4.8（EvalPass）
// 简报：scripts/f21_p3_s6_brief.md
//
// 口径：
//   · 只用 Parser + DeclIndex + EvalPass 驱动，不依赖 example/ 与 CompilationDriver；
//   · 值断言走 `dynamic_cast` 到 `IntLiteral`（不用 ASTPrinter 子串）；
//   · 诊断只按**子串**匹配（不断言总条数，避免随实现细节翻红）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include "CompileTime/Value.h"
#include "CompileTime/DeclIndex.h"
#include "CompileTime/EvalPass.h"
// feature-21 Phase 4b §6.3：4b 用例要同时建 MetaRegistry / MountTable（`#reflect.collect`），
// 并按 main.cpp 单文件入口先跑 `#const` 展开（B8 依赖）。
#include "CompileTime/MetaRegistry.h"
#include "CompileTime/MountTable.h"
#include "Module/CompilationDriver.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using namespace Aura;
using namespace aura_test;

namespace {

// ============================================================
// 解析：成功返回 Program，失败把诊断打进失败记录
// ============================================================
std::unique_ptr<Program> parseOk(const std::string& src, DiagnosticEngine& diag) {
    auto prog = parseSource(src, diag);
    if (!prog) return nullptr;
    for (auto& m : diag.errorMessages())
        aura_test::fail(__FILE__, __LINE__, "unexpected parse diagnostic: " + m);
    return prog;
}

std::string allErrorsOf(const DiagnosticEngine& diag) {
    std::string all;
    for (auto& m : diag.errorMessages()) all += m + " | ";
    return all.empty() ? std::string("(no diagnostics)") : all;
}

#define EXPECT_DIAG_CONTAINS(diag, sub)                                       \
    do {                                                                     \
        if (!aura_test::hasErrorContaining((diag), (sub))) {                  \
            aura_test::fail(__FILE__, __LINE__,                              \
                std::string("missing substring \"") + (sub) + "\" in: " +     \
                    allErrorsOf(diag));                                      \
        }                                                                    \
    } while (0)

// ============================================================
// EvalPass 驱动：parse → DeclIndex（单模块）→ EvalPass::run
// ============================================================
std::unique_ptr<Program> runEvalPass(const std::string& src,
                                     const std::string& modulePath,
                                     DiagnosticEngine& diag,
                                     Aura::ct::EvalPassResult* out) {
    auto prog = parseSource(src, diag);
    if (!prog) return nullptr;
    // feature-24 批 7（D3）：统一 context（builtin 伪模块 + self decls）+ 索引接线。
    Aura::meta::CrossModuleContext xmod;
    initCtXmodSingle(xmod, modulePath, *prog);
    Aura::ct::DeclIndex index;
    index.setContext(&xmod);
    index.addModule(modulePath, *prog);
    Aura::ct::EvalPass pass(diag, index, modulePath);
    const Aura::ct::EvalPassResult r = pass.run(*prog);
    if (out) *out = r;
    return prog;
}

// ============================================================
// AST 取值辅助
// ============================================================
const LetDecl* topLet(const Program& p, const std::string& name) {
    for (auto& d : p.decls) {
        if (auto* ld = as<LetDecl>(d.get())) {
            if (ld->name == name) return ld;
        }
    }
    return nullptr;
}

const IntLiteral* letInt(const Program& p, const std::string& name) {
    const auto* ld = topLet(p, name);
    if (!ld) return nullptr;
    return as<IntLiteral>(ld->initializer.get());
}

const BoolLiteral* letBool(const Program& p, const std::string& name) {
    const auto* ld = topLet(p, name);
    if (!ld) return nullptr;
    return as<BoolLiteral>(ld->initializer.get());
}

} // namespace

// ============================================================
// Value：makeInt / equals / toString
// ============================================================
TEST(CompileTimeValue, MakeIntEqualsToString) {
    const Aura::ct::Value a = Aura::ct::Value::makeInt(42);
    EXPECT_TRUE(a.kind == Aura::ct::Value::Kind::Int);
    EXPECT_EQ(a.i, (int64_t)42);
    EXPECT_TRUE(a.equals(Aura::ct::Value::makeInt(42)));
    EXPECT_FALSE(a.equals(Aura::ct::Value::makeInt(43)));
    EXPECT_EQ(a.toString(), "42");

    const Aura::ct::Value neg = Aura::ct::Value::makeInt(-7);
    EXPECT_EQ(neg.i, (int64_t)-7);
    EXPECT_TRUE(neg.equals(Aura::ct::Value::makeInt(-7)));
    EXPECT_EQ(neg.toString(), "-7");

    // 跨 Kind 永不相等
    EXPECT_FALSE(a.equals(Aura::ct::Value::makeBool(true)));
    EXPECT_FALSE(a.equals(Aura::ct::Value::makeString("42")));
}

TEST(CompileTimeValue, ScalarKinds) {
    const Aura::ct::Value t = Aura::ct::Value::makeBool(true);
    EXPECT_TRUE(t.kind == Aura::ct::Value::Kind::Bool);
    EXPECT_TRUE(t.b);
    EXPECT_EQ(t.toString(), "true");
    EXPECT_TRUE(t.equals(Aura::ct::Value::makeBool(true)));
    EXPECT_FALSE(t.equals(Aura::ct::Value::makeBool(false)));
    EXPECT_EQ(Aura::ct::Value::makeBool(false).toString(), "false");

    const Aura::ct::Value s = Aura::ct::Value::makeString("hi");
    EXPECT_TRUE(s.kind == Aura::ct::Value::Kind::String);
    EXPECT_EQ(s.s, "hi");
    EXPECT_EQ(s.toString(), "hi");
    EXPECT_TRUE(s.equals(Aura::ct::Value::makeString("hi")));
    EXPECT_FALSE(s.equals(Aura::ct::Value::makeString("ho")));

    const Aura::ct::Value n = Aura::ct::Value::makeNone();
    EXPECT_TRUE(n.kind == Aura::ct::Value::Kind::None);
    EXPECT_EQ(n.toString(), "None");
    EXPECT_TRUE(n.equals(Aura::ct::Value::makeNone()));

    const Aura::ct::Value f = Aura::ct::Value::makeFloat(1.5);
    EXPECT_TRUE(f.kind == Aura::ct::Value::Kind::Float);
    EXPECT_TRUE(f.equals(Aura::ct::Value::makeFloat(1.5)));
    EXPECT_FALSE(f.equals(Aura::ct::Value::makeFloat(2.5)));
    EXPECT_CONTAINS(f.toString(), "1.5");
}

TEST(CompileTimeValue, ListEqualsToString) {
    Aura::ct::Value list;
    list.kind = Aura::ct::Value::Kind::List;
    list.elems.push_back(Aura::ct::Value::makeInt(1));
    list.elems.push_back(Aura::ct::Value::makeInt(2));

    Aura::ct::Value same;
    same.kind = Aura::ct::Value::Kind::List;
    same.elems.push_back(Aura::ct::Value::makeInt(1));
    same.elems.push_back(Aura::ct::Value::makeInt(2));

    Aura::ct::Value shorter;
    shorter.kind = Aura::ct::Value::Kind::List;
    shorter.elems.push_back(Aura::ct::Value::makeInt(1));

    EXPECT_EQ(list.toString(), "[1, 2]");
    EXPECT_TRUE(list.equals(same));
    EXPECT_FALSE(list.equals(shorter));
}

// ============================================================
// DeclIndex：普通 fun 与 #fun 都登记
// ============================================================
TEST(CompileTimeDeclIndex, RegistersPlainAndComptimeFun) {
    DiagnosticEngine diag;
    auto prog = parseOk(
        "fun plain() -> int { return 1 }\n"
        "#fun ct() -> int { return 2 }\n",
        diag);
    ASSERT_TRUE(prog != nullptr);

    const std::string mod = "a.aura";
    // feature-24 批 7（D3）：DeclIndex 必须接统一 context（含 builtin 伪模块 + self decls）。
    Aura::meta::CrossModuleContext xmod;
    initCtXmodSingle(xmod, mod, *prog);
    Aura::ct::DeclIndex index;
    index.setContext(&xmod);
    index.addModule(mod, *prog);

    const Aura::ct::FunInfo* plain = index.fun("plain", mod);
    ASSERT_TRUE(plain != nullptr);
    ASSERT_TRUE(plain->decl != nullptr);
    EXPECT_EQ(plain->decl->name, "plain");
    EXPECT_FALSE(plain->isComptime);
    EXPECT_EQ(plain->modulePath, mod);

    const Aura::ct::FunInfo* comptime = index.fun("ct", mod);
    ASSERT_TRUE(comptime != nullptr);
    ASSERT_TRUE(comptime->decl != nullptr);
    EXPECT_TRUE(comptime->isComptime);

    EXPECT_TRUE(index.fun("missing", mod) == nullptr);
}

// ============================================================
// DeclIndex：同模块优先（含私有）；跨模块只认 pub
// ============================================================
TEST(CompileTimeDeclIndex, SameModuleWins) {
    DiagnosticEngine diag;
    auto local = parseOk("#fun pick() -> int { return 1 }\n", diag);   // 私有
    ASSERT_TRUE(local != nullptr);
    auto pubMod = parseOk("pub #fun pick() -> int { return 2 }\n", diag);
    ASSERT_TRUE(pubMod != nullptr);

    const std::string mA = "a.aura";
    const std::string mB = "b.aura";
    // feature-24 批 7（D2）：跨模块可见 = 直接 import 的 public DeclSymbol ⇒ c 必须 import b。
    auto cMod = parseOk("import \"b.aura\"\n", diag);
    ASSERT_TRUE(cMod != nullptr);
    Aura::meta::CrossModuleContext xmod;
    initCtXmod(xmod, {{mA, local.get()}, {mB, pubMod.get()}, {"c.aura", cMod.get()}});
    Aura::ct::DeclIndex index;
    index.setContext(&xmod);
    index.addModule(mA, *local);
    index.addModule(mB, *pubMod);
    index.addModule("c.aura", *cMod);

    bool ambiguous = true;
    const Aura::ct::FunInfo* fromA = index.fun("pick", mA, &ambiguous);
    ASSERT_TRUE(fromA != nullptr);
    EXPECT_FALSE(ambiguous);
    EXPECT_EQ(fromA->modulePath, mA);     // 同模块私有优先

    const Aura::ct::FunInfo* fromB = index.fun("pick", mB, &ambiguous);
    ASSERT_TRUE(fromB != nullptr);
    EXPECT_EQ(fromB->modulePath, mB);

    // 第三个模块看不到私有 a，但能看到唯一 pub 的 b
    const Aura::ct::FunInfo* fromC = index.fun("pick", "c.aura", &ambiguous);
    ASSERT_TRUE(fromC != nullptr);
    EXPECT_FALSE(ambiguous);
    EXPECT_EQ(fromC->modulePath, mB);
}

// ============================================================
// DeclIndex：两个跨模块同名 pub #fun ⇒ ambiguous=true
// ============================================================
TEST(CompileTimeDeclIndex, CrossModuleAmbiguous) {
    DiagnosticEngine diag;
    auto m1 = parseOk("pub #fun dup() -> int { return 1 }\n", diag);
    ASSERT_TRUE(m1 != nullptr);
    auto m2 = parseOk("pub #fun dup() -> int { return 2 }\n", diag);
    ASSERT_TRUE(m2 != nullptr);

    // feature-24 批 7（D2）：f 直接 import d、e 两个 pub 同名 `#fun` ⇒ ambiguous。
    auto fMod = parseOk("import \"d.aura\"\nimport \"e.aura\"\n", diag);
    ASSERT_TRUE(fMod != nullptr);
    Aura::meta::CrossModuleContext xmod;
    initCtXmod(xmod, {{"d.aura", m1.get()}, {"e.aura", m2.get()}, {"f.aura", fMod.get()}});
    Aura::ct::DeclIndex index;
    index.setContext(&xmod);
    index.addModule("d.aura", *m1);
    index.addModule("e.aura", *m2);
    index.addModule("f.aura", *fMod);

    bool ambiguous = false;
    const Aura::ct::FunInfo* none = index.fun("dup", "f.aura", &ambiguous);
    EXPECT_TRUE(none == nullptr);
    EXPECT_TRUE(ambiguous);

    // 但每个模块内部仍能看到自己的那份（同模块优先于歧义判定）
    ambiguous = false;
    const Aura::ct::FunInfo* own = index.fun("dup", "d.aura", &ambiguous);
    ASSERT_TRUE(own != nullptr);
    EXPECT_FALSE(ambiguous);
    EXPECT_EQ(own->modulePath, "d.aura");
}

// ============================================================
// DeclIndex：构造器不进 methods；`#` 接收者方法与普通方法都可查
//
// ⚠️ feature-21 P8 阶段 4（4.2）规格变更：`#X` 接收者的**编译期方法**由「不入索引」
//   改为「入索引并置 `isComptime`」（形态 5/6 的 `#Command{...}.describe()` 依赖它）。
//   本用例名保留阶段 3 的历史名称，但末尾两条断言已按新契约更新（旧契约见 change.md
//   阶段 4：`if (m->isConstructor) continue;` 不再 continue 编译期方法）。构造器仍排除。
// ============================================================
TEST(CompileTimeDeclIndex, SkipsConstructorAndComptimeMethod) {
    DiagnosticEngine diag;
    auto prog = parseOk(
        "fun (self Point) Point(x: int) { }\n"
        "fun (self #Command) describe() -> string { return \"\" }\n"
        "fun (self Point) dist() -> int { return 0 }\n",
        diag);
    ASSERT_TRUE(prog != nullptr);

    const std::string mod = "a.aura";
    // feature-24 批 7（D3）：DeclIndex 必须接统一 context。
    Aura::meta::CrossModuleContext xmod;
    initCtXmodSingle(xmod, mod, *prog);
    Aura::ct::DeclIndex index;
    index.setContext(&xmod);
    index.addModule(mod, *prog);

    // 普通方法可见
    const Aura::ct::MethodInfo* dist = index.method("Point", "dist", mod);
    ASSERT_TRUE(dist != nullptr);
    ASSERT_TRUE(dist->decl != nullptr);
    EXPECT_EQ(dist->decl->name, "dist");
    EXPECT_FALSE(dist->isComptime);

    // 构造器被跳过
    EXPECT_TRUE(index.method("Point", "Point", mod) == nullptr);
    // `#` 接收者的编译期方法**进索引**（P8 阶段 4；基名 / 原名两侧都归一后命中），
    // 并以 isComptime 标记 —— 供编译期调用侧区分。
    const Aura::ct::MethodInfo* hashRecv = index.method("#Command", "describe", mod);
    ASSERT_TRUE(hashRecv != nullptr);
    EXPECT_TRUE(hashRecv->isComptime);
    EXPECT_EQ(hashRecv->decl->name, "describe");
    const Aura::ct::MethodInfo* baseRecv = index.method("Command", "describe", mod);
    ASSERT_TRUE(baseRecv != nullptr);
    EXPECT_TRUE(baseRecv->isComptime);
    EXPECT_EQ(baseRecv->decl->name, "describe");
}

// ============================================================
// EvalPass：`#(1 + 2)` ⇒ IntLiteral(3)
// ============================================================
TEST(CompileTimeEvalPass, EvalExprReplacedByIntLiteral) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "let x = #(1 + 2)\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    EXPECT_EQ(r.replaced, (std::size_t)1);

    const auto* iv = letInt(*prog, "x");
    ASSERT_TRUE(iv != nullptr);
    EXPECT_EQ(iv->value, (int64_t)3);
}

// ============================================================
// EvalPass：`#{ let x = 3; x = x + 4; return x }` ⇒ IntLiteral(7)
// ============================================================
TEST(CompileTimeEvalPass, EvalBlockWithAssignment) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "let v = #{ let x = 3; x = x + 4; return x }\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const auto* iv = letInt(*prog, "v");
    ASSERT_TRUE(iv != nullptr);
    EXPECT_EQ(iv->value, (int64_t)7);
}

// ============================================================
// EvalPass：`let n = 3; #(n + 1)` ⇒ cannot access runtime variable 'n'
// ============================================================
TEST(CompileTimeEvalPass, RuntimeVariableRejected) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "let n = 3\n"
        "let v = #(n + 1)\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(r.ok);
    EXPECT_DIAG_CONTAINS(diag, "cannot access runtime variable 'n'");
}

// ============================================================
// EvalPass：`#{ break }` ⇒ break/continue outside loop
// ============================================================
TEST(CompileTimeEvalPass, BreakOutsideLoopRejected) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "let v = #{ break }\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(r.ok);
    EXPECT_DIAG_CONTAINS(diag, "break/continue outside loop");
}

// ============================================================
// EvalPass：`#fun add` + `#add(1, 2)` ⇒ IntLiteral(3)
// ============================================================
TEST(CompileTimeEvalPass, ComptimeFunCall) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "#fun add(a: int, b: int) -> int { return a + b }\n"
        "let v = #add(1, 2)\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const auto* iv = letInt(*prog, "v");
    ASSERT_TRUE(iv != nullptr);
    EXPECT_EQ(iv->value, (int64_t)3);
}

// ============================================================
// V 批固化（2026-11-14）：把独立验证批中「已验证正确」的行为钉成单测。
// 口径：只断言规范/plan 承诺的行为；已知缺陷（bug-120/121/122/123/124）不在此
//       写「锁定错误行为」的用例。
// ============================================================

// `#(expr)` ≡ `#{ return expr }`
TEST(CompileTimeEvalPassV, EvalExprEqualsBlockForm) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "let a = #(1 + 2)\n"
        "let b = #{ return 1 + 2 }\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    const auto* ia = letInt(*prog, "a");
    const auto* ib = letInt(*prog, "b");
    ASSERT_TRUE(ia != nullptr);
    ASSERT_TRUE(ib != nullptr);
    EXPECT_EQ(ia->value, (int64_t)3);
    EXPECT_EQ(ib->value, ia->value);
}

// 标量值域：float / bool / string
TEST(CompileTimeEvalPassV, ScalarValueKinds) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "let f = #(7.0 / 2.0)\n"
        "let b = #(true and false)\n"
        "let s = #(\"a\" + \"b\")\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);

    const auto* fd = topLet(*prog, "f");
    ASSERT_TRUE(fd != nullptr);
    const auto* fl = as<FloatLiteral>(fd->initializer.get());
    ASSERT_TRUE(fl != nullptr);
    EXPECT_TRUE(fl->value > 3.49 && fl->value < 3.51);

    const auto* bd = topLet(*prog, "b");
    ASSERT_TRUE(bd != nullptr);
    const auto* bl = as<BoolLiteral>(bd->initializer.get());
    ASSERT_TRUE(bl != nullptr);
    EXPECT_FALSE(bl->value);

    const auto* sd = topLet(*prog, "s");
    ASSERT_TRUE(sd != nullptr);
    const auto* sl = as<StringLiteral>(sd->initializer.get());
    ASSERT_TRUE(sl != nullptr);
    EXPECT_EQ(sl->value, "ab");
}

// 容器与索引：list 字面量 + 元素索引 + 字符串方法
TEST(CompileTimeEvalPassV, ContainerAndIndexValues) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "let l = #([1, 2, 3])\n"
        "let x = #([10, 20, 30][1])\n"
        "let n = #(\"hello\".len())\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);

    const auto* ld = topLet(*prog, "l");
    ASSERT_TRUE(ld != nullptr);
    const auto* le = as<ListExpr>(ld->initializer.get());
    ASSERT_TRUE(le != nullptr);
    ASSERT_EQ(le->elements.size(), (size_t)3);

    const auto* iv = letInt(*prog, "x");
    ASSERT_TRUE(iv != nullptr);
    EXPECT_EQ(iv->value, (int64_t)20);

    const auto* nv = letInt(*prog, "n");
    ASSERT_TRUE(nv != nullptr);
    EXPECT_EQ(nv->value, (int64_t)5);
}

// record 值回写 + 纯用户方法（4A）
TEST(CompileTimeEvalPassV, RecordValueAndUserMethod) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "type Point = { x: int, y: int }\n"
        "fun (self Point) sum() -> int { return self.x + self.y }\n"
        "let p = #{ return Point { x = 3, y = 4 } }\n"
        "let s = #{ let q = Point { x = 3, y = 4 }; return q.sum() }\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const auto* pd = topLet(*prog, "p");
    ASSERT_TRUE(pd != nullptr);
    const auto* re = as<RecordExpr>(pd->initializer.get());
    ASSERT_TRUE(re != nullptr);
    EXPECT_EQ(re->fields.size(), (size_t)2);

    const auto* sv = letInt(*prog, "s");
    ASSERT_TRUE(sv != nullptr);
    EXPECT_EQ(sv->value, (int64_t)7);
}

// `#fun` 递归
TEST(CompileTimeEvalPassV, ComptimeFunRecursion) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "#fun fact(n: int) -> int {\n"
        "    if n <= 1 { return 1 }\n"
        "    return n * #fact(n - 1)\n"
        "}\n"
        "let v = #fact(5)\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    const auto* iv = letInt(*prog, "v");
    ASSERT_TRUE(iv != nullptr);
    EXPECT_EQ(iv->value, (int64_t)120);
}

// `#fun` 泛型：推断 + 显式 `<...>`
TEST(CompileTimeEvalPassV, ComptimeFunGenericExplicit) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "#fun id<T>(x: T) -> T { return x }\n"
        "let a = #id(42)\n"
        "let b = #id<int>(7)\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    const auto* ia = letInt(*prog, "a");
    const auto* ib = letInt(*prog, "b");
    ASSERT_TRUE(ia != nullptr);
    ASSERT_TRUE(ib != nullptr);
    EXPECT_EQ(ia->value, (int64_t)42);
    EXPECT_EQ(ib->value, (int64_t)7);
}

// 禁止项：IO
TEST(CompileTimeEvalPassV, ForbiddenIO) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    runEvalPass("let x = #(io.println(\"hi\"))\n", "a.aura", diag, &r);
    EXPECT_FALSE(r.ok);
    EXPECT_DIAG_CONTAINS(diag, "'io' is forbidden in compile-time evaluation");
}

// 禁止项：异常
TEST(CompileTimeEvalPassV, ForbiddenTry) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    runEvalPass(
        "let v = #{ try { throw { message = \"x\" } } catch (e) { return 1 } }\n",
        "a.aura", diag, &r);
    EXPECT_FALSE(r.ok);
    EXPECT_DIAG_CONTAINS(diag, "exceptions are not supported");
}

// 未支持：loop
TEST(CompileTimeEvalPassV, ForbiddenLoop) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    runEvalPass("let v = #{ loop { } }\n", "a.aura", diag, &r);
    EXPECT_FALSE(r.ok);
    EXPECT_DIAG_CONTAINS(diag, "match/loop are not supported");
}

// 上限：步数
TEST(CompileTimeEvalPassV, StepLimitExceeded) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    runEvalPass(
        "let v = #{ let i = 0; while true { i = i + 1 } return i }\n",
        "a.aura", diag, &r);
    EXPECT_FALSE(r.ok);
    EXPECT_DIAG_CONTAINS(diag, "compile-time step limit exceeded");
}

// 上限：调用深度（简单形态在 256 层报错；重栈帧形态见 bug-120）
TEST(CompileTimeEvalPassV, CallDepthExceeded) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    runEvalPass(
        "#fun deep(n: int) -> int { return #deep(n + 1) }\n"
        "let v = #deep(0)\n",
        "a.aura", diag, &r);
    EXPECT_FALSE(r.ok);
    EXPECT_DIAG_CONTAINS(diag, "compile-time call depth exceeded");
}

// 上限：内存
TEST(CompileTimeEvalPassV, MemoryLimitExceeded) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    runEvalPass(
        "let v = #{ let t = \"aaaaaaaaaa\"; let i = 0; while i < 25 { t = t + t; i = i + 1 } return t.len() }\n",
        "a.aura", diag, &r);
    EXPECT_FALSE(r.ok);
    EXPECT_DIAG_CONTAINS(diag, "compile-time memory limit exceeded");
}

// `#{...}` 缺 return
TEST(CompileTimeEvalPassV, NoReturnRejected) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    runEvalPass("let v = #{ let x = 1 }\n", "a.aura", diag, &r);
    EXPECT_FALSE(r.ok);
    EXPECT_DIAG_CONTAINS(diag, "compile-time block must return a value");
}

// `#compile_error` 参数约束
TEST(CompileTimeEvalPassV, CompileErrorArgumentRules) {
    {
        DiagnosticEngine diag;
        Aura::ct::EvalPassResult r;
        runEvalPass("let x = #compile_error()\n", "a.aura", diag, &r);
        EXPECT_FALSE(r.ok);
        EXPECT_DIAG_CONTAINS(diag, "expects exactly 1 string argument");
    }
    {
        DiagnosticEngine diag;
        Aura::ct::EvalPassResult r;
        runEvalPass("let x = #compile_error(42)\n", "a.aura", diag, &r);
        EXPECT_FALSE(r.ok);
        EXPECT_DIAG_CONTAINS(diag, "argument must be a string");
    }
    {
        // 合法：报错文本就是实参
        DiagnosticEngine diag;
        Aura::ct::EvalPassResult r;
        runEvalPass("let x = #compile_error(\"boom-v\")\n", "a.aura", diag, &r);
        EXPECT_FALSE(r.ok);
        EXPECT_DIAG_CONTAINS(diag, "boom-v");
    }
}

// 2A(a) 对照：拼错名字走 undefined name，而不是运行期变量文案
TEST(CompileTimeEvalPassV, UndefinedVsRuntimeName) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    runEvalPass(
        "let n = 3\n"
        "let v = #{ return hpp + 1 }\n",
        "a.aura", diag, &r);
    EXPECT_FALSE(r.ok);
    EXPECT_DIAG_CONTAINS(diag, "undefined name 'hpp'");
}

// bug-122：`#f(...).m(...)` 直接链式调用（AST 是 MetaCallExpr(MetaMemberExpr)）
TEST(CompileTimeEvalPassV, ChainMethodOnHashFun) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "#fun squares(n: int) -> [int] { return [1, 2, 3] }\n"
        "let b = #{ return #squares(3).len() }\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const auto* bv = letInt(*prog, "b");
    ASSERT_TRUE(bv != nullptr);
    EXPECT_EQ(bv->value, (int64_t)3);
}

// bug-122：record 路径——`#fun` 返回 record 后链式取成员再调方法
TEST(CompileTimeEvalPassV, ChainMethodOnRecordFun) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "type L = { name: string }\n"
        "#fun mk() -> L { return L { name = \"abc\" } }\n"
        "let n = #{ let l = #mk(); return l.name.len() }\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const auto* nv = letInt(*prog, "n");
    ASSERT_TRUE(nv != nullptr);
    EXPECT_EQ(nv->value, (int64_t)3);
}

// ============================================================
// bug-121：编译期 `===`（结构相等）+ `==` 身份语义
//
// 口径：`==` 用例一律写在 `#{}` 内（顶层 `#(a == b)` 引用模块级 let 会先撞
//       A19 `cannot access runtime variable`）；`===` 无自由变量，可顶层。
// ============================================================

// `==`：两个独立构造的 list 身份不同 ⇒ false
TEST(CompileTimeEvalPassV, EqListIdentity) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "let b = #{ let a = [1, 2]; let c = [1, 2]; return a == c }\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    const auto* bv = letBool(*prog, "b");
    ASSERT_TRUE(bv != nullptr);
    EXPECT_FALSE(bv->value);
}

// `==`：同一绑定自比 ⇒ true
TEST(CompileTimeEvalPassV, EqListSameBinding) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "let b = #{ let a = [1, 2]; return a == a }\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    const auto* bv = letBool(*prog, "b");
    ASSERT_TRUE(bv != nullptr);
    EXPECT_TRUE(bv->value);
}

// `==`：别名（let c = a）继承同一身份 ⇒ true
TEST(CompileTimeEvalPassV, EqListAlias) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "let b = #{ let a = [1, 2]; let c = a; return a == c }\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    const auto* bv = letBool(*prog, "b");
    ASSERT_TRUE(bv != nullptr);
    EXPECT_TRUE(bv->value);
}

// `!=` 是 `==` 的逻辑取反：两个独立构造的 list ⇒ true
TEST(CompileTimeEvalPassV, NeListIdentity) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "let b = #{ let a = [1, 2]; let c = [1, 2]; return a != c }\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    const auto* bv = letBool(*prog, "b");
    ASSERT_TRUE(bv != nullptr);
    EXPECT_TRUE(bv->value);
}

// `===`：list 结构相等（两个独立构造也相等）⇒ true
TEST(CompileTimeEvalPassV, StrictEqListStructural) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "let b = #([1, 2] === [1, 2])\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    const auto* bv = letBool(*prog, "b");
    ASSERT_TRUE(bv != nullptr);
    EXPECT_TRUE(bv->value);
}

// `===`：Optional 结构相等（两个 none()）⇒ true
TEST(CompileTimeEvalPassV, StrictEqOptional) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "let b = #(none() === none())\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    const auto* bv = letBool(*prog, "b");
    ASSERT_TRUE(bv != nullptr);
    EXPECT_TRUE(bv->value);
}

// `===`：kind 不同 ⇒ false
TEST(CompileTimeEvalPassV, StrictEqMismatchKind) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "let b = #(1 === \"a\")\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    const auto* bv = letBool(*prog, "b");
    ASSERT_TRUE(bv != nullptr);
    EXPECT_FALSE(bv->value);
}

// `==`：record 保持**内容**比较（主人裁定）⇒ 两个独立构造但字段相同 ⇒ true
TEST(CompileTimeEvalPassV, EqRecordContent) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "type P = { x: int }\n"
        "let b = #{ let a = P { x = 1 }; let c = P { x = 1 }; return a == c }\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    const auto* bv = letBool(*prog, "b");
    ASSERT_TRUE(bv != nullptr);
    EXPECT_TRUE(bv->value);
}

// Sema 闸门：运行期 `===` ⇒ "'===' is compile-time only"。
// 落点说明：本批文件白名单只含 test/compile_time/test_eval.cpp（未含 test/sema/*.cpp），
// 故用 analyzeSource（parse → Sema，**不经 EvalPass** 的纯 Sema 路径）在此断言。
TEST(CompileTimeEvalPassV, StrictEqRuntimeRejected) {
    DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) throws {\n"
        "    let a = 1\n"
        "    let b = 1\n"
        "    let c = a === b\n"
        "}\n",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag, "'===' is compile-time only");
}

// bug-123：Optional 无标注 ⇒ Optional 专用文案（不再是 list 提示）
TEST(CompileTimeEvalPassV, OptionalUnannotatedHint) {
    DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) throws {\n"
        "    let a = none()\n"
        "}\n",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag, "cannot infer element type of 'Optional'");
    EXPECT_FALSE(hasErrorContaining(diag, "let x: [int] = []"));
}

// 对照：空 list 无标注仍走 list 文案（bug-123 修复不误伤）
TEST(CompileTimeEvalPassV, EmptyListKeepsListHint) {
    DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) throws {\n"
        "    let xs = []\n"
        "}\n",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag, "let x: [int] = []");
}
// bug-120（方案 B，协程化）：**重栈帧**递归不再栈溢出。
// 改造前该形态在 ~205 层即 0xC00000FD（既有 CallDepthExceeded 用的是简单形态，
// 无法覆盖）；改造后 210 层必须正常求值。
TEST(CompileTimeEvalPassV, HeavyFrameRecursionNoCrash) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    auto prog = runEvalPass(
        "type P = { x: int }\n"
        "#fun deep(n: int, lim: int) -> int {\n"
        "    let p = P { x = n }\n"
        "    let xs = [n, n + 1, n + 2]\n"
        "    let s = \"x\" + str(n)\n"
        "    let a = xs[0] + p.x + s.len()\n"
        "    if n >= lim { return a }\n"
        "    return #{ let r = #deep(n + 1, lim); return r + a * 0 }\n"
        "}\n"
        "let v = #deep(0, 210)\n",
        "a.aura", diag, &r);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(r.ok);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// bug-120：重栈帧形态下，超过上限时必须是**编译错误**而不是崩溃。
TEST(CompileTimeEvalPassV, HeavyFrameRecursionDepthLimit) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    runEvalPass(
        "type P = { x: int }\n"
        "#fun deep(n: int, lim: int) -> int {\n"
        "    let p = P { x = n }\n"
        "    let xs = [n, n + 1, n + 2]\n"
        "    let s = \"x\" + str(n)\n"
        "    let a = xs[0] + p.x + s.len()\n"
        "    if n >= lim { return a }\n"
        "    return #{ let r = #deep(n + 1, lim); return r + a * 0 }\n"
        "}\n"
        "let v = #deep(0, 300)\n",
        "a.aura", diag, &r);
    EXPECT_FALSE(r.ok);
    EXPECT_DIAG_CONTAINS(diag, "compile-time call depth exceeded");
}

// bug-120（协程化后）：子协程的 fail 必须穿过 co_await 冒泡到 EvalPass，
// 不得被协程/默认值吞掉（外审 🔴-1 的验收点在单测层的钉桩）。
TEST(CompileTimeEvalPassV, ExceptionPropagatesThroughCoroutine) {
    DiagnosticEngine diag;
    Aura::ct::EvalPassResult r;
    runEvalPass(
        "#fun boom(n: int) -> int {\n"
        "    let z = 1 / 0\n"
        "    return n + z\n"
        "}\n"
        "let v = #{ return #boom(1) + 1 }\n",
        "a.aura", diag, &r);
    EXPECT_FALSE(r.ok);
    EXPECT_DIAG_CONTAINS(diag, "division by zero");
}

// ============================================================
// feature-21 Phase 4b：`#reflect.type_of` / `type_equal` / `collect`
//
// 权威：change.md §6.3（B1/B2/B4/B5/B7/B8/B9，`change.md:945-957`）
// 简报：scripts/s4_p4b_test_brief.md（任务 #3）
//
// driver 与 4a 的完整管线同序（main.cpp:155-210），只把 Sema 换成 AST 断言：
//   parse → `#const` 展开 → DeclIndex + MetaRegistry + MountTable
//        → `EvalPass(meta).setMetaDeps + runMetadata`（挂载表）
//        → `EvalPass(expr).setMetaDeps + runExpressions`（求值回写 + 守卫）
// ============================================================
namespace {

// 4b driver：返回展开/求值后的 Program（供 AST 字面量断言）；失败时诊断在 diag。
std::unique_ptr<Program> runMetaEvalPass(const std::string& src,
                                         const std::string& modulePath,
                                         DiagnosticEngine& diag,
                                         bool* metaOk,
                                         bool* exprOk) {
    auto prog = parseSource(src, diag);
    if (!prog) return nullptr;

    // feature-21 Phase 2 §3.7.1：B8 的 `#CFG` 必须先在 ExpandConst 里展开
    {
        ModuleManager mgr(diag);
        CompilationDriver driver(diag);
        if (!driver.expandSingleFile(*prog, modulePath, mgr)) return prog;
    }

    // feature-24 批 7（D3）：统一 context（builtin 伪模块 + self decls）+ 索引接线。
    meta::CrossModuleContext xmod;
    initCtXmodSingle(xmod, modulePath, *prog);
    ct::DeclIndex index;
    ct::TypeIndex typeIndex;
    ct::MetaRegistry reg;
    bindCtIndexes(xmod, index, typeIndex, reg);
    index.addModule(modulePath, *prog);
    typeIndex.addModule(modulePath, *prog);

    ct::MountTable mounts;
    std::vector<std::string> errors;
    reg.addModule(modulePath, *prog, errors);
    for (const auto& e : errors) diag.error(0, 0, e);

    ct::EvalPass meta(diag, index, modulePath);
    meta.setMetaDeps(&reg, &mounts);
    // feature-24 批 8（C2）：`by #f` 谓词后置（A+B 之后；与 main 同序）。
    const bool m = meta.runMetadata(*prog) && meta.evaluatePredicatesForModule(modulePath);
    if (metaOk) *metaOk = m;
    if (!m) return prog;

    ct::EvalPass expr(diag, index, modulePath);
    expr.setMetaDeps(&reg, &mounts);
    if (exprOk) *exprOk = expr.runExpressions(*prog);
    return prog;
}

const StringLiteral* letString(const Program& p, const std::string& name) {
    const auto* ld = topLet(p, name);
    if (!ld) return nullptr;
    return as<StringLiteral>(ld->initializer.get());
}

} // namespace

// B1：`type_of(42).kind()` ⇒ "prim"
TEST(CompileTimeReflect, B1TypeOfKindPrim) {
    DiagnosticEngine diag;
    bool metaOk = false, exprOk = false;
    auto prog = runMetaEvalPass("let k = #(#reflect.type_of(42).kind())\n", "a.aura", diag,
                                &metaOk, &exprOk);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(metaOk);
    EXPECT_TRUE(exprOk);
    if (!exprOk) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    const auto* sv = letString(*prog, "k");
    ASSERT_TRUE(sv != nullptr);
    EXPECT_EQ(sv->value, "prim");
}

// B2：`type_equal(type_of(1), type_of(2))` ⇒ true
TEST(CompileTimeReflect, B2TypeEqualSameKind) {
    DiagnosticEngine diag;
    bool metaOk = false, exprOk = false;
    auto prog = runMetaEvalPass(
        "let e = #(#reflect.type_equal(#reflect.type_of(1), #reflect.type_of(2)))\n",
        "a.aura", diag, &metaOk, &exprOk);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(metaOk);
    EXPECT_TRUE(exprOk);
    if (!exprOk) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    const auto* bv = letBool(*prog, "e");
    ASSERT_TRUE(bv != nullptr);
    EXPECT_TRUE(bv->value);
}

// B4：挂载记录被 `#reflect.collect("Ev").len()` 看到 ⇒ 1
TEST(CompileTimeReflect, B4CollectMountedCount) {
    DiagnosticEngine diag;
    bool metaOk = false, exprOk = false;
    auto prog = runMetaEvalPass(
        "#type Ev = { x: int }\n"
        "#Ev{ x = 1 }\n"
        "fun f() { }\n"
        "let n = #(#reflect.collect(\"Ev\").len())\n",
        "a.aura", diag, &metaOk, &exprOk);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(metaOk);
    EXPECT_TRUE(exprOk);
    if (!exprOk) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    const auto* nv = letInt(*prog, "n");
    ASSERT_TRUE(nv != nullptr);
    EXPECT_EQ(nv->value, (int64_t)1);
}

// B5：未挂载的名字 ⇒ 空列表 ⇒ 0
TEST(CompileTimeReflect, B5CollectUnknownNameEmpty) {
    DiagnosticEngine diag;
    bool metaOk = false, exprOk = false;
    auto prog = runMetaEvalPass(
        "let n = #(#reflect.collect(\"Nope\").len())\n", "a.aura", diag, &metaOk, &exprOk);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(metaOk);
    EXPECT_TRUE(exprOk);
    if (!exprOk) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    const auto* nv = letInt(*prog, "n");
    ASSERT_TRUE(nv != nullptr);
    EXPECT_EQ(nv->value, (int64_t)0);
}

// B7：`#reflect.type` 的实参必须是**类型名**（Phase 5 §7.1）
//   2026-11-24（P5-4）：原 4b 断言 "'#reflect.type' is not implemented yet (Phase 5)" 随实现失效；
//   正向路径 `#reflect.type(#T)` 依赖 P5-5 的 ExpandConst 豁免，故本用例只锁定负例文案。
TEST(CompileTimeReflect, B7ReflectTypeRejectsNonTypeArgument) {
    DiagnosticEngine diag;
    bool metaOk = false, exprOk = false;
    auto prog = runMetaEvalPass("let t = #(#reflect.type(\"Ev\"))\n", "a.aura", diag,
                                &metaOk, &exprOk);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(metaOk);
    EXPECT_FALSE(exprOk);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag, "'#reflect.type' expects a type name");
}

// B8：`#const` 持有编译期类型值 ⇒ 回写运行期被拒（统一文案）
TEST(CompileTimeReflect, B8ConstOfMetaConstructRejectedAtRuntime) {
    DiagnosticEngine diag;
    bool metaOk = false, exprOk = false;
    auto prog = runMetaEvalPass(
        "#type Ev = { x: int }\n"
        "#const CFG = #Ev{ x = 1 }\n"
        "let x = #(#CFG)\n",
        "a.aura", diag, &metaOk, &exprOk);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(metaOk);
    EXPECT_FALSE(exprOk);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag, "cannot be used in runtime code");
    EXPECT_DIAG_CONTAINS(diag, "compile-time type 'Ev'");
}

// B9：容器内藏编译期值 ⇒ 递归守卫（不是只看顶层值）
TEST(CompileTimeReflect, B9NestedComptimeValueInListRejected) {
    DiagnosticEngine diag;
    bool metaOk = false, exprOk = false;
    auto prog = runMetaEvalPass("let xs = #([#reflect.type_of(1)])\n", "a.aura", diag,
                                &metaOk, &exprOk);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(metaOk);
    EXPECT_FALSE(exprOk);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag, "compile-time type 'reflect.Type' cannot be used in runtime code");
}

// A10（4b 侧同源断言）：A 阶段（元数据默认值求值）禁止 `#reflect.collect`
TEST(CompileTimeReflect, A10CollectRejectedInMetadataPhase) {
    DiagnosticEngine diag;
    bool metaOk = false, exprOk = false;
    auto prog = runMetaEvalPass(
        "#type X = { n: int = #reflect.collect(\"X\").len() }\n", "a.aura", diag,
        &metaOk, &exprOk);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(metaOk);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag,
                         "'#reflect.collect' is not available while evaluating metadata");
}