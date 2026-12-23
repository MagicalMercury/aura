// ============================================================
// test/codegen/test_codegen_fc4_channel_root.cpp — FC4-1d 端到端回归
//
// 内嵌 scripts/_tmp/fc4_guard_proof/r2/r2_heavy.aura 的形态：
//   · consumer 先在 channel(1) 上 receive 挂起，producer send(7)+close() 的 try_flush
//     把它同步唤醒；consumer 恢复后在 try_flush 的嵌套 resume 窗口里长时间不挂起地
//     分配（40×2000 条字符串）并周期 gc_force()——FC4-1a 的 guard 会一直禁 compact
//     直到 consumer 结束（R2-heavy 实测 343ms / 峰值 pages=1679 / 碎片 99%）。
//   · FC4-1d 去掉 guard 改为根化 try_flush 的 this（+ acquire_slot/value/result 根化），
//     compact 可在窗口内及时执行：断言输出正确，并解析 stats_after_sync 的 pages= 断言
//     堆未按分配量增长（<= 64；FC4-1c 修复后实测约 12）。
// 子进程 + 超时（helper 见 test/framework/fc4_proc.h）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/fc4_proc.h"

#include <cstddef>
#include <sstream>
#include <string>

using namespace aura_test;
using namespace aura_test::fc4;

namespace {

const char* kR2HeavySrc =
    "fun main(io: Io) {\n"
    "    let ch: channel<int> = channel(1)\n"
    "    sync {\n"
    "        spawn (ch: channel<int>, io: Io) {\n"
    "            let v = ch.receive().unwrap()\n"
    "            io.println(\"consumer_resumed v=\" + str(v))\n"
    "            let keep: [string] = []\n"
    "            let i = 0\n"
    "            while i < 40 {\n"
    "                let arr: [string] = []\n"
    "                let j = 0\n"
    "                while j < 2000 {\n"
    "                    arr.append(\"guard_proof_payload_\" + str(i) + \"_\" + str(j))\n"
    "                    j = j + 1\n"
    "                }\n"
    "                if i % 4 == 0 {\n"
    "                    keep.append(arr[0])\n"
    "                }\n"
    "                i = i + 1\n"
    "                if i % 2 == 0 { gc_force() }\n"
    "            }\n"
    "            io.println(\"heavy_done keep=\" + str(keep.len()))\n"
    "        }\n"
    "        spawn (ch: channel<int>) {\n"
    "            ch.send(7)\n"
    "            ch.close()\n"
    "        }\n"
    "    }\n"
    "    io.println(\"r2 end\")\n"
    "    io.println(\"stats_after_sync: \" + gc_stats())\n"
    "    gc_force()\n"
    "    io.println(\"stats_after_extra_force: \" + gc_stats())\n"
    "}\n";

// 从 stats_after_sync 行解析 pages=<N>；失败返回 -1。
long parsePagesAfterSync(const std::string& out, std::string& lineOut) {
    const std::string key = "stats_after_sync:";
    const size_t pos = out.find(key);
    if (pos == std::string::npos) return -1;
    size_t eol = out.find('\n', pos);
    if (eol == std::string::npos) eol = out.size();
    lineOut = out.substr(pos, eol - pos);
    const std::string needle = "pages=";
    const size_t p = lineOut.find(needle);
    if (p == std::string::npos) return -1;
    long v = 0;
    bool any = false;
    for (size_t i = p + needle.size(); i < lineOut.size(); ++i) {
        const char c = lineOut[i];
        if (c < '0' || c > '9') break;
        v = v * 10 + (c - '0');
        any = true;
    }
    return any ? v : -1;
}

std::string diag(const Fc4CompileRun& r) {
    std::ostringstream os;
    os << "genRc=" << r.genRc << " buildRc=" << r.buildRc << " runRc=" << r.runRc;
    if (r.genTimedOut) os << " genTIMEOUT";
    if (r.buildTimedOut) os << " buildTIMEOUT";
    if (r.runTimedOut) os << " runTIMEOUT";
    os << " | out=" << r.runOut.substr(0, 1200);
    return os.str();
}

} // namespace

TEST(CodeGenFc4ChannelRoot, R2HeavyCompactsInsideTryFlushWindow) {
    auto dir = fc4MakeTempDir("fc4_1d_r2heavy");
    Fc4TempDirGuard guard(dir);
    auto r = fc4CompileAndRun("main.aura", kR2HeavySrc, {}, dir);
    if (!(r.genOk && r.buildOk && r.runRc == 0 && !r.runTimedOut)) {
        aura_test::fail(__FILE__, __LINE__,
                        "expected genOk && buildOk && runRc == 0 (no timeout) | " + diag(r));
        return;
    }
    EXPECT_CONTAINS(r.runOut, "consumer_resumed v=7");
    EXPECT_CONTAINS(r.runOut, "heavy_done keep=10");
    EXPECT_CONTAINS(r.runOut, "r2 end");

    std::string line;
    const long pages = parsePagesAfterSync(r.runOut, line);
    if (pages < 0) {
        aura_test::fail(__FILE__, __LINE__,
                        "stats_after_sync pages= not found | " + diag(r));
        return;
    }
    // 无 guard 窗口内及时 compact：堆页数不随窗口内分配线性增长（guard 形态曾 1679 页）
    if (pages > 64) {
        aura_test::fail(__FILE__, __LINE__,
                        "expected stats_after_sync pages <= 64 (no-guard timely compact), got " +
                            std::to_string(pages) + " | " + line);
    }
}
