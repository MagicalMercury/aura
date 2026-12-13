#pragma once
// ============================================================
// aura_rt/builtin/string.h ─ GcString 完整定义 + 扩展 API
//
// GcString 定义、工厂方法、拼接（concat 函数族，不依赖 C++ operator+）、
// ToString 接口——实现该接口的类型可直接与 GcString 拼接。
//
// 原 types.h 中的 GcString 已全部迁移至此。
// ============================================================

#include "../types.h"
#include <string>
#include <string_view>
#include <concepts>

namespace aura_rt {

// 前向声明（GcRopeNode 需在 GcString 中引用）
struct GcRopeNode;

// ============================================================
// GcString — 堆分配字符串
//
// data 紧跟在对象体之后（this + 1），一次 GC 分配包含字符串对象和字符缓冲区。
// ============================================================
struct GcString : GcObject {
    int32_t length = 0;
    union {
        int32_t capacity = 0;                     //   Flat 模式
        int32_t offset;                           //   Slice 模式
    } u;
    GcString* parent = nullptr;                   // Slice 模式标记 / Rope 模式不用

    static const TypeDescriptor _desc;

    // 核心工厂
    static GcString* make(const char* s);
    static GcString* make(const char* s, size_t len);
    static GcString* make(const std::string& s);
    static GcString* make_with_capacity(size_t len, size_t cap);

    // 扩展工厂
    static GcString* from(const char* s);
    static GcString* from(const char* s, size_t len);
    static GcString* from(const std::string& s);
    static GcString* from(int32_t val);
    static GcString* from(int64_t val);
    static GcString* from(double val);
    static GcString* from(bool val);
    // 字符串本身作为参数：直接返回（避免 GcString* 隐式匹配 from(bool) 输出 "true"）
    static GcString* from(GcString* s) { return s; }
    static GcString* empty();

    GcString* concat(const GcString& other) const;  // 三层防护 自动切换 Flat/Rope
    GcString* append(const GcString* other);
    GcString* append(const char* s);
    GcString* append(const char* s, size_t len);
    GcString* append(int32_t val);
    GcString* append(double val);
    GcString* append(bool val);
    GcString* slice(int32_t start, int32_t len) const;

    // ---- 类型判断（用 desc 指针，不增加字段）----
    bool isRope() const;
    bool isSlice() const { return !isRope() && parent != nullptr; }
    bool isFlat() const  { return !isRope() && parent == nullptr; }

    // ---- 数据访问 ----
    char* raw_data()             { return reinterpret_cast<char*>(this + 1); }
    const char* raw_data() const { return reinterpret_cast<const char*>(this + 1); }
    char* data();              // Flat/Slice/Rope 自动处理
    const char* data() const;

    std::string_view view() const { return {data(), static_cast<size_t>(length)}; }

    bool operator==(const GcString& rhs) const { return view() == rhs.view(); }
    bool operator!=(const GcString& rhs) const { return view() != rhs.view(); }

    // ---- 辅助 ----
    int32_t len() const { return length; }
    int32_t capacity() const { return isSlice() ? 0 : u.capacity; }
    int32_t ropeDepth() const;
    GcString* ensure_flat() const;

    ~GcString() = default;
};

// ============================================================
// utf8CodepointLen — for-in 字符串遍历的 UTF-8 码点长度判定
//
// bug-163（2026-12-13，外审 BUG-E）：`READMEs/08-control-flow.md` §8.2 承诺
//   「for-in — 字符串遍历（字符级）」，但 CodeGen 把 string 当容器发 `for (auto ch : *s.get())`
//   ⇒ `'begin' was not declared`（GcString 没有 begin/end）。
// 口径（Lead 裁定）：按 **UTF-8 码点**遍历，`ch` 是 `string`（每个码点的 UTF-8 子串）：
//   `"你好"` ⇒ 2 次（不是 6 次），`"Aura"` ⇒ 4 次。
// ❌ 不提供 begin/end 让 range-for 按字节跑——那与「字符级」语义不符。
//
// 返回自 p 起一个码点占用的字节数（1..4）。只读首字节、不校验合法性（Aura 字符串
// 按字节口径存 UTF-8，输入不做校验）；avail 不足以构成完整码点时返回 1，使截断/非法
// 序列逐字节推进而不吞掉后续字符。
// inline 且定义在头文件 ⇒ 不进 libaura_rt.a（产物 md5 基线不受影响）。
// ============================================================
inline size_t utf8CodepointLen(const char* p, size_t avail) {
    if (!p || avail == 0) return 1;
    const unsigned char c = static_cast<unsigned char>(p[0]);
    size_t n = 1;
    if (c >= 0xF0)      n = 4;   // 4 字节（U+10000..U+10FFFF）
    else if (c >= 0xE0) n = 3;   // 3 字节（U+0800..U+FFFF）
    else if (c >= 0xC0) n = 2;   // 2 字节（U+0080..U+07FF）
    return n > avail ? 1 : n;
}

// ============================================================
// GcRopeNode — Rope 节点（继承 GcString，不增加 GcString 头部）
// ============================================================
struct GcRopeNode : GcString {
    GcString* left = nullptr;            // 左子树
    GcString* right = nullptr;           // 右子树
    mutable GcString* flat_cache_ = nullptr;  // 扁平化缓存
    int32_t depth = 1;                   // 树深度

    static const TypeDescriptor _desc;

