#pragma once

#include "../AST/ASTNode.h"
#include "../AST/Expr.h"
#include "../AST/Stmt.h"
#include "../AST/Type.h"
#include "../AST/AstWalk.h"
#include "../Diag/DiagnosticEngine.h"
// 🔵 feature-21 P5-6（change.md §10）：`CodeGenConfig::annotations` 持 `std::vector<AnnotSerialized>`
//   ⇒ 需完整类型（vector 的析构/拷贝要求元素完整）⇒ 直接包含本头（它只前向声明 AST 类型，无循环）。
#include "MetaCollect.h"
#include "CgTypes.h"       // feature-24 批 4：MetadataSink/NullMetadata；批 9（S1）：纯数据类型
#include "CgState.h"       // feature-24 批 9（S2）：六组状态
#include "CgContext.h"     // feature-24 批 9（S2）：生成上下文（diag + 六组状态）
#include "CgGuards.h"      // feature-24 批 9（S1/D2）：5 个 RAII 守卫（持 CgContext&）
#include "CgModuleEnv.h"   // feature-24 批 4：CgModuleEnv（唯一派生点 + ModuleView 查询门面）
#include "CgTypeSystem.h"   // feature-24 批 10-A（P5-2）：子系统
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgStmtEmitter.h"
#include "CgExprEmitter.h"
#include <cassert>   // feature-15：内部不变式断言（NDEBUG 生效；AURA_DEBUG 全仓无定义）
#include <cstdint>   // feature-18 P3：C.fn.throwSiteLocalSeq_ / kSlotsPerModule / C.fn.throwSiteModuleIdx_
#include <map>
#include <memory>
#include <ostream>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Aura {

class SemAnalyzer;

// P4/P3b：SemType 层级前向声明（genUnionDispatch / genMatchStmt 用）
struct SemType;
struct UnionSemType;
struct OptionalSemType;
struct InterfaceSemType;
struct ListSemType;
// feature-20（enum）批 3：enum 类型真源类型（成员表 C.types.enumTypes_ / enumTypeOf）
struct EnumSemType;

// feature-24 批 6：旧导出表 `ModuleExports` 已删除（CodeGen 从 ModuleSummary/ModuleView 取数，
//   跨模块查询统一经 CgModuleEnv）。GenerateOptions 是 generate 的唯一入口选项；
//   feature-24 批 9（S1）：GenerateOptions / CompileUnit / CodeGenConfig / CodeGenImport /
//   PendingMethod / TypeMapEntry / MetadataSink 等纯数据类型已迁入 CgTypes.h（本文件已 include）。

// ============================================================
// CodeGenerator —— Aura → C++20 翻译器
// ============================================================
class CodeGenerator {
public:
    CodeGenerator(DiagnosticEngine& diag);

    // -- 主入口（feature-24 批 6：GenerateOptions 成为唯一签名；旧 9 参重载已删除）--
    //   · `opts.xmod` 提供 `CrossModuleContext`（CodeGen 从 ModuleSummary/ModuleView 取数）；
    //   · `opts.metaCollector` 走 `MetadataSink`（`NullMetadata` = 不收集元数据，合法模式；
    //     裸 `nullptr` 不编译；门控契约见 CgTypes.h）。
    [[nodiscard]] CompileUnit generate(const Program& program, const GenerateOptions& opts);

    // -- 协程判定入口 --
    // feature-24 批 6：旧 `decideCoro(FunDecl/MethodDecl/BlockStmt)` 与 `CoroDecision` 已删除；
    //   具名函数/方法协程事实来自 ModuleSummary（`env_.isCoroutineFn/Method`）。
    // bug-78：闭包体挂起点扫描入口——复用 CoroScanner（io.async / channel send|receive /
    // 协程函数与协程闭包调用 / 嵌套闭包穿透），替代原 IoDetector 的「仅 io.xxx 语句」
    // 启发式，消除「调用其它协程闭包」「纯挂起表达式（无 io.xxx）」两类漏判。
    [[nodiscard]] bool closureBodyIsCoro(const BlockStmt& body) const;

    // -- 错误 --
    const std::vector<std::string>& errors() const { return C.diag.errorMessages(); }

