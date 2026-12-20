#pragma once
// ============================================================
// CgState.h — feature-24 批 9（S2，plan §6.3）：CodeGenerator 数据字段的六组状态
//
// 字段从 `CodeGenerator` 原样搬入（命名不变、只换宿主；注释随字段走、语义不改）：
//   CgOutputState  输出层（流 / 缩进 / 提升缓冲 / 闭包头缓冲）
//   CgModuleState  模块身份 / 配置 / 元数据 / 模块级派生事实
//   CgTypeState    类型 / 接口 / 实现 / 适配器关系与登记
//   CgSymbolState  符号 / 可调用值 / 默认参数 / 生成期派生集
//   CgFuncState    当前函数体 / 帧根 / 块级作用域 / 计数器
//   CgNameState    C++ 名作用域栈（bug-184；唯一归属）
//
// ⚠️ 不进 state 的例外（Lead 裁定 D3；批 10-B 终态）：
//   · `CgModuleEnv` 与 5 个子系统实例由 `CodeGenerator::Impl` 持有（CgImpl.h；不再作为
//     `CodeGenerator` 直接成员）；`xmod_` 在 `CgModuleState`（`C.mod.xmod_`）；
//   · `static constexpr uint32_t kSlotsPerModule` 为类级常量（非实例状态），留 `CodeGenerator`
//     门面（`StmtControl.cpp` 引用）；
//   · plan §6.3 列出的 `fnCtx`/`view`/`self` 在当前代码不存在（`FunctionGenContext` 是
//     各入口的局部量「终态 A」；ModuleView 在 CgModuleEnv/CodeGen 局部构造），不新增。
// ============================================================
#include "CgTypes.h"

#include <cstdint>
#include <map>
#include <memory>
#include <ostream>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aura {

namespace meta { class CrossModuleContext; }

struct SemType;
struct EnumSemType;
struct RecordType;
struct InterfaceDecl;
struct WhereClause;

// ============================================================
// CgOutputState —— 输出层
// ============================================================
struct CgOutputState {
    int indentLevel_ = 0;

    // 当前正在输出的两个流（generate 调用期间有效）
    std::ostream* headerStream_ = nullptr;
    std::ostream* implStream_   = nullptr;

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

    // #31：genGcRootedArgs 的 outer 前缀语句待落盘缓冲（协程调用/co_await 实参需
    // 提升到 IIFE 外的声明，如 auto _aX_Y = (实参);）。genGcRootedArgs 返回纯表达式
    //（单表达式），多语句前缀在此缓冲；writeLine 与语句边界输出点先 flush 再写语句，
    // 使 outer 变量声明先于其引用（消除 let/return 拼多语句进表达式的坏 C++）。
    std::string hoistPrefixPending_;
};

// ============================================================
// CgModuleState —— 模块身份 / 配置 / 元数据 / 模块级派生事实
// ============================================================
struct CgModuleState {
    // feature-18 P2：当前编译单元的**真实源文件路径**，供 `Error.file` 使用。
    // 由 generate() 的 sourcePath 参数赋值（**不是** moduleName 派生 —— 见 §0.3-4 / GLM M1）；
    // genThrowStmt 以 intern_string 落地（同一字面量 intern 命中 ⇒ 零分配；intern 串注册为
    // 全局根 ⇒ 无需二次根化）。
    std::string sourceFile_;
    // 🔴 O5 顺带：`nsName_`（B12/V2：nsName 只是 generate() 的入参、不进生成器体内 ⇒ 需缓存一份）
    std::string nsName_;      // generate() 入口赋值，与 sourceFile_ 同处

    // 🔴 O5 修订：`config` 是**逐字段拷贝**的，CodeGenerator **不保存** CodeGenConfig 整体
    //   ⇒ `config_.metaMode` 这样的写法**编不过**；必须落成单值成员。
    //   feature-24 批 5 起 `ioSync_` **不再**从 config 拷贝（改为函数级 `IoSyncScope`，按
    //   summary 的 `CallableFact::ioSync` 设置）；`CodeGenConfig::ioSync` 字段已删除。
    CodeGenConfig::MetaMode metaMode_ = CodeGenConfig::MetaMode::Inline;

    // 🔵 feature-21 Phase 5（P5-6，change.md §10 / M13）：**运行期注解表 gate**（显式成员）
    //   —— 传递链 = `main` → `CodeGenConfig::reflectUsed` → 本成员（`generate()` 入口逐字段拷贝，
    //   与 `ioSync_`/`metaMode_` 同款；CodeGenerator **不保存 Config 整体**）→
    //   `MetaEmit::renderTables(merger, reflectUsed_)`。
    //   用途：① 门控 `#type` 合成记录（§8.5，仅 reflectUsed 时收集）；
    //        ② 门控注解表发射（§8.4，零成本：false ⇒ 产物无 `kAnnotTable`）。
    bool reflectUsed_ = false;

