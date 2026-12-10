#pragma once
// ============================================================
// aura_rt/gc/root_frame.h ─ feature-15 S5：帧级根表（Ref 槽）
//
// 语义：一个函数 / 闭包体 / fiber 上下文 = 一个 RootFrame；每槽存「GC 变量地址」
//      （GcObject**）。GC 的 mark 阶段解引用该地址取对象、compact 阶段把
//      forwarding 指针写回该地址 ⇒ 变量访问语法不变（无 .get()）。
//
// 帧登记到 GcHeap 的「全局侵入链」（frameRootsHead_，单链 + mutex）：
//   · 与线程无关 ⇒ 协程跨线程恢复 / fiber 迁移无需 migrate；
//   · 协程挂起不摘链（帧在堆上，槽仍有效）；
//   · 析构（RAII）摘链，与构造线程无关（对齐 bug-72 的 Global 根教训）。
//
// 本文件由 gc.h 末尾 include（此时 GcHeap 已完整定义，与 handles.h 同模式）。
// ============================================================
#include <cstdint>
#include <cstddef>
#include <vector>

namespace aura_rt {

class GcHeap;      // 前向（gc.h 已定义本类时才 include 本文件）
struct GcObject;

class RootFrame {
public:
    // ⚠️ 构造与 add **不加 noexcept**：内部 slots_.reserve / push_back 可能抛
    //    std::bad_alloc；在 noexcept 内抛出 ⇒ std::terminate ⇒ 与「OOM 沿既有
    //    分配失败路径、不引入新 abort」冲突。
    //    析构 / 查询 / clear 仍 noexcept（不分配，RAII 释放绝不可抛）。
    RootFrame();
    ~RootFrame() noexcept;

    RootFrame(const RootFrame&)            = delete;
    RootFrame& operator=(const RootFrame&) = delete;

    // 登记「某变量的地址」，返回槽号（0 起）。越界不会发生（vector 动态）。
    // 返回值可忽略：CodeGen 侧不落槽号变量，清槽由块级 Scope 守卫负责。
    uint32_t add(GcObject** slotAddr);

    // 调试 / 断言用：取槽地址（未登记或已清 = nullptr）
    [[nodiscard]] GcObject** slot(uint32_t idx) const noexcept;

    // 单槽置空（防悬垂地址；GC 遍历跳过空槽）
    void clear(uint32_t idx) noexcept;
    // 区间置空 [begin, end)；end 超界时截断（防御）
    void clearRange(uint32_t begin, uint32_t end) noexcept;

    // ★ 截断到 n 个槽（P0-1）：resize 缩容但保留 capacity、不分配 ⇒ noexcept。
    //   与 clearRange 的区别是**关键**：clearRange 只把槽置空（size 不变）⇒ 循环体
    //   每轮 add 都会让 slots_ 单调增长（百万轮 ≈ 数 MB~数十 MB + 每次 GC 扫历史空槽）。
    //   truncate 让槽位 LIFO 复用：块入口记的 mark 就是「本块之前的槽数」，
    //   出块时缩回 mark ⇒ 同一批栈槽被下一轮迭代复用。
    void truncate(uint32_t n) noexcept;

    [[nodiscard]] uint32_t count() const noexcept { return static_cast<uint32_t>(slots_.size()); }

    // 块级槽区间守卫：构造记 mark = count()，析构**截断回 mark**。
    //   · 任何退出路径（正常结束 / break / continue / return / 内层 catch /
    //     异常展开）都会析构 ⇒ 与 GcRootHandle 的 RAII 注销语义**对齐**
    //     （块尾 clearRange 语句做不到：跳转语句会跳过它）。
    //   · 析构只缩 slots_ 的 size、**不解引用变量** ⇒ 即使变量已先析构也无 UB；
    //     「变量析构 → 守卫析构」窗口内无 GC 安全点（裸指针析构 trivial、
    //     resize 向下不分配、不调用 safepoint）。
    //   · 槽位 LIFO 复用是安全的：生成侧的 add 与块嵌套严格同栈序（内层块先 truncate
    //     到内层 mark，外层再 truncate 到外层 mark），不存在「截断掉还活着的槽」。
    struct Scope {
        explicit Scope(RootFrame& f) noexcept : f_(f), mark_(f.count()) {}
        ~Scope() noexcept { f_.truncate(mark_); }   // ★ 必须 truncate（不是 clearRange）
        Scope(const Scope&)            = delete;
        Scope& operator=(const Scope&) = delete;
    private:
        RootFrame& f_;
        uint32_t   mark_;
    };

private:
    std::vector<GcObject**> slots_;   // 系统堆（operator new），不在 GC 堆
    RootFrame* next_ = nullptr;       // GcHeap::frameRootsHead_ 侵入链
    RootFrame* prev_ = nullptr;
    friend class GcHeap;
};

// ============================================================
// inline 实现（必须在 GcHeap 完整定义之后 —— 本文件由 gc.h 末尾 include）
// ============================================================

inline RootFrame::RootFrame() {
    slots_.reserve(8);                              // 降低扩容次数（非正确性依赖）
    GcHeap::instance().registerFrameRoot(this);
}

inline RootFrame::~RootFrame() noexcept {
    GcHeap::instance().unregisterFrameRoot(this);   // 先摘链，再释放槽
}

inline uint32_t RootFrame::add(GcObject** slotAddr) {
    slots_.push_back(slotAddr);
    return static_cast<uint32_t>(slots_.size() - 1);
}

inline GcObject** RootFrame::slot(uint32_t idx) const noexcept {
    return idx < slots_.size() ? slots_[idx] : nullptr;
}

inline void RootFrame::clear(uint32_t idx) noexcept {
    if (idx < slots_.size()) slots_[idx] = nullptr;
}

inline void RootFrame::clearRange(uint32_t begin, uint32_t end) noexcept {
    if (end > slots_.size()) end = static_cast<uint32_t>(slots_.size());
    for (uint32_t i = begin; i < end; ++i) slots_[i] = nullptr;
}

inline void RootFrame::truncate(uint32_t n) noexcept {
    if (n < slots_.size()) slots_.resize(n);   // 缩容（保留 capacity，不分配 ⇒ noexcept）
}

} // namespace aura_rt
