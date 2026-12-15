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
#include <cassert>   // feature-15：内部不变式断言（NDEBUG 生效；AURA_DEBUG 全仓无定义）
#include <cstdint>   // feature-18 P3：throwSiteLocalSeq_ / kSlotsPerModule / throwSiteModuleIdx_
#include <map>
#include <memory>
#include <ostream>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aura {

class SemAnalyzer;

// feature-18 P3：元数据收集器（per-module 本地实例；完整定义见 MetaCollect.h）
class MetaCollector;

// P4/P3b：SemType 层级前向声明（genUnionDispatch / genMatchStmt 用）
struct SemType;
struct UnionSemType;
struct OptionalSemType;
struct InterfaceSemType;
struct ListSemType;
// feature-20（enum）批 3：enum 类型真源类型（成员表 enumTypes_ / enumTypeOf）
struct EnumSemType;

// ============================================================
// 跨模块缺陷族 145/146/147（本批）：依赖模块的导出符号表
// ------------------------------------------------------------
// Sema 端**早已**产出全部所需元信息（`ModuleExports`：types / funcs / ctors /
//   methods / typeWhere / typeParams / impls），但 CodeGen 侧的 `CodeGenImport`
//   只有 path/alias/modName/nsName/artifactKey —— **拿不到符号表** ⇒ 三个下游后果：
//   · bug-147 非别名 import 的符号归属丢失 ⇒ 生成裸名 `twice(3)`（g++ 找不到）
//   · bug-146 跨模块构造：别名形态生成 `lib->C(7)`；非别名形态 Sema 侧 ctor 丢失
//   · bug-145 跨模块 `impl Stringer/Comparable` 不可见 ⇒ `str(p)` 退化成 `string_of(bool)`
// ⇒ 只加一个**只读指针**把管道打通（不复制符号表，不改变所有权）。
// 生命周期：`ModuleManager` 持有 `ModuleInfo::exports`，整次编译期常驻；
//   与 `impls`/`typeWhere` 存 AST 指针**同一约定**（那些也是编译期常驻、只读）。
// 并发：多文件模式下每个 `runCgModule` 任务只**读**依赖模块的 exports（Sema 阶段
//   已全部写完），无写者 ⇒ 与 `mgr.modules()` 并发读同一安全级别。
// ============================================================
struct ModuleExports;

// ============================================================
// PendingMethod — 暂存方法签名，供 genRecordStruct 嵌入 struct
// ============================================================
struct PendingMethod {
    std::string receiverType;
    std::string methodName;
    // 批 5（T3）：方法声明源位置（`fun` 关键字处，Parser::parseMethodDecl 的 setNodePos）
    //   —— 供生成期诊断（壳保留名冲突）打出行列，替代此前的 `--> …:0:0`。
    //   0 = 未知（保守：调用方回退到宿主 TypeDecl 的行列）。
    int declLine = 0;
    int declCol  = 0;
    std::string returnTypeStr;
    std::vector<std::string> paramTypes;
    std::vector<std::string> paramNames;
    // bug-07：方法模板参数中"非 receiver 泛型"部分（collectMethodTParams 去掉
    // receiverTypeArgs）。struct 内方法声明需要为其生成 `template<...>` 前缀——
    // receiver 泛型（如 Box<T> 的 T）已在 struct 模板作用域内无需重复声明，而
    // 方法自身裸泛型（如 apply(f: fun(U)->U) 的 U）在非模板/模板 struct 内均不在
    // 作用域 → 须声明为类内函数模板。定义侧 genMethodDecl 已按完整 tparams 模板化。
    std::vector<std::string> templateParams;
};

// ============================================================
// CompileUnit — 一个编译单元的输出文件
//
// 每个 .aura 文件翻译为一个 .cpp 文件，可能有对应的 .h。
// header  — #include / 前向声明 / 接口定义
// impl    — 函数实现
// footer  — 标准入口（main 函数所在编译单元）
// ============================================================
struct CompileUnit {
    std::string moduleName;    // 文件名（去 .aura）
    std::string nsName;        // C++ 命名空间（如 aura_mod_math_utils，空 = 无命名空间包裹）
    std::string header;        // 头文件内容（类型定义、接口类、函数声明）
    std::string impl;          // 实现文件内容（函数体、_desc 实例）
    std::string metaImpl;      // feature-18 P3：符号元数据表定义段（**单文件 Inline 模式**下非空）
                               // 由 main.cpp 拼在 impl **之前**（表必须早于使用点）
    std::string footer;        // 主入口 int main(...)
    bool        hasMain = false;
};

// ============================================================
// CodeGenConfig — 编译器配置（来自 SemAnalyzer 的 #config 指令）
// ============================================================
struct CodeGenConfig {
    bool ioSync = false;  // #io.sync = true → 同步模式

    // feature-18 P3：元数据表落地形态
    enum class MetaMode { Inline, External };
    MetaMode metaMode = MetaMode::Inline;   // 单文件 = Inline（内嵌 metaImpl）；多文件 = External（aura.meta.h/.cpp）

    // ---- 🔵 feature-21 Phase 5（P5-6，change.md §8.3 / §8.4 / §10）：注解通道 + 运行期表 gate ----
    // `annotations`：由 `main` 用 `serializeMounts(mounts, modulePath)` 产出的**本模块**挂载，
    //   经 `CodeGenerator` 在 A 遍收集之后、`finalize()` 之前交给 `MetaCollector::collectAnnotations`
    //   （M14）。多文件按模块路径裁剪（`serializeMounts` 内过滤），故这里只持本模块的条目。
    // `reflectUsed`：**零成本 gate** —— 无 `import reflect` 时为 false ⇒ 不发射任何注解数组/表，
    //   产物逐字节不变（B6'）。多文件 = 任一模块 import reflect（§10）。
    std::vector<AnnotSerialized> annotations;
    bool reflectUsed = false;

    // ---- feature-15 S6/S7：帧级根表 ----
    // feature-15 S9-C7：旧轨（GcRootHandle 发射分支）已删除，帧根表是**唯一**路径 ⇒
    //   本标志恒为 true。保留字段而不删的理由：它仍参与生成骨架的门控（emitRootFrame /
    //   genBlock 守卫）读值，删字段要连带改多处结构，风险远大于收益。
    bool     frameRoots = true;   // 恒为 true（S9-C7 起旧轨已删）

    // 从 SemAnalyzer 中提取所有 #config 配置项（对外唯一入口）
    void setConfig(const SemAnalyzer& sema);
};

// ============================================================
// ImportInfo — 一条 import 信息（供 CodeGen 生成 #include + 别名）
// ============================================================
struct CodeGenImport {
    std::string path;       // 导入路径（用于 #include 解析）
    std::string alias;      // as 别名（空 = 无别名）
    std::string modName;    // 模块名（用作命名空间别名键，如 "math_utils"）
    bool        isBuiltin;  // 内置模块
    std::string nsName;     // 目标命名空间
    // ---- bug-94：依赖模块的【产物身份键】----
    //   多文件撞车工程下 = 相对路径 slug；空串 ⇒ 回落裸 stem
    //   （单文件 / 测试路径 / 非撞车工程 ⇒ 行为逐字节不变）
    std::string artifactKey;
    // ---- 跨模块缺陷族 145/146/147：依赖模块的导出符号表（只读，见文件顶部前向声明处说明）----
    //   非 builtin 且依赖模块已解析 ⇒ 非空；builtin / 依赖缺失 ⇒ nullptr
    //   （所有新增消费点都必须先判空，空 ⇒ 行为与改动前逐字节一致）。
    const ModuleExports* exports = nullptr;
};

// ============================================================
// CoroDecision — 协程判定结果
//
// plan §4.8: 编译器扫描函数体决定是否生成协程。
//   Plain     → 普通 C++ 函数（直接返回 T）
//   Coroutine → C++20 协程（返回 task<T>）
// ============================================================
enum class CoroDecision {
    Plain,     // 无需挂起 → 普通函数
    Coroutine, // 需要挂起 → task<T> + co_await/co_return
};

// ============================================================
// TypeMapEntry — 一条类型映射记录
//
// plan §4.1: 类型映射规则表
// ============================================================
struct TypeMapEntry {
    std::string auraName;      // Aura 类型名（如 "int", "User"）
    std::string cppType;       // C++ 类型名（如 "int32_t", "User*"）
    bool        isPointer;     // 是否为指针类型（堆对象）
    bool        isGeneric;     // 是否为泛型参数
};

// ============================================================
// MetadataSink —— `generate()` 的元数据收集目标
//
// 🔴 **为什么不用裸 `MetaCollector*`**（2026-10-02，主人裁定 + §11.11 的教训）：
//    feature-18 P3 把收集器作为**末位裸指针**加入时，调用点写作 `nullptr` 或干脆省略
//    —— **9 个调用点里 4 个静默漏传**，两种写法**看起来完全一样**：读代码分不出
//    "我是故意不收集" 还是 "我忘了传" ⇒ 配上当时的硬报错 ⇒ **416 个单测转红**。
//    ⇒ 改为**具名、强类型**的表达：**不收集就显式写 `NullMetadata`** ⇒
//      ① **`nullptr` 不再编译**（强制在这一点上表态）；
//      ② 调用点自解释，评审时一眼可辨。
// ============================================================
struct MetadataSink {
    MetaCollector* collector = nullptr;

    /// 「收集到指定 collector」（**非空**引用）
    static MetadataSink collect(MetaCollector& c) noexcept { return MetadataSink{&c}; }

    /// 从**可空**指针构造：`nullptr` ⇒ 等价 `NullMetadata`（不收集）。
    /// ⚠️ 存在的理由（实测教训）：测试里 `collectors[modPath].get()` / `out.meta.get()`
    ///     **可能是 nullptr**（"本模块没有 collector"是合法状态）。若直接写 `*ptr` 会
    ///     **在空的 unique_ptr 上解引用** ⇒ `unique_ptr::operator*` 断言崩溃。
    static MetadataSink of(MetaCollector* c) noexcept { return MetadataSink{c}; }

    /// 语义：本趟**要**收集元数据（发射元数据表）
    explicit operator bool() const noexcept { return collector != nullptr; }
    MetaCollector* operator->() const noexcept { return collector; }
    MetaCollector& operator*()  const noexcept { return *collector; }
};

/// 🔴 **显式「本趟不收集元数据」哨兵** —— `generate()` 末位参数的合法取值之一。
///
/// 语义：**不发射元数据表 ⇒ 不注入帧/行号**（§11.11 的门控），产物等价于 feature-17。
/// 适用：不关心 `Error.stack` 的调用方（如测试框架 `compileSource`、纯前端分析）。
///
/// ⚠️ 传 `nullptr` **不编译** —— 必须写 `NullMetadata`（表态）或 `MetadataSink::collect(c)`。
inline constexpr MetadataSink NullMetadata{};

// ============================================================
// CodeGenerator —— Aura → C++20 翻译器
// ============================================================
class CodeGenerator {
public:
    // 跨模块函数默认参数：模块命名空间名 → (函数名 → 默认值表达式数组)（C5.4）
    // AST 指针来自依赖模块 ModuleInfo.exports（常驻内存，多文件 CodeGen 并行只读）
    using CrossModuleDefaults = std::map<std::string,
        std::map<std::string, std::vector<const ASTNode*>>>;

    // bug-06：跨模块函数形参 SemType：模块命名空间名 → (函数名 → 形参 SemType 指针数组)。
    // 与 crossDefaults_ 同源（依赖模块 exports.funcs 的 SymParam.type），供 genMethodCall
    // isNs 分支做 FunctionType 形参 std::function 包装 / 默认参数闭包物化收集。指针与
    // crossDefaults_ 的 AST 指针同生命周期（依赖模块 exports 常驻内存，多文件 CodeGen
    // 并行只读），跨模块函数不注册进 fnParamTypeExprs_/fnCallbackParams_（仅本模块）。
    using CrossModuleParamSemTypes = std::map<std::string,
        std::map<std::string, std::vector<const SemType*>>>;

    CodeGenerator(DiagnosticEngine& diag);

    // -- 主入口 --
    // 生成一个编译单元（.aura → .cpp/.h）
    // crossDefaults: 跨模块函数默认参数表（C5.4，多文件模式由 main.cpp 构造）
    // crossParamSemTypes: 跨模块函数形参 SemType 表（bug-06，main.cpp 与 crossDefaults
    //   同源构造，供 isNs 分支回调包装/默认参数闭包物化）
    //
    // 🔴 **`metaCollector` 的门控契约**（2026-10-02 主 Agent 裁定，附实测）：
    //    背景：feature-18 P3 把它作为**末位带默认值的参数**加入（`= nullptr`），结果
    //    **9 个调用点里 4 个静默漏传** ⇒ 配上 `emitEntryFrame` 的硬报错 ⇒ **416 个单测转红**
    //    （完整复盘见 `change.md §11.11`）。
    //
    //    **为什么保留默认值**（实测而非臆断）：C++ **不允许**「前面参数有默认值、后面参数没有」
    //      —— `int f(int a, int b = 1, int c);` 是 ill-formed（g++：`default argument missing
    //      for parameter 3`）。⇒ 要让本参数必填，就必须**删掉前面 8 个默认值** ⇒ 9 个位置参数
    //      遍布 9 个调用点，可读性代价不可接受。⇒ **保留默认值，用契约 + 显式化 + 测试兜住。**
    //
    //    **取值（`MetadataSink`，见上方定义）**：
    //      ① **`NullMetadata`** = 「我这一趟**不收集**元数据」—— **合法模式**，不是错误：
    //         不发射元数据表 ⇒ **不注入帧/行号**（§11.11 的门控），产物与 feature-17 逐字一致。
    //         ⚠️ **不能写 `nullptr`** —— `MetadataSink` 是强类型，裸 `nullptr` **不编译**
    //            （主人 2026-10-02 裁定：让"不收集"具名可读，而不是一个像"漏传"的 `nullptr`）。
    //      ② **`MetadataSink::collect(c)`** = 收集（`main.cpp` 两条产品路径 + 元数据用例）。
    //      ③ **框架咽喉点显式化**：`test/framework/test_helpers.h` 的 `compileSource` 显式写
    //         `NullMetadata` —— 411/416 个红的入口就是它。
    //      ④ **禁止**再给本函数新增带默认值的参数：新增参数若参与**门控**，其默认值就是
    //         下一个「静默漏传」；应改为参数对象 `GenerateOptions`。
    //      ⑤ 本门控由**测试**兜底：`CodeGenFrame.NoCollector*` 用例显式断言「`NullMetadata`
    //         不报错 且 产物零注入」。
    [[nodiscard]] CompileUnit generate(const Program& program,
                                        const std::string& moduleName = "main",
                                        const std::vector<CodeGenImport>& imports = {},
                                        const std::string& nsName = "",
                                        const CodeGenConfig& config = {},
                                        const CrossModuleDefaults& crossDefaults = {},
                                        const CrossModuleParamSemTypes& crossParamSemTypes = {},
                                        const std::string& sourcePath = "",
                                        MetadataSink metaCollector = NullMetadata);  // ← feature-18 P3 新增（末位，§3.4(d)）

    // -- 协程判定入口 --
    [[nodiscard]] CoroDecision decideCoro(const FunDecl& decl) const;
    [[nodiscard]] CoroDecision decideCoro(const MethodDecl& decl) const;
    // feature-12 批次 3 · 5.1b：接口默认方法体协程判定（体内含 sync/spawn → 须协程化）
    [[nodiscard]] bool decideCoro(const BlockStmt& body) const;
    // feature-12 批次 3 · 5.1b：按方法名反查接口名（纯虚/默认方法）。
    // 用于调用点判定「接口视图接收者的方法是否为协程」（inferredType 缺失时的
    // 同源兜底；键格式 = "接口名.方法名"，与 coroutineFunctions_ 登记键一致）。
    [[nodiscard]] std::string ifaceNameForMethod(const std::string& methodName) const;
    // bug-78：闭包体挂起点扫描入口——复用 CoroScanner（io.async / channel send|receive /
    // 协程函数与协程闭包调用 / 嵌套闭包穿透），替代原 IoDetector 的「仅 io.xxx 语句」
    // 启发式，消除「调用其它协程闭包」「纯挂起表达式（无 io.xxx）」两类漏判。
    [[nodiscard]] bool closureBodyIsCoro(const BlockStmt& body) const;

    // -- 错误 --
    const std::vector<std::string>& errors() const { return diag_.errorMessages(); }

    // feature-18 P2：把 ExprGen.cpp 原 file-static 的转义函数提升为成员（先例：isHeapSemType）。
    // 用途：sourceFile_ 是真实文件路径（Windows 含 `\`），必须转义后才能拼进生成的 C++
    //       字符串字面量，否则 GCC unknown escape sequence 丢弃反斜杠 ⇒ Error.file 失真。
    // 🔴 feature-18 P3（O40-(a) 裁定，2026-10-01）：本声明由 `private:` 段（本文件原 `:428`）
    //   **移入 `public:` 段** —— 依据：`MetaEmit` 的 4 个自由函数**无 friend 关系**、也不是
    //   成员，原本**够不着**它；而 `kSymbolTable[].file` 的渲染必须与 `sourceFile_` 用**同一份**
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
    void setThrowSiteModuleIdx(uint32_t idx) { throwSiteModuleIdx_ = idx; }

public:
    // ============================================================
    // AST 遍历 Visitor（基于 ASTWalker 模板）
    // 供 genSpawnStmt / genFunExpr 等复用
    // ============================================================

    // IdRefCollector — 收集 Stmt/Expr 子树中所有 Identifier 引用名
    class IdRefCollector {
    public:
        explicit IdRefCollector(std::set<std::string>& out) : out_(out) {}
        bool collectStmt(const Stmt& stmt)  { return StmtWalker<IdRefCollector>::walk(stmt, *this); }
        bool collectExpr(const ASTNode& e)  { return ExprWalker<IdRefCollector>::walk(e, *this); }
        // --- Stmt visit ---
        static bool visit(const BlockStmt& n, IdRefCollector& self) { for (auto& s : n.stmts) if (s) self.collectStmt(*s); return false; }
        static bool visit(const ReturnStmt& n, IdRefCollector& self) { if (n.expr) self.collectExpr(*n.expr); return false; }
        static bool visit(const ThrowStmt& n, IdRefCollector& self)  { if (n.expr) self.collectExpr(*n.expr); return false; }
        static bool visit(const IfStmt& n, IdRefCollector& self) { if (n.condition) self.collectExpr(*n.condition); if (n.thenBranch) self.collectStmt(*n.thenBranch); for (auto& ei : n.elseIfs) { if (ei.condition) self.collectExpr(*ei.condition); if (ei.body) self.collectStmt(*ei.body); } if (n.elseBranch) self.collectStmt(*n.elseBranch); return false; }
        static bool visit(const WhileStmt& n, IdRefCollector& self) { if (n.condition) self.collectExpr(*n.condition); if (n.body) self.collectStmt(*n.body); return false; }
        static bool visit(const ForStmt& n, IdRefCollector& self)   { if (n.iterable) self.collectExpr(*n.iterable); if (n.body) self.collectStmt(*n.body); return false; }
        static bool visit(const LoopStmt& n, IdRefCollector& self)   { if (n.body) self.collectStmt(*n.body); return false; }
        static bool visit(const TryCatchStmt& n, IdRefCollector& self) { if (n.tryBody) self.collectStmt(*n.tryBody); if (n.catchBody) self.collectStmt(*n.catchBody); return false; }
        static bool visit(const SyncStmt& n, IdRefCollector& self)   { if (n.body) self.collectStmt(*n.body); return false; }
        static bool visit(const SyncForStmt& n, IdRefCollector& self) { if (n.iterable) self.collectExpr(*n.iterable); if (n.body) self.collectStmt(*n.body); return false; }
        static bool visit(const SpawnStmt& n, IdRefCollector& self)  { if (n.callExpr) return self.collectExpr(*n.callExpr); for (auto& sb : n.body) if (sb) self.collectStmt(*sb); return false; }
        static bool visit(const MatchStmt& n, IdRefCollector& self) { if (n.expr) self.collectExpr(*n.expr); for (auto& c : n.cases) { if (c.body) { if (auto* cb = dynamic_cast<const BlockStmt*>(c.body.get())) self.collectStmt(*cb); else self.collectExpr(*c.body); } } return false; }
        static bool visit(const ExprStmt& n, IdRefCollector& self)   { if (n.expr) self.collectExpr(*n.expr); return false; }
        static bool visit(const LetDecl& n, IdRefCollector& self)    { if (n.initializer) self.collectExpr(*n.initializer); return false; }
        static bool visit(const ConstDecl& n, IdRefCollector& self)  { if (n.initializer) self.collectExpr(*n.initializer); return false; }
        static bool visit(const BreakStmt&, IdRefCollector&)    { return false; }
        static bool visit(const ContinueStmt&, IdRefCollector&) { return false; }
        // --- Expr visit ---
        bool visit(const Identifier& n, IdRefCollector&) const { out_.insert(n.name); return false; }
        static bool visit(const BinaryExpr& n, IdRefCollector& self) { self.collectExpr(*n.left); self.collectExpr(*n.right); return false; }
        static bool visit(const UnaryExpr& n, IdRefCollector& self) { self.collectExpr(*n.operand); return false; }
        static bool visit(const CallExpr& n, IdRefCollector& self) { self.collectExpr(*n.callee); for (auto& a : n.args) self.collectExpr(*a); return false; }
        static bool visit(const MethodCallExpr& n, IdRefCollector& self) { self.collectExpr(*n.object); for (auto& a : n.args) self.collectExpr(*a); return false; }
        static bool visit(const MemberAccessExpr& n, IdRefCollector& self) { self.collectExpr(*n.object); return false; }
        static bool visit(const IndexExpr& n, IdRefCollector& self) { self.collectExpr(*n.object); self.collectExpr(*n.index); return false; }
        static bool visit(const AssignExpr& n, IdRefCollector& self) { self.collectExpr(*n.target); self.collectExpr(*n.value); return false; }
        static bool visit(const ErrorPropagationExpr& n, IdRefCollector& self) { self.collectExpr(*n.expr); return false; }
        static bool visit(const PipeExpr& n, IdRefCollector& self) { self.collectExpr(*n.left); self.collectExpr(*n.right); return false; }
        static bool visit(const ConditionalExpr& n, IdRefCollector& self) { if (n.cond) self.collectExpr(*n.cond); if (n.thenBranch) self.collectExpr(*n.thenBranch); if (n.elseBranch) self.collectExpr(*n.elseBranch); return false; }
        static bool visit(const RecordExpr& n, IdRefCollector& self) { for (auto& f : n.fields) if (f.value) self.collectExpr(*f.value); return false; }
        static bool visit(const ListExpr& n, IdRefCollector& self) { for (auto& e : n.elements) if (e) self.collectExpr(*e); return false; }
        static bool visit(const IntLiteral&, IdRefCollector&)    { return false; }
        static bool visit(const FloatLiteral&, IdRefCollector&)   { return false; }
        static bool visit(const StringLiteral&, IdRefCollector&)  { return false; }
        static bool visit(const BoolLiteral&, IdRefCollector&)    { return false; }
        static bool visit(const NoneLiteral&, IdRefCollector&)    { return false; }
        static bool visit(const FunExpr& n, IdRefCollector& self) { if (n.body) for (auto& s : n.body->stmts) if (s) self.collectStmt(*s); return false; }
    private:
        std::set<std::string>& out_;
    };

