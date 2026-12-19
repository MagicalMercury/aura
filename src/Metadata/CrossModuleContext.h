#pragma once
#include "ModuleSummary.h"
#include "SymbolKey.h"
#include "DeclSymbols.h"
#include <cctype>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Aura::meta {

// 去首尾空白；剥掉顶层类型实参后缀（从第一个 '<' 起整段；无闭合则截到末尾）
// 与尾部 '*'（可多次）。CrossModuleContext::resolve / ModuleView::isKnownTypeName 共用。
inline std::string_view stripTypeArgsAndPtr(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))  s.remove_suffix(1);
    const std::size_t lt = s.find('<');
    if (lt != std::string_view::npos) s = s.substr(0, lt);
    while (!s.empty() && s.back() == '*') s.remove_suffix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))  s.remove_suffix(1);
    return s;
}

struct ImportEdge {
    std::string alias;        // 源码别名；空 = 非别名
    std::string targetPath;   // 用户模块；内置模块为空
    bool        isBuiltin = false;
    std::string builtinName;
    std::string nsName;       // 目标 C++ 命名空间（内置 = aura_rt::xxx）
    std::string moduleName;
};

struct ModuleEntry {
    ModuleId id;
    std::vector<ImportEdge> imports;   // 源码声明序（同 target 可多次）
    // feature-24 批 7（D1）：声明级符号（CT 可见性 / typeId 用；无 Sema 也能建立）。
    //   由 main / CompilationDriver 临时视图 / 测试 helper 在 buildDecls 前填好。
    std::vector<DeclSymbol> decls;
    std::unique_ptr<ModuleSummary> summary;  // Sema 成功后由主线程 publish；之前为空
    // P2-5（D1 诊断）：driver 在 buildDecls 时填入的源码文本（绝对路径文件的原文）。
    //   reportOrigin（§4.3）据此给 Diagnostic 快照 sourceLine；由 ModuleManager/读文件一次性取得。
    std::string source;
};

class CrossModuleContext {
public:
    // ---------- 构建（顺序固定，单线程写）----------
    // 拓扑层序 × 层内路径字典序确定后调用；builtin 伪模块排最前（见 §7）。
    void buildDecls(std::vector<ModuleEntry> entries);
    // 解析级：主线程按层发布；发布后只读（E1）
    const ModuleSummary* publish(std::unique_ptr<ModuleSummary> summary);

    // ---------- 只读查询（const；无懒缓存）----------
    const std::vector<ModuleEntry>& entries() const { return entries_; }
    const ModuleEntry* entry(const std::string& path) const;
    const ModuleSummary* summary(const std::string& path) const;
    const std::vector<ImportEdge>& importsOf(const std::string& path) const;
    const std::vector<DeclSymbol>& declsOf(const std::string& path) const;
    // 精确声明查找（不看可见性；无匹配返回 nullptr）。
    const DeclSymbol* findDecl(const std::string& path, const std::string& name,
                               std::initializer_list<DeclKind> kinds) const;

    // 可见性：唯一实现。runtime = 本模块全部 ∪ 直接 import 的「导出符号」
    //（导出策略 = !anyPublic || isPublic）；comptime = 本模块全部 ∪ 直接 import 的 public
    //   DeclSymbol（传递依赖不可见；builtin 按 D4：interfaces/builtin 恒可见，io 需直接 import io）。
    bool visible(const std::string& fromPath, const SymbolKey& key,
                 bool comptime = false) const;
    // feature-24 批 7（D2）：按 kind 过滤的可见声明集合（entries_ 序 × 模块内声明序）。
    std::vector<const DeclSymbol*> visibleDecls(
        const std::string& fromPath,
        std::initializer_list<DeclKind> kinds,
        bool comptime = true) const;
    // 同名可见声明全集（确定性序：builtin 固定序 → 用户 orderedModules 序 → 声明序）。
    std::vector<const DeclSymbol*> resolveAll(
        const std::string& fromPath, const std::string& name,
        std::initializer_list<DeclKind> kinds, bool comptime = true) const;
    // 方法可见性：ownerPath = 声明方法的模块；方法经 methodsByReceiver 索引定位，
    //   不扫全 methods 表（P1-8）。扩展方法（receiver 是导入类型）按 ImplFact 出口
    //   （裁定 ③：只允许 impl 形态；isExported(implIface 存在 & sig.isPublic)）。
    bool visibleMethod(const std::string& fromPath, const std::string& ownerPath,
                       const SymbolKey& receiver, const std::string& method) const;
    // 直接 import 的 target 路径集合 / 是否为本模块
    static bool isLocal(const std::string& fromPath, const SymbolKey& key);
    // feature-24 批 8（A11，D2）：`#base.member` 的 base → 直接 import 的用户模块路径。
    //   · 用户模块边中先按声明序找 `alias == base`（首个）；没有再找非别名 import 的
    //     `moduleName == base`（首个）；
    //   · builtin 边不参与（`#reflect` 由内建绑定优先单独处理）；
    //   · 未命中返回 nullopt。单一来源（Parser 不做 import 前瞻；求值期统一经此解析）。
    std::optional<std::string> importedUserModulePath(const std::string& fromPath,
                                                      const std::string& base) const;