    // feature-24 批 5：函数级 io 同步（`#Io{ sync = true }` → CallableFact::ioSync）。
    //   generate 入口置 false；genFunDecl/genMethodDecl 按声明 fact RAII 设置/恢复；
    //   spawn/sync thread 临时置 true 的既有语义不变。不再来自 CodeGenConfig。
    bool ioSync_ = false;

    // ---- feature-15 S6：帧级根表（逐字段拷贝自 CodeGenConfig，同 ioSync_ 模式）----
    // feature-15 S9-C7：组位掩码与逐组判定函数都已删除（旧轨没有了，只剩一条路）。
    //   `frameRoots_` 保留：恒 true，仍参与 emitRootFrame 的门控读值。
    bool frameRoots_ = true;    // 恒 true（S9-C7 起旧轨已删）

    // ---- feature-18 P3：符号元数据（§3.4c）----
    // 本模块的元数据收集器（**per-module 本地实例**，由 main 在构造时代入；
    //   🔴 O1：不再有「共享 collector + setCurrentModule」形态 —— 线程私有，收集期零共享）
    MetadataSink metaCollector_ = NullMetadata;   // per-module 本地收集目标（线程私有）

    // feature-24 批 10-A（D3）：跨模块元数据上下文（原 CodeGenerator::xmod_ 迁入；
    //   generate() 入口赋 opts.xmod，CgModuleEnv::initFromSummary 读 C.mod.xmod_）。
    const meta::CrossModuleContext* xmod_ = nullptr;

    // ---- 本单元的 import 表（generate() 入口缓存）----
    //   feature-24 批 4：import 项不再携带旧导出表指针；跨模块符号事实从
    //   `xmod_`/`ModuleView` 查询（见 CgModuleEnv 与导入辅助）。
    std::vector<CodeGenImport> imports_;
    // 导入的命名空间名集合（路径名 + 别名，用于 genMethodCall 判断是否用 ::）
    std::set<std::string> importNsNames_;

    // feature-06（阶段 B）：本编译单元声明的具名函数 C++ 名集合（A 遍预收集）。
    // genCallExpr 区分「具名函数直呼」与「函数值变量调用（CallableObj invoke）」
    // ——直呼快路径零改动，函数值调用才生成 __invoke 接线（B3a）。
    std::set<std::string> declaredFunNames_;

    // ---- feature-21 P8（2.9 / P0-8）：Any 装箱点 → kContainerTypeTable 的生产链 ----
    // 所有「被装箱进 Any」的 inner 类型（去重键 = anyTypeNameOf）。
    // 🔴 所有权（P2-1）：只允许登记「由 AST / AnySemType::inner 长期持有」的 SemType；
    //   若某装箱点的 inner 只存在于临时对象（resolveType/applyGenericMap 的 unique_ptr），
    //   必须先 push 到 anyPackingOwned_ 保活，再存裸指针。当前实现只登记这两类长期对象。
    std::vector<const SemType*> anyPackingSites_;
    std::vector<std::unique_ptr<SemType>> anyPackingOwned_;
};

