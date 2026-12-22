// ============================================================
// test/sema/test_sema_fc4_g1.cpp — FC4-5（G1 泛型能力派发层）Sema 永久单测
//
// 覆盖：
//   · N-05：多方法接口 where 通过（matchCount 按 impl 目标去重）；单方法保持；
//           真未实现仍报错；
//   · N-21：泛型 T impl Iterator<int> for-in 通过且元素类型 = int；未约束 T 拒绝；
//   · N-27：record impl Iterator 可直接调用桥接方法 collect/map/filter；
//           `let it: Iterator<int> = w` 对照不回归；
//   · N-32：裸泛型形参 T 绑定 Optional<int> / union / none() 通过；
//           `id(none()).is_none()` 与 `orElse(some(3), 9)` 对照可用；
//   · where 能力查询：Comparable / 用户泛型接口 Cmp<int> / 跨模块 w.Named
//     方法调用约束识别（统一层 whereImplBounds/findWhereBoundMethod）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include <filesystem>
#include <fstream>
#include <string>

#ifdef _WIN32
#include <process.h>
#define FC4G1_GETPID _getpid
#else
#include <unistd.h>
#define FC4G1_GETPID getpid
#endif

using namespace aura_test;

namespace {

std::string allErrorsJoined(const Aura::DiagnosticEngine& diag) {
    std::string all;
    for (auto& m : diag.errorMessages()) all += m + " | ";
    return all.empty() ? std::string("(no diagnostics)") : all;
}

#define G1_NO_SEMA_ERRORS(diag)                                                 \
    do {                                                                        \
        if ((diag).hasErrors())                                                 \
            aura_test::fail(__FILE__, __LINE__,                                 \
                std::string("unexpected errors: ") + allErrorsJoined(diag));    \
    } while (0)

std::string g1TempDir() {
    auto dir = std::filesystem::temp_directory_path()
             / ("aura_sema_fc4g1_" + std::to_string(FC4G1_GETPID()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir.string();
}

std::string g1WriteFile(const std::string& dir, const std::string& name,
                        const std::string& content) {
    std::string path = (std::filesystem::path(dir) / name).string();
    std::ofstream f(path);
    f << content;
    return path;
}

} // namespace

// ============================================================
// N-05：多方法接口 where 计数去重
// ============================================================
TEST(SemaFc4G1, MultiMethodInterfaceWherePass) {
    // 多方法接口 Two（a/b 两条 impl 方法各占一条 ImplRef）→ 不应因方法条数误报
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "interface Two {\n"
            "    a() -> int\n"
            "    b() -> int\n"
            "}\n"
            "type C = { v: int }\n"
            "fun (self C impl Two) a() -> int { return self.v }\n"
            "fun (self C impl Two) b() -> int { return self.v + 1 }\n"
            "fun use_a<T>(x: T) -> int where { T impl Two } { return x.a() }\n"
            "fun main(io: Io) { let c: C = { v = 4 }; io.println(str(use_a(c))) }\n",
            diag);
        G1_NO_SEMA_ERRORS(diag);
    }
    // 单方法接口保持
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "interface One { a() -> int }\n"
            "type D = { v: int }\n"
            "fun (self D impl One) a() -> int { return self.v }\n"
            "fun use_a<T>(x: T) -> int where { T impl One } { return x.a() }\n"
            "fun main(io: Io) { let d: D = { v = 1 }; io.println(str(use_a(d))) }\n",
            diag);
        G1_NO_SEMA_ERRORS(diag);
    }
    // 真未实现仍报错
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "interface Two { a() -> int b() -> int }\n"
            "type D = { v: int }\n"
            "fun use_a<T>(x: T) -> int where { T impl Two } { return x.a() }\n"
            "fun main(io: Io) { let d: D = { v = 1 }; io.println(str(use_a(d))) }\n",
            diag);
        EXPECT_TRUE(diag.hasErrors());
        EXPECT_TRUE(hasErrorContaining(diag, "does not implement"));
    }
}

// ============================================================
// N-21：泛型 for-in（T impl Iterator<int>）通过 + 元素类型 int + 未约束拒绝
// ============================================================
TEST(SemaFc4G1, GenericForInIteratorConstraint) {
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "type Nums = { i: int }\n"
            "fun (self Nums impl Iterator<int>) next() -> Optional<int> {\n"
            "    if self.i >= 3 { return none() }\n"
            "    self.i = self.i + 1\n"
            "    return some(self.i)\n"
            "}\n"
            "fun total<T>(it: T) -> int where { T impl Iterator<int> } {\n"
            "    let s = 0\n"
            "    for v in it { s = s + v }\n"
            "    return s\n"
            "}\n"
            "fun main(io: Io) {\n"
            "    let n = Nums { i = 0 }\n"
            "    io.println(\"total=\" + str(total(n)))\n"
            "}\n",
            diag);
        G1_NO_SEMA_ERRORS(diag);
    }
    // 元素类型确为 int（把 v 传给 string 形参 → 期望 string got int）
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "fun takesStr(s: string) -> int { return 0 }\n"
            "fun total<T>(it: T) -> int where { T impl Iterator<int> } {\n"
            "    for v in it { let z = takesStr(v) }\n"
            "    return 0\n"
            "}\n"
            "fun main(io: Io) { io.println(\"ok\") }\n",
            diag);
        EXPECT_TRUE(diag.hasErrors());
        EXPECT_TRUE(hasErrorContaining(diag, "expected 'string', got 'int'"));
    }
    // 未约束 T 仍拒绝
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "fun total<T>(it: T) -> int {\n"
            "    let s = 0\n"
            "    for v in it { s = s + v }\n"
            "    return s\n"
            "}\n"
            "fun main(io: Io) { io.println(\"ok\") }\n",
            diag);
        EXPECT_TRUE(diag.hasErrors());
        EXPECT_TRUE(hasErrorContaining(diag, "'for' expects an iterable value"));
    }
}