    // feature-18 P2：把 ExprGen.cpp 原 file-static 的转义函数提升为成员（先例：isHeapSemType）。
    // 用途：C.mod.sourceFile_ 是真实文件路径（Windows 含 `\`），必须转义后才能拼进生成的 C++
    //       字符串字面量，否则 GCC unknown escape sequence 丢弃反斜杠 ⇒ Error.file 失真。
    // 🔴 feature-18 P3（O40-(a) 裁定，2026-10-01）：本声明由 `private:` 段（本文件原 `:428`）
    //   **移入 `public:` 段** —— 依据：`MetaEmit` 的 4 个自由函数**无 friend 关系**、也不是
    //   成员，原本**够不着**它；而 `kSymbolTable[].file` 的渲染必须与 `C.mod.sourceFile_` 用**同一份**
    //   转义规则（E1 的血泪教训：转义规则只能有一份）。**只移动声明（含注释），签名与函数体不动。**
    static std::string escapeStringLiteral(const std::string& s);

    // feature-21 P8（B1）：标识符转义（safeName）必须与 record 字段/方法声明**同源**——
    //   `kFieldTable` 的 `offsetof(<record>, <member>)` 成员名由 `MetaEmit` 拼出，
    //   必须与 `DeclGen.cpp:97` 的 `safeName(f.name)` 逐字一致（禁止手写拼名）。
    //   ⚠️ 实测修正（change.md 1.9 注称「public 段声明」：实际原在 `private:` 段，MetaEmit 够不着）
    //   ⇒ **只移动声明到 public**（签名与函数体不动；先例 escapeStringLiteral，见上）。
    static std::string safeName(const std::string& name);

    // feature-18 P3 §3.9：throwSite 的**模块序号**（多文件 = `orderedModules` 下标；单文件 = 0）。
    // ⚠️ 实测差异（见回报 §6）：change.md §3.9 要求 `moduleIdx` 在 `genThrowStmt` 内可用，并说
    //   「作为 `generate()` 的入参（或随 collector 的构造参数组一起传入）」 —— 但 §3.4(d) 把
    //   `generate()` 签名锁死为「末尾只追加 `MetaCollector*`」、§3.4(c) 又声明 `moduleIdx_`
    //   成员**已删**，且简报 T4 把 collector 的构造锁死为**两参** ⇒ **该值没有任何载体**。
    //   本批取**最小侵入**：新增一个显式 setter（既有签名/collector 构造均不变）。
    void setThrowSiteModuleIdx(uint32_t idx) { C.fn.throwSiteModuleIdx_ = idx; }

    // feature-24 批 10-A（P5-2）：子系统（CgStmtEmitter::genThrowStmt）需要该常量；
    //   原为 private，现移入 public（仅访问权限变化，值/语义不变；10-B 可再收进 Impl）。
    static constexpr uint32_t kSlotsPerModule = 256;

    // ============================================================
    // 重构第二轮（2026-09-12）：genFunExpr 拆分的私有辅助成员
    // 纯机械提取——逻辑一字未改，仅把原 genFunExpr 的四段搬移为独立成员。
    // ============================================================

private:

    // ============================================================
    // 状态
    // ============================================================

    // feature-24 批 9（S2）：生成上下文（diag + 六组状态）。原数据字段已迁入
    //   CgState.h（经 CgContext.h 可见）；此处仅持 `CgContext C`。
    //   例外（Lead D3）：`CgModuleEnv env_` 与 `xmod_` 仍为本类直接成员。
    CgContext C;
    // feature-24 批 10-A（P5-2）：5 个子系统实例（顺序：C 之后；ctor 接线 C.<ptr>）
    CgTypeSystem typeSys_{C};
    CgNameScopes nameScopes_{C};
    CgDeclEmitter decls_{C};
    CgStmtEmitter stmts_{C};
    CgExprEmitter exprs_{C};

    // ---- feature-18 P3 §3.9：throwSite 接线（裁定 ⑤ / 裁定 ⑧）----
    // 本模块内 throw 点自增序号（每 CG 一份 ⇒ 并行安全；**单调、不 restore**）
    // 裁定⑧：每模块 256 个槽位（支持 16 模块 × 256 点）；见 §9-V12

    // feature-24 批 9（S1/D2）：FrameIdGuard 已迁入 CgGuards.h（持 `CgContext&`；
    //   构造/析构实现仍在 CodeGen.cpp，`FrameIdGuard::` 限定名）。

    // M4：当前嵌套闭包链中已由 returnOnlyGenerics 机制声明 `using <名>` 的泛型名集合。
    // genFunExpr 生成 `using U = decltype(...)` 前查此集合：若 U 已由外层闭包声明（内层
    // 闭包引用外层闭包 returnOnlyGenerics 的 U），跳过重复声明、直接复用外层别名——
    // C++ 嵌套 lambda 体内对外层 lambda 局部类型别名可见（已验证）。避免内层 using U
    // 与外层 using U 嵌套遮蔽且内层按自身 delegate/srcType 重新推导与外层不一致。
    // genFunExpr 进入时保存、退出时恢复（兄弟闭包互不影响）。

