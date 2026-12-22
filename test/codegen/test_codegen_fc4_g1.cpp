// ============================================================
// test/codegen/test_codegen_fc4_g1.cpp — FC4-5（G1 泛型能力派发层）CodeGen/运行期测试
//
// 覆盖（全部子进程 + 超时，经 fc4_proc.h）：
//   · N-06：where 泛型 `a.cmp(b)` 走适配器（内置 Comparable<T>：record 走
//     ComparableAdapterRef<T>::cmpImpl、int 走 compare_any；用户泛型接口 Cmp<int>；
//     跨模块接口 w.Named<T>），并断言生成码不走裸成员调用；
//   · N-21：泛型 T impl Iterator<int> for-in（输出 total=6）；
//   · N-27：record impl Iterator 直接调 collect/map/filter（+ Iterator 视图对照）；
//   · N-32：裸 T 绑定 Optional/union/none（o1/o2/o3/ok 等价）；
//   · N-05：多方法接口 where 泛型调用（输出 4）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/fc4_proc.h"

#include <string>

using namespace aura_test;
using namespace aura_test::fc4;

namespace {

std::string g1Diag(const Fc4CompileRun& r) {
    std::ostringstream os;
    os << "genRc=" << r.genRc << " buildRc=" << r.buildRc << " runRc=" << r.runRc;
    if (r.genTimedOut) os << " genTIMEOUT";
    if (r.buildTimedOut) os << " buildTIMEOUT";
    if (r.runTimedOut) os << " runTIMEOUT";
    if (!r.genOk) os << " | genOut=" << r.genOut.substr(0, 600);
    else if (!r.buildOk) os << " | buildOut=" << r.buildOut.substr(0, 600);
    else os << " | runOut=" << r.runOut.substr(0, 400);
    return os.str();
}

void g1Expect(bool cond, const Fc4CompileRun& r, const std::string& what,
              const char* file, int line) {
    if (!cond) aura_test::fail(file, line, what + " | " + g1Diag(r));
}

#define G1_RUN_OK(r)                                                              \
    g1Expect((r).genOk && (r).buildOk && (r).runRc == 0 && !(r).runTimedOut, (r),  \
             "expected genOk && buildOk && runRc == 0 (no timeout)", __FILE__, __LINE__)
#define G1_OUT(r, needle)                                                         \
    g1Expect((r).runOut.find(needle) != std::string::npos, (r),                    \
             std::string("expected run output contains '") + needle + "'",        \
             __FILE__, __LINE__)
#define G1_GEN_HAS(r, haystack, needle)                                           \
    g1Expect((haystack).find(needle) != std::string::npos, (r),                   \
             std::string("expected generated code contains '") + needle + "'",    \
             __FILE__, __LINE__)
#define G1_GEN_NOT_HAS(r, haystack, needle)                                       \
    g1Expect((haystack).find(needle) == std::string::npos, (r),                   \
             std::string("expected generated code NOT contains '") + needle + "'",\
             __FILE__, __LINE__)

} // namespace

// ============================================================
// N-06（内置 Comparable<T>）：record 走 ComparableAdapterRef<T>::cmpImpl；
// int 实例化走 compare_any；不得回退裸成员调用。
// ============================================================
TEST(CodeGenFc4G1, WhereGenericComparableCmpAdapter) {
    const char* src =
        "type V = { x: int }\n"
        "fun (self V impl Comparable<V>) cmp(o: V) -> int { return self.x - o.x }\n"
        "fun cmp_based<T>(a: T, b: T) -> int where { T impl Comparable<T> } {\n"
        "    return a.cmp(b)\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    let p: V = { x = 3 }\n"
        "    let q: V = { x = 9 }\n"
        "    io.println(\"v=\" + str(cmp_based(p, q)))\n"
        "    io.println(\"i=\" + str(cmp_based(3, 9)))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc45_n06");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G1_RUN_OK(r);
    G1_OUT(r, "v=-6");
    G1_OUT(r, "i=-1");
    std::string gen;
    if (!fc4ReadFile(dir / "gen" / "main.cpp", gen))
        aura_test::fail(__FILE__, __LINE__, "cannot read generated main.cpp");
    G1_GEN_HAS(r, gen, "ComparableAdapterRef<");
    G1_GEN_HAS(r, gen, "cmpImpl");
    G1_GEN_NOT_HAS(r, gen, "->cmp(");
}

