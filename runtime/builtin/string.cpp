// ============================================================
// aura_rt/builtin/string.cpp ─ GcString 实现
//
// 包含 TypeDescriptor、核心工厂 make、扩展工厂 from(i/f/b)、concat。
// 原 types.cpp 中的 GcString 代码已全部迁移至此。
// ============================================================

#include "string.h"
#include "error.h"   // make_value_error（错误转换工厂）
#include "../gc.h"
#include <atomic>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace aura_rt {

namespace {

// 批 F（F3 / bug-214）：double 的最短可往返文本（`str(float)` / `s += float`）。
// ⚠️ 与 src/CodeGen/ExprGen.cpp 的 formatDoubleShortest **数值判据/回退逐字同源**：
//   `std::to_chars` 无格式参数 = 最短表示 + 保证 `float(str(x)) == x`；失败回退 `%.17g`。
//   CodeGen 侧额外在无 `.`/e 时补 `.0` 以保持 C++ 浮点字面量（`1.0 / 3.0` 不能变整数除法）；
//   `str(float)` 输出纯最短文本（`str(1.0)` = `"1"`），不补 `.0`。
//   旧实现 `%.6g` 只有 6 位有效数字（0.1+0.2 与 0.3 都打印 "0.3"）。
size_t formatDoubleShortest(double val, char* buf, size_t cap) {
    // FC4-7a（N-28）：NaN 归一为不带符号的 "nan"（保留 ±inf 的 "inf"/"-inf" 区别）。
    //   libstdc++ 的 std::to_chars 对 quiet NaN 输出 "-nan"（符号位来自 0.0/0.0 或
    //   math.sqrt(-1.0) 的 NaN 位模式）；NaN 无符号语义，统一输出 "nan"。
    if (std::isnan(val)) {
        if (cap < 3) return 0;
        buf[0] = 'n'; buf[1] = 'a'; buf[2] = 'n';
        return 3;
    }
    auto res = std::to_chars(buf, buf + cap, val);
    if (res.ec == std::errc()) {
        return static_cast<size_t>(res.ptr - buf);
    }
    int len = std::snprintf(buf, cap, "%.17g", val);
    return len > 0 ? static_cast<size_t>(len) : 0;
}

} // namespace

// ============================================================
// GcString::_desc — TypeDescriptor
// ============================================================
// GcString 布局: GcObject(16) + length(4) + union u(4) → parent at offset 24
// 避免 offsetof(GcString, parent) 在 non-standard-layout 上的 warning
static constexpr size_t kGcStringParentOffset = sizeof(GcObject) + sizeof(int32_t) + sizeof(int32_t);
static const size_t kGcStringPtrOffsets[] = {
    kGcStringParentOffset
};

const TypeDescriptor GcString::_desc = {
    sizeof(GcString),  // 48 字节（GcObject 压缩后 32 + length 4 + union 4 + parent 8）
    1,                  // ptrFieldCount = 1（仅 parent）
    kGcStringPtrOffsets
};

// ============================================================
// GcString::make — 核心工厂（分配内存）
// ============================================================
GcString* GcString::make(const char* s) {
    return make(s, std::strlen(s));
}

GcString* GcString::make(const char* s, size_t len) {
    size_t objSize = sizeof(GcString) + len + 1;  // +1 for '\0'
    auto* str = static_cast<GcString*>(GcHeap::instance().alloc(objSize, &_desc));
    str->length = static_cast<int32_t>(len);
    str->parent = nullptr;
    str->u.capacity = static_cast<int32_t>(len);  // Flat 模式
    std::memcpy(str->data(), s, len);
    str->data()[len] = '\0';
    return str;
}

GcString* GcString::make(const std::string& s) {
    return make(s.data(), s.size());
}

// ============================================================
// GcString::from — 从值类型创建字符串
// ============================================================
GcString* GcString::from(int32_t val) {
    // [-1024, 1023] 缓存（裸指针数组 + lazy init，~16KB 静态内存）
    // GcGlobalRoot 已统一为 GcRootHandle 值持有模式（GcRootScope::Global）
    static GcRootHandle<GcString*>* _cache[2048] = {};
    if (val >= -1024 && val <= 1023) {
        auto& slot = _cache[val + 1024];
        if (!slot) {
            char buf[32];
            int len = snprintf(buf, sizeof(buf), "%d", val);
            slot = new GcRootHandle<GcString*>(make(buf, static_cast<size_t>(len)),
                                               GcRootScope::Global);
        }
        return slot->get();
    }
    char buf[32];
    int len = snprintf(buf, sizeof(buf), "%d", val);
    return make(buf, static_cast<size_t>(len));
}

GcString* GcString::from(int64_t val) {
    // int64 不缓存（容量等数值通常较大，缓存命中率低）
    // 小范围值走 int32_t 缓存路径，避免重复格式化
    if (val >= INT32_MIN && val <= INT32_MAX) {
        return from(static_cast<int32_t>(val));
    }
    char buf[32];
    int len = snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(val));
    return make(buf, static_cast<size_t>(len));
}

GcString* GcString::from(double val) {
    // 批 F（F3）：str(float) 用「最短可往返」表示（见 formatDoubleShortest）
    char buf[64];
    size_t len = formatDoubleShortest(val, buf, sizeof(buf));
    return make(buf, len);
}

GcString* GcString::from(bool val) {
    static GcRootHandle<GcString*> _t{make("true"), GcRootScope::Global};
    static GcRootHandle<GcString*> _f{make("false"), GcRootScope::Global};
    return val ? _t.get() : _f.get();
}