// ============================================================
// CgTypeState —— 类型 / 接口 / 实现 / 适配器关系与登记
// ============================================================
struct CgTypeState {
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
    // feature-24 批 6（D2）：旧 `interfaceImplementations_` / `recordMethods_` /
    //   `recordMethodIface_` / `adapterImplDeclared_` 已删除 —— 查询改走 `env_` 的精确
    //   等价派生查询（`implEntries` / `hasLocalRecordMethod` / `localRecordHasImpl` /
    //   `adapterImplDeclaredFor`）。
    // 已生成适配器组合名缓存（record 名 + 接口名）
    std::set<std::string> ifaceAdapterCache_;
    // ============================================================
    // A2（bug 5.1，2026-12-14）：适配器引用 trait 的两条状态
    // ------------------------------------------------------------
    // adapterRefIfaceEmitted_：本 TU **实际发射过** `<I>AdapterRef` 主模板的接口**身份键**
    //   （bug-220：`C.env->ifaceIdentityKey(拼写)`，`id:<modulePath>\x1f<name>`；不再用裸接口名）。
    //   调用点（`genMethodCall`）的**回退门槛**：不在表中 ⇒ 该接口在本 TU 没有 trait
    //   声明（例如跨模块 impl 由别的模块生成）⇒ 仍按既有成员调用发射，绝不产出
    //   未声明的标识符（宁可维持既有失败形态，也不能把链接错误提前成编译错误）。
    // adapterRefNeededIfaces_：**按需发射**的接口集合（身份键 → 裸接口名）——
    //   程序里被「泛型 where 的 Impl 界」引用的接口。
    //   为什么必须按需：trait 文本追加在**每个**适配器后面，若无条件发射则所有含适配器的
    //   既有产物都会多出这几行 ⇒ 产物 md5 全漂移（违反本轮红线 6「pass=17/fail=5」）。
    //   填充点 = `generate()` 第三遍 A 之前（早于适配器生成），来源 = 各 FunDecl/MethodDecl
    //   的 `Decl::where`；`emitIfaceAdapterRefTrait` 与 `collectAdapterRefNeeded` 同源消费。
    //   `Self impl I` 也收：方法 where 的 Self 界同样由该 record 的适配器承载。
    //   bug-220：键 = 接口身份（`a.Shape` 与 `b.Shape` 互不吞并；本地 `Shape` 与
    //   `lib.Shape` 同理），值 = 裸接口名（`adapterRefTraitName` 判「同裸名多身份」冲突用）。
    std::set<std::string> adapterRefIfaceEmitted_;
    std::map<std::string, std::string> adapterRefNeededIfaces_;
    // 泛型接口适配器上下文的"接口泛型形参名 → 具体 C++ 类型"映射（tmap，如 T → "Point*"）。
    // 仅 genIfaceAdapter 期间非空（构造后设置、退出前恢复）；非空时 mapType / mapGenericRef
    // 对泛型形参名做代换——含容器/复合类型内嵌 T（Optional<T> / [T] / Iterator<T> /
    // Transform<T> / Box2<T> 等 NamedType.typeArgs / ListType / FunctionType / UnionType
    // 子树），对应 Sema 侧 substitute 在 TypeExpr 层的递归实现
    std::map<std::string, std::string> ifaceTypeMap_;

    // feature-12 批次 3 · 5.1b：用户接口 + 内置接口的全集（第二遍协程判定/调用点
    // 反查共用；genIfaceAdapter / ifaceMethodHasAdapterImpl 消费）。
    std::vector<const InterfaceDecl*> allIfaces_;

    // 待嵌入 struct 的方法声明（genRecordStruct 消费）
    std::vector<PendingMethod> pendingMethods_;

    // 类型别名的模板参数表（type Name<T,...> = ... 或内部含泛型引用的类型别名）
    std::unordered_map<std::string, std::vector<std::string>> typeAliasTemplateParams_;

    // record struct 的字段名集合（key = struct name），用于检测方法名与字段名冲突
    std::unordered_map<std::string, std::set<std::string>> structFieldNames_;
};

// ============================================================
// CgSymbolState —— 符号 / 可调用值 / 默认参数 / 生成期派生集
// ============================================================
struct CgSymbolState {
    // let 绑定的协程闭包名
    std::set<std::string> coroClosureNames_;

    // feature-12 批次 1（方案 F）：F 形态闭包变量名（StmtLet 登记；ExprCall genCallExpr
    //   据此发射 f.get()->operator()(args)——F 对象无 invoke 槽，
    //   绝不可落 isFunValueCall 的 f.get()->invoke(...) 形态）。
    std::set<std::string> uClosureVars_;
    // feature-12 批次 1（方案 F，C′）：F 家族闭包 let 变量名集合（Sema 判据登记）——
    //   供 genLetStmt 类型推导「第 6 路」识别（与 uClosureVars_ 同源、同一判据登记；
    //   保留独立集合是为了让类型推导分支与调用形态分支的判据演进解耦）。
    std::set<std::string> gcULetVarNames_;
    // feature-12 批次 1（方案 F，C′）：本次 genLetStmt 中需要「decltype 定型根化」的
    //   F 闭包变量名（用 auto <name>_raw = init; GcRootHandle<decltype(<name>_raw)>
    //   生成——**不依赖任何跨函数类型串**，彻底消除顺序依赖）。
    std::set<std::string> gcULetDecltypeVars_;

    // F 对象的捕获槽名 → 实例化 C++ 类型。F 闭包体生成期由 genGcUClosure 填充，
    //   供嵌套调用点判定「捕获的函数值是否为 F 对象」而发射
    //   __c_h.get()->cap_x->operator()(args)（而非 invoke）。
    std::map<std::string, std::string> currentClosureSlotTypes_;
    // feature-24 批 6（D2）：旧 `coroutineFunctions_` / `fnThrows_` 表已删除 ——
    //   协程事实走 `env_.isCoroutineFn/Method`；可抛性走 `env_.localFuncThrows` /
    //   `env_.localMethodThrows`（仅本模块条目；miss 由调用方按「可抛」保守处理）。
    // feature-07 Step 4（B1/B2）：CallableObj 新路径协程闭包信号。
    //   closureTaskVars_：task 形态闭包变量名（needAwait 信号源，ExprCall L467-471）
    std::set<std::string> closureTaskVars_;

