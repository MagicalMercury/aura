// src/CodeGen/MetaCollect.h —— feature-18 P3
#pragma once
#include <cstdint>
#include <set>
#include <string>
#include <utility>   // feature-21 P5-6：MountedAnnot / AnnotSerialized 的 std::pair
#include <vector>
#include <unordered_map>

namespace Aura {

struct Decl;            // 前向（AST/Stmt.h）
struct SemType;         // 前向（SemType.h 定义为 struct；A5：避免 mismatched-tags）
namespace ct { class MountTable; }   // feature-21 P5-6：serializeMounts 入参（完整定义在 MountTable.h）
namespace meta { class CrossModuleContext; }   // feature-24 批 7（D5）：finalize 的 typeId 来源

// ============================================================
// feature-21 Phase 5（P5-6，change.md §8.2）：**一条已挂载的注解**
//
// 来源：`#Anno{ field = value }` 前缀（`EvalPass` B 阶段 → `MountRecord`）经
//   `serializeMounts` 序列化、再由 `MetaCollector::collectAnnotations` 配对到本模块的
//   符号/类型记录上。
// 形态：`annotator` = `#type` 名（已去掉 `\x1fmeta.` 前缀）；`fields` = 键 → **原值文本**
//   （字符串不在收集期转义，由 `MetaEmit` 的 `lit()` 统一转义一次，见 §8.3 的 `literalText`）。
// ============================================================
struct MountedAnnot {
    std::string annotator;
    std::vector<std::pair<std::string, std::string>> fields;   // 键 → 原值文本
};

// ============================================================
// feature-21 P8（B1）：符号子表的收集记录（**不含 C++ 语法**）
// ============================================================
struct ParamRec { std::string name; std::string typeName; bool isGc = false; bool hasDefault = false; };
struct FieldRec { std::string name; std::string typeName; bool isGcPointer = false; };

// ============================================================
// feature-21 P8（D3 / design §5.1）：**一条 enum 变体记录**（阶段 3）
//
// 渲染面 = `runtime/meta.h` 的 `VariantInfo`（七字段）；本记录多一个 `getterNs`
//   （getter 所在 C++ 命名空间：单文件 = 空串、多文件 = `aura_mod_<stem>`），
//   与 `MetaSymbolRec::nsName` 同源，供 `MetaEmit` 拼 `&<ns>::<Shell>::_valgetter_<V>`。
// ⚠️ 收集条件（F34）：只遍历 `registeredTypes_` ⇒ **导入 enum 不产行**（行由声明模块产，F33/D6）。
// ============================================================
struct EnumVariantRec {
    std::string enumName;      // 枚举 Aura 裸名
    std::string name;          // 变体名
    uint32_t    tag = 0;
    uint32_t    valueKind = 0; // 0/1/2/3
    int64_t     scalar = 0;
    std::string getterName;    // 仅指针类非空（"_valgetter_<Variant>"，与 DeclEnum 同源）
    std::string getterNs;      // getter 所在 C++ 命名空间
    std::string valueTypeName; // 绑定类型 Aura 名
};

// 一条「收集记录」：编译期中间形态（**不含 C++ 语法，纯数据**）
struct MetaSymbolRec {
    std::string name;        // Aura 限定名（裁定 ②）
    std::string file;        // 真实源文件路径
    uint32_t    defLine = 0;
    uint8_t     kind = 0;    // 0=Fn 1=Method 2=Ctor 3=BuiltinFn（对齐 meta::SymbolKind）
    uint32_t    flags = 0;   // 🔴 O14 修订：**`meta::SymbolFlags` 是本档在 `runtime/meta.h` 新定义的枚举**
                             //   （**不是**既有符号；`MetaSymbolRec` 与枚举同头，归属无歧义）
    std::string ownerName;   // 方法所属类型的 Aura 名（函数为空）
    std::string nsName;      // 该符号所在的 C++ 命名空间（用于 extern 限定名；裁定见 §3.3）
    // ---- 🔴 N2/N3 修订（GLM 二审，2026-10-01）：以下三字段是「thunk 名单源化」的落点 ----
    std::string moduleKey;        // 所属模块（拓扑序稳定键 = path）—— **per-module 分组的键**
    uint32_t    seqInModule = 0;  // 模块内序号（`collectSymbol` 时由 **per-module 计数器**当场分配）
    std::string thunkName;        // "_aura_mat_" + nsStem + "_" + seqInModule —— **collectSymbol 时一次定型**，
                                  // 此后 thunk 定义侧与 emit 侧**只读**（**不再有 finalizeThunkNames 第二步**）
    uint32_t    index = 0xFFFFFFFFu;   // **全局索引** —— 仅由 `MetaMerger::finalize()`（主线程汇总段）写；⚠️ **仅用于表序**，
                                       // **不参与 thunk 命名**（记录未分配时 = kUnassigned）
    bool        isFrame = false;   // 是否进帧表（P4 用：函数/方法 = true）
    // ---- feature-21 Phase 5（P5-6，change.md §8.2）：本符号已挂载的注解（追加序）----
    //   仅在 `MetaCollector::collectAnnotations`（A 遍收集之后、`finalize()` 之前）追加。
    std::vector<MountedAnnot> annotations;
    // ---- feature-21 P8（B1）：符号子表数据（追加在既有字段之后）----
    std::string returnTypeName;        // 返回类型的 Aura 名（"" = void / 未知 ⇒ 渲染 nullptr）
    std::vector<ParamRec> params;      // 形参表（顺序 = 声明序）
};

// ============================================================
// 🔵 feature-18 P4b-1 B5：**匿名帧记录**（change.md 裁定⑧「两级帧区」）
//
// 背景（§3.1.2 缺口 C / §9-N4）：协程上下文 lambda（spawn 块 / spawn 调用 / sync-for /
// 闭包）**不在符号收集面**（`collectSymbol` 只挂 FunDecl/MethodDecl 钩子）⇒ **无
// `seqInModule`**。P4a 因此把整组移到 P4b（R1 修正）——**不得退回**。
//
// 方案（裁定⑧）：帧表分两级 ——
//   `[0, kSymbolCount)`        平行区（与符号表逐条平行，O12 的非帧项占位保留）
//   `[kSymbolCount, kFrameCount)` **匿名帧区**（本结构逐条渲染）
// ⇒ 匿名 lambda 的注入编号 = `kSymbolCount + kAnonFrameBase[moduleIdx] + seqInAnon`
//   （`runtime/meta.h` 的 `anonFrameIndexAt`；**不是** `symbolIndexAt`）。
// ⚠️ `kAnonFrameBase[]` 与 `kModuleBase[]` **同语义**（模块在**本区**内的起始下标、前缀和），
//    但**不同区** ⇒ 两张表、两个访问器（多模块下匿名帧也按 orderedModules 序连续排布）。
// ============================================================
struct MetaAnonFrameRec {
    std::string name;        // 可读帧名（渲染成 `FrameDesc.name`，如 `<spawn@12>`）
    std::string file;        // 真实源文件路径（与 Error.file / 符号表 file 同源）
    uint32_t    defLine = 0; // 语句/闭包定义行
};

struct MetaTypeRec {
    std::string name;        // Aura 类型名
    uint32_t    kind = 0;    // meta::TypeKindBits 位组合
    std::string nsName;      // _desc 所在命名空间
    // feature-24 批 7（D5）：所属模块身份键（= MetaCollector::moduleKey_ = 拓扑稳定键 path）；
    //   容器/泛型实例行留空（index=0）。MetaMerger::finalize 用它 + name 向 xmod 取统一个 typeId。
    std::string moduleKey;
    std::string descSymbol;  // 🔴 O11 修订：`_desc` 的 **C++ 限定名**，**基础投影阶段恒为空串**
                             // ⚠️ 实测 `_desc` 是**类静态成员**：
                             //   · `runtime/types.h:268` 的 `static const TypeDescriptor _desc;` 是 **Error 类自己的**（runtime 侧同型实例）
                             //   · **用户 record 的 `_desc` 在生成侧**：声明 `DeclGen.cpp:147`、定义 `TypeMap.cpp:661+`
                             //   🔴 O38 修订（终审）：原只引 `types.h:268`（那是 Error 的）⇒ 证据行须补生成侧两处
                             //    裸 `"Player_desc"` **不是**合法 C++ 符号名（须 `User::_desc`，且定义在别处）
                             //    ⇒ 原示例失实。本阶段（基础投影）**不解析**该列，预留字段、写空串。
    uint32_t    index = 0;   // 统一 typeId（feature-24 批 7 / D5：`finalize(xmod)` 取 xmod.typeId；
                             //   1 起连续，0 = 未知/容器行。**不再**是 kTypeTable 行号）
    // ---- feature-21 Phase 5（P5-6，change.md §8.2）：本类型已挂载的注解（追加序）----
    //   `#type` 合成记录（kind 带 bit10）与普通 `type` 记录**都**可能带注解（K2：不去重）。
    std::vector<MountedAnnot> annotations;
    // ---- feature-21 P8（B1/D10/D11）：类型子表数据与限定名 ----
    std::string auraQualifiedName;     // Aura 限定名 = 文件 stem + "." + 类型名（如 "a.Color"）
    std::vector<FieldRec> fields;      // 非泛型 record 才有内容（D10：泛型声明级恒空）
    bool isGeneric = false;            // true ⇒ 声明级 fields/methods/typeParams 全 0（D10）
    // ---- feature-21 P8（2.9）：容器/泛型实例行的渲染数据 ----
    std::string              cppName;      // 已代换的 C++ 名（如 "aura_mod_a::Pair<int32_t, aura_rt::GcString*>"）——offsetof 用
    std::vector<std::string> typeParams;   // 类型实参的 Aura 名（如 {"int","string"}）——渲染期 typeInfoRef
};

// ============================================================
// feature-21 Phase 5（P5-6，change.md §8.3）：**挂载的序列化形态**
//
// 定死落点：**本头**（与 `MountedAnnot` 同头；`CompileTime/MountTable.h` 不放 —— 它只持 `ct::Value`）。
// 生产：`serializeMounts(mounts, modulePath)`（`main` 调用，按模块路径裁剪）；
// 消费：`MetaCollector::collectAnnotations`（配对到本模块记录）。
// ⚠️ `fields` 存**原值文本**（`literalText` 的结果）—— 不在收集期转义，emit 时由 `lit()` 转义一次。
// ============================================================
struct AnnotSerialized {
    std::string modulePath;
    std::string declKind;      // "fun"/"method"/"type"/"interface"
    std::string ownerName;     // method 的所属类型名；其它空
    std::string declName;      // 限定名（MetaSymbolRec.name 的格式）
    std::string annotator;
    std::vector<std::pair<std::string, std::string>> fields;   // 原值文本
};

// ============================================================
// 🔴 O1 修订（三审：GLM 主线 X1 × 盲审 O1 **双盲收敛**，2026-10-01）
//
// **问题**：本仓多文件 CodeGen 是**真线程并行** —— `main.cpp:453-463` 在 `cgN>=2` 时对
// **每个模块**发 `std::async(std::launch::async, [&, mod]{ return runCgModule(mod); })`，
// 且 `cgTasks` 在 `:443-450` 是**跨层摊平**的（不止同层）。
// 而本仓既有设计原则明文写着「**任务线程零共享写，无锁**」（`main.cpp:277-281`：
// 「每模块独立 SemAnalyzer + 独立 DiagnosticEngine（任务线程零共享写，无锁）」；
// 「runSemaModule 返回 unique_ptr：moduleSemas 的 map 写入只在主线程进行（修复并行 data race）」）。
//
// **原设计之错**：全局共享一个 `MetaCollector` + `setCurrentModule` 上下文 ⇒
//   ① STL 容器（vector/unordered_map）并发写 = **UB**；
//   ② `setCurrentModule` 交错 ⇒ **记录归错模块**；
//   ③ `seqCounter_[key]++` 竞争丢更新 ⇒ 同模块 `seqInModule` 重号 ⇒ **thunk 重名**。
//   ⚠️ §3.2.1 原只论证了「per-module 计数器 ⇒ 并行下序号**逻辑**确定」——
//      那是**逻辑确定性，不是线程安全**（三审指出的认知盲区）。
//
// **修订**：拆成两个类 ——
//   ① `MetaCollector`：**per-module 本地实例**（在 `runCgModule` 内构造 ⇒ **线程私有，零共享，无需锁**）
//   ② `MetaMerger`：**主线程单线程**按 `orderedModules` 序合并（与既有 merge 范式完全同构）
// ============================================================
class MetaCollector {
public:
    // 🔴 O1：模块身份**随构造传入** —— 上下文随实例天然隔离 ⇒ **不再需要** setCurrentModule
    //   （单文件模式同样用它：`MetaCollector(opts.inputPath, Aura::ModuleManager::sanitizeId(moduleName))` ⇒ O7 一并消解）
    MetaCollector(std::string moduleKey, std::string nsStem, std::string headerStem = "")
        : moduleKey_(std::move(moduleKey)), nsStem_(std::move(nsStem)),
          headerStem_(std::move(headerStem)) {}

