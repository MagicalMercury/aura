#pragma once
// ============================================================
// aura_rt/types.h ─ Aura 运行时核心类型系统
//
// 定义所有 GC 托管对象的基础设施和内置类型。
// 编译期（aurac）会为每个用户定义的记录/列表/字符串
// 自动生成对应的 struct 和 TypeDescriptor 实例。
// ============================================================

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>            // std::FILE / stderr（feature-18 P5）：formatError 的 out 参数
#include <type_traits>       // is_pointer_v / void_t / enable_if_t / is_convertible_v
#include <utility>           // declval（GcViewSlot 视图槽 traits）

#include "gc/ptr_layout.h"      // FC4-3 Part B：GcPtrLayout<Error> 特化 / 通用值类型多 GC 偏移
#include "logical_stack.h"      // kThrowSiteUnknown / kThrowSiteNoStack（无重量依赖，安全）

namespace aura_rt {

// ============================================================
// 前向声明
// ============================================================
class GcHeap;            // GC 堆主类（完整定义在 gc.h）
struct TypeDescriptor;
struct GcObject;
struct GcString;
struct Error;
template <typename T> struct Array;

// ============================================================
// 内置值类型（直接映射为 C++ 值类型，不经过 GC）
//
// plan §4.1 类型映射规则：
//   int    → int32_t
//   float  → double
//   bool   → bool
//   None   → NoneType（值类型，非堆分配）
//
// 字符串映射为 GcString*（堆对象指针）
// 列表 [T] 映射为 Array<T>*（堆对象指针）
// 记录 type T = {...} 映射为 struct T : GcObject {...}
// ============================================================

using Int   = int32_t;
using Float = double;
using Bool  = bool;

// ============================================================
// NoneType — None 字面量的值类型
//
// plan §3.3: "None 使用 std::monostate 或自定义 NoneType"
// 它是值语义的，不是堆对象，不参与 GC。
// 配合 std::variant<T, NoneType> 实现 Aura 的 T | None 联合类型。
// ============================================================
struct NoneType {
    constexpr bool operator==(const NoneType&) const { return true; }
    constexpr bool operator!=(const NoneType&) const { return false; }
};
inline constexpr NoneType None{};

// 检测 T 是否为接口视图（含 GcObject* self 字段的值类型视图，如 Stringer / Iterator<T>）
// 原定义于 builtin/variant.h（P2b：Variant 变体为接口视图时，storage_ 起始 + 视图内
// self 子偏移 = 有效 GC 指针）；#7 上移到 types.h 供 ArrayChunk<T>::desc()（array.tcc）
// 复用——视图元素列表的 GC 追踪需要编译期检测 T 内含 self 子字段。
template <typename T, typename = void>
struct is_iface_view : std::false_type {};
template <typename T>
struct is_iface_view<T, std::void_t<
    decltype(std::declval<T&>().self),
    std::enable_if_t<std::is_convertible_v<
        decltype(std::declval<T&>().self), GcObject*>>
>> : std::true_type {};
template <typename T>
inline constexpr bool is_iface_view_v = is_iface_view<T>::value;

// ============================================================
// TypeDescriptor — GC 类型描述符
//
// plan §3.3: "TypeDescriptor 包含对象大小、指针字段偏移数组。
//             编译器为每个静态已知的堆类型生成一个 static const 实例。"
// plan §4.2: 示例 —
//   const TypeDescriptor User::_desc = {
//       sizeof(User), 1, { offsetof(User, name) }
//   };
//
// GC 扫描时，从对象基址出发，根据 ptrFieldOffsets 找到所有
// 指向其他 GC 对象的指针字段，递归标记。
//
// arrayPtrFields — 数组指针字段（如 Array<GcString*>::elements）。
// 每个数组指针字段描述一个指针字段，该字段指向一块 GC 指针数组，
// 数组长度由 lengthOffset 指定的字段给出。
// ============================================================

// 内联数组字段描述符（如 ArrayChunk<GcString*> 的数据区在 this + 1 处）
// 当 chunk 的 T 是指针类型时，data() 区域包含 GC 需要扫描的指针。
// #7 扩展：除指针数组（isPtrArray=true，元素本身就是 GC 指针）外，还支持
// 接口视图元素（isPtrArray=false，元素是 { 方法Fn..., GcObject* self } 值视图）——
// 元素内 self 子偏移经 elemGCOffset 注册，GC 按 base+offset+j*elemStride+elemGCOffset
// 扫描/重写 self（与 Optional/Variant 的 value_+self 复合子偏移同模式）。
struct InlineArrayField {
    uint32_t offset{};        // 数据区起始偏移（相对于对象基址）
    uint32_t lengthOffset{};  // 长度字段偏移（GC 读取它知道数组有多少有效元素）
    bool   isPtrArray{};      // 元素是否是指针（int 不用扫，GcString* 要扫）
    uint32_t elemStride{};    // 元素步长（字节）：指针数组=sizeof(void*)，视图=sizeof(T)
    int32_t  elemGCOffset{};  // 元素内 GC 子偏移；-1=元素本身就是指针（isPtrArray 快路径），
                            //   >=0=元素内 self 子偏移（接口视图，如 offsetof(T, self)）
    // feature-21 P8（D13）：元素是 `reflect::Any` 时的 kind-aware 扫描参数。
    //   >=0 ⇒ 该数组按 Any 元素处理：kind 字段在 elemAnyKindOffset、v.p 在
    //   elemAnyPtrOffset；扫描时 kind==Ptr 才取 v.p，其余跳过（int/float 位模式不是指针）。
    //   elemGCOffset 必须保持 -1（Any 槽不进普通子偏移路径，否则又变无条件解引用）。
    int32_t  elemAnyKindOffset = -1;
    int32_t  elemAnyPtrOffset  = -1;
};                          // 28B（原 20B + 两个 Any 布局字段）

// FC4-3 Part B：值类型内含多个 GC 指针（GcPtrLayout<T>::count>1）时构造
//   InlineArrayField 表——每个 GC 子偏移一条（同一 base/length/stride，仅 elemGCOffset 不同）。
//   GC 扫描/compact 对每条独立处理（mark_sweep/parallel_mark/compact 的 inlineArrayField
//   循环天然支持多条）。供 ArrayChunk<T> / ChannelBuf<T> 的 desc 同源复用。
template <typename Chunk, size_t N>
constexpr std::array<InlineArrayField, N> makeValueGcInlineFields(
    uint32_t lengthOffset, uint32_t elemStride, const size_t* gcOffsets) {
    std::array<InlineArrayField, N> out{};
    for (size_t i = 0; i < N; ++i) {
        out[i].offset = sizeof(Chunk);
        out[i].lengthOffset = lengthOffset;
        out[i].isPtrArray = false;
        out[i].elemStride = elemStride;
        out[i].elemGCOffset = static_cast<int32_t>(gcOffsets[i]);
    }
    return out;
}

// 值类型内含多个 GC 指针的「容器内偏移」表（Optional<T> 用：value_ 起始 + 每个子偏移）。
template <size_t N>
constexpr std::array<size_t, N> makeValueGcOffsets(size_t baseOffset, const size_t* gcOffsets) {
    std::array<size_t, N> out{};
    for (size_t i = 0; i < N; ++i) out[i] = baseOffset + gcOffsets[i];
    return out;
}

struct TypeDescriptor {
    uint32_t        size{};               // 对象总大小（字节），含内联数据（对象 ≤4GB）
    uint32_t        ptrFieldCount{};      // 普通指针字段数量
    const size_t* ptrFieldOffsets{};      // 普通指针字段偏移数组

