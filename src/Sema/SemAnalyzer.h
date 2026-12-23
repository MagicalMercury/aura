#pragma once

#include "../AST/ASTNode.h"
#include "../AST/Expr.h"
#include "../AST/Stmt.h"
#include "../AST/Type.h"
#include "SemType.h"
#include "Symbol.h"
#include "SymbolTable.h"
#include "BuiltinRegistry.h"
#include "../Diag/DiagnosticEngine.h"
#include "../Metadata/SymbolKey.h"   // feature-24 批 3：身份键（A7/A8/A14）
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace Aura {

// feature-21 Phase 4a §5.1：元数据登记表 / 挂载表（定义在 Aura::ct）。
namespace ct {
class MetaRegistry;
class MountTable;
struct MountRecord;   // feature-21 Phase 5c（5c-4）：`#where` 消费（定义在 CompileTime/MountTable.h）
struct ByResult;      // 同上：`by #f` 谓词求值结果（findByResult 返回值）
// feature-21 Phase 7（终审 P0-4）：`by #f`（S3）注入的编译期依赖。
class DeclIndex;
class TypeIndex;
class Evaluator;
struct FunInfo;
} // namespace ct

// feature-24 批 2（P2-1）：跨模块元数据（影子；不切 importExports/extractExports）
namespace meta {
struct ModuleSummary;
struct CallableFact;
class ModuleSummaryBuilder;
class CrossModuleContext;
} // namespace meta

// feature-24 批 3（A14）：显式 impl 记录（Sema 身份表用 SymbolKey 接口身份）。
//   feature-24 批 6：旧 ImplRec（字符串 iface）与 ImplRec.h 已随 ModuleExports 删除；
//   ImplRef 只用于 Sema 内部 recordImplIfaces_。
struct ImplRef {
    meta::SymbolKey iface;              // 解析后的接口身份键
    const MethodDecl* implDecl = nullptr; // 携带 implTypeArgs 的 AST 节点（常驻）
};

// ============================================================
// SemAnalyzer — 语义分析器（类型检查 + 符号解析）
//
// 两遍扫描：
//   第 1 遍：声明所有顶层符号（类型、接口、函数签名）
//   第 2 遍：检查函数/方法体（表达式类型推断、返回检查等）
// ============================================================

class SemAnalyzer {
public:
    explicit SemAnalyzer(DiagnosticEngine& diag);
    // feature-21 Phase 7（S3）：`unique_ptr<ct::Evaluator>` 是不完整类型 ⇒ 析构必须
    // 显式声明、定义放 .cpp（那里 Evaluator.h 已可见）。
    ~SemAnalyzer();

    // 主入口：分析整个程序，返回是否有错误
    [[nodiscard]] bool analyze(const Program& program);

    // feature-24 批 5：`#Io{ sync = true }` 函数级 io 同步事实（`#type Io` 是普通元数据，
    //   在 `checkMetaMounts` 中按「与 BuiltinRegistry 内置 Io MetaTypeDecl 同一指针」识别；
    //   ModuleSummaryBuilder 读取本集合填 `CallableFact::ioSync`；CoroAnalysis/CodeGen
    //   只读 summary 事实，不再读挂载表）。每次 analyze 入口清空。
    //   （旧 `#io.sync = true` 指令与 `ioSync_` 模块级开关已在 feature-24 批 5 删除。）

    // feature-21 Phase 4a §5.1：元数据上下文注入（main / 测试 driver 在 EvalPass 之后调用）。
    // `checkMetaMounts` 只消费本模块的挂载记录（多文件下每模块一个 SemAnalyzer）。
    void setMetaContext(const ct::MetaRegistry* reg, const ct::MountTable* mounts,
                        std::string modulePath);

    // feature-21 Phase 7（S3）：`by #f` 的编译期依赖注入（main / 测试 driver 在 EvalPass 之后调用）。
    // 索引只读共享；`Evaluator` 每模块一个（Sema 并行安全）。`modulePath` 同时赋给
    // `modulePath_`（`typeIndex_->find(name, modulePath_)` 与 `ctIndex_->fun` 的查询键）。
    void setComptimeDeps(const ct::DeclIndex* idx, const ct::TypeIndex* ti,
                         std::string modulePath);

    // ============ 跨模块导入/导出（Phase A；feature-24 批 3：导入改走 Context 投影）============
    // 旧 `importExports(alias, ModuleExports)` 已在批 3 删除；导入由 analyze() 内的
    // installImports()（src/Sema/ImportProjection.cpp）从 ModuleSummary 投影。
    // feature-24 批 6：旧 `extractExports()` 已删除（唯一消费者 main 的 exports 填充已删）。

    // ============ feature-24 批 2（P2-1）：跨模块元数据（影子）============
    // 注入只读上下文（批 2 只保存指针/路径，不切 importExports；批 3 才切换导入）。
    void setCrossModule(const meta::CrossModuleContext* ctx, std::string modulePath);
    // 构建本模块的 ModuleSummary（Sema 成功后由主线程调用；xmod_ 为空或 entry 缺失返回空）
    [[nodiscard]] std::unique_ptr<meta::ModuleSummary> buildSummary(const Program& program) const;

    // feature-13 C0-5 (2026-09-17): register `import <builtin> as <alias>`
    // mappings so that alias-qualified calls (`p.new(...)`, `m.sqrt(...)`)
    // resolve to the real builtin module. Builtin modules are not registered
    // in the symbol table (see inferMethodCall's BuiltinRegistry branch), so
    // the alias must be translated to the real module name at that query.
    void registerBuiltinImportAliases(const Program& program);

    // 导入投影辅助（feature-24 批 3）：将一个导出函数/构造函数导入为 Function 符号。
    //   第二参改为 CallableFact（ModuleSummary）——类型经 TypeProjector 投影。
    void importFuncSymbol(const std::string& name, const meta::CallableFact& f,
                          const meta::ImportBinding& bind);

    // 错误列表
    const std::vector<std::string>& errors() const { return diag_.errorMessages(); }

private:
    // ============ 错误记录 ============
    void error(const ASTNode& node, const std::string& msg);
    // 兼容 DiagnosticEngine 的同名带 hint 形态（无错误码 + 修复提示；
    // 用于联合类型收窄等"信息完整但缺指引"的诊断，输出附 "= help: ..." 行）
    void error(const ASTNode& node, const std::string& msg, const std::string& hint);
    void error(const ASTNode& node, DiagCode code, const std::string& msg, const std::string& hint = "");
    void error(int line, int col, const std::string& msg);
    void error(int line, int col, DiagCode code, const std::string& msg, const std::string& hint = "");

    // ============ feature-24 批 3（P2-2）：ImportProjection + 身份键 ============
    // 从 xmod_ 的 importsOf(modulePath_) 一次性投影导入（analyze() 开头调用；不再 importExports）。
    void installImports();
    // 投影一个依赖模块的 ModuleSummary 到本模块符号表/身份表（bind.alias 可空/别名/多别名）。
    void projectModule(const meta::ModuleSummary& src, const meta::ImportBinding& bind);
    // 裁定 ①（非别名同名导入）：返回 true = 允许定义；false = 已报错误（先到先得、跳过）。
    bool importNameAllowed(const std::string& name, const meta::ImportBinding& bind);
    // ImportBinding.targetPath → 目标模块名（xmod entry 取不到时回退路径）；诊断/来源表用
    [[nodiscard]] std::string targetModuleName(const meta::ImportBinding& bind) const;
    // 身份键解析：本地类型/接口 → {modulePath_, name}；内置接口 → {"builtin:interfaces", name}；
    // 导入/别名拼写 → xmod_->resolveTypeName；解析失败 → nullopt（不崩、不误匹配）。
    [[nodiscard]] std::optional<meta::SymbolKey> resolveTypeKey(std::string_view spelling) const;
    // 接口类型名的泛型形参表（feature-24 批 11-FIX）：符号表命中优先（本地裸名 / 别名
    //   `alias.Shape`）；非别名导入的投影名 `aura_mod_x.Shape` 符号表查不到 ⇒ 经身份键
    //   回退 summary 的 TypeFact::typeParams。供接口方法调用点的泛型代换/自由泛型判定共用。
    [[nodiscard]] std::vector<std::string> ifaceTypeParamsOfName(const std::string& ifaceName) const;
    // impl 记录键归一：先按 recordTypeKey 取底层 Record/Enum canonicalName（处理本地
    //   `type AliasP = P` 的别名形态），再 resolveTypeKey；导入 canonicalName `a::B` 走后者。
    [[nodiscard]] std::optional<meta::SymbolKey> resolveImplRecordKey(const std::string& typeName) const;
    [[nodiscard]] bool isBuiltinIfaceName(std::string_view name) const;
    // 按已解析的 receiver 键取方法签名表（本地 typeMethods_ / 跨模块 importedMethods_）。
    [[nodiscard]] const std::vector<InterfaceSemType::MethodSig>*
    findMethodsByReceiver(const meta::SymbolKey& key) const;
    // 泛型 receiver 的形参表（canonicalName 含 '<' 时）：本地 symtab_ → 导入 summary
    //   TypeFact::typeParams → 旧 symtab_ 前缀回退（A8：lib::Stack / lib.Stack 归一）。
    [[nodiscard]] std::vector<std::string> receiverTypeParamsOf(const std::string& canonicalName) const;
    // 诊断/旧 CodeGen 导出用拼写：本地/内置 → name；导入别名 → alias + (dot ? "." : "::")
    // + name；非别名 → name；找不到 import 边 → name。
    [[nodiscard]] std::string displayTypeKey(const meta::SymbolKey& key, bool dotSep = false) const;
    // N4：与 ModuleSummary::isExported 同式（单一真源）
    [[nodiscard]] bool isExportedSymbol(bool isPublic) const { return !hasAnyPub_ || isPublic; }
    // P0-2：导出默认值可移植性检查（analyze() 末尾、CT 展开之后）
    void checkExportedDefaults(const Program& program);

    // ============ 语义类型工具 ============
    // AST 类型 → 语义类型
    [[nodiscard]] std::unique_ptr<SemType> resolveType(const TypeExpr& astType);
    [[nodiscard]] std::unique_ptr<SemType> resolveNamedType(const std::string& name) const;

    // 从 Aura 类型名构造 SemType（int→intType；其他注册类型→GenericSemType；None/未知→Error）
    [[nodiscard]] std::unique_ptr<SemType> semTypeFromAuraName(const std::string& name) const;
    // 从 C++ 类型名映射回 Aura SemType（供 resolvedName 元素类型提取）
    [[nodiscard]] std::unique_ptr<SemType> semTypeFromCppName(const std::string& cppName) const;
    // 从"C++ 名 / resolvedName"反解并实例化用户泛型 record（problem.txt 条目 A/B 共享
    // 工具）：输入如 "Tree<int32_t>*" / "Tree<int32_t>" / "Node"——剥尾 '*' 后提取基名
    // （符号表键）查 TypeAlias→RecordSemType 原始定义，含 '<' 时从 <...> 提取实参按
    // typeParams 位置替换形参（仿 applyTypeArgs），再 sealSelfRefs 标注自引用（深层递归
    // 再走 isAssignable 展开必需）。返回实例化 RecordSemType；无法反解（非 record 别名 /
    // 未注册 / 内置泛型）返回 nullptr。
    [[nodiscard]] std::unique_ptr<RecordSemType>
    instantiateUserRecordFromCppName(const std::string& rawName) const;

    // 联合变体是否 GC 不安全（P0 防崩：含堆联合禁止走 std::variant，见 plan/联合类型GC安全问题.md §4.1）
    // 判定目的与 CodeGen isHeapSemType 不同：isHeapSemType 判"要不要根保护"，
    // 本函数判"该值放 std::variant 内部是否 GC 可达"（对 function/接口结论相反是正确）。
    [[nodiscard]] static bool unionVariantGcUnsafe(const SemType& t);

    // 变体能否安全存入 aura_rt::Variant<T...> storage_（P3b 收窄后的声明期 P0 判定）：
    // 仅 function（std::function 值）/嵌套 union（未扁平化）不可存；其余含堆变体
    // （string/record/list/optional/接口视图）由 descForI 指针/视图追踪放行（variant.h）。
    // substitute 泛型实例化二次检查（P3c）必须复用本判定而非 unionVariantGcUnsafe，
    // 保证泛型实例化形态与非泛型声明形态行为一致（bug-65）。
    [[nodiscard]] static bool variantStorageUnsafe(const SemType& t);

    // P4：在单个变体类型上推断方法调用返回类型（联合动态分派用）；
    // 该变体不支持该调用时返回 nullptr
    [[nodiscard]] std::unique_ptr<SemType> inferMethodCallOnVariant(
        const SemType& variantType, const MethodCallExpr& e);

    // ============ FC4-5（G1）：where 能力查询（统一层） ============
    // 从 `currentDeclWhere_` 解析类型形参 typeParam 的显式 impl 界（Pack 递归展开），
    // 产出「接口视图 + 接口泛型实参」视图。接口解析复用 resolveNamedType（其内部经
    // SymbolKey / 导入投影身份归一），实参逐个 resolveType。消费方：
    //   · inferMethodCall（接口方法/桥接方法）；
    //   · checkForStmt（Iterator 约束 → 可迭代 + 元素类型）；
    //   · ExprInfer 比较约束（FC4-3 已有独立判据，保留不重构以守零漂移）。
    struct WhereBoundIface {
        const Bound* bound = nullptr;
        std::unique_ptr<SemType> ifaceType;        // 保活（resolveNamedType 产物）
        const InterfaceSemType* iface = nullptr;    // 非空 = 成功解析为接口视图
        std::vector<std::string> typeParamNames;    // 接口泛型形参表
        std::vector<std::unique_ptr<SemType>> typeArgs;  // implArgs 解析结果（缺位=nullptr）
    };
    [[nodiscard]] std::vector<WhereBoundIface> whereImplBounds(const std::string& typeParam);
    struct WhereBoundMethod {
        bool found = false;
        const Bound* bound = nullptr;
        std::unique_ptr<SemType> ifaceType;        // 保活 method 指针所在接口对象
        const InterfaceSemType::MethodSig* method = nullptr;
        std::vector<std::string> typeParamNames;
        std::vector<std::unique_ptr<SemType>> typeArgs;
    };
    [[nodiscard]] WhereBoundMethod findWhereBoundMethod(const std::string& typeParam,
                                                        const std::string& method);
    [[nodiscard]] std::unique_ptr<SemType> substWhereMethodType(
        const std::vector<std::string>& typeParamNames,
        const std::vector<std::unique_ptr<SemType>>& typeArgs,
        const SemType& type);
    // FC4-5（N-27）：Iterator 桥接方法（collect/map/filter）返回类型推断；共享给
    // 「Iterator 视图接收者」与「record impl Iterator 接收者」（CodeGen 先转视图再调）。
    // 返回 nullptr = method 非桥接方法（调用方继续既有路径）。调用方先 inferExpr 实参。
    [[nodiscard]] std::unique_ptr<SemType> inferIteratorBridgeMethod(
        const MethodCallExpr& e, std::unique_ptr<SemType> elem);

    // 从迭代器/列表/泛型通道类型推导元素类型（for / sync for 迭代变量类型）
    [[nodiscard]] std::unique_ptr<SemType> elemTypeOf(const SemType* iterType) const;
    // N-09（FC4-6）：Variant C++ 名 → UnionSemType（channel<union> 元素还原；非 Variant 返回 nullptr）
    [[nodiscard]] std::unique_ptr<SemType> variantUnionFromCppName(const std::string& cppName) const;

    // 从 record 物化 canonicalName（如 "Runner<int32_t>" / "Pair<int32_t, aura_rt::GcString*>"）
    // 提取 <...> 内类型实参并解析为 SemType（仿 elemTypeOf，供 inferMethodCall record
    // 分支返回类型做 receiver 泛型实参代换；非泛型 canonicalName 返回空列表）
    [[nodiscard]] std::vector<std::unique_ptr<SemType>>
    extractTypeArgsFromCanonicalName(const std::string& canonicalName) const;

    // 类型等价性
    [[nodiscard]] bool isAssignable(const SemType& target, const SemType& source) const;

    // feature-06（阶段 C）：origins 溯源签名集辅助
    // originsOf：从表达式类型提取溯源签名集（FuncSemType → {自身 clone}；
    // CallableSemType → 其 origins 拷贝；其余 → 空）。joinOrigins：并集追加
    //（FuncSemType::equals 语义去重——origins 内签名必须互异，防 union 调用
    // 候选列表重复）。静态成员（不访问 this）。
    static std::vector<std::shared_ptr<const FuncSemType>>
    originsOf(const SemType& t);
    static void joinOrigins(
        std::vector<std::shared_ptr<const FuncSemType>>& dst,
        const std::vector<std::shared_ptr<const FuncSemType>>& src);
    // record 方法签名查找：typeMethods_（本模块）→ importedMethods_（跨模块导入），
    // canonicalName 先全名后基名（泛型 record 物化实例名 → 声明基名）——供
    // Assignability functor 规则 / C4b 方法值 / C4d functor 降级共用。未找到返回 nullptr
    const InterfaceSemType::MethodSig* findRecordMethod(
        const std::string& canonicalName, const std::string& methodName) const;

    // feature-06（阶段 C）：裸 Callable 调用三态派生（erased/单签名/union 逐签名
    // 匹配）+ 期望回流；functor record 调用降级为 invoke 方法调用（C4d）。见
    // CallInfer.cpp。calleeName 用于错误文案/throws 上下文。
    [[nodiscard]] std::unique_ptr<SemType> inferCallableCall(
        const CallExpr& e, const CallableSemType& cs,
        const SemType* expected, const std::string& calleeName);
    [[nodiscard]] std::unique_ptr<SemType> inferFunctorCall(
        const CallExpr& e, const RecordSemType& rec, const std::string& calleeName);
    // 从赋值/绑定 init 的推断类型提取溯源签名集（传播点统一入口）：
    // FuncSemType → {自身 clone}；CallableSemType → 其 origins；functor record →
    // {invoke 方法签名}；含未绑定泛型的签名剔除（无法静态映射 C++ 包装 → erased）。
    [[nodiscard]] std::vector<std::shared_ptr<const FuncSemType>>
    callableOriginsFromType(const SemType& initTy) const;

    // SemType → C++ 类型名（供 ExprInfer 的 Iterator 桥接方法返回类型推导复用）
    [[nodiscard]] std::string semTypeToCppName(const SemType& t) const;
    // feature-24 批 3.5（裁定 ②）：构造器调用结果物化 —— 泛型 record 模板的
    //   canonicalName（`Box` / `lib::Box`）按 typeParams 顺序补 `<实参>`（全部形参已绑定
    //   才补；已含 `<` 或非 RecordSemType 原样）；本地/非别名导入/别名导入共用。
    [[nodiscard]] std::unique_ptr<SemType> materializeCtorRecordType(
        const SemType& templateType, const std::vector<std::string>& typeParams,
        const std::map<std::string, std::unique_ptr<SemType>>& genericMap) const;
    // 构造器标注 expected 是否就是符号 sym 对应 record 的实例化形态（本地：符号表解析
    //   回同一符号；导入别名/非别名：expected canonicalName 基名 == sym.type 模板基名）。
    [[nodiscard]] bool expectedIsCtorRecordInstance(const RecordSemType& exp,
                                                    const Symbol& sym) const;

    // 判断类型是否为内置迭代器（Iterator 接口 / GenericSemType(name="Iterator")）
    [[nodiscard]] bool isIteratorType(const SemType* t) const;

    // 函数签名匹配辅助：参数列表 + 返回值 + throws
    [[nodiscard]] bool matchFuncSig(
        const std::vector<std::unique_ptr<SemType>>& aParams,
        const SemType* aReturn, bool aThrows,
        const std::vector<std::unique_ptr<SemType>>& bParams,
        const SemType* bReturn, bool bThrows) const;

    // 从 BuiltinRegistry 返回类型构造 SemType（在 inferCall/inferMethodCall 三处复用）
    // objType: 调用对象类型（用于 Generic 返回类型解析，如 [T].slice → 与 objType 相同列表类型）
    [[nodiscard]] std::unique_ptr<SemType> semTypeFromBuiltinReturn(
        const ReturnTypeInfo& ret, const SemType* objType = nullptr);

    // 泛型代换：将类型中所有 GenericSemType 替换为具体类型
    [[nodiscard]] std::unique_ptr<SemType> substitute(
        const SemType& type,
        const std::string& genericName,
        const SemType& concrete);

    // 从一对 (形参类型, 实参类型) 中递归收集泛型→具体映射
    // conflict: 同一泛型变量被绑定到不兼容类型时置 true（保留第一个绑定，由调用方报错）
    void collectGenericMapping(
        const SemType& formal, const SemType& actual,
        std::map<std::string, std::unique_ptr<SemType>>& map,
        bool& conflict) const;

    // 调用参数检查：数量 + 逐参数类型 + 泛型映射收集（inferCall/inferMethodCall 4 处复用）
    void checkCallArgs(
        const ASTNode& callNode,                         // 错误定位（CallExpr / MethodCallExpr）
        const std::string& calleeName,
        const std::string& role,                         // 错误文案："function" / "constructor"
        const std::vector<const SemType*>& formalTypes,  // 形参类型（nullptr = 无标注，跳过）
        const std::vector<std::unique_ptr<ASTNode>>& args,
        std::map<std::string, std::unique_ptr<SemType>>& genericMap,
        size_t defaultCount = 0,                         // 尾部默认参数个数（C3.1 保证连续）
        const WhereClause* where = nullptr,              // feature-21 Phase 7：调用点实例化检查
        std::string_view whereModule = {});              // feature-24 批 8（D1）：where 所属模块（空/本模块=本地）

    // ============ feature-21 Phase 7：泛型约束的实例化检查 ============
    // 对一个 where 子句求值（genericMap = 类型参数 → 实际 SemType）。
    // 返回 false = 不满足（quiet=false 时已报错）。Pack 内部 AND。目标未推断出时跳过
    // （由 cannot infer 兜底）。
    // feature-21 P8 阶段 6 补批（B4/F27）：`quiet == true` 时**不产生任何诊断**，只让
    //   返回值反映「满足 / 不满足」——供 `inferCallableCall` 多签名分支把候选逐个排除。
    bool evaluateWhere(const WhereClause& where,
                       const std::map<std::string, std::unique_ptr<SemType>>& genericMap,
                       const ASTNode& at, bool quiet = false,
                       std::string_view whereModule = {});
    // 单个界求值（Impl / Pack 递归；By 见 `callTypePredicate`；Throws 属其它阶段，直接放行）
    // feature-21 P8：第 5 参把 genericMap 带进 Impl 实参解析（跨模块 `Comparable<T>` 的 T
    //   在约束侧 AST 里，本模块符号表无该 GenericParam ⇒ 不代入会误报 undefined type 'T'）。
    // 第 6 参 quiet 同 evaluateWhere（默认 false 保既有调用零改动）。
    // feature-24 批 8（D1）：第 7 参 whereModule = 约束 AST 所属模块（来源属于依赖模块时，
    //   约束 AST 的诊断按 reportOrigin 归属依赖模块；空/本模块 = 本地语义不变）。
    bool evaluateBound(const Bound& b, const SemType& concrete,
                       const std::string& target, const ASTNode& at,
                       const std::map<std::string, std::unique_ptr<SemType>>* genericMap = nullptr,
                       bool quiet = false, std::string_view whereModule = {});
    // feature-21 Phase 7（S3）：`by #f` —— 从 DeclIndex 查 `#fun`，再以 `#reflect.Type`
    // 视图调用谓词。返回 false = 不满足（quiet=false 时已报错：未知谓词 / 非 bool 返回 /
    // 谓词返回 false）。
    // feature-24 批 8（D1）：返回 FunInfo（含 modulePath 来源），供跨模块谓词诊断归属。
    [[nodiscard]] const ct::FunInfo* lookupComptimeFun(const std::string& name) const;
    bool callTypePredicate(const FunDecl& pred, const SemType& concrete, const ASTNode& at,
                           bool quiet = false, std::string_view predModule = {});
    // 显示名（诊断文案用）：record/enum 取 canonicalName、generic 取 name、其余走 toString
    [[nodiscard]] std::string semTypeDisplayName(const SemType& t) const;
    // `#reflect.Type` 视图的 kind 字段：enum/record/prim/array/optional/interface/generic
    [[nodiscard]] std::string semTypeKind(const SemType& t) const;

    // 默认参数声明规则：尾部连续、类型可赋值、泛型参数拒绝（C3.1）
    void checkDefaultArgRules(const ASTNode& declNode,
                              const std::vector<Param>& params);

    // throws 兼容性检查：非 throws 上下文调用 throws 函数（E016）
    void checkThrowsContext(const ASTNode& callNode, const std::string& calleeName, bool calleeThrows);

    // 将泛型映射代换到返回类型
    [[nodiscard]] std::unique_ptr<SemType> applyGenericMap(
        std::unique_ptr<SemType> result,
        const std::map<std::string, std::unique_ptr<SemType>>& genericMap);

    // TypeExpr 泛型引用遍历（DeclChecker.cpp / BodyChecker.cpp 共享）
    static void forEachGenericRef(const TypeExpr& type,
                                  const std::function<void(const std::string&)>& fn);
    // 注册 TypeExpr 中所有泛型引用为 GenericParam 符号（checkFunBody/checkMethodBody 复用）
    static void registerTypeGenerics(SymbolTable& symtab, const TypeExpr& type);
    // 注册 FunctionType（泛型函数类型）中的"裸泛型名"（未声明的 NamedType）为 GenericParam
    // （M5 返回侧 + bug-07 参数侧）。直接写泛型函数类型（`fun makeU() -> fun(U) -> U` 返回 /
    // `f: fun(U) -> U` 参数）时，U 是裸 NamedType，registerTypeGenerics 只认 <T>
    // GenericTypeRef 与别名 typeArgs，不收集裸名 → resolveType 报 undefined type 'U'。
    // 仅从 FunctionType 根递归（顶层非 FunctionType 裸 NamedType 不隐式引入，保持 undefined
    // 报错语义）；已注册名（TypeAlias/Interface/GenericParam）跳过（幂等，接口泛型 T 与
    // 方法裸 U 同 scope 时不遮蔽）。须在类型解析前调用（checkFunBody/checkMethodBody）。
    static void registerFuncTypeGenerics(SymbolTable& symtab, const TypeExpr& type);

    // ============ 声明注册（第 1 遍） ============
    void declareTopLevel(const Program& program);
    void declareDecl(const Decl& decl);
    // FC4-7b（N-36）：两遍类型收集 —— 先为全部 TypeDecl（含 enum/泛型参数）登记前向占位
    //   （复用符号表：TypeAlias + forwardPending），再按原顺序解析字段/类型；解析结束后
    //   resolveForwardTypeRefs 二次解析被前向引用影响的 TypeDecl / 函数符号并封口残留占位。
    void declareTypeForwardDecls(const Program& program);
    void resolveForwardTypeRefs(const Program& program);
    // excludeName 非空时忽略该名字的未封口占位（用于判断「除自引用回边外还有前向占位」）
    [[nodiscard]] bool hasUnsealedForwardPlaceholder(const SemType& t,
                                                     const std::string& excludeName = "") const;
    // 把残留的未封口前向占位封口为目标的 C++ 名（resolvedName；环路回边用）
    void sealForwardPlaceholders(SemType& node);
    // 当前正在解析字段的 TypeDecl 名（空 = 非 TypeDecl 解析上下文）；用于记录哪些 TypeDecl
    // 实际消费了前向占位（供 resolveForwardTypeRefs 精确二次解析）。
    std::string currentDeclTypeName_;
    std::set<std::string> predeclaredTypeNames_;
    // resolveNamedType 是 const（只读解析入口）；消费前向占位时记录正在解析的 TypeDecl
    // 属于解析期记账副作用（不影响解析结果），故 mutable。
    mutable std::set<std::string> forwardRefTypeDecls_;
    // enum 声明的注册与校验（§4.4-④ 改动 4）：形态 1/2 走独立路径；形态 3（`<T>` 绑定）
    // 在此明确报错（v1 不支持，不留半实现）
    void declareEnumDecl(const TypeDecl& t);
    // enum variant 约束校验（§4.4-⑤）：重名 / 壳保留名（`_Tag`/`_tag`）/ 显式值合法性与
    // 唯一性 / 形态 2 漏值与绑定类型匹配 / 编译期常量判定
    void checkEnumVariants(const TypeDecl& t, const EnumTypeExpr& et, EnumSemType& es);
    // 「编译期常量」白名单判定（§4.4-⑤）：v1 全仓无常量求值器 ⇒ 只认字面量 / enum 变体 /
    // record·元组字面量；false 时 why 写入可读原因
    [[nodiscard]] bool isCompileTimeConstant(const ASTNode& e, const EnumSemType& curEnum,
                                             std::string& why) const;
    // 接口符号注册（用户接口与内置 .aurai 接口共用）
    void declareInterface(const InterfaceDecl& i);
    // 解析接口方法签名并填充到已注册的接口符号（allowForward=true 为声明时；
    // false 用于 declareTopLevel 末尾二次解析——此时后置类型已注册，占位 → 完整类型）
    void resolveInterfaceMethods(const InterfaceDecl& i, bool allowForward);
    // 递归收集 TypeExpr 中所有 NamedType 引用（含内置泛型实参内，如 Optional<Point> 的 Point）
    static void forEachIfaceNamedRef(const TypeExpr& type,
                                     const std::function<void(const NamedType&)>& fn);
    // 前向注册接口方法签名引用的未注册用户类型名（仿 TypeDecl 前向占位，DeclChecker.cpp）
    // sourceMethod 非空 = 引用来自该接口默认方法体（bug-09 止血），报错注明来源方法名
    void forwardRegisterIfaceType(const NamedType& n, const std::string& sourceMethod = "");
    // declareTopLevel 末尾：二次解析接口方法签名 + 校验前向引用是否为真 undefined
    void finalizeInterfaceSignatures(const Program& program);

    // ============ 体检查（第 2 遍） ============
    void checkProgram(const Program& program);
    void checkDecl(const Decl& decl);
    void checkFunBody(const FunDecl& decl);
    void checkMethodBody(const MethodDecl& decl);
    void checkStmt(const Stmt& stmt);

    // ============ 语句检查 ============
    void checkBlock(const BlockStmt& stmt);
    void checkLetDecl(const LetDecl& decl);
    void checkConstDecl(const ConstDecl& decl);
    void checkReturnStmt(const ReturnStmt& stmt);
    // bug-173：函数/方法体检查收尾 —— 把累积的 anyReturnInner_ 落到
    //   `decl.returnType->inferredType`（AnySemType.inner），CodeGen 据此做
    //   A1 返回位特化（`-> Any` 渲染成 inner 的 C++ 类型，不生成 Any 包装）。
    //   `ownerName` 非空时同步更新符号表里该函数的**独立类型副本**（调用点定型用）。
    void applyAnyReturnInner(const TypeExpr* returnType, const std::string& ownerName = "");
    void checkThrowStmt(const ThrowStmt& stmt);
    void checkIfStmt(const IfStmt& stmt);
    void checkWhileStmt(const WhileStmt& stmt);
    void checkForStmt(const ForStmt& stmt);
    void checkLoopStmt(const LoopStmt& stmt);
    void checkMatchStmt(const MatchStmt& stmt);
    void checkTryCatchStmt(const TryCatchStmt& stmt);
    void checkSyncStmt(const SyncStmt& stmt);
    void checkSyncForStmt(const SyncForStmt& stmt);
    // bug-143（方案甲）：拒绝「sync for 体内对**外层值类型**变量的直接赋值」——
    //   循环体是异步任务、值类型外层变量按值捕获 ⇒ 体内写入静默丢失。
    //   单独成函数的原因：需复用 StmtSync.cpp 里 `DeclaredNameCollector`（定义在
    //   checkSyncForStmt **之后**），放在 checkSyncForStmt 内会因定义顺序无法引用。
    //   边界（只拒值类型；record 字段 / GC 指针 / 普通 for+sync 一律放行）见实现处注释。
    void checkSyncForOuterValueWrite(const SyncForStmt& stmt);
    void checkSpawnStmt(const SpawnStmt& stmt);
    // ============ 批 F（F5 / CT_R3 §9.8 + bug-201） ============
    // 当前是否位于某个 spawn 任务体内（syncBoundaryStack_ 含 "spawn"）。
    [[nodiscard]] bool insideSpawnBody() const;
    // spawn 任务体内 throw/! 的 non-throwing 诊断 help（三条出路；单源）。
    [[nodiscard]] static std::string spawnTaskBodyThrowsHint();
    // bug-201：当前 spawn 是否落在一个「词法上包着它、但运行期捕不到它」的 try 范围内
    //   （spawn 与 try 之间没有 sync 任务边界 ⇒ try 在外层 sync 块内部，catch 永不触发）。
    [[nodiscard]] bool spawnInsideDeadTry() const;
    // ============ feature-14 P3：spawn 约束改「函数级可达性」 ============
    //
    // 语义变更：spawn 的合法性判定从「词法必须在 sync 块内」（insideSync_，
    // 第 2 遍 checkSpawnStmt 内）改为「所在函数可被某个 sync 块（直接或经调用链）
    // 可达」。判定延后到第 3 遍 applySpawnReachability（analyze() 内
    // checkProgram 之后）——此时第 2 遍已跑完，符号表全、AST 全在手。
    //
    // 三条设计要点（见 scripts/f14_p3_survey_report.md Q4/Q5/Q6）：
    //   ① 自身根：函数体词法含 SyncStmt → 直接入根集（否则
    //      `fun f() { sync { spawn ... } }` 会被误杀 E018）；
    //   ② 保守放行：任何「静态不可判」调用（函数指针 / Callable / functor /
    //      闭包变量 / 接口动态分派 / 跨模块 / 未登记键）不产生边，且使所在
    //      函数整体豁免 E018（宁漏勿误，最高危风险是误报阻塞合法代码）；
    //   ③ 边界：只放宽 E018。CodeGen 的 `ioInScope_` 闸门是另一条独立约束
    //      （spawn 需要 io 才能做异步 I/O），P3 不触碰。
    void applySpawnReachability(const Program& program);
    // 键格式与 CodeGen 同源：函数/方法用裸名（coroutineFunctions_ 口径），
    // 跨模块导入符号用 qualified(alias::name)（与 sync 根集两侧一致）。
    void buildCallGraph(const Program& program);

    // 调用图：调用者键 → 被调者键集合（仅收录「静态可判定」的边）
    std::map<std::string, std::set<std::string>> callGraph_;
    // 函数体内（穿透闭包体 / spawn 体）词法含 spawn 的函数键
    std::set<std::string> spawnContainingFns_;
    // 函数体内「首个」spawn 语句指针 —— 报错定位用（与现状指向 spawn 语句一致）
    std::map<std::string, const SpawnStmt*> spawnStmtOf_;
    // 函数体内出现过「静态不可判调用」的函数键（Rule 2 豁免集）
    std::set<std::string> hasIndirectCall_;
    // sync 根集：其函数体词法含 sync 块，或经调用链被 sync 可达
    std::set<std::string> syncRoots_;
    // 固定点传播结果（含自身根）
    std::set<std::string> reachable_;
    void checkLockStmt(const LockStmt& stmt);   // lock (m) { } 块语句
    void checkExprStmt(const ExprStmt& stmt);

    // 漏 return 检查辅助：语句/语句块是否在所有路径上以 return/throw 终结
    // （checkFunBody / checkMethodBody / inferFunExpr 共用；防止 CodeGen 生成
    //  no-return 函数/lambda → g++ 插 ud2 运行时崩溃）
    static bool blockAllPathsReturn(const BlockStmt& block);
    static bool stmtAllPathsReturn(const Stmt& stmt);

    // None 不能作为独立类型标注（E017）
    bool rejectStandaloneNone(const Decl& decl, const TypeExpr* type);
    // bug-63/bug-66：初始值是否为"显式 None 值"（none() 调用 / none 字面量）——
    // 供 let/const 声明、record 字段、赋值提交点区分 None 返回调用（void 语义无值
    // 可绑 → 拒）与显式 None 值（NoneType 值语义 → 含 None 联合目标下可绑 → 放行）。
    // （static：仅查 AST 语法形态，不访问 this；定义在 StmtChecker.cpp）
    static bool isNoneValueInitializer(const ASTNode* init);
    // sync 系 max 表达式类型检查（"sync" / "sync thread" / "sync for"）
    void checkSyncMax(const ASTNode& maxExpr, const std::string& kindName);

    // ============ feature-14 U1：spawn 闭包自由变量捕获校验 ============
    //
    // 「body 引用了未被捕获的外层变量」此前静默通过 Sema，生成产物里该名字是裸标识符
    // -> 到 g++ 才报 "'k' was not declared"（用户拿到坏 C++ 才知道）。
    // 本组设施在 Sema 层做与 CodeGen 同口径的自由变量分析，提前干净报错。
    //
    // ⚠️ 口径必须与 CodeGen 一致，否则「Sema 放行、CodeGen 也不捕获」的静默坏码
    //    仍会漏网；反之「Sema 拦下 CodeGen 本会按需追加的名字」会造成误报。
    //    两边共同的判定骨架：idRefs - declared - params - 类型名 - 内置函数名 - io。
    //
    // 自由变量收集器重用 src/AST/AstWalk.h 的 StmtWalker/ExprWalker
    // 框架（与 CodeGen.h 的 IdRefCollector 同底层），避免自造重复的
    // dynamic_cast 分发链。

    // spawn 闭包形态的自由变量校验（U1 主体，定义在 Checker/StmtSync.cpp）
    void checkSpawnClosureCaptures(const SpawnStmt& stmt);
    // ============ 表达式类型推断 ============
    // expected: 期望类型（借用指针，仅同步透传不存储；nullptr = 纯自底向上）
    [[nodiscard]] std::unique_ptr<SemType> inferExpr(const ASTNode& expr,
                                                     const SemType* expected = nullptr);
    [[nodiscard]] std::unique_ptr<SemType> inferIntLiteral(const IntLiteral& e);
    [[nodiscard]] std::unique_ptr<SemType> inferFloatLiteral(const FloatLiteral& e);
    [[nodiscard]] std::unique_ptr<SemType> inferStringLiteral(const StringLiteral& e);
    [[nodiscard]] std::unique_ptr<SemType> inferBoolLiteral(const BoolLiteral& e);
    [[nodiscard]] std::unique_ptr<SemType> inferNoneLiteral();
    [[nodiscard]] std::unique_ptr<SemType> inferIdentifier(const Identifier& e);
    [[nodiscard]] std::unique_ptr<SemType> inferListExpr(const ListExpr& e,
                                                         const SemType* expected = nullptr);
    [[nodiscard]] std::unique_ptr<SemType> inferRecordExpr(const RecordExpr& e,
                                                           const SemType* expected = nullptr);
    // #5：具名 record 字面量 `Point { x = 1, y = 2 }` 类型推断——typeName 显式给出
    // 类型身份：查符号表（undefined type / Interface / 泛型拦截）→ 校验字段（未知/
    // 重复/缺失/类型不匹配）→ 构造带 canonicalName 的 RecordSemType（CodeGen 走
    // gc_alloc）→ 嵌套匿名字段 propagateCanonicalName 下钻。expected 仅作字段值
    // 反推的额外上下文，可为空（无标注 let 也支持）。
    [[nodiscard]] std::unique_ptr<SemType> inferNamedRecordExpr(const RecordExpr& e,
                                                                const SemType* expected);
    // #4：从期望类型中提取可用于字段反推的 record 形态（RecordSemType 直接返回；
    // Optional/Union 取 record 变体元素；Generic 经符号表解析为 record 类型别名），
    // 供 inferRecordExpr 按字段声明类型反推字段值（none()/[] 反推元素）
    [[nodiscard]] const RecordSemType* recordTypeFromExpected(const SemType* expected);
    [[nodiscard]] std::unique_ptr<SemType> inferBinaryExpr(const BinaryExpr& e);
    [[nodiscard]] std::unique_ptr<SemType> inferUnaryExpr(const UnaryExpr& e);
    [[nodiscard]] std::unique_ptr<SemType> inferCall(const CallExpr& e,
                                                     const SemType* expected = nullptr);
    // feature-24 批 3.5（裁定 ②）：补 expected 形参（仅 import 命名空间 TypeAlias 构造器
    //   分支消费；其它分支不使用）。默认 nullptr 保持旧调用面。
    [[nodiscard]] std::unique_ptr<SemType> inferMethodCall(const MethodCallExpr& e,
                                                          const SemType* expected = nullptr);
    [[nodiscard]] std::unique_ptr<SemType> inferMemberAccess(const MemberAccessExpr& e);
    [[nodiscard]] std::unique_ptr<SemType> inferIndexExpr(const IndexExpr& e);
    [[nodiscard]] std::unique_ptr<SemType> inferAssign(const AssignExpr& e);
    // enum 深只读（§4.4-⑥）：target / 初始值表达式的【根 Identifier】（沿
    // MemberAccessExpr / IndexExpr 链回溯）+ 该根来源是否为 enum 变体值（含 readOnly 别名传播）
    [[nodiscard]] const Identifier* rootIdentifierOf(const ASTNode& e) const;
    [[nodiscard]] bool enumValueRootOf(const ASTNode* e) const;
    [[nodiscard]] std::unique_ptr<SemType> inferErrorPropagation(const ErrorPropagationExpr& e);
    [[nodiscard]] std::unique_ptr<SemType> inferPipe(const PipeExpr& e);
    [[nodiscard]] std::unique_ptr<SemType> inferConditional(const ConditionalExpr& e,
                                                            const SemType* expected = nullptr);

    // --- 闭包 ---
    [[nodiscard]] std::unique_ptr<SemType> inferFunExpr(const FunExpr& e,
                                                        const SemType* expected = nullptr);

    // ============ match 穷尽性检查 ============
    bool isMatchExhaustive(const SemType& matchedType,
                           const std::vector<MatchCase>& cases);
    // enum match 定向解析辅助（§4.4-⑧）：
    //   ① `Color.Red`（ConstantPattern{MemberAccessExpr}）→ 变体名（不匹配当前 enum ⇒ ""）
    //   ② 名是否是当前 enum 的变体
    //   ③ 名是否是已声明的类型名（符号表命中 TypeAlias/Interface/Builtin）——用于「裸名是
    //      变体还是类型模式」的定向判定（不调用 resolveNamedType，避免 clone 与自引用占位）
    [[nodiscard]] std::string enumVariantNameOfAccess(const ASTNode* e,
                                                      const EnumSemType& en) const;
    [[nodiscard]] bool isEnumVariant(const EnumSemType& en, const std::string& name) const;
    [[nodiscard]] bool isDeclaredTypeName(const std::string& name) const;

    // ============ 当前上下文 ============
    // 当前正在检查的函数的返回类型（用于 return 检查）
    std::unique_ptr<SemType> currentReturnType_;
    // feature-24 批 3.6：当前正在检查的函数/方法声明的 `where` 子句。
    //   仅 checkFunBody/checkMethodBody 以 RAII 保存/设置（闭包体不重置 —— 继承外层，
    //   与 CodeGen 的 DeclWhereScope 只在 genFunDecl/genMethodDecl 设置同语义）。
    //   用途：inferMethodCall 对「未绑定泛型形参 T + where { T impl I/Pack }」的接口方法
    //   返回类型 / 实参期望 / 可赋值校验（`return v.area()` 此前落放行 → ErrorSemType）。
    const WhereClause* currentDeclWhere_ = nullptr;
    // bug-173（feature-21 P8 A1 返回位特化，plan/reflect-any-design.md §2.1）：
    //   `fun f() -> Any { return 5 }` 的返回位 inner。**独立于 currentReturnType_**
    //   —— 后者必须保持裸 `Any{}`，否则 isAssignable 会按 A3「定型后不可换类型」
    //   把第二个 `return "s"` 误判成类型不匹配。
    //   回填规则：所有 return 表达式的推断类型可推断且彼此一致 ⇒ 填 inner；
    //   推断不出（error / 未绑定泛型）或类型不一致 ⇒ anyReturnLocked_ = true 不再尝试。
    //   收尾由 applyAnyReturnInner() 落到 decl.returnType->inferredType 供 CodeGen 读取。
    std::unique_ptr<SemType> anyReturnInner_;
    bool anyReturnLocked_ = false;
    bool currentFunctionThrows_ = false;
    int  loopDepth_ = 0;      // 循环嵌套深度（替代 insideLoop_ 的 bool，配合同步块边界栈判定 break/continue 跨出）
    // feature-14 P3：**已不再用于 spawn 合法性判定**（改由第 3 遍函数级可达性
    // 判定，见 applySpawnReachability）。变量保留：仍是 sync/sync thread/sync for
    // 系块上下文标记，4 处 ScopedValue 设置点（StmtSync.cpp）照旧维护。
    bool insideSync_ = false;
    bool inSyncThreadBlock_ = false;  // sync thread 块内（禁止嵌套 / 无参 spawn）
    bool inLockBlock_ = false;        // lock 块内（禁止 return/break/continue 跨出）
    int  insideTry_  = 0;    // try 块嵌套深度（>0 时 ! 不报 non-throwing）

    // ============ 同步块边界栈 ============
    // 记录进入 sync/spawn 块时的循环深度，用于拦截 return/break/continue 跨出块
    // （生成代码会跳过 co_await when_all / _stx waitGroup 析构）
    struct SyncBoundary {
        std::string kind;       // "sync" / "sync thread" / "sync for" / "sync thread for" / "spawn"
        int loopDepthAtEntry;   // 进入块时的 loopDepth_
    };
    std::vector<SyncBoundary> syncBoundaryStack_;
    // 批 F（F5 / bug-201）：每个 try 块体入口处记录的 syncBoundaryStack_.size()。
    //   spawn 若在当前 try 块内且其间未跨 sync/spawn 边界（栈深相等）⇒ 该 try 在
    //   外层 sync 块内部，spawn 任务体的错误在 sync 块尾才抛 ⇒ catch 永不触发。
    std::vector<size_t> tryEntrySyncDepth_;

    // RAII：进入/退出同步块边界（push/pop syncBoundaryStack_）
    class SyncBoundaryGuard {
    public:
        SyncBoundaryGuard(SemAnalyzer& sema, std::string kind)
            : sema_(sema) {
            sema_.syncBoundaryStack_.push_back({std::move(kind), sema_.loopDepth_});
        }
        ~SyncBoundaryGuard() { sema_.syncBoundaryStack_.pop_back(); }
        SyncBoundaryGuard(const SyncBoundaryGuard&) = delete;
        SyncBoundaryGuard& operator=(const SyncBoundaryGuard&) = delete;
    private:
        SemAnalyzer& sema_;
    };

    // RAII：保存并临时设置一个标量成员，析构恢复
    // （loopDepth_/insideSync_/inSyncThreadBlock_/inLockBlock_）
    template <typename T>
    class ScopedValue {
    public:
        ScopedValue(T& var, T newVal) : var_(var), old_(var) { var_ = newVal; }
        ~ScopedValue() { var_ = old_; }
        ScopedValue(const ScopedValue&) = delete;
        ScopedValue& operator=(const ScopedValue&) = delete;
    private:
        T& var_;
        T old_;
    };

    // RAII：函数体检查上下文（保存/恢复 currentReturnType_ + currentFunctionThrows_）
    // 支持闭包体检查嵌套在外部函数体检查中时，外层返回类型不被内层覆盖
    // bug-173：Any 返回位 inner 的累积状态同属「函数级上下文」⇒ 一并保存/恢复，
    //   否则内层闭包（`fun()->Any` 或 `-> Any` 闭包）会污染外层的累积结果。
    class FnCtxGuard {
    public:
        FnCtxGuard(SemAnalyzer& s, std::unique_ptr<SemType> ret, bool throws)
            : s_(s) {
            oldRet_   = std::move(s_.currentReturnType_);
            oldThrows_ = s_.currentFunctionThrows_;
            oldAnyInner_ = std::move(s_.anyReturnInner_);
            oldAnyLocked_ = s_.anyReturnLocked_;
            s_.currentReturnType_ = std::move(ret);
            s_.currentFunctionThrows_ = throws;
            s_.anyReturnInner_.reset();
            s_.anyReturnLocked_ = false;
        }
        ~FnCtxGuard() {
            s_.currentReturnType_ = std::move(oldRet_);
            s_.currentFunctionThrows_ = oldThrows_;
            s_.anyReturnInner_ = std::move(oldAnyInner_);
            s_.anyReturnLocked_ = oldAnyLocked_;
        }
        FnCtxGuard(const FnCtxGuard&) = delete;
        FnCtxGuard& operator=(const FnCtxGuard&) = delete;
    private:
        SemAnalyzer& s_;
        std::unique_ptr<SemType> oldRet_;
        bool oldThrows_;
        std::unique_ptr<SemType> oldAnyInner_;
        bool oldAnyLocked_ = false;
    };

    // ============ 递归类型解析 ============
    void propagateCanonicalName(const ASTNode& expr, const SemType* type);
    // #1：实参/赋值/分支等表达式上下文是否为「含匿名 record 字面量」的表达式
    // （RecordExpr 或 some(RecordExpr)）——是则需期望类型推断 + canonicalName 传播，
    // 否则匿名 record 无法解析类型（决策 A）
    static bool isRecordLiteralArg(const ASTNode& arg);
    // #1：内置方法 ParamInfo.typeName → SemType（"T" 从 objType 元素类型提取；
    // 基础类型名映射；不可解析返回 nullptr）
    std::unique_ptr<SemType> semTypeFromBuiltinParam(
        const std::string& typeName, const SemType* objType);
    // 递归检测类型中是否含"不可解析"的 error 元素（[] / none() 无上下文 → 元素类型不可知），
    // 用于在 let/const/return/赋值提交点拦截，避免 error_type 泄漏到 CodeGen
    static bool containsErrorElement(const SemType* t);
    // 递归检测类型中是否含"未绑定泛型变量"（调用点未能把 <T> 绑定到具体类型）。
    // 当前作用域内已注册的泛型参数（泛型函数体内的 T）视为可引用，不视为未绑定；
    // 用于拦截未绑定 T 泄漏到 CodeGen 产生 std::function<T(...)> / auto 等 C++ 错误
    [[nodiscard]] bool containsUnresolvedGeneric(const SemType* t) const;
    // G4：递归检测类型中是否含"裸泛型变量"（GenericSemType 且 resolvedName 为空，
    // 无法物化具体类型）。与 containsUnresolvedGeneric 不同——不做 symtab 判定：
    // 类型别名泛型参数全局注册使 lookup 恒命中（掩盖因素），此处仅按字面判定，
    // 供 inferListExpr 判定声明元素类型是否含需用首元素具体类型替代的泛型变量
    [[nodiscard]] bool containsUnboundGenericParam(const SemType* t) const;
    // ============================================================
    // feature-21 P8 收口（s6-fix3，方案 B，T2）：多态函数值 → `Callable` 的编译期拒绝
    // ------------------------------------------------------------
    // 语义：`Callable` 是**类型擦除的单一签名容器**（C++ 侧 `CallableErased*`）；rank-2
    //   多态函数值（签名含自由泛型 T/U，如 `fun([T], fun(T)->U) -> [U]`）的参数/返回
    //   类型在 C++ 侧是 `auto` ⇒ 无法生成 `CallableObj<...>` 包装（旧产物
    //   `CallableObj<Array<auto>*, ...>` 坏 C++），运行时也无法凭单签名契约重新实例化。
    //   ⇒ 必须**编译期**拒绝（主人裁定 2026-12-04 方案 B）；不接受「运行时抛
    //   runtime_error」的占位（静默降级，s6-fix2 的实现已在本批撤掉）。
    // 判据（三连）：target 是裸 Callable（CallableSemType）+ init 是 FuncSemType +
    //   init 含自由泛型（containsUnresolvedGeneric：当前 fnGenericStack_ 的模板参数
    //   视为可绑定、内置 Type/Field/… 视为已解析）。具体签名 / Callable 值拷贝 /
    //   functor record 均不命中（不误伤）。
    // 返回 true = 已报错（调用点据此走「已报错」分支，不再叠加其它诊断）。
    bool rejectPolymorphicCallableInit(const SemType& target, const SemType& init,
                                       const ASTNode& at);
    // bug-67：收紧判定辅助——target（列表字面量 elemType）含未绑定泛型形参时，
    // source 须与 target「结构同形 + 未绑定泛型位置同名」（isAssignable 递归到未绑定
    // 泛型 target 恒 true 的放行洞，Assignability L20-29）；target 此子树不含未绑定
    // 泛型时回退 isAssignable 原判定（不改变既有具体类型语义）。inferListExpr 后续
    // 元素校验用（#58 顶层裸泛型判定的递归扩展，定义在 ExprInfer.cpp）
    [[nodiscard]] bool sameShapeWithUnbound(const SemType* target, const SemType* source) const;
    // G4：递归收集类型中所有"裸泛型变量"名（GenericSemType 且 resolvedName 为空，
    // 去重）——供 checkFunBody/checkMethodBody/inferFunExpr 收集函数/闭包签名引用的
    // 泛型参数名，压入 fnGenericStack_（containsUnresolvedGeneric 据此判定可引用）
    static void collectGenericNames(const SemType* t, std::vector<std::string>& out);
    // seal self-referencing GenericSemType to RecordSemType with full canonicalName
    // （static：只修改传入 node 指向的类型，不访问 this——供 const 的
    //  instantiateUserRecordFromCppName 在深层展开时复用标注）
    static void sealSelfRefs(std::unique_ptr<SemType>& node,
                             const std::string& bareName,
                             const std::string& fullName);
    // #4：声明完成后折叠自引用 `Node | None` 字段为 Optional<Node>（对齐 mapType 声明
    // 侧折叠）：解析期 Node 为 GenericSemType 占位、unionVariantGcUnsafe 恒 false 不折叠，
    // 但 mapType 按 Node* 堆指针折叠为 Optional → 字段值 Variant 装箱与 Optional 字段
    // 类型不匹配。仅折叠「恰 2 变体、其一 None、另一为已 sealed 的非内置泛型」联合。
    void foldSelfRefOptionalUnions(std::unique_ptr<SemType>& node);

    // resolveType 辅助：应用泛型实参到类型
    [[nodiscard]] std::unique_ptr<SemType> applyTypeArgs(
        std::unique_ptr<SemType> result,
        const Symbol& sym,
        const std::vector<std::unique_ptr<TypeExpr>>& typeArgs);

    // resolveType 辅助：为 RecordSemType 拼接 C++ canonicalName 并 seal 自引用
    void materializeCanonicalName(
        std::unique_ptr<SemType>& result,
        const NamedType& n);
    // 正在解析中的类型名集合（用于检测自引用，如 Tree<T> = {..., children: [Tree<T>]})
    std::set<std::string> resolvingTypes_;

    // ============ 接口前向引用（problem.txt：接口方法签名引用后置类型） ============
    // 接口方法签名引用后置 record/别名/泛型 record 时前向占位注册（TypeAlias +
    // resolvingTypes_），declareTopLevel 末尾 finalizeInterfaceSignatures 二次解析
    // 覆盖为完整类型。此处记录前向引用的类型名与其 AST 位置（校验真 undefined 报错定位）。
    struct InterfaceFwdRef {
        std::string name;
        const TypeExpr* node;
        std::string sourceMethod;   // bug-09：引用来源方法名（非空 = 默认方法体引用），报错定位
    };
    std::vector<InterfaceFwdRef> ifaceFwdRefs_;

    // ============ 联合类型 P0 拦截去重 ============
    // 同一 UnionType 变体 AST 节点会被 resolveType 多次解析（如 checkLetDecl 的
    // 占位符号 + 显式类型），P0 错误只对每个变体节点报一次
    std::unordered_set<const TypeExpr*> p0ReportedVariants_;
    // ============ bug-129（B2）内置类型实参校验去重 ============
    // 同一 `NamedType`（如 `Callable<int>`）在声明期会被 resolveType 多次
    // （占位符号 / 初始化器推断 / 声明类型解析）⇒ `expects 0 type arguments` 只报一次，
    // 与 p0ReportedVariants_ 同款去重（否则实测报 2 条相同位置的错误）。
    std::unordered_set<const TypeExpr*> reportedBuiltinTypeArgs_;

    // ============ feature-24 批 5：`#Io{ sync = true }` 函数级事实 ============
    // 由 `checkMetaMounts` 识别内置 Io 元数据并记录被挂声明（FunDecl/MethodDecl）；
    // ModuleSummaryBuilder（friend）读取填 CallableFact::ioSync。
    std::unordered_set<const Decl*> ioSyncDecls_;
    // ============ 模块级 pub 策略 ============
    bool hasAnyPub_ = false;    // 模块级 pub 策略：文件中出现任一 pub 声明 → 仅导出带 pub 的

    // ============ 表达式类型存储 ============
    // 持有 inferExpr 返回的临时 SemType（供 ASTNode::inferredType 指向）
    std::vector<std::unique_ptr<SemType>> typeStore_;

    // ============ G4 泛型函数栈 ============
    // 当前泛型函数/闭包签名引用的泛型参数名集合（每层一个）。类型别名泛型参数
    // （Transform<T> 的 T）经 defineGlobal 泄漏到全局，symtab lookup 无法区分
    // 「当前泛型函数体内可引用」与「调用点未绑定」，containsUnresolvedGeneric
    // 按此栈判定（T 在任一签名中 → 可引用）
    std::vector<std::vector<std::string>> fnGenericStack_;

    // ============ 成员表 ============
    SymbolTable symtab_;
    DiagnosticEngine& diag_;

    // ============ feature-21 Phase 4a：元数据挂载校验 ============
    // 只读消费 EvalPass B 阶段产出的全局挂载表；`modulePath_` 用于过滤本模块记录
    // （多文件：每个模块的 SemAnalyzer 拿到同一张表，不过滤会重复报错）。
    void checkMetaMounts();
    // bug-190（批 14）：`#type` 的**泛型** `where`（`Decl::where`，AND）实例化校验。
    // 与 `MetaTypeDecl::mountWhere`（`#where`，OR，约束**挂载点**）是两个不同子句；
    // 后者由 checkWhere 校验，前者此前**从未被任何消费者读取**（本函数补上）。
    // 绑定构造：显式 `#Container<int>{...}` 取 `MetaConstructExpr::typeArgs`（经 rec.at），
    //   推断 `#Container{value = 5}` 从「字段类型 = typeParam」的字段值反推。
    // 判定复用 `evaluateWhere`（§5.3 三界全形态）。返回 false = 已报**恰好一条**诊断。
    bool checkMetaTypeWhere(const ct::MountRecord& rec, const ASTNode& at);
    // ============ feature-21 Phase 7：`where` 结构校验 ============
    // feature-21 Phase 7：`where` 结构校验 + `Self` 的声明期约束检查
    void checkGenericWhere(const Decl& decl);
    // `#fun` / `#type` 独立遍历（不走 declareTopLevel，只做前三条校验）
    void checkComptimeWhere(const Program& program);
    // 前三条校验（目标存在性 / 接口名存在性 / Self 位置）
    void checkWhereTargets(const Decl& decl, bool allowSelf);
    // 声明的「已引入类型参数」集合（Parser 之后的最终状态）
    void collectDeclTypeParams(const Decl& decl, std::set<std::string>& out) const;
    // 接口名存在性（符号表查询）
    bool isInterfaceName(const std::string& name) const;
    // `Self` → 方法所属类型（非泛型 receiver；泛型 receiver 返回空并在调用处报错）
    std::string resolveSelfTarget(const Decl& decl) const;
    const ct::MetaRegistry* metaRegistry_ = nullptr;
    const ct::MountTable* metaMounts_ = nullptr;
    std::string modulePath_;
    // feature-24 批 2：跨模块元数据上下文（只读）
    friend class meta::ModuleSummaryBuilder;
    const meta::CrossModuleContext* xmod_ = nullptr;
    // feature-24 批 3（T3）：导入投影/裁定① 所需的本模块运行时信息（analyze() 填充）
    //   · importDecls_：AST 顶层 ImportDecl 声明序（与 xmod_ importsOf 边同序，供诊断定位）；
    //   · currentImportNode_：当前正在投影的 import 声明节点（裁定① 报错锚点）；
    //   · curProgram_：当前 analyze 的 Program（仅 analyze 期间有效）；
    //   · importNameOrigin_：非别名导入符号名 → 来源模块名（裁定①/先到先得判定）。
    const Program* curProgram_ = nullptr;
    std::vector<const ImportDecl*> importDecls_;
    const ImportDecl* currentImportNode_ = nullptr;
    std::map<std::string, std::string> importNameOrigin_;
    // ============ feature-21 Phase 7（S3）：`by #f` 的编译期依赖 ============
    // 索引只读（DeclIndex 同模块优先 / TypeIndex 按名查 id）；Evaluator 每模块一个。
    const ct::DeclIndex* ctIndex_ = nullptr;
    const ct::TypeIndex* typeIndex_ = nullptr;
    std::unique_ptr<ct::Evaluator> evaluator_;

    // ============ 接口显式 impl（Interface 改造）============
    // receiverType 规范名 → 该 record 类型拥有的方法签名（buildTypeMethods 构建）
    std::map<std::string, std::vector<InterfaceSemType::MethodSig>> typeMethods_;
    // 跨模块导入的方法：接收者身份键（SymbolKey：目标模块路径 + 本地类型名）→ 方法签名。
    // feature-24 批 3（A7/A8/A14）：键从 "alias::Rec" 字符串迁移到 SymbolKey（不含别名）；
    //   多别名 import 同一依赖只保留一份（按方法名去重，见 projectModule）。
    // 与 typeMethods_ 分离存放——buildTypeMethods 会 clear typeMethods_（每模块只含
    // 本模块声明），而 importedMethods_ 由 installImports 投影且须在 analyze 全程存活，
    // 否则跨模块 record 方法调用被 bug-01 E013 误伤。
    std::map<meta::SymbolKey, std::vector<InterfaceSemType::MethodSig>> importedMethods_;
    // 批 8 T4（L3）：方法位同层重声明登记表 —— receiver **规范名** → 已声明的方法名集合
    //   （由 buildTypeMethods 填充与清空，与 typeMethods_ 同生命周期：每模块一遍）。
    //   为什么必须另起一张表、而不是复用 Scope 的键：
    //     方法符号在 SymbolTable 里按**裸名**登记（DeclChecker.cpp 的 MethodDecl 分支），
    //     同种同名 `Scope::define` 直接返回 false（不覆盖、也不报错 —— 返回值被忽略），
    //     所以「同一 receiver 两个同名方法」在 Sema 侧完全静默，一路到 g++ 才炸：
    //       error: 'int32_t P::m()' cannot be overloaded with 'int32_t P::m()'
    //       error: redefinition of 'int32_t P::m()'
    //     （实测 scripts/_ct2_probe/u_t4_same_receiver_dup.aura）。若把 Scope 的键改成
    //     限定名，会波及裸名 lookup / 方法值 / 反射 / CodeGen 的 recordMethods_ ——
    //     故**只加这张旁路表**。
    //   判据只回答「同一 receiver 上同一个方法名出现了两次吗」：**不同 receiver 同名
    //   必须保持合法**（实测 u_t4_diff_receiver ⇒ 1 / 2）。Aura 方法**不支持重载**
    //   （实测 u_t4_same_receiver_overload：同 receiver 同名不同参数时，方法表只保留
    //   第一个，调用 `p.m(10)` 报 `method 'm' expects 0 arguments, got 1`）⇒ 一律按
    //   重名报，不做签名区分。
    // feature-24 批 3：键仍为接收者**本地规范名**（recordMethodNames_ 只用于「本模块
    // 声明的方法名 vs 导入方法名」同名查重；导入方法按 receiver->name 登记 —— 旧行为
    // 的 exports.methods 键即本地 canonicalName，不含 alias）。bug-194 行为保持。
    std::map<std::string, std::set<std::string>> recordMethodNames_;

    // feature-13 C0-5 (2026-09-17): builtin import alias -> real module name
    // (e.g. "p" -> "path"), filled by registerBuiltinImportAliases from
    // `import path as p` declarations. Empty when no aliased builtin import.
    std::map<std::string, std::string> builtinModuleAliases_;
    // E3（批 E / CT_R3 §5.3，裁定 ③(b)）：本模块**本地定义**的类型名集合（TypeDecl 名；
    //   record / enum / 类型别名都算），在 analyze() 入口、declareTopLevel 之前填充。
    //   用途：判定方法/构造函数的 receiver 底层 record/enum 是本地类型还是导入类型。
    //   🔴 不能用 Symbol::isImported：本地 `type P = { ... }` 遮蔽同名导入类型时（e3j 探针），
    //   declareDecl 会把导入符号的 type 就地改写成本地类型，但 isImported 残留 true。
    //   单一判据入口见 importedReceiverDefName（declareDecl 防构造器覆盖 + buildTypeMethods 报诊断共用）。
    std::set<std::string> localTypeDeclNames_;
    // E3（bug-211）：receiverType 解析到底层 record/enum 的**导入类型**定义名（剥掉别名
    //   import 的 `alias::` 前缀与泛型实参）时返回该名（如 "P" / "Color"）；本地类型或
    //   非 record/enum receiver（未知类型/接口，recordTypeKey 为空）返回 ""。
    [[nodiscard]] std::string importedReceiverDefName(const std::string& receiverType) const;
    // E5（批 E / CT_R3 §5.5，Lead 裁定方案 B）：enum 实现接口（内置 Stringer 除外）的拒绝
    //   去重表 —— 同一 (enum, interface) 只报一条（多方法接口不重复刷屏）。
    //   键 = enum canonicalName + "\x1f" + interface 名；analyze() 入口清空。
    //   落点在 checkMethodBody 的 impl 一致性校验块（与 generic record impl 拒绝同位）。
    std::set<std::string> enumImplIfaceRejected_;
    // 第 1 遍末尾统一构建（resolveType 安全时刻）
    void buildTypeMethods(const Program& program);
    // receiverType 规范名（查符号表 RecordSemType.canonicalName）
    [[nodiscard]] std::string recordTypeKey(const std::string& receiverType) const;
    // receiverType 规范名 → 显式 impl 记录（declareTopLevel 收集；结构匹配已移除，
    // 接口实现必须显式声明 impl。isAssignable / Comparable / `where` 校验据此判定）
    // feature-24 批 3（A7/A8/A14）：键 = 接收者 SymbolKey（本地 {modulePath_, name} /
    //   导入目标 {targetPath, name} / 内置接口与目标均用真实键）；不再存 alias 字符串。
    //   ImplRef.iface 同为 SymbolKey（本地/导入/内置），比较一律键相等。
    // feature-21 P8（B8，v6 纠正）：**不得**存 `const SemType*`（resolveType 返回
    //   unique_ptr，implTypeArgs->inferredType 全仓无写回 ⇒ 裸指针必悬垂）。
    //   存 AST 指针（全编译期常驻），需要比较时现场 resolveType。
    std::map<meta::SymbolKey, std::vector<ImplRef>> recordImplIfaces_;
    // bug-147 遗留（接口类型名）：**跨模块导入的 impl 键**集合（SymbolKey）。
    //   为什么需要它：`verifyImplCompleteness` 原来只靠「键里含 `::`」识别跨模块 impl，
    //   但**非别名** import 的键就是裸名 ⇒ 修复前因「导入方查不到接口符号」而恰好被
    //   `!sym` 提前跳过；接口现在能导入了，该跳过条件失效 ⇒ 会在导入方误报
    //   `type 'Pt' implements interface 'Shape' but does not implement required method 'area'`。
    //   ⇒ 用这张显式集合（与键形态无关）标记「这条 impl 是借来的」，完整性由依赖模块自己验。
    std::set<meta::SymbolKey> importedImplKeys_;
    // 只读访问器（定义在 ImportProjection.cpp）：两侧都经 resolveTypeKey → SymbolKey 比较。
    //   · recKey 可为 canonicalName（本地 `Pt`/`Box<T>`、导入 `a::Pt`/`Pt`）或符号名；
    //   · iface 可为本地 `Shape`、导入 `a.Shape`、内置 `Stringer`/`Comparable`。
    //   内置接口键 {"builtin:interfaces", name} ⇒ 任意 record 可 impl（旧 bug-145 行为）；
    //   本地接口只匹配本地键、导入接口只匹配目标模块键（旧 bug-148 红线保持）。
    bool hasIface(std::string_view recKey, std::string_view iface) const;
    const std::vector<ImplRef>* implsOf(std::string_view recKey) const;
    // 显式 impl 完整性验证：record 声明 impl 接口 → 接口所有非默认方法必须已实现
    // （第 1 遍末尾调用；报错定位用带 impl 的方法声明节点）
    void verifyImplCompleteness(const Program& program);

    // ============ feature-21 Phase 5：`#where` 五界校验 ============
    // 定义在 Checker/MetaMountChecker.cpp（change.md §4.2）。
    // checkWhere：`#where` 顶层 OR；checkBound：单个界；implHas：查 recordImplIfaces_
    // （键统一经 recordTypeKey 规范化，禁止在别处复制一份规则）
    // feature-21 P5c（5c-4）：`#where` 校验需要挂载记录（消费 EvalPass 写回的 `byResults`），
    // 故 checkBound/checkWhere 显式接收 `rec`/`itemIndex`/`packPath`；失败原因写入
    // `lastMountFail_`（F7：各失败分支**覆盖写**，保留最后一个失败项），由
    // `checkMetaMounts` 拼进**唯一**一条诊断（B2）。
    bool checkBound(const ct::MountRecord& rec, const Decl& decl, const Bound& b,
                    const std::string& target, std::size_t itemIndex,
                    std::vector<std::size_t>& packPath);
    bool checkWhere(const ct::MountRecord& rec, const Decl& decl, const WhereClause& where);
    const ct::ByResult* findByResult(const ct::MountRecord& rec, std::size_t itemIndex,
                                     const std::vector<std::size_t>& packPath,
                                     const std::string& funName) const;
    std::string lastMountFail_;          // F7：最后一个失败项的原因
    // feature-24 批 8（D1 残余）：来源属于依赖模块的跨模块求值诊断（where/模板参数解析/
    //   跨模块元数据字段类型）按 reportOrigin 归属依赖模块（file + 源码行快照）；空或
    //   == modulePath_ 时保持本地 diag_.error（既有语义不变）。ErrorOriginScope 在解析
    //   依赖模块 AST 子树期间设置/恢复（RAII；异常安全）。
    std::string errorOriginModule_;
    struct ErrorOriginScope {
        SemAnalyzer& s;
        std::string saved;
        ErrorOriginScope(SemAnalyzer& a, std::string m)
            : s(a), saved(std::move(a.errorOriginModule_)) {
            a.errorOriginModule_ = std::move(m);
        }
        ~ErrorOriginScope() { s.errorOriginModule_ = std::move(saved); }
        ErrorOriginScope(const ErrorOriginScope&) = delete;
        ErrorOriginScope& operator=(const ErrorOriginScope&) = delete;
    };
    // feature-21 P8（B8）：**精确比较**接口泛型实参。
    //   · 两版都**去 const**（函数体内要调非 const 的 resolveType，见 SemAnalyzer.h:97；
    //     调用点全在非 const 上下文：checkGenericWhere / evaluateBound / checkBound）。
    //   · string 版第 3 参默认值**只写在声明**（定义处重复写 = C++ 编译错误）。
    //   · `implArgs == nullptr` 或 `empty()` 都视为「调用方未约束实参」。
    bool implHas(const std::string& typeName, const std::string& iface,
                 const std::vector<const SemType*>* implArgs = nullptr);
    // feature-21 Phase 7：SemType 版本（evaluateBound 用）。
    bool implHas(const SemType& concrete, const std::string& iface,
                 const std::vector<const SemType*>& implArgs);
};

} // namespace Aura