    // DeclaredCollector — 收集 Stmt/Expr 子树中的局部变量声明
    // 与 IdRefCollector 对称：也遍历嵌套闭包（FunExpr）——收集内层闭包参数名与体内
    // 声明，使外层闭包捕获分析排除内层闭包局部名（修复「外层闭包捕获分析误捕获内层
    // 闭包参数名」缺陷：此前 DeclaredCollector 不深入 FunExpr，内层闭包参数/体内声明
    // 被 IdRefCollector 收集、却不被 declared 排除 → 误入外层闭包捕获列表，见
    // problem.txt 对应条目）。
    class DeclaredCollector {
    public:
        explicit DeclaredCollector(std::set<std::string>& out) : out_(out) {}
        bool collectStmt(const Stmt& stmt) { return StmtWalker<DeclaredCollector>::walk(stmt, *this); }
        bool collectExpr(const ASTNode& expr) { return ExprWalker<DeclaredCollector>::walk(expr, *this); }
        // --- Stmt visit ---
        bool visit(const LetDecl& n, DeclaredCollector& self) const { out_.insert(n.name); if (n.initializer) self.collectExpr(*n.initializer); return false; }
        bool visit(const ConstDecl& n, DeclaredCollector& self) const { out_.insert(n.name); if (n.initializer) self.collectExpr(*n.initializer); return false; }
        bool visit(const ForStmt& n, DeclaredCollector& self) const { out_.insert(n.itemName); if (n.iterable) self.collectExpr(*n.iterable); if (n.body) for (auto& s : n.body->stmts) if (s) self.collectStmt(*s); return false; }
        bool visit(const SyncForStmt& n, DeclaredCollector& self) const { out_.insert(n.itemName); if (n.iterable) self.collectExpr(*n.iterable); if (n.body) for (auto& sb : n.body->stmts) if (sb) self.collectStmt(*sb); return false; }
        bool visit(const TryCatchStmt& n, DeclaredCollector& self) const { out_.insert(n.catchVar); if (n.tryBody) for (auto& s : n.tryBody->stmts) if (s) self.collectStmt(*s); if (n.catchBody) for (auto& s : n.catchBody->stmts) if (s) self.collectStmt(*s); return false; }
        bool visit(const MatchStmt& n, DeclaredCollector& self) const { for (auto& c : n.cases) if (auto* tp = dynamic_cast<const TypePattern*>(c.pattern.get())) if (!tp->varName.empty()) out_.insert(tp->varName); if (n.expr) self.collectExpr(*n.expr); for (auto& c : n.cases) { if (c.body) { if (auto* cb = dynamic_cast<const BlockStmt*>(c.body.get())) self.collectStmt(*cb); else self.collectExpr(*c.body); } } return false; }
        static bool visit(const BlockStmt& n, DeclaredCollector& self)   { for (auto& s : n.stmts) if (s) self.collectStmt(*s); return false; }
        static bool visit(const SyncStmt& n, DeclaredCollector& self)    { if (n.body) for (auto& sb : n.body->stmts) if (sb) self.collectStmt(*sb); return false; }
        static bool visit(const SpawnStmt& n, DeclaredCollector& self)   { if (n.callExpr) return self.collectExpr(*n.callExpr); for (auto& sb : n.body) if (sb) self.collectStmt(*sb); return false; }
        static bool visit(const ReturnStmt& n, DeclaredCollector& self)  { if (n.expr) self.collectExpr(*n.expr); return false; }
        static bool visit(const ThrowStmt& n, DeclaredCollector& self)   { if (n.expr) self.collectExpr(*n.expr); return false; }
        static bool visit(const ExprStmt& n, DeclaredCollector& self)    { if (n.expr) self.collectExpr(*n.expr); return false; }
        static bool visit(const IfStmt& n, DeclaredCollector& self) {
            if (n.condition) self.collectExpr(*n.condition);
            if (n.thenBranch) self.collectStmt(*n.thenBranch);
            for (const auto& [condition, body] : n.elseIfs) { if (condition) self.collectExpr(*condition); if (body) self.collectStmt(*body); }
            if (n.elseBranch) self.collectStmt(*n.elseBranch);
            return false;
        }
        static bool visit(const WhileStmt& n, DeclaredCollector& self) { if (n.condition) self.collectExpr(*n.condition); if (n.body) self.collectStmt(*n.body); return false; }
        static bool visit(const LoopStmt& n, DeclaredCollector& self)   { if (n.body) self.collectStmt(*n.body); return false; }
        static bool visit(const BreakStmt&,    DeclaredCollector&) { return false; }
        static bool visit(const ContinueStmt&, DeclaredCollector&) { return false; }
        // --- Expr visit ---
        bool visit(const FunExpr& n, DeclaredCollector& self) const {
            for (auto& p : n.params) out_.insert(p.name);          // 内层闭包参数名
            if (n.body) for (auto& s : n.body->stmts) if (s) self.collectStmt(*s);  // 体内声明
            return false;
        }
        static bool visit(const BinaryExpr& n, DeclaredCollector& self) { if (n.left) self.collectExpr(*n.left); if (n.right) self.collectExpr(*n.right); return false; }
        static bool visit(const UnaryExpr& n, DeclaredCollector& self) { if (n.operand) self.collectExpr(*n.operand); return false; }
        static bool visit(const CallExpr& n, DeclaredCollector& self) { if (n.callee) self.collectExpr(*n.callee); for (auto& a : n.args) if (a) self.collectExpr(*a); return false; }
        static bool visit(const MethodCallExpr& n, DeclaredCollector& self) { if (n.object) self.collectExpr(*n.object); for (auto& a : n.args) if (a) self.collectExpr(*a); return false; }
        static bool visit(const MemberAccessExpr& n, DeclaredCollector& self) { if (n.object) self.collectExpr(*n.object); return false; }
        static bool visit(const IndexExpr& n, DeclaredCollector& self) { if (n.object) self.collectExpr(*n.object); if (n.index) self.collectExpr(*n.index); return false; }
        static bool visit(const AssignExpr& n, DeclaredCollector& self) { if (n.target) self.collectExpr(*n.target); if (n.value) self.collectExpr(*n.value); return false; }
        static bool visit(const ErrorPropagationExpr& n, DeclaredCollector& self) { if (n.expr) self.collectExpr(*n.expr); return false; }
        static bool visit(const PipeExpr& n, DeclaredCollector& self) { if (n.left) self.collectExpr(*n.left); if (n.right) self.collectExpr(*n.right); return false; }
        static bool visit(const ConditionalExpr& n, DeclaredCollector& self) { if (n.cond) self.collectExpr(*n.cond); if (n.thenBranch) self.collectExpr(*n.thenBranch); if (n.elseBranch) self.collectExpr(*n.elseBranch); return false; }
        static bool visit(const ListExpr& n, DeclaredCollector& self) { for (auto& e : n.elements) if (e) self.collectExpr(*e); return false; }
        static bool visit(const RecordExpr& n, DeclaredCollector& self) { for (auto& f : n.fields) if (f.value) self.collectExpr(*f.value); return false; }
        static bool visit(const Identifier&,     DeclaredCollector&) { return false; }
        static bool visit(const IntLiteral&,     DeclaredCollector&) { return false; }
        static bool visit(const FloatLiteral&,   DeclaredCollector&) { return false; }
        static bool visit(const StringLiteral&,  DeclaredCollector&) { return false; }
        static bool visit(const BoolLiteral&,    DeclaredCollector&) { return false; }
        static bool visit(const NoneLiteral&,    DeclaredCollector&) { return false; }
    private:
        std::set<std::string>& out_;
    };

    // CoroScanner — 协程挂起点扫描器（实现见 CoroDecide.cpp）
    class CoroScanner;

private:

    // feature-15 S2：闭包属性包 —— 随顶层表达式返回，不再落成员。
    struct ClosureProps {
        bool        isCoro = false;
        bool        isCoroTask = false;
        bool        isGcU = false;
        std::string gcUBase;
        bool        cppBaseIsCoro = false;
        std::string cppBase;
    };
    struct ClosureExprResult {
        std::string  code;
        ClosureProps props;
    };

    // ════════════════════════════════════════════════════════════════════
    // feature-15 S1：函数体上下文 —— 嵌套 RAII Guard
    //   4 个入口（genFunDecl / genMethodDecl / genConstructor / 接口默认方法）
    //   在 genBlock 之前构造；构造=保存旧值+建立本次值，析构=恢复旧值。
    //   不接管 ioInScope_（各入口已按形参名条件管理）与 ioSync_（全局配置）。
    // ════════════════════════════════════════════════════════════════════
    // feature-15 S3a-1：返回族收编 —— 原 5 个 `current*` 成员已删除，全部落在这里。
    //   写入：入口由 fillReturnCtx（参数式 out.ret.*，Guard 之前）；闭包体由
    //         makeClosureReturnCtx 整体替换 + 退出时整体恢复。
    //   消费：genReturnStmt（①cppType 决定 RecordExpr/Optional/视图/Any/Callable 装箱分支；
    //         ②variantCppTypes 含堆联合隐式装箱；③hasNoneVariant ⇒ return none() 生成
    //         aura_rt::None 变体；④elem 供 none() 直转 make_none<T>；⑤coroTaskRetCpp 给
    //         co_return 特判 task<NoneType> vs task<void>）、genListExpr 空列表兜底、
    //         genCallExpr 的 none() 元素回退。
    struct ReturnGenCtx {
        std::string              cppType;          // ① "" = 无（void / decltype(auto) 归空）
        std::vector<std::string> variantCppTypes;  // ② 含堆联合变体类型（声明序；空 = 非含堆联合）
        bool                     hasNoneVariant = false;  // ③ 返回类型含 None 变体
        std::string              elem;             // ④ Optional<T> 的元素 T（"" = 非 Optional）
        std::string              coroTaskRetCpp;   // ⑤ 协程闭包 task 的内层返回类型（非协程 = 空）
        // ⑥ bug-188（批 8）：**声明返回类型**的 SemType（= TypeExpr::inferredType）。
        //    只服务于「return 记录/元组字面量」按**声明类型**取字段类型这一个消费点：
        //    多值返回 `return 5, 1` 的 RecordExpr.inferredType 是**按值自身**推断的
        //    `{_0: int, _1: int}`（不是声明的 `(Any, int)`）⇒ 若拿它查字段类型，
        //    genRecordFieldValue 得到 `int` 而非 `Any` ⇒ 不装箱 ⇒ 目标字段是
        //    `aura_rt::reflect::Any` 时坏 C++（`no match for 'operator='`）。
        //    消费：genReturnStmt 的 record 字面量分支（StmtControl.cpp）。
        //    写入：fillReturnCtx（4 个函数体入口共用）。取不到 ⇒ 消费点回退值自身。
        //    ⚠️ 闭包体由 makeClosureReturnCtx 整体替换 ⇒ 该路径恒为 nullptr（保持既有行为）。
        const SemType* declRetSem = nullptr;
    };
    // feature-15 S3：函数体生成期的完整显式状态（顶层 11 字段、语义 16 —— ret 内 5）。
    //   逐域收编进度：S3a-1 返回族（ret 5 项）→ S3a-2 协程身份 → S3a-3 三控制标志
    //   → S3a-4 两 future 表。至 S3a-4 结束，原 22 个 `current*` 成员中的 11 个已在此。
    struct FunctionGenContext {
        bool isCoroutine = false;                  // ① 本函数体是否协程（入口由
                                                   //    funSignature / mctx / ich 设置）
        ReturnGenCtx ret;                          // ② 返回族（5 项，见上）
        // ③ future 系（feature-14 P2 §3.5 隐式 future）：
        //   futureVars    = 「此刻活跃的 future」（消费点即 clear）→ 供消费点插 co_await。
        //                   登记点 = genLetStmt（不是 ExprCall —— 表达式生成期不知道自己在
        //                   不在 let 初始化位置，change.md §3.3 落点修正）。
        //                   ⚠️ 键 = safeName(decl.name)；块外不登记 ⇒ 块外协程调用保持
        //                   「调用点立即 co_await」（change.md §8.3 约束 1：f14/f17 分界）。
        //                   ⚠️ 与 futureBlockStack_ 分工：后者是「本块声明过的全部」
        //                   （块尾驱动用），前者只表示「此刻活跃」。
        //   futureAliasOf = 别名链：`let t2 = t`（t 是 future）⇒ t2 也是 future
        //                   （change.md §3.5-2）。存「别名 → 源头」，消费点沿链解析。
        std::set<std::string>              futureVars;
        std::map<std::string, std::string> futureAliasOf;
        std::string receiverName;                  // ④
        std::string receiverCppType;               // ④
        std::string methodThisHandle;              // ④
        std::vector<std::string> tParams;          // ⑤
        // ⑥ 三个控制标志 —— 块级一律「设 → 块体 → 恢复」，**不得裸赋值**
        //    （裸赋值会永久污染共享帧 ⇒ 块后代码形态全错）：
        //   suppressSyncDriveCoroCall = 抑制「非协程上下文中的协程调用自动包
        //     run_to_completion_value」（bug-104/B7）：genSpawnCallAsThread 的调用形态
        //     自己包 run_to_completion（bug-73 产物形态，语句位置丢弃值）⇒ 生成 callText
        //     期间置位，避免双层包装。
        //   inSyncThreadBlock = 在 sync thread 块内（控制 spawn 分派到 genSpawnAsThread）。
        //   insideSyncBlock   = 「在 sync 系块内」（sync {} / sync(max=N) / sync for）——
        //     change.md §3.5 块内/块外分界：块内调用协程函数不立即 co_await（登记 future
        //     交给消费点），块外保持调用点立即 co_await。
        //     ⚠️ 与 inSyncThreadBlock 的区别：后者只覆盖 sync thread 形态（块体
        //        isCoroutine=false），本标记才是真「sync 系块」。
        //     ⛔ 不在 genSyncThreadStmt 置位（change.md §0 P2 范围切割：隐式 future 的
        //        「让出等待」这一支在 sync thread 里没有宿主）。
        //     ⛔ spawn lambda 体不继承（spawn 的 lambda 体生成期显式置 false，见 StmtSpawn）。
        bool suppressSyncDriveCoroCall = false;
        bool inSyncThreadBlock = false;
        bool insideSyncBlock = false;
        // ⚠️ 无 parent：不建子帧（闭包体生成期共享本帧；块级临时改动靠 save/restore）
    };

    // 从「返回类型 AST」+「已降级的 C++ 返回类型串」推导返回上下文。
    // ⚠️ 非 const（内部调 mapSemType / optionalElemOf，见 CodeGen.h:468/:505）
    // ⚠️ retCppType 必须是调用方**已经过入口专属降级**的值（auto 降级判据在入口，不得重算）
    // ⚠️ allowAstFallback：是否允许 AST `UnionType` 回退路径（见 §2.1.1 的事故记录）
    //    默认 false。**只有 DeclGen.cpp 的接口默认方法传 true**。
    void fillReturnCtx(const TypeExpr* retType, const std::string& retCppType,
                       FunctionGenContext& out, bool allowAstFallback = false);

    // feature-15 S3a-1：闭包体返回上下文（由父帧快照 + 闭包自身返回类型推出）。
    // ⚠️ 非 const（内部调 optionalElemOf，其非 const）
    // ⚠️ parent 必须是**覆盖前**的快照（coroTaskRetCpp 的 B3 语义依赖它）
    [[nodiscard]] ReturnGenCtx makeClosureReturnCtx(const FunExpr& e,
                                                    const std::string& retCppType,
                                                    bool closureIsCoro,
                                                    const ReturnGenCtx& parent);

    // ============================================================
    // 泛型模板参数收集
    // ============================================================

    // 递归扫描类型表达式，收集所有泛型引用名（GenericTypeRef + NamedType.typeArgs）
    void collectTParams(const TypeExpr& type, std::set<std::string>& out) const;

    // feature-12 bug-82: 仅收集「形参类型本身是 FunctionType 时其内部 <> 引入的函数级泛型名」
    // （区别于 collectTParams 会递归进 FunctionType 内部）。
    void collectFnTypeNestedGenerics(const TypeExpr& type, std::set<std::string>& out) const;

    // M3：调用点补默认参数闭包物化——从「函数形参类型表达式 + 调用点实参 SemType」
    // 推导函数模板泛型绑定（泛型名 → 具体 C++ 类型），供 genFunExpr 生成普通 lambda。
    // 如 useT(inc:<T>, v:T) 调用 useT(5,10) → T → "int32_t"。ctx().tParams 中的外层
    // 模板参数名不物化（由外层提供，闭包直接引用即可）。
    void collectDefaultArgGenericMap(
        const std::string& calleeName,
        const std::vector<std::unique_ptr<ASTNode>>& args,
        std::map<std::string, std::string>& out, FunctionGenContext& c);
    void collectMaterializedFromType(
        const TypeExpr& formal, const SemType& arg,
        std::map<std::string, std::string>& out, FunctionGenContext& c);
    // bug-06：跨模块默认参数闭包物化——与 collectMaterializedFromType 对称，但输入为
    // 形参 SemType（跨模块函数只有 SymParam.type（SemType），无 TypeExpr 可用）。
    // 从「形参 SemType + 调用点实参 SemType」递归推导泛型绑定（泛型名 → 具体 C++ 类型）。
    void collectMaterializedFromSemType(
        const SemType& formal, const SemType& arg,
        std::map<std::string, std::string>& out, FunctionGenContext& c);
    // bug-06：跨模块版本 collectDefaultArgGenericMap——从形参 SemType 数组 + 调用点实参
    // 推导默认参数闭包的泛型物化映射（collectMaterializedFromSemType 逐对调用）。
    void collectDefaultArgGenericMapFromSemTypes(
        const std::vector<const SemType*>& paramSemTypes,
        const std::vector<std::unique_ptr<ASTNode>>& args,
        std::map<std::string, std::string>& out, FunctionGenContext& c);
    // 从函数声明中收集模板参数（params + returnType + receiverTypeArgs）
    [[nodiscard]] std::vector<std::string> collectFunTParams(const FunDecl& decl) const;
    [[nodiscard]] std::vector<std::string> collectMethodTParams(const MethodDecl& decl) const;
    // 返回类型是否为泛型函数类型别名（NamedType、函数式 non-heap 模板别名，
    // 如 Mapper<A,U> = fun([T], fun(T)->U) -> [U]）。plan12 对称：此类返回的闭包
    // 自身泛型（U）由闭包声明/调用点推断（invoke_result_t），函数/方法不收集其
    // 模板参数、返回类型写 auto（否则 'U' was not declared + receiver 多拼）。
    [[nodiscard]] bool isFuncAliasRet(const TypeExpr* retType) const;

    // feature-06：形参类型是否为函数类型（CallableObj 承载）——FunctionType 直接 /
    // Sema 解析 inferredType FuncSemType / 非堆模板类型别名（Transform<T> 等函数式
    // 别名）。命中则函数/方法/ctor 体生成期将该形参名注册进 callableObjVars_
    //（body 内直呼 fn(args) → fn->invoke(fn, args) invoke 槽接线）
    [[nodiscard]] bool isFunctionTypedParam(const Param& p) const;

    // ============================================================
    // 类型映射
    // ============================================================

    // 将 Aura 类型表达式映射为 C++ 类型字符串
    // 如 NamedType("int") → "int32_t"
    //    NamedType("User") → "User*"
    //    ListType(Int) → "aura_rt::Array<int32_t>*"
    //    UnionType({User, None}) → "std::variant<User*, aura_rt::NoneType>"
    [[nodiscard]] std::string mapType(const TypeExpr& type);
    // bug-173（feature-21 P8 A1 **返回位**特化，plan/reflect-any-design.md §2.1）：
    //   `fun f() -> Any { return 5 }` 按设计应生成 `int32_t f()`（不生成 Any 包装）。
    //   Sema 的 checkReturnStmt 在「所有 return 类型可推断且一致」时把 inner 回填到
    //   `returnType->inferredType`（AnySemType.inner）；本函数是它的唯一 CodeGen 消费点
    //   ⇒ inner 非空时返回 `mapSemType(*inner)`，否则退回 `mapType`（动态 Any / 非 Any）。
    //   ⚠️ 只用于**顶层函数**返回位。方法位（`fun (self X) m() -> Any`）刻意不走这里：
    //      方法符号表键不同、声明侧/接口适配器要同步特化，半同步会造出坏 C++（见 bug-173 §7）。
    [[nodiscard]] std::string mapReturnTypeCpp(const TypeExpr* type);
    [[nodiscard]] std::string mapNamedType(const std::string& name);
    [[nodiscard]] std::string mapGenericRef(const GenericTypeRef& g);
    // 参数类型映射 — 接口类型自动加 const&
    [[nodiscard]] std::string mapParamType(const TypeExpr& type);
    // feature-21 P8（B1）：TypeExpr → Aura 类型名（供 kParamTable/kFieldTable 的 TypeInfo 取址）。
    //   ⚠️ 与 mapType 不同：mapType 产出 **C++ 名**（"int32_t" / "aura_rt::GcString*"），
    //   而 typeIndexOf_ 的键是 **Aura 名**（"int" / "string" / "Point"）。返回 "" = void/未知。
    //   ⚠️ 文档原写「文件级 static」，但 `DeclGen.cpp` 的 `genRecordStruct` 是**另一个 TU**
    //   ⇒ 落成 `CodeGenerator` 的静态成员（单一定义、两处可用），语义不变。
    [[nodiscard]] static std::string auraTypeNameOf(const TypeExpr& t);
    // SemType → C++ 类型（从 ASTNode::inferredType 读取，替代文本启发式）
    [[nodiscard]] std::string mapSemType(const SemType& semType);

    // bug-150：`UnionSemType` 的**变体** SemType → C++ 模板实参名（`make_variant<...>` 用）。
    //   问题：`mapSemType` 对**未绑定泛型**统一回退字面 `"auto"`（TypeMap.cpp 的
    //   GenericSemType 末行）⇒ 泛型函数返回 `T | None` 时生成
    //   `make_variant<auto, aura_rt::NoneType>(…)` —— `auto` 不能作模板实参 ⇒
    //   g++ `parse error in template argument list`（bug-150）。
    //   修法：未绑定泛型（`GenericSemType` 且 `resolvedName` 空）且名字**确实在
    //   `tParams` 作用域内** ⇒ 用**泛型名本身**（`T`）。依据：同一 `tParams` 作用域下，
    //   声明侧已经成功产出 `aura_rt::Variant<T, aura_rt::NoneType>*` ⇒ `T` 是合法标识符。
    //   ⚠️ 作用域外（tParams 未含该名）**不回退**，保持 `mapSemType` 原行为 —— 避免把
    //      外层已实例化的泛型错误地写回名字。
    //   ⚠️ 只在**变体列表**（模板实参位置）用；普通类型位置仍走 `mapSemType`。
    std::string unionVariantCppType(const SemType& v, const std::vector<std::string>* tParams);

    // ============================================================
    // feature-21 P8（2.8 A2）：Any 的装箱面
    // ============================================================
    // SemType → Aura 类型名（typeInfoOf 的键；与 kContainerTypeTable 的去重键同源）
    //   递归规则：标量裸名 / record·enum 的 Aura 名 / Array<T> / Optional<T> / union 的 toString()。
    //   ⚠️ 泛型实例（RecordSemType 的 canonicalName 是 C++ 名 "Pair<int32_t, GcString*>"）
    //   必须还原成 Aura 名 "Pair<int, string>"：T15b 的断言与 kContainerTypeTable 的 name 同源。
    static std::string anyTypeNameOf(const SemType& t);
    // 把 <exprValue> 装箱成 Any（按 inner 的 C++ 类别选 Kind）；**首行登记装箱点**（P0-8）
    std::string genAnyBoxing(const SemType& inner, const std::string& exprValue,
                             FunctionGenContext& c);