    // ---- 收集（**本模块内串行**调用 ⇒ 无锁安全）----
    // `thunkName` 在这里**一次定型**（N2 单源化）："_aura_mat_" + nsStem_ + "_" + seqSymbol_
    // 🔴 feature-18 P4a 批 1（A3）：返回值改为**本模块内的 seqInModule**（= 分配后写入 `rec.seqInModule`
    //   的同一个值）。依据 change.md §3.1.3（A-2 传法取 (c)）：「`collectSymbol` 返回分配值（一行改动），
    //   调用侧（A 遍钩子 `CodeGen.cpp:699/724`）存进 `CodeGenerator::frameSeqOf_`」。
    // ⚠️ 调用侧**必须**用本返回值填 `frameSeqOf_`，**不得**读调用方自己那份 `rec`（按值传入 ⇒
    //   调用方持有的是**另一份**：`seqInModule` 仍是默认 0，且 `name` 已被 `std::move` 掏空）。
    // 返回值 = 分配前的计数器值（与写入 rec.seqInModule 的值恒等）。
    uint32_t collectSymbol(MetaSymbolRec rec);   // ⚠️ **按值收**（内部补 moduleKey/seqInModule/thunkName）
    void collectType  (MetaTypeRec   rec);   // 🔴 O8：类型也走本模块计数（seqType_）
    // feature-21 P8（2.9）：容器/组合/泛型实例/匿名 record 的 TypeInfo 行
    //   （由 CodeGenerator::collectContainerTypes_ 在 generate() 末尾调用）
    void collectContainerType(MetaTypeRec rec);
    // feature-21 P8（阶段 3 / D3）：enum 变体记录（由 CodeGenerator 的 registeredTypes_ 循环调用；
    //   本模块线程私有 ⇒ 无锁）。与 `collectType` 同款：只追加、不重排。
    void collectEnumVariant(EnumVariantRec rec);

