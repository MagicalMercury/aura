#pragma once
#include "CrossModuleContext.h"
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Aura {
struct ASTNode;
}
namespace Aura::meta {

class ModuleView {
public:
    ModuleView(const CrossModuleContext& ctx, std::string selfPath);

    const ModuleSummary& self() const;            // 必须存在（Sema 成功后才会进 CodeGen）
    const ModuleEntry& selfEntry() const;
    const std::string& selfPath() const { return selfPath_; }
    const std::vector<ImportEdge>& imports() const { return selfEntry().imports; }

    // 解析 / 可见性 / 拼写（固定 fromPath = selfPath_）
    std::optional<CrossModuleContext::Resolved> resolve(
        std::string_view name,
        CrossModuleContext::Space space = CrossModuleContext::Space::Any) const;
    std::optional<SymbolKey> resolveTypeName(std::string_view typeName) const;
    // G3（FC4-4）：类型拼写 → 唯一身份（SymbolKey）。唯一入口 meta::resolveTypeIdentity
    //   （CrossModuleContext::resolveTypeName + 内置类型/接口统一键）；alias.Name / alias::Name /
    //   ns::Name / 裸名由 SymbolKey 归一。CodeGen 侧的身份解析一律经此（不另造 map/表）。
    std::optional<SymbolKey> resolveTypeIdentity(std::string_view spelling) const;
    bool visible(const SymbolKey& key, bool comptime = false) const;
    bool visibleMethod(const std::string& ownerPath, const SymbolKey& recv,
                       const std::string& method) const;
    std::string cppName(const SymbolKey& key) const;
    const ModuleSummary* summaryOf(const SymbolKey& key) const;

    // 类型化查询（本地/导入/别名限定/裸名统一入口）
    const TypeFact* typeFact(std::string_view name) const;
    const FuncFact* funcFact(std::string_view name) const;
    bool isKnownTypeName(std::string_view name) const;   // A6 伪模板判据
    const MethodFact* method(std::string_view recvSpelling,
                             const std::string& methodName) const;
    const MethodFact* ctor(std::string_view typeSpelling) const;   // 构造器（isConstructor）
    std::vector<const ASTNode*> defaultsOfFunc(std::string_view callee) const;
    std::vector<const ASTNode*> defaultsOfCtor(std::string_view callee) const;
    std::vector<const ASTNode*> defaultsOfMethod(std::string_view recvSpelling,
                                                 const std::string& methodName) const;
    bool isCoroutineFunc(std::string_view callee) const;
    bool isCoroutineMethod(std::string_view recvSpelling,
                           const std::string& methodName) const;

    // 适配器（A2/A5）：委托 ctx.adapterOwner（唯一模块）+ 名字拼装
    const ModuleSummary* adapterOwner(const SymbolKey& rec, const SymbolKey& iface) const;
    bool adapterOwnedHere(const SymbolKey& rec, const SymbolKey& iface) const;
    std::string adapterCppName(const SymbolKey& rec, const SymbolKey& iface,
                               const std::string& method, bool wantImpl) const;
    // bug-215 ①：同一 record 的 impl 中出现**同裸接口名、不同接口身份**时，适配器名追加
    //   稳定的模块消歧段（`__<接口所属模块 C++ 身份>`）；无冲突返回空串（既有产物零漂移）。
    //   命名规则单一来源：struct 定义与全部引用点都从这里取（legacy 拼名点消费同一段）。
    std::string adapterDisambigSuffix(const SymbolKey& rec, const SymbolKey& iface) const;
    // bug-220（2026-12-20）：接口身份的模块消歧段（`__<safeName(nsName)>` 风格，与上面
    //   adapterDisambigSuffix 的模块段同源）。仅当同裸名多接口身份共用 AdapterRef trait
    //   命名时由 CodeGen 单一来源 helper 追加；无冲突不调用（既有产物零漂移）。
    std::string ifaceDisambigSegment(const SymbolKey& iface) const;
private:
    const CrossModuleContext* ctx_;
    std::string selfPath_;
};
} // namespace Aura::meta