    // bug-03/bug-04：正在生成 return 语句的返回表达式（genReturnStmt 内 RAII 置位/恢复）。
    // genListExpr 空列表兜底仅在此时用 ctx().ret.cppType 提取元素（return 上下文限定，
    // 非 return 场景——无标注 let/实参/字段初始化——保持 ctx().tParams 兜底，守 A==U 回归）。

    // 当前闭包体生成深度（genFunExpr 进入闭包体 ++、退出 --）。genReturnStmt 据此
    // 区分闭包（None 返回 → lambda 签名 `-> aura_rt::NoneType`，裸 return; 须补
    // `return aura_rt::NoneType{};`）与顶层函数/方法（None 返回 → void 签名，
    // 裸 `return;` 合法，bug-27 配套 C 的前提）

    // 字符串类型变量名集合（用于 genBinaryExpr 检测 string + T 拼接）

    // feature-21 P8（D13）：当前函数内「C++ 类型 = aura_rt::reflect::Any」的变量名集合
    //（Any 形参 / Any 局部 let；由 DeclFun 三处形参根、StmtLet 的 Any 根登记）。
    // 用途：闭包捕获这些变量时槽是 Any 值 ⇒ desc 走 anySlotOffsets（kind-aware），
    // 不进 ptrFieldOffsets（否则 I64/F64 的 v.p 位模式被当指针解引用 ⇒ 0xC0000005）。
    // ⚠️ 仅作**生成期选择**；生成代码内仍以 std::is_same_v<槽类型, Any> 精确复核。

    // P1：栈上视图变量名集合（接口视图 / 迭代器视图，经 ViewRoot 包裹）
    // 视图含 GC 指针 self，compact 不重写栈上裸指针（GC 只重写 GcRootHandle），
    // 必须用 ViewRoot 注册 self 为 GcRootHandle，GC 后 get() 重建视图取最新 self。
    // genIdentifier 遇到这些变量名时生成 .get()

    // P2b：视图变量名 → 视图 C++ 类型名（genFunExpr 闭包捕获转 Global ViewRoot 用）
    // 与 C.syms.viewRootVarNames_ 一一对应填充；key 与 C.syms.viewRootVarNames_ 保持一致

    // GC 根变量名 → C++ 类型映射（如 "greeting" → "aura_rt::GcString*"）
    // genFunExpr 的 init-capture 需要类型信息生成 GcSharedRoot<T>
    // feature-15 S9-C3：本表同时充当「该变量是带 `.get()` 的 GC 根」的唯一判据
    //   （原独立名字集已删除；本表登记范围与之逐点一致，见 S9-C3 门禁实证）。

    // ---- bug-184：C++ 名作用域栈（bug-182「同层重复声明诊断」的 CodeGen 侧对偶）----
    //   语言层存在**两层作用域而 C++ 只有一层/同名**的形态：
    //     · 形参 vs 函数体首层的 `let`（Sema: checkFunBody 进 Function 层后 checkBlock 再进块层）
    //     · for 迭代变量 vs 循环体首层的 `let`
    //     · 嵌套块的同名 `let`（内层遮蔽外层）
    //   若二者映射到同一个 C++ 名，内层声明会**遮蔽**外层 ⇒
    //     ① 按名表（本表、C.syms.viewRootTypes_ 等）被内层类型覆盖，块退出无恢复 ——
    //        外层后续引用读到内层的类型 ⇒ 生成错的 `.get()` / 错根化；
    //     ② `<var>_raw` / 句柄对象同名同址，C++ 侧语义即错。
    //   故：**内层同名声明改用 `<base>_<n>`**；外层永远保留原名。
    //   合法性：Aura 的 Sema 已禁止同层重复声明（bug-182）⇒ 本栈每层至多一个同名。
    //   ⚠️ 只承担「源码名 → C++ 名」的映射；**不**参与成员/字段名（那些不过栈）。
    // 冲突后缀计数（按 base 名）：保证 `x_1`、`x_2` 全局唯一前缀递增。
    // 只在真发生冲突时推进 ⇒ 不影响无冲突代码的产物。

    // 导入的命名空间名集合（路径名 + 别名，用于 genMethodCall 判断是否用 ::）

    // ---- 本单元的 import 表（generate() 入口缓存）----
    //   feature-24 批 4：import 项不再携带旧导出表指针；跨模块符号事实从
    //   `xmod_`/`ModuleView` 查询（见 CgModuleEnv 与导入辅助）。
    // ---- feature-24 批 4：CgModuleEnv（唯一派生点）+ 跨模块元数据上下文（generate 入口赋值）----
    CgModuleEnv env_;

