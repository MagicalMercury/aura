#pragma once
// ============================================================
// CgModuleEnv — feature-24 批 4（plan §5.2）
//
// CodeGen 侧「模块事实」的唯一派生点 + 只读查询门面：
//   · 查询全部转发 `meta::ModuleView`（**不在 env 里再写一套名字解析**）；
//   · 批 4 的旧表 1–19 派生点；**批 6（D2/D3）已删除全部旧表**：`initFromSummary` 只绑定
//     视角与生成期 `declaredFunNames_`，其余查询按需从 `ModuleSummary`/`ModuleView` 派生
//     （见文件后半：9 个旧辅助迁入的新名查询 + 6 张旧表的精确等价派生查询）；
//   · 批 10-A 起 `initFromSummary(view, CgContext& c)` 传 `CgContext&`（原 `CodeGenerator&`）；
//     批 10-B 起 `CgModuleEnv` 实例由 `CodeGenerator::Impl` 持有（CgImpl.h）；
//     `view_` 由 `initFromSummary` 设置（可重复初始化）。
// ============================================================
#include "../Metadata/ModuleView.h"
#include "../Metadata/ModuleSummary.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Aura {

struct ASTNode;
struct EnumSemType;

struct CgContext;

class CgModuleEnv {
public:
    CgModuleEnv() = default;

    // 批 4 唯一派生点（清空并重建 CodeGenerator 的旧表 1–19；生成期状态不动）。
    // `view` 由 generate 入口按 xmod + self 路径构造；声明周期覆盖整个 generate 调用。
    void initFromSummary(const meta::ModuleView& view, CgContext& c);

    // ---- plan §5.2 的类型化查询（只读转发 ModuleView）----
    bool isCoroutineFn(const std::string& name) const;
    bool isCoroutineMethod(const std::string& recvSpelling, const std::string& method) const;
    bool isKnownTypeName(const std::string& name) const;
    const meta::MethodFact* method(const std::string& recvSpelling, const std::string& name) const;
    std::vector<const ASTNode*> defaultsOf(const std::string& callee) const;
    std::vector<const ASTNode*> defaultsOfMethod(const std::string& recvSpelling,
                                                 const std::string& method) const;
    const meta::TypeFact* typeFact(const std::string& spelling) const;
    bool isGcUClosureReturning(const std::string& fn) const;
    bool isAliasRetTransparent(const std::string& fn) const;
    std::string cppNameOf(const meta::SymbolKey& key) const;
    std::string adapterCppName(const meta::SymbolKey& rec, const meta::SymbolKey& iface,
                               const std::string& method, bool wantImpl) const;
    bool adapterOwnedHere(const meta::SymbolKey& rec, const meta::SymbolKey& iface) const;

    // ---- 批 4 过渡辅助（CodeGen 既有查询点/派生内部使用；不另造名字解析）----
    const meta::ModuleView* view() const { return view_; }
    const meta::ModuleSummary* summaryOfPath(const std::string& path) const;
    const meta::FuncFact* funcFact(const std::string& spelling) const;
    std::vector<const ASTNode*> defaultsOfFunc(const std::string& callee) const;
    std::vector<const ASTNode*> defaultsOfCtor(const std::string& typeSpelling) const;

    // ---- feature-24 批 5（A3/A4/B8）：形参事实 / 接口形参 / 方法构造器统一查询 ----
    // 形参 C++ 类型列表（`ParamFact::typeAst` + 既有 mapType；未绑定泛型保留裸名 T，
    //   与批 4 旧表 6/7 逐字同口径；不折叠成 auto）。
    std::vector<std::string> paramCppTypesOf(const meta::CallableFact& sig) const;
    // 方法/构造器/函数形参 C++ 类型（本地/导入统一；方法另回退内置接口 auraiInterfaces）
    std::vector<std::string> methodParamCppTypes(const std::string& recvSpelling,
                                                 const std::string& method) const;
    std::vector<std::string> ctorParamCppTypes(const std::string& typeSpelling) const;
    std::vector<std::string> funcParamCppTypes(const std::string& callee) const;
    // 接口形参位置表：`ParamFact::ifaceSpelling` 优先；为空时回退 typeAst NamedType 判据
    //   （内置泛型接口 Iterator/Comparable 的 SemType 是 GenericSemType ⇒ ifaceSpelling 空）
    std::vector<std::pair<size_t, std::string>> ifaceParamsOf(const meta::CallableFact& sig) const;
    std::vector<std::pair<size_t, std::string>> methodIfaceParams(const std::string& recvSpelling,
                                                                  const std::string& method) const;
    std::vector<std::pair<size_t, std::string>> funcIfaceParams(const std::string& callee) const;