// ============================================================
// concat 重载实现（替代原 operator+，签名从 const GcString& 改为 GcString*）
//
// 关键：a 是值拷贝的 GcString*，a_guard 注册为 root 后，
//       compact 时 GC 会通过 roots_ 自动更新 a 本地变量（*ptr_ = 新地址）。
//       这根治了原 operator+ 中 a 是引用、compact 移动对象后引用变悬垂的问题。
// ============================================================
GcString* concat(GcString* a, int32_t b) {
    GcRootHandle<GcString*> a_guard(a);     // 保护 a，compact 时自动更新
    GcString* tmp = GcString::from(b);
    GcRootHandle<GcString*> tmp_guard(tmp);  // 保护 tmp，mark-sweep 不回收
    return a_guard.get()->concat(*tmp_guard.get());
}
GcString* concat(int32_t a, GcString* b) {
    GcString* tmp = GcString::from(a);
    GcRootHandle<GcString*> tmp_guard(tmp);
    GcRootHandle<GcString*> b_guard(b);
    return tmp_guard.get()->concat(*b_guard.get());
}
GcString* concat(GcString* a, int64_t b) {
    GcRootHandle<GcString*> a_guard(a);
    GcString* tmp = GcString::from(b);
    GcRootHandle<GcString*> tmp_guard(tmp);
    return a_guard.get()->concat(*tmp_guard.get());
}
GcString* concat(int64_t a, GcString* b) {
    GcString* tmp = GcString::from(a);
    GcRootHandle<GcString*> tmp_guard(tmp);
    GcRootHandle<GcString*> b_guard(b);
    return tmp_guard.get()->concat(*b_guard.get());
}
GcString* concat(GcString* a, double b) {
    GcRootHandle<GcString*> a_guard(a);
    GcString* tmp = GcString::from(b);
    GcRootHandle<GcString*> tmp_guard(tmp);
    return a_guard.get()->concat(*tmp_guard.get());
}
GcString* concat(double a, GcString* b) {
    GcString* tmp = GcString::from(a);
    GcRootHandle<GcString*> tmp_guard(tmp);
    GcRootHandle<GcString*> b_guard(b);
    return tmp_guard.get()->concat(*b_guard.get());
}
GcString* concat(GcString* a, bool b) {
    GcRootHandle<GcString*> a_guard(a);
    // from(bool) 返回全局缓存，已由 GcRootHandle 全局根保护，无需 tmp_guard
    return a_guard.get()->concat(*GcString::from(b));
}
GcString* concat(bool a, GcString* b) {
    GcRootHandle<GcString*> b_guard(b);
    return GcString::from(a)->concat(*b_guard.get());
}

GcString* GcString::empty() {
    static GcRootHandle<GcString*> _e{make("", 0), GcRootScope::Global};
    return _e.get();
}

// ============================================================
// 斐波那契深度边界表 + Rope 阈值常量
// ============================================================
static constexpr int32_t kMinLengthByDepth[] = {
    1, 1, 2, 3, 5, 8, 13, 21, 34, 55, 89, 144, 233, 377, 610, 987,
    1597, 2584, 4181, 6765, 10946, 17711, 28657, 46368, 75025,
    121393, 196418, 317811, 514229, 832040, 1346269, 2178309
};
static constexpr size_t kMinLengthByDepthSize = sizeof(kMinLengthByDepth) / sizeof(kMinLengthByDepth[0]);
static constexpr int32_t kMaxRopeDepth     = 30;
static constexpr int32_t kConcatByCopySize = 128;
static constexpr int32_t kFlatFallbackThreshold = 64;

static GcString* concat_flat(const GcString* a, const GcString* b) {
    GcCompactSuspendGuard _compactGuard;  // 禁 compact，保护 a/b 及其 data() 内部指针
    // 额外用 GcRootHandle 保护 a/b，防止 alloc 触发 GC 时对象被回收
    GcObject* _aptr = const_cast<GcObject*>(static_cast<const GcObject*>(a));
    GcObject* _bptr = const_cast<GcObject*>(static_cast<const GcObject*>(b));
    GcRootHandle<GcObject*> _ra(_aptr);
    GcRootHandle<GcObject*> _rb(_bptr);
    int32_t total = a->length + b->length;
    size_t objSize = sizeof(GcString) + total + 1;
    auto* r = static_cast<GcString*>(GcHeap::instance().alloc(objSize, &GcString::_desc));
    // 关键：r 也必须 root 保护！alloc 后到 return 前，r 尚未被任何外部 root 引用，
    // 若 alloc 内部触发 GC（虽然本次 alloc 已完成，但 a->data() 调用可能触发 flatten
    // 进而 alloc），sweep 会回收 r，导致 r->raw_data() 访问已释放内存
    GcObject* _rPtr = static_cast<GcObject*>(r);
    GcRootHandle<GcObject*> _rr(_rPtr);
    r->length = total;
    r->u.capacity = total;
    r->parent = nullptr;
    std::memcpy(r->raw_data(), a->data(), a->length);
    std::memcpy(r->raw_data() + a->length, b->data(), b->length);
    r->raw_data()[total] = '\0';
    return r;
}