    // feature-21 P8（D13）：Any 槽表 —— 指向 `reflect::Any` 对象**起始**的偏移数组。
    // 扫描/重写时按 `((Any*)(base+off))->kind` 判断：kind==Ptr ⇒ 处理 v.p；其余跳过
    // （I64/F64/Nonev 的 8 字节不是指针，绝不入队/解引用）。
    // ⚠️ 同一个 Any 槽**不得**再出现在 ptrFieldOffsets（否则又变无条件解引用 ⇒ 崩溃）。
    // ⚠️ 位置在 ptrFieldOffsets 之后（D13 契约）；生成代码的 3 元素聚合初始化省略尾字段
    //    ⇒ 默认 0/nullptr；runtime 内的 5/6/7 元素初始化已同批补齐。
    uint32_t        anySlotCount = 0;
    const size_t*   anySlotOffsets = nullptr;

    // 内联数组字段 — 用于 ArrayChunk 等将数据紧跟在对象体之后的类型
    uint32_t              inlineArrayFieldCount = 0;
    const InlineArrayField* inlineArrayFields = nullptr;

    // Finalizer：对象被 GC 回收前调用（nullptr 表示无 finalizer）
    void (*finalizer)(GcObject* self) = nullptr;

    // P2b：动态 desc 钩子。对象扫描时先调 dynamicDesc(obj) 取真实 desc
    // （如 Variant<T...> 按运行时 index_ 返回 per-变体 desc），nullptr = 静态 desc。
    const TypeDescriptor* (*dynamicDesc)(GcObject* self) = nullptr;
};                          // 48B → 48B（P2a 压缩 40B + P2b 钩子 8B，净持平）

// ============================================================
// GcObject — 所有 GC 托管堆对象的基类
//
// plan §3.3: "所有记录、字符串、列表、闭包、协程帧继承自 GcObject，
//             内含指向 TypeDescriptor 的指针。"
// plan §4.10: "协程帧由 gc_alloc 分配，故本身即为 GC 对象。"
//
// GC 运行时通过 desc 指针获取对象类型元数据，从而精确扫描指针字段。
// marked 用于标记-清除算法的遍历阶段。
// next 用于空闲链表或标记队列（由 gc.h 实现细节决定）。
// ============================================================
struct GcObject {
    const TypeDescriptor* desc = nullptr;  // 8  offset 0
    uint32_t allocSize_ = 0;               // 4  offset 8
    std::atomic<uint8_t> mark_flags_{0};   // 1  offset 12  bit0=marked（并行标记 CAS）
    uint8_t  flags_ = 0;                   // 1  offset 13  generation/finalized/age/forwarded
    // padding: 2 bytes                    //    offset 14-15
    // 总计 16 字节（与拆分前一致）