    // ---- feature-21 Phase 5（P5-6，change.md §8.3 / M8 / M14）：注解配对 ----
    // M8：**完整实现**（v4 只有声明）。配对键 = **本模块已入表的 name** —— `MetaTypeRec` 没有
    //     moduleKey 字段 ⇒ 不是 (moduleKey,kind,owner,name)；`serializeMounts` 已按 modulePath
    //     过滤 ⇒ 语义一致（M2 连带）。`moduleKey` 形参当前**不参与配对**（`(void)moduleKey`）。
    // M14：调用时机写死 —— 由 `CodeGenerator` 在 **A 遍符号/类型收集之后、`finalize()` 之前**调用
    //     （`CodeGen.cpp` 的 `generate()` 末尾；多文件同样在各模块 `generate()` 内、主线程
    //     `finalize()` 之前）。此刻 `index` 仍未分配（本函数**只追加 `annotations`**）。
    // 线程安全：只动本实例（per-module 线程私有）⇒ 仍无锁。
    void collectAnnotations(const std::string& moduleKey,
                            const std::vector<AnnotSerialized>& anns);

    // ---- 🔵 feature-18 P4b-1 B5：匿名帧收集（**本模块内串行**，线程私有 ⇒ 无锁）----
    //   返回值 = 本次分配的**本模块匿名帧序号**（`seqAnon_` 自增前的值），供注入侧生成
    //   `anonFrameIndexAt(moduleIdx, <seq>)` 的第二个实参（编译期常量）。
    //   ⚠️ 序号**单调不回退**（同 `seqSymbol_`：回退并复用 ⇒ 与本模块已发射的匿名帧重号）。
    uint32_t collectAnonFrame(MetaAnonFrameRec rec);