    // ============================================================
    // feature-21 P8 阶段 2 补批（s2-fix1，change.md §2.8「调用点」①的执行版）
    // ============================================================
    // 实参位装箱（标量 Any 形参）：paramCpp == "aura_rt::reflect::Any" 时按实参静态类型
    // 选通道；返回 "" = 本形参不是标量 Any / 实参类型缺失 / 已是运行期 Any 值（透传）。
    //   · AnySemType 且 inner 空（动态 Any 值）⇒ ""（原样透传，防双层装箱）
    //   · AnySemType 且 inner 非空（A1 已在声明点替换成具体 C++ 类型）⇒ genAnyBoxing(*inner)
    //   · 其余非空类型（int/float/bool/string/record/enum/列表/Variant…）⇒ genAnyBoxing(*argTy)
    // ⚠️ 必须复用 genAnyBoxing（P0-8 唯一登记点 + typeInfoOf 正确通道），不得另写装箱。
    std::string genAnyParamBoxing(const std::string& paramCpp, const ASTNode& arg,
                                  const std::string& argCpp, FunctionGenContext& c);
    // 实参位装箱（`[Any]` 形参）：paramCpp == "aura_rt::Array<aura_rt::reflect::Any>*"
    // 时把列表**字面量**逐元素装箱成 Array<Any>（A3 的元素联合推断只给出元素的具体类型，
    // 由本函数补元素位装箱）。返回 "" = 空列表/元素类型缺失（调用方保留 genListExpr 产物）。
    std::string genAnyElemListExpr(const ListExpr& e, bool isCoroutine, FunctionGenContext& c);
    // bug-181（G(b)，业主已定）：`[Any]` 形参收**非 Any 元素**的列表**值**（`first(a)`，
    //   `a: [int]` ⇒ C++ `Array<int32_t>*`）时做**容器级逐元素装箱**：新建
    //   `Array<Any>::make(n)`，逐元素经 genAnyBoxing（唯一装箱通道）后 append，再整体传入。
    //   srcElem = 实参列表的元素 SemType（已剥 Any 壳；nullptr 表示元素不可知）。
    //   返回 "" = 无法静态判定（防御，调用方回退原逻辑）。
    //   ⚠️ 与 genAnyElemListExpr 的分工：那个管**字面量**实参（元素数是编译期常量），
    //      本函数管**任意列表值**实参（元素数运行期才知道 ⇒ 必须 for 循环）。
    std::string genAnyListConvertExpr(const SemType* srcElem,
                                      const std::string& srcExpr,
                                      FunctionGenContext& c);
    // 类型是否含 AnySemType（递归；StmtLet/DeclFun/StmtControl 的「真出现 Any」判定）
    static bool containsAnySemType(const SemType* t);
    // bug-06：mapSemType 的「保留裸泛型名」变体——未解析的 GenericSemType 输出其泛型名
    // （gs->name，如 "T"）而非 "auto"，用于跨模块函数形参 FuncSemType 在泛型作用域内
    // 调用时的「保持含 T 原串」回退包装（std::function<T(T)>，与 mapGenericRef 返回模板
    // 参数名行为统一；T 由外层模板参数提供）。
    [[nodiscard]] std::string mapSemTypeKeepGeneric(const SemType& semType);

    // 从返回类型 TypeExpr 提取 Optional<T> 的 T（C++ 名）；非 Optional 返回空
    [[nodiscard]] std::string optionalElemOf(const TypeExpr* retType);

    // 从 Optional 语义类型提取元素 C++ 名（P1-1/A1/A2）：
    //   OptionalSemType{T} → 元素（非 Error）C++ 名；GenericSemType{name=="Optional"}
    //   → 从 resolvedName 提取 <...> 内元素（显式 `Optional<T>` 注解物化形态，
    //   mapSemType 对其会加 * 尾缀不适用）。元素未知 / 非 Optional → 返回空。
    [[nodiscard]] std::string optionalElemCppName(const SemType* optType,
                                                  FunctionGenContext& c);

    // #2：Optional 元素 C++ 名递归补齐堆 record 的 '*'（声明侧/初始化器/消费侧共用）。
    // 从 resolvedName 提取的元素 C++ 名可能缺失内嵌堆 record 的 '*'（Sema 的
    // cppNameOfTypeExpr 对 record 裸名不加 '*'，对 ListType/Iterator 内嵌 record 同样
    // 不加）→ 递归补全：容器（Array<X>* / Iterator<X> / Optional<X>*）处理内嵌元素，
    // 叶子（值类型 / 接口值视图 / 已带 '*' 指针）保持。与 mapSemType 的容器语义一致
    // （Optional<[Point]> / Optional<Iterator<Point>> 内嵌 record 也要补 '*'）。
    [[nodiscard]] std::string finalizeCppElem(const std::string& elem);

    // 值类型映射（不加 *）
    [[nodiscard]] std::string mapValueType(const TypeExpr& type);

    // 判断类型是否为值类型（int/float/bool/None）
    [[nodiscard]] bool isValueType(const std::string& auraName) const;

    // 检查类型是否是注册的堆对象类型（记录/接口/泛型记录）
    [[nodiscard]] bool isHeapType(const std::string& auraName) const;

    // 判断 SemType 是否对应 GC 堆对象指针（用于 GcRootHandle 包装决策）
    [[nodiscard]] bool isHeapSemType(const SemType* type,
                                     const std::vector<std::string>* tParams = nullptr) const;

    // ============================================================
    // feature-20 批 8（bug-108）：SemType 是否为 **enum（值语义壳）**。
    //
    // 🔴 判据同源（**不得**在别处另造第三套判据——本 feature 已因判据分叉吃过两次亏：
    //    方法物化 thunk（批 3 报红 B3-2）、类型映射面（TypeMap 的 enum 防御分支））：
    //      · 与批 3 落地的值语义链同一 hop —— `enumTypes_` 装填的对象就是本函数认的
    //        `EnumSemType*`（CodeGen.cpp 第一遍 `enumTypes_[t->name] = enumTypeOf(*t)`）；
    //      · 语义结论与 `isHeapSemType`（ExprGen.cpp）的 **显式 enum 分支**（`EnumSemType ⇒
    //        return false`，即"非堆/值类型"）逐字一致；
    //      · 词法与既有 8 处 `dynamic_cast<const EnumSemType*>` **完全同款**（enumTypeOf /
    //        enumReceiverOf / StmtMatch / StmtLet / CoroDecide / DeclTParams /
    //        registerImportedEnumAnnotation / mapSemType 防御分支）—— 本函数只是给这条
    //        既有判据起一个名字，**零新增语义**。
    //
    // ⚠️ 窄守卫（**只认 enum**）：与 DeclFun.cpp（值接收者）/ DeclGen.cpp / CodeGen.cpp
    //    （方法物化 thunk 跳过）三处的既有纪律一致 ——「**不得**放宽成 `isValueType`」
    //    （`isValueType` 对函数名/其它非堆登记项也返回 true，是歧义判据）。
    //    `isHeapSemType` **不能**直接拿来当本判据：它对 Iterator 值视图返回 false（值视图
    //    非堆）——若据此把 Iterator 也归入"值语义标量"，erased 边界会产出坏 C++。
    // ============================================================
    [[nodiscard]] static bool isEnumValueSemType(const SemType* type);

    // P1：视图类型判定（值视图 { 函数指针, self }，非 GC 堆对象）
    //   - 内置 Iterator<T>（GenericSemType "Iterator"）
    //   - 接口视图（InterfaceSemType：Stringer/Comparable/用户接口）
    // 视图不能被 GcRootHandle<View> 包裹（视图非指针，模板参数不成立）
    [[nodiscard]] static bool isIfaceView(const SemType* t) ;

    // feature-12 批次 3（5.1）：当前 receiver 映射是否产出【视图值】（接口默认方法
    // 的栈上视图副本，成员访问用 `.`）而非 GC 指针（record 方法，用 `->`）。
    // 与 genIdentifier 的 receiver 分支同源：闭包句柄形态恒为指针。
    [[nodiscard]] bool receiverMapsToViewValue(const FunctionGenContext& c) const;
    // 联合变体堆封装判定：堆类型 或 视图类型
    // （视图含 self GC 指针，放 std::variant 内部 GC 不可见 → 必须 aura_rt::Variant<T...>* 封装，
    //   descForI 按 self 子偏移扫描；与 isHeapSemType 的"传参包装"语义不同，勿混用）
    [[nodiscard]] bool isUnionHeapVariant(const SemType* t,
                                          const std::vector<std::string>* tParams = nullptr) const;

    // bug-141 遗留（Scheme B 批 1）：纯值变体 union 的**可内联性**判据（实现：ExprGen.cpp）。
    //   ① `isPureValueUnionType` —— bug-141 gate 原判定的**唯一抽取**：`UnionSemType` 且所有
    //      变体都 `!isUnionHeapVariant`；语义类型缺失时用 `mapSemType` 的
    //      `aura_rt::ValueVariant<` 前缀兜底（与 mapSemType 的值/堆 union 分流同源）。
    //   ② `isErasedInlineU` —— ① 且每个变体都是已知 ≤8 字节值类型（Prim / Enum / None）
    //      ⇒ `ValueVariant` 必然 ≤16B ⇒ 能放进 `CallArg` 的 16 字节内联槽。
    //   ⚠️ `CodeGen.cpp` 的 thunk gate（发不发 thunk）与 `ExprClosureArgs.cpp` 的装/拆箱
    //   helper（生成哪种 CallArg 槽）**必须**共用这两个判据 —— 两边口径一旦分叉，
    //   就会一边发 thunk、一边按 Ptr 槽打包（kind 校验必报运行时错 / 生成坏 C++）。
    [[nodiscard]] bool isPureValueUnionType(const SemType* t);
    [[nodiscard]] bool isErasedInlineU(const SemType* t);

    // bug-14/29/30/55：未绑定泛型判定——GenericSemType 且 resolvedName 空（未实例化
    // 模板参数，如泛型方法/函数体内的 T），且非内置 Iterator 视图。此类类型实例化前
    // 无法静态判断是否为 GC 指针（T 可实例化为 int 等值类型或 record/GcString*/
    // Optional*/Variant* 等 GcObject 子类）→ 需 if constexpr 延迟判定（方案 A，
    // 仿 runtime\gc\gc.h:720-725 gc_write_barrier_generic 与 ExprAccess.cpp:289-299）。
    [[nodiscard]] static bool isUnboundGenericSemType(const SemType* type);
    // 需延迟判定的值：按堆判定 true 但类型为未绑定泛型（组合 = isHeapSemType &&
    // !isIfaceView && isUnboundGenericSemType）→ 生成 if constexpr 延迟包装。
    [[nodiscard]] bool isDeferredGcRoot(const SemType* t,
                                        const std::vector<std::string>* tParams = nullptr) const;
    // #55/#29：递归判定列表元素链是否含未绑定泛型（如 [T]、[[T]]）——元素类型实例化前
    // 无法静态确定（T 可为值/堆），声明类型与列表元素类型均需 C++ 编译期决定。
    [[nodiscard]] static bool listContainsUnboundGeneric(const ListSemType* ls);

    // P3b：识别 none() 调用（Optional 占位构造），联合赋值时特判为 NoneType 值
    [[nodiscard]] static bool isNoneCallExpr(const ASTNode& e);

    // CodeGen 拆分后共享辅助（原各 .cpp 内部 static，因跨文件共享提升为成员）
    static std::string optionalElemCpp(const std::string& cppType);
    static bool semTypeIsConcrete(const SemType* t);
    static std::unique_ptr<InterfaceSemType> makeIfaceViewMarker(const std::string& ifaceName);

    // 判断 C++ 类型字符串是否为 GC 指针类型（如 GcString*, User*, Array<T>*）
    [[nodiscard]] static bool isGcPointerType(const std::string& cppType);

    // 判定 C++ 类型名是否为接口视图类型（aura_rt::Iterator<T> / 用户接口名[<...>] / 内置接口名[<...>]）
    [[nodiscard]] bool isIfaceViewTypeName(const std::string& cppType) const;
    // 批 10（bug-192，L1）：接口视图的 GC 装箱容器 `<View>Box`。
    //   erased thunk 的 CallArg 只有 I64/F64/Ptr/Nonev/Inline 五种槽，而接口视图是
    //   **C++ 值类型**（{ 方法Fn..., GcObject* self }，不继承 GcObject）⇒ 既不能进 Ptr 槽
    //   （`static_cast<GcObject*>(视图值)` 坏 C++），也可能超 Inline 的 16B 槽（2 个 Fn
    //   + self = 24B）⇒ 必须堆装箱。
    //   ifaceViewBoxName：**纯机械推导**（`Node`→`NodeBox`、`Comparable<P*>`→`ComparableBox<P*>`），
    //     与生成侧 `genInterfaceDecl` 的 `name + "Box"` 互逆；
    //   ifaceViewBoxCppOf：视图判据 + 推导，**非视图返回空串**（消费点据此走既有分支）。
    [[nodiscard]] static std::string ifaceViewBoxName(const std::string& viewCpp);
    [[nodiscard]] std::string ifaceViewBoxCppOf(const std::string& cppType) const;

    // bug-22/bug-11：判定 channel 接收者/迭代对象是否为 sync.Channel（同步 ThreadChannel，
    // 阻塞调用非协程 awaitable）。主判定查 inferredType 为 GenericSemType{name=="sync.Channel"}
    // （Sema 填充，不受 IterVarGuard 屏蔽，覆盖 spawn 参数/字段/函数参数形态）；兜底：仅当
    // inferredType 缺失时按变量名查 gcRootTypes_ C++ 类型含 "ThreadChannel"（兼容旧形态）。
    // 主判定优先、兜底让位——避免反向误判（嵌套 spawn + 混 channel 类型 + 同名时，协程
    // channel 同名参数被 gcRootTypes_ 误判为 sync.Channel → send 裸调用丢弃 recv_awaiter
    // 静默不发送）。ExprMethodCall.cpp 与 StmtControl.cpp 共用，防判定第三次漂移。
    [[nodiscard]] bool isSyncChannelType(const SemType* inferredType,
                                         const std::string& varName) const;

    // 注册一个用户定义的类型名
    void registerTypeName(const std::string& auraName, bool isHeap);

    // ============================================================
    // 声明输出
    // ============================================================

    void genDecl(std::ostream& h, std::ostream& cpp,
                 const Decl& decl, CompileUnit& unit,
                 bool declarationsOnly = false);

    // --- 类型声明 (§4.2, §4.4) ---
    void genTypeDecl(std::ostream& h, std::ostream& cpp, const TypeDecl& decl);
    void genRecordStruct(std::ostream& h, std::ostream& cpp,
                         const std::string& name, const RecordType& body,
                         const std::vector<std::string>& templateParams = {});

    // --- enum 声明（change.md §4.4-⑨⑩；实现于 DeclEnum.cpp）---
    //  形态 1（int 支撑）与形态 2（绑定类型）共用同一生成器 = 「enum class 外套壳」：
    //    struct X { enum class _Tag : uintN { … }; _Tag _tag; static const X <Variant>;
    //               [形态 2：static const <T> _val_<Variant>();] bool operator==/!=; … };
    void genEnumDecl(std::ostream& h, std::ostream& cpp,
                     const TypeDecl& decl, const EnumTypeExpr& body);
    [[nodiscard]] static std::string enumUnderlyingType(const EnumSemType& en) ;   // uint8_t/…/uint64_t
    // 批 5（T1）：变体单例的 **C++ 成员名** —— Aura 侧 `enum type Foo = { Foo }` 合法
    //（§4.6.1 裁定 A），但 C++ 禁止静态数据成员与所在类同名（成员名与注入类名冲突）
    //   ⇒ 撞名时固定追加后缀 `_v`。**唯一改名真源**：三处（壳内声明 / 类外定义 /
    //   变体访问产点）必须同源调用本函数，漏一处 = 坏 C++。Aura 侧写法 `Foo.Foo` 不变。
    //   先例：DeclFun.cpp:669–673（方法名撞字段名追加 `_fun`）。
    [[nodiscard]] static std::string enumVariantCppName(const std::string& enumRawName,
                                                 const std::string& variantName) ;
    // 形态 2 批 A（§4.4-⑩）：标量/字符串关联值访问器 —— 形式 A = **每次直调 intern_string**，
    //   不留静态裸缓存（B-1/C-1/G-1：compact 后裸副本悬垂 + magic-static guard 阻塞分配）。
    void emitBoundValueAccessors(std::ostream& h, std::ostream& cpp,
                                 const TypeDecl& decl, const EnumSemType& en, FunctionGenContext& c);
    // feature-21 P8（阶段 3 / D3，change.md §3.4）：enum 变体的**收集记录**填充（形态 2 的
    //   取值口径五行表：int/bool→kind1、float→kind2 位模式、string/record→kind3+getter、
    //   其余值语义（另一 enum 壳 / None）→kind1+`_Tag` 整数）。
    //   ⚠️ 落点 = `generate()` 末尾的 `registeredTypes_` 循环（只遍历本模块类型，F34/D6）。
    void fillVariantPayload(EnumVariantRec& r, const EnumVariantSem& v, uint32_t variantIndex);
    // 壳保留成员名冲突检查（改动 5-④；R-2 的 6 类清单）⇒ 生成期 error（不产坏 C++）
    void checkShellMemberNameConflicts(const TypeDecl& decl, const EnumSemType& en) const;
    // 壳内 / record 内的方法声明内嵌（从 DeclGen.cpp 原样抽出，两处共用 ⇒ 不分叉）
    //  🔴 唯一新增 = enum 壳接收者（`enumTypes_` 命中）类内声明末尾追加 ` const`（硬约束 (d)）。
    void emitPendingMethodDecls(std::ostream& h, const std::string& recvName,
                                const std::set<std::string>& fieldNames);
    // receiver 是否为 enum（形态 1/2 均是值对象）⇒ 硬约束 (c) 的 access 窄守卫判据。
    //  真源 = Sema 推断的 `e.object->inferredType`（EnumSemType），**不是名字集合**（E-1）。
    [[nodiscard]] const EnumSemType* enumReceiverOf(const MethodCallExpr& e) const;
    // feature-21 P8 阶段 3（3.7/3.8）：接收者是否**值语义**（C++ 侧用 `.` 而非 `->`）。
    //   判据单一来源：AnySemType / EnumSemType / 非 string 的 Prim / 内置非堆 GenericSemType
    //   （registry `isHeap=false` 且 cppType 不以 `*` 结尾，如 Type/Field/Method/Entry/
    //    VariantSpec/Config/Path）。**只**判「值」——record/列表/Optional/string/接口视图
    //   一律 false（保持既有 `->` 分支零回归）。
    //   ⚠️ 由 `isValueSemReceiver`（ExprMethodCall.cpp 原 file-static）提升为成员：StmtControl
    //      的 for-in 元素登记需要同一判据（禁止第二份复刻 ⇒ 两处必然分叉）。
    [[nodiscard]] static bool isValueSemType(const SemType* t);
    // TypeDecl 的 enum SemType 真源（§4.4-⑨「SemType 获取约定」）——非 enum 声明返回 nullptr
    [[nodiscard]] static const EnumSemType* enumTypeOf(const TypeDecl& decl) ;

    // ------------------------------------------------------------
    // 🔴 批 6（B2）：跨模块（导入）enum 的装填（change.md §4.9.4-L18）
    //   `enumTypes_` / `declaredEnumNames_` 的既有来源是**本单元 AST 的 TypeDecl**
    //   （CodeGen.cpp 第一遍）——而导入 enum 的 TypeDecl **不在**本单元的 `program.decls` 里
    //   （`importExports` 只注入符号：SemAnalyzer.cpp:249-257）⇒ 本单元对它一无所知 ⇒
    //   ① 类型标注按「未知类型 = 堆类型」映射（TypeMap.cpp:144-146 补 `*`）⇒ 值类型被当指针；
    //   ② 形参标注被 `collectTParams` 当**泛型形参**（DeclTParams.cpp:57）⇒ 虚假 `template<typename X>`。
    //   装填真源 = Sema 回填在**类型标注节点**上的 `EnumSemType`
    //   （TypeResolver.cpp `resolveType` 的 enum 回填，与 `TypeDecl::inferredType` 同款一跳）。
    //   键 = **源码限定名**（`namespacePrefix` 以 `.` 连接 + 名，如 `a.Color`）——即本单元
    //   C++ 里写作 `a::Color` 的那个 Aura 侧写法的逐字形态（本地 enum 无前缀 ⇒ 不进本集）。
    std::set<std::string> importedEnumNames_;
    // 单个标注 → 装填（幂等；不覆盖既有键）
    void registerImportedEnumAnnotation(const NamedType& n, const EnumSemType& en);
    // 递归（NamedType/ListType/RecordType/Tuple/Union/FunctionType）扫一个类型标注
    void registerImportedEnumAnnotations(const TypeExpr* t);
    // 标注是不是「已知的跨模块 enum 值类型」（键 = 源码限定名）
    [[nodiscard]] bool isImportedEnumTypeName(const NamedType& n) const;

    // bug-147 遗留（接口类型名·L3）：带命名空间前缀的**接口**标注（别名 import 的
    //   `lib.Shape`）。跨模块接口是值视图（`ns::Shape` = { 方法Fn..., GcObject* self }），
    //   `mapType` 的命名空间前缀分支据此**不补 `*`**（与 importedEnumTypeName 同款例外）。
    //   判据 = 该标注节点上 Sema 回填的 `InterfaceSemType`。
    [[nodiscard]] bool isImportedIfaceTypeName(const NamedType& n) const;

    // --- TypeDescriptor 生成 (§4.2, §4.10) ---
    // feature-21 P8（D13）：anyFieldNames = record 中 `Any` 字段名（**字段起始**偏移），
    //   渲染为 desc.anySlotOffsets（kind-aware）；这些字段**不进** ptrFieldNames。
    static void genTypeDescriptor(std::ostream& cpp,
                                  const std::string& structName,
                                  const std::vector<std::string>& templateParams,
                                  const std::vector<std::string>& ptrFieldNames,
                                  const std::vector<std::string>& deferredPtrFieldNames = {},
                                  const std::vector<std::string>& anyFieldNames = {});
    // #54（审查后修正，问题 C）：递归生成「第 k 个有效延迟字段偏移」的嵌套条件
    // 表达式（k 1-based；有效 = is_convertible_v<裸名, GcObject*>）。用于延迟候选
    // 数组项：使有效字段稳定排前（消费协议「前 cnt 项」恰好是有效偏移），
    // 多泛型参数时不再按声明顺序错位（Pair2<int,Point*> 读 int 当指针崩溃）。
    // 不足 k 个有效字段时返回 "0"（占位，位于 cnt 之后不被消费）。
    // feature-07 Step 2：第 4 参数 viewSlots = 视图槽名集合（字符串层面登记，供诊断/
    // 契约用；偏移分支判据恒由类型层面 traits 驱动——须与 _cnt 逐字同源，G1 崩溃级
    // 风险，不引入第二判据）。默认空集 → 既有 record 模板 desc 调用点零改动。
    [[nodiscard]] static std::string genDeferredSelectExpr(
        const std::string& fullName,
        const std::vector<std::string>& deferredPtrFieldNames,
        size_t idx, size_t k,
        const std::set<std::string>& viewSlots = {});