static GcString* concat_multi_flat_range(const std::vector<const GcString*>& parts,
                                          size_t start, size_t end) {
    GcCompactSuspendGuard _compactGuard;  // 禁 compact，保护 parts 及其 data()
    // 额外用 GcRootHandle 保护 parts 中的对象，防止 alloc 触发 GC 时对象被回收
    // P2 修复：reserve 预分配——见 concat_multi 注释（_objs realloc → ptr_ref_ 悬垂）
    std::vector<GcObject*> _objs;
    std::vector<GcRootHandle<GcObject*>> _guards;
    _objs.reserve(end - start);
    _guards.reserve(end - start);
    for (size_t i = start; i < end; ++i) {
        _objs.push_back(const_cast<GcObject*>(static_cast<const GcObject*>(parts[i])));
        _guards.emplace_back(_objs.back());
    }
    int32_t total = 0;
    for (size_t i = start; i < end; ++i) total += parts[i]->length;
    size_t objSize = sizeof(GcString) + total + 1;
    auto* r = static_cast<GcString*>(GcHeap::instance().alloc(objSize, &GcString::_desc));
    // r 也必须 root 保护，防止后续 parts[i]->data() 触发 GC 时 sweep 回收 r
    GcObject* _rPtr = static_cast<GcObject*>(r);
    GcRootHandle<GcObject*> _rr(_rPtr);
    r->length = total;
    r->u.capacity = total;
    r->parent = nullptr;
    char* dst = r->raw_data();
    for (size_t i = start; i < end; ++i) {
        std::memcpy(dst, parts[i]->data(), parts[i]->length);
        dst += parts[i]->length;
    }
    *dst = '\0';
    return r;
}

static GcString* build_balanced_rope(const std::vector<const GcString*>& parts,
                                      size_t start, size_t end) {
    GcCompactSuspendGuard _compactGuard;  // 递归 alloc，保护 parts
    // 额外用 GcRootHandle 保护 parts 中的对象，防止递归 alloc 触发 GC 时 sweep 回收
    // P2 修复：reserve 预分配——见 concat_multi 注释（_objs realloc → ptr_ref_ 悬垂）
    std::vector<GcObject*> _objs;
    std::vector<GcRootHandle<GcObject*>> _guards;
    _objs.reserve(end - start);
    _guards.reserve(end - start);
    for (size_t i = start; i < end; ++i) {
        _objs.push_back(const_cast<GcObject*>(static_cast<const GcObject*>(parts[i])));
        _guards.emplace_back(_objs.back());
    }
    if (end - start == 1) return const_cast<GcString*>(parts[start]);
    if (end - start == 0) return GcString::empty();
    int32_t subtreeTotal = 0;
    for (size_t i = start; i < end; ++i) subtreeTotal += parts[i]->length;
    if (subtreeTotal < kFlatFallbackThreshold)
        return concat_multi_flat_range(parts, start, end);
    size_t mid = start + (end - start) / 2;
    GcString* left  = build_balanced_rope(parts, start, mid);
    // 关键：left 必须在 right 递归 alloc 期间 root 保护，防止 sweep 回收 left
    GcObject* _leftPtr = static_cast<GcObject*>(left);
    GcRootHandle<GcObject*> _rleft(_leftPtr);
    GcString* right = build_balanced_rope(parts, mid, end);
    GcObject* _rightPtr = static_cast<GcObject*>(right);
    GcRootHandle<GcObject*> _rright(_rightPtr);
    int leftDepth  = left->ropeDepth();
    int rightDepth = right->ropeDepth();
    int newDepth   = std::max(leftDepth, rightDepth) + 1;
    if (newDepth >= kMaxRopeDepth ||
        (newDepth < (int)kMinLengthByDepthSize && subtreeTotal < kMinLengthByDepth[newDepth]))
        return concat_multi_flat_range(parts, start, end);
    return GcRopeNode::make(left, right);
}

// ============================================================
// GcString::concat — 三层防护：超小直接 copy、深度越界 flatten、正常构建 Rope
// ============================================================
GcString* GcString::concat(const GcString& other) const {
    GcCompactSuspendGuard _compactGuard;  // 禁 compact，保护 this/other 及调用 concat_flat/rope make
    int32_t totalLen = length + other.length;
    if (other.length == 0) return const_cast<GcString*>(this);
    if (length == 0) return const_cast<GcString*>(&other);

    if (totalLen < kConcatByCopySize) {
        return concat_flat(this, &other);
    }

    int leftDepth  = ropeDepth();
    int rightDepth = other.ropeDepth();
    int newDepth   = std::max(leftDepth, rightDepth) + 1;

    if (newDepth >= kMaxRopeDepth ||
        (newDepth < (int)kMinLengthByDepthSize && totalLen < kMinLengthByDepth[newDepth])) {
        return concat_flat(this, &other);
    }

    return GcRopeNode::make(const_cast<GcString*>(this), const_cast<GcString*>(&other));
}

// ============================================================
// concat_multi — N 元拼接（平衡 Rope 树版本）
// ============================================================
GcString* concat_multi(std::initializer_list<const GcString*> parts) {
    GcCompactSuspendGuard _compactGuard;  // 禁 compact，保护 parts 中的裸指针值拷贝
    // 额外用 GcRootHandle 保护 parts 中的对象，防止 alloc 触发 GC 时对象被回收
    // P2 修复：reserve 预分配——GcRootHandle 以 Ref 模式绑定 _objs 元素（ptr_ref_=&_objs[i]），
    //          _objs 若 realloc 则旧缓冲区释放 → ptr_ref_ 悬垂（并发 GC 扫描暴露）
    std::vector<GcObject*> _objs;
    std::vector<GcRootHandle<GcObject*>> _guards;
    _objs.reserve(parts.size());
    _guards.reserve(parts.size());
    for (auto* p : parts) {
        if (p) {
            _objs.push_back(const_cast<GcObject*>(static_cast<const GcObject*>(p)));
            _guards.emplace_back(_objs.back());
        }
    }
    int32_t total = 0;
    for (auto* p : parts) {
        if (p) total += p->length;
    }

    if (total < kConcatByCopySize) {
        size_t objSize = sizeof(GcString) + total + 1;
        auto* r = static_cast<GcString*>(GcHeap::instance().alloc(objSize, &GcString::_desc));
        // r 也必须 root 保护，防止后续 s->data() 触发 GC 时 sweep 回收 r
        GcObject* _rPtr = static_cast<GcObject*>(r);
        GcRootHandle<GcObject*> _rr(_rPtr);
        r->length = total;
        r->u.capacity = total;
        r->parent = nullptr;
        char* dst = r->raw_data();
        for (auto* s : parts) {
            if (!s) continue;
            std::memcpy(dst, s->data(), s->length);
            dst += s->length;
        }
        *dst = '\0';
        return r;
    }

    std::vector<const GcString*> filtered;
    for (auto* p : parts) {
        if (p && p->length > 0) filtered.push_back(p);
    }
    if (filtered.empty()) return GcString::empty();
    return build_balanced_rope(filtered, 0, filtered.size());
}

