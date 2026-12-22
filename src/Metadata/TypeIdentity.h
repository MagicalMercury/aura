#pragma once
// ============================================================
// TypeIdentity.h — G3（FC4-4）类型/变体身份的统一解析入口
//
// 唯一身份表示 = SymbolKey（SymbolKey.h）。本头只做「拼写 / SemType / AST 访问链 →
// SymbolKey」的归一，不保存任何表；用户类型解析一律汇入
//   CrossModuleContext::resolveTypeName(fromPath, 拼写)
// （alias.Name / alias::Name / nsName::Name / 裸名 由 CrossModuleContext::resolve 统一归一）。
// 非用户模块（不在任何 ModuleSummary 里）的固定类型按既有单一约定给键：
//   · 内置接口（interfaces.aurai：Stringer / Comparable / Iterator）→ {"builtin:interfaces", name}
//     （与 SemAnalyzer::resolveTypeKey / ModuleSummaryBuilder 同口径）；
//   · BuiltinRegistry 内置类型（int/float/bool/string/None/Io/Path/channel/Optional/Any/...）
//     → {"builtin:types", Aura 名}（与 BuiltinRegistry 的单一类型名同源）。
//
// 消费方（同一同源入口）：
//   · Sema：SemAnalyzer::resolveTypeKey 在本地表命中之后落到本头（分析期本模块 summary
//     尚未发布 ⇒ 本地类型必须先在本地表命中，见 ImportProjection.cpp）；
//   · CodeGen：ModuleView::resolveTypeIdentity / CgModuleEnv::resolveTypeIdentity
//     （self summary 已发布，直接走 CrossModuleContext）。
// StmtMatch（N-33/N-34）与 Sema 穷尽性（StmtFlow/ExprInferMisc）都经本头按 SymbolKey 比对。
// ============================================================
#include "CrossModuleContext.h"
#include "SymbolKey.h"
#include "../AST/Expr.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Aura::meta {

// 内置（非用户模块）类型拼写 → 统一身份键；不是内置类型返回 nullopt。
inline std::optional<SymbolKey> builtinTypeIdentity(std::string_view spelling) {
    if (spelling.empty()) return std::nullopt;
    const std::string base(stripTypeArgsAndPtr(spelling));
    if (base.empty()) return std::nullopt;
    for (const auto& ai : BuiltinRegistry::get().auraiInterfaces())
        if (ai && ai->name == base) return SymbolKey{"builtin:interfaces", base};
    if (BuiltinRegistry::get().findType(base)) return SymbolKey{"builtin:types", base};
    return std::nullopt;
}

// 类型拼写 → 唯一身份（SymbolKey）：先内置约定，再用户模块（CrossModuleContext）。
// 返回 nullopt = 无法解析（例如 Sema 分析期的本模块类型——调用方须先走本地表，或
// 匿名 record / 未绑定泛型等非符号类型）。
inline std::optional<SymbolKey> resolveTypeIdentity(const CrossModuleContext& ctx,
                                                    const std::string& fromPath,
                                                    std::string_view spelling) {
    if (spelling.empty()) return std::nullopt;
    const std::string base(stripTypeArgsAndPtr(spelling));
    if (base.empty()) return std::nullopt;
    // ① 内置接口（既有 SemAnalyzer::resolveTypeKey 的最先判定，保持同名用户类型语义不变）
    for (const auto& ai : BuiltinRegistry::get().auraiInterfaces())
        if (ai && ai->name == base) return SymbolKey{"builtin:interfaces", base};
    // ② 用户模块/导入模块（唯一身份来源 = CrossModuleContext::resolveTypeName）
    if (auto k = ctx.resolveTypeName(fromPath, base)) return k;
    // ③ 内置类型（BuiltinRegistry 单一类型名；如 int/string/Io/Path/Optional/Any）
    if (BuiltinRegistry::get().findType(base)) return SymbolKey{"builtin:types", base};
    return std::nullopt;
}