    // feature-07 Step 2（G1）：延迟槽「有效」判据串的**唯一生成点**——_ptrs（偏移序列）
    // 与 _cnt（有效槽计数）两处消费必须逐字同源（任一错位 = GC 三处消费端读越界偏移
    // 或漏标视图 self，崩溃/内存错误级）。形态（P1 traits + G2 类型可转换性双判据）：
    //   std::is_convertible_v<T, aura_rt::GcObject*>
    //     || (!std::is_convertible_v<T, aura_rt::GcObject*> && aura_rt::GcViewSlot<T>::value)
    [[nodiscard]] static std::string viewSlotCoreCond(const std::string& cppType);

    // --- 接口声明 (§4.5) ---
    void genInterfaceDecl(std::ostream& h, const InterfaceDecl& decl);
    // bug-07：接口方法签名是否含"自由裸泛型名"（非接口 typeParams 的裸泛型，如
    // apply(f: fun(U)->U) 的 U）。C++ 接口视图结构体/适配器为具体类，无法表达
    // std::function<U(U)> 中未绑定的 U（'U' was not declared）→ CodeGen 跳过该方法的
    // 视图 Fn 字段/成员函数/适配器 Fn/XFunc 生成（record 直调不受影响）。
    bool ifaceMethodHasFreeGeneric(const InterfaceDecl& iface,
                                   const InterfaceMethodSig& m) const;
    // bug-117（D2）：单点判据 —— 该接口是否会生成「闭包适配器」`<Iface>Func`（含 `view()`）。
    //   只有**纯虚单方法**满足：默认方法不占 Fn 字段（`self` 变第一成员）、`CppBridge`
    //   不生成成员、自由裸泛型无法表达；泛型接口整体不生成 ⇒ `view` 的
    //   `{ &Fn, o }` 聚合初始化只在纯虚单方法布局 `{ Fn, self }` 下成立。
    bool ifaceHasClosureAdapter(const InterfaceDecl& decl) const;
    // 生成接口视图结构体引用的用户 record C++ 前向声明（接口视图结构体在 record
    // struct 完整定义（第三遍 B）之前生成，引用后置 record 时需先前向声明）
    void emitIfaceRecordForwardDecls(std::ostream& h, const InterfaceDecl& decl);
    // 生成"类型 × 接口"适配器（方案 B：record 保持不动，适配器持值持有根）
    void genIfaceAdapter(std::ostream& h, const std::string& recordName,
                         const InterfaceDecl& iface);

    // ============================================================
    // bug-171（2026-12-13）：适配器 C++ 名的**两个维度**（Lead 简报 §1.1）
    // ------------------------------------------------------------
    // out.md §4.1 只要求「名字拼接单源」（`<Rec><Iface>`）。但 171 暴露了**第二个维度**：
    //   **归属模块** —— 适配器的生成模块 = **impl 声明所在模块**，而不是 record 的模块。
    //   现状 `UnionBoxing.cpp:149` 用 `importedRecordNs(recName)`（record 的模块）算前缀
    //   ⇒ 171 场景下把适配器名写成 `aura_mod_ct_lib::PtLocalShape`，而它实际由
    //   `ct_s_main` 生成 ⇒ g++ `'aura_mod_ct_lib::PtLocalShape' has not been declared`。
    // 两个维度必须同时由**同一处**给出（否则迟早各自漂移）：
    //   · bare = `safeName(recordKey) + ifaceName`（既有拼接规则）
    //   · ns   = 空 ⇒ 本模块（裸名即可；impl 在**本编译单元**声明）
    //            非空 ⇒ 跨模块 impl（S3 形态），按 `importedRecordNs` 反查
    struct AdapterName {
        std::string bare;
        std::string ns;
        [[nodiscard]] std::string full() const {
            return ns.empty() ? bare : (ns + "::" + bare);
        }
    };
    [[nodiscard]] AdapterName ifaceAdapterCppName(const std::string& recordKey,
                                                 const std::string& ifaceName) const;

    // bug-170（2026-12-13，外审 BUG-P）：**导入接口**版的适配器生成。
    //
    // 场景：本模块声明 `type Circ = { r: int }` + `fun (self Circ impl Shape) area()`，
    //   而 `Shape` 来自 import。`interfaceImplementations_` 已登记（本地 impl），调用点
    //   发射 `gcConstruct<CircShape>`，但 `allIfaces_` 只装本模块 AST 接口 + 内置接口
    //   ⇒ 适配器从未生成 ⇒ g++ `'CircShape' was not declared in this scope`。
    // 为什么必须另开一个入口：`genIfaceAdapter` 吃的是 `InterfaceDecl`（**AST**），而
    //   导入接口在本单元只有 `InterfaceSemType`（`ModuleExports::types` 的条目）——
    //   依赖模块的 AST 不在本单元生命周期内。两条来源的方法签名分别走
    //   `mapIfaceType(TypeExpr)` 与 `mapSemType(SemType)`，产物模板完全一致。
    void genIfaceAdapterFromSemType(std::ostream& h, const std::string& recordName,
                                    const InterfaceSemType& iface,
                                    const std::vector<std::string>& ifaceTypeParams);

    // ============================================================
    // A2（bug 5.1，2026-12-14）：**适配器引用 trait**（AdapterRef）
    // ------------------------------------------------------------
    // 缺陷：泛型 `where { T impl I }` 体内 `x.method()` 的接收者静态类型是
    //   `GenericSemType{T}`（不是 `RecordSemType`）⇒ `genMethodCall` 的 bug-171 适配器
    //   直调判据不命中 ⇒ 退化为成员调用 `_a0_0->method()`；而单轨后 record 只有
    //   **悬空声明**（方法体住在 `<Rec><I>Adapter::methodImpl`）⇒ 链接失败。
    // 方案：适配器生成处同时发射一个「类型形参 → 适配器」的 trait，把适配器名**延迟到
    //   C++ 实例化点**解析（`T` 实例化后就是 `Rec*`）：
    //       template<class R> struct <I>AdapterRef;                    // 主模板，故意无定义
    //       template<> struct <I>AdapterRef<Rec*> {
    //           using type = <Rec><I>Adapter;
    //           template<class... A> static auto methodImpl(Rec* __owner, A&&... __a)
    //               -> decltype(<Rec><I>Adapter::methodImpl(__owner, ...)) { ... }
    //       };
    //   调用点生成 `<I>AdapterRef<T>::methodImpl(recv, args...)`。
    //   ⚠️ 特化里**不写 `using type` 就完了**：`<I>AdapterRef<T>::type` 是 dependent
    //      type-name，在表达式位置必须加 `typename` 且**不允许** `typename A::B::f(...)`
    //      形态 ⇒ 直接以「同名静态转发成员」暴露调用面（完美转发，不需要重复签名）。
    //   ⚠️ 回退面：默认方法 / CppBridge / 自由泛型方法没有 `Impl` ⇒ trait 里**不发**转发
    //      成员，且 `ifaceMethodHasAdapterImpl` 返回 false ⇒ 调用点仍走成员调用。
    void emitIfaceAdapterRefTrait(std::ostream& h, const std::string& ifaceName,
                                  const std::string& recCpp, const std::string& adapterName,
                                  const std::vector<std::string>& implMethods);
    // A2：把声明 `where` 里的 Impl 界接口名记入 `adapterRefNeededIfaces_`（Pack 递归）。
    //   由 `generate()` 在第三遍 A 之前对所有 FunDecl / MethodDecl 调用。
    void collectAdapterRefNeeded(const Decl& decl);
    // A2：接口方法是否**确实有**适配器 `methodImpl`（默认方法 / CppBridge / 自由泛型 ⇒ 无）。
    //   本模块接口查 `allIfaces_`（AST）；导入接口查 `imports_[].exports->types` 的
    //   `InterfaceSemType`（hasDefault / hasCppImpl 跳过，与 `genIfaceAdapterFromSemType` 同源）。
    [[nodiscard]] bool ifaceMethodHasAdapterImpl(const std::string& ifaceName,
                                                 const std::string& method) const;

    // --- 函数/方法声明 + 实现 ---
    // 清理函数级变量跟踪状态（6 处调用点统一；新增跟踪集合时必须同步此处）
    void clearVarTrackingState();
    // 参数类型跟踪注册（3 处共有：string / 用户接口 / 值类型 NamedType；不含 _raw 语义）
    void registerParamTracking(const Param& p);
    // decl 函数参数特有（签名已生成 varName_raw，函数体入口 GcRootHandle/ViewRoot 包裹）：
    // 接口视图参数 → viewRootVarNames_ + viewRootTypes_[decltype(_raw)]；
    // GC 指针参数 → gcRootTypes_[decltype(_raw)]（类型表即「是否 GC 根」的唯一判据）
    void registerRawParamTracking(const Param& p);
    void genFunDecl(std::ostream& h, std::ostream& cpp,
                    const FunDecl& decl, bool declarationsOnly = false);
    void genMethodDecl(std::ostream& h, std::ostream& cpp,
                       const MethodDecl& decl, bool declarationsOnly = false);
    void genConstructor(std::ostream& cpp,
                        const MethodDecl& decl);

    // --- 函数签名 ---
    [[nodiscard]] std::string funSignature(const FunDecl& decl,
                                          const std::vector<std::string>& tparams,
                                          FunctionGenContext& outCtx);
    // feature-12 批次 1（缺陷 B）：扫描函数体是否存在「return <FunExpr>」——用于
    // 区分「签名降 auto 的函数」是否真的产出 F 产物（泛型闭包字面量）。
    // 递归进入 BlockStmt/IfStmt/TryCatchStmt/MatchStmt 等语句容器，
    // 遇到 ReturnStmt 检查其 expr 的动态类型；**不进入嵌套 FunExpr**（内层闭包的
    // return 属于内层函数，与本函数的返回形态无关）。
    [[nodiscard]] static bool bodyReturnsFunExpr(const Stmt* s);
    [[nodiscard]] std::string constructorSignature(const MethodDecl& decl,
                                                       const std::vector<std::string>& tparams = {});

    // --- 函数体 ---
    void genBlock(std::ostream& cpp, const BlockStmt& block, bool isCoroutine,
                  FunctionGenContext& c, bool opensScope = false);

    // ---- bug-184：C++ 名作用域栈（详见 cgNameScopes_ 成员注释）----
    //   push/pop 必须成对；函数入口与 genBlock 用 RAII（CgNameScopeGuard）。
    //   铁律：**只有「存在外层同名」的内层声明才改名**（`<base>_<n>`），其余 cppName
    //   恒等于 `safeName(auraName)` ⇒ 无冲突代码的产物逐字不变（md5 零漂移）。
    //   ⚠️ `friend`：RAII 守卫 CgNameScopeGuard 是命名空间级 struct（不在本类内），
    //      只需访问下面两个 push/pop；其余方法都只由本类成员函数调用。
    friend struct CgNameScopeGuard;
    void pushCgNameScope();
    void popCgNameScope();
    // 占据当前层但**不需要改名**的名字（形参 / for 迭代变量 / 接收者）：
    //   它们在自己那层必然首次出现 ⇒ 只登记，C++ 名保持 `safeName`。
    void registerCgName(const std::string& auraName);
    // 声明点：分配 C++ 名。从内向外查同名 ⇒ 有冲突才 `<safeName>_<n>`，否则原样返回。
    std::string declareCgName(const std::string& auraName);
    // 引用点：从当前层向外查找登记；未登记 ⇒ `safeName(auraName)`（全局名 / 内置名回落）。
    [[nodiscard]] std::string resolveCgName(const std::string& auraName) const;
    // feature-15 S7-B0：IIFE 清理守卫语句。IIFE 的 lambda 体是独立 C++ 作用域，但**不经
    //   `genBlock`** ⇒ 没有 `RootFrame::Scope`。块内 `_rf_.add(...)` 的槽在 IIFE 返回后仍留在
    //   外层帧 ⇒ 表达式在循环里每次求值都累积槽 + 保留死对象（隐蔽资源泄漏）。
    //   返回空串 = 不注入（旧轨 / 未选 G2 / 本帧未发 `_rf_<id>`）⇒ 旧产物逐字不变。
    //   帧归属：一律挂 `currentFrameId_` —— IIFE 在闭包/spawn 体内时该值已被 `FrameIdGuard`
    //   切到它自己的帧，在外层函数体内时就是外层帧（两种情形都正确，无需额外判断）。
    std::string iifeScopeGuardStmt(const std::string& indent);
    // feature-15 S7-B5（方案 E）：把「值持有型 GC 根变量」声明为**帧槽薄句柄**（新轨）
    //   或 `GcRootHandle`（旧轨）。返回**不含分号**的声明文本，调用方自行补 `;`
    //   （writeLine 与 match 分支的 binding 字符串拼接都能用）。
    //
    //   · 新轨形态：`aura_rt::FrameSlot<T> name(_rf_<id>, initExpr)`
    //     —— 构造把值拷进 `value_` 并登记 `&value_` 到当前函数帧；析构 `clear(idx)`。
    //   · 旧轨形态：`aura_rt::GcRootHandle<T> name(initExpr, GcRootScope::ThreadLocal)`
    //     —— **逐字保留**（G1 轨产物 byte-for-byte 保真）。
    //   · 两侧的**读取语法都是 `name.get()`** ⇒ 消费面零改动（这是方案 E 的全部意义）。
    //   · `frameEmitted_` 为假（无帧上下文）⇒ 退回旧式 GcRootHandle 兜底。
    std::string rootHandleDeclText(const std::string& cppType,
                                   const std::string& name,
                                   const std::string& initExpr) const;
    void genFunctionPrologue(std::ostream& cpp, const FunDecl& decl);
    void genFunctionEpilogue(std::ostream& cpp, const FunDecl& decl);

    // --- 主入口 (§5) ---
    void genMainEntry(std::ostream& cpp, const FunDecl& mainDecl, const std::string& nsName = "");

    // ============================================================
    // 语句输出
    // ============================================================

    void genStmt(std::ostream& cpp, const Stmt& stmt, bool isCoroutine, FunctionGenContext& c);
    void genLetStmt(std::ostream& cpp, const LetDecl& decl, FunctionGenContext& c);
    void genConstStmt(std::ostream& cpp, const ConstDecl& decl, FunctionGenContext& c);
    void genReturnStmt(std::ostream& cpp, const ReturnStmt& stmt, bool isCoroutine,
                       FunctionGenContext& c);
    void genThrowStmt(std::ostream& cpp, const ThrowStmt& stmt, FunctionGenContext& c);
    void genIfStmt(std::ostream& cpp, const IfStmt& stmt, bool isCoroutine, FunctionGenContext& c);
    void genWhileStmt(std::ostream& cpp, const WhileStmt& stmt, bool isCoroutine, FunctionGenContext& c);
    void genForStmt(std::ostream& cpp, const ForStmt& stmt, bool isCoroutine,
                    FunctionGenContext& c);
    void genLoopStmt(std::ostream& cpp, const LoopStmt& stmt, bool isCoroutine, FunctionGenContext& c);
    void genBreakStmt(std::ostream& cpp);
    void genContinueStmt(std::ostream& cpp);
    void genTryCatchStmt(std::ostream& cpp, const TryCatchStmt& stmt, bool isCoroutine, FunctionGenContext& c);
    void genSyncStmt(std::ostream& cpp, const SyncStmt& stmt, bool isCoroutine,
                     FunctionGenContext& c);
    void genSyncThreadStmt(std::ostream& cpp, const SyncStmt& stmt, FunctionGenContext& c);  // sync thread 多线程
    void genSyncForStmt(std::ostream& cpp, const SyncForStmt& stmt, bool isCoroutine,
                        FunctionGenContext& c);

    void genSpawnStmt(std::ostream& cpp, const SpawnStmt& stmt, bool isCoroutine,
                      FunctionGenContext& c);
    void genSpawnAsThread(std::ostream& cpp, const SpawnStmt& stmt, FunctionGenContext& c);  // sync thread 内的 spawn
    void genSpawnCallAsCoro(std::ostream& cpp, const SpawnStmt& stmt, FunctionGenContext& c);   // 调用形态（协程版）：spawn func(args)
    void genSpawnCallAsThread(std::ostream& cpp, const SpawnStmt& stmt, FunctionGenContext& c); // 调用形态（线程版）：spawn func(args)
    // bug-73：调用形态 spawn 的目标是否为协程函数 / 协程方法 / 协程闭包（此时生成的
    // 调用返回 lazy aura_rt::task<T>，被 submit 的 std::function<void()> 擦除即静默丢失）
    // ——线程版据此在 worker 内用 aura_rt::run_to_completion 显式驱动至完成。
    [[nodiscard]] bool spawnCallTargetIsCoroutine(const ASTNode& callExpr) const;
    void genLockStmt(std::ostream& cpp, const LockStmt& stmt, bool isCoroutine,
                     FunctionGenContext& c);  // lock (m) { }
    void genMatchStmt(std::ostream& cpp, const MatchStmt& stmt, bool isCoroutine, FunctionGenContext& c);
    void genExprStmt(std::ostream& cpp, const ExprStmt& stmt, bool isCoroutine, FunctionGenContext& c);

    // ============================================================
    // 表达式输出
    // ============================================================

    [[nodiscard]] std::string genExpr(const ASTNode& expr, bool isCoroutine,
                                      FunctionGenContext& c,
                                      ClosureProps* outClosure = nullptr);
    [[nodiscard]] static std::string genIntLiteral(const IntLiteral& e);
    [[nodiscard]] static std::string genFloatLiteral(const FloatLiteral& e);
    [[nodiscard]] static std::string genStringLiteral(const StringLiteral& e);
    [[nodiscard]] static std::string genBoolLiteral(const BoolLiteral& e);
    [[nodiscard]] static std::string genNoneLiteral();
    [[nodiscard]] std::string genIdentifier(const Identifier& e, FunctionGenContext& c);
    // #56 缺口 3：spawn/sync 手拼 lambda 与语言闭包的 receiver init-capture 源表达式。
    // 上下文分支（按 receiver 句柄可见性）：
    //   - 闭包体/spawn 体内（currentClosureThisHandle_ 非空，裸 this 不可见）→ 外层句柄
    //     ".get()"（如 _this_root.get() / 外层 _sp_this_f.get()）
    //   - 方法体直引（ctx().methodThisHandle 非空，裸 this 可能已因方法体内 GC 悬垂）
    //     → 方法入口句柄 "_this.get()"（GC 更新后的最新地址）
    //   - 无句柄上下文（接口默认方法/普通函数等）→ "this"
    [[nodiscard]] std::string receiverThisSourceExpr(const FunctionGenContext& c) const;
    [[nodiscard]] std::string genListExpr(const ListExpr& e, bool isCoroutine,
                                         FunctionGenContext& c);
    [[nodiscard]] std::string genRecordExpr(const RecordExpr& e, bool isCoroutine, FunctionGenContext& c);
    [[nodiscard]] std::string genBinaryExpr(const BinaryExpr& e, bool isCoroutine,
                                            FunctionGenContext& c);
    [[nodiscard]] std::string genUnaryExpr(const UnaryExpr& e, bool isCoroutine, FunctionGenContext& c);
    [[nodiscard]] std::string genCallExpr(const CallExpr& e, bool isCoroutine,
                                          FunctionGenContext& c);
    [[nodiscard]] std::string genMethodCall(const MethodCallExpr& e, bool isCoroutine,
                                            FunctionGenContext& c);
    // P4：联合接收者动态分派——生成运行时类型判定（单变体检查直调 / 多变体 switch），
    // 激活变体不支持该调用时抛 TypeError（make_type_error）
    [[nodiscard]] std::string genUnionDispatch(const MethodCallExpr& e,
                                               const UnionSemType& u,
                                               bool isCoroutine, FunctionGenContext& c);
    // P4：联合索引分派（v[i] 在变体集合上按 index_ 分派）
    [[nodiscard]] std::string genUnionIndexDispatch(const IndexExpr& e,
                                                    const UnionSemType& u,
                                                    bool isCoroutine, FunctionGenContext& c);
    // P3b：隐式装箱——目标为含堆联合（Variant 指针）、值为非联合值（int/string/record/list...）
    // 时，按值 SemType 定位变体索引 I，生成 make_variant<T1,...>(I, &tmp)。
    // 非含堆联合（std::variant 路径）或不匹配时返回空串（调用方保持原逻辑）。
    [[nodiscard]] std::string genUnionBoxing(const UnionSemType& u,
                                             const ASTNode& init,
                                             bool isCoroutine,
                                             FunctionGenContext& c);
    // 装箱核心：按变体 C++ 类型字符串列表定位索引并生成 make_variant（let/const/assign/return 共用）
    [[nodiscard]] std::string genUnionBoxingImpl(const std::vector<std::string>& cppTypes,
                                                 const ASTNode& init,
                                                 bool isCoroutine, FunctionGenContext& c);
    // record → 接口视图适配器 view() 预转换 IIFE（提取自 genLetStmt §3.10，供其与 genUnionBoxingImpl 共用）
    // expr: 已生成的 record 指针表达式字符串；recName: record canonicalName；viewCppType: 视图 C++ 类型
    // ⚠️ S7-B0：**不再是 static** —— IIFE 体要注入 `iifeScopeGuardStmt()`，需读帧状态
    //   （`frameEmitted_` / `currentFrameId_` / `nextBlockId_`）。所有调用点都在成员函数内。
    [[nodiscard]] std::string genRecordToViewIIFE(const std::string& expr,
                                                  const std::string& recName,
                                                  const std::string& viewCppType);

    // G1：Optional/Union 形参实参装箱（genCallExpr / genMethodCall 共用）。paramCpp 为
    // 形参 C++ 类型名（mapType 产物）：aura_rt::Optional<X>* → genOptionalTargetInit；
    // aura_rt::Variant<...>* → genUnionBoxingImpl；其余返回空串（不装箱）。
    [[nodiscard]] std::string genParamBoxing(const std::string& paramCpp,
                                             const ASTNode& arg,
                                             bool isCoroutine,
                                             FunctionGenContext& c);

    // bug-18：泛型 ctor 形参 C++ 类型名的调用点实例化——形参含 receiver 泛型形参名
    // （如 Optional<T> 的 paramCpp "aura_rt::Optional<T>*"）时，调用点（非模板作用域）
    // 裸 T 未定义，装箱会生成 make_optional<T> 坏 C++。用调用点已知的 receiver 具体
    // 类型实参替换（优先 N2 显式/标注 targValues 位置对应 ctor 模板参数，其次调用点
    // 推断返回类型 canonicalName 提取），使生成 make_optional<int32_t>(9) 后 CTAD 自动
    // 推导 Box_ctor<int32_t>。具体类型形参（无裸泛型名）原样返回。
    [[nodiscard]] std::string instantiateCtorParamCpp(
        const std::string& recvType,
        const std::string& paramCpp,
        const std::vector<std::string>& targValues,
        const SemType* ctorReturnTy);

    // bug-05：泛型 record 方法形参 C++ 类型名的调用点实例化（仿 instantiateCtorParamCpp
    // 先例，机制共享）。方法形参含 receiver 泛型形参名（如 Optional<T> 的 paramCpp
    // "aura_rt::Optional<T>*"）时，调用点（非模板作用域）裸 T 未定义，装箱会生成
    // make_optional<T> 坏 C++。具体值源 = receiver 实例化 canonicalName（recvTypeKey，
    // 如 "Box<int32_t>"）中提取的 <...> 实参（splitCppTemplateArgs），按位置匹配
    // typeAliasTemplateParams_[recvDeclName] 的 receiver 泛型形参名（Box<T> → T→int32_t、
    // Pair<A,B> → A→a,B→b），逐形参裸词替换（replaceBareToken，防嵌套泛型子串误替换）。
    // 形参不含任何 receiver 泛型名（如 Optional<Point>）或无法确定实参 → 原样返回。
    [[nodiscard]] std::string instantiateMethodParamCpp(
        const std::string& recvDeclName,
        const std::string& paramCpp,
        const std::string& recvTypeKey);