// ============================================================
// N-06（用户泛型接口 Cmp<int>）：走 CmpAdapterRef<T>::cmpImpl
// ============================================================
TEST(CodeGenFc4G1, WhereUserGenericInterfaceAdapter) {
    const char* src =
        "interface Cmp<T> { cmp(o: T) -> int }\n"
        "type V = { x: int }\n"
        "fun (self V impl Cmp<int>) cmp(o: int) -> int { return self.x - o }\n"
        "fun cv<T>(a: T, b: int) -> int where { T impl Cmp<int> } { return a.cmp(b) }\n"
        "fun main(io: Io) { let p = V { x = 7 }; io.println(str(cv(p, 3))) }\n";
    auto dir = fc4MakeTempDir("fc45_n06_user");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G1_RUN_OK(r);
    G1_OUT(r, "4");
    std::string gen;
    if (!fc4ReadFile(dir / "gen" / "main.cpp", gen))
        aura_test::fail(__FILE__, __LINE__, "cannot read generated main.cpp");
    G1_GEN_HAS(r, gen, "CmpAdapterRef<T>::cmpImpl");
    G1_GEN_NOT_HAS(r, gen, "->cmp(");
}

// ============================================================
// N-06（跨模块接口 w.Named<int>）：本地 record impl 导入接口 + where 泛型调用
//   输出 = self.x + o = 7 + 3 = 10；生成码走 NamedAdapterRef<T>::labelImpl。
// ============================================================
TEST(CodeGenFc4G1, WhereCrossModuleInterfaceAdapter) {
    const char* mainSrc =
        "import \"lib/named.aura\" as w\n"
        "type V = { x: int }\n"
        "fun (self V impl w.Named<int>) label(o: int) -> int { return self.x + o }\n"
        "fun cv<T>(a: T, b: int) -> int where { T impl w.Named<int> } { return a.label(b) }\n"
        "fun main(io: Io) {\n"
        "    let p = V { x = 7 }\n"
        "    io.println(str(cv(p, 3)))\n"
        "}\n";
    const char* libSrc = "pub interface Named<T> { label(o: T) -> int }\n";
    auto dir = fc4MakeTempDir("fc45_n06_xmod");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", mainSrc, {{"lib/named.aura", libSrc}}, dir);
    G1_RUN_OK(r);
    G1_OUT(r, "10");
    std::string gen;
    if (!fc4ReadFile(dir / "gen" / "main.aura.h", gen))
        aura_test::fail(__FILE__, __LINE__, "cannot read generated main.aura.h");
    G1_GEN_HAS(r, gen, "NamedAdapterRef<T>::labelImpl");
    G1_GEN_NOT_HAS(r, gen, "->label(");
}

// ============================================================
// N-06（跨模块接口 + 依赖模块持有 impl）：where 泛型调用在 importer TU 发射
//   AdapterRef trait 特化，转发依赖模块 header 的适配器（w.V / w.VNamed）。
// ============================================================
TEST(CodeGenFc4G1, WhereCrossModuleImportedImplAdapter) {
    const char* mainSrc =
        "import \"lib/named.aura\" as w\n"
        "fun cv<T>(a: T, b: int) -> int where { T impl w.Named<int> } { return a.label(b) }\n"
        "fun main(io: Io) {\n"
        "    let p = w.makeV()\n"
        "    io.println(str(cv(p, 3)))\n"
        "}\n";
    const char* libSrc =
        "pub interface Named<T> { label(o: T) -> int }\n"
        "pub type V = { x: int }\n"
        "pub fun (self V impl Named<int>) label(o: int) -> int { return self.x + o }\n"
        "pub fun makeV() -> V { let v: V = { x = 7 }; return v }\n";
    auto dir = fc4MakeTempDir("fc45_n06_xmod_impl");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", mainSrc, {{"lib/named.aura", libSrc}}, dir);
    G1_RUN_OK(r);
    G1_OUT(r, "10");
    std::string gen;
    if (!fc4ReadFile(dir / "gen" / "main.aura.h", gen))
        aura_test::fail(__FILE__, __LINE__, "cannot read generated main.aura.h");
    G1_GEN_HAS(r, gen, "NamedAdapterRef<aura_mod_named::V*>");
    G1_GEN_HAS(r, gen, "aura_mod_named::VNamed::labelImpl");
}