    // G3（FC4-4）：类型拼写 → 唯一身份（SymbolKey）。唯一入口 meta::resolveTypeIdentity
    //   （ModuleView::resolveTypeIdentity → CrossModuleContext::resolveTypeName + 内置统一键）；
    //   alias.Name / alias::Name / nsName::Name / 裸名均由 SymbolKey 归一。StmtMatch 的 union
    //   变体/枚举变体身份与其它 CodeGen 消费点一律经此（mapNamedType 只留作 C++ 拼写输出）。
    std::optional<meta::SymbolKey> resolveTypeIdentity(const std::string& spelling) const;

    // A2/A5：适配器身份查询（record/iface 源码拼写 → SymbolKey → adapterOwner）。
    //   `resolved` = rec/iface 均解析到身份键；`hasOwner` = 恰有一个 impl 声明模块；
    //   `ownedHere` = 该模块是本模块；`cppName` = `ModuleView::adapterCppName` 全名
    //   （wantImpl 时带 `::methodImpl`；0/多 owner 为空串，由调用方按旧路径/内部错误处理）。
    struct AdapterRef {
        bool resolved = false;
        bool hasOwner = false;
        bool ownedHere = false;
        std::string cppName;
        // bug-215 ①：解析到的身份键（缓存键 / 消歧段查询用；resolved 时恒有值）
        std::optional<meta::SymbolKey> recKey;
        std::optional<meta::SymbolKey> ifaceKey;
        // bug-215 ①：仅冲突时非空的适配器名消歧段（由 ModuleView 单一来源给出）
        std::string disambigSuffix;
    };
    AdapterRef adapterRef(const std::string& recSpelling, const std::string& ifaceSpelling,
                          const std::string& method, bool wantImpl) const;
    // bug-215 ①：适配器去重键 = {record, iface} 身份（不再用 record + 裸接口名拼接）
    [[nodiscard]] std::string adapterCacheKey(const std::string& recSpelling,
                                              const std::string& ifaceSpelling) const;
    // bug-215 ①：仅冲突时的适配器名消歧段（无冲突返回空串；legacy 拼名点同源消费，
    //   保证「无冲突产物逐字节不变、有冲突定义与全部引用同一名字」）
    [[nodiscard]] std::string adapterDisambigSuffix(const std::string& recSpelling,
                                                    const std::string& ifaceSpelling) const;
    // bug-220（2026-12-20）：接口拼写 → **接口身份键**（`id:<modulePath>\x1f<name>`；
    //   内置接口回退 `id:builtin:interfaces\x1f<name>`；解析失败回退 `sp:<拼写>`）。
    //   AdapterRef trait 的 needed/emitted 集合与「同裸名多身份」冲突判定都按此键。
    [[nodiscard]] std::string ifaceIdentityKey(const std::string& ifaceSpelling) const;
    // bug-220：接口身份的模块消歧段（`__<safeName(nsName)>` 风格，与 impl 适配器
    //   `adapterDisambigSuffix` 同源）；供 AdapterRef trait 名仅冲突时追加。
    [[nodiscard]] std::string ifaceTraitSegment(const std::string& ifaceSpelling) const;
    // impl 声明携带的接口类型实参（ImplFact.implDecl->implTypeArgs → C++ 串；泛型接口
    //   适配器实例化用：`impl Comparable<Pt>` → {"Pt*"}；非泛型/未命中返回空）。
    std::vector<std::string> implTypeArgsOf(const std::string& recSpelling,
                                            const std::string& ifaceSpelling) const;
    // FC4-5（N-06）：接口的适配器方法名（非默认/非 CppBridge 方法）——导入接口按 summary
    //   MethodFact 判定，内置接口回退 auraiInterfaces AST。供 importer TU 为依赖模块
    //   持有的 impl 发射 AdapterRef trait 特化（转发的 `methodImpl` 面）。
    std::vector<std::string> adapterImplMethodsOf(const std::string& ifaceSpelling) const;
    // 导入模块导出的类型/函数/构造器/接口查询（等价旧 `exports->types/funcs/ctors` 口径）
    const meta::TypeFact* exportedTypeFromPath(const std::string& path,
                                               const std::string& local) const;
    const meta::FuncFact* exportedFuncFromPath(const std::string& path,
                                               const std::string& local) const;
    bool hasExportedCtorFromPath(const std::string& path, const std::string& typeLocal) const;
    bool isExportedIfaceFromPath(const std::string& path, const std::string& local) const;