// ============================================================
// GcString::make_with_capacity — 带预分配容量
// ============================================================
GcString* GcString::make_with_capacity(size_t len, size_t cap) {
    if (cap < len) cap = len;
    size_t objSize = sizeof(GcString) + cap + 1;
    auto* str = static_cast<GcString*>(GcHeap::instance().alloc(objSize, &_desc));
    // str 也必须 root 保护，防止 alloc 触发 GC 时 sweep 回收 str
    GcObject* _strPtr = static_cast<GcObject*>(str);
    GcRootHandle<GcObject*> _rstr(_strPtr);
    str->length = static_cast<int32_t>(len);
    str->parent = nullptr;
    str->u.capacity = static_cast<int32_t>(cap);
    str->data()[len] = '\0';
    return str;
}

// ============================================================
// GcString::append — 可变追加（Go 模式）
// ============================================================

GcString* GcString::append(const GcString* other) {
    GcCompactSuspendGuard _compactGuard;  // 禁 compact，保护 this/other 及 alloc 新对象
    if (!other || other->length == 0) return this;
    // 额外用 GcRootHandle 保护 this/other，防止 alloc 触发 GC 时对象被回收
    GcObject* _thisPtr = static_cast<GcObject*>(this);
    GcObject* _otherPtr = const_cast<GcObject*>(static_cast<const GcObject*>(other));
    GcRootHandle<GcObject*> _rthis(_thisPtr);
    GcRootHandle<GcObject*> _rother(_otherPtr);

    size_t needed = static_cast<size_t>(length) + static_cast<size_t>(other->length);

    // Bug 4 修复：快速路径 — Flat 模式且容量足够时直接就地追加（零分配，O(1)）
    // 原 Bug：入口处无条件 ensure_flat() 导致每次 append 都拷贝整个字符串，O(n²)
    if (!isRope() && needed <= static_cast<size_t>(capacity())) {
        std::memcpy(raw_data() + length, other->data(), other->length);
        length += other->length;
        raw_data()[length] = '\0';
        return this;
    }

    // 结果 < 128B：走 Flat 扩容（仅小结果时才 flatten）
    if (needed < static_cast<size_t>(kConcatByCopySize)) {
        // Bug 4 修复：延迟 flatten — 仅此处才 flatten，非入口处无条件 flatten
        if (isRope()) {
            GcString* flat_self = ensure_flat();
            if (flat_self != this) return flat_self->append(other);
        }
        size_t curCap = static_cast<size_t>(capacity());
        if (needed <= curCap) {
            std::memcpy(raw_data() + length, other->data(), other->length);
            length += other->length;
            raw_data()[length] = '\0';
            return this;
        }
        size_t newCap = std::max(needed, curCap * 2);
        if (newCap < 16) newCap = 16;
        auto* newStr = static_cast<GcString*>(
            GcHeap::instance().alloc(sizeof(GcString) + newCap + 1, &_desc));
        // newStr 也必须 root 保护，防止后续 data()/other->data() 触发 GC 时 sweep 回收 newStr
        GcObject* _newPtr = static_cast<GcObject*>(newStr);
        GcRootHandle<GcObject*> _rnew(_newPtr);
        newStr->length = static_cast<int32_t>(needed);
        newStr->u.capacity = static_cast<int32_t>(newCap);
        newStr->parent = nullptr;
        std::memcpy(newStr->raw_data(), data(), length);
        std::memcpy(newStr->raw_data() + length, other->data(), other->length);
        newStr->raw_data()[newStr->length] = '\0';
        return newStr;
    }

    // 大扩展：检查斐波那契边界后切换到 Rope
    int newDepth = std::max(ropeDepth(), other->ropeDepth()) + 1;
    if (newDepth >= kMaxRopeDepth ||
        (newDepth < (int)kMinLengthByDepthSize && (int32_t)needed < kMinLengthByDepth[newDepth])) {
        // 走 Flat 扩容
        // Bug 4 修复：rope 节点的 capacity() 返回 0，用 length*2 作为扩容基准
        // 原代码用 capacity()*2，rope 节点扩容失效，每次精确分配 needed 大小，无倍增效果
        size_t baseCap = isRope() ? static_cast<size_t>(length) : static_cast<size_t>(capacity());
        size_t newCap = std::max(needed, baseCap * 2);
        if (newCap < 16) newCap = 16;
        auto* newStr = static_cast<GcString*>(
            GcHeap::instance().alloc(sizeof(GcString) + newCap + 1, &_desc));
        // newStr 也必须 root 保护
        GcObject* _newPtr = static_cast<GcObject*>(newStr);
        GcRootHandle<GcObject*> _rnew(_newPtr);
        newStr->length = static_cast<int32_t>(needed);
        newStr->u.capacity = static_cast<int32_t>(newCap);
        newStr->parent = nullptr;
        std::memcpy(newStr->raw_data(), data(), length);
        std::memcpy(newStr->raw_data() + length, other->data(), other->length);
        newStr->raw_data()[newStr->length] = '\0';
        return newStr;
    }

    return GcRopeNode::make(this, const_cast<GcString*>(other));
}

