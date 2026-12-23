// ============================================================
// test/codegen/test_codegen_fc4_g7.cpp — FC4-7b（N-16 / N-36）共享 compile+run 用例
//
// 仅 1 个 compile+run（复用 fc4CompileAndRun 线程局部工作目录），一次覆盖：
//   · N-16：int(3.7)=3、int(-3.7)=-3、int(123456.9)=123456（向零截断）、
//           float(int) 转 double、字符串解析 int("42")/float("3.5") 不回归；
//   · N-36：f1（B 引用后定义 A）字段访问 b.a.v、函数签名前置引用后置类型
//           makeA() -> A、f2（A↔B 互引）可编译运行。
// ============================================================
#include "framework/test_framework.h"
#include "framework/fc4_proc.h"

#include <string>

using namespace aura_test;
using namespace aura_test::fc4;

namespace {

std::string g7Diag(const Fc4CompileRun& r) {
    std::ostringstream os;
    os << "genRc=" << r.genRc << " buildRc=" << r.buildRc << " runRc=" << r.runRc;
    if (!r.genOk) os << " | genOut=" << r.genOut.substr(0, 400);
    else if (!r.buildOk) os << " | buildOut=" << r.buildOut.substr(0, 400);
    else os << " | runOut=" << r.runOut.substr(0, 400);
    return os.str();
}

} // namespace

TEST(CodeGenFc4G7, NumericConversionsAndForwardTypeRefsRun) {
    const char* src =
        "type B = { a: A }\n"
        "type A = { v: int }\n"
        "type M1 = { b: M2 }\n"
        "type M2 = { a: M1, x: int }\n"
        "fun makeA() -> A { return A { v = 4 } }\n"
        "fun main(io: Io) throws {\n"
        "    let f = 3.7\n"
        "    let i = int(f)!\n"
        "    let nf = -3.7\n"
        "    let ni = int(nf)\n"
        "    let bi = int(123456.9)\n"
        "    let d = float(i)\n"
        "    let p = int(\"42\")!\n"
        "    let q = float(\"3.5\")!\n"
        "    let b: B = { a = A { v = 7 } }\n"
        "    io.println(\"conv i=\" + str(i) + \" ni=\" + str(ni) + \" bi=\" + str(bi)\n"
        "        + \" d=\" + str(d) + \" p=\" + str(p) + \" q=\" + str(q))\n"
        "    io.println(\"fwd v=\" + str(b.a.v) + \" mk=\" + str(makeA().v))\n"
        "    io.println(\"ok\")\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_g7");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    if (!(r.genOk && r.buildOk && r.runRc == 0 && !r.runTimedOut)) {
        aura_test::fail(__FILE__, __LINE__,
                        "expected genOk && buildOk && runRc == 0 | " + g7Diag(r));
        return;
    }
    EXPECT_TRUE(r.runOut.find("conv i=3 ni=-3 bi=123456 d=3 p=42 q=3.5")
                != std::string::npos);
    EXPECT_TRUE(r.runOut.find("fwd v=7 mk=4") != std::string::npos);
    EXPECT_TRUE(r.runOut.find("ok") != std::string::npos);
}