    static GcRopeNode* make(GcString* l, GcString* r);
    GcString* flatten() const;           // 递归扁平化 + 缓存

private:
    void flatten_recursive(char* dst, int32_t& pos, int32_t maxDepth) const;
};

// 字面量 intern：相同内容返回同一指针（注册为 GC 全局根，永不回收）
GcString* intern_string(const char* s);
GcString* intern_string(const char* s, size_t len);
// 清空本线程的 intern L1 缓存（GC compaction 前调用，防止缓存指针悬垂）
void clear_intern_cache();

// ============================================================
// ToString — Aura 内置接口
//
// Aura 中任何实现了 fun (self T) to_string() -> string 的类型
// 自动满足此接口，可以直接参与字符串拼接（s + expr）。
//
// C++ 侧用 concept 约束 concat 模板重载：
//   任何有 GcString* to_string() const 的类型都可用。
// ============================================================

template <typename T>
concept ToString = requires(const T& val) {
    { val.to_string() } -> std::convertible_to<GcString*>;
};

// ============================================================
// GcString 工厂扩展（inline，依赖 make 实现）
// ============================================================

inline GcString* GcString::from(const char* s) {
    return make(s);
}
inline GcString* GcString::from(const char* s, size_t len) {
    return make(s, len);
}
inline GcString* GcString::from(const std::string& s) {
    return make(s.data(), s.size());
}

// ============================================================
// 字符串拼接 — 统一通过 aura_rt::concat 函数族
//
// CodeGen 一律生成 aura_rt::concat(a, b)，不依赖 C++ operator+ 重载，
// 避免 GcString* + int 被识别为指针算术导致 SIGSEGV。
// 实现：
//   - concat(GcString*, GcString*)           inline（nullptr 安全）
//   - concat(GcString*, int32_t) 等 6 个      声明 → string.cpp 实现（用 GcRootHandle 保护）
//   - concat(GcString*, const T&) 2 个模板   inline（ToString 类型）
// ============================================================

inline GcString* concat(GcString* a, GcString* b) {
    return a ? (b ? a->concat(*b) : a) : b;
}

// 基础类型重载：实现移到 string.cpp
// 需用 GcRootHandle 保护 a（防 compact 移动）和 GcString::from(b) 返回的临时对象
GcString* concat(GcString* a, int32_t b);
GcString* concat(int32_t a,    GcString* b);
GcString* concat(GcString* a, int64_t b);
GcString* concat(int64_t a,    GcString* b);
GcString* concat(GcString* a, double b);
GcString* concat(double a,     GcString* b);
GcString* concat(GcString* a, bool b);
GcString* concat(bool a,       GcString* b);

// ToString 类型：模板，inline 即可
template <ToString T>
inline GcString* concat(GcString* a, const T& b) {
    return a->concat(*b.to_string());
}
template <ToString T>
inline GcString* concat(const T& a, GcString* b) {
    return a.to_string()->concat(*b);
}

// 泛型模板参数 T 上的二元 +（配套 CodeGen genBinaryExpr `+` 分支泛型短路，bug-15/bug-23）：
// 模板体在 CodeGen 阶段生成时 T 未具体，无法静态区分 string（GcString*）与数值类型。
// 任一侧可转为 GcString* 即走 concat（concat 重载族覆盖 GcString*×GcString* /
// 数值×GcString* 双向），否则原生 +（数值加法）→ 同一模板 string/int/float 多实例化共存。
template <typename A, typename B>
auto plus_generic(A a, B b) {
    if constexpr (std::is_convertible_v<A, GcString*> || std::is_convertible_v<B, GcString*>) {
        return concat(a, b);
    } else {
        return a + b;
    }
}

// ============================================================
// 向后兼容别名（逐步迁移后可移除）
// ============================================================
inline GcString* make_string(const char* s)           { return GcString::from(s); }
inline GcString* make_string(const std::string& s)    { return GcString::from(s); }
inline GcString* string_concat(GcString* a, GcString* b) { return a ? a->concat(*b) : b; }
inline GcString* int_to_string(int32_t val)           { return GcString::from(val); }
inline GcString* float_to_string(double val)          { return GcString::from(val); }
inline GcString* bool_to_string(bool val)             { return GcString::from(val); }

// 字符串值比较
inline bool string_eq(GcString* a, GcString* b) {
    if (a == b) return true;
    if (!a || !b) return false;
    return *a == *b;
}

// 多串拼接：一次分配 + 一次 memcpy，避免链式 concat 的中间对象
GcString* concat_multi(std::initializer_list<const GcString*> parts);

// ============================================================
// 字符串 ↔ 数值转换（Python 风格 int()/float()/str()）
// ============================================================
// int(s, base=10)：解析失败抛 ValueError；base 仅 0 或 2~36（0 = 自动前缀检测）
[[nodiscard]] int32_t string_to_int(GcString* s, int32_t base = 10);
// float(s)：支持 inf/infinity/nan（大小写不敏感）；溢出返回 ±inf（不报错）
[[nodiscard]] double string_to_float(GcString* s);

// str(x)：直接转发 GcString::from（string 原样返回）
inline GcString* string_of(int32_t v) { return GcString::from(v); }
inline GcString* string_of(int64_t v) { return GcString::from(v); }
inline GcString* string_of(double v)  { return GcString::from(v); }
inline GcString* string_of(bool v)    { return GcString::from(v); }
inline GcString* string_of(GcString* s) { return s; }

} // namespace aura_rt