GcString* GcString::append(const char* s) {
    return append(s, std::strlen(s));
}

GcString* GcString::append(const char* s, size_t len) {
    if (len == 0) return this;

    // Bug 2 修复：alloc 可能触发 GC（safepoint → minor/major/compact），
    // 必须禁 compact 并用 GcRootHandle 保护 this，防止：
    //   1. compaction 移动 this → 后续 data()/length 访问悬垂内存
    //   2. mark-sweep 回收 this → this 未被 root 保护
    GcCompactSuspendGuard _compactGuard;  // 禁 compact，保护 this 不被移动
    GcObject* _thisPtr = static_cast<GcObject*>(this);
    GcRootHandle<GcObject*> _rthis(_thisPtr);  // 保护 this，防 mark-sweep 回收

    size_t curCap = static_cast<size_t>(capacity());
    size_t needed = static_cast<size_t>(length) + len;

    if (needed > curCap) {
        // 容量不足：2 倍扩容策略，分配新对象
        size_t newCap = std::max(needed, curCap * 2);
        if (newCap < 16) newCap = 16;
        auto* newStr = static_cast<GcString*>(
            GcHeap::instance().alloc(sizeof(GcString) + newCap + 1, &_desc)
        );
        // newStr 也必须 root 保护，防止后续 data() 触发 GC 时 sweep 回收 newStr
        GcObject* _newPtr = static_cast<GcObject*>(newStr);
        GcRootHandle<GcObject*> _rnew(_newPtr);
        newStr->length = static_cast<int32_t>(needed);
        newStr->parent = nullptr;
        newStr->u.capacity = static_cast<int32_t>(newCap);
        std::memcpy(newStr->raw_data(), data(), length);
        std::memcpy(newStr->raw_data() + length, s, len);
        newStr->raw_data()[newStr->length] = '\0';
        return newStr;
    }
    // 容量足够：就地修改，零分配
    std::memcpy(raw_data() + length, s, len);
    length += static_cast<int32_t>(len);
    raw_data()[length] = '\0';
    return this;
}

GcString* GcString::append(int32_t val) {
    char buf[32];
    int n = std::snprintf(buf, sizeof(buf), "%d", val);
    return append(buf, static_cast<size_t>(n));
}

GcString* GcString::append(double val) {
    // 批 F（F3）：与 GcString::from(double) 同源 —— `s += float` 也走最短可往返表示
    char buf[64];
    size_t len = formatDoubleShortest(val, buf, sizeof(buf));
    return append(buf, len);
}

GcString* GcString::append(bool val) {
    return append(val ? "true" : "false");
}

// ============================================================
// GcString::slice — 零拷贝子串
// ============================================================
GcString* GcString::slice(int32_t start, int32_t len) const {
    // FC4-1b（N-03）：越界改抛可捕获 IndexError（原 fprintf + abort 原生终止）。
    //   边界比较避免 start + len 的 int32 溢出：非负前提下 start > length ||
    //   len > length - start 与 start + len > length 等价。
    if (start < 0 || len < 0 || start > length || len > length - start) {
        char buf[96];
        std::snprintf(buf, sizeof(buf),
                      "slice: out of range (start=%d, len=%d, length=%d)",
                      start, len, length);
        throw make_index_error(buf);
    }
    // Bug 3 修复：alloc 可能触发 compaction 移动 this，
    // 此时 s->parent = this 会指向旧地址（已释放）。
    // 禁 compact 确保 this 在整个函数体内地址稳定。
    GcCompactSuspendGuard _compactGuard;  // 禁 compact，保护 this 不被移动
    auto* s = static_cast<GcString*>(
        GcHeap::instance().alloc(sizeof(GcString), &_desc)
    );
    // s 也必须 root 保护，防止 alloc 触发 GC 时 sweep 回收 s
    GcObject* _sPtr = static_cast<GcObject*>(s);
    GcRootHandle<GcObject*> _rs(_sPtr);
    s->length = len;
    s->parent = const_cast<GcString*>(this);  // this 地址稳定，赋值安全
    s->u.offset = start;
    return s;
}

// ============================================================
// GcString::isRope / ropeDepth / ensure_flat
// ============================================================
bool GcString::isRope() const { return desc == &GcRopeNode::_desc; }

int32_t GcString::ropeDepth() const {
    if (!isRope()) return 0;
    return static_cast<const GcRopeNode*>(this)->depth;
}

GcString* GcString::ensure_flat() const {
    if (!isRope()) return const_cast<GcString*>(this);
    return static_cast<const GcRopeNode*>(this)->flatten();
}

// ============================================================
// GcString::data() — Flat/Slice/Rope 自动处理
// ============================================================
char* GcString::data() {
    if (isRope()) return static_cast<GcRopeNode*>(this)->flatten()->raw_data();
    if (parent != nullptr) return parent->data() + u.offset;
    return raw_data();
}

const char* GcString::data() const {
    if (isRope()) return static_cast<const GcRopeNode*>(this)->flatten()->raw_data();
    if (parent != nullptr) return parent->data() + u.offset;
    return raw_data();
}

// ============================================================
// GcRopeNode::_desc — TypeDescriptor
// ============================================================
// GcRopeNode 布局: GcString(32) + left(8) + right(8) + flat_cache_(8) + depth(4) + padding(4) = 64
// parent offset: 24, left offset: 32, right offset: 40, flat_cache_ offset: 48
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
static const size_t kGcRopeNodePtrOffsets[] = {
    offsetof(GcRopeNode, parent),
    offsetof(GcRopeNode, left),
    offsetof(GcRopeNode, right),
    offsetof(GcRopeNode, flat_cache_),
};
#pragma GCC diagnostic pop
const TypeDescriptor GcRopeNode::_desc = {
    sizeof(GcRopeNode),   // 64 字节
    4,                      // ptrFieldCount = 4
    kGcRopeNodePtrOffsets,
    0, nullptr, 0, nullptr, nullptr
};