    // bug-175：record **字段**声明类型的按位实例化（`Node<T>` 的 `Optional<Node<T>>`
    //   在 `{ next = none() }` 里取目标 record 的实例化实参 <int32_t> 替换裸 T）。
    //   复用 instantiateMethodParamCpp（同一代入通道），取不到实例化键 ⇒ 原样返回。
    [[nodiscard]] std::string instantiateRecordFieldElem(const SemType* recType,
                                                         const std::string& elemCpp);

    // #2：Optional 目标装箱 IIFE——make_optional<elemCpp>(值) 并 GcRootHandle 保护堆值。
    // OptionalSemType（折叠 union）/ GenericSemType{name=="Optional"}（显式注解）共用；
    // elemCpp 为空返回空串（调用方回退原逻辑）。值表达式自身已是 Optional 时不适用（调用方判断）。
    [[nodiscard]] std::string genOptionalBoxIIFE(const std::string& elemCpp,
                                                 const ASTNode& initExpr,
                                                 bool isCoroutine, FunctionGenContext& c);

    // #1：显式 Optional<X> 目标（GenericSemType{name=="Optional"} / NamedType Optional）
    // 初始化器装箱：some(arg) / 裸值直赋 / record 字面量 → make_optional<X>(...)，
    // 元素为接口视图时 record→view 预转换、元素为 std::function 时显式模板参数；
    // initializer 已是 Optional 值（防二次装箱）时返回其裸表达式。elemCpp 为空返回空串。
    [[nodiscard]] std::string genOptionalTargetInit(const ASTNode& init,
                                                    const std::string& elemCpp,
                                                    bool isCoroutine, FunctionGenContext& c);
    // #1：按元素 C++ 类型与值形态生成 make_optional<elemCpp>(值)（record→view / 显式模板参数）
    [[nodiscard]] std::string genOptionalBoxByElem(const std::string& elemCpp,
                                                   const ASTNode& val,
                                                   bool isCoroutine, FunctionGenContext& c);
    // #1：接口视图元素装箱 IIFE——ViewRoot 保护视图 self 后 make_optional<elemCpp>(视图值)
    [[nodiscard]] std::string genOptionalViewValueBox(const std::string& elemCpp,
                                                       const std::string& viewExpr);

    // #10：record 字段值装箱——按字段声明类型（RecordSemType.fields 中与 fieldName
    // 同名字段的声明类型）生成字段值表达式：
    //   - 字段声明为 Optional（OptionalSemType / GenericSemType{name=="Optional"}）：
    //     复用 genOptionalTargetInit 装箱（some(arg)/none()/已是 Optional 值防二次装箱，
    //     裸值/record 字面量 → make_optional<elem>）
    //   - 字段声明为 UnionSemType：genUnionBoxing 装箱（含堆联合 Variant 路径；
    //     全值联合 std::variant 返回空 → 直赋靠隐式构造）
    //   - 字段声明为接口视图（InterfaceSemType：Stringer / 用户接口 / 泛型接口
    //     Comparable<Point>）且字段值为 record → genRecordToViewIIFE 做 record→view
    //     转换；outViewValue（可选输出）置 true 表示结果/字段是值视图，调用方须跳过
    //     GcRootHandle（视图非指针，GcRootHandle<视图> 编译失败）。
    //   - 其余字段类型（纯 record/list/Iterator）或 recType 非 RecordSemType
    //     （无法查字段声明类型）→ 直接 genExpr，不装箱。
    [[nodiscard]] std::string genRecordFieldValue(const SemType* recType,
                                                  const ASTNode& fieldValue,
                                                  const std::string& fieldName,
                                                  bool isCoroutine,
                                                  FunctionGenContext& c,
                                                  bool* outViewValue = nullptr);

    // 为 GC 堆类型参数生成 IIFE + GcRootHandle 包装
    // args: (expr_string, inferredType) 对；callExpr: 包装后的调用表达式
    [[nodiscard]] std::string genGcRootedArgs(
        const std::vector<std::pair<std::string, const SemType*>>& args,
        const std::string& callExpr, bool isCoroutine, FunctionGenContext& c);

    // feature-21 Phase 7（S2b）：操作数是否为「本模板内未绑定的泛型参数」。
    // 原为 ExprBinary.cpp `+` 分支的局部 lambda（:132-139），提为成员供 genMethodCall 共用。
    bool isUnboundGenericInScope(const SemType* type, FunctionGenContext& c) const;
    [[nodiscard]] std::string genMemberAccess(const MemberAccessExpr& e, FunctionGenContext& c);
    [[nodiscard]] std::string genIndexExpr(const IndexExpr& e, bool isCoroutine, FunctionGenContext& c);
    [[nodiscard]] std::string genAssignExpr(const AssignExpr& e, bool isCoroutine, FunctionGenContext& c);
    [[nodiscard]] std::string genErrorPropagation(const ErrorPropagationExpr& e, bool isCoroutine, FunctionGenContext& c);
    [[nodiscard]] std::string genPipeExpr(const PipeExpr& e, bool isCoroutine);
    [[nodiscard]] std::string genConditionalExpr(const ConditionalExpr& e, bool isCoroutine,
                                                 FunctionGenContext& c);

    // --- 闭包 ---
    [[nodiscard]] ClosureExprResult genFunExpr(const FunExpr& e, bool isCoroutine,
                                               FunctionGenContext& c);
    // feature-07（Step 1，N2/P4）：CallableObj 闭包生成的唯一结构化参数——后续
    // Step 2-4 只加字段、不加函数参数，避免签名漂移。
    struct ClosureGenSpec {
        const FunExpr& e;                        // 闭包 AST
        const std::vector<std::string>& captures;
        bool needsThisCapture = false;
        // Step 1：递归自引用捕获（captures 含 currentLetName_）→ cap_self 槽
        bool hasRecursiveCapture = false;
        // Step 2 预留：视图捕获槽名集合（viewRootVarNames_ 命中的捕获）
        std::set<std::string> viewSlots;
        // Step 4 预留：协程形态（__invoke 返回 task<R>）
        bool isCoroutine = false;
    };

    // feature-06（阶段 B）：非泛型非协程闭包（普通/GC 根/receiver 捕获；feature-07
    // Step 1 起含递归自引用捕获）的 CallableObj 派生生成路径（genFunExpr 内分流，
    // 旧 lambda 路径完整保留至 Step 5）
    [[nodiscard]] ClosureExprResult genFunExprCallableObj(const ClosureGenSpec& spec,
                                                         FunctionGenContext& c);

    // ============================================================
    // 重构第二轮（2026-09-12）：genFunExpr 拆分的私有辅助成员
    // 纯机械提取——逻辑一字未改，仅把原 genFunExpr 的四段搬移为独立成员。
    // ============================================================

    // 「=== 1. 捕获分析」段结果（IdRefCollector + DeclaredCollector 收集）。
    struct ClosureCaptureInfo {
        std::vector<std::string> captures;   // 需捕获的自由变量名（按 allRefs 集合序）
        bool needsThisCapture = false;       // receiver（self）被引用 → 显式捕获 this
    };
    // 收集闭包体引用的自由变量集（复刻原 === 1 段；成员状态 ctx().receiverName /
    // registeredTypes_ 直接访问）。heap 变量捕获在段内 error() 报错——行为不变。
    [[nodiscard]] ClosureCaptureInfo collectClosureCaptures(const FunExpr& e,
                                                            FunctionGenContext& c);

    // 「=== 2. 泛型分析」段结果（plan12 统一方案）。
    struct ClosureGenericInfo {
        std::set<std::string> genericParams;              // 闭包自身模板参数
        std::set<std::string> returnOnlyGenerics;         // 仅出现在返回类型（不可从参数推导）
        std::vector<size_t> callableParamIndices;         // FunctionType 形参下标
        std::vector<std::string> callableResultGenerics;  // 各 FunctionType 返回的泛型名（逗号分隔）
    };
    // 复刻原 === 2 段 + 外层模板参数剔除（ctx().tParams / defaultArgMaterializedTypes_）。
    [[nodiscard]] ClosureGenericInfo analyzeClosureGenerics(const FunExpr& e,
                                                            FunctionGenContext& c);

    // feature-12 批次 3 · 5.2（Q3 单点判据合并，2026-09-16）
    // **闭包是否属 F 域（genGcUClosure）**——原本分流判据（ExprClosure.cpp 的
    // isGenericDomain）与 genGcUClosure 入口守卫（ExprClosureOldPath.cpp:450）是同一套
    // 判据的【两处拷贝】，改动需双改（实测漏改一处，被守卫拦下）。
    // 现合并为单点，两处共调本函数。
    //
    // F 域判据：
    //   ① 闭包自身泛型非空（gen.genericParams / gen.returnOnlyGenerics）；或
    //   ② 【形参含未绑定泛型】（方案 D 扩展，2026-09-16）：callableParamIndices 中
    //      任一形参自身含未绑定泛型 → 该签名无法由 CallableObj 静态承载，须走 F
    //      （F 用成员函数模板表达，配合「借用参数」处理外层模板参数，见 genGcUClosure）。
    [[nodiscard]] bool isFClosureDomain(const ClosureGenericInfo& gen,
                                        const FuncSemType* inferFst,
                                        const std::vector<std::string>* tParams = nullptr) const;

    // 「=== 4. 生成 C++ 宿主对象」段——feature-12 批次 1：模板 lambda → 具名旧模板 struct。
    // 语义不变（多态值保留）：类模板参数 = 捕获槽类型（恒具体），闭包自身泛型由
    // genericParams 驱动的成员函数模板 operator() 承载。
    // 输入为前几段算出的捕获/泛型/mutable（calledCaptures）等结果；closureIsCoro 为
    // 上方 closureBodyIsCoro 判定的协程形态。返回值即 genFunExpr 的后半输出。
    [[nodiscard]] ClosureExprResult genGcUClosure(const FunExpr& e,
                                                 const ClosureCaptureInfo& cap,
                                                 const ClosureGenericInfo& gen,
                                                 bool needsMutable,
                                                 const std::set<std::string>& calledCaptures,
                                                 bool closureIsCoro,
                                                 FunctionGenContext& c);
    // feature-12 批次 3 · 5.2 收口（2026-09-16）：旧路径 `genOldPathLambda` 已**正式删除**
    // （415 行）。三类排除形态（接口 receiver / callableParamIndices /
    // funcTypeHasOwnUnboundGeneric）经批次 2/3 逐域迁出，最后一个形态由方案 D
    // 「借用参数」迁入 F。删除验证：全量回归零触发 + 产物逐字比对 94/94 一致。
    // feature-06：识别 FuncSemType 是否含"非外层模板提供的未绑定泛型"（闭包自身
    // 泛型形态——旧 lambda 路径值，非 GC 堆 CallableObj）。供 isHeapSemType /
    // useCallableObj 分流判定共用（与 semTypeIsConcrete 互补：本函数只判"残留
    // 自身泛型"，不递归容器）。true = 值非堆。
    // tParams = 当前外层函数的模板参数集；nullptr 表示「调用方没有函数上下文」
    //（如 TypeMap 的纯类型映射），此时不做外层绑定剔除。
    [[nodiscard]] bool funcTypeHasOwnUnboundGeneric(const FuncSemType* f,
                                                    const std::vector<std::string>* tParams = nullptr) const;

    // 收集 BinaryExpr(+, left, right) 的所有 string 操作数，链长 ≥ 3 时用于 concat_multi
    [[nodiscard]] std::vector<std::string> collectStringChain(const BinaryExpr& e,
                                                              bool isCoroutine, FunctionGenContext& c);

    // 判定生成的 C++ 表达式是否为 GcString* 类型（用于 concat_multi 的 GcString::from 转换）
    [[nodiscard]] bool isStringExprInChain(const std::string& s) const;

    // 写屏障辅助：检测赋值目标是否为 GC 对象字段（obj.get()->field 或 this->field）
    [[nodiscard]] bool isGcFieldAssignment(const std::string& target) const;

    // 写屏障辅助：将 "obj.get()->field" 分解为 (parentObj="obj.get()", fieldAddr="&(obj.get()->field)")
    [[nodiscard]] std::pair<std::string, std::string>
    decomposeFieldAccess(const std::string& target) const;

    // ============================================================
    // 协程判定辅助
    // ============================================================

    // ============================================================
    // 输出辅助
    // ============================================================

    static void newline(std::ostream& os);
    void indent(std::ostream& os) const;
    static void dedent(std::ostream& os);
    void writeLine(std::ostream& os, const std::string& line);

    [[nodiscard]] std::string indentStr() const;

    // bug-72：跨线程（spawn / sync thread / sync for）捕获发射处的 GC 根捕获形态。
    // ThreadLocal 句柄副本「提交线程注册、worker 线程析构」→ 摘错 thread-local 根链表 →
    // 提交线程残留已析构节点 → 后续扫根 GC heap-use-after-free。修复：GC 根 / 视图根捕获
    // 改同名 init-capture 的 Global 根（注册/析构线程无关，先例 ExprClosure.cpp:788-801）；
    // 非 GC 根值捕获保持不变。
    //   crossThreadCaptureItem：capture 列表项文本（[..] 内使用）
    //   crossThreadGlobalArg  ：实参表达式文本（协程 lambda 形参非 capture 场景）
    [[nodiscard]] std::string crossThreadCaptureItem(const std::string& rawName) const;
    [[nodiscard]] std::string crossThreadGlobalArg(const std::string& rawName) const;

    // ============================================================
    // feature-15 S8（G4 跨线程，帧级 Global）：把「每变量一个 Global 句柄」降为
    // 「每 lambda 一帧 + 每变量一个帧槽」。
    //
    // 形态（S9-C7 起唯一路径）：
    //   捕获项/形参改**内部名**存**裸值**：  `_sp_cap_x = x.get()` / `auto _sp_cap_x`
    //   lambda 体首行帧槽化回**原名**：       `FrameSlot<decltype(_sp_cap_x)> x(_rf_N, _sp_cap_x);`
    // ⚠️ **绝不能** `add(&this->cap_x)`：捕获值在 lambda 对象 / GC 堆闭包里，地址会被
    //   compact 搬移。必须复制到 lambda 体**栈局部**后再登记（本 helper 生成的正是这条）。
    // ⚠️ 类型串用 `decltype(<捕获项>)`（体内可见）；**不能**用 `gcRootTypes_` 的
    //   `decltype(<raw>)` —— `<raw>` 是外层变量，lambda 体内不可见 ⇒ 坏 C++。
    // ⚠️ 只在捕获源**确为 GC 根**时生效（R1 确认表见 scripts/f15_s9_s8_step1_survey.md）：
    //   · 自由变量：`gcRootTypes_` 命中 ⇒ 外层 FrameSlot/GcRootHandle 持根；
    //   · receiver：`receiverSourceIsRooted()`（裸 `this` 上下文不帧槽化，保留 Global）；
    //   · viewRoot / 显式堆实参：**保留 Global**（复合偏移语义 / 无外层变量持有临时值）。
    // ============================================================
    [[nodiscard]] bool g4Enabled() const;              // = frameEmitted_（S9-C7：组位已删）
    [[nodiscard]] std::string crossThreadCapName(const std::string& name) const;
    // 该名为真 GC 根且 G4 开启 ⇒ 帧槽化（形参/捕获项改名 + 首行声明回原名）
    [[nodiscard]] bool g4SlotVar(const std::string& name) const;
    // body 首行声明块（对 names 中命中 gcRootTypes_ 的变量逐个生成帧槽声明）
    [[nodiscard]] std::string crossThreadSlotDecls(const std::vector<std::string>& names) const;
    // receiver 捕获源是否有根（裸 this 的接口默认方法/视图上下文返回 false）
    [[nodiscard]] bool receiverSourceIsRooted(const FunctionGenContext& c) const;
    // `_sp_this` init-capture 项文本 / body 首行 `_sp_this_f` 声明（G4 新轨与旧轨二选一）
    [[nodiscard]] std::string spawnThisCaptureItem(const FunctionGenContext& c) const;
    [[nodiscard]] std::string spawnThisSlotDecl(const FunctionGenContext& c) const;
    // 体内 self 映射用的句柄名（G4 新轨 = 物化后的 `_sp_this_f`，旧轨沿用调用方给的值）
    [[nodiscard]] std::string spawnThisHandleName(const FunctionGenContext& c) const;

    // 错误记录
    void error(const ASTNode& node, const std::string& msg) const;

    // ---- 🔴 feature-18 P4a 批 2（A7，change.md §3.2 / §3.1.3）：函数/方法体入口帧注入 ----
    // 生成（逐字形态，见 change.md §3.1.4 的 N12 改正 + 命名空间订正）：
    //   `  aura_rt::FrameGuard _lsg_<defLine>(aura_rt::meta::symbolIndexAt(
    //        <moduleIdx>u, <seq>u), <defLine>u);`
    // RAII：构造 pushFrame、析构 popFrame（异常路径亦配平 —— runtime/logical_stack.h:78-85）。
    // ⚠️ `symbolIndexAt` 定义在 **aura_rt::meta**（runtime/meta.h:19/:99）⇒ 命名空间必须写全。
    // symKey = `MetaSymbolRec::name`（函数 = 裸名；方法 = `ReceiverType.method`）——
    //   必须与 A 遍收集钩子（CodeGen.cpp:737/:761）写入 `frameSeqOf_` 的键**同源**。
    // 🔴 R5（简报 §2）：`frameSeqOf_` 查不到键 ⇒ 记诊断错误（编译失败），**禁止静默跳过**。
    void emitEntryFrame(std::ostream& out, const std::string& symKey,
                        uint32_t defLine, const ASTNode& node);

    // ---- 🔵 feature-18 P4b-1 B5（change.md 裁定④/⑧、§3.1.2 缺口 C、§8.2 B0b）----
    //   **协程上下文 lambda 的匿名帧注入**（注入点 = 该可调用体的 `{` 之后）。
    //
    //   四处落点（本批实际实施）：
    //     ① `StmtSpawn.cpp` 块形态   `spawn { … }`
    //     ② `StmtSpawn.cpp` 调用形态 `spawn(callExpr)`
    //     ③ `StmtSync.cpp`  sync-for 的 addTask lambda
    //     ④ `ExprClosure{CallableObj,OldPath}.cpp` 闭包可调用体（`closureIsCoro` 门控）
    //
    //   编号（裁定⑧「两级帧区」）：匿名 lambda **不在符号收集面**（无 `seqInModule`）
    //     ⇒ 走**匿名帧区** `[kSymbolCount, kFrameCount)`：
    //     `aura_rt::FrameGuard _lsga_<line>_<seq>(aura_rt::meta::anonFrameIndexAt(
    //          <moduleIdx>u, <seq>u), <line>u);`
    //   ⚠️ **不是** `symbolIndexAt`（走它 ⇒ 命中平行区的别的符号 ⇒ 静默错 trace）。
    //   ⚠️ 变量名用 `_lsga_`（**不是** `_lsg_`）—— 与 P4a 的函数帧守卫**不同族**，
    //      且既有断言族按 `aura_rt::FrameGuard _lsg_` / `_lsg_` 前缀计数，互不干扰。
    //   🔴 **门控（R7 / change.md §0.2 判据②）**：`metaCollector_` 为空（`NullMetadata`）
    //      ⇒ **零注入**（既不登记匿名帧、也不发守卫）—— 与 `emitEntryFrame` 同源。
    //   ⚠️ **命名差异（如实登记，见回报 §6）**：本函数**不自带**「查不到就报错」的硬闸门
    //      （P4a 的 `emitEntryFrame` 有）—— 匿名帧的编号由本函数**当场分配**
    //      （`collectAnonFrame` 的返回值），不存在「查不到」的形态 ⇒ 无对应断言。
    void emitAnonFrame(std::ostream& out, const std::string& kindName,
                       uint32_t defLine, const ASTNode& node);

    // ============================================================
    // 状态
    // ============================================================

    int indentLevel_ = 0;

    // 当前正在输出的两个流（generate 调用期间有效）
    std::ostream* headerStream_ = nullptr;
    std::ostream* implStream_   = nullptr;

    // 已注册的类型名 → 是否为堆对象
    std::unordered_map<std::string, bool> registeredTypes_;

    // ---- feature-21 P8（B1）：record 声明体 / 字段投影（Aura 类型名 → AST/字段）----
    //   用途：generate() 末尾的类型收集循环只有名字（registeredTypes_ 键），需要声明体才能
    //   收集 fields（name/typeName/isGcPointer）。在 genRecordStruct 内登记。
    //   AST 常驻、只读 ⇒ 指针稳定。
    std::unordered_map<std::string, const RecordType*> recordBodyOf_;
    std::unordered_map<std::string, std::vector<FieldRec>> recordFieldsOf_;

    // ============================================================
    // feature-20（enum）批 3（change.md §4.4-⑨⑩⑪）
    // ============================================================
    // enum 类型的 SemType 真源（name → EnumSemType）：由第一遍从 **Sema 结果** 装填，
    //   必须在 `genMethodDecl` / `emitPendingMethodDecls` / `genEnumDecl` 之前装满
    //   （§4.8 Step 0 准入 gate）。用途：
    //     (a) `genEnumDecl` 取 variant 表 / 底层宽度（形态 1 的 intValue、形态 2 的关联值）；
    //     (b) **值接收者判定**：`DeclFun::genMethodDecl` 与 `emitPendingMethodDecls`
    //         用它认出「该方法的接收者是 enum 壳」⇒ 跳过 `_this` GC 句柄 +
    //         `self` 入口按值拷贝 + 追加 ` const`（§4.4-⑪ 改动 4 的三项落点）。
    //   🔴 这是 **SemType 真源**，不是纯名字集合：它不能用来判定 `EnumName.VariantName`
    //      访问（那由 AST 标记 `enumVariantAccess` 承担，E-1），且其键来自 Sema，
    //      与「用户变量/影子变量」不会混淆。
    //   🔴 值接收者判定**不得**放宽成 `isValueType(decl.receiverType)`：那个 API 对
    //      「接口默认方法 receiver（值视图，靠 `_self_root` 句柄）」等值视图接收者也返回 true
    //      ⇒ 会连带改掉既有语义。窄守卫 = **enum 专用**（本映射）。
    //   ⚠️ 批 3 实施口径：`TypeDecl::inferredType` 由 **Sema 回填**（declareEnumDecl）⇒
    //      本映射装填的真源 = 同一 `EnumSemType` 对象（等价于 `Symbol::type`）；
    //      CodeGen 侧无 `SemAnalyzer` / `symtab` 通路（`generate()` 形参被 feature-18 锁定）。
    std::map<std::string, const EnumSemType*> enumTypes_;
    // 🔴 R-1：**已声明的 enum 名**（AST 侧真源；第一遍扫 `TypeDecl` 的 `EnumTypeExpr` 收集）。
    //   **唯一用途** = `genMethodDecl` 的生成期硬失败判据（「已声明的 enum 却查不到 `enumTypes_`」
    //   ⇒ 装填时序错 ⇒ error）。它**不参与任何生成决策**，与 E-1 删除的 `enumTypeNames_`
    //   （表达式级变体访问判定）用途正交：本条只看**声明级类型名**。
    std::set<std::string> declaredEnumNames_;