    // ============================================================
    // 🔴 O41-(g) 修订（批 3，必炸点修复）：**后置剪枝（prune）**
    //
    // **问题**：`materialize` 的 thunk 需要签名 `FuncSemType*`，而 Sema **不**把「形参 TypeExpr」
    //   的解析结果写回 `TypeExpr::inferredType`（全仓只有**返回类型**写回：
    //   `BodyChecker.cpp:144`/`:225`、`ExprInferMisc.cpp:313`）⇒ CodeGen 侧对**非** `int/float/bool`
    //   的形参类型**拿不到 SemType** ⇒ 该符号的 thunk 被**跳过**；但收集侧（A 遍 `genDecl`）
    //   **已经**把表项登记了（`materialize = &_aura_mat_x_y`）⇒ **表项指向不存在的符号** ⇒
    //   链接期 `undefined reference`（单文件同样炸，多文件一次性炸）。
    //
    // **裁定（主 Agent）**：**不做**「两处同一判定函数」（两侧输入可得性不同 ⇒ 必然再次分叉；
    //   本档已吃过 4 次同族亏：O2 / O24 / O40-(a) / O41-(a)）。改为**由实际产物驱动**：
    //   thunk 生成循环把**实际生成了的** thunk 名收进集合，循环之后调用本函数过滤 `symbols_`。
    //   ⇒ **不变量：`symbols_` 里每条记录的 `thunkName`，本 TU 内都有真实定义。**
    //   ⚠️ **feature-18 P4a 批 1（A1）之后本不变量已放宽**：`isFrame == true` 的记录**降级不删**
    //      （`thunkName` 置空 + 物化列渲染 `nullptr`）⇒ 现不变量 = 「有 `thunkName` ⇒ 本 TU 内有定义；
    //      无 `thunkName` ⇒ 表项渲染 `nullptr`」。见 `MetaCollect.cpp` 的 `pruneUnmaterialized` 注释与简报 A1b。
    //
    // ⚠️ **必须是本模块内、`finalize()` 之前**的调用（全局 index 尚未分配 ⇒ 不影响索引确定性）；
    //    本函数**只动本实例**（per-module 线程私有 —— 红线：不得引入跨模块共享）。
    // ============================================================
    void pruneUnmaterialized(const std::set<std::string>& emittedThunkNames);