// ============================================================
// GcRopeNode::make — 创建 Rope 节点
// ============================================================
GcRopeNode* GcRopeNode::make(GcString* l, GcString* r) {
    GcCompactSuspendGuard _compactGuard;  // 禁 compact，保护 l/r
    // 额外用 GcRootHandle 保护 l/r，防止 alloc 触发 GC 时对象被回收
    GcObject* _lPtr = static_cast<GcObject*>(l);
    GcObject* _rPtr = static_cast<GcObject*>(r);
    GcRootHandle<GcObject*> _rl(_lPtr);
    GcRootHandle<GcObject*> _rr(_rPtr);
    auto* node = static_cast<GcRopeNode*>(
        GcHeap::instance().alloc(sizeof(GcRopeNode), &_desc)
    );
    // node 也必须 root 保护，防止后续 l->ropeDepth()/r->ropeDepth() 触发 GC 时 sweep 回收 node
    GcObject* _nodePtr = static_cast<GcObject*>(node);
    GcRootHandle<GcObject*> _rnode(_nodePtr);
    node->length = l->length + r->length;
    node->u.capacity = 0;
    node->parent = nullptr;
    node->left = l;
    node->right = r;
    node->flat_cache_ = nullptr;
    node->depth = std::max(l->ropeDepth(), r->ropeDepth()) + 1;
    return node;
}

// ============================================================
// GcRopeNode::flatten + flatten_recursive
// ============================================================
GcString* GcRopeNode::flatten() const {
    GcCompactSuspendGuard _compactGuard;  // 禁 compact，保护 dst 跨 alloc
    if (flat_cache_) return flat_cache_;
    auto* flat = static_cast<GcString*>(
        GcHeap::instance().alloc(sizeof(GcString) + length + 1, &GcString::_desc)
    );
    // flat 也必须 root 保护，防止 flatten_recursive 内部 alloc 触发 GC 时 sweep 回收 flat
    GcObject* _flatPtr = static_cast<GcObject*>(flat);
    GcRootHandle<GcObject*> _rflat(_flatPtr);
    flat->length = length;
    flat->u.capacity = length;
    flat->parent = nullptr;
    char* dst = flat->raw_data();
    int32_t pos = 0;
    flatten_recursive(dst, pos, 16);
    flat->raw_data()[length] = '\0';
    // Bug 4 修复：设置 flat_cache_ 前调用写屏障。
    // 若 rope node 已晋升到老年代，而 flat 是新生代对象，
    // 这个 old→young 引用若不被 rememberedSet_ 追踪，
    // 后续 minor GC 的 markPhase 仅扫记忆集中的 old 对象，漏标 flat → sweep 回收 flat → 悬垂指针。
    gc_write_barrier(const_cast<GcObject*>(static_cast<const GcObject*>(this)),
                     &flat_cache_,
                     static_cast<GcObject*>(flat));
    flat_cache_ = flat;
    return flat;
}

void GcRopeNode::flatten_recursive(char* dst, int32_t& pos, int32_t maxDepth) const {
    if (maxDepth <= 0) {
        // 超深度：用 data() 强制扁平化当前子树
        const char* src = data();
        std::memcpy(dst + pos, src, length);
        pos += length;
        return;
    }
    // 处理左子树
    if (left->isRope()) {
        static_cast<const GcRopeNode*>(left)->flatten_recursive(dst, pos, maxDepth - 1);
    } else if (left->parent != nullptr) {
        // Slice: 从 parent 的 offset 处拷贝
        const char* src = left->data();
        std::memcpy(dst + pos, src, left->length);
        pos += left->length;
    } else {
        // Flat
        std::memcpy(dst + pos, left->raw_data(), left->length);
        pos += left->length;
    }
    // 处理右子树
    if (right->isRope()) {
        static_cast<const GcRopeNode*>(right)->flatten_recursive(dst, pos, maxDepth - 1);
    } else if (right->parent != nullptr) {
        const char* src = right->data();
        std::memcpy(dst + pos, src, right->length);
        pos += right->length;
    } else {
        std::memcpy(dst + pos, right->raw_data(), right->length);
        pos += right->length;
    }
}

// ============================================================
// 字面量 Intern 池
// ============================================================
namespace {
    [[gnu::init_priority(105)]] std::unordered_map<std::string, std::unique_ptr<GcRootHandle<GcString*>>> g_internPool;
    // 注意：不用 std::shared_mutex，MinGW 下有 bug
    //   https://github.com/msys2/MINGW-packages/issues/25193
    //   现象：lock_shared() 抛 "__ret == 0" 断言。读路径改用独占锁，
    //   find() 本身耗时极小，对并发性能影响可忽略。
    [[gnu::init_priority(105)]] std::mutex g_internMutex;