    // 当前作用域内值类型变量名（用于决定 . vs -> 访问）
    std::set<std::string> valueTypeVarNames_;
    // feature-21 P8 阶段 3：for-in 的**值语义元素**变量名（块作用域，StmtControl 数组遍历
    //   分支登记/恢复）。用途 = genMethodCall 的「接收者不包 GC 根」判定（for 变量在 AST 上
    //   没有 inferredType ⇒ 不能靠 SemType 判）。与 valueTypeVarNames_ 分开：后者被既有
    //   句柄视图（Type 等）共用，混用会改阶段 2 锁定的产物（T27 的 `.get().name()`）。
    std::set<std::string> forElemValueVars_;

    // 已声明的接口名（用于方法签名映射）
    std::set<std::string> interfaceNames_;

    // === 接口适配器（Interface 改造）===
    // receiverType → 其 impl 的接口名 → 接口类型实参的 C++ 类型名列表（空 = 非泛型接口）
    // 组合收集；键 = AST 接收者名，非泛型下与 C++ 类型名一致
    std::map<std::string, std::map<std::string, std::vector<std::string>>> interfaceImplementations_;
    // 已生成适配器组合名缓存（record 名 + 接口名）
    std::set<std::string> ifaceAdapterCache_;
    // receiverType → 非构造方法名集合（结构匹配组合收集 + 适配器默认方法转发判定）
    std::map<std::string, std::set<std::string>> recordMethods_;
    // ============================================================
    // bug-171（2026-12-13，业主定稿 `out.md`）：**适配器单轨**的编译期映射
    // ------------------------------------------------------------
    // `recordKey → 方法名 → 接口名`。**调用点分派依据**：命中即表示「这个方法是某个接口的
    //   impl 方法」，调用点必须发成 `Adapter::methodImpl(recv, args)`，而不是 record 成员调用。
    // 键归一与 `interfaceImplementations_` **完全一致**（同一循环、同一 `m->receiverType`），
    //   不另造第二套（项目纪律：同一语义单源）。
    // 只登记**本模块有方法体**的 impl（`MethodDecl` 带 body）；跨模块 impl 的方法名导出属 S3。
    // 与 `recordMethods_` 的分工：后者回答「record 有哪些方法名」（字段/方法同名判定仍需要），
    //   本表回答「方法属于哪个接口」。
    std::map<std::string, std::map<std::string, std::string>> recordMethodIface_;
    // bug-171：适配器**实际声明过** `methodImpl` 的组合集（键 `recordKey + "." + methodName`）。
    //   为什么需要：`genIfaceAdapter*` 会**跳过**某些接口方法（默认方法 / CppBridge /
    //   `ifaceMethodHasFreeGeneric`——如 `apply(f: fun(U) -> U)`，`std::function<U(U)>` 无法
    //   在视图里表达）⇒ 这些方法**没有** `Impl` 声明。若 `genMethodDecl` 仍把它们发成单轨，
    //   就得到「有定义无声明」⇒ g++ `no declaration matches`（实测踩到）。
    //   时序**允许**：适配器在「第三遍 A 之后、第三遍 B 之前」生成，而方法定义/调用点都在
    //   第三遍 B ⇒ 查询时本表已填好。
    //   单轨的**唯一最终门槛** = `recordMethodIface_` 命中 **且** 本表含键。
    std::set<std::string> adapterImplDeclared_;
    // ============================================================
    // A2（bug 5.1，2026-12-14）：适配器引用 trait 的两条状态
    // ------------------------------------------------------------
    // adapterRefIfaceEmitted_：本 TU **实际发射过** `<I>AdapterRef` 主模板的接口名。
    //   调用点（`genMethodCall`）的**回退门槛**：不在表中 ⇒ 该接口在本 TU 没有 trait
    //   声明（例如跨模块 impl 由别的模块生成）⇒ 仍按既有成员调用发射，绝不产出
    //   未声明的标识符（宁可维持既有失败形态，也不能把链接错误提前成编译错误）。
    // currentDeclWhere_：**正在生成 body** 的声明（FunDecl / MethodDecl）的 `where` 子句。
    //   `Decl::where` 是声明节点的 AST 属性（`Stmt.h:415-417`），CodeGen 的表达式生成
    //   期间拿不到当前 Decl ⇒ 由 `genFunDecl` / `genMethodDecl` 进出时 save/restore 缓存
    //   （RAII，嵌套安全）。表达式闭包（lambda）体共享外层值 —— 与 `FunctionGenContext`
    //   的 tParams 同语义。
    std::set<std::string> adapterRefIfaceEmitted_;
    // A2：**按需发射**的接口名集合 —— 程序里被「泛型 where 的 Impl 界」引用的接口。
    //   为什么必须按需：trait 文本追加在**每个**适配器后面，若无条件发射则所有含适配器的
    //   既有产物都会多出这几行 ⇒ 产物 md5 全漂移（违反本轮红线 6「pass=17/fail=5」）。
    //   填充点 = `generate()` 第三遍 A 之前（早于适配器生成），来源 = 各 FunDecl/MethodDecl
    //   的 `Decl::where`；`emitIfaceAdapterRefTrait` 与 `collectAdapterRefNeeded` 同源消费。
    //   `Self impl I` 也收：方法 where 的 Self 界同样由该 record 的适配器承载。
    std::set<std::string> adapterRefNeededIfaces_;
    const WhereClause* currentDeclWhere_ = nullptr;

    // A2：`currentDeclWhere_` 的 RAII 进出（`genFunDecl` / `genMethodDecl` 函数体入口）。
    //   用 RAII 而**不是**手动 save/restore：两个入口都有多条早退路径（declarationsOnly /
    //   构造器分支 / enum 硬失败），漏恢复会让下一个函数的 where 约束串味。
    class DeclWhereScope {
    public:
        DeclWhereScope(CodeGenerator& cg, const WhereClause* w)
            : cg_(cg), saved_(cg.currentDeclWhere_) { cg_.currentDeclWhere_ = w; }
        ~DeclWhereScope() { cg_.currentDeclWhere_ = saved_; }
        DeclWhereScope(const DeclWhereScope&) = delete;
        DeclWhereScope& operator=(const DeclWhereScope&) = delete;
    private:
        CodeGenerator& cg_;
        const WhereClause* saved_;
    };
    // 泛型接口适配器上下文的"接口泛型形参名 → 具体 C++ 类型"映射（tmap，如 T → "Point*"）。
    // 仅 genIfaceAdapter 期间非空（构造后设置、退出前恢复）；非空时 mapType / mapGenericRef
    // 对泛型形参名做代换——含容器/复合类型内嵌 T（Optional<T> / [T] / Iterator<T> /
    // Transform<T> / Box2<T> 等 NamedType.typeArgs / ListType / FunctionType / UnionType
    // 子树），对应 Sema 侧 substitute 在 TypeExpr 层的递归实现
    std::map<std::string, std::string> ifaceTypeMap_;

    // 当前编译单元中已知的需要协程的函数名
    std::set<std::string> coroutineFunctions_;

    // ============================================================
    // feature-18 收窄批 A1（2026-10-02）：可抛性索引（名字 → 是否可抛）
    // ------------------------------------------------------------
    // 用途：把批 3 的「全调用点注入」收窄为「只对**可抛调用**注入」
    //   （`StmtGen.cpp` 的 `FirstCallLineScanner` 查本表决定「跳过 but 继续递归」）。
    // 范式：照 `coroutineFunctions_`（同为「名字 → 属性」索引），键格式**严格同源**
    //   （否则查不到 ⇒ 白付性能）：
    //     · 函数 = 裸名（`FunDecl::name`）
    //     · 方法 = `"ReceiverType.method"`（`MethodDecl::receiverType + "." + name`）
    //       —— 与 coroutineFunctions_ / frameSeqOf_ 同键；构造器不入（与 genDecl 收集面一致）。
    // 来源：同模块 AST 上**现成**的 `bool throws`（`src/AST/Stmt.h:344` FunDecl / `:428` MethodDecl）。
    // 填充点：`CodeGen.cpp` 的 `generate()`（协程判定固定点迭代之后、第三遍生成之前）。
    //
    // 🔴 **查询语义（保守原则，简报 §3-A1 / change.md §11.13.3 红线）**：
    //      **不在表中 ⇒ 视为可抛（注入）**。失效方向必须是「多注入」（白付性能），
    //      **绝不能**是「漏注入」（traceback 静默少一行）。
    //      不在表中的典型来源：内建函数（`str` / `int` / `float` / `some` …）、
    //      函数值调用（Callable 变量）、**跨模块调用**（本批不做跨模块可抛性传递，
    //      尽管 `ModuleExports::funcs[].throws` 已存在 ⇒ 需新增跨模块表 + setter，
    //      见收窄批回报 §2「跨模块如何处置」）。
    // ⚠️ 同名多载：**任一可抛即视为可抛**（填充时取或，见 CodeGen.cpp）—— 保守取并集。
    std::map<std::string, bool> fnThrows_;
    // feature-12 批次 3 · 5.1b：用户接口 + 内置接口的全集（第二遍协程判定/调用点
    // 反查共用）。原为 genProgram 局部变量，提升为成员供
    // ifaceNameForMethod 使用（含 interfaces.aurai 的 Stringer/Comparable/Iterator）。
    std::vector<const InterfaceDecl*> allIfaces_;
    std::set<std::string> coroClosureNames_;  // let 绑定的协程闭包名
    // feature-07 Step 4（B1/B2）：CallableObj 新路径协程闭包信号。
    //   ⚠️ feature-15 S2-3：原「生成点回填成员」三个信号（是否协程 / 闭包基类 C++ 类型 /
    //      协程基类标记）**已删除**；现由生成器返回的 `ClosureProps` 结构体直接传给消费点
    //      （`genExpr` 出参 → `StmtLet` 局部量），不再经成员中转。
    //   历史理由（保留）：CallableObj 新路径的协程信号必须与 coroClosureNames_ **解耦**——
    //      后者同时是 isFunValueCall 的直呼排除项，不能复用同一登记。
    //   closureTaskVars_     ：task 形态闭包变量名（needAwait 信号源，ExprCall L467-471）
    // feature-12 批次 1（方案 F）：GcUClosure（具名模板 struct）闭包信号。
    // ⚠️ 2026-09-14（GLM5.3 C′ 方案）：**杀掉顺序依赖机制**——原
    // `gcUFnRetBases_`（函数名→类型，登记在函数体输出后）+ `gcULetBaseVarName_`
    // + 「生成点回填的 F 实例化类型」成员（feature-15 S2-3 已删除）定型用途全部删除，改为 **Sema 判据**
    //（`funcTypeHasOwnUnboundGeneric(decl.inferredType)` 命中 → F 家族闭包）。
    // 理由：Sema 先于 CodeGen 全量完成 → 顺序无关 by construction；且该判据为真
    // ⟺ 值是多态函数值 ⟹ 必然是 F 产物（现状下含自有未绑定泛型的闭包都落泛型域）。
    // 原机制在跨函数时（`let g = makeU2()` 而 makeU2 尚未生成完）编号错位/查不到。
    //
    //   uClosureVars_       ：F 形态闭包变量名（StmtLet 登记；ExprCall genCallExpr
    //                         据此发射 f.get()->operator()(args)——F 对象无 invoke 槽，
    //                         绝不可落 isFunValueCall 的 f.get()->invoke(...) 形态）
    //                         （「是否 F 形态」与「F 实例化后 C++ 类型」两个生成点回填信号
    //                          已随 feature-15 S2-3 删除，改由 `ClosureProps` 内联传递）
    std::set<std::string> uClosureVars_;
    // feature-12 批次 1（方案 F，C′）：F 家族闭包 let 变量名集合（Sema 判据登记）——
    // 供 genLetStmt 类型推导「第 6 路」识别（与 uClosureVars_ 同源、同一判据登记；
    // 保留独立集合是为了让类型推导分支与调用形态分支的判据演进解耦）。
    std::set<std::string> gcULetVarNames_;
    // feature-12 批次 1（方案 F，C′）：本次 genLetStmt 中需要「decltype 定型根化」的
    // F 闭包变量名（用 auto <name>_raw = init; GcRootHandle<decltype(<name>_raw)>
    // 生成——**不依赖任何跨函数类型串**，彻底消除顺序依赖）。
    std::set<std::string> gcULetDecltypeVars_;
    // ============================================================
    // feature-12 批次 1（缺陷 B 修复，2026-09-14 主 Agent 实测裁定）：
    // 「返回泛型闭包形态」的函数分类表（替代 GLM5.3 的别名展开方案 C″）。
    //
    // ⚠️ C″ 已被实测证伪：`decl.inferredType` 在别名形态下**仍是 FuncSemType**
    //（Sema 已解析别名、泛型已按实参物化，如 retry → `(int) -> int`），
    // 故「别名展开」无的放矢；真正失明的是 C′ 第二环 funcTypeHasOwnUnboundGeneric
    //（它判「签名是否还留未绑定泛型」，而 F 产物的标志是「函数体 return 泛型闭包
    //  字面量」——实现细节，与调用点签名是否具体化无关）。
    //
    // 登记时机：funSignature（第三遍 A，**全部声明**阶段，早于 B 遍所有函数体生成）
    // → 查询点在 StmtLet（B 遍）必命中 → **零生成顺序依赖**（GLM 的核心诉求）。
    //
    //   gcUClosureReturningFns_：签名降 auto（isGenClosureRet）**且函数体内有
    //     「return <FunExpr>」** 的函数名集合 —— 这些函数调用点返回 F 产物
    //     （__GcUClosure_N<...>*），let 须走 F 登记 + decltype 根化。
    //   aliasRetTransparentFns_：签名降 auto 但**体内无 FunExpr 返回**（形参透传，
    //     如 `fun pick(f: Transform<T>) -> Transform<T> { return f }`）——这些函数
    //     调用点返回的是**形参承载的 CallableObj**（非 F 产物），let 须按
    //     CallableObj 静态类型根化（mapSemType），不可按 F 处理。
    //     ⚠️ 实测依据：`pick` 产物为裸 `return f;`（auto），非 __GcUClosure。
    std::set<std::string> gcUClosureReturningFns_;
    std::set<std::string> aliasRetTransparentFns_;
    // F 对象的捕获槽名 → 实例化 C++ 类型。F 闭包体生成期由 genGcUClosure 填充，
    // 供嵌套调用点判定「捕获的函数值是否为 F 对象」而发射
    // __c_h.get()->cap_x->operator()(args)（而非 invoke）。
    std::map<std::string, std::string> currentClosureSlotTypes_;
    // 协程基类型门控：仅协程闭包需绕过 mapSemType（内层签名）
    // 改用 task 签名基类；非协程（含泛型）保持原路径（auto/mapSemType）
    //（feature-15 S2-3：原两个「生成点回填成员」已删除 —— 该门控值现由生成器经
    //  `ClosureProps::cppBaseIsCoro / cppBase` 直接交给 StmtLet 消费）
    std::set<std::string> closureTaskVars_;

    // 待嵌入 struct 的方法声明（genRecordStruct 消费）
    std::vector<PendingMethod> pendingMethods_;

    // 类型别名的模板参数表（type Name<T,...> = ... 或内部含泛型引用的类型别名）
    std::unordered_map<std::string, std::vector<std::string>> typeAliasTemplateParams_;

    // feature-15 S3a-5：receiver 三件套已收编进 FunctionGenContext ——
    //   ctx().receiverName / ctx().receiverCppType / ctx().methodThisHandle。
    //   语义（历史说明保留）：
    //   · receiverName      = 当前方法/构造函数的接收者名（如 "self"/"p"），genIdentifier
    //                         据此把 self/p 映射为 C++ 的 this；
    //   · receiverCppType   = 接收者 C++ 类型（如 "Counter<int32_t>" / 泛型 "Counter<T>"），
    //                         协程方法内闭包捕获 this 时改捕获 GcRootHandle<此类型*>
    //                         （bug-24 决策 (a)）；
    //   · methodThisHandle  = 方法体 this 入口句柄名（非空 = 已生成 GcRootHandle，如 "_this"）。
    //                         genIdentifier 命中接收者且不在闭包句柄上下文时返回
    //                         "<此名>.get()" 取最新地址（消除方法体内 GC 后 this 悬垂）。
    //                         仅 genMethodDecl / 接口默认方法方法体生成期间置位。
    //   ⚠️ 块级临时切换（spawn/sync 内的 _sp_this/_sp_this_f）用局部 savedXxx 模板，
    //      不用 Guard（Guard 自 S3a-4 起只剩压栈）。

    // 当前闭包体内 self 的替代生成名（非空 = 捕获 GcRootHandle 形态，如 "_this_root"）。
    // genIdentifier 命中 ctx().receiverName 时返回 "<此名>.get()" 而非 "this"；
    // 仅在闭包体生成期间置位，退出恢复（嵌套闭包各自独立）。
    std::string currentClosureThisHandle_;

    // feature-06（阶段 B）：CallableObj 闭包体内捕获名映射（Aura 变量名 → 槽位
    // 访问串 "__c->cap_x"）。genFunExprCallableObj 生成闭包体期间置位/恢复；
    // genIdentifier 命中时返回槽位串（嵌套闭包内层覆盖外层同名——词法捕获语义）。
    std::map<std::string, std::string> currentClosureCaptures_;
    // feature-06（阶段 B）：CallableObj 派生闭包类全局递增编号（__closure_N 命名）
    int closureCounter_ = 0;
    // feature-12 批次 1（方案 F）：__GcUClosure_N 全局递增编号（确定性：按生成顺序）
    int gcUClosureCounter_ = 0;

    // ============================================================
    // feature-06（阶段 C）：裸 Callable（CallableErased）值包装与调用
    // ============================================================
    // erased 包装的派生 struct / 适配器全局递增编号（__erased_N / __fnval_N / __mv_N / __ctorref_N）
    int erasedCounter_ = 0;
    // 把"函数形态 / record functor"值包装为 CallableErased* 的 IIFE（C4e+C4f 合并）：
    //   kind 0：CallableObj 值表达式直接作 target（expr = 值文本）
    //   kind 1：具名函数名 → 零捕获派生 __invoke 转发 fnCppName(a0..)
    //   kind 2：record 构造器名 → 零捕获派生 __invoke 转发 fnCppName_ctor(a0..)
    //   kind 3：方法值 p.next → cap_recv 槽派生 __invoke 转发 cap_recv->member(a0..)
    //   kind 4：record functor 值 → target = record 指针（adapt 转发 rec->invoke(a0..)）
    // sig 恒非空（erased 无签名形态不包装——直接拷贝 CallableErased 值）。
    // target 槽经 GcObject* 中转 reinterpret（C4f 修正：target 静态类型
    // CallableObj<int64_t>* 与被包装派生无继承关系，双 static_cast 保持指针值）。
    struct ErasedWrapSpec {
        int kind = 0;
        std::string expr;          // kind0/4: CallableObj 值 / record 值文本
        std::string recvCppType;   // kind3: receiver C++ 指针类型（如 "Point*"）
        std::string member;        // kind3: 方法名（safeName 前）
        std::string fnCppName;     // kind1/2: 具名函数名 / record 类型名（safeName 前）
        // bug-147 遗留（函数值取值）：非别名 import 的 **C++ 命名空间**（如
        // `aura_mod_lib`；空 = 本模块）。⚠️ 必须与 `fnCppName` **两段分开存**：
        //   拼接端用的是 `namedFnCppName(fnCppName)`（内部 `safeName`，会把 `double`
        //   变成 `double_`）。若把已限定的整串塞进 `fnCppName`，`safeName` 会对 `::`
        //   和两段一起做名字处理 ⇒ 得到错误的 C++ 名。
        std::string fnNs;
        const FuncSemType* sig = nullptr;
        // bug-186（批 7）：**返回位 `Any` 被 A1 特化**的函数作为**值**绑定到
        // `CallableObj<...Any...>*` 目标时，按**声明类型**（动态 `Any`）而不是特化后的
        // `int32_t` 构造 CallableObj。**只由用户值化点显式置位**
        //（`StmtLet` 的 `let g: fun() -> Any = f`）；符号表 materialize
        //（`CodeGen.cpp:1131` 生成 `_aura_mat_*`）与其它调用点恒 false ⇒ 产物不变。
        bool declaredAnyRet = false;
        // 非空 ⇒ thunk 返回时按它装箱成 `Any`（复用 `genAnyBoxing`，不另造发射）。
        const SemType* boxRetInner = nullptr;
    };
    [[nodiscard]] std::string genErasedWrap(const ErasedWrapSpec& spec);
    // 把函数名/方法值/构造器引用包装为 CallableObj<sig>* 值（第 2 层目标：
    // `let f = double` / `let h = p.next` / `let k = Point`——无标注 let 存储）。
    // spec.kind 限 1/2/3；返回 alloc 派生包装的 IIFE（值为 CallableObj 基指针）。
    // bug-186（批 7）：`c` 用于「返回位 `Any` 被 A1 特化」时在 thunk 内部装箱
    // （genAnyBoxing 需要 tParams）。缺省 nullptr ⇒ 不装箱（回退既有行为，防御）。
    [[nodiscard]] std::string genCallableObjValueWrap(const ErasedWrapSpec& spec,
                                                     FunctionGenContext* c = nullptr);
    // CallableErased* 目标存储点统一 init 值生成：函数形态 → erased 包装（C4e/f）；
    // functor record → kind4（需 sig）；Callable 值拷贝 → 透传。sig 可空
    //（仅 functor 需要；函数/方法值从 init.inferredType FuncSemType 自取）。
    [[nodiscard]] std::string genErasedInitValue(const ASTNode& init,
                                                 const FuncSemType* sig, FunctionGenContext& c);
    // 无标注 let/const 绑定"函数形态引用"（函数名/方法值/构造器名）→ CallableObj
    // 值包装（第 2 层目标）；非引用形态返回空串。
    // bug-186（批 7）：`declaredAnyRet = true` ⇒ 该引用被绑定到 `fun() -> Any` 类型的
    //   目标，按**声明类型**（动态 Any）构造 CallableObj 并在 thunk 内装箱。
    //   缺省 false ⇒ 既有行为逐字不变（符号表 materialize 等调用点不传）。
    [[nodiscard]] std::string genFnRefCallableObjValue(const ASTNode& init, FunctionGenContext& c,
                                                       bool declaredAnyRet = false);
    // bug-128（B3）：初始化器是否为「返回 CallableObj 值」的调用（具名函数 / 方法）。
    // 判定成立 ⇒ let/const 按 mapSemType(fst) 静态定型并根化，值调用走 `->invoke`。
    // 实现见 StmtLet.cpp（let / const 两处共用，禁止各写一份）。
    [[nodiscard]] bool isCallableObjReturningCall(const ASTNode& init) const;
    // 从 FuncSemType 映射 "aura_rt::CallableObj<R, A...>*"（sigId 签名串与 target
    // 静态类型共用；与 mapSemType 同源）
    [[nodiscard]] std::string callableObjCppOf(const FuncSemType& sig);
    // feature-12 批次 2（__MonoWrap 桥，2026-09-15）：F 闭包产物（__GcUClosure_N*）
    // 无法满足 CallableObj<U,T>* 形参（洞 B）→ 生成桥实例化文本。
    //   closureExpr：F 闭包产物表达式（指针值；如 "g.get()" 或 IIFE 文本）
    //   retCpp / paramCpp：期望签名的 C++ 类型串（U / T）
    // 返回 "aura_rt::make_mono_wrap<std::remove_pointer_t<decltype(EXPR)>, U, T>(EXPR)"。
    // FCls 用 decltype 表达 → 无需文本解析 F 闭包类型、无需跨函数查表（顺序无关）。
    [[nodiscard]] std::string genMonoWrap(const std::string& closureExpr,
                                          const std::string& retCpp,
                                          const std::string& paramCpp);
    // feature-12 批次 2：从迭代器/接收者的具体 C++ 类型串剥出模板实参
    //（"aura_rt::Iterator<int32_t>" → "int32_t"，经 finalizeCppElem 补齐内嵌 record 的 *）。
    // 取不到（非具体形态/含裸泛型）时返回空串。
    [[nodiscard]] std::string iteratorElemCppOf(const SemType* iteratorType,
                                                FunctionGenContext& c);
    // erased/union 调用（c(1)）：calleeText 为 Erased 值表达式（句柄内保护）、
    // args 为实参载荷（文本 + C++ 类型 + Sema 推断 SemType；Ptr 参数额外句柄栈保护）、
    // retTy 为 Sema 推断的返回类型（拆箱期望；None→void）。产出 IIFE 表达式。
    // 🔴 feature-20 批 8（bug-108）：载荷携带 `sem`（可空）——装/拆箱的「值 / 指针」判据
    //    必须走 `isEnumValueSemType(sem)`（与批 3 enum 值语义同源），不得只看 C++ 名
    //    （enum 壳名无 `*`，旧字符串判据把它当堆指针 ⇒ `static_cast<GcObject*>(Color::Red)`）。
    struct ErasedCallArg {
        std::string text;               // 实参 C++ 表达式
        std::string cppType;            // 实参 C++ 类型（mapSemType 产物；空 = 不可得）
        const SemType* sem = nullptr;   // Sema 推断的实参类型（判据同源输入；可空）
    };
    // bug-172：`c` = 当前函数生成上下文（Any 形参位的实参装箱要 genAnyBoxing）；
    //   `calleeSig` = 被调 `Callable` 的**唯一**签名（`origins.size()==1` 时非空）——
    //   调用端必须按**形参**类型打包（形参 Any ⇒ 实参先装箱成 Any 值，走 Ptr 槽的
    //   `Optional<Any>*` 容器），否则与 `__adapt` 的按形参解箱不匹配。
    [[nodiscard]] std::string genErasedInvoke(
        const std::string& calleeText,
        const std::vector<ErasedCallArg>& args,
        const SemType* retTy,
        FunctionGenContext& c,
        const FuncSemType* calleeSig = nullptr);
    // 判断 callee Identifier 是否为 CallableErased 值变量（根化类型表查 C++ 类型）
    [[nodiscard]] bool calleeVarIsErased(const std::string& calleeName) const;
    // 具名函数 C++ 调用名（直呼名；泛型/内建映射同 genCallExpr 约定）
    [[nodiscard]] std::string namedFnCppName(const std::string& auraName) const;