    // ---- 本模块只读视图（随 CgResult 带回主线程）----
    const std::vector<MetaSymbolRec>& symbols() const { return symbols_; }
    const std::vector<MetaTypeRec>&   types()   const { return types_; }
    const std::vector<MetaAnonFrameRec>& anonFrames() const { return anonFrames_; }
    // feature-21 P8（阶段 3）：本模块的 enum 变体记录（模块内声明序 × 变体序）
    const std::vector<EnumVariantRec>& enumVariants() const { return enumVariants_; }
    const std::string& moduleKey() const { return moduleKey_; }
    const std::string& nsStem()    const { return nsStem_; }
    // feature-21 P8：模块头文件名 stem（External 模式 `#include "<stem>.aura.h"` 用）
    const std::string& headerStem() const { return headerStem_; }

private:
    std::string moduleKey_;   // 拓扑序稳定键（= `mod->sourcePath`）
    std::string nsStem_;      // `sanitizeId(stem)`（`ModuleManager.cpp:90-94`）⇒ 供 thunk 命名
    std::string headerStem_;  // 模块头文件名 stem（External 模式 include "<stem>.aura.h" 用）
    std::vector<MetaSymbolRec> symbols_;   // **本模块**记录（模块内声明序）
    std::vector<MetaTypeRec>   types_;
    std::vector<MetaTypeRec>   containerTypes_;   // feature-21 P8：容器行（模块内追加序）
    std::vector<EnumVariantRec> enumVariants_;   // feature-21 P8 阶段 3：enum 变体（声明序 × 变体序）
    std::vector<MetaAnonFrameRec> anonFrames_;   // 🔵 P4b-1 B5：本模块匿名帧（注入序）
    uint32_t seqSymbol_ = 0;  // per-module 计数器（**线程私有 ⇒ 无需原子/锁**）
    uint32_t seqType_   = 0;
    uint32_t seqAnon_   = 0;  // 🔵 P4b-1 B5：匿名帧 per-module 计数器（**只增不回退**）
    friend class MetaMerger;
};

// ============================================================
// MetaMerger —— 🔴 O1：**主线程单线程**使用的合并器（红线②「汇总段统一分配」的落点）
//   与既有 `runSemaModule → unique_ptr → 主线程落 map` 完全同构；**无需任何锁**。
//   ⚠️ 调用顺序即索引顺序：主线程按 `orderedModules`（层序 × 同层字典序）依次 addModule ⇒
//      **合并序天然就是全局 index 序**（无需二次排序、无 O4 的临时 index 问题）。
// ============================================================
class MetaMerger {
public:
    static constexpr uint32_t kUnassigned = 0xFFFFFFFFu;