    ~GcObject() = default;  // 非虚：GC 不通过基类 delete，finalizer 走 desc->finalizer

    // atomic 成员使默认拷贝被删除（Error 的 throw 拷贝需要）；
    // 值语义拷贝：mark_flags_ 按值 load/store（GC 对象拷贝发生在 STW/构造期，无并发）
    GcObject(const GcObject& o)
        : desc(o.desc), allocSize_(o.allocSize_),
          mark_flags_(o.mark_flags_.load(std::memory_order_relaxed)), flags_(o.flags_) {}
    GcObject& operator=(const GcObject& o) {
        desc = o.desc;
        allocSize_ = o.allocSize_;
        mark_flags_.store(o.mark_flags_.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
        flags_ = o.flags_;
        return *this;
    }
    GcObject() = default;

    // ---- marked (bit 0, 原子字节) ----
    [[nodiscard]] bool marked() const {
        return (mark_flags_.load(std::memory_order_acquire) & kMarkedBit) != 0;
    }
    void setMarked(const bool v) {
        mark_flags_.store(v ? kMarkedBit : 0, std::memory_order_release);
    }
    // 并行标记：未标记→标记，返回是否由本线程完成置位（false=已被其他线程标记）
    bool tryMark() {
        uint8_t expected = 0;
        return mark_flags_.compare_exchange_strong(expected, kMarkedBit,
                                                   std::memory_order_acq_rel);
    }

    // ---- generation (bit 1) ----
    [[nodiscard]] uint8_t generation() const  { return (flags_ & kGenMask) >> kGenShift; }
    void setGeneration(const uint8_t g) { flags_ = (flags_ & ~kGenMask) | ((g << kGenShift) & kGenMask); }

    // ---- finalized (bit 2) ----
    [[nodiscard]] bool finalized() const      { return flags_ & kFinalizedBit; }
    void setFinalized(const bool v)   { flags_ = (flags_ & ~kFinalizedBit) | (v ? kFinalizedBit : 0); }

    // ---- age (bit 3-6, max 15) ----
    [[nodiscard]] uint8_t age() const         { return (flags_ & kAgeMask) >> kAgeShift; }
    void incAge()              { flags_ += (1 << kAgeShift); }

    // ---- forwarded (bit 7) ----
    [[nodiscard]] bool forwarded() const          { return flags_ & kForwardedBit; }
    void setForwarded(const bool v)       { flags_ = (flags_ & ~kForwardedBit) | (v ? kForwardedBit : 0); }
    [[nodiscard]] GcObject* forwardingPtr() const {
        return reinterpret_cast<GcObject*>(const_cast<TypeDescriptor*>(desc));
    }
    void setForwardingPtr(const GcObject* newAddr) {
        desc = reinterpret_cast<const TypeDescriptor*>(newAddr);
        setForwarded(true);
    }

    // ---- allocSize ----
    [[nodiscard]] size_t allocSize() const   { return allocSize_; }
    void  setAllocSize(const size_t s) { allocSize_ = static_cast<uint32_t>(s); }

private:
    static constexpr uint8_t kMarkedBit    = 0x01;  // mark_flags_ bit 0
    static constexpr uint8_t kGenMask      = 0x02;  // bit 1
    static constexpr uint8_t kGenShift     = 1;
    static constexpr uint8_t kFinalizedBit = 0x04;  // bit 2
    static constexpr uint8_t kAgeMask      = 0x78;  // bit 3-6 (max 15)
    static constexpr uint8_t kAgeShift     = 3;
    static constexpr uint8_t kForwardedBit = 0x80;  // bit 7
};
// 防布局回归断言（16 字节不变：desc 8B + allocSize 4B + mark_flags 1B + flags 1B + pad 2B）
static_assert(sizeof(GcObject) == 16, "GcObject layout changed");

// ============================================================
// GcViewSlot — 视图值槽判定 traits（feature-07 Step 2）
//
// 捕获槽进 desc 有效指针字段的三态判据：
//   - GC 指针槽：std::is_convertible_v<VT, GcObject*>          → 计入，偏移取槽偏移
//   - 视图值槽：!is_convertible_v && GcViewSlot<VT>::value     → 计入，偏移取槽偏移 + sizeof(void*)
//               （接口/迭代器视图值 {fnPtr, self}，self 裸指针须由 GC 追踪/重写）
//   - 普通值槽：两者皆 false                                   → 不计入
//
// ⚠️ 必须用 void_t SFINAE 形态（审查 P1 实测，scripts/probe_f07_viewslot_decltype.cpp）：
//   裸 `decltype(VT{}.self)` 对值槽（int32_t/double）**不在 SFINAE 立即上下文**，是硬
//    编译错误而非替换失败；本 traits 对无 self 成员的类型安全落入 false 特化。
//   G2：判据含类型可转换性（非仅成员存在性）——"含 self 但 self 非 GcObject*"的类型
//    （如 self 为指针的普通结构）安全返回 false。
// ============================================================
template <typename T, typename = void>
struct GcViewSlot : std::false_type {};
template <typename T>
struct GcViewSlot<T, std::void_t<decltype(std::declval<T&>().self)>>
    : std::is_convertible<decltype(std::declval<T&>().self), GcObject*> {};

// ============================================================
// GcString — 前向声明，完整定义见 builtin/string.h
// ============================================================
struct GcString; // 前向声明，Error 等类型中的 GcString* 指针需此声明

// ============================================================
// Error — 内置错误对象
//
// plan §4.6 示例:
//   throw aura_rt::Error{
//       aura_rt::make_string("parse_error"),
//       aura_rt::make_string("empty json")
//   };
//
// Aura 语言层面 throw 接收任意记录，但在运行时统一转换为 Error 对象。
// kind   — 错误分类标记（如 "io_error", "parse_error"）
// message — 人类可读的错误描述
// extra  — 保留给用户自定义字段（如 path = "/tmp/x"），
//          初版暂为 nullptr，后续可替换为 GcObject* 指向的记录。
// ============================================================
struct Error : GcObject {
    GcString* kind    = nullptr;
    GcString* message = nullptr;
    GcObject* extra   = nullptr;  // 自定义附加字段（预留）