    // 当前闭包体内 self 的替代生成名（非空 = 捕获 GcRootHandle 形态，如 "_this_root"）。
    // genIdentifier 命中 ctx().receiverName 时返回 "<此名>.get()" 而非 "this"；
    // 仅在闭包体生成期间置位，退出恢复（嵌套闭包各自独立）。
    std::string currentClosureThisHandle_;

    // feature-06（阶段 B）：CallableObj 闭包体内捕获名映射（Aura 变量名 → 槽位
    // 访问串 "__c->cap_x"）。genFunExprCallableObj 生成闭包体期间置位/恢复；
    // genIdentifier 命中时返回槽位串（嵌套闭包内层覆盖外层同名——词法捕获语义）。
    std::map<std::string, std::string> currentClosureCaptures_;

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

    // bug-223：record 变量名（safeName）→ record 拼写（C++ 类名去 `*`，如 "Sq" /
    //   "aura_mod_x::Sq"）——供 spawn 同名自动绑定「接口视图形参 + 外层 record」调用
    //   genRecordToViewIIFE 时反查 record 名。只补 gcRootTypes_ 值为
    //   `decltype(<name>_raw)` 的形态（函数/方法 record 形参：类型表不存具体类型串）；
    //   其余形态（let record、spawn 堆形参等）直接从 gcRootTypes_ 的 C++ 类型串推导，
    //   不依赖本表。函数级隔离：clearVarTrackingState() 清空（与 gcRootTypes_ 同域）。
    std::unordered_map<std::string, std::string> recordVarSpellings_;

    // channel 类型变量名集合（用于 genMethodCall 的 co_await 判定和 genForStmt 展开）
    std::set<std::string> channelVarNames_;

    // 函数名 → 其 FunctionType 参数的位置（用于 genCallExpr 中包装裸 lambda 为 std::function）
    std::map<std::string, std::vector<std::pair<size_t, std::string>>> fnCallbackParams_;

    // bug-07：方法键 "ReceiverType.methodName" → FunctionType 形参位置（idx, ftStr）。
    // 与 fnCallbackParams_ 同机制（record 方法由 genMethodDecl A 遍注册；构造函数已走
    // fnCallbackParams_[receiverType]）。仅模板方法 + 参数 FunctionType 含"非 receiver
    // 泛型名"（方法自身裸泛型 U，receiver 泛型区分信号：T ∈ receiverTypeArgs 不注册/
    // 不包装，t8 回归）才注册。供 genMethodCall 对闭包实参包装 std::function——U 无 Sema
    // 实例化点（receiver 代换只替换 receiverTypeArgs 的 T），只能靠 g++ 从其他实参推导。
    std::map<std::string, std::vector<std::pair<size_t, std::string>>> methodCallbackParams_;

    // M3：调用点补默认参数闭包时，闭包参数/返回类型中引用的函数模板泛型名 → 调用点
    // 物化后的 C++ 具体类型（如 T → "int32_t"）。仅函数默认参数补全路径设置（方法
    // methodDefaultArgs_ 不设：P4-9 已靠 receiver 具体类型让模板 lambda 隐式转换），
    // 作用域为补全的 genExpr 调用（生成后恢复）。genFunExpr / mapType / mapGenericRef
    // 据其生成普通 lambda（[](int32_t x)->int32_t），避免模板 lambda 无法向具体
    // std::function<int(int)> 函数模板形参推导匹配（g++ no matching / couldn't deduce）。
    std::map<std::string, std::string> defaultArgMaterializedTypes_;
};

