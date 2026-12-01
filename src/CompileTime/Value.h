// ============================================================
// feature-21 Phase 3 · S2：编译期值模型 Value / TypeInfo（header-only）
//
// 权威：change.md §4.4（`change.md:368-455`）
// 简报：scripts/f21_p3_s2_brief.md
//
// 约定：
//   - 仅数据 + 字面量构造 / 结构相等 / 调试输出，不含任何求值逻辑
//     （求值在 Evaluator/EvalPass，本批不接线）。
//   - `TypeInfo::params` 递归承载 List 元素 / Optional payload / Union 分支；
//     故类型信息可表达嵌套泛型（如 `Box<Box<int>>`）。
//   - `Value::type` 指向该值的递归类型信息（§4.6 `Evaluator::typeOf` 填充）。
// ============================================================

#pragma once
#include <cstdint>
#include <memory>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

#include "../AST/Stmt.h"      // BlockStmt / FunExpr 完整定义（shared_ptr 析构要求）

namespace Aura::ct {

// feature-21 Phase 6：`Aura{...}` 的类型名哨兵（1 字节 0x1f + "code"）。
// 定义在 Value.h 而非 Sentinel.h：equals/toString 是 inline 且在本文件内。
// ⚠️ 必须拆成 "\x1f" "code"：单个字面量里 `\x1fc` 会被当成一个十六进制转义（0x1fc 越界），
//    GCC 报 `hex escape sequence out of range`，实际只剩 0xfc + "ode"，与设计字节布局不符。
inline constexpr std::string_view kCodePrefix = "\x1f" "code";

struct TypeInfo {
    enum class Kind { Unknown, Int, Float, Bool, String, None,
                      List, Record, Enum, Optional, Union };
    Kind kind = Kind::Unknown;
    std::string name;                              // Record/Enum/Union 类型名
    std::vector<std::string> typeArgs;             // 泛型实参
    std::vector<std::shared_ptr<TypeInfo>> params; // List 元素 / Optional 元素 / Union 分支
};

struct Value {
    enum class Kind { Int, Float, Bool, String, None, List, Record, Enum,
                      Optional, Union };
    Kind kind = Kind::None;
    int64_t i = 0;
    double f = 0.0;
    bool b = false;
    std::string s;                       // String / Record/Enum/Union 类型名
    std::string variant;                 // Enum/Union 活动变体
    std::vector<Value> elems;            // List / Record 字段 / Optional payload / Union payload
    std::vector<std::string> names;      // Record 字段名
    std::shared_ptr<TypeInfo> type;      // 递归类型信息（3A）
    bool hasValue = false;               // Optional: present?
    // bug-121：容器身份（list / Optional）。>0 = 该容器值有独立身份；0 = 标量/无身份。
    // 只被编译期 `==` / `!=` 的身份比较消费；**不参与** `equals()`（结构比较）与 `toString()`。
    std::uint64_t ident = 0;

    // ---- feature-21 Phase 6（C1/H3）----
    std::shared_ptr<BlockStmt> code;      // 非空 = Code 值（kind=Record, s=kCodePrefix）
    std::shared_ptr<FunExpr>   funcBody;  // 仅 Target 值：`target.func` 的闭包（§B.3）

    static Value makeInt(int64_t v);
    static Value makeFloat(double v);
    static Value makeBool(bool v);
    static Value makeString(std::string v);
    static Value makeNone();
    [[nodiscard]] bool equals(const Value& other) const;
    [[nodiscard]] std::string toString() const;
};

inline Value Value::makeInt(const int64_t v)       { Value x; x.kind = Kind::Int;    x.i = v; return x; }
inline Value Value::makeFloat(const double v)      { Value x; x.kind = Kind::Float;  x.f = v; return x; }
inline Value Value::makeBool(const bool v)         { Value x; x.kind = Kind::Bool;   x.b = v; return x; }
inline Value Value::makeString(std::string v){ Value x; x.kind = Kind::String; x.s = std::move(v); return x; }
inline Value Value::makeNone()               { Value x; x.kind = Kind::None;   return x; }

inline bool Value::equals(const Value& o) const {
    if (kind != o.kind) return false;
    switch (kind) {
        case Kind::Int:    return i == o.i;
        case Kind::Float:  return f == o.f;
        case Kind::Bool:   return b == o.b;
        case Kind::String: return s == o.s;
        case Kind::None:   return true;
        case Kind::List:
        case Kind::Record:
        case Kind::Optional:
        case Kind::Union: {
            if (s == kCodePrefix) return ident == o.ident;      // feature-21 Phase 6：Code 按身份比较
            if (hasValue != o.hasValue || variant != o.variant || s != o.s) return false;
            if (elems.size() != o.elems.size() || names != o.names) return false;
            for (size_t k = 0; k < elems.size(); ++k)
                if (!elems[k].equals(o.elems[k])) return false;
            return true;
        }
        case Kind::Enum:   return s == o.s && variant == o.variant;
    }
    return false;
}

inline std::string Value::toString() const {
    switch (kind) {
        case Kind::Int:    return std::to_string(i);
        case Kind::Float:  return std::to_string(f);
        case Kind::Bool:   return b ? "true" : "false";
        case Kind::String: return s;
        case Kind::None:   return "None";
        case Kind::Enum:   return s + "." + variant;
        case Kind::List: {
            std::string out = "[";
            for (size_t k = 0; k < elems.size(); ++k) {
                if (k) out += ", ";
                out += elems[k].toString();
            }
            return out + "]";
        }
        case Kind::Record: {
            if (s == kCodePrefix) return "<Code>";               // feature-21 Phase 6：哨兵含 0x1f，诊断须显示 <Code>
            std::string out = s + "{";
            for (size_t k = 0; k < elems.size(); ++k) {
                if (k) out += ", ";
                out += (k < names.size() ? names[k] : std::string("?")) + "=" + elems[k].toString();
            }
            return out + "}";
        }
        case Kind::Optional:
            return (hasValue && !elems.empty()) ? ("some(" + elems.front().toString() + ")") : "none()";
        case Kind::Union:
            return elems.empty() ? ("<" + s + ">") : elems.front().toString();
    }
    return "";
}

} // namespace Aura::ct