    // ── feature-18 新增 ─────────────────────────────────────
    GcString* file    = nullptr;  // 抛出点源文件（编译期字面量，可为 nullptr）
    int32_t   line    = 0;        // 抛出点行号（0 = 不可用）
    Array<uint64_t>* stack = nullptr;  // 逻辑栈快照（**紧凑帧**：(symbolIdx<<32)|line）
                                       //   nullptr = 无栈（档位 off / 热路径降级 / 空栈）
    // ────────────────────────────────────────────────────────

    // ── bug-189（外审 K）新增 ───────────────────────────────
    // README §10.1 把 `path` 列为内置字段（`throw { path = "/tmp/x" }`），但此前
    // struct 里根本没有它 ⇒ `e.path` 能过 Sema（ErrorSemType 是万能类型、不校验字段）、
    // 卡在 g++：`'struct aura_rt::Error' has no member named 'path'`。
    // ⚠️ **必须放在末尾**：`types.h` 紧随本 struct 有 4 条布局护栏断言
    //    （kind==16 / file==40 / line==48 / stack==56）。插在 message 之后会把
    //    extra/file/line/stack 整体后移 8B ⇒ 四条断言全红。放末尾 ⇒ 既有断言零改动，
    //    只新增一条 path==64（见下方 static_assert）。
    // ⚠️ 它是 GcString* ⇒ **必须**进 `Error::_desc` 的 GC 扫描面（types.cpp 的
    //    `_errorPtrFields`），否则 GC 会把这个字符串回收掉（UAF 级别）。
    GcString* path    = nullptr;  // 抛出点路径（可选，nullptr = 未提供）
    // ────────────────────────────────────────────────────────

    static const TypeDescriptor _desc;

