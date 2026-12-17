#pragma once
// ============================================================
// CgTypes.h — feature-24 批 4（plan §5.4 P2-4 / change.md §批 4）
//
// `MetadataSink`/`NullMetadata` 从 `CodeGen.h` **逐字搬迁**到此（保持强类型语义不变）：
// `GenerateOptions::metaCollector` 仍是 `MetadataSink` 类型，不得改成裸指针/nullptr 默认值；
// `CodeGenFrame.NoCollector*` 既有用例继续由 `NullMetadata` 兜底。
//
// 本头可独立编译（只前向声明 `MetaCollector`；调用方需要构造/使用 collector 时自行包含
// `MetaCollect.h` —— `CodeGen.h` 已包含）。
// ============================================================

namespace Aura {

// feature-18 P3：元数据收集器（per-module 本地实例；完整定义见 MetaCollect.h）
class MetaCollector;

// ============================================================
// MetadataSink —— `generate()` 的元数据收集目标
//
// 🔴 **为什么不用裸 `MetaCollector*`**（2026-10-02，主人裁定 + §11.11 的教训）：
//    feature-18 P3 把收集器作为**末位裸指针**加入时，调用点写作 `nullptr` 或干脆省略
//    —— **9 个调用点里 4 个静默漏传**，两种写法**看起来完全一样**：读代码分不出
//    "我是故意不收集" 还是 "我忘了传" ⇒ 配上当时的硬报错 ⇒ **416 个单测转红**。
//    ⇒ 改为**具名、强类型**的表达：**不收集就显式写 `NullMetadata`** ⇒
//      ① **`nullptr` 不再编译**（强制在这一点上表态）；
//      ② 调用点自解释，评审时一眼可辨。
// ============================================================
struct MetadataSink {
    MetaCollector* collector = nullptr;

    /// 「收集到指定 collector」（**非空**引用）
    static MetadataSink collect(MetaCollector& c) noexcept { return MetadataSink{&c}; }

    /// 从**可空**指针构造：`nullptr` ⇒ 等价 `NullMetadata`（不收集）。
    /// ⚠️ 存在的理由（实测教训）：测试里 `collectors[modPath].get()` / `out.meta.get()`
    ///     **可能是 nullptr**（"本模块没有 collector"是合法状态）。若直接写 `*ptr` 会
    ///     **在空的 unique_ptr 上解引用** ⇒ `unique_ptr::operator*` 断言崩溃。
    static MetadataSink of(MetaCollector* c) noexcept { return MetadataSink{c}; }

    /// 语义：本趟**要**收集元数据（发射元数据表）
    explicit operator bool() const noexcept { return collector != nullptr; }
    MetaCollector* operator->() const noexcept { return collector; }
    MetaCollector& operator*()  const noexcept { return *collector; }
};

/// 🔴 **显式「本趟不收集元数据」哨兵** —— `generate()` 末位参数的合法取值之一。
///
/// 语义：**不发射元数据表 ⇒ 不注入帧/行号**（§11.11 的门控），产物等价于 feature-17。
/// 适用：不关心 `Error.stack` 的调用方（如测试框架 `compileSource`、纯前端分析）。
///
/// ⚠️ 传 `nullptr` **不编译** —— 必须写 `NullMetadata`（表态）或 `MetadataSink::collect(c)`。
inline constexpr MetadataSink NullMetadata{};

} // namespace Aura
