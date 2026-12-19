#pragma once
// ============================================================
// BuiltinModules —— builtin 伪模块条目（feature-24 批 7 / D4，plan §7.6）
//
// 固定顺序：builtin:interfaces → builtin:builtin → builtin:io（排在最前）。
// 从 BuiltinRegistry 保留的 .aurai 声明构造 `DeclSymbol` 与最小 `ModuleSummary`
// （CT 所需 facts；不做 Sema/CodeGen 的完整语义化）。
// ============================================================
#include "CrossModuleContext.h"

#include <string>
#include <vector>

namespace Aura::meta {

// 三个内置伪模块条目（顺序：builtin:interfaces, builtin:builtin, builtin:io）。
std::vector<ModuleEntry> makeBuiltinModuleEntries();
// 把三个内置伪模块插到 entries 最前（其余顺序不变）。
void prependBuiltinModuleEntries(std::vector<ModuleEntry>& entries);
bool isBuiltinModulePath(const std::string& path);

} // namespace Aura::meta
