// ============================================================
// test/codegen/test_codegen_fc4_n01.cpp — FC4-1a（N-01）通道 GC 探针的正向端到端回归
//
// 来源：scripts/fc4_repro/01_channel_awaiter_crash/{x_g2_chan_string_gc,p8}.aura
//   （FC4-0 未把它们落成 xfail；FC4-1a 修复后新增为普通 TEST）。
//   · x_g2_chan_string_gc：channel<string> 在 gc_force() compact 下元素不悬垂
//     → 断言 a=hello、b=world；
//   · p8：1 万条消息 + 每 100 条 gc_force() 的收发循环 → 断言 n=10000、s=49995000。
//
// 修复链（FC4-1a，2026-12-21）：
//   A. runtime/builtin/channel.h：send_awaiter/recv_awaiter 的 ch 改持
//      GcRootHandle<Channel<T>*>（Global）；
//   B. runtime/task.h：task<void>/task<T> 的 promise 模板构造函数在 initial_suspend
//      之前把帧内形参副本登记进 paramRoots_（RootFrame）；
//   C. runtime/builtin/channel.h：try_flush 入口 GcCompactSuspendGuard（保护裸 this
//      跨嵌套 resume 不被 compact 搬移）。
//
// 子进程 + 超时（helper 见 test/framework/fc4_proc.h）：崩溃/挂死不会带走测试进程。
// ============================================================
#include "framework/test_framework.h"
#include "framework/fc4_proc.h"

#include <sstream>
#include <string>

using namespace aura_test;
using namespace aura_test::fc4;

namespace {

std::string n01Diag(const Fc4CompileRun& r) {
    std::ostringstream os;
    os << "genRc=" << r.genRc << " buildRc=" << r.buildRc << " runRc=" << r.runRc;
    if (r.genTimedOut) os << " genTIMEOUT";
    if (r.buildTimedOut) os << " buildTIMEOUT";
    if (r.runTimedOut) os << " runTIMEOUT";
    if (!r.genOk) os << " | genOut=" << r.genOut.substr(0, 400);
    else if (!r.buildOk) os << " | buildOut=" << r.buildOut.substr(0, 400);
    else os << " | runOut=" << r.runOut.substr(0, 400);
    return os.str();
}

void n01Expect(bool cond, const Fc4CompileRun& r, const std::string& what,
               const char* file, int line) {
    if (!cond) aura_test::fail(file, line, what + " | " + n01Diag(r));
}

#define N01_EXPECT_RUN_OK(r)                                                       \
    n01Expect((r).genOk && (r).buildOk && (r).runRc == 0 && !(r).runTimedOut, (r), \
              "expected genOk && buildOk && runRc == 0 (no timeout)", __FILE__, __LINE__)
#define N01_EXPECT_OUT(r, needle)                                                  \
    n01Expect((r).runOut.find(needle) != std::string::npos, (r),                   \
              std::string("expected run output contains '") + needle + "'",        \
              __FILE__, __LINE__)

} // namespace

// ============================================================
// x_g2_chan_string_gc：channel<string> 元素 GC 形态
// ============================================================
TEST(CodeGenFc4N01, Xg2ChannelStringGc) {
    const char* src =
        "fun main(io: Io) {\n"
        "    let ch: channel<string> = channel(2)\n"
        "    sync {\n"
        "        spawn (ch: channel<string>) {\n"
        "            ch.send(\"hello\")\n"
        "            gc_force()\n"
        "            ch.send(\"world\")\n"
        "            ch.close()\n"
        "        }\n"
        "        spawn (ch: channel<string>, io: Io) {\n"
        "            io.println(\"a=\" + ch.receive())\n"
        "            io.println(\"b=\" + ch.receive())\n"
        "        }\n"
        "    }\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_1a_xg2");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    N01_EXPECT_RUN_OK(r);
    N01_EXPECT_OUT(r, "a=hello");
    N01_EXPECT_OUT(r, "b=world");
}

// ============================================================
// p8：cap=64 通道 1 万条消息 + 每 100 条 gc_force()
// ============================================================
TEST(CodeGenFc4N01, P8ChannelManyMessagesWithGc) {
    const char* src =
        "fun main(io: Io) {\n"
        "    let ch: channel<int> = channel(64)\n"
        "    sync {\n"
        "        spawn (ch: channel<int>) {\n"
        "            for i in range(0, 10000) {\n"
        "                ch.send(i)\n"
        "                if i % 100 == 0 { gc_force() }\n"
        "            }\n"
        "            ch.close()\n"
        "        }\n"
        "        spawn (ch: channel<int>, io: Io) {\n"
        "            let n = 0\n"
        "            let s = 0\n"
        "            for v in ch { n = n + 1; s = s + v }\n"
        "            io.println(\"n=\" + str(n) + \" s=\" + str(s))\n"
        "        }\n"
        "    }\n"
        "}\n";
    auto dir = fc4MakeTempDir("fc4_1a_p8");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", src, {}, dir);
    N01_EXPECT_RUN_OK(r);
    N01_EXPECT_OUT(r, "n=10000");
    N01_EXPECT_OUT(r, "s=49995000");
}