    // ============================================================
    // intern_string L1 线程局部缓存（64 槽 LRU）
    //
    // 热点字面量无锁命中，消除 1000 万次循环的锁竞争
    // [FIX-B112] key 是本缓存**自持的字节副本**（内联 char[]），
    //   不依赖调用方指针存活。原实现存的是调用方指针 s，调用方复用同一缓冲区
    //   装入等长不同内容时，memcmp 会「自己和自己比」⇒ 命中旧条目 ⇒ 静默返回旧字符串。
    //   长度 > kInternL1MaxKey 的字符串**不进 L1**（直接走 L2 g_internPool，仍然正确）。
    // 线程间缓存不一致不影响正确性：L1 未命中走全局锁 double-check
    // ============================================================
    static constexpr size_t kInternL1MaxKey = 32;   // 超过则不缓存（直接走 L2 全局池）
    struct InternCacheEntry {
        char      key[kInternL1MaxKey];   // 内容字节副本（零堆分配），不持有调用方指针
        uint32_t  keyLen;
        GcString* val;
    };
    // [FIX-B86-2] GC compaction 代次：任何线程完成 compact 后自增。
    //   线程局部 L1 缓存里的 val 是【裸指针】，compact 搬运 intern 对象后必须作废；
    //   原实现只在 GC initiator 自己的线程调用 clear_intern_cache()，
    //   其他线程的缓存不会被清 -> 命中悬垂指针 -> concat_multi SIGSEGV（bug-86 形态②）。
    //   改为全局代次：查找时比对，代次不符即整表作废（惰性、无需跨线程遍历）。
    [[gnu::init_priority(105)]] std::atomic<uint64_t> g_internCacheGen{0};
    static thread_local struct {
        InternCacheEntry entries[64];
        size_t count;
        uint64_t gen;   // 本缓存填充/校验时所见的 g_internCacheGen
    } tl_internCache;

    // L1 缓存插入（LRU 淘汰：新条目放头部，满则淘汰末尾）
    static void internCacheInsert(const char* s, size_t len, GcString* val) {
        // [FIX-B112] key 容量固定：超长字符串不进 L1（L2 全局池已经保证正确去重）
        if (len > kInternL1MaxKey) return;
        auto& cache = tl_internCache;
        // 先查重：若已存在则提前到头部（提升命中率）
        for (size_t i = 0; i < cache.count; ++i) {
            if (cache.entries[i].keyLen == len &&
                std::memcmp(cache.entries[i].key, s, len) == 0) {
                // 已存在：移到头部
                if (i != 0) {
                    InternCacheEntry tmp = cache.entries[i];
                    std::memmove(&cache.entries[1], &cache.entries[0], i * sizeof(InternCacheEntry));
                    cache.entries[0] = tmp;
                }
                return;
            }
        }
        // [FIX-B112] 新条目持有**字节副本**，不再存调用方指针 s
        InternCacheEntry fresh{};
        if (len > 0) std::memcpy(fresh.key, s, len);
        fresh.keyLen = static_cast<uint32_t>(len);
        fresh.val    = val;
        // 不存在：插入头部
        if (cache.count < 64) {
            if (cache.count > 0) {
                std::memmove(&cache.entries[1], &cache.entries[0],
                             cache.count * sizeof(InternCacheEntry));
            }
            cache.entries[0] = fresh;
            ++cache.count;
        } else {
            // 满：淘汰末尾，新条目放头部
            std::memmove(&cache.entries[1], &cache.entries[0],
                         63 * sizeof(InternCacheEntry));
            cache.entries[0] = fresh;
        }
    }
}

GcString* intern_string(const char* s, size_t len) {
    // 0. L1 线程局部缓存查找（无锁，热点字面量快速命中）
    {
        auto& cache = tl_internCache;
        // [FIX-B86-2] 代次校验：任何线程 compact 后全局代次自增，本线程旧缓存整表作废
        const uint64_t curGen = g_internCacheGen.load(std::memory_order_acquire);
        if (cache.gen != curGen) {
            cache.count = 0;      // 缓存作废：裸指针可能已被 compact 搬运
            cache.gen   = curGen;
        }
        for (size_t i = 0; i < cache.count; ++i) {
            auto& e = cache.entries[i];
            // [FIX-B112] 两侧都是稳定字节：e.key 是自持副本，s 只在本次调用内读取
            if (e.keyLen == len && std::memcmp(e.key, s, len) == 0) {
                return e.val;  // 命中
            }
        }
    }

    std::string key(s, len);
    // 1. 独占锁查找（替代 shared_lock，规避 MinGW shared_mutex bug）
    GcString* found = nullptr;
    {
        std::lock_guard lk(g_internMutex);
        auto it = g_internPool.find(key);
        if (it != g_internPool.end()) {
            found = it->second->get();
        }
    }
    if (found) {
        internCacheInsert(s, len, found);  // 插入 L1 缓存
        return found;
    }
    // 2. 不持锁 alloc：make → alloc → 可能触发 safepoint/GC
    //    关键：不能持 g_internMutex 时 alloc，否则 STW 时其他线程
    //    阻塞在 lock_guard 无法到达 safepoint → 死锁
    GcString* newly = GcString::make(s, len);
    // 3. 写锁 double-check insert
    GcString* result;
    {
        std::lock_guard lk(g_internMutex);
        auto it = g_internPool.find(key);
        if (it != g_internPool.end()) {
            // 别人已插入，丢弃 newly（等 GC 回收）
            result = it->second->get();
        } else {
            auto root = std::make_unique<GcRootHandle<GcString*>>(newly, GcRootScope::Global);
            result = root->get();
            g_internPool.emplace(std::move(key), std::move(root));
        }
    }
    internCacheInsert(s, len, result);  // 插入 L1 缓存
    return result;
}

GcString* intern_string(const char* s) {
    return intern_string(s, std::strlen(s));
}

// ============================================================
// clear_intern_cache — 清空本线程的 intern L1 缓存
//
// GC compaction 会搬运对象到新地址，updateAllReferences 更新 globalRoots_
// 但无法更新线程局部缓存中的裸指针。GC 入口前调用此函数清空缓存，
// 下次 intern_string 未命中后从全局池获取正确指针并重新填充。
// ============================================================
void clear_intern_cache() {
    // [FIX-B86-2] 本地清空 + 全局代次自增（使所有线程的 L1 缓存在下次查找时作废）。
    // 原实现只清本线程 tl_internCache，跨线程 compact 时其他线程仍命中悬垂裸指针。
    tl_internCache.count = 0;
    g_internCacheGen.fetch_add(1, std::memory_order_acq_rel);
}

