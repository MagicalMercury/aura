// ============================================================
// aura_rt/builtin/io.cpp ─ Io 能力对象实现
// ============================================================

#include "io.h"
#include "array.h"
#include "../gc.h"
#include "string.h"
#include "../coro_snapshot.h"   // feature-18 P4b-2（B4）：FutureAwaiter 挂起点快照

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#ifdef _WIN32
#include "../win_iocp.h"
#endif
#include "../event_loop.h"   // 5.0：非 Windows 分支的 readln FutureAwaiter 也用 EventLoop
#include <future>

namespace aura_rt {

// 终端输出锁：多线程 println/println_sync 并发时保证整行原子输出
namespace {
    std::mutex g_coutM;
}

// ============================================================
// 终端 I/O
// ============================================================

task<void> Io::println(GcString* value) const {
    std::lock_guard<std::mutex> lk(g_coutM);
    if (value && value->data()) {
        std::cout << std::string_view(value->data(), value->length) << '\n';
    } else {
        std::cout << '\n';
    }
    co_return;
}

void Io::println_sync(GcString* value) const {
    std::lock_guard<std::mutex> lk(g_coutM);
    if (value && value->data()) {
        std::cout << std::string_view(value->data(), value->length) << '\n';
    } else {
        std::cout << '\n';
    }
}

task<GcString*> Io::readln() {
    // 控制台不支持 OVERLAPPED，用独立线程 + FutureAwaiter 避免阻塞事件循环
    auto promise = std::make_shared<std::promise<GcString*>>();
    auto future  = promise->get_future();

    std::thread([promise = std::move(promise)]() {
        std::string line;
        if (!std::getline(std::cin, line)) {
            try {
                throw Error(make_string("io_error"),
                            make_string("failed to read from stdin"));
            } catch (...) {
                promise->set_exception(std::current_exception());
                return;
            }
        }
        promise->set_value(make_string(line));
    }).detach();

    struct FutureAwaiter {
        std::shared_ptr<std::promise<GcString*>> promise;
        std::future<GcString*> future;

        bool await_ready() const noexcept {
            return future.wait_for(std::chrono::seconds(0))
                   == std::future_status::ready;
        }
        void await_suspend(std::coroutine_handle<> cont) {
            // feature-18 C-1：std::thread 构造可能抛（资源不足）⇒ 必须**先**建线程成功，
            // 再让线程内部 schedule；构造失败时本函数直接抛出（尚未排程 ⇒ 安全）。
            //
            // 批 18：非 IOCP 事件循环的等待条件是「有就绪 || 停止 || **pending == 0**」——
            //   若本 awaiter 不登记在途，条件里 `pending_count_ == 0` 立刻成立 ⇒ 循环照旧
            //   退出 ⇒ `io.readln` 仍然撞 bug-144 的 FATAL。⇒ 必须 inc/decPending。
            //   🔴 计数纪律（红线 #3「不留脏计数」）：`incPending()` 先行、`std::thread`
            //     构造失败必须**回滚**。脏计数会让等待条件永远不满足（`pending != 0` 且
            //     无就绪）⇒ 永久挂住 = 死锁，比崩溃更难查。
            //   ⚠️ 回滚路径中尚未 `schedule` ⇒ 抛出安全（C-1 讲的是「已排程恢复者之后不得再抛」）。
            auto& loop = EventLoop::instance();
            loop.incPending();
            std::thread th;
            try {
                th = std::thread([this, cont]() mutable {
                    try { future.wait(); } catch (...) {}
                    auto& lp = EventLoop::instance();
                    lp.schedule(cont);    // ① **先**让「有就绪协程」这个条件成立
                    lp.decPending();      // ② **再**减计数：顺序反了会出现「既无就绪、pending 又为 0」
                                          //    的瞬时窗口 ⇒ 等待谓词误判「没人能推进」而提前退出
                });
            } catch (...) {
                loop.decPending();        // 回滚：绝不留下脏计数
                throw;                    // 尚未排程 ⇒ 抛出不违反 C-1
            }
            // 到此处线程已建成并会负责 schedule ⇒ 之后的 detach 不抛
            th.detach();
            // 🔴 feature-18 P4b-2（B4 / §3.3.3 挂起面）：本协程即将挂起 ⇒ 快照。
            //   · 位置在「可能抛出」之后（C-1）：抛出路径从未挂起 ⇒ 不留陈旧 entry。
            //   · 键 = 挂起方句柄地址（恢复走 `schedule` → `processReady` 的
            //     `resumeWithRestore(h)`，同键）。
            //   · 本 awaiter 不在 change.md §3.3.3 的**枚举清单**内，但属该条
            //     「各内建 awaiter」的**语义**范围 ⇒ 按语义补插（见报告 §8 偏差 1）。
            //   · C-2/R4：nothrow（纯 memcpy + 表写入，失败即放弃）。
            snapshotStack(cont.address());
        }
        GcString* await_resume() { return future.get(); }
    };

    co_return co_await FutureAwaiter{std::move(promise), std::move(future)};
}

GcString* Io::readln_sync() {
    std::string line;
    if (!std::getline(std::cin, line)) {
        throw Error(make_string("io_error"),
                    make_string("failed to read from stdin"));
    }
    return make_string(line);
}

// ============================================================
// 文件 I/O
// ============================================================

task<GcString*> Io::read_file(Path path) {
#ifdef _WIN32
    // ── IOCP 真异步路径 ──
    HANDLE hFile = CreateFileW(path.native().c_str(),
                               GENERIC_READ, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        throw Error(make_string("io_error"),
                    make_string("cannot open file: " + path.native().string()));
        co_return nullptr;
    }

    IoCompletionPort::instance().associate(hFile, 0);

    LARGE_INTEGER fileSize;
    if (!GetFileSizeEx(hFile, &fileSize)) {
        CloseHandle(hFile);
        throw Error(make_string("io_error"), make_string("cannot get file size"));
        co_return nullptr;
    }

    size_t totalSize = static_cast<size_t>(fileSize.QuadPart);
    if (totalSize == 0) {
        CloseHandle(hFile);
        co_return GcString::empty();
    }

    // 分配 GC 字符串（未初始化容量，ReadFile 填充）
    // bug-205（批 G）：挂起窗口的 GC 安全（修前并发 gc_force 实测 0xC0000005）：
    //   ① `result` 是手写协程帧成员（C++ 堆），不在 RootFrame 根表 ⇒ 挂起期间 major GC
    //      可回收/搬运它 ⇒ 回来写 result->length / 读数据即 UAF。改 `GcRootHandle`
    //      （Global：跨线程/跨挂起均安全）根住，后续一律经 `.get()` 取最新地址。
    //   ② `IoAwaitable` 不再存 `result->data()`（GC 对象内部指针）；它只持有 GcString*，
    //      发起 ReadFile 时现取 data()。
    //   ③ 另加 `GcCompactSuspendGuard` 跨整个挂起窗口：禁 compact ⇒ 内核拿到的 buffer
    //      地址在 ReadFile 完成前不变（mark-sweep 照常运行，result 有根不会被回收）。
    GcString* resultRaw = GcString::make_with_capacity(totalSize, totalSize);
    GcRootHandle<GcString*> result(resultRaw, GcRootScope::Global);
    GcCompactSuspendGuard keepIoBufferStable;

    EventLoop::instance().incPending();
    DWORD bytesRead = co_await IoAwaitable{hFile, result.get(),
                                            static_cast<DWORD>(totalSize)};

    result.get()->length = static_cast<int32_t>(bytesRead);
    result.get()->data()[bytesRead] = '\0';
    CloseHandle(hFile);
    co_return result.get();
#else
    // ── 非 Windows 阻塞回退 ──
    std::ifstream file(path.native(), std::ios::binary);
    if (!file.is_open()) {
        throw Error(make_string("io_error"),
                    make_string("cannot open file: " + path.native().string()));
        co_return nullptr;
    }
    std::ostringstream oss;
    oss << file.rdbuf();
    file.close();
    co_return make_string(oss.str());
#endif
}

GcString* Io::read_file_sync(const Path& path) {
    std::ifstream file(path.native(), std::ios::binary);
    if (!file.is_open()) {
        throw Error(make_string("io_error"),
                    make_string("cannot open file: " + path.native().string()));
    }
    std::ostringstream oss;
    oss << file.rdbuf();
    file.close();
    return make_string(oss.str());
}

task<void> Io::write_file(Path path, GcString* content) {
    std::ofstream file(path.native(), std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
        throw Error(make_string("io_error"),
                    make_string("cannot write file: " + path.native().string()));
        co_return;
    }
    file.write(content->data(), static_cast<std::streamsize>(content->len()));
    if (!file) {
        throw Error(make_string("io_error"),
                    make_string("write failed: " + path.native().string()));
    }
    file.close();
    co_return;
}

void Io::write_file_sync(const Path& path, GcString* content) {
    std::ofstream file(path.native(), std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
        throw Error(make_string("io_error"),
                    make_string("cannot write file: " + path.native().string()));
    }
    file.write(content->data(), static_cast<std::streamsize>(content->len()));
    if (!file) {
        throw Error(make_string("io_error"),
                    make_string("write failed: " + path.native().string()));
    }
    file.close();
}

bool Io::file_exists(const Path& path) const {
    return std::filesystem::exists(path.native());
}

// ============================================================
// 目录操作
// ============================================================

task<void> Io::mkdir(Path path) {
    std::error_code ec;
    std::filesystem::create_directories(path.native(), ec);
    if (ec) {
        throw Error(make_string("io_error"),
                    make_string("cannot create directory: " + path.native().string() + " - " + ec.message()));
    }
    co_return;
}

void Io::mkdir_sync(const Path& path) {
    std::error_code ec;
    std::filesystem::create_directories(path.native(), ec);
    if (ec) {
        throw Error(make_string("io_error"),
                    make_string("cannot create directory: " + path.native().string() + " - " + ec.message()));
    }
}

task<void> Io::remove(Path path) {
    std::error_code ec;
    if (std::filesystem::is_directory(path.native())) {
        std::filesystem::remove(path.native(), ec);
    } else {
        std::filesystem::remove(path.native(), ec);
    }
    if (ec) {
        throw Error(make_string("io_error"),
                    make_string("cannot remove: " + path.native().string() + " - " + ec.message()));
    }
    co_return;
}

void Io::remove_sync(const Path& path) {
    std::error_code ec;
    if (std::filesystem::is_directory(path.native())) {
        std::filesystem::remove(path.native(), ec);
    } else {
        std::filesystem::remove(path.native(), ec);
    }
    if (ec) {
        throw Error(make_string("io_error"),
                    make_string("cannot remove: " + path.native().string() + " - " + ec.message()));
    }
}

task<Array<Path>*> Io::list_dir(Path path) {
    std::error_code ec;
    std::vector<Path> entries;
    for (auto& entry : std::filesystem::directory_iterator(path.native(), ec)) {
        if (ec) {
            throw Error(make_string("io_error"),
                        make_string("cannot list directory: " + path.native().string() + " - " + ec.message()));
            co_return nullptr;
        }
        entries.push_back(Path(entry.path()));
    }

    // 构造 Array<Path>，统一走 GC 分配
    auto* arr = Array<Path>::make(0);
    for (auto& entry : entries) {
        arr->append(entry);
    }
    co_return arr;
}

Array<Path>* Io::list_dir_sync(const Path& path) {
    std::error_code ec;
    std::vector<Path> entries;
    for (auto& entry : std::filesystem::directory_iterator(path.native(), ec)) {
        if (ec) {
            throw Error(make_string("io_error"),
                        make_string("cannot list directory: " + path.native().string() + " - " + ec.message()));
        }
        entries.push_back(Path(entry.path()));
    }
    auto* arr = Array<Path>::make(0);
    for (auto& entry : entries) {
        arr->append(entry);
    }
    return arr;
}

} // namespace aura_rt