    // feature-06（阶段 B）：本编译单元声明的具名函数 C++ 名集合（A 遍预收集）。
    // genCallExpr 区分「具名函数直呼」与「函数值变量调用（CallableObj invoke）」
    // ——直呼快路径零改动，函数值调用才生成 __invoke 接线（B3a）。
    std::set<std::string> declaredFunNames_;

    // feature-06（阶段 B）：C++ 值为 CallableObj 指针的变量/形参名（safeName）。
    // 覆盖未根化形态（for-in 数组元素、auto 形参值等）——genCallExpr 据其生成
    // invoke 接线（值调用），区别于具名函数/旧路径 lambda 值的直呼。
    std::set<std::string> callableObjVars_;

    // feature-06（阶段 B）：具名函数 Aura 名 → funSignature 解析后的 C++ 返回类型
    //（含 auto——泛型闭包工厂）。genLetStmt 判定函数调用初始化器的值形态：
    // CallableObj<...>* = 值即 GC 堆 CallableObj（按类型根化）；auto = 模板 lambda
    //（旧路径值，保持 auto）。
    std::map<std::string, std::string> declaredFunRetTypes_;

    // bug-128（B3）：方法声明侧的 C++ 返回类型（键 = "ReceiverType.methodName"，
    // 与 methodParamCppTypes_ 同键；genMethodDecl 计算完 retType 后登记）。
    // 用途：`let f = h.make(1)` —— 方法调用返回 `aura_rt::CallableObj<...>*` 时，
    // genLetStmt 需要与「具名函数调用返回 CallableObj」同判定（否则按 auto 声明
    // ⇒ 调用点 `f()` 生成直呼 ⇒ g++ 'f' cannot be used as a function）。
    std::map<std::string, std::string> declaredMethodRetTypes_;

    // feature-14 P2（§3.5 隐式 future）：future 表的登记/注销/解析入口，见 CodeGen.cpp。
    //（两表本身在 FunctionGenContext：ctx().futureVars / ctx().futureAliasOf）
    void registerFutureVar(const std::string& name, FunctionGenContext& c);
    void clearFutureVar(const std::string& name, FunctionGenContext& c);
    // 批 F（bug-203）：消费点注销「块尾驱动」登记（按源头名，所有 futureBlockStack_ 帧）。
    void unregisterFutureForDrive(const std::string& name);
    // 沿别名链解析到「真正承载 task 的那个变量名」；不在 future 集内返回空串。
    std::string resolveFutureVar(const std::string& name, FunctionGenContext& c) const;
    // ============================================================
    // feature-14 U5（change.md §3.5「U5 驱动语句生成」）：块作用域栈
    //
    // 语义：`sync { let a = worker(io) }` 中 a 是 lazy task；块内若从未消费它，
    // 它会在块尾被 ~task() 直接 destroy —— 协程从未运行即被销毁。
    // U5 在「声明了 future 的那个 C++ 块的块尾」补驱动语句 `co_await a;`，
    // 保证块退出前协程跑完（推论 A 的第二个等待条件）。
    //
    // ⚠️ 与 ctx().futureVars 的分工（change.md §3.5 有原文）：
    //    ctx().futureVars = 「此刻活跃的 future」（消费点即 clear）→ 供消费点插 co_await
    //    futureBlock...   = 「本块声明过的全部 future」（不管是否已消费）→ 供块尾驱动
    //    驱动幂等（task::operator co_await 的 await_ready() 已判 done()），
    //    故「声明过但已消费」的名字重复驱动无害。
    //
    // 每层帧 = {本块声明过的 future 名, 本块是否真的开了 C++ `{}`}。
    // 只有 opensScope=true 的帧才在块尾生成驱动；否则名字**并入外层帧**
    // （裸块在 genStmt 里直接展开、不生成 `{}`，其声明提升到外层作用域，
    //   驱动必须压到外层块尾 —— 见 change.md §3.5 铁律 2）。
    // ============================================================
    struct FutureBlockFrame {
        std::vector<std::string> names;
        bool opensScope = false;
    };
    std::vector<FutureBlockFrame> futureBlockStack_;
    // 当前 sync 块的 (乙1) 异常收集变量命名后缀（空 = 无 future 驱动的 sync 块）。
    // 嵌套 sync 用唯一后缀防变量遮蔽（change.md §3.5 铁律 3）。
    std::string u5ErrSuffix_;
    int u5ErrCounter_ = 0;
    // feature-18 P2：当前编译单元的**真实源文件路径**，供 `Error.file` 使用。
    // 由 generate() 的 sourcePath 参数赋值（**不是** moduleName 派生 —— 见 §0.3-4 / GLM M1）；
    // genThrowStmt 以 intern_string 落地（同一字面量 intern 命中 ⇒ 零分配；intern 串注册为
    // 全局根 ⇒ 无需二次根化）。
    std::string sourceFile_;
    // ---- feature-18 P3：符号元数据（§3.4c）----
    // 本模块的元数据收集器（**per-module 本地实例**，由 main 在构造时代入；
    //   🔴 O1：不再有「共享 collector + setCurrentModule」形态 —— 线程私有，收集期零共享）
    MetadataSink metaCollector_ = NullMetadata;   // per-module 本地收集目标（线程私有）

    // ---- 🔴 feature-18 P4a 批 1（A3，change.md §3.1.3）：A 遍收集到的「符号名 → 本模块 seqInModule」----
    // 用途：B 遍注入点（批 2 的 `DeclFun.cpp`）需要**编译期常量** `seqInModule`，而全局 index 在
    //   `finalize()` 才分配（晚于注入点）⇒ 用本表在 B 遍查回 A 遍分配的本模块序号，注入
    //   `aura_rt::symbolIndexAt(<throwSiteModuleIdx_>, <seq>)`。
    // 键 = `rec.name`（函数 = 裸名；方法 = `ReceiverType.method`）—— 与 `MetaSymbolRec::name` 同源。
    // ⚠️ 收集钩子与 B 遍生成在**同一个 `CodeGenerator` 实例**上 ⇒ 同对象两遍可见，无需跨对象传值。
    // ⚠️ change.md §9-V13：若 Aura 支持同名重载，本键会冲突（后写覆盖先写）；本批**按现状实现**，
    //   与 `MetaMerger::symbolIndexOf_`（同样以 `rec.name` 为键）保持一致的语义 —— 见批 1 回报 §5。
    std::unordered_map<std::string, uint32_t> frameSeqOf_;

    // 🔵 feature-18 P4b-1 B5：**本模块匿名帧序号**（per-CodeGenerator = per-module，线程私有）。
    //   只增不回退；注入侧每次 `emitAnonFrame` 自增一次，并把**自增前的值**同时送进
    //   `MetaCollector::collectAnonFrame`（登记）与注入文本（`anonFrameIndexAt` 的实参）
    //   ⇒ 「登记的匿名帧表序」与「注入的编号」**同源**，不可能错位。
    uint32_t anonFrameSeq_ = 0;

    // 🔴 O5 修订：`config` 是**逐字段拷贝**的（`CodeGen.cpp:140 ioSync_ = config.ioSync;`），
    //   CodeGenerator **不保存** CodeGenConfig 整体 ⇒ `config_.metaMode` 这样的写法**编不过**。
    //   必须像 ioSync_ 一样落成单值成员：
    CodeGenConfig::MetaMode metaMode_ = CodeGenConfig::MetaMode::Inline;

    // 🔵 feature-21 Phase 5（P5-6，change.md §10 / M13）：**运行期注解表 gate**（显式成员）
    //   —— 传递链 = `main` → `CodeGenConfig::reflectUsed` → 本成员（`generate()` 入口逐字段拷贝，
    //   与 `ioSync_`/`metaMode_` 同款；CodeGenerator **不保存 Config 整体**，`CodeGen.h:1398`）→
    //   `MetaEmit::renderTables(merger, reflectUsed_)`。
    //   用途：① 门控 `#type` 合成记录（§8.5，仅 reflectUsed 时收集）；
    //        ② 门控注解表发射（§8.4，零成本：false ⇒ 产物无 `kAnnotTable`）。
    bool reflectUsed_ = false;
    // 🔴 O5 顺带：`nsName_`（B12/V2：nsName 只是 generate() 的入参、不进生成器体内 ⇒ 需缓存一份）
    std::string nsName_;      // generate() 入口赋值，与 sourceFile_ 同处

    // ---- feature-21 P8（2.9 / P0-8）：Any 装箱点 → kContainerTypeTable 的生产链 ----
    // 所有「被装箱进 Any」的 inner 类型（去重键 = anyTypeNameOf）。
    // 🔴 所有权（P2-1）：只允许登记「由 AST / AnySemType::inner 长期持有」的 SemType；
    //   若某装箱点的 inner 只存在于临时对象（resolveType/applyGenericMap 的 unique_ptr），
    //   必须先 push 到 anyPackingOwned_ 保活，再存裸指针。当前实现只登记这两类长期对象。
    std::vector<const SemType*> anyPackingSites_;
    std::vector<std::unique_ptr<SemType>> anyPackingOwned_;
    // 递归登记 inner 及其元素（List/Optional/Union/Func/泛型实例）
    void registerAnyPackingSite(const SemType& t);
    // generate() 末尾调用：把 anyPackingSites_ 转成 MetaTypeRec 交给 collector
    void collectContainerTypes_();
    // 容器行的 kind 位（Array/Optional/Union/Fun/Record(匿名)/GenericInst）
    static uint32_t containerKindOf(const SemType& t);
    // 容器行的 Aura 限定名（与 typeIndex 的 auraQualifiedName 同口径：<stem>.<name>）
    std::string qualAuraNameOf(const std::string& name) const;
    // 类型实参的 Aura 名（泛型实例从 canonicalName 的 <...> 还原；List/Optional/Union/Func 递归）
    static void collectTypeParamNames(const SemType& t, std::vector<std::string>& out);
    // 泛型实例的字段投影（field 名 + 已代换的 Aura 类型名）
    void fillInstanceFields(const SemType& t, MetaTypeRec& rec);

    // ---- feature-18 P3 §3.9：throwSite 接线（裁定 ⑤ / 裁定 ⑧）----
    // 本模块内 throw 点自增序号（每 CG 一份 ⇒ 并行安全；**单调、不 restore**）
    uint32_t throwSiteLocalSeq_ = 0;
    // 裁定⑧：每模块 256 个槽位（支持 16 模块 × 256 点）；见 §9-V12
    static constexpr uint32_t kSlotsPerModule = 256;
    // 本模块在 `orderedModules` 中的下标（单文件 = 0）；由 main 经 setThrowSiteModuleIdx 注入。
    // ⚠️ 见 CodeGen.h 的 setThrowSiteModuleIdx 注释：change.md 未给该值的载体，本批补 setter。
    uint32_t throwSiteModuleIdx_ = 0;
    // 进入本 sync 块前的外层后缀（块尾重抛后恢复，供嵌套块尾驱动正确寻址）。
    std::string savedU5Suffix_;
    // 登记本块声明过的 future（供块尾驱动；与 registerFutureVar 并行调用）。
    void registerFutureForDrive(const std::string& name);
    // 块尾：生成本帧收集到的 future 的驱动语句（含 (乙1) try/catch 包裹）。
    void genFutureDrive(std::ostream& cpp, const FutureBlockFrame& frame);
    // sync 块首：生成本块的 (乙1) 异常收集变量（GC 根化形态，见 change.md §3.5）。
    // 返回本块的后缀（空串 = 本块无 future 驱动，无需收集/重抛）。
    // ⚠️ 延迟生成：先占后缀，块尾若真有驱动才补声明 → 「无 future 的 sync 块
    //    不产生空声明」（change.md §3.5「只在有 future 驱动时才生成」）。
    std::string genU5ErrDecls(std::ostream& cpp);
    // 块首写出收集器声明（`_ctx`/`_sync` 之后）——嵌套块尾驱动与块尾重抛都引用它们。
    // feature-15 S9-C5：`explicitFrameId` 是**唯一**的帧选择开关（原 bool 已收掉）：
    //   · `>= 0` ⇒ 用调用方指定的帧（**跨流**场景：`sync for` 的帧声明写 forBuf 后落盘，
    //     本声明写 cpp 先落盘，故调用方须在 `FrameIdGuard` 之前快照外层帧 id）；
    //   · `-1`  ⇒ 自动：有帧上下文（`frameEmitted_` 且 G5 开启）就用 `currentFrameId_`，
    //     否则退回旧轨（5 个 GcRootHandle）。普通 `sync { }` 走这条默认路。
    void emitU5ErrDecls(std::ostream& cpp, const std::string& sfx,
                        int32_t explicitFrameId = -1);
    // 并在 sync 块尾、wait_all + 全部驱动之后生成重抛。
    void genU5ErrRethrow(std::ostream& cpp, const std::string& suffix);
    // 生成一个 sync 块的「块体」到临时流，返回产物。用于两段式：
    //   先跑一遍拿「本块是否真有驱动」，再决定块首是否写收集器声明。
    std::string genSyncBodyBuffered(const BlockStmt& body, bool isCoroutine, bool& hasDrive, FunctionGenContext& c);
    // sync 块内 + 调用目标是协程 → 该调用应「不立即 co_await」（判据单一来源，
    // ExprCall / ExprMethodCall / genLetStmt 三处共用，防双源漂移）。
    bool isDeferredCoroutineCall(const FunctionGenContext& c) const { return c.insideSyncBlock; }

    // 列表表达式计数器 — 生成唯一的临时变量名
    int listCounter_ = 0;
    int recordAllocCounter_ = 0;
    int argHandleCounter_ = 0;  // concat_multi 参数 GcRootHandle 变量名计数器
    // feature-07 Step 3（G6 双读窗口加固）：invoke 调用 callee 物化局部
    // (`_cbN`) + 实参物化局部 (`_cwN_i`) 的专用计数器——与 argHandleCounter_
    // 分离，避免扰动既有生成编号（既有单测断言的 _hN_/_aN_ 序号保持稳定）。
    int calleeGuardCounter_ = 0;
    int unionBoxingCounter_ = 0;  // P3b 隐式装箱临时变量名计数器
    // feature-21 P8 s2-fix2（T2）：`Any` 字段赋值的临时变量名计数器
    //（`_anyv_N` 新值 / `_anyf_N` 字段引用）——与既有计数器分离，避免扰动既有
    // 生成编号（既有单测断言锁死 `_hN_`/`_aN_`/`_fv_N_` 序号）。
    int anyAssignCounter_ = 0;
    // bug-77：方法调用接收者延后物化（联合分派路径）——GcRootHandle 临时变量名计数器
    int unionDispatchCounter_ = 0;

    // #31：genGcRootedArgs 的 outer 前缀语句待落盘缓冲（协程调用/co_await 实参需
    // 提升到 IIFE 外的声明，如 auto _aX_Y = (实参);）。genGcRootedArgs 返回纯表达式
    //（单表达式），多语句前缀在此缓冲；writeLine 与语句边界输出点先 flush 再写语句，
    // 使 outer 变量声明先于其引用（消除 let/return 拼多语句进表达式的坏 C++）。
    std::string hoistPrefixPending_;
    // feature-14 P2（§3.5 隐式 future）：消费点 co_await 提升后的临时变量编号
    //（`_awN_<var>`）——与 argHandleCounter_ 等既有计数器分离，避免扰动既有
    // 生成编号（既有单测断言的 _hN_/_aN_ 序号保持稳定）。
    int awaitHoistCounter_ = 0;
    // 批 F（F6 / CT_R3 §9.12）：`str(enum)` 实参含 co_await 时，枚举值先提到语句级临时
    //   （`_estrnN`）——否则 lambda-switch 调用表达式会被外层 genGcRootedArgs 的
    //   「推导返回类型 IIFE」包住，co_await 出现在 deduced-return lambda 里 ⇒ 坏 C++。
    int enumStrHoistCounter_ = 0;
    // 批 F（F5 / bug-202）：genErrorPropagation 处理 `!` 的直接调用操作数时置位 ——
    //   sync 块内协程调用默认「延迟成隐式 future」，但 `coro(io)!` 表示在调用点立即
    //   等待并传播错误 ⇒ 覆盖延迟、生成 co_await（否则 expr 生成 task<T> 赋给 T 坏 C++）。
    //   只在 genErrorPropagation 内 save/restore，范围 = 该 `!` 操作数的生成窗口。
    bool forceCoroAwaitOnErrorProp_ = false;
    // 将缓冲中的 outer 前缀语句写入输出流并清空
    void flushHoistPrefix(std::ostream& os);

    // ============================================================
    // feature-12 批次 1（方案 F）：__GcUClosure_N 的【文件作用域】定义缓冲
    //
    // 为什么需要它（三层约束，探针 9/10 实证）：
    //   ① 局部类禁止成员函数模板 → F 的 struct 不能像 CallableObj 那样放 IIFE 内；
    //   ② struct 的 operator() 函数体 = 闭包体，只有生成「使用它的那个函数」时才产出；
    //   ③ gcConstruct<T>() 需要完整类型（sizeof + T::desc()）。
    //
    // 解法（GLM5.3 提案，header 通道）：
    //   B 遍生成宿主函数体时，闭包 struct 定义写入本缓冲（per-closure 局部 oss 收集）；
    //   组装阶段（unit.header = header.str() 之前）按「子先父后」拼接进 header——
    //   impl 使用点在 header 完整定义之后，直接 gcConstruct<T>(...) 即可，无需工厂函数。
    //
    // 与既有 hoistPrefixPending_ 的区别：后者是「函数体内语句前」的语句级提升；
    //   本缓冲是「文件作用域、函数定义之前」的类型级落盘。
    // ============================================================
    std::string closureHeaderStream_;
    // 当前闭包嵌套深度（用于 per-closure 局部收集与「子先父后」拼接）
    std::vector<std::string> closureHeaderStack_;
    // 将闭包 struct 定义写入 header 的类型区之后（组装阶段调用一次）
    void flushClosureHeader(std::ostream& header);

    // #46：当前生成的 C++ 函数/闭包/spawn lambda 作用域是否有名为 io 的变量
    //（io 形参由 CodeGen 按形参名生成，函数/方法入口置位、退出复位；闭包体/spawn
    //  lambda 体按捕获/追加结果 save/restore）。供 spawn 需要 io 时兜底干净报错。
    bool ioInScope_ = false;

    // feature-15 S3a-6：当前函数的模板参数列表已收编进 ctx().tParams
    //   （用于调用泛型构造函数时传递类型参数；入口在 DeclFun 的 fun/method/ctor 三处写入）。
    std::string              currentLetName_;    // 当前 let 声明的变量名
    bool                     ioSync_ = false;    // 来自 CodeGenConfig

    // ---- feature-15 S6：帧级根表（逐字段拷贝自 CodeGenConfig，同 ioSync_ 模式）----
    // feature-15 S9-C7：组位掩码与逐组判定函数都已删除（旧轨没有了，只剩一条路）。
    //   `frameRoots_` 保留：恒 true，仍参与 emitRootFrame 的门控读值。
    bool                     frameRoots_ = true;    // 恒 true（S9-C7 起旧轨已删）
    uint32_t                 nextBlockId_ = 0;      // 块级守卫变量命名序号（仅命名用）
    uint32_t                 currentFrameId_ = 0;   // 当前帧 id（= emitRootFrame 分配的序号）
    bool                     frameEmitted_ = false; // 当前函数体是否已发 `_rf_<id>`（守卫前提）
    uint32_t                 nextFrameSeq_ = 0;     // 帧 id 分配序号（**单调递增，永不复原**）
    std::vector<uint32_t>    frameIdStack_;         // 帧上下文栈（P0-2：闭包体生成前后保存/恢复）
    std::vector<uint8_t>     frameEmittedStack_;    // 同上（emitted 标志）

    // 帧声明发射（S9-C7 起无条件发射；`frameRoots_` 恒 true 仅留作骨架读值）。
    void emitRootFrame(std::ostream& out);

    // P0-2：帧上下文 RAII 守卫（构造 push + 发帧声明，析构 pop 恢复外层帧上下文）。
    //   作为**嵌套类**定义 ⇒ 自动可访问 CodeGenerator 的私有成员，无需 friend。
    class FrameIdGuard {
    public:
        FrameIdGuard(CodeGenerator& g, std::ostream& out);
        ~FrameIdGuard();
        FrameIdGuard(const FrameIdGuard&)            = delete;
        FrameIdGuard& operator=(const FrameIdGuard&) = delete;
    private:
        CodeGenerator& g_;
    };