    // 主线程**按 orderedModules 序**逐个调用（顺序确定 ⇒ 索引确定，红线②）
    void addModule(const MetaCollector& mc);

    // 合并完成后一次性写回全局 index / 建「限定名 → 行号」映射（单线程，无竞争）。
    // feature-24 批 7（D5）：`xmod` 非空时 `MetaTypeRec.index` = xmod.typeId（统一个 typeId）；
    //   `typeIndexOf_` 仍是「类型名 → kTypeTable **行号**」（MetaEmit 取址用，行号 ≠ typeId）。
    void finalize(const meta::CrossModuleContext* xmod = nullptr);

    // ---- 产物生成所需的只读视图（主线程）----
    const std::vector<MetaSymbolRec>& allSymbols() const { return symbols_; }
    const std::vector<MetaTypeRec>&   allTypes()   const { return types_; }
    // 🔵 feature-18 P4b-1 B5（裁定⑧「两级帧区」）：**全局匿名帧序**（= addModule 调用序）
    //   与**每模块在匿名帧区内的起始下标**（前缀和）。消费者：`MetaEmit::renderTables`
    //   渲染 `kFrameTable[]` 的 `[kSymbolCount, kFrameCount)` 尾段 + `kAnonFrameBase[]` /
    //   `kAnonFrameCount`。
    //   ⚠️ 与 `moduleBase()` 同款铁律：取值必须在 `addModule` 内**追加该模块的匿名帧之前**。
    const std::vector<MetaAnonFrameRec>& allAnonFrames() const { return anonFrames_; }
    const std::vector<uint32_t>&         anonBase()      const { return anonBase_; }
    // 🔴 feature-18 P4a 批 1（A4）：每模块在全局符号表中的**起始下标**（= 前缀和）。
    //   与 `addModule` 的调用序一一对应（第 i 项 = 模块 i 的首个符号的全局 index）。
    //   消费者：`MetaEmit::renderTables` 渲染 `kModuleBase[]` / `kModuleCount`。
    const std::vector<uint32_t>& moduleBase() const { return moduleBase_; }