    // 便捷构造（**既有 2 参调用零改动**：新增参数全带默认值）
    //   throwSite：热路径降级标识（kThrowSiteUnknown = 不参与降级；kThrowSiteNoStack = 永不解构）
    //   path（bug-189）：抛出点路径，**第 7 个参数、末尾 + 默认值** ⇒ 既有 2 参 / 6 参
    //     调用点零改动（CodeGen 只在 `throw { .. path = .. }` 时才追加第 7 实参）。
    //   ⚠️ 定义在 types.cpp（构造体内会采集逻辑栈）
    Error(GcString* k, GcString* m, GcObject* e = nullptr,
          GcString* f = nullptr, int32_t l = 0,
          uint32_t throwSite = kThrowSiteUnknown,
          GcString* p = nullptr);
    Error() = default;

    ~Error() = default;
};

// 布局护栏（紧随 struct 之后，对齐 GcObject 的静态断言做法）
// ⚠️ Error 继承多态基类 GcObject ⇒ 非标准布局 ⇒ 每条 offsetof 触发 -Winvalid-offsetof；
//    此处**局部**抑制（仅包裹本 4 条断言），不改断言内容。
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
static_assert(offsetof(Error, kind)  == 16, "Error.kind must stay at offset 16");
static_assert(offsetof(Error, file)  == 40, "Error.file must stay at offset 40");
static_assert(offsetof(Error, line)  == 48, "Error.line must stay at offset 48");
static_assert(offsetof(Error, stack) == 56, "Error.stack must stay at offset 56");
// bug-189：path 加在**末尾** ⇒ 上面四条既有断言零改动；本条锁住「追加而非插入」这个
//   决定（若有人把 path 挪到 message 之后，这里立刻红，而不是等 4 条断言一起红）。
static_assert(offsetof(Error, path)  == 64, "Error.path must stay at offset 64 (append-only)");
#pragma GCC diagnostic pop

// FC4-3 Part B：Error 含 6 个 GC 指针字段（kind/message/extra/file/stack/path）的
//   GcPtrLayout 特化（此前 Error 无布局 trait ⇒ 作为值类型形参/容器元素时不被通用根
//   或 desc 多偏移扫描覆盖）。必须放在 Error 完整定义之后；特化在实例化点可见即可。
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
template <>
struct GcPtrLayout<Error> {
    static constexpr size_t kOff[6] = {
        offsetof(Error, kind), offsetof(Error, message), offsetof(Error, extra),
        offsetof(Error, file), offsetof(Error, stack), offsetof(Error, path)
    };
    static constexpr size_t count = 6;
    static constexpr const size_t* offsets() { return kOff; }
};
#pragma GCC diagnostic pop

// ============================================================
// feature-18 P5：诊断输出（Unhandled error 首行 + 逻辑栈帧）
//
//   formatError(e, out)      = 首行 `Unhandled error: [kind] msg` + 逐帧逻辑栈
//   formatErrorStack(e, out) = **只打逻辑栈帧**（供 sync 的 `additional sync error` 补栈复用）
//
// 形态权威：plan §4.6（首行逐字符向后兼容现输出）；折叠 / 深度上限见 plan §4.3 规则 3/4：
//   · 每帧 `  at <name> (<file>:<line>)`；`file == nullptr` ⇒ `  at <name>:<line>`
//   · 连续同 `(symbolIdx,line)` 折叠但保留计数 ⇒ 帧尾追加 `(xN)`
//   · 深度 > `kMaxStackFrames`(32) ⇒ 只保留**最内 32 帧** + `省略最外 N 帧`（⚠️ 不是 64）
//   · `stack == nullptr` / 档位 off / 空栈 ⇒ **只打首行**（向后兼容现输出）
//   · `symbolIdx` 越界 / 表空 / 占位帧（name==nullptr）⇒ 退化为 `  at <unknown:idx>`，绝不读越界
//
// ⚠️ 二者均 **nothrow 友好**：它们位于 `std::exit(1)` 前的**未捕获路径**上，诊断自身
//    绝不允许抛出（容量 / 空指针 / 查表失败一律退化，且**禁用 abort** —— 项目既有裁定）。
// ⚠️ 故采用**直接写 `FILE*`**（而非返回 `GcString*`）：致命路径上 EventLoop 已停、
//    GC 不得被请求分配；直写零 GC 交互、零根化需求。理由与替代方案见
//    `scripts/f18_p5_impl_report.md` §2。
// ============================================================
void formatError(const Error& e, std::FILE* out = stderr) noexcept;
void formatErrorStack(const Error& e, std::FILE* out = stderr) noexcept;


} // namespace aura_rt