    // M4：当前嵌套闭包链中已由 returnOnlyGenerics 机制声明 `using <名>` 的泛型名集合。
    // genFunExpr 生成 `using U = decltype(...)` 前查此集合：若 U 已由外层闭包声明（内层
    // 闭包引用外层闭包 returnOnlyGenerics 的 U），跳过重复声明、直接复用外层别名——
    // C++ 嵌套 lambda 体内对外层 lambda 局部类型别名可见（已验证）。避免内层 using U
    // 与外层 using U 嵌套遮蔽且内层按自身 delegate/srcType 重新推导与外层不一致。
    // genFunExpr 进入时保存、退出时恢复（兄弟闭包互不影响）。
    std::set<std::string> declaredReturnOnlyGenerics_;

    // bug-03/bug-04：正在生成 return 语句的返回表达式（genReturnStmt 内 RAII 置位/恢复）。
    // genListExpr 空列表兜底仅在此时用 ctx().ret.cppType 提取元素（return 上下文限定，
    // 非 return 场景——无标注 let/实参/字段初始化——保持 ctx().tParams 兜底，守 A==U 回归）。
    bool inReturnValueCtx_ = false;

    // 当前闭包体生成深度（genFunExpr 进入闭包体 ++、退出 --）。genReturnStmt 据此
    // 区分闭包（None 返回 → lambda 签名 `-> aura_rt::NoneType`，裸 return; 须补
    // `return aura_rt::NoneType{};`）与顶层函数/方法（None 返回 → void 签名，
    // 裸 `return;` 合法，bug-27 配套 C 的前提）
    int closureBodyDepth_ = 0;

    // 字符串类型变量名集合（用于 genBinaryExpr 检测 string + T 拼接）
    std::set<std::string> stringVarNames_;

    // feature-21 P8（D13）：当前函数内「C++ 类型 = aura_rt::reflect::Any」的变量名集合
    //（Any 形参 / Any 局部 let；由 DeclFun 三处形参根、StmtLet 的 Any 根登记）。
    // 用途：闭包捕获这些变量时槽是 Any 值 ⇒ desc 走 anySlotOffsets（kind-aware），
    // 不进 ptrFieldOffsets（否则 I64/F64 的 v.p 位模式被当指针解引用 ⇒ 0xC0000005）。
    // ⚠️ 仅作**生成期选择**；生成代码内仍以 std::is_same_v<槽类型, Any> 精确复核。
    std::set<std::string> anyValueVarNames_;

    // P1：栈上视图变量名集合（接口视图 / 迭代器视图，经 ViewRoot 包裹）
    // 视图含 GC 指针 self，compact 不重写栈上裸指针（GC 只重写 GcRootHandle），
    // 必须用 ViewRoot 注册 self 为 GcRootHandle，GC 后 get() 重建视图取最新 self。
    // genIdentifier 遇到这些变量名时生成 .get()
    std::set<std::string> viewRootVarNames_;

    // P2b：视图变量名 → 视图 C++ 类型名（genFunExpr 闭包捕获转 Global ViewRoot 用）
    // 与 viewRootVarNames_ 一一对应填充；key 与 viewRootVarNames_ 保持一致
    std::unordered_map<std::string, std::string> viewRootTypes_;

    // GC 根变量名 → C++ 类型映射（如 "greeting" → "aura_rt::GcString*"）
    // genFunExpr 的 init-capture 需要类型信息生成 GcSharedRoot<T>
    // feature-15 S9-C3：本表同时充当「该变量是带 `.get()` 的 GC 根」的唯一判据
    //   （原独立名字集已删除；本表登记范围与之逐点一致，见 S9-C3 门禁实证）。
    std::unordered_map<std::string, std::string> gcRootTypes_;

    // ---- bug-184：C++ 名作用域栈（bug-182「同层重复声明诊断」的 CodeGen 侧对偶）----
    //   语言层存在**两层作用域而 C++ 只有一层/同名**的形态：
    //     · 形参 vs 函数体首层的 `let`（Sema: checkFunBody 进 Function 层后 checkBlock 再进块层）
    //     · for 迭代变量 vs 循环体首层的 `let`
    //     · 嵌套块的同名 `let`（内层遮蔽外层）
    //   若二者映射到同一个 C++ 名，内层声明会**遮蔽**外层 ⇒
    //     ① 按名表（本表、viewRootTypes_ 等）被内层类型覆盖，块退出无恢复 ——
    //        外层后续引用读到内层的类型 ⇒ 生成错的 `.get()` / 错根化；
    //     ② `<var>_raw` / 句柄对象同名同址，C++ 侧语义即错。
    //   故：**内层同名声明改用 `<base>_<n>`**；外层永远保留原名。
    //   合法性：Aura 的 Sema 已禁止同层重复声明（bug-182）⇒ 本栈每层至多一个同名。
    //   ⚠️ 只承担「源码名 → C++ 名」的映射；**不**参与成员/字段名（那些不过栈）。
    std::vector<std::unordered_map<std::string, std::string>> cgNameScopes_;
    // 冲突后缀计数（按 base 名）：保证 `x_1`、`x_2` 全局唯一前缀递增。
    // 只在真发生冲突时推进 ⇒ 不影响无冲突代码的产物。
    std::unordered_map<std::string, int> cgNameSeq_;

    // 导入的命名空间名集合（路径名 + 别名，用于 genMethodCall 判断是否用 ::）
    std::set<std::string> importNsNames_;

    // ---- 跨模块缺陷族 145/146/147：本单元的 import 表（generate() 入口缓存）----
    //   `generate()` 的 `imports` 是形参（A 遍用完即失效），而修复点分散在
    //   ExprCall/ExprMethodCall/CodeGen 的收集段 —— 统一缓存一份供它们查
    //   `exports`（只读指针，见 CodeGenImport::exports 的说明）。
    std::vector<CodeGenImport> imports_;

    // bug-147：非别名 import 的**符号归属**查询 —— 名字 `name` 属于某个非别名
    //   import 的导出表 ⇒ 返回该 import 的 C++ 命名空间名（`aura_mod_<mod>`），
    //   调用点据此生成 `ns::name`；本模块符号 / 别名 import / 无归属 ⇒ 返回空串。
    //   ⚠️ 优先级（简报 §2.1）：本模块符号 > 别名 import（`alias.name` 显式）> 非别名。
    //     本模块判定只覆盖**声明级**集合（函数/类型/接口/内建泛型名）——
    //     与「局部变量遮蔽导入函数」这一形态的边界见实现处注释。
    [[nodiscard]] std::string importedSymbolNs(const std::string& name) const;

    // bug-146（非别名形态）：**跨模块构造**查询 —— `name` 是某个非别名 import 的
    //   导出构造函数名（= 依赖模块的 record 名，且该 record 有显式构造函数）⇒ 返回该
    //   import 的 C++ 命名空间名，调用点据此生成 `ns::C_ctor(...)`；
    //   本模块 record（本地构造优先）/ 别名 import / 非构造名 ⇒ 空串。
    [[nodiscard]] std::string importedCtorNs(const std::string& name) const;

    // bug-147（类型名）：非别名 import 导出的**裸类型名** → 完整 C++ 类型名
    //   （`aura_mod_lib::C*`；跨模块 enum 是值类型 ⇒ 不补 `*`）。
    //   本模块未声明才返回非空；否则返回空串 ⇒ 调用点保持既有生成（逐字节不变）。
    //   ⚠️ 实现放在 CodeGen.cpp —— 那里 **且仅那里** 持有 `ModuleExports` 的完整定义
    //      （CodeGen.h 只有前向声明），避免每个 TypeMap/Expr* 编译单元都去 include
    //      ModuleManager.h。
    [[nodiscard]] std::string importedTypeCppName(const std::string& name) const;

    // bug-147 遗留（接口类型名·L3）：跨模块 record 的 C++ 命名空间名（`aura_mod_<mod>`）。
    //   输入是 Sema 侧 canonicalName（别名 import = `alias::Rec`；非别名 = 裸 `Rec`）；
    //   返回空串 = 本模块 record（`genRecordToViewIIFE` 据此保持既有生成，产物逐字节不变）。
    //   用途：record → 接口视图物化的适配器符号（`<ns>::<Rec><Iface>::view`）住在依赖
    //   模块命名空间里，必须由本查询把 canonicalName 翻成 C++ 名。
    [[nodiscard]] std::string importedRecordNs(const std::string& recName) const;

    // bug-155：record 的 `canonicalName` → 可在 **header 与 impl 两侧**都合法的 C++ 类名。
    //   唯一职责：把**非别名** import 的裸 canonicalName（`Box` / `Box<int32_t>`）补成
    //   `aura_mod_lib::Box` / `aura_mod_lib::Box<int32_t>`；其余原样返回：
    //     · 含 `::` 的一律不动 —— 别名形态是 `lib::Box`，而 `namespace lib = aura_mod_x;`
    //       只生成在 **.cpp**（CodeGen.cpp:430-435）⇒ header 里不可见，也不能再补一层；
    //     · 本模块 record（`importedRecordNs` 返回空）⇒ 逐字节不变。
    //   ⚠️ 这是 record 名的**唯一加工点**：`mapSemType` 的 Record 分支与
    //      `genLetStmt` 的无标注声明都必须走它（历史上两处各写 `canonicalName + "*"`，
    //      修一处漏一处 ⇒ 155 第二次实测仍出裸 `Box*`）。
    [[nodiscard]] std::string recordCppName(const std::string& canonicalName) const;

    // bug-168（2026-12-13，外审 BUG-J）：**enum 的 C++ 壳名**唯一加工点（与上面 recordCppName
    //   对偶）。返回可直接出现在 C++ 里、且能在**本模块命名空间**解析的枚举壳名：
    //     · 本模块声明的 enum ⇒ 裸 `safeName(canonicalName ?: name)`（产物逐字节不变）；
    //     · 跨模块（导入）enum ⇒ `aura_mod_<mod>::Color`（非别名 import，经
    //       `importedEnumNs` 查导出表）或 `declModule::Color`（别名 import，Sema 已填）。
    //   🔴 为什么必须单源：改前 `mapSemType` 的 Enum 分支与 `StmtMatch` 的 tag 比较**各自**
    //      用 `declModule` 拼前缀，而 `declModule` 只在**别名** import 时被
    //      `qualifyRecordTypes` 填（SemAnalyzer.cpp:92，非别名时整体提前返回）
    //      ⇒ 非别名 import 的枚举在两处都退化成裸 `Color`：
    //        `_match_val._tag == Color::_Tag::Red` (bug-168)
    //        `aura_rt::CallableObj<GcString*, Color>` (bug-169)
    //   ⚠️ 命名带 `Shell`：`StmtMatch` 里有个局部变量就叫 `enumCppName`，同名成员函数会被
    //      局部变量遮蔽（C++ 名字查找）⇒ 调用点全错。
    [[nodiscard]] std::string enumCppShellName(const EnumSemType& en) const;

    // bug-168 辅助：跨模块 enum 的 C++ 命名空间名（`aura_mod_<mod>`）；空串 = 本模块 enum。
    //   形态与 `importedRecordNs` 逐条对齐（只把导出条目的类型判据从 RecordSemType 换成
    //   EnumSemType）。
    [[nodiscard]] std::string importedEnumNs(const std::string& enumName) const;

    // bug-153：record 的成员是不是**方法**（而非字段）—— 方法值物化（kind3 `__mv_N`）的
    //   唯一判据，`genMemberAccess` / `genFnRefCallableObjValue` / `genErasedInitValue`
    //   三处共用（历史上三处各写一份 `recordMethods_` 查表，修一处漏两处）。
    //   ① 本模块声明的方法（`recordMethods_`，键 = `MethodDecl::receiverType`）⇒ true，
    //      **与改动前逐字等价**（含「字段与方法同名」的既有优先序）；
    //   ② 否则看字段表：同名成员是字段 ⇒ false（函数类型字段不包装）；
    //   ③ 都不是 ⇒ true：Sema 已推断出 `FuncSemType` 且 record 分支只在
    //      `findRecordMethod` 命中时返回函数类型 ⇒ 只能是**跨模块方法**
    //      （`importedMethods_` 的方法，CodeGen 侧没有本模块那样的方法名集合）。
    [[nodiscard]] bool isRecordMethodValue(const RecordSemType& rec, const std::string& member) const;

    // bug-147 遗留（接口类型名·L3）：`cppType` 是否为某个 import 的**接口值视图** C++ 名
    //   （形态 `aura_mod_<mod>::<Iface>`，`importedTypeCppName` 对接口不补 `*`）。
    //   ⚠️ 判据必须查导出表的 SemType 种类（InterfaceSemType），不能只比名字 ——
    //      导出表里还有 record（带 `*` 到不了这里）/ enum / 类型别名，误判会让
    //      `genLetStmt` 对 enum 值走 record→view 物化（gcConstruct 坏 C++）。
    //   实现放 CodeGen.cpp：只有那里持有 `ModuleExports` 完整定义。
    [[nodiscard]] bool isImportedIfaceViewTypeName(const std::string& cppType) const;

    // bug-145：把各 import 的显式 impl（`exports->impls`）合入
    //   `interfaceImplementations_`，键归一为**导入侧 SemType 的 canonicalName**
    //   （= Sema `importExports` 的 `alias + "::" + key`，SemAnalyzer.cpp:308-312）——
    //   否则合入了也查不到（`str(p)` 仍退化）。
    void collectImportedImpls();
    // bug-210（批 G）：跨模块 impl 方法直调的分派数据（依赖模块声明 impl 时适用）。
    //   与 `recordMethodIface_` **分开存**（后者语义 =「本模块声明了 impl 方法体」，
    //   ifaceAdapterCppName / genRecordToViewIIFE / 适配器生成守卫都靠它判「适配器在本模块」）。
    //   键归一与 interfaceImplementations_ 同构：`alias::recordKey` / 裸 `recordKey`。
    //   值 = 方法名 → 接口名（依赖模块 implInterface 原文；依赖模块自己的接口是裸名）。
    std::map<std::string, std::map<std::string, std::string>> importedImplMethodIface_;
    // bug-210：跨模块 impl 方法在**依赖模块适配器**里确实声明过 `Impl` 的键（`recKey + "." + method`）。
    //   判据与模块 A 的适配器生成同源（ifaceMethodHasAdapterImpl）；不并进 adapterImplDeclared_
    //   以免污染本模块的「适配器声明」查询面。
    std::set<std::string> importedImplAdapters_;
    // bug-210：收集导入模块 impl 方法的直调分派数据（须在 allIfaces_ 装填之后调用：
    //   判据 ifaceMethodHasAdapterImpl 要读 allIfaces_）。
    void collectImportedImplAdapters();
    // bug-210：跨模块 impl 方法适配器的 C++ 全名（`<record 的模块 ns>::<Rec><Iface>`）。
    [[nodiscard]] std::string importedImplAdapterCppName(const std::string& recordKey,
                                                         const std::string& ifaceName) const;
    // bug-159：把导入模块导出表里的「函数接口形参表」（`ModuleExports::funcIfaceParams`）
    // 并入 `fnInterfaceParams_` —— 跨模块调用点据此把 record 实参装箱成接口视图。
    // 必须走导出表（跨模块信息只能经 ModuleExports）；本模块同名函数优先，不同步其它表。
    void collectImportedFnIfaceParams(const Program& program);
    // bug-160：把导入模块导出表里的「**方法**接口形参表」（`ModuleExports::methodIfaceParams`）
    // 并入 `methodInterfaceParams_`。键归一（别名前缀）只做在这里。
    void collectImportedMethodIfaceParams(const Program& program);

    // channel 类型变量名集合（用于 genMethodCall 的 co_await 判定和 genForStmt 展开）
    std::set<std::string> channelVarNames_;

    // record struct 的字段名集合（key = struct name），用于检测方法名与字段名冲突
    std::unordered_map<std::string, std::set<std::string>> structFieldNames_;

    // 函数名 → 其接口类型参数的位置（用于 genCallExpr 中自动包装闭包为 InterfaceFunc）
    // 第一层 map: 函数名 → pair(参数索引, 接口类型名)
    std::map<std::string, std::vector<std::pair<size_t, std::string>>> fnInterfaceParams_;

    // 函数名 → 其 FunctionType 参数的位置（用于 genCallExpr 中包装裸 lambda 为 std::function）
    std::map<std::string, std::vector<std::pair<size_t, std::string>>> fnCallbackParams_;

    // bug-07：方法键 "ReceiverType.methodName" → FunctionType 形参位置（idx, ftStr）。
    // 与 fnCallbackParams_ 同机制（record 方法由 genMethodDecl A 遍注册；构造函数已走
    // fnCallbackParams_[receiverType]）。仅模板方法 + 参数 FunctionType 含"非 receiver
    // 泛型名"（方法自身裸泛型 U，receiver 泛型区分信号：T ∈ receiverTypeArgs 不注册/
    // 不包装，t8 回归）才注册。供 genMethodCall 对闭包实参包装 std::function——U 无 Sema
    // 实例化点（receiver 代换只替换 receiverTypeArgs 的 T），只能靠 g++ 从其他实参推导。
    std::map<std::string, std::vector<std::pair<size_t, std::string>>> methodCallbackParams_;

    // G1：函数名 → 形参 C++ 类型名列表（长度 = 形参总数）。供 genCallExpr 判定
    // Optional/Union 形参并装箱（make_optional / make_variant）；与 fnInterfaceParams_
    // 同机制，在 genFunDecl A 遍注册（调用点可能先于定义生成）。构造函数形参表也
    // 注册于此（键 = 记录名，genCallExpr isCtor 分支的 calleeName = 记录名）。
    std::map<std::string, std::vector<std::string>> fnParamCppTypes_;

    // bug-18：记录名 → ctor 模板参数名列表（decl.receiverTypeArgs，声明顺序）。
    // 供 instantiateCtorParamCpp 替换形参 C++ 类型中的裸泛型名（如 Optional<T> 的 T）为
    // 调用点已知的 receiver 具体类型实参。与 fnParamCppTypes_ 同机制在 A 遍注册。
    std::map<std::string, std::vector<std::string>> ctorTemplateParams_;

    // G1：方法键 "ReceiverType.methodName" → 形参 C++ 类型名列表（与 methodDefaultArgs_
    // 键机制一致，含接口视图方法：接口名.methodName 由 genInterfaceDecl 注册）。
    // 供 genMethodCall 判定 Optional/Union 形参并装箱。
    std::map<std::string, std::vector<std::string>> methodParamCppTypes_;

    // G3：方法键 "ReceiverType.methodName" → 接口形参位置（idx, 接口名）。与
    // methodParamCppTypes_ 同键机制（record 方法由 genMethodDecl、接口方法由
    // genInterfaceDecl 注册）。供 genMethodCall 判定 record 实参直传接口视图形参时
    // 做 record→view 转换（gcConstruct 适配器 + ::view，对照 genCallExpr 的
    // fnInterfaceParams_）；视图变量实参透传不二次包装。
    std::map<std::string, std::vector<std::pair<size_t, std::string>>> methodInterfaceParams_;

    // 函数名 → 默认值表达式指针数组（长度 = 形参总数；nullptr = 无默认值）
    // 同模块函数调用点补默认实参（C5.1）；AST 指针来自本模块 Program，生命周期安全
    std::map<std::string, std::vector<const ASTNode*>> fnDefaultArgs_;

    // 函数名 → 形参类型表达式列表（长度 = 形参总数）。genFunDecl A 遍注册
    // （调用点可能先于定义生成）。供调用点补默认参数闭包时从已传实参推导函数
    // 模板泛型绑定（M3：useT(inc:<T>, v:T, ...) 调用 useT(5,10) → T=int32_t）。
    std::map<std::string, std::vector<const TypeExpr*>> fnParamTypeExprs_;

    // M3：调用点补默认参数闭包时，闭包参数/返回类型中引用的函数模板泛型名 → 调用点
    // 物化后的 C++ 具体类型（如 T → "int32_t"）。仅函数默认参数补全路径设置（方法
    // methodDefaultArgs_ 不设：P4-9 已靠 receiver 具体类型让模板 lambda 隐式转换），
    // 作用域为补全的 genExpr 调用（生成后恢复）。genFunExpr / mapType / mapGenericRef
    // 据其生成普通 lambda（[](int32_t x)->int32_t），避免模板 lambda 无法向具体
    // std::function<int(int)> 函数模板形参推导匹配（g++ no matching / couldn't deduce）。
    std::map<std::string, std::string> defaultArgMaterializedTypes_;

    // 方法键 "ReceiverType.methodName" / ctor 键 "ReceiverType" → 默认值表达式数组（C5.3）
    std::map<std::string, std::vector<const ASTNode*>> methodDefaultArgs_;

    CrossModuleDefaults crossDefaults_;

    // bug-06：跨模块函数形参 SemType 表（main.cpp 与 crossDefaults_ 同源构造，供
    // genMethodCall isNs 分支 FunctionType 形参 std::function 包装 + 默认参数闭包物化）
    CrossModuleParamSemTypes crossModuleParamSemTypes_;

    // let/const 声明中类型标注的显式模板参数（如 math.Pair<float, bool> → {"float", "bool"}）
    // genLetStmt 设置，genMethodCall 的 ns-ctor 路径消费后清空
    std::vector<std::string> expectedTemplateArgs_;

    // #1：当前显式 Optional<X> 初始化器的目标元素 C++ 名（空 = 非 Optional 目标）。
    // genOptionalTargetInit 设置/恢复，使条件表达式/传参等复合初始化器内嵌的
    // some() 感知目标元素（genCallExpr some() 分支消费）；嵌套 some() 时临时清空
    // 以保持 CTAD。绝不依赖 expectedTemplateArgs_（可能被非 Optional 泛型标注污染）。
    std::string optionalTargetElem_;

    // 错误类型泄漏兜底：error_type 到达 CodeGen 时只报一次干净错误
    // （Sema 应已拦截；此处防漏网之鱼变成 C++ 模板错误）
    bool reportedErrorType_ = false;

    // 错误列表
    DiagnosticEngine& diag_;
};

// 作用域屏蔽 guard：临时移出 GC 根**类型表**，析构时恢复
// （修复：类型表无作用域清理，与其他作用域同名 GC 根变量状态残留会导致同名标识符
//   被误判生成 .get()；用于 for 迭代变量、spawn 闭包参数等）
// feature-15 S9-C3：判据统一到 `gcRootTypes_` 后，本 guard 只持类型表（原名字集已删）。
struct IterVarGuard {
    std::unordered_map<std::string, std::string>& types;
    std::string name;
    bool hadType;
    std::string savedType;
    IterVarGuard(std::unordered_map<std::string, std::string>& t,
                 const std::string& n)
        : types(t), name(n), hadType(false) {
        auto it = t.find(n);
        if (it != t.end()) { savedType = it->second; t.erase(it); hadType = true; }
    }
    ~IterVarGuard() {
        if (hadType) types[name] = savedType;
    }
};

// ---- bug-184：C++ 名作用域的 RAII 守卫 ----
//   用于「函数层」（形参层）与其它需要独立命名层、但出口有多处 return 的场合。
//   与 genBlock 内的块层 push/pop 配对规则一致：C++ 真开了 `{}` 才可有新层。
struct CgNameScopeGuard {
    CodeGenerator& g;
    explicit CgNameScopeGuard(CodeGenerator& gen) : g(gen) { g.pushCgNameScope(); }
    ~CgNameScopeGuard() { g.popCgNameScope(); }
    CgNameScopeGuard(const CgNameScopeGuard&) = delete;
    CgNameScopeGuard& operator=(const CgNameScopeGuard&) = delete;
};

} // namespace Aura