// ============================================================
// CgFuncState —— 当前函数体 / 帧根 / 块级作用域 / 计数器
// ============================================================
struct CgFuncState {
    // feature-24 批 6（D3）：旧 `fnInterfaceParams_` 表已删除 —— 接口形参位置统一走
    //   env_.funcIfaceParams / env_.methodIfaceParams（本地/导入/内置同一出口）。
    // ---- feature-18 P3 §3.9：throwSite 接线（裁定 ⑤ / 裁定 ⑧）----
    // 本模块内 throw 点自增序号（每 CG 一份 ⇒ 并行安全；**单调、不 restore**）
    uint32_t throwSiteLocalSeq_ = 0;
    // 本模块在 `orderedModules` 中的下标（单文件 = 0）；由 main 经 setThrowSiteModuleIdx 注入。
    // ⚠️ 见 CodeGen.h 的 setThrowSiteModuleIdx 注释：change.md 未给该值的载体，本批补 setter。
    uint32_t throwSiteModuleIdx_ = 0;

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
    // ============================================================
    std::vector<FutureBlockFrame> futureBlockStack_;
    // 当前 sync 块的 (乙1) 异常收集变量命名后缀（空 = 无 future 驱动的 sync 块）。
    // 嵌套 sync 用唯一后缀防变量遮蔽（change.md §3.5 铁律 3）。
    std::string u5ErrSuffix_;
    int u5ErrCounter_ = 0;
    // 进入本 sync 块前的外层后缀（块尾重抛后恢复，供嵌套块尾驱动正确寻址）。
    std::string savedU5Suffix_;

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

    // A2：`currentDeclWhere_` 的 RAII 进出（`genFunDecl` / `genMethodDecl` 函数体入口）。
    //   用 RAII 而**不是**手动 save/restore：两个入口都有多条早退路径（declarationsOnly /
    //   构造器分支 / enum 硬失败），漏恢复会让下一个函数的 where 约束串味。
    // currentDeclWhere_：**正在生成 body** 的声明（FunDecl / MethodDecl）的 `where` 子句。
    //   `Decl::where` 是声明节点的 AST 属性（`Stmt.h:415-417`），CodeGen 的表达式生成
    //   期间拿不到当前 Decl ⇒ 由 `genFunDecl` / `genMethodDecl` 进出时 save/restore 缓存
    //   （RAII，嵌套安全）。表达式闭包（lambda）体共享外层值 —— 与 `FunctionGenContext`
    //   的 tParams 同语义。
    const WhereClause* currentDeclWhere_ = nullptr;

    // feature-15 S3a-6：当前函数的模板参数列表已收编进 ctx().tParams
    //   （用于调用泛型构造函数时传递类型参数；入口在 DeclFun 的 fun/method/ctor 三处写入）。
    std::string currentLetName_;    // 当前 let 声明的变量名

    // ---- feature-15 S6：帧根状态 ----
    //   `frameRoots_` 已归 CgModuleState（恒 true，仍参与 emitRootFrame 的门控读值）。
    uint32_t nextBlockId_ = 0;      // 块级守卫变量命名序号（仅命名用）
    uint32_t currentFrameId_ = 0;   // 当前帧 id（= emitRootFrame 分配的序号）
    bool frameEmitted_ = false;     // 当前函数体是否已发 `_rf_<id>`（守卫前提）
    uint32_t nextFrameSeq_ = 0;     // 帧 id 分配序号（**单调递增，永不复原**）
    std::vector<uint32_t> frameIdStack_;         // 帧上下文栈（P0-2：闭包体生成前后保存/恢复）
    std::vector<uint8_t> frameEmittedStack_;     // 同上（emitted 标志）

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

    // #46：当前生成的 C++ 函数/闭包/spawn lambda 作用域是否有名为 io 的变量
    //（io 形参由 CodeGen 按形参名生成，函数/方法入口置位、退出复位；闭包体/spawn
    //  lambda 体按捕获/追加结果 save/restore）。供 spawn 需要 io 时兜底干净报错。
    bool ioInScope_ = false;

    // feature-06（阶段 B）：CallableObj 派生闭包类全局递增编号（__closure_N 命名）
    int closureCounter_ = 0;
    // feature-12 批次 1（方案 F）：__GcUClosure_N 全局递增编号（确定性：按生成顺序）
    int gcUClosureCounter_ = 0;
    // erased 包装的派生 struct / 适配器全局递增编号（__erased_N / __fnval_N / __mv_N / __ctorref_N）
    int erasedCounter_ = 0;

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

    // ---- feature-24 批 9（S2）：注释保留位 ----
    //   `currentDeclWhere_` 上方已收编；本组不再持有 `frameRoots_`/`ioSync_`（CgModuleState）。
};

// ============================================================
// CgNameState —— bug-184：C++ 名作用域栈（唯一归属）
//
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
// ============================================================
struct CgNameState {
    std::vector<std::unordered_map<std::string, std::string>> cgNameScopes_;
    // 冲突后缀计数（按 base 名）：保证 `x_1`、`x_2` 全局唯一前缀递增。
    // 只在真发生冲突时推进 ⇒ 不影响无冲突代码的产物。
    std::unordered_map<std::string, int> cgNameSeq_;
};

} // namespace Aura