    // feature-24 批 5/6：导入 impl 相关旧表（`importedImplMethodIface_` /
    //   `importedImplAdapters_`）与旧 `importedImplAdapterCppName` 辅助均已删除 ——
    //   消费点走 summary MethodFact::implIface + env_.adapterRef / env_.implAdapterFullName。
    // feature-24 批 4：原 `collectImportedImpls` / `collectImportedFnIfaceParams` /
    //   `collectImportedMethodIfaceParams` 已删除 —— 由 CgModuleEnv 单源派生。

    // channel 类型变量名集合（用于 genMethodCall 的 co_await 判定和 genForStmt 展开）

    // record struct 的字段名集合（key = struct name），用于检测方法名与字段名冲突

    // feature-24 批 6（D3）：旧 fnInterfaceParams_ 表已删除 —— 接口形参位置统一走
    //   env_.funcIfaceParams / env_.methodIfaceParams（本地/导入/内置同一出口）。

    // 函数名 → 其 FunctionType 参数的位置（用于 genCallExpr 中包装裸 lambda 为 std::function）

    // bug-07：方法键 "ReceiverType.methodName" → FunctionType 形参位置（idx, ftStr）。
    // 与 C.syms.fnCallbackParams_ 同机制（record 方法由 genMethodDecl A 遍注册；构造函数已走
    // C.syms.fnCallbackParams_[receiverType]）。仅模板方法 + 参数 FunctionType 含"非 receiver
    // 泛型名"（方法自身裸泛型 U，receiver 泛型区分信号：T ∈ receiverTypeArgs 不注册/
    // 不包装，t8 回归）才注册。供 genMethodCall 对闭包实参包装 std::function——U 无 Sema
    // 实例化点（receiver 代换只替换 receiverTypeArgs 的 T），只能靠 g++ 从其他实参推导。

    // feature-24 批 6（D3）：旧 `fnParamCppTypes_` / `ctorTemplateParams_` /
    //   `methodParamCppTypes_` / `methodInterfaceParams_` / `fnDefaultArgs_` /
    //   `fnParamTypeExprs_` / `methodDefaultArgs_` 表已删除 —— 统一走 env_ 查询
    //   （funcParamCppTypes / ctorParamCppTypes / methodParamCppTypes / funcIfaceParams /
    //    methodIfaceParams / defaultsOf* / defaultsOfMethod）。

    // M3：调用点补默认参数闭包时，闭包参数/返回类型中引用的函数模板泛型名 → 调用点
    // 物化后的 C++ 具体类型（如 T → "int32_t"）。仅函数默认参数补全路径设置（方法
    // methodDefaultArgs_ 不设：P4-9 已靠 receiver 具体类型让模板 lambda 隐式转换），
    // 作用域为补全的 genExpr 调用（生成后恢复）。genFunExpr / mapType / mapGenericRef
    // 据其生成普通 lambda（[](int32_t x)->int32_t），避免模板 lambda 无法向具体
    // std::function<int(int)> 函数模板形参推导匹配（g++ no matching / couldn't deduce）。

    // feature-24 批 5：`crossDefaults_` / `crossModuleParamSemTypes_` 已删除（消费点
    //   改走 env_.defaultsOf*/funcFact；GeneratesOptions 的两个过渡字段同步删除）。

    // let/const 声明中类型标注的显式模板参数（如 math.Pair<float, bool> → {"float", "bool"}）
    // genLetStmt 设置，genMethodCall 的 ns-ctor 路径消费后清空

    // #1：当前显式 Optional<X> 初始化器的目标元素 C++ 名（空 = 非 Optional 目标）。
    // genOptionalTargetInit 设置/恢复，使条件表达式/传参等复合初始化器内嵌的
    // some() 感知目标元素（genCallExpr some() 分支消费）；嵌套 some() 时临时清空
    // 以保持 CTAD。绝不依赖 C.fn.expectedTemplateArgs_（可能被非 Optional 泛型标注污染）。

    // 错误类型泄漏兜底：error_type 到达 CodeGen 时只报一次干净错误
    // （Sema 应已拦截；此处防漏网之鱼变成 C++ 模板错误）

    // 错误列表
};

// feature-24 批 9（S1）：GenerateOptions 等纯数据类型已迁入 CgTypes.h。
// feature-24 批 9（S1/D2）：IterVarGuard / CgNameScopeGuard / DeclWhereScope / IoSyncScope /
//   FrameIdGuard 已迁入 CgGuards.h（全部持 `CgContext&`）。

} // namespace Aura
