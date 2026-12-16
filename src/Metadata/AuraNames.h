#pragma once
// ============================================================
// AuraNames — 纯命名工具（从 CodeGenerator 移出）
//
// safeName / escapeStringLiteral 的唯一实现；CodeGenerator 的同名静态成员保留转发。
// ============================================================
#include <string>

namespace Aura::meta {

struct AuraNames {
    static std::string safeName(const std::string& name);
    static std::string escapeStringLiteral(const std::string& s);
};

} // namespace Aura::meta