// ============================================================
// N-21：泛型 T impl Iterator<int> for-in
// ============================================================
TEST(CodeGenFc4G1, GenericForInWhereIterator) {
    const char* src =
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
        "}\n";
    auto dir = fc4MakeTempDir("fc45_n21");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G1_RUN_OK(r);
    G1_OUT(r, "total=6");
    std::string gen;
    if (!fc4ReadFile(dir / "gen" / "main.cpp", gen))
        aura_test::fail(__FILE__, __LINE__, "cannot read generated main.cpp");
    G1_GEN_HAS(r, gen, "IteratorAdapterRef<__IT>::nextImpl");
}

// ============================================================
// N-27：record impl Iterator 直接调用桥接方法 collect/map/filter
// ============================================================
TEST(CodeGenFc4G1, RecordIteratorBridgeCollectMapFilter) {
    const char* src =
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
        "    io.println(\"len=\" + str(xs.len()) + \" m=\" + str(ys[0])\n"
        "        + \" mlen=\" + str(ys.len()) + \" flen=\" + str(zs.len()))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc45_n27");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G1_RUN_OK(r);
    G1_OUT(r, "len=3 m=2 mlen=3 flen=2");
    std::string gen;
    if (!fc4ReadFile(dir / "gen" / "main.cpp", gen))
        aura_test::fail(__FILE__, __LINE__, "cannot read generated main.cpp");
    G1_GEN_HAS(r, gen, "collect_all");
    G1_GEN_HAS(r, gen, "WIterator");
}

// ============================================================
// N-32：裸 T 绑定 Optional<int> / union / none()（o1/o2/o3/ok 等价）
// ============================================================
TEST(CodeGenFc4G1, BareGenericBindsOptionalUnionNone) {
    const char* src =
        "fun id<T>(x: T) -> T { return x }\n"
        "fun orElse<T>(o: Optional<T>, d: T) -> T {\n"
        "    if o.is_none() { return d }\n"
        "    return o.unwrap()\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    let o: Optional<int> = some(1)\n"
        "    io.println(\"o1=\" + str(id(o).unwrap()))\n"
        "    let u: int | string = 1\n"
        "    io.println(\"o2=\" + str(id(u)))\n"
        "    io.println(\"o3=\" + str(id(none()).is_none()))\n"
        "    io.println(\"ok=\" + str(orElse(some(3), 9)))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc45_n32");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G1_RUN_OK(r);
    G1_OUT(r, "o1=1");
    G1_OUT(r, "o2=1");
    G1_OUT(r, "o3=true");
    G1_OUT(r, "ok=3");
}

// ============================================================
// N-05：多方法接口 where 泛型调用（输出 4）
// ============================================================
TEST(CodeGenFc4G1, MultiMethodInterfaceWhereCall) {
    const char* src =
        "interface Two {\n"
        "    a() -> int\n"
        "    b() -> int\n"
        "}\n"
        "type C = { v: int }\n"
        "fun (self C impl Two) a() -> int { return self.v }\n"
        "fun (self C impl Two) b() -> int { return self.v + 1 }\n"
        "fun use_a<T>(x: T) -> int where { T impl Two } { return x.a() }\n"
        "fun main(io: Io) {\n"
        "    let c: C = { v = 4 }\n"
        "    io.println(str(use_a(c)))\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc45_n05");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    G1_RUN_OK(r);
    G1_OUT(r, "4");
    std::string gen;
    if (!fc4ReadFile(dir / "gen" / "main.cpp", gen))
        aura_test::fail(__FILE__, __LINE__, "cannot read generated main.cpp");
    G1_GEN_HAS(r, gen, "TwoAdapterRef<T>::aImpl");
}