    // ============================================================
    // feature-24 批 6（D1）：原 CodeGenerator 9 个跨模块辅助迁入（单源；旧名已删）
    //   语义逐字沿用批 5（输出零漂移）；本地生成期状态（declaredFunNames_ /
    //   callableObjVars_ 等）通过 friend 读 cg_ 现场状态。
    // ============================================================
    struct AdapterName {
        std::string bare;
        std::string ns;
        [[nodiscard]] std::string full() const {
            return ns.empty() ? bare : (ns + "::" + bare);
        }
    };
    [[nodiscard]] std::string bareSymbolNs(const std::string& name) const;
    [[nodiscard]] std::string bareCtorNs(const std::string& name) const;
    [[nodiscard]] std::string bareTypeCppName(const std::string& name) const;
    [[nodiscard]] std::string recordNsOf(const std::string& recName) const;
    [[nodiscard]] std::string recordClassName(const std::string& canonicalName) const;
    [[nodiscard]] std::string enumNsOf(const std::string& enumName) const;
    [[nodiscard]] std::string enumShellName(const EnumSemType& en) const;
    [[nodiscard]] std::string implAdapterFullName(const std::string& recordKey,
                                                  const std::string& ifaceName) const;
    [[nodiscard]] AdapterName adapterNameFor(const std::string& recordKey,
                                             const std::string& ifaceName) const;

    // ============================================================
    // feature-24 批 6（D2）：6 张旧表的精确等价派生查询（不存成员表，按需从 summary 派生）
    // ============================================================
    // 旧 importedEnumNames_：源码限定拼写（alias.name / moduleName.name）是否为导入 enum
    [[nodiscard]] bool isImportedEnumSpelling(const std::string& qualified) const;
    // 旧 recordMethods_：本模块方法名集合（仅自模块 MethodDecl 声明的方法，不含构造器）
    [[nodiscard]] bool hasLocalRecordMethod(const std::string& recvSpelling,
                                            const std::string& method) const;
    // 旧 recordMethodIface_ 的键存在性：本模块是否有该 receiver 拼写的 impl 方法体
    [[nodiscard]] bool localRecordHasImpl(const std::string& recvSpelling) const;
    // 旧 adapterImplDeclared_：键 = `receiverType + "." + methodName`
    [[nodiscard]] bool adapterImplDeclaredFor(const std::string& recvDotMethodKey) const;
    // 旧 fnThrows_：仅本模块函数/方法条目；nullopt = 旧表 miss（调用方按「可抛」保守处理）
    [[nodiscard]] std::optional<bool> localFuncThrows(const std::string& name) const;
    [[nodiscard]] std::optional<bool> localMethodThrows(const std::string& recvSpelling,
                                                        const std::string& method) const;
    // 旧 interfaceImplementations_：按旧 std::map 遍历序（rec 字典序 → iface 字典序）展平
    struct ImplEntry {
        std::string recordKey;
        std::string ifaceSpelling;
        std::vector<std::string> ifaceArgs;
    };
    [[nodiscard]] std::vector<ImplEntry> implEntries() const;
    [[nodiscard]] bool implEntryExists(const std::string& recordKey,
                                       const std::string& ifaceSpelling) const;

private:
    // bug-215 ①：record/iface 拼写 → 身份键（adapterRef / adapterCacheKey /
    //   adapterDisambigSuffix 共用；内置接口回退 {"builtin:interfaces", name}）
    bool resolveAdapterKeys(const std::string& recSpelling, const std::string& ifaceSpelling,
                            std::optional<meta::SymbolKey>& recKey,
                            std::optional<meta::SymbolKey>& ifaceKey) const;
    // bug-220：接口拼写 → 身份键（resolveAdapterKeys / ifaceIdentityKey / ifaceTraitSegment 共用）
    std::optional<meta::SymbolKey> resolveIfaceKey(const std::string& ifaceSpelling) const;
    const meta::ModuleView* view_ = nullptr;
    const meta::CrossModuleContext* xmod_ = nullptr;
    CgContext* C_ = nullptr;
};

} // namespace Aura
