// ============================================================
// test/framework/fc4_proc.h — FC4-0 xfail 回归网用的子进程运行 helper（header-only）
//
// 用途：把探针源码写盘 → `build/aurac.exe -S` 生成 → g++ 链接
//   `build/runtime/libaura_rt.a` → 运行 exe。
//   **全部走子进程并带超时**（aurac 30s / g++ 120s / 运行 20s，超时强制结束），
//   被探测程序的崩溃（0xC0000005 / abort）或挂死不会带走 aura_tests 进程。
// 仅新增文件，不改动现有 test helper 语义。
// ============================================================
#pragma once

#include "aura_pch.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <thread>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <process.h>
#include <windows.h>
#define FC4_GETPID _getpid
#else
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#define FC4_GETPID getpid
#endif

#ifndef AURA_PROJECT_ROOT
#define AURA_PROJECT_ROOT "."
#endif

namespace aura_test {
namespace fc4 {

struct Fc4ProcResult {
    int64_t exitCode = -1;
    bool timedOut = false;
    bool launched = false;
    std::string output;   // stdout + stderr 合并
};

inline std::string fc4ToSlash(std::string p) {
    for (char& c : p) if (c == '\\') c = '/';
    return p;
}

inline std::string fc4Quote(const std::string& a) {
    std::string r = "\"";
    for (char c : a) {
        if (c == '"') r += "\\\"";
        else r += c;
    }
    r += "\"";
    return r;
}

inline bool fc4ReadFile(const std::filesystem::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

#ifdef _WIN32
inline std::wstring fc4Widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(),
                                      static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// 运行一个命令行并等待最多 timeoutMs；stdout+stderr 合并重定向到 outFile。
// 超时：TerminateProcess 强制结束子进程并置 timedOut（不会挂住测试进程）。
inline Fc4ProcResult runProcess(const std::string& cmdLine, int timeoutMs,
                                const std::filesystem::path& outFile,
                                const std::filesystem::path& workDir = {}) {
    Fc4ProcResult r;
    std::error_code ec;
    std::filesystem::remove(outFile, ec);
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE hOut = CreateFileW(outFile.wstring().c_str(), GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE) return r;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hOut;
    si.hStdError = hOut;
    // 子进程 stdin 不继承父进程（测试运行器下父进程的 STD_INPUT_HANDLE 可能无效/不可继承，
    //   实测会让 ucrt abort()/崩溃子进程挂住直到超时）——接 NUL 设备。被测程序不读 stdin。
    HANDLE hIn = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    si.hStdInput = (hIn == INVALID_HANDLE_VALUE) ? nullptr : hIn;
    PROCESS_INFORMATION pi{};
    std::wstring wcmd = fc4Widen(cmdLine);
    std::wstring wdir = workDir.empty() ? std::wstring() : workDir.wstring();
    const BOOL ok = CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW, nullptr,
                                   wdir.empty() ? nullptr : wdir.c_str(), &si, &pi);
    CloseHandle(hOut);
    if (hIn != INVALID_HANDLE_VALUE) CloseHandle(hIn);
    if (!ok) return r;
    r.launched = true;
    const DWORD wait = WaitForSingleObject(pi.hProcess, static_cast<DWORD>(timeoutMs));
    if (wait == WAIT_TIMEOUT) {
        r.timedOut = true;
        TerminateProcess(pi.hProcess, 1460);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    r.exitCode = static_cast<int64_t>(static_cast<int32_t>(code));
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    fc4ReadFile(outFile, r.output);
    return r;
}
#else
// 运行一个命令行并等待最多 timeoutMs；stdout+stderr 合并重定向到 outFile。
// 超时：SIGKILL 强制结束子进程并置 timedOut（不会挂住测试进程）。
inline Fc4ProcResult runProcess(const std::string& cmdLine, int timeoutMs,
                                const std::filesystem::path& outFile,
                                const std::filesystem::path& workDir = {}) {
    Fc4ProcResult r;
    std::error_code ec;
    std::filesystem::remove(outFile, ec);
    std::string sh = cmdLine;
    if (!workDir.empty())
        sh = "cd " + fc4Quote(fc4ToSlash(workDir.string())) + " && " + sh;
    sh += " > " + fc4Quote(fc4ToSlash(outFile.string())) + " 2>&1";
    const pid_t pid = fork();
    if (pid < 0) return r;
    if (pid == 0) {
        execl("/bin/sh", "sh", "-c", sh.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    r.launched = true;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeoutMs);
    int status = 0;
    for (;;) {
        const pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) break;
        if (w < 0) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            r.timedOut = true;
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (r.timedOut) r.exitCode = -1;
    else if (WIFEXITED(status)) r.exitCode = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) r.exitCode = 128 + WTERMSIG(status);
    fc4ReadFile(outFile, r.output);
    return r;
}
#endif

// ---- 临时目录（temp_directory_path 下带 pid 的目录）与 RAII 清理 ----
// FC4 测试统一复用同一个进程级工作目录（固定名，不再为每个 test 新建带 tag 的目录）：
// 每次 fc4MakeTempDir() 清空并重建该目录；源文件名固定为 main.aura，生成物/可执行文件
// 路径固定，覆盖复用，避免 scripts/_tmp 里留下几十个 aura_fc4_<tag>_<pid> 目录。
inline std::filesystem::path fc4SharedWorkDir() {
    std::error_code ec;
    auto base = std::filesystem::temp_directory_path(ec);
    if (ec || base.empty())
        base = std::filesystem::path(AURA_PROJECT_ROOT) / "scripts" / "_tmp";
    // 线程局部：并行跑 FC4 套件时每个工作线程使用自己的固定目录（pid + thread id）。
    static thread_local const std::filesystem::path dir = [&] {
        const std::string ttag = "_" + std::to_string(
            std::hash<std::thread::id>{}(std::this_thread::get_id()));
        return base / ("aura_fc4_work_" + std::to_string(FC4_GETPID()) + ttag);
    }();
    return dir;
}

inline std::filesystem::path fc4MakeTempDir(const std::string& tag) {
    (void)tag;   // 复用同一目录；tag 仅保留调用兼容性
    const std::filesystem::path dir = fc4SharedWorkDir();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

class Fc4TempDirGuard {
public:
    explicit Fc4TempDirGuard(std::filesystem::path dir) : dir_(std::move(dir)) {}
    ~Fc4TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }
    Fc4TempDirGuard(const Fc4TempDirGuard&) = delete;
    Fc4TempDirGuard& operator=(const Fc4TempDirGuard&) = delete;
    const std::filesystem::path& path() const { return dir_; }
private:
    std::filesystem::path dir_;
};

// ---- 探针编译+运行结果 ----
struct Fc4CompileRun {
    bool genOk = false;        // aurac -S 成功（且未超时）
    bool buildOk = false;      // g++ 编译链接成功（且未超时）
    bool runCompleted = false; // 运行结束（未超时）
    int64_t genRc = -1;
    int64_t buildRc = -1;
    int64_t runRc = -1;
    bool genTimedOut = false;
    bool buildTimedOut = false;
    bool runTimedOut = false;
    std::string genOut;        // aurac 合并输出（诊断/链接错误）
    std::string buildOut;      // g++ 合并输出
    std::string runOut;        // 被测 exe 合并输出
};

// 把探针源码写到 <workDir>/src（extraFiles = 相对路径 → 内容，多文件 imp'ort 依赖用），
// 生成到 <workDir>/gen，依次：aurac -S（30s）→ g++ 链接 libaura_rt.a（120s）
// → 运行 exe（20s）。全部子进程 + 超时，cwd=仓库根（aurac 要求）。
inline Fc4CompileRun fc4CompileAndRun(
    const std::string& mainFile, const std::string& mainSrc,
    const std::vector<std::pair<std::string, std::string>>& extraFiles,
    const std::filesystem::path& workDir) {
    Fc4CompileRun r;
    std::error_code ec;
    const std::filesystem::path srcDir = workDir / "src";
    const std::filesystem::path genDir = workDir / "gen";
    const std::filesystem::path exe = workDir / "prog.exe";
    // 复用目录：先清掉上一次测试残留的源/生成物，避免旧 .cpp/.h 被本次编译捡到。
    std::filesystem::remove_all(srcDir, ec);
    std::filesystem::remove_all(genDir, ec);
    std::filesystem::remove(exe, ec);
    std::filesystem::create_directories(srcDir, ec);
    std::filesystem::create_directories(genDir, ec);
    {
        std::ofstream f(srcDir / mainFile, std::ios::binary | std::ios::trunc);
        f << mainSrc;
    }
    for (const auto& ef : extraFiles) {
        const std::filesystem::path p = srcDir / ef.first;
        if (p.has_parent_path())
            std::filesystem::create_directories(p.parent_path(), ec);
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        f << ef.second;
    }
    const std::string repo = fc4ToSlash(AURA_PROJECT_ROOT);
    const std::string aurac = repo + "/build/aurac.exe";
    const std::string entry = fc4ToSlash((srcDir / mainFile).string());
    const std::string stem = std::filesystem::path(mainFile).stem().string();
    const bool multiFile = !extraFiles.empty();
    std::string genCmd;
    if (multiFile) {
        genCmd = fc4Quote(aurac) + " " + fc4Quote(entry) + " --cpp " +
                 fc4Quote(fc4ToSlash(genDir.string())) + " -S";
    } else {
        // 单文件模式：--cpp 必须指向 .cpp 文件（指目录会报 cannot write）
        genCmd = fc4Quote(aurac) + " " + fc4Quote(entry) + " --cpp " +
                 fc4Quote(fc4ToSlash((genDir / (stem + ".cpp")).string())) + " -S";
    }
    const std::filesystem::path repoDir(repo);
    Fc4ProcResult gr = runProcess(genCmd, 30000, workDir / "gen.out", repoDir);
    r.genRc = gr.exitCode;
    r.genTimedOut = gr.timedOut;
    r.genOut = gr.output;
    r.genOk = gr.launched && !gr.timedOut && gr.exitCode == 0;
    if (!r.genOk) return r;

    std::vector<std::string> cpps;
    if (multiFile) {
        std::filesystem::recursive_directory_iterator it(genDir, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            if (it->is_regular_file() && it->path().extension() == ".cpp")
                cpps.push_back(fc4ToSlash(it->path().string()));
        }
    } else {
        cpps.push_back(fc4ToSlash((genDir / (stem + ".cpp")).string()));
    }
    if (cpps.empty()) return r;

    std::string buildCmd = "g++ -std=gnu++20 -fcoroutines -O0 -w -I " +
                           fc4Quote(fc4ToSlash(genDir.string())) +
                           ::aura_test::auraTestPchInclude() + " -I " +
                           fc4Quote(repo + "/runtime");
    for (const auto& c : cpps) buildCmd += " " + fc4Quote(c);
    buildCmd += " " + fc4Quote(repo + "/build/runtime/libaura_rt.a") + " -o " +
                fc4Quote(fc4ToSlash(exe.string()));
    Fc4ProcResult br = runProcess(buildCmd, 120000, workDir / "build.out", repoDir);
    r.buildRc = br.exitCode;
    r.buildTimedOut = br.timedOut;
    r.buildOut = br.output;
    r.buildOk = br.launched && !br.timedOut && br.exitCode == 0;
    if (!r.buildOk) return r;

    Fc4ProcResult rr = runProcess(fc4Quote(fc4ToSlash(exe.string())), 20000,
                                  workDir / "run.out", repoDir);
    r.runRc = rr.exitCode;
    r.runTimedOut = rr.timedOut;
    r.runOut = rr.output;
    r.runCompleted = rr.launched && !rr.timedOut;
    return r;
}

} // namespace fc4
} // namespace aura_test