    // ---- feature-21 P8（B1）：类型名 → kTypeTable **行号**（C++ 限定名 / Aura 裸名 / Aura 限定名）----
    //   ⚠️ feature-24 批 7（D5）：值是**行号**（MetaEmit 发 `&kTypeTable[row]` 用），**不是** typeId；
    //      `MetaTypeRec.index` 才是统一 typeId（= 运行期 TypeInfo.index / CT Type.id()）。
    const std::unordered_map<std::string, uint32_t>& typeIndex() const { return typeIndexOf_; }
    // 每模块 header stem（addModule 调用序；与 moduleBase_ 同序）
    const std::vector<std::string>& headerStems() const { return headerStems_; }
    // 符号形参段偏移（键 = `symbols_` 内记录的稳定地址；`finalize()` 末尾填充）
    const std::unordered_map<const MetaSymbolRec*, uint32_t>& paramBase() const { return paramBase_; }
    // 类型字段段偏移 / 方法段偏移（键 = `types_` 内记录的稳定地址）
    uint32_t fieldBaseOf(const MetaTypeRec* t) const {
        auto it = fieldBase_.find(t);
        return it == fieldBase_.end() ? 0u : it->second;
    }
    uint32_t methodBaseOf(const MetaTypeRec* t) const {
        auto it = methodBase_.find(t);
        return it == methodBase_.end() ? 0u : it->second;
    }
    bool hasMethods(const std::string& typeName) const {
        auto it = methodCountByName_.find(typeName);
        return it != methodCountByName_.end() && it->second > 0;
    }
    uint32_t methodCountOf(const std::string& typeName) const {
        auto it = methodCountByName_.find(typeName);
        return it == methodCountByName_.end() ? 0u : it->second;
    }
    // 容器/组合/泛型实例（阶段 2 才有内容；阶段 1 恒空）
    const std::unordered_map<std::string, uint32_t>& containerIndex() const { return containerIndex_; }
    const std::vector<MetaTypeRec>& allContainerTypes() const { return containerTypes_; }
    // feature-21 P8（阶段 3 / D3/D6）：**全局** enum 变体记录（= addModule 调用序 × 模块内序）
    const std::vector<EnumVariantRec>& allEnumVariants() const { return enumVariants_; }
    // 容器行字段在 kFieldTable 内的段偏移（types_ 的字段段之后连续排布）
    uint32_t containerFieldBaseOf(const MetaTypeRec* t) const {
        auto it = containerFieldBase_.find(t);
        return it == containerFieldBase_.end() ? 0u : it->second;
    }
    // 🔴 O36 修订（终审直核）：以下三个接口 + 私有 `moduleKeys_`/`moduleIdx_` map **本档流程零消费者** ⇒ **删除**。
    //   ⚠️ 原注释声称「moduleRecords 供 emitMetaImpl 按模块列清单」—— **不成立**：
    //      emit 侧用 `allSymbols()` 逐条取 `nsName` + `thunkName` 即可渲染（同 nsName 的连续块天然成组，
    //      且**不需要**预先分好组）；引入 moduleRecords 反而多一套索引要维护。
    //   ⚠️ 裁定：**删除**（**不是**「P4/P5 预留」—— AGENTS.md 禁止无依据的死代码；P4 真要用时再加）。
    //      保留的消费者只有：收集侧 `MetaCollector::symbols()/types()`、emit 侧 `allSymbols()/allTypes()`。

private:
    std::vector<MetaSymbolRec> symbols_;                       // **全局序**（= addModule 调用序）
    std::vector<MetaTypeRec>   types_;                         // （🔴 O36：`moduleKeys_` / `moduleIdx_` 已删 —— 零消费者）
    // 🔴 feature-18 P4a 批 1（A4）：每模块起始下标表（与 `symbols_` 同序）。
    //   ⚠️ 取值必须在 `addModule` 内 **追加该模块记录之前** 取 `symbols_.size()`
    //      —— **绝不能**用 `nextSymbolIndex_`（它只在 `finalize()` 里被写，`addModule` 时恒为 0）。
    std::vector<uint32_t> moduleBase_;
    // 🔵 feature-18 P4b-1 B5：匿名帧区（与 `symbols_` / `moduleBase_` 平行的一套）
    std::vector<MetaAnonFrameRec> anonFrames_;   // **全局匿名帧序**（= addModule 调用序）
    std::vector<uint32_t>         anonBase_;     // 每模块在**匿名帧区**内的起始下标
    std::unordered_map<std::string, uint32_t> symbolIndexOf_;
    uint32_t nextSymbolIndex_ = 0;

