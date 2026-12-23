// ============================================================
// test/codegen/test_codegen_n26.cpp — N-26：协程 channel.receive() → Optional<T>
//
// 仅 1 个 compile+run（fc4CompileAndRun，线程局部工作目录），覆盖：
//   · 运行语义：closed-empty → none；send → some；drain some→none；match/is_none；链式 unwrap；
//     for-in 排空并终止；空关闭 for-in 不循环；
//   · Aura 层 GC：channel<string> / channel<接口视图> receive 后 gc_force() 再 unwrap；
//   · sync.Channel.receive() 既有 Optional 回归。
// ============================================================
#include "framework/test_framework.h"
#include "framework/fc4_proc.h"

#include <string>

using namespace aura_test;
using namespace aura_test::fc4;

namespace {

std::string n26Diag(const Fc4CompileRun& r) {
    std::ostringstream os;
    os << "genRc=" << r.genRc << " buildRc=" << r.buildRc << " runRc=" << r.runRc;
    if (!r.genOk) os << " | genOut=" << r.genOut.substr(0, 500);
    else if (!r.buildOk) os << " | buildOut=" << r.buildOut.substr(0, 500);
    else os << " | runOut=" << r.runOut.substr(0, 500);
    return os.str();
}

} // namespace

TEST(CodeGenN26, CoroChannelReceiveOptionalContractRun) {
    const char* src =
        "interface Shape { area() -> int }\n"
        "type Sq = { s: int }\n"
        "fun (self Sq impl Shape) area() -> int { return self.s * self.s }\n"
        "fun main(io: Io) {\n"
        "    // (1) closed-empty -> none (不挂起)\n"
        "    let c1: channel<int> = channel(2)\n"
        "    c1.close()\n"
        "    sync {\n"
        "        spawn (c1: channel<int>, io: Io) {\n"
        "            let r = c1.receive()\n"
        "            io.println(\"N26_closed_none=\" + str(r.is_none()))\n"
        "        }\n"
        "    }\n"
        "    // (2) send->some / drain some->none / 链式 unwrap / match\n"
        "    let c2: channel<int> = channel(4)\n"
        "    sync {\n"
        "        spawn (c2: channel<int>) {\n"
        "            c2.send(42)\n"
        "            c2.send(43)\n"
        "            c2.close()\n"
        "        }\n"
        "        spawn (c2: channel<int>, io: Io) {\n"
        "            io.println(\"N26_some1=\" + str(c2.receive().unwrap()))\n"
        "            let v2 = c2.receive()\n"
        "            io.println(\"N26_some2=\" + str(v2.is_none()) + \":\" + str(v2.unwrap()))\n"
        "            io.println(\"N26_none3=\" + str(c2.receive().is_none()))\n"
        "            match c2.receive() {\n"
        "                None => { io.println(\"N26_match=none\") }\n"
        "                int n => { io.println(\"N26_match=int:\" + str(n)) }\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "    // (3) for-in 排空并终止（sum=1+2+3）\n"
        "    let c3: channel<int> = channel(4)\n"
        "    sync {\n"
        "        spawn (c3: channel<int>) {\n"
        "            for i in range(3) { c3.send(i + 1) }\n"
        "            c3.close()\n"
        "        }\n"
        "        spawn (c3: channel<int>, io: Io) {\n"
        "            let sum = 0\n"
        "            for v in c3 { sum = sum + v }\n"
        "            io.println(\"N26_forin_sum=\" + str(sum))\n"
        "        }\n"
        "    }\n"
        "    // (4) 空关闭通道 for-in 不循环\n"
        "    let c3b: channel<int> = channel(2)\n"
        "    c3b.close()\n"
        "    sync {\n"
        "        spawn (c3b: channel<int>, io: Io) {\n"
        "            let n = 0\n"
        "            for v in c3b { n = n + 1 }\n"
        "            io.println(\"N26_empty_forin=\" + str(n))\n"
        "        }\n"
        "    }\n"
        "    // (5) Aura 层 GC：channel<string> receive 后 gc_force 再 unwrap\n"
        "    let c4: channel<string> = channel(2)\n"
        "    sync {\n"
        "        spawn (c4: channel<string>) {\n"
        "            c4.send(\"gc_str\")\n"
        "            c4.close()\n"
        "        }\n"
        "        spawn (c4: channel<string>, io: Io) {\n"
        "            let opt = c4.receive()\n"
        "            let junk: [string] = []\n"
        "            for i in range(0, 50) { junk.append(\"pad_\" + str(i)) }\n"
        "            gc_force()\n"
        "            io.println(\"N26_gc_str=\" + opt.unwrap())\n"
        "        }\n"
        "    }\n"
        "    // (6) Aura 层 GC：channel<接口视图> receive 后 gc_force 再 unwrap\n"
        "    let c5: channel<Shape> = channel(2)\n"
        "    sync {\n"
        "        spawn (c5: channel<Shape>) {\n"
        "            let q: Sq = { s = 6 }\n"
        "            c5.send(q)\n"
        "            c5.close()\n"
        "        }\n"
        "        spawn (c5: channel<Shape>, io: Io) {\n"
        "            let opt = c5.receive()\n"
        "            gc_force()\n"
        "            let sh = opt.unwrap()\n"
        "            io.println(\"N26_gc_view=\" + str(sh.area()))\n"
        "        }\n"
        "    }\n"
        "    // (7) sync.Channel.receive() 既有 Optional 回归\n"
        "    let sc: sync.Channel<int> = sync.Channel(2)\n"
        "    sc.send(7)\n"
        "    sc.close()\n"
        "    let so = sc.receive()\n"
        "    io.println(\"N26_sync=\" + str(so.unwrap()))\n"
        "    io.println(\"N26_done\")\n"
        "}\n";
    auto dir = fc4MakeTempDir("n26_shared");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    if (!(r.genOk && r.buildOk && r.runRc == 0 && !r.runTimedOut)) {
        aura_test::fail(__FILE__, __LINE__,
                        "expected genOk && buildOk && runRc == 0 | " + n26Diag(r));
        return;
    }
    const char* needles[] = {
        "N26_closed_none=true",
        "N26_some1=42",
        "N26_some2=false:43",
        "N26_none3=true",
        "N26_match=none",
        "N26_forin_sum=6",
        "N26_empty_forin=0",
        "N26_gc_str=gc_str",
        "N26_gc_view=36",
        "N26_sync=7",
        "N26_done",
    };
    for (const char* needle : needles) {
        EXPECT_TRUE(r.runOut.find(needle) != std::string::npos);
    }
}