    // 源码名解析：支持 "lib.Pt" / "lib::Pt" / 裸名（泛型实参后缀会被剥掉返回基名的 key）
    struct Resolved {
        SymbolKey key;
        SymbolKind kind = SymbolKind::Value;
        const ModuleSummary* module = nullptr;
        std::string cppName;       // 唯一 C++ 拼写（不含 * / 模板实参）
        std::string sourceName;    // 诊断拼写
        bool isLocal = false;
    };
    enum class Space { Any, Value, Type };
    std::optional<Resolved> resolve(const std::string& fromPath,
                                    std::string_view sourceName,
                                    Space space = Space::Any) const;
    // 只解析类型名（canonicalName 形态，含 "alias::Name<T>"）
    std::optional<SymbolKey> resolveTypeName(const std::string& fromPath,
                                             std::string_view typeName) const;

    // 唯一 C++ 拼写：本模块裸名；别名 import 用 alias::；否则目标 nsName::
    std::string cppName(const std::string& fromPath, const SymbolKey& key) const;

    // 适配器归属 = impl 方法声明所在模块（A2/A5 的唯一判据）。
    //   P1-5：同一 {record, iface} 在多个模块都有 ImplFact ⇒ 构建期报错
    //   （`duplicate impl of 'I' for 'R'`）；此时 adapterOwner 返回 nullopt，
    //   调用方（CodeGen/pre-CG 校验）按内部错误处理。
    const ModuleSummary* adapterOwner(const SymbolKey& record,
                                      const SymbolKey& iface) const;
    struct ImplConflict { SymbolKey record; SymbolKey iface; std::vector<Origin> origins; };
    // 主线程在全部 summary 发布后调用一次；发现跨模块重复 impl 返回冲突列表
    //   （main 用 reportOrigin 报诊断，报错则不进 CodeGen）。
    std::vector<ImplConflict> findImplConflicts() const;

    // 诊断源码文本（P2-5）：entry(path)->source；空 ⇒ 诊断只输出 file:line:col
    const std::string* sourceOf(const std::string& path) const;

    // 统一 typeId（P4；声明级构建时按确定序一次分配）：1 起连续，0 = 未知。
    //   `key` 仅 path+name：同名普通类型与 #type 并存时返回声明序首个；精确取用带 kind 重载。
    uint32_t typeId(const SymbolKey& key) const;
    uint32_t typeId(const SymbolKey& key, DeclKind kind) const;

private:
    bool isBuiltinPath(const std::string& path) const;
    bool builtinAccessible(const std::string& fromPath, const std::string& modulePath) const;
    bool declAccessible(const std::string& fromPath, const ModuleEntry& e,
                        const DeclSymbol& sym, bool comptime, bool runtimePolicy) const;
    std::vector<ModuleEntry> entries_;
    std::unordered_map<std::string, size_t> index_;
    std::unordered_map<std::string, uint32_t> typeIds_;
    std::unordered_map<std::string, uint32_t> typeIdsByKind_;
};

} // namespace Aura::meta