// union 变体 SemType → 身份拼写（交给消费方解析器；Record → canonicalName（跨模块已带
//   alias:: / nsName::，由 CrossModuleContext 归一）、Enum → declModule.name（declModule
//   为别名或目标 nsName）、Interface → name、Prim/None → 内置 Aura 名、内置泛型名）。
//   匿名 record / 元组 / 未绑定泛型等返回 nullopt（调用方按既有 SemType 等价/C++ 拼写兜底）。
inline std::optional<std::string> typeIdentitySpellingOf(const SemType& t) {
    if (auto* r = dynamic_cast<const RecordSemType*>(&t)) {
        if (r->canonicalName.empty()) return std::nullopt;
        return r->canonicalName;
    }
    if (auto* e = dynamic_cast<const EnumSemType*>(&t)) {
        if (e->name.empty()) return std::nullopt;
        return e->declModule.empty() ? e->name : (e->declModule + "." + e->name);
    }
    if (auto* i = dynamic_cast<const InterfaceSemType*>(&t)) {
        if (i->name.empty()) return std::nullopt;
        return i->name;
    }
    if (auto* p = dynamic_cast<const PrimSemType*>(&t)) {
        switch (p->kind) {
            case PrimSemType::Int:    return std::string("int");
            case PrimSemType::Float:  return std::string("float");
            case PrimSemType::Bool:   return std::string("bool");
            case PrimSemType::String: return std::string("string");
        }
    }
    if (dynamic_cast<const NoneSemType*>(&t)) return std::string("None");
    if (auto* a = dynamic_cast<const AnySemType*>(&t)) {
        (void)a;
        return std::string("Any");
    }
    if (auto* g = dynamic_cast<const GenericSemType*>(&t)) {
        if (!g->name.empty()) return g->name;
    }
    return std::nullopt;
}

// 变体 SemType → 身份键（解析器由消费方注入；Sema 侧 = resolveTypeKey，CodeGen 侧 =
//   CgModuleEnv::resolveTypeIdentity；两者底层同一 CrossModuleContext 入口）。
template <typename ResolveFn>
inline std::optional<SymbolKey> typeIdentityOfSemType(const SemType& t, ResolveFn&& resolve) {
    auto sp = typeIdentitySpellingOf(t);
    if (!sp) return std::nullopt;
    return resolve(*sp);
}

// AST 成员访问 / 标识符链 → 点分拼写（`lib.Color.Red` → "lib.Color.Red"；`Color.Red` →
//   "Color.Red"；`Red` → "Red"）。非纯 Identifier/MemberAccess 链返回 nullopt。
inline std::optional<std::string> memberAccessSpelling(const ASTNode* e) {
    if (!e) return std::nullopt;
    if (auto* id = dynamic_cast<const Identifier*>(e)) return id->name;
    if (auto* ma = dynamic_cast<const MemberAccessExpr*>(e)) {
        auto base = memberAccessSpelling(ma->object.get());
        if (!base) return std::nullopt;
        return *base + "." + ma->member;
    }
    return std::nullopt;
}

// enum 变体访问归一（N-34，Sema enumVariantNameOfAccess/穷尽性 与 CodeGen StmtMatch
//   常量分支共用）：`lib.Color.Red` / `Color.Red` / `Red` 统一为「enum 的 SymbolKey +
//   变体名」。仅当访问链前缀解析出的 enum 身份 == 当前 matched enum 的身份（SymbolKey）
//   且末段是 en.variants 中的变体名时返回变体名，否则返回 ""。
//   resolveEnum：拼写 → SymbolKey（Sema 传 resolveTypeKey；CodeGen 传 CgModuleEnv::resolveTypeIdentity）。
template <typename ResolveEnum>
inline std::string enumVariantNameOfAccess(const EnumSemType& en, const ASTNode* e,
                                           ResolveEnum&& resolveEnum) {
    auto spelling = memberAccessSpelling(e);
    if (!spelling || spelling->empty()) return "";
    const std::size_t dot = spelling->rfind('.');
    if (dot == std::string::npos) {
        // 裸变体名（Parser 通常产出 TypePattern；此处兼容常量形态）：按变体表判定
        for (const auto& v : en.variants)
            if (v.name == *spelling) return v.name;
        return "";
    }
    const std::string accessEnum = spelling->substr(0, dot);
    const std::string member = spelling->substr(dot + 1);
    const std::string enSpelling =
        en.declModule.empty() ? en.name : (en.declModule + "." + en.name);
    const auto enKey = resolveEnum(enSpelling);
    const auto accKey = resolveEnum(accessEnum);
    if (!enKey || !accKey || !(*enKey == *accKey)) return "";
    for (const auto& v : en.variants)
        if (v.name == member) return v.name;
    return "";
}

} // namespace Aura::meta
