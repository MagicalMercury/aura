// ============================================================
// runtime/meta.h —— feature-18 P3：符号元数据表结构（含 feature-10 §9.1 的 file/defLine）
//
// 设计约束（feature-18 §7.6 两条红线）：
//   ① **表定义落在独立 TU**（多文件模式 = aura.meta.cpp），本头文件**只放结构 + extern 声明**；
//      ⚠️ 不得把表定义写成本头里的 inline 变量 —— MinGW 多 TU 包含会 multiple definition
//      （实测事故：g_syncStack 的 TLS init function 冲突，见 bug-86 排查记录）。
//   ② 索引由**汇总段统一分配**（main.cpp），各模块不得自行编号。
//
// 性能/体积：全部 POD（编译期常量初始化 ⇒ 落在 .rodata，无静态构造）；「列」均为可选投影
//   （params/returnType/materialize/offset/fields/methods 可为 nullptr + 计数 0）⇒ 将来裁剪（R4）不改结构。
// ============================================================
#pragma once

#include <cstdint>

namespace aura_rt { struct TypeDescriptor; class CallableErased; struct CallArg; }

namespace aura_rt::meta {

enum class SymbolKind : uint8_t { Fn, Method, Ctor, BuiltinFn };

enum class TypeKindBits : uint32_t {
    Record      = 1u << 0,
    Prim        = 1u << 1,
    Str         = 1u << 2,
    Array       = 1u << 3,
    Optional    = 1u << 4,
    Union       = 1u << 5,
    Iterator    = 1u << 6,
    GenericInst = 1u << 7,
    Interface   = 1u << 8,
    Enum        = 1u << 9,   // enum v1.1（L-2）：enum 壳的元数据身份位（bit9，原空闲）
    // ---- feature-21 Phase 5（P5-6，change.md §8.1 Y4）：新增两位（与 bit0..bit9 同位）----
    // ⚠️ Y4 裁定：**不用自由 constexpr** —— 直接在本 `enum class` 内追加，避免两处常量漂移。
    //   `CodeGen.cpp` 侧照既有惯例写等值字面量（`src/` 不 include runtime 头，见 `CodeGen.cpp`
    //   的 flags 注：写 `aura_rt::meta::TypeKindBits::…` 会「不完整类型/未声明」编不过）。
    CompileTime = 1u << 10,  // `#type` 合成记录（D31：`#type` 优先）
    Fun         = 1u << 11,  // 可调用值（callable/kindNameOf 用）
};

// ---- SymbolInfo.flags 位定义（change.md §3.1 注：本档新增，写入 meta.h）----
// 与 SymbolInfo::flags（uint32_t）配合；生成码在 `namespace aura_rt::meta` 内以裸名引用
// （如 `kSymThrows`，见 change.md §3.3(A)）。
enum SymbolFlags : uint32_t {
    kSymThrows    = 1u << 0,
    kSymCoroutine = 1u << 1,
    kSymGeneric   = 1u << 2,
    kSymStatic    = 1u << 3,
    kSymVariadic  = 1u << 4,
};

struct TypeInfo;
struct SymbolInfo;

// feature-18 帧表（全量）：P4 的逻辑栈帧注入引用它；本阶段只产出表本身。
struct FrameDesc { const char* name; const char* file; uint32_t defLine; };

struct ParamInfo { const char* name; const TypeInfo* type; bool is_gc;
                    bool has_default; };   // feature-21 P8：末位追加（既有 3 值聚合仍合法）
struct FieldInfo { const char* name; const TypeInfo* type; uint32_t offset; bool is_gc_pointer; };

struct SymbolInfo {
    const char*      name;        // Aura 限定名（函数 = "heal"；方法 = "Player.heal"）—— 裁定 ②
    const char*      file;        // feature-10 §9.1（真实源文件路径，与 Error.file 同源）
    uint32_t         defLine;     // feature-10 §9.1
    SymbolKind       kind;
    const TypeInfo*  owner;       // 方法所属类型；函数 = nullptr
    const ParamInfo* params;      uint32_t paramCount;     // 可空（nullptr + 0）
    const TypeInfo*  returnType;  // 可空
    uint32_t         flags;       // bit0 throws | bit1 coroutine | bit2 generic | bit3 static | bit4 variadic
    // 物化配方（feature-10 §3.2 C1：存 factory，不存裸函数指针）。
    // ⚠️ recvOrNull == nullptr ⇒ 函数/静态/构造器；非空 ⇒ **方法接收者放在 recvOrNull[0]**（本档 §0.4 裁定 ③）
    CallableErased* (*materialize)(const CallArg* recvOrNull);
};

struct TypeInfo {
    const char*            name;        // Aura **裸名**（P2-3 定案：`Type::name()` 继续用它）
    uint32_t               kind;        // TypeKindBits 位组合
    const TypeDescriptor*  desc;        // GC desc（可空）
    const FieldInfo*       fields;  uint32_t fieldCount;    // 初步投影可为空（裁定 ⑥）
    const SymbolInfo*      methods; uint32_t methodCount;
    const TypeInfo* const* typeParams; uint32_t typeParamCount;
    // ---- feature-21 P8（D11，change.md 阶段 3 第 3.10 步）：末位追加 ----
    // Aura 限定名 = 文件 stem + "." + 类型名（如 "a.Color"）；内置标量 / 无限定名 = nullptr。
    // ⚠️ **只用于** `reflect.typeByName` 的限定名匹配；`Type::name()` 仍是上式 `name`（裸名）。
    // ⚠️ 末尾追加 ⇒ 既有聚合初始化必须补第 10 个值（`nullptr`），字段序不得插队。
    const char*            auraName;
    // ---- feature-24 批 7（D5）：统一 typeId（1 起连续；0 = 未知 / 容器行 / 无容器 id）----
    // 与 CT `#reflect.Type.id()` 同源（CrossModuleContext::typeId 单一分配点）。
    // ⚠️ 末尾追加（append-only）⇒ 既有聚合初始化必须补第 11 个值（`0u`）；
    // ⚠️ **kTypeTable 行下标 ≠ typeId**：运行期按 index 查行（reflect.cpp 的 Entry）；
    //    生成侧的 `&kTypeTable[row]`（行号）仍用 MetaMerger::typeIndex()。
    uint32_t               index;
};

// ============================================================
// feature-21 P8（D3 / design §5.1）：enum 变体表
// 语义：形态 1（int 支撑）= tag 即值；形态 2（绑定类型）按 valueKind 分派。
//   形态 2 的 string/record 关联值需要**运行期 getter**（_valgetter_*）——AST 文本不是运行期值。
// ============================================================
struct VariantInfo {
    const char* enumName;      // 枚举的 Aura 裸名（= kTypeTable 行 name）
    const char* name;          // 变体名
    uint32_t    tag;           // 形态 1 = intValue；形态 2 = 变体下标（DeclEnum.cpp:399-408）
    uint32_t    valueKind;     // 0=无值 1=I64 2=F64 3=Ptr
    int64_t     scalar;        // 1/2 的位模式；值语义 enum 的 tag 也放这里（kind=1）
    const void* (*getter)();   // 仅 3（string/record）非空
    const char* valueTypeName; // 绑定类型的 Aura 名（供 typeInfoOf）
};
// 定义落生成码（`reflectUsed` 门控，D5 零成本）；测试 exe 由 `reflect_tables.cpp` 的 weak 兜底。
extern const VariantInfo kEnumVariantTable[];
extern const uint32_t    kEnumVariantCount;

// ---- feature-21 Phase 5（P5-6，change.md §8.1）：注解表 ----
// 🔵 独立表：**不改 `SymbolInfo` 布局**（R4 零成本前提）——注解条目单独成表，`indexKind` 指示
//    `index` 指向符号表还是类型表。
//    `fieldNames` / `fieldValues` 是**并列的两个静态字符串数组**（`AnnotEntry` 里存的是
//    `const char* const*`），因为生成码的聚合初始化不能直接写花括号嵌套（审查 🔴-3）。
// ⚠️ TU 归属红线同本文件 `:5-8`：**本头只放 `extern` 声明**，定义落生成码（Inline / aura.meta.cpp），
//    测试 exe 由 `runtime/builtin/reflect_tables.cpp` 的 **weak 默认表**兜底。
// ⚠️ 命名空间：声明在本命名空间内 ⇒ 生成码的**定义**也必须写在 `namespace aura_rt::meta` 块内
//    （CodeGen 内写全限定 `aura_rt::meta::kAnnotTable`，审查 🟡-2 / M12）。
struct AnnotEntry {
    uint8_t  indexKind;              // 0 = symbol, 1 = type
    uint32_t index;                  // 对应全局 index
    const char* annotator;           // 注解器（`#type`）名
    const char* const* fieldNames;   // 字段名数组（0 字段 ⇒ 生成码发 `{ nullptr }` 占位，R10）
    const char* const* fieldValues;  // 字段值原值文本数组（同上）
    uint32_t fieldCount;             // 字段数（0 = 无字段）
};
extern const AnnotEntry kAnnotTable[];
extern const uint32_t   kAnnotCount;

// ---- 索引访问（下标化；索引由汇总段统一分配）----
extern const FrameDesc   kFrameTable[];
// 帧表条数（P4 用）—— 🔵 **feature-18 P4b-1 B5 订正（裁定⑧ 落地）**：
//   `kFrameCount == kSymbolCount` 的旧式**已作废**（它使匿名帧区恒空，与 §0.5 裁定⑧ 矛盾，
//   见 change.md 🟢-1）。现式 = `kSymbolCount + kAnonFrameCount`
//   ⇒ 帧表 = `[0,kSymbolCount)` 平行区（与符号表逐条平行，非帧项占位）+ 匿名帧区。
//   ⚠️ 无协程上下文 lambda 时二者**仍然相等**（既有 `fc == sc` 断言不受影响）。
extern const uint32_t    kFrameCount;
extern const SymbolInfo  kSymbolTable[];
extern const uint32_t    kSymbolCount;
extern const TypeInfo    kTypeTable[];
extern const uint32_t    kTypeCount;

// ---- feature-21 Phase 8（B1）：符号子表（参数/字段/方法）----
// 语义：kSymbolTable 行的 params 列、kTypeTable 行的 fields/methods 列分别指向下面三张表；
//   「先 extern 后定义」⇒ 渲染顺序与互相引用解耦（定义落生成码 / reflect_tables.cpp 的 weak 表）。
extern const ParamInfo  kParamTable[];
extern const uint32_t   kParamCount;
extern const FieldInfo  kFieldTable[];
extern const uint32_t   kFieldCount;
// 每类型一段 SymbolInfo（同 owner 的方法行连续；**不复用 kSymbolTable 连续段、不重排 kSymbolTable**）
extern const SymbolInfo kMethodTable[];
extern const uint32_t   kMethodCount;

// ---- feature-21 Phase 8（P0-1 终审）：内置标量 TypeInfo 的导出符号 ----
// 定义落 runtime/builtin/reflect_tables.cpp（与其它 k*Table 同一 TU；**不加 weak** ——
// 内置类型不可被覆盖，重复定义就是 bug）。生成表在 namespace aura_rt::meta 内裸名取址。
extern const TypeInfo kBuiltinInt;
extern const TypeInfo kBuiltinFloat;
extern const TypeInfo kBuiltinBool;
extern const TypeInfo kBuiltinString;

// ---- feature-21 Phase 8（阶段 2 第 6 步）：容器/组合/泛型实例/匿名 record 的 TypeInfo ----
extern const TypeInfo   kContainerTypeTable[];
extern const uint32_t   kContainerTypeCount;

// ---- feature-21 Phase 8（阶段 2）：Entry::metadata()/params() 的投影表 ----
// Field 只吃 FieldInfo（reflect.h 的 Field 持有 `const FieldInfo*`），而 AnnotEntry::fieldNames
//   是 `const char* const*`、SymbolInfo::params 是 `const ParamInfo*` ⇒ 两张长存投影表：
//   · kAnnotFieldTable：按 kAnnotTable 行序展开，行 = { name, &kBuiltinString, 0u, false }
//   · kParamAsFieldTable：按 kSymbolTable 行序展开，行 = { name, type, 0u, is_gc }
// 定义落生成码（renderTables）；测试 exe 由 reflect_tables.cpp 的 weak 空表兜底。
extern const FieldInfo  kAnnotFieldTable[];
extern const uint32_t   kAnnotFieldCount;
extern const FieldInfo  kParamAsFieldTable[];
extern const uint32_t   kParamAsFieldCount;

// ---- 🔴 feature-18 P4a 批 1（A5，change.md §3.1.4 + §10）：模块起始下标表 ----
// `symbolIdx = kModuleBase[moduleIdx] + seqInModule` —— 与 `MetaMerger::finalize()` 分配的全局
// `index` **恒等**（前提：收集面无序号空洞，见 change.md §3.1.2 的两处缺口修复与 §3.1.5）。
// 用途：P4a 的帧注入在**编译期**拿不到全局 index（它晚于注入点），故注入 `(moduleIdx, seqInModule)`
// 两个编译期常量，运行期用本函数换算。
// ⚠️ **TU 归属红线（本文件 `:5-6`，bug-86）**：**只在本头里 `extern` 声明**，定义落独立 TU
//   （Inline 模式 = 生成的 TU；External 模式 = `aura.meta.cpp`）——**不得**写成头内 inline 变量定义
//   （MinGW 多 TU 包含 ⇒ multiple definition）。下面只有 **inline 函数**（函数不触发该问题）。
// ⚠️ `kModuleBase[m]` **不做下标检查**（热路径、且 `m` 是编译器生成的编译期常量；越界只会来自
//   编译器自身的 bug ⇒ 不为此付运行期开销）。
extern const uint32_t    kModuleBase[];
extern const uint32_t    kModuleCount;     // 模块数（= `kModuleBase` 条数；T9 判断是否有第 2 个模块）

inline uint32_t symbolIndexAt(uint32_t moduleIdx, uint32_t seqInModule) {
    return kModuleBase[moduleIdx] + seqInModule;
}

// ============================================================
// 🔵 feature-18 P4b-1 B5（裁定⑧「两级帧区」）—— **匿名帧区**访问器
//
//   用途：协程上下文 lambda（spawn 块 / spawn 调用 / sync-for / 闭包）**不在符号收集面**
//   ⇒ 无 `seqInModule`、**不能**走 `symbolIndexAt`（走它会命中平行区里的**另一个符号**
//   —— 静默错 trace，不崩不报）。它们由**匿名帧区**编号：
//
//       frameIdx = kSymbolCount + kAnonFrameBase[moduleIdx] + seqInAnon
//
//   `kAnonFrameBase[]` 与 `kModuleBase[]` **同语义**（模块在**本区**内的起始下标、前缀和），
//   但**不同区** ⇒ 两张表；`kFrameCount = kSymbolCount + kAnonFrameCount`。
//   ⚠️ **`kAnonFrameCount` = 匿名帧总条数**（**不是** `kAnonFrameBase` 的条数 —— 后者
//      == `kModuleCount`，每模块一项含零匿名帧的模块）。
//   ⚠️ 与 `kModuleBase` 同样**不做下标检查**（热路径；实参是编译器生成的编译期常量，
//      越界只会来自编译器自身的 bug ⇒ 不为此付运行期开销）。
// ============================================================
extern const uint32_t    kAnonFrameBase[];
extern const uint32_t    kAnonFrameCount;

inline uint32_t anonFrameIndexAt(uint32_t moduleIdx, uint32_t seqInAnon) {
    return kSymbolCount + kAnonFrameBase[moduleIdx] + seqInAnon;
}

// 便利查询（O(n) 线性扫，仅诊断路径使用；n 为编译期常量、规模小）
const FrameDesc*  frameByIndex(uint32_t idx);
const SymbolInfo* symbolByIndex(uint32_t idx);

} // namespace aura_rt::meta