// ============================================================
// N-27：record impl Iterator 直接调用桥接方法 collect/map/filter
// ============================================================
TEST(SemaFc4G1, RecordIteratorBridgeMethodsAvailable) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type W = { i: int }\n"
        "fun (self W impl Iterator<int>) next() -> Optional<int> {\n"
        "    if self.i >= 3 { return none() }\n"
        "    self.i = self.i + 1\n"
        "    return some(self.i)\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    let w = W { i = 0 }\n"
        "    let xs = w.collect()\n"
        "    let w2 = W { i = 0 }\n"
        "    let ys = w2.map(fun(x: int) -> int { return x * 2 }).collect()\n"
        "    let w3 = W { i = 0 }\n"
        "    let zs = w3.filter(fun(x: int) -> bool { return x > 1 }).collect()\n"
        "    let it: Iterator<int> = w\n"
        "    let n = zs.len()\n"
        "}\n",
        diag);
    G1_NO_SEMA_ERRORS(diag);
}

// ============================================================
// N-32：裸泛型形参 T 绑定 Optional / union / none()
// ============================================================
TEST(SemaFc4G1, BareGenericBindsOptionalUnionNone) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun id<T>(x: T) -> T { return x }\n"
        "fun orElse<T>(o: Optional<T>, d: T) -> T {\n"
        "    if o.is_none() { return d }\n"
        "    return o.unwrap()\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    let o: Optional<int> = some(1)\n"
        "    io.println(str(id(o).unwrap()))\n"
        "    let u: int | string = 1\n"
        "    io.println(str(id(u)))\n"
        "    io.println(str(id(none()).is_none()))\n"
        "    io.println(str(orElse(some(3), 9)))\n"
        "}\n",
        diag);
    G1_NO_SEMA_ERRORS(diag);
}

// ============================================================
// where 能力查询：Comparable / 用户泛型接口 / 跨模块接口
// ============================================================
TEST(SemaFc4G1, WhereCapabilityQueryShapes) {
    // 内置 Comparable<T>：cmp 调用约束/返回类型可解析
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "type V = { x: int }\n"
            "fun (self V impl Comparable<V>) cmp(o: V) -> int { return self.x - o.x }\n"
            "fun cmp_based<T>(a: T, b: T) -> int where { T impl Comparable<T> } {\n"
            "    return a.cmp(b)\n"
            "}\n"
            "fun main(io: Io) {\n"
            "    let p: V = { x = 3 }\n"
            "    let q: V = { x = 9 }\n"
            "    io.println(str(cmp_based(p, q)))\n"
            "}\n",
            diag);
        G1_NO_SEMA_ERRORS(diag);
    }
    // 用户泛型接口 Cmp<int>（接口身份 + 实参映射）
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "interface Cmp<T> { cmp(o: T) -> int }\n"
            "type V = { x: int }\n"
            "fun (self V impl Cmp<int>) cmp(o: int) -> int { return self.x - o }\n"
            "fun cv<T>(a: T, b: int) -> int where { T impl Cmp<int> } { return a.cmp(b) }\n"
            "fun main(io: Io) { let p = V { x = 7 }; io.println(str(cv(p, 3))) }\n",
            diag);
        G1_NO_SEMA_ERRORS(diag);
    }
    // 跨模块接口 w.Named<int>（别名导入 + 本地 record impl + where 泛型方法调用）
    {
        std::string dir = g1TempDir();
        g1WriteFile(dir, "named.aura", "pub interface Named<T> { label(o: T) -> int }\n");
        std::string entry = g1WriteFile(dir, "main.aura",
            "import \"named.aura\" as w\n"
            "type V = { x: int }\n"
            "fun (self V impl w.Named<int>) label(o: int) -> int { return self.x + o }\n"
            "fun cv<T>(a: T, b: int) -> int where { T impl w.Named<int> } { return a.label(b) }\n"
            "fun main(io: Io) { let p = V { x = 7 }; io.println(str(cv(p, 3))) }\n");
        Aura::DiagnosticEngine diag;
        const bool ok = analyzeFile(entry, diag);
        std::filesystem::remove_all(dir);
        EXPECT_TRUE(ok);
        G1_NO_SEMA_ERRORS(diag);
    }
}
