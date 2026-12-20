#pragma once
// ============================================================
// CgTypes.h — feature-24 批 4 / 批 9（S1）：CodeGen 纯数据类型
//
// 批 4：`MetadataSink`/`NullMetadata` 从 `CodeGen.h` 逐字搬迁（强类型语义不变；
//   调用点不得写 `nullptr` 代替 `NullMetadata`）。
// 批 9（S1，plan §6.1/§6.2/§6.3）：把 `CodeGenerator` 内/外的纯数据类型集中到此头：
//   PendingMethod / CompileUnit / CodeGenConfig / CodeGenImport / TypeMapEntry /
//   GenerateOptions，以及原嵌套类型 ClosureProps / ClosureExprResult / ReturnGenCtx /
//   FunctionGenContext / ClosureGenSpec / ClosureCaptureInfo / ClosureGenericInfo /
//   ErasedWrapSpec / ErasedCallArg / FutureBlockFrame。
//   只搬类型（字段/注释随类型走，语义不改）；成员函数仍留在 `CodeGenerator`。
// ============================================================
#include "MetaCollect.h"   // AnnotSerialized（CodeGenConfig::annotations 需要完整类型；无回环）

#include <map>
#include <set>
#include <string>
#include <vector>

namespace Aura {

// feature-18 P3：元数据收集器（per-module 本地实例；完整定义见 MetaCollect.h）
class MetaCollector;

// P4/P3b：SemType 层级前向声明（ReturnGenCtx / ErasedWrapSpec / ErasedCallArg 用）
struct SemType;
struct FuncSemType;
struct FunExpr;

namespace meta { class CrossModuleContext; }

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
// CodeGenConfig — 编译器配置
// feature-24 批 5：旧 `ioSync` 模块级开关已删除 —— io 同步改由函数级
//   `#Io{ sync = true }` 元数据事实（CallableFact::ioSync）驱动，生成时按声明设置
//   CodeGenerator::ioSync_（不再从配置读取）。
// ============================================================
struct CodeGenConfig {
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
    // feature-24 批 4：不再携带 `ModuleExports*`（CodeGen 改从 ModuleSummary/ModuleView
    //   取数，见 GenerateOptions::xmod / CgModuleEnv）。上方 path/alias/modName/isBuiltin/
    //   nsName/artifactKey 字段不变。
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
//   不接管 ioInScope_（各入口已按形参名条件管理）与 ioSync_（批 5 起为函数级，
//   由各函数入口的 IoSyncScope 按 summary fact 管理）。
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

// 「=== 1. 捕获分析」段结果（IdRefCollector + DeclaredCollector 收集）。
struct ClosureCaptureInfo {
    std::vector<std::string> captures;   // 需捕获的自由变量名（按 allRefs 集合序）
    bool needsThisCapture = false;       // receiver（self）被引用 → 显式捕获 this
};

// 「=== 2. 泛型分析」段结果（plan12 统一方案）。
struct ClosureGenericInfo {
    std::set<std::string> genericParams;              // 闭包自身模板参数
    std::set<std::string> returnOnlyGenerics;         // 仅出现在返回类型（不可从参数推导）
    std::vector<size_t> callableParamIndices;         // FunctionType 形参下标
    std::vector<std::string> callableResultGenerics;  // 各 FunctionType 返回的泛型名（逗号分隔）
};

// ============================================================
// feature-06（阶段 C）：裸 Callable（CallableErased）值包装与调用
// ============================================================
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

// erased/union 调用（c(1)）：实参载荷（文本 + C++ 类型 + Sema 推断 SemType）。
// 🔴 feature-20 批 8（bug-108）：载荷携带 `sem`（可空）——装/拆箱的「值 / 指针」判据
//    必须走 `isEnumValueSemType(sem)`（与批 3 enum 值语义同源），不得只看 C++ 名
//    （enum 壳名无 `*`，旧字符串判据把它当堆指针 ⇒ `static_cast<GcObject*>(Color::Red)`）。
struct ErasedCallArg {
    std::string text;               // 实参 C++ 表达式
    std::string cppType;            // 实参 C++ 类型（mapSemType 产物；空 = 不可得）
    const SemType* sem = nullptr;   // Sema 推断的实参类型（判据同源输入；可空）
};

// 每层帧 = {本块声明过的 future 名, 本块是否真的开了 C++ `{}`}。
// 只有 opensScope=true 的帧才在块尾生成驱动；否则名字**并入外层帧**
// （裸块在 genStmt 里直接展开、不生成 `{}`，其声明提升到外层作用域，
//   驱动必须压到外层块尾 —— 见 change.md §3.5 铁律 2）。
struct FutureBlockFrame {
    std::vector<std::string> names;
    bool opensScope = false;
};

// ============================================================
// GenerateOptions — feature-24 批 4（plan §5.4 / change.md §批 4）
//
// `selfPath` 是保留字段：CodeGen 构造 ModuleView 时用的 self 路径（空则回落 sourcePath）；
//   测试驱动（test/framework/module_graph.h 的 generateSingleFileInXmod 等）把 self 键与
//   sourcePath 分开传，故保留。
// ============================================================
struct GenerateOptions {
    std::string moduleName = "main";
    std::vector<CodeGenImport> imports;   // 导入项（feature-24 批 4 起不含旧导出表指针）
    std::string nsName;
    CodeGenConfig config;
    std::string sourcePath;               // 旧 generate 的 sourcePath（Error.file 真实来源）
    MetadataSink metaCollector = NullMetadata;
    const meta::CrossModuleContext* xmod = nullptr;   // 元数据上下文（必填）
    // ---- 保留字段：xmod self 键（空 ⇒ 回落 sourcePath；测试驱动显式传）----
    std::string selfPath;
};

} // namespace Aura
