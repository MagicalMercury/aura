#pragma once
// ============================================================
// DeclSymbols —— 声明级符号（feature-24 批 7 / P4-1，plan §7.1）
//
// 声明级（CT、无 Sema）顶层符号集合：每个模块按 `program.decls` 声明序产出一组
// `DeclSymbol`，挂在 `ModuleEntry::decls`。跨模块身份与 `ModuleSummary` 共用
// `SymbolKey`（`{modulePath, 本地名}`）。
//   · 普通运行期声明与 `#` 家族（`#fun` / `#type` / `#const` / `#X` 方法）分别给出 kind；
//   · 构造器不入（与 DeclIndex 既有口径一致）；
//   · 方法 key.name = 方法名（receiver 信息保留在 `decl` 上，按需 dynamic_cast 取）。
// ============================================================
#include "SymbolKey.h"
#include "ModuleSummary.h"   // Origin

#include <cstdint>
#include <string>
#include <vector>

namespace Aura {
struct Decl;
struct Program;
} // namespace Aura

namespace Aura::meta {

enum class DeclKind { Type, Enum, Interface, CtType, Fun, CtFun, Method, CtMethod, CtConst };

struct DeclSymbol {
    SymbolKey key;
    DeclKind kind = DeclKind::Type;
    bool isPublic = false;
    const Decl* decl = nullptr;   // AST 指针（消费者按需 dynamic_cast）
    Origin origin;
};

// 按 program.decls 声明序产出顶层符号。
//   TypeDecl（enum 判为 Enum，否则 Type）、InterfaceDecl、MetaTypeDecl、FunDecl
//   （isComptime → CtFun）、MethodDecl（非构造器；`#X` 接收者 → CtMethod）、
//   HashConstDecl（`#const` → CtConst）。
std::vector<DeclSymbol> collectDeclSymbols(const ModuleId& id, const Program& program);
// 已持有声明指针序列（BuiltinRegistry 的 aurai 声明）时的重载（同序、同分类）。
std::vector<DeclSymbol> collectDeclSymbolsFromDecls(const ModuleId& id,
                                                    const std::vector<const Decl*>& decls);

} // namespace Aura::meta