    // ---- feature-21 P8（B1）：类型名 → 下标 + 三张子表的段偏移缓存 ----
    // ⚠️ 键用 `const MetaSymbolRec*` / `const MetaTypeRec*`：它们指向 `symbols_` / `types_`
    //    的稳定地址（`finalize()` 之后两容器不再改动 ⇒ 地址稳定）。渲染期只查表、不重算前缀和。
    std::unordered_map<std::string, uint32_t> typeIndexOf_;
    std::vector<std::string> headerStems_;
    std::unordered_map<const MetaSymbolRec*, uint32_t> paramBase_;
    std::unordered_map<const MetaTypeRec*, uint32_t>   fieldBase_;
    std::unordered_map<const MetaTypeRec*, uint32_t>   methodBase_;
    std::unordered_map<std::string, uint32_t>          methodCountByName_;
    // 阶段 2 才装填（阶段 1 恒空，只为渲染期 `typeInfoRef` 的容器分支可编译）
    std::vector<MetaTypeRec> containerTypes_;
    std::unordered_map<std::string, uint32_t> containerIndex_;
    std::unordered_map<const MetaTypeRec*, uint32_t> containerFieldBase_;
    // feature-21 P8（阶段 3）：enum 变体全局序（D6：行只来自声明模块）
    std::vector<EnumVariantRec> enumVariants_;
};

// ============================================================
// feature-21 Phase 5（P5-6，change.md §7.4 / §10 / M8）：`MountTable` → `AnnotSerialized`
//
// **唯一签名**（§10 的调用点同步；不得出现 `serializeMounts(mounts, *program)`）：
//   单文件传 `opts.inputPath`；多文件按模块循环、各传该模块的 `sourcePath`。
// 过滤：先按 `modulePath` 裁剪（第 16 条裁定）⇒ 下游 `collectAnnotations` 才能只按
//   「本模块已入表的 name」配对（`MetaTypeRec` 没有 moduleKey 字段，§8.3）。
// ⚠️ 实现落在 `MetaCollect.cpp`（本批按简报 #4；辅助函数 `literalText` / `stripMeta` 就近定义）
//    —— §7.4 原注释建议「与 `literalText` 同 TU（main.cpp）」，本批以简报为准，签名与 §10 逐字一致。
// ============================================================
std::vector<AnnotSerialized> serializeMounts(const ct::MountTable& mounts,
                                             const std::string& modulePath);

} // namespace Aura
