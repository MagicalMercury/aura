#pragma once
// ============================================================
// SymbolKey — 跨模块符号的唯一身份
//
// 规则：
//   1. 身份 = { 模块源文件路径, 模块内本地名 }；不含 import 别名、不含 C++ 命名空间。
//   2. `alias.name` / `alias::name` / `ns::name` 都是「拼写」，只能由 SymbolSpeller
//      或 CrossModuleContext::cppName 产出；判等、查表、查重一律用 SymbolKey。
//   3. 别名 import 与非别名 import 在身份层无区别；同一依赖可有多个别名（A9）。
// ============================================================
#include <compare>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace Aura::meta {

struct ModuleId {
    std::string path;        // 源文件绝对路径（与 ModuleManager::modules_ 的键同一字符串）
    std::string moduleName;  // Aura 模块名（诊断/元数据）
    std::string nsName;      // 生成的 C++ 命名空间（aura_mod_xxx）
    uint32_t    order = 0;   // orderedModules 下标（层序 × 字典序）
    bool operator==(const ModuleId&) const = default;
};

struct SymbolKey {
    std::string modulePath;
    std::string name;        // 模块内本地名（类型/函数/接口/方法宿主/编译期符号）
    bool operator==(const SymbolKey&) const = default;
    auto operator<=>(const SymbolKey&) const = default;
};

struct SymbolKeyHash {
    size_t operator()(const SymbolKey& k) const noexcept {
        const size_t h1 = std::hash<std::string>{}(k.modulePath);
        const size_t h2 = std::hash<std::string>{}(k.name);
        return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
    }
};

enum class SymbolKind { Value, Type, Method, Ctor, CtFun, CtType, CtConst };

// 源码里的一条 import 绑定；同一 target 可按不同别名出现多次。
struct ImportBinding {
    std::string alias;        // 空 = 非别名 import
    std::string targetPath;   // 用户模块：绝对路径（与 ModuleId::path 同串）
    bool        isBuiltin = false;
    std::string builtinName;  // 内置模块名（io / path / interfaces / builtin …）
};

// 唯一允许拼「模块前缀 + 名字」字符串的出口
struct SymbolSpeller {
    static std::string dot(const std::string& alias, const std::string& local) {
        return alias.empty() ? local : alias + "." + local;
    }
    static std::string colon(const std::string& alias, const std::string& local) {
        return alias.empty() ? local : alias + "::" + local;
    }
    static std::string cpp(const std::string& nsName, const std::string& local) {
        return nsName.empty() ? local : nsName + "::" + local;
    }
    static std::string diagnostic(const std::string& moduleName, const std::string& local) {
        return moduleName.empty() ? local : moduleName + "." + local;
    }
};

} // namespace Aura::meta
