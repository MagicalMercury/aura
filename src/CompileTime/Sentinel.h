#pragma once
// feature-21 Phase 5c：哨兵前缀的统一处理（B1/N5/F6/Y11）。
// `\x1f` 为 1 字节；前缀长度一律用 `.size()`，禁止手算（B1 的 11/9 错误即手算所致）。
#include <string>
#include <string_view>

#include "Value.h"

namespace Aura::ct {

inline constexpr std::string_view kMetaPrefix    = "\x1fmeta.";     // 1 + 5
inline constexpr std::string_view kReflectPrefix = "\x1freflect.";  // 1 + 8 = 9

inline std::string sentinelStrip(const std::string_view s, const std::string_view prefix) {
    return s.rfind(prefix, 0) == 0 ? std::string(s.substr(prefix.size())) : std::string(s);
}

// 元数据实例的内部名 "\x1fmeta.<T>" → "<T>"（幂等：无前缀原样返回）
// feature-21 Phase 6：`\x1fcode` → "Code"（Code 值不是元数据实例，但对外名同走此路）。
inline std::string stripMeta(const std::string& s) {
    if (s == kCodePrefix) return "Code";
    return sentinelStrip(s, kMetaPrefix);
}

// 编译期 reflect 视图的内部名：覆盖**所有** `\x1freflect.*`，并含裸 `\x1freflect`（F6）。
//   "\x1freflect"       → "reflect"          （`#reflect` 对象本身）
//   "\x1freflect.Type"  → "reflect.Type"
//   其它                → stripMeta(s)        （`\x1fmeta.*` 保持旧行为）
inline std::string reflectViewTypeName(const std::string& s) {
    if (s == "\x1freflect") return "reflect";
    if (s.rfind(kReflectPrefix, 0) == 0)
        return "reflect." + std::string(s.substr(kReflectPrefix.size()));
    return stripMeta(s);
}

// 编译期值的「原值文本」（与 5b 的 MetaCollect::literalText 逐字一致；N5：inline 定义）
inline std::string literalText(const Value& v) {
    switch (v.kind) {
        case Value::Kind::String: return v.s;          // 原值；emit 时 lit() 转义一次
        case Value::Kind::Int:    return std::to_string(v.i);
        case Value::Kind::Bool:   return v.b ? "true" : "false";
        default: return "";                            // 复杂值：留空（后续扩展）
    }
}

} // namespace Aura::ct