// ============================================================
// string_to_int — Python 风格 int(s, base=10)
// 解析失败抛 ValueError；base 仅 0 或 2~36（0 = 自动前缀检测）
// GC 安全：s 为 GC 堆裸指针，本函数内 make_string/make_value_error 会分配
// 并可能触发 GC/compact（移动 s）。措施：
//   1) GcRootHandle 保活 s（GC 后指针自动更新）；
//   2) 立即值拷贝内容到 C++ 栈（std::string），使 string_view 不再引用 GC 内存。
// ============================================================
int32_t string_to_int(GcString* s, int32_t base) {
    if (!s) throw make_value_error("invalid literal for int(): <None>");
    aura_rt::GcRootHandle<GcString*> root(s);  // 绑定栈上指针变量，compact 时自动更新
    std::string input(s->view());
    std::string_view orig = input;   // 原样（错误文案保留输入空白，与 Python 报错一致）
    std::string_view v = input;
    // 批 F（F7 / CT_R3 §9.13，裁定 a）：两侧裁剪空白（对齐 Python 3 int()）
    //   `int(" 42")` / `int("42 ")` / `int(" 42 ")` / `int("\tff\n", 16)` 均可解析；
    //   旧实现只靠 strtoll 吃掉**前导**空白，尾随空白 ⇒ ValueError（不对称）。
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.remove_prefix(1);
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.remove_suffix(1);
    // 错误消息统一构造（make_value_error 仅接受 const char* / GcString*，std::string 需 .c_str()）
    auto err = [](const std::string& msg) -> void {
        throw make_value_error(msg.c_str());
    };
    if (v.empty())
        err("invalid literal for int() with base " + std::to_string(base) + ": '" + std::string(orig) + "'");
    if (base != 0 && (base < 2 || base > 36))
        err("int() base must be >= 2 and <= 36, or 0");

    size_t start = 0;
    bool neg = false;
    if (v[0] == '+' || v[0] == '-') { neg = (v[0] == '-'); start = 1; }
    std::string_view body = v.substr(start);
    if (body.empty())
        err("invalid literal for int() with base " + std::to_string(base) + ": '" + std::string(orig) + "'");

    // 前缀自动检测（Python 3.11 行为：base=10 也认前缀；显式 base 与前缀冲突 → ValueError）
    int32_t effBase = base;
    size_t bodyStart = 0;
    if (body.size() >= 2 && body[0] == '0') {
        char c = static_cast<char>(std::tolower(static_cast<unsigned char>(body[1])));
        int32_t want = 0;
        if (c == 'x') want = 16; else if (c == 'o') want = 8; else if (c == 'b') want = 2;
        if (want != 0) {
            if (effBase != 0 && effBase != want)
                err("invalid literal for int() with base " + std::to_string(base) + ": '" + std::string(orig) + "'");
            effBase = want;
            bodyStart = 2;
        }
    }

    std::string cstr(body.substr(bodyStart));
    if (cstr.empty())
        err("invalid literal for int() with base " + std::to_string(base) + ": '" + std::string(orig) + "'");
    errno = 0;
    char* end = nullptr;
    long long val = std::strtoll(cstr.c_str(), &end, effBase);
    bool consumed = (end == cstr.c_str() + cstr.size()) && end != cstr.c_str();
    if (!consumed || errno == ERANGE)
        err("invalid literal for int() with base " + std::to_string(base) + ": '" + std::string(orig) + "'");
    long long result = neg ? -val : val;
    if (result > INT32_MAX || result < INT32_MIN)
        err("int() overflow: '" + std::string(orig) + "'");
    return static_cast<int32_t>(result);
}

// ============================================================
// string_to_float — Python 风格 float(s)
// 支持 inf/infinity/nan（大小写不敏感）；ERANGE 溢出返回 ±inf（不报错）
// GC 安全策略同 string_to_int（GcRootHandle + 值拷贝）
// ============================================================
double string_to_float(GcString* s) {
    if (!s) throw make_value_error("could not convert string to float: <None>");
    aura_rt::GcRootHandle<GcString*> root(s);  // 绑定栈上指针变量，compact 时自动更新
    std::string input(s->view());
    std::string_view orig = input;   // 原样（错误文案保留输入空白）
    std::string_view v = input;
    // 批 F（F7 / CT_R3 §9.13，裁定 a）：两侧裁剪空白（对齐 Python 3 float()）
    //   `float(" 3.5 ")` / `float("+inf ")` / `float("\t-2.5\n")` 均可解析；
    //   旧实现 strtod 只接受前导空白，尾随空白 ⇒ ValueError（不对称）。
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.remove_prefix(1);
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.remove_suffix(1);
    auto err = [](const std::string& msg) -> void {
        throw make_value_error(msg.c_str());
    };
    if (v.empty()) err("could not convert string to float: '" + std::string(orig) + "'");

    size_t start = 0;
    bool neg = false;
    if (v[0] == '+' || v[0] == '-') { neg = (v[0] == '-'); start = 1; }
    // 特殊 token：inf / infinity / nan（大小写不敏感，可带符号）
    std::string lower(v.substr(start));
    for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower == "inf" || lower == "infinity") return neg ? -INFINITY : INFINITY;
    if (lower == "nan") return NAN;

    std::string cstr(v);
    errno = 0;
    char* end = nullptr;
    double val = std::strtod(cstr.c_str(), &end);
    bool consumed = (end == cstr.c_str() + cstr.size()) && end != cstr.c_str();
    if (!consumed)
        err("could not convert string to float: '" + std::string(orig) + "'");
    return val;   // ERANGE 溢出 → ±inf（Python 行为，不报错）
}

} // namespace aura_rt
