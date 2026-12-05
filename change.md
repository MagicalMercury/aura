# change.md — feature-21 Phase 8 实施稿：原 Phase 8 + 降级拯救（禁止降级）

> **权威计划**：`plan/feature-21-phase8.md` **v7**（2026-12-03，四轮复审 + 终审修复后定稿）。
> **裁定文档**：`plan/feature-21-phase8-decisions.md`（D1–D13）。
> **配套设计**：`plan/reflect-any-design.md` **v4**（`Any` 的 GC 契约 §4.1 = kind-aware 扫描；容器表 §3；`VariantInfo` §5.1）。
> **审查输入**：`out.md`（v6 终审：2 P0 + 5 P1 + 7 P2）· `scripts/f21_p8_v4_audit.md`（2 P0 + 8 P1）· `scripts/f21_p8_v5_audit.md`（1 P0 + 6 P1）。
> **前提状态**：Phase 7 已提交（`4c4b5a2`），全量单测 **1848 / 1848 绿**（2026-10-02 基线之后）；`example/test.aura` md5 = `5f1760a5a360f4139d176434775abddd`（**红线，不得变**）。
> **覆盖说明**：本文件**整篇覆盖**旧 Phase 7 版 `change.md`（备份：`backups/change-md/change.md.20261203_134500.pre-f21-phase8.md`）。旧版内容一律作废，不得与新稿混读。

---

## 铁律（本稿的验收判据）

1. **禁止降级实现**：任何「简化为 int-only / 裸名匹配 / 静默丢弃 / 恒空表 / 填 `nullptr`」的落地一律视为**未完成**。确实做不到的必须先改规范并取得主人裁定。
2. **代码精确可执行**：本稿所有代码块可直接粘贴；**实现代码**里不出现任何占位省略记号。结构体字段、函数签名、聚合初始化字段数必须与 `runtime/meta.h`、`runtime/builtin/reflect.h` 等**既有定义**逐字对齐。
3. **只许末位追加**：`ParamInfo` 追加 `has_default`、`TypeInfo` 追加 `auraName`——**只在末位**。`MetaSymbolRec.ownerName` / `.nsName`、`MetaTypeRec.nsName` 都是**既有字段**，不得重复声明（会 `redefinition`）。
4. **`ImplRec` 存 `const MethodDecl*`**（`resolveType` 返回 `unique_ptr`，裸 `const SemType*` 必悬垂）。
5. **`kMethodTable` 每类型一段 `SymbolInfo[]`**；**禁止重排 `kSymbolTable`**（`meta.h:131-133` 的 `symbolIndexAt` 帧号依赖全局 index 恒等）。
6. **`typeByName` 只两级**（裸名 → `auraName`），**不得**写「尾段唯一」第三级；`Type::name()` 保持裸名。
7. **内置 4 标量 `TypeInfo` 导出到 `aura_rt::meta`**（`kBuiltinInt/Float/Bool/String`），定义落 `reflect_tables.cpp`，**不加 weak**；生成表用 `&kBuiltinInt` 等，**不许 `nullptr`**。
8. **`typeInfoOf` 兜底 = 断言**：Debug `<cassert>` 的 `assert`（`#ifndef NDEBUG`），Release 返回静态 `kUnknownTypeInfo`；**禁止**函数内临时合成。
9. **D8 / D9 / D11 已裁定**：`target.func` 不改实现（只补文档）；内置标量表 `int/float/bool→Comparable`、`string→+Stringer` 保留；`TypeInfo` 扩 `auraName`。
10. **禁碰**：`plan/done/question.txt`（规范原稿）、`problem.txt`（已废弃）、`example/`（md5 红线）、`READMEs/` 之外的第三方文档、其他阶段的 plan 文件（阶段 6 对 phase7 plan 只**加注记**一行）。

---

## 裁定表（D1–D11，一行一条）

| 编号 | 裁定 | 影响面（本稿落点） |
| :-: | :-- | :-- |
| **D1** | `kind` 保持 `string`，值域加 `"enum"`（不改 Aura 枚举；根因 = runtime↔生成代码循环依赖） | 阶段 0 五处 + READMEs/17 |
| **D2** | `Entry.kind` / `Target.kind` 不动（混合值域，独立重构） | 零改动，READMEs/17 说明 |
| **D3** | `VariantSpec.value()` **完整实现**（禁止 int-only） | 阶段 2（`Any`）+ 阶段 3（`value()`） |
| **D4** | 形态 3（`Some(T)` payload）Parser 专用诊断**不做** | 零改动 |
| **D5** | 变体表发射门控 = `if (reflectUsed)`（保零成本） | 阶段 3 MetaEmit |
| **D6** | 跨模块 variants **做装填、不降级**（实测：合并单表 + 声明模块产出） | 阶段 3 第 4 步 |
| **D7** | 测试新建两个文件（`test/compile_time/test_reflect_enum.cpp`、`test/rt/test_reflect_enum.cpp`） | §3 |
| **D8** | `target.func()` **采纳实现**（实参 = 形参当前值，实时读取），只补文档 | 阶段 5 第 6 步（只核对 + 留痕） |
| **D9** | 内置标量表**保留全部四项**（`int/float/bool`→`Comparable`；`string`→`Comparable`+`Stringer`） | 阶段 6 第 7 步（代码一字不改，只写文档） |
| **D10** | 泛型 `TypeInfo` 粒度：**声明级全 0 / 实例级全填**（入 `kContainerTypeTable`） | 阶段 1（声明级）、阶段 2 第 6 步（实例级） |
| **D11** | `TypeInfo` **末位追加** `const char* auraName`（Aura 限定名 = 文件 stem + "." + 类型名） | 阶段 3 第 5 步 |
| **D13** | `Any` 槽的 GC 扫描 = **kind-aware**：`TypeDescriptor.anySlotCount/anySlotOffsets`（指向 Any **起始**）+ `InlineArrayField.elemAnyKindOffset/elemAnyPtrOffset`；`ptrFieldOffsets` **不得**含 Any 槽；影响 record 字段 / `Array<Any>` / `Optional<Any>` / 闭包捕获槽四路径 | 阶段 2 补批 3（§2.8-A） |
| **A1–A4** | 能推断 ⇒ 编译期替换为具体类型；推断不出 ⇒ 运行期 `Any` 首次定型；定型后不可换；所有可推导类型都能装箱 | 阶段 2 全节 |
| **B6** | 无括号插入按 AST（`#N*2`=14 正确），实现不变、只改文档 | 阶段 7 |
| **B-01** | `#type`/`#fun` 可挂载点含二者是残留，按 §6.2 四目标 | 阶段 5 |

---

## §0 实施顺序与门禁

### 0.1 依赖图（阶段 0 → 7）

```
        ┌──────────────────────────────────────────────────────────┐
        │                                                          │
  [阶段 0]  kind="enum"（5 处代码 + 1 处注释）  ← 无前置，可先做      │
        │                                                          │
        ▼                                                          │
  [阶段 1]  B1 元数据表整表扩展（ParamInfo.has_default / kParamTable │
        │   kFieldTable / kMethodTable / 内置 4 标量导出 / offsetof）│
        │                                                          │
        ├──────────────┬───────────────────────────┐               │
        ▼              ▼                           ▼               │
  [阶段 2] B2 反射族  [阶段 3] enum 变体表       （阶段 4/5 可并行 ──┤
   + Any v2（A1–A4）  + variants()/value()       于阶段 1 之后）     │
   + kContainerType   + auraName（依赖 1、2）                        │
        │              │                                             │
        ├──────────────┴──────────────┬──────────────────┐          │
        ▼                             ▼                  ▼          │
  [阶段 4] B3 编译期方法        [阶段 5] B4 #where + B5 注解器/     │
   （只依赖阶段 1 的        target.func（依赖阶段 1；F19a 报错   │
    MethodDecl 索引）        分支与阶段 5 同步）                    │
                                     │                             │
                                     ▼                             │
                            [阶段 6] B7 类型位求值 + B8 泛型精确化  │
                                     │（依赖阶段 1 的 implHas 面）  │
                                     ▼                             │
                            [阶段 7] B10 文档收尾  ◄───────────────┘
```

### 0.2 每阶段出口判据（**禁止跳阶段**）

| 阶段 | 出口判据（全部满足才进下一阶段） |
| :-: | :-- |
| 0 | 5 条路径的 `kind()` 全为 `"enum"`；全量 **1848 + 6**；`example/test.aura` md5 不变 |
| 1 | `kParamTable` / `kFieldTable` / `kMethodTable` 非空且计数正确；External 模式 `aura.meta.cpp` **可独立编译**（T9c）；全量 **1848 + 5** |
| 2 | 规范 §10.5 示例可编译；`Any` 四类装箱/读取全绿；`typeInfoOf` 正常路径不命中 `"<unknown>"`；全量 **1848 + 13** |
| 3 | `variants()` 能遍历形态 1/2；`value()` 对 string/record 可读；跨模块命中（T11）；全量 **1848 + 13** |
| 4 | `#Command{...}.describe()` 可用；全量 **1848 + 3** |
| 5 | `#where` 在 `#fun` 上生效；注解器多目标；`#X{...}` 无静默丢弃；全量 **1848 + 8** |
| 6 | 类型位求值可用；`impl Iterator<int>` 与 `<string>` 不再等价；跨模块 type 的 where 生效；全量 **1848 + 9** |
| 7 | `grep` 无「5b / 暂不支持 / 待后续」；D8/D9 留痕可命中；全量 + `Examples` 17/17 + md5 不变 |

**禁止跳阶段**：阶段 1 是阶段 2/3 的地基（`kParamTable` 等三张表的 extern 契约）；阶段 2 是阶段 3 的地基（`VariantSpec::value()` 返回 `Optional<Any>`，`Any` 四类不先落地则 `value()` 只能 int-only = 降级）。阶段 4/5 只在「阶段 1 已完成」之后才可并行——它们读 `MethodDecl` 索引与 `implHas`，与阶段 2/3 的代码路径不重叠。

### 0.3 编译与验证口径

- 构建：`cmake --build build`（编译器）、`cmake --build test/build`（单测）；**不要**在本批跑（本批只写文档）。
- 单测：`.\test\build\aura_tests.exe`；基线 **1848 passed**。
- 多文件/External 用例：`aurac <entry>.aura --cpp <outDir> -S`（与 `scripts/f21_p8_probe_enum_import/` 同款双文件），验证 `aura.meta.cpp` 可编译。
- ASAN：阶段 6 的 `ImplRec`/`implHas` 改动**必须**在 ASAN 模式补跑一次（`.\ASAN_Test.ps1 example\test.cpp`，走「跳过 aurac」分支，见 `AGENTS.md` §七）。

---

## §1 现状契约（写代码前必须对齐的真实签名）

> 本节所有代码**逐字摘自磁盘**（2026-12-03 实测），行号即当前文件行号。任何新增代码必须与这些形状兼容。
>
> ⚠️ **关于 `...`**：只出现在**现状摘录**里（省略与本节叙述无关的既有成员/行），以及 §3 的源码片段中「省略号表示与断言无关的上下文」。**§2 的实现代码块一律不含 `...`**——每段都可直接粘贴（这是本稿的自查口径，见 §9）。

### 1.1 `runtime/meta.h`（162 行，`namespace aura_rt::meta`）

```cpp
// meta.h:59-60
struct ParamInfo { const char* name; const TypeInfo* type; bool is_gc; };
struct FieldInfo { const char* name; const TypeInfo* type; uint32_t offset; bool is_gc_pointer; };

// meta.h:62-74（10 字段）
struct SymbolInfo {
    const char*      name;        // Aura 限定名（函数 = "heal"；方法 = "Player.heal"）
    const char*      file;        // 真实源文件路径
    uint32_t         defLine;
    SymbolKind       kind;        // Fn / Method / Ctor / BuiltinFn
    const TypeInfo*  owner;       // 方法所属类型；函数 = nullptr
    const ParamInfo* params; uint32_t paramCount;
    const TypeInfo*  returnType;
    uint32_t         flags;       // SymbolFlags 位组合
    CallableErased* (*materialize)(const CallArg* recvOrNull);
};

// meta.h:76-83（9 字段）
struct TypeInfo {
    const char*            name;
    uint32_t               kind;        // TypeKindBits 位组合
    const TypeDescriptor*  desc;
    const FieldInfo*       fields;  uint32_t fieldCount;
    const SymbolInfo*      methods; uint32_t methodCount;
    const TypeInfo* const* typeParams; uint32_t typeParamCount;
};

// meta.h:21-40：SymbolKind / TypeKindBits（Enum = 1u<<9、CompileTime = 1u<<10、Fun = 1u<<11）
// meta.h:102-116：extern const AnnotEntry kAnnotTable[]; kAnnotCount; kFrameTable; kSymbolTable; kTypeTable; kTypeCount;
// meta.h:128-133：extern const uint32_t kModuleBase[]; kModuleCount;
//                 inline uint32_t symbolIndexAt(uint32_t m, uint32_t s) { return kModuleBase[m] + s; }
```

**关键**：`ParamInfo` / `FieldInfo` 在 `runtime/`、`test/`、`src/` **零处聚合初始化**（2026-12-03 grep：仅 `meta.h` 定义 + `reflect_tables.cpp` 的表行），故末位追加 `has_default` 不破坏任何既有构造点。

### 1.2 `runtime/builtin/reflect.h`（88 行，`namespace aura_rt::reflect`）

```cpp
// reflect.h:22-27
struct Field {
    const meta::FieldInfo* info = nullptr;
    GcString* name() const;
    Type type() const;
    bool is_pointer() const;
};
// reflect.h:29-37
struct Method { const char* name_ = nullptr; GcString* name() const; };
// reflect.h:39-48
struct Type {
    const meta::TypeInfo* info = nullptr;
    GcString* name() const;
    GcString* kind() const;
    Array<Field>* fields() const;
    Array<Method>* methods() const;
};
// reflect.h:50-55
struct Entry { uint8_t indexKind = 0; uint32_t index = 0; GcString* name() const; GcString* kind() const; };
// reflect.h:58-67 —— 当前 Any 只有两字段
struct Any {
    const meta::TypeInfo* type_ = nullptr;
    int64_t asInt = 0;        // 5b：Any 仅承载 int
    Type type() const;
};
// reflect.h:79-84：7 个模块函数
Array<Entry>* collect(GcString* annotator);
Optional<Type>* type(GcString* name);
bool type_equal(const Type& a, const Type& b);
bool callable(const Any& x);
Any invoke(const Entry& entry, const Array<Any>* args);
Any call(GcString* owner, GcString* member, const Array<Any>* args);
```

### 1.3 `runtime/builtin/reflect.cpp`（194 行）

```cpp
// reflect.cpp:16-33：匿名 namespace 内 4 条内置 TypeInfo（P0-1 的根因）
const meta::TypeInfo kBuiltinInt = { "int", static_cast<uint32_t>(meta::TypeKindBits::Prim),
                                     nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u };
// ... kBuiltinFloat / kBuiltinBool / kBuiltinString（同形，string 的 kind 是 Str）
struct BuiltinTypeRow { const char* name; const meta::TypeInfo* info; };
const BuiltinTypeRow kBuiltinTypes[] = { ... };              // :30-33

// reflect.cpp:37-48：kindNameOf（Fun → CompileTime → Record → Interface → Array → Optional → Union → "prim"）
// reflect.cpp:49-64：typeByName（匿名 namespace）——先 kBuiltinTypes，再 kTypeTable（两轮：bit10 优先）
// reflect.cpp:69-71：symbolAt
// reflect.cpp:144-147：callable（按 bit11 判定，当前无生产者）
// reflect.cpp:149-178：invoke
//   :167  argv[i] = CallArg::of((*args)[i].asInt);          ← P2-2：必须同批改
//   :172  if (result.kind != CallArg::Kind::I64) ...       ← 只允许 I64 结果
//   :176  r.asInt = result.v.i;                            ← P2-2：必须同批改
// reflect.cpp:179-189：call（拼 "owner.member" 后线性扫 kSymbolTable）
// reflect.cpp:192：Any::type() { return Type{type_}; }
```

### 1.4 `runtime/builtin/reflect_tables.cpp`（49 行）

```cpp
// :29  #define AURA_META_WEAK extern __attribute__((weak))
// :31-41 weak 兜底：
//   kFrameTable = { { nullptr, nullptr, 0u } };
//   kSymbolTable = { { nullptr, nullptr, 0u, SymbolKind::Fn, nullptr, nullptr, 0u, nullptr, 0u, nullptr } };
//   kSymbolCount = 0;  kTypeTable = { { nullptr, 0u, nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u } };
//   kTypeCount = 0;    kAnnotTable = { { 0u, 0u, nullptr, nullptr, nullptr, 0u } };  kAnnotCount = 0;
// :43-47 查表函数不得 weak 兜底（PE/MinGW 覆盖语义不可靠）——故 reflect.cpp 用 symbolAt 内联查表
```

### 1.5 `runtime/gc/gc.h`（780 行）

```cpp
// gc.h:56  enum class GcRootScope { ThreadLocal, Global };
// gc.h:89-96
template <typename T> class GcRootHandle : public GcRootHandleBase {
public:
    GcRootHandle(T& ref);            // 模式 A（Ref）：ptr_ref_ = &ref 的地址
    GcRootHandle(T val, GcRootScope scope);   // 模式 B/C（Value）
    ~GcRootHandle();
    ...
    void rebind(T& ref);             // ptr_ref_ 同步更新
    void set(T v);
};
```

**Ref 模式的语义**（P0-2 的关键）：`GcRootHandle<GcObject*> h(a.v.p)` 把 `ptr_ref_` 指到 `Any::v.p` 的**地址**；之后 `a = <新 Any>` 修改同一地址 ⇒ GC 读到新值，无悬垂。

### 1.6 `runtime/types.h`（TypeDescriptor / InlineArrayField）

```cpp
// types.h:101-108
struct InlineArrayField {
    uint32_t offset;        // 数据区起始偏移
    uint32_t lengthOffset;  // 长度字段偏移
    bool     isPtrArray;    // 元素是否是指针
    uint32_t elemStride;    // 元素步长
    int32_t  elemGCOffset;  // -1 = 元素本身就是指针；>=0 = 元素内子偏移
};
// types.h:110-125
struct TypeDescriptor {
    uint32_t        size;
    uint32_t        ptrFieldCount;
    const size_t*   ptrFieldOffsets;
    uint32_t              inlineArrayFieldCount = 0;
    const InlineArrayField* inlineArrayFields = nullptr;
    void (*finalizer)(GcObject* self) = nullptr;
    const TypeDescriptor* (*dynamicDesc)(GcObject* self) = nullptr;
};
```

### 1.7 `runtime/builtin/array.tcc` / `optional.h`

```cpp
// array.tcc:869-925 ArrayChunk<T>::desc()：三分支
//   :878 is_pointer_v<T>      → InlineArrayField{ sizeof(ArrayChunk), offsetof(ArrayChunk,used), true, sizeof(void*), -1 }
//   :894 is_iface_view_v<T>   → InlineArrayField{ ..., false, sizeof(T), offsetof(T, self) }   ← Any 分支插在 :913 之后
//   :914 else                 → 0, nullptr
// optional.h:33-58 Optional<T>::desc()：三分支
//   :34 std::is_pointer_v<T>  → offsets = { offsetof(Optional<T>, value_) }
//   :40 is_iface_view_v<T>    → offsets = { offsetof(Optional<T>, value_) + offsetof(T, self) }
//   :52 else                  → ptrFieldCount 0                                   ← Any 分支插在 :28 的 else 之后
```

### 1.8 `src/CodeGen/MetaCollect.h`（271 行，`namespace Aura`）

```cpp
// MetaCollect.h:31-51 MetaSymbolRec（既有字段，**不得重复声明**）
struct MetaSymbolRec {
    std::string name; std::string file; uint32_t defLine = 0; uint8_t kind = 0; uint32_t flags = 0;
    std::string ownerName;   // :38 —— 既有（方法接收者类型名；函数为空）
    std::string nsName;      // :39 —— 既有（C++ 命名空间）
    std::string moduleKey; uint32_t seqInModule = 0; std::string thunkName;
    uint32_t index = 0xFFFFFFFFu; bool isFrame = false;
    std::vector<MountedAnnot> annotations;
};
// MetaCollect.h:74-89 MetaTypeRec
struct MetaTypeRec {
    std::string name; uint32_t kind = 0; std::string nsName; std::string descSymbol;
    uint32_t index = 0; std::vector<MountedAnnot> annotations;
};
// MetaCollect.h:129-204 MetaCollector
class MetaCollector {
public:
    MetaCollector(std::string moduleKey, std::string nsStem)          // :133-134
        : moduleKey_(std::move(moduleKey)), nsStem_(std::move(nsStem)) {}
    uint32_t collectSymbol(MetaSymbolRec rec);
    void     collectType  (MetaTypeRec rec);
    void     collectAnnotations(const std::string& moduleKey, const std::vector<AnnotSerialized>& anns);
    uint32_t collectAnonFrame(MetaAnonFrameRec rec);
    void     pruneUnmaterialized(const std::set<std::string>& emittedThunkNames);
    const std::vector<MetaSymbolRec>& symbols() const;               // :188
    const std::vector<MetaTypeRec>&   types()   const;               // :189
    const std::vector<MetaAnonFrameRec>& anonFrames() const;
    const std::string& moduleKey() const;  const std::string& nsStem() const;
private:
    std::string moduleKey_; std::string nsStem_;
    std::vector<MetaSymbolRec> symbols_; std::vector<MetaTypeRec> types_;
    std::vector<MetaAnonFrameRec> anonFrames_;
    uint32_t seqSymbol_ = 0; uint32_t seqType_ = 0; uint32_t seqAnon_ = 0;
    friend class MetaMerger;
};
// MetaCollect.h:212-256 MetaMerger
class MetaMerger {
public:
    static constexpr uint32_t kUnassigned = 0xFFFFFFFFu;
    void addModule(const MetaCollector& mc);     // :151-169（MetaCollect.cpp）
    void finalize();                             // :171-184
    const std::vector<MetaSymbolRec>& allSymbols() const;
    const std::vector<MetaTypeRec>&   allTypes()   const;
    const std::vector<MetaAnonFrameRec>& allAnonFrames() const;
    const std::vector<uint32_t>& anonBase() const;
    const std::vector<uint32_t>& moduleBase() const;
private:
    std::vector<MetaSymbolRec> symbols_; std::vector<MetaTypeRec> types_;
    std::vector<uint32_t> moduleBase_; std::vector<MetaAnonFrameRec> anonFrames_;
    std::vector<uint32_t> anonBase_;
    std::unordered_map<std::string, uint32_t> symbolIndexOf_;
    uint32_t nextSymbolIndex_ = 0; uint32_t nextTypeIndex_ = 0;
};
```

### 1.9 `src/CodeGen/MetaEmit.cpp` — 唯一表渲染入口

```cpp
// MetaEmit.cpp:155  std::string renderTables(const MetaMerger& merger, bool reflectUsed)
//   :164-218  kFrameTable / kAnonFrameBase / kAnonFrameCount / kSymbolTable（owner/params/returnType 恒空！）/ kSymbolCount
//   :229-233  kModuleBase / kModuleCount
//   :239-249  kTypeTable（9 字段，fields/methods/typeParams 恒空！）/ kTypeCount
//   :263-291  if (reflectUsed) { 注解数组 + kAnnotTable + kAnnotCount }
//   :294-296  frameByIndex / symbolByIndex / } // namespace aura_rt::meta
// MetaEmit.cpp:303  emitTablesInline：`#include "meta.h"` + renderThunkDecls + renderTables
// MetaEmit.cpp:335  emitMetaImpl：`#include "aura.meta.h"` + renderThunkDecls + renderTables  ← 表前 include 落点
// MetaEmit.cpp:62-87 typeKindExpr（位 → 常量表达式；已含 bit9/bit10/bit11）
```

### 1.10 `src/CodeGen/CodeGen.cpp` 收集面（实测行号）

```cpp
// :782-802  registeredTypes_ 循环 → MetaTypeRec（:795 kind = enumTypes_.contains(name) ? 1u<<9 : 1u<<0）
//           :797 trec.nsName = nsName_;   :798 trec.descSymbol = "";
// :859-869  MetaTypeDecl 的 #type 收集（reflectUsed && isPublic）
// :885-928  FunDecl 收集（:916 rec.ownerName = ""; :917 rec.nsName = nsName_; :918 isFrame = true; :924 collectSymbol）
// :929-953  MethodDecl 收集（:934-948；:942 rec.ownerName = m->receiverType）
// :817-818  collectAnnotations 调用（A 遍 + 类型收集之后、finalize 之前）
// :822-828  Inline 模式：single.addModule(*metaCollector_) + single.finalize() + emitTablesInline
```

### 1.11 其余落点契约（按用途）

| 文件:行 | 现状（逐字） | 用途 |
| :-- | :-- | :-- |
| `src/Sema/SemAnalyzer.cpp:628-636` | `semTypeKind`：`:630 EnumSemType → "record"` | 阶段 0-① |
| `src/Sema/SemAnalyzer.h:228-230` | `:229` 注释「record/prim/array/optional/interface/generic」+ `:230` 声明 | 阶段 0-⑥ |
| `src/CompileTime/Evaluator.cpp:351` | `case K::Enum: return "record";` | 阶段 0-② |
| `src/CompileTime/Evaluator.cpp:487` | `case Value::Kind::Enum: name = v.s; kind = "record"; break;` | 阶段 0-③ |
| `src/CompileTime/Evaluator.cpp:1042-1056` | `#reflect.type`：`:1052` TypeIndex 查询、`:1054 makeTypeView(te->name, "record", te->id)` | 阶段 0-④ |
| `src/CompileTime/Evaluator.cpp:64-71` | `makeTypeView(name, kind, id)`：`names = {"name","kind","id"}` | 阶段 2 P1-3 |
| `src/CompileTime/Evaluator.cpp:1089-1097` | `\x1freflect.Type` 分派：只有 `name` / `kind` | 阶段 2 P1-3 |
| `src/CompileTime/Evaluator.cpp:1119-1131` | `index_.method(obj.s, name, modulePath_, &ambiguous)` | 阶段 4 |
| `src/CompileTime/DeclIndex.cpp:94-98` | `if (m->isConstructor || isComptimeMethod(*m)) continue;` | 阶段 4-① |
| `src/CompileTime/DeclIndex.h:31-36` | `MethodInfo { decl, typeParams, modulePath, isPublic }` | 阶段 4-① |
| `src/CompileTime/DeclIndex.cpp:124-146` | `method(receiverType, name, currentModule, ambiguous)`：`baseTypeName` 归一 | 阶段 4-② |
| `src/CompileTime/TypeIndex.h:15-22` | `TypeEntry { std::string name; const Decl* decl; uint32_t id; }` | 阶段 0-④ |
| `src/Sema/Checker/MetaMountChecker.cpp:98-107` | `builtinImpl` 白名单四项（`kBuildin` map） | 阶段 6-⑦（D9，不改） |
| `src/Sema/Checker/MetaMountChecker.cpp:115-120` | `implHas(string, string)`：`it->second.count(iface)` | 阶段 6-③ |
| `src/Sema/Checker/MetaMountChecker.cpp:126-129` | `implHas(SemType&, iface, implArgs)`：**忽略 implArgs**，转调 string 版 | 阶段 6-③ |
| `src/Sema/Checker/MetaMountChecker.cpp:131-197` | `checkBound`（非 const，调用点 `:149/:155/:161`） | 阶段 6-③ |
| `src/Sema/SemAnalyzer.h:97` | `[[nodiscard]] std::unique_ptr<SemType> resolveType(const TypeExpr&)` | 阶段 6-③ |
| `src/Sema/SemAnalyzer.h:643` | `std::map<std::string, std::set<std::string>> recordImplIfaces_;` | 阶段 6-③ |
| `src/Sema/SemAnalyzer.h:656-669` | `checkBound`（非 const）/ `implHas`（两重载） | 阶段 6-③/P2-7 |
| `src/Sema/Checker/DeclChecker.cpp:238-248` | `recordImplIfaces_[key].insert(m->implInterface);` | 阶段 6-③ |
| `src/Sema/Checker/DeclChecker.cpp:256-264` | `verifyImplCompleteness`：`for (auto& ifaceName : ifaces)` | 阶段 6-③ |
| `src/Sema/Assignability.cpp:151-158` | `it->second.count("Iterator")` | 阶段 6-③ |
| `src/Sema/Assignability.cpp:309-313` | `it->second.count(iface->name) > 0` | 阶段 6-③ |
| `src/Sema/Checker/ExprInfer.cpp:580-587` | `it->second.count("Comparable") > 0` | 阶段 6-③ |
| `src/Sema/SemTypeUtils.cpp:633-639` | `callableOriginsFromType`：`containsUnboundGenericParam(f)` ⇒ `{}` | 阶段 6-⑥ |
| `src/Sema/SemAnalyzer.cpp:291-330` | `importExports`（`:310` 键 `alias + "::" + key`） | 阶段 6-④ |
| `src/Sema/SemAnalyzer.cpp:348-374` | `extractExports`（`:357 e.types[name] = ...`；`:363/:368` where） | 阶段 6-④ |
| `src/Module/ModuleManager.h:28-47` | `FuncExport.where` / `ModuleExports{nsName,types,funcs,ctors,methods}` | 阶段 6-④ |
| `src/Sema/SemType.h:96-109` | `EnumSemType{ name, canonicalName, declModule, variants, plainInt, bindingType }` | 阶段 3 |
| `src/Sema/SemType.h:82-90` | `EnumVariantSem{ name, hasExplicitValue, intValue, valueType, valueExpr }` | 阶段 3 |
| `src/AST/Stmt.h:374-385` | `Bound::implArgs` 是 `std::vector<std::shared_ptr<TypeExpr>>` | 阶段 6-③（不改） |
| `src/AST/Stmt.h:659-664` | `MethodDecl::implTypeArgs` 是 `std::vector<std::unique_ptr<TypeExpr>>` | 阶段 6-③ |
| `src/AST/Type.h:137-142` | `EnumTypeExpr::bindingTypes` | 阶段 0-④ |
| `src/CodeGen/DeclEnum.cpp:200-315` | `emitBoundValueAccessors`（`_val_<V>`，`:204 accName`） | 阶段 3-4-① |
| `src/CodeGen/DeclEnum.cpp:399-408` | `_Tag` 体（形态 1 = intValue；形态 2 = 下标 `i`） | 阶段 3-④ |
| `src/CodeGen/DeclGen.cpp:91-120` | `ptrFields` 收集（`:102 back()=='*'`、`:104 isIfaceViewTypeName → "f+View"`、`:118 deferred "f\|cppType"`） | 阶段 2-⑦ |
| `src/CodeGen/TypeMap.cpp:506` | `mapSemType(const SemType&)` | 阶段 2 |
| `src/CodeGen/TypeMap.cpp:663-675` | `EnumSemType` → 裸壳名（`declModule::shell`） | 阶段 2 |
| `src/CodeGen/TypeMap.cpp:683-687` | `genTypeDescriptor(cpp, structName, templateParams, ptrFieldNames, deferredPtrFieldNames)` | 阶段 2-⑦ |
| `src/CodeGen/TypeMap.cpp:716-724` | `+` 复合条目 → `offsetof(Self,field) + offsetof(ViewType,self)` | 阶段 2-⑦ |
| `src/CodeGen/StmtLet.cpp:41` | `genLetStmt` 入口 | 阶段 2-③ |
| `src/CodeGen/StmtLet.cpp:746-780` | 四条声明分支（viewRoot / 递归闭包 / decltype / GC 指针 / else） | 阶段 2-③ |
| `src/CodeGen/DeclFun.cpp:59` | `genFunDecl` 入口 | 阶段 2-③ |
| `src/CodeGen/DeclFun.cpp:211-222` | 形参入口根包装（`GcRootHandle<decltype(x_raw)>` / `ViewRoot`） | 阶段 2-③ |
| `src/CodeGen/StmtControl.cpp:28` | `genReturnStmt` 入口 | 阶段 2-③ |
| `src/CompileTime/QuoteSubstitute.cpp:199-223` | `target.func()` → 闭包 + 立即调用（形参传参） | 阶段 5-⑥（只核对） |
| `src/CompileTime/AnnotatePass.cpp:55-70` | `applyAnnotators`：`:60/:69` D9 文案（只支持 'fun'） | 阶段 5-④ |
| `src/CompileTime/EvalPass.cpp:148-151` | `collectMounts`：`if (!d \|\| isComptimeDecl(*d)) continue;`（**静默丢弃**） | 阶段 5-③ |
| `src/CompileTime/EvalPass.cpp:377-419` | `walkDecl`：只走 body / 默认值，**不遍历类型槽** | 阶段 6-① |
| `src/Module/ExpandConst.cpp:209-215` | `typeSlot`：注释「类型位是叶（§8.5）」 | 阶段 6-② |
| `src/Sema/BuiltinRegistry.h:296-303` | 6 个 reflect 值类型条目（`Type/Field/Method/Entry/Any/Config`） | 阶段 3-⑦ |
| `src/main.cpp:685-686` | `MetaCollector localMeta(mod->sourcePath, sanitizeId(moduleKeyOfPath(...)))` | 阶段 1-⑧ |
| `src/main.cpp:708-709` | `std::string modStem = moduleKeyOfPath(mod->sourcePath);` + `hdrPath` | 阶段 1-⑧ |
| `src/main.cpp:700-704` | `cfg.annotations = serializeMounts(...)`、`cfg.reflectUsed`、`cg.generate(...)` | 阶段 1/2 |
| `src/main.cpp:777-793` | 汇总段：`merger.addModule` → `finalize` → `emitMetaHeader` / `emitMetaImpl(merger, reflectUsed)` | 阶段 1-⑨ |
| `builtins/reflect.aurai:1-31` | 6 个 `type` + 7 个模块函数（**无** `VariantSpec` / `variants` / `type_of`） | 阶段 3-⑨ |
| `test/CMakeLists.txt:52-54` | `file(GLOB_RECURSE AURA_TEST_SOURCES ... CONFIGURE_DEPENDS)` | §3（新文件自动纳入） |
| `test/rt/test_reflect.cpp:83/97/109/121/131` | `args->append(Any{&kFakeInt, 7});` 等 **2 字段聚合** | 阶段 2 必须同批改 |
| `test/sema/test_sema_where.cpp:180-189` | **W13b**（`w13b_bare_name_match_is_known_degradation`）：`EXPECT_NO_ERRORS` | 阶段 6-⑧ |
| `test/compile_time/test_by_predicate.cpp:63-109` | `runMetaPipeline`（parse → ExpandConst → DeclIndex/TypeIndex/MetaRegistry → EvalPass ×2 → SemAnalyzer） | §3 driver |

### 1.12 阶段 1 起新增的 extern 契约（本稿先定义，后文按此渲染）

```cpp
// runtime/meta.h（追加段，namespace aura_rt::meta 内）
struct VariantInfo;                                   // 阶段 3 定义（前向不必要，直接定义在阶段 3）
extern const ParamInfo  kParamTable[];     extern const uint32_t kParamCount;
extern const FieldInfo  kFieldTable[];     extern const uint32_t kFieldCount;
extern const SymbolInfo kMethodTable[];    extern const uint32_t kMethodCount;
extern const TypeInfo   kContainerTypeTable[]; extern const uint32_t kContainerTypeCount;   // 阶段 2
extern const VariantInfo kEnumVariantTable[];  extern const uint32_t kEnumVariantCount;     // 阶段 3
extern const TypeInfo   kBuiltinInt;  extern const TypeInfo kBuiltinFloat;
extern const TypeInfo   kBuiltinBool; extern const TypeInfo kBuiltinString;
// 阶段 2：Entry::metadata()/params() 的投影表（Field 只吃 FieldInfo，见 §2 2.4-E）
extern const FieldInfo  kAnnotFieldTable[];    extern const uint32_t kAnnotFieldCount;
extern const FieldInfo  kParamAsFieldTable[];  extern const uint32_t kParamAsFieldCount;
```

> **为什么先 extern 后定义**：表在文件里的渲染顺序与互相引用（`kSymbolTable` 行引用 `kParamTable`、`kTypeTable` 行引用 `kFieldTable`/`kMethodTable`）解耦；`meta.h:115` 的 `extern const TypeInfo kTypeTable[]`（未知边界）已被 `reflect.cpp` 取址使用，证明该写法在本仓可用。
>
> 🔴 **`TypeInfo` 聚合行的字段数约定（全稿统一，R-9）**：本稿所有 `TypeInfo` 聚合行（`kTypeTable`、`kContainerTypeTable`、`kBuiltinInt/Float/Bool/String`、`kUnknownTypeInfo`、`reflect_tables.cpp` 的 weak 行）一律按**阶段 3 完成后的 10 字段**书写（末位 = `auraName`）。**阶段 1/2 单独提交时** `TypeInfo` 仍是 9 字段，必须**统一去掉末位那一项**（`nullptr`）——同一提交内所有 TypeInfo 行一起少一个尾项，不得只改一处。阶段 3 第 5 步追加 `auraName` 时再统一补回。实施时以「同一提交内字段数一致」为自查判据。

---

## §2 阶段详案

### 阶段 0：`kind` = `"enum"`（5 处代码落点 + 1 处注释）

**目标**：编译期与运行期两条路径的 `kind()` 对 enum 都返回 `"enum"`（D1 的全量落点）。

**前置门禁**：无（可独立开工）。

**文件清单**：`src/Sema/SemAnalyzer.cpp`、`src/Sema/SemAnalyzer.h`、`src/CompileTime/Evaluator.cpp`、`runtime/builtin/reflect.cpp`。

#### 0.1 `src/Sema/SemAnalyzer.cpp:630`——`semTypeKind`

**现状**（`:628-636`，逐字）：

```cpp
std::string SemAnalyzer::semTypeKind(const SemType& t) const {
    if (dynamic_cast<const RecordSemType*>(&t))      return "record";
    if (dynamic_cast<const EnumSemType*>(&t))        return "record";
    if (dynamic_cast<const ListSemType*>(&t))        return "array";
```

**修改**（`:630` 单行）：

```cpp
// 旧
    if (dynamic_cast<const EnumSemType*>(&t))        return "record";
// 新
    if (dynamic_cast<const EnumSemType*>(&t))        return "enum";
```

#### 0.2 `src/CompileTime/Evaluator.cpp:351`——`kindNameOfInfo`

**现状**（`:340-361`，节选）：

```cpp
void Evaluator::kindNameOfInfo(...)  // 实为 std::string Evaluator::kindNameOfInfo(const TypeInfo& t)
    switch (t.kind) {
        ...
        case K::Enum:     return "record";                     // evalReflectTypeOf 亦为 record
```

**修改**（`:351`）：

```cpp
// 旧
        case K::Enum:     return "record";                     // evalReflectTypeOf 亦为 record
// 新
        case K::Enum:     return "enum";                       // D1：enum 的 kind 值域
```

#### 0.3 `src/CompileTime/Evaluator.cpp:487`——`evalReflectTypeOf`

**现状**（`:487`）：

```cpp
        case Value::Kind::Enum:   name = v.s; kind = "record"; break;
```

**修改**：

```cpp
// 旧
        case Value::Kind::Enum:   name = v.s; kind = "record"; break;
// 新
        case Value::Kind::Enum:   name = v.s; kind = "enum";   break;
```

#### 0.4 `src/CompileTime/Evaluator.cpp:1052-1054`——`#reflect.type` 的 `TypeIndex` 分支

**现状**（`:1052-1055`）：

```cpp
                const ct::TypeEntry* te = typeIndex_ ? typeIndex_->find(ref->name, modulePath_, &amb) : nullptr;
                if (amb) fail(at, "ambiguous type '#" + ref->name + "'");          // Y2：`TypeIndex::find` 的 ambiguous 同接
                if (te) co_return makeTypeView(te->name, "record", te->id);
                fail(at, "unknown type '#" + ref->name + "'");                     // 跨模块情形更早由 ExpandConst 报（M9③，§6.2）
```

**修改**（新增 enum 判定；`TypeEntry::decl` 是 `const Decl*`，`TypeDecl::type` 是 `TypeExpr`，enum 时动态类型为 `EnumTypeExpr`）：

```cpp
                const ct::TypeEntry* te = typeIndex_ ? typeIndex_->find(ref->name, modulePath_, &amb) : nullptr;
                if (amb) fail(at, "ambiguous type '#" + ref->name + "'");          // Y2：`TypeIndex::find` 的 ambiguous 同接
                if (te) {
                    // D1 落点 ④：enum 的编译期 kind 必须与运行期一致（"enum"）；其余保持 "record"。
                    // 判据用 AST 形态（TypeDecl::type 是 EnumTypeExpr），不猜 SemType ——
                    // TypeEntry 只带 decl 指针，没有 SemType。
                    bool isEnum = false;
                    if (auto* td = dynamic_cast<const TypeDecl*>(te->decl))
                        isEnum = dynamic_cast<const EnumTypeExpr*>(td->type.get()) != nullptr;
                    co_return makeTypeView(te->name, isEnum ? "enum" : "record", te->id);
                }
                fail(at, "unknown type '#" + ref->name + "'");                     // 跨模块情形更早由 ExpandConst 报（M9③，§6.2）
```

#### 0.5 `runtime/builtin/reflect.cpp:37-48`——`kindNameOf`

**修改**（在 `Record` 判定**之前**插入 Enum 分支；顺序敏感：`CompileTime` 记录也可能带 bit9？**不会**——`#type` 行的 kind 只有 bit10，见 `CodeGen.cpp:864`）：

```cpp
// 旧
    if (k & static_cast<uint32_t>(meta::TypeKindBits::CompileTime)) return "type";
    if (k & static_cast<uint32_t>(meta::TypeKindBits::Record))      return "record";
// 新
    if (k & static_cast<uint32_t>(meta::TypeKindBits::CompileTime)) return "type";
    // D1：enum 身份位在 Record 之前判（enum 壳的 TypeInfo.kind 只发 bit9，见 CodeGen.cpp:795）
    if (k & static_cast<uint32_t>(meta::TypeKindBits::Enum))       return "enum";
    if (k & static_cast<uint32_t>(meta::TypeKindBits::Record))      return "record";
```

#### 0.6 `src/Sema/SemAnalyzer.h:229`——注释

```cpp
// 旧（:229）
    // `#reflect.Type` 视图的 kind 字段：record/prim/array/optional/interface/generic
// 新
    // `#reflect.Type` 视图的 kind 字段：enum/record/prim/array/optional/interface/generic
```

**与 plan 的偏差**：无。plan §阶段 0 表 6 行与本节的 6 处一一对应（第 6 行是注释，标题已写「5 处代码落点 + 1 处注释」）。

**本阶段测试**：T1、T2、T3、T4、T5、T6（见 §3）。

**本阶段出口**：5 条路径全为 `"enum"`；全量 **1848 + 6**；`example/test.aura` md5 不变。

---

### 阶段 1：B1 元数据表整表扩展

**目标**：`SymbolInfo` / `TypeInfo` 的 `params` / `owner` / `returnType` / `fields` / `methods` / `typeParams` 真正有值（不再是 emit 时恒填空）；内置 4 标量的 `TypeInfo` 可被生成表取址。

**前置门禁**：阶段 0 已提交（避免 kind 判定与 enum 行渲染交叉）。

**文件清单**：`runtime/meta.h`、`runtime/builtin/reflect_tables.cpp`、`runtime/builtin/reflect.cpp`、`src/CodeGen/MetaCollect.h`、`src/CodeGen/MetaCollect.cpp`、`src/CodeGen/CodeGen.h`、`src/CodeGen/CodeGen.cpp`、`src/CodeGen/MetaEmit.cpp`、`src/main.cpp`、`test/rt/test_reflect.cpp`（聚合回归）。

#### 1.1 `runtime/meta.h`：`ParamInfo` 末位追加 + 新表 extern + 内置 4 条 extern

**修改 A**（`:59`，末位追加，**不改既有字段序**）：

```cpp
// 旧
struct ParamInfo { const char* name; const TypeInfo* type; bool is_gc; };
// 新
struct ParamInfo { const char* name; const TypeInfo* type; bool is_gc;
                    bool has_default; };   // feature-21 P8：末位追加（既有 3 值聚合仍合法）
```

**修改 B**（`:102-116` 的 extern 区末尾追加；位置紧跟 `kTypeCount` 之后）：

```cpp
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
```

> `extern const TypeInfo kBuiltinInt;`（无初始化）= **声明**；定义在另一个 TU 且带初始化 ⇒ 合法（`const` 在命名空间作用域默认 internal linkage，但 `extern` 声明使其 external，定义侧也必须写 `extern` 或 `const ... = {}` 后由 `extern` 声明"认领"——见 1.2 的写法）。

#### 1.2 `runtime/builtin/reflect_tables.cpp`：内置 4 条定义（**非 weak**）+ 新表 weak 兜底

**新增**（在 `#include "meta.h"` 之后、`#define AURA_META_WEAK` 之前；**必须**在 weak 宏之外，否则会变成 weak）：

```cpp
// ============================================================
// feature-21 P8（P0-1 终审）：内置 4 标量 TypeInfo 的**定义**
//
// 为什么在这里：`reflect.cpp:16-33` 原把它们放在匿名 namespace 内（internal linkage），
// 生成的 `aura.meta.cpp`（namespace aura_rt::meta）**取不到地址** ⇒ FieldInfo.type /
// ParamInfo.type 只能填 nullptr（违反「禁止降级」）。搬到本 TU 并声明在 meta.h ⇒ 可被
// 生成表裸名引用（`&kBuiltinInt`），且与 kTypeTable 等表同一 TU，无 ordering 问题。
//
// 字段序 = TypeInfo 的 9 字段（meta.h:76-83）；auraName（阶段 3 末位追加）留 nullptr
// —— 裸名匹配对内置标量足够（P2-6 裁定）。
// ============================================================
const TypeInfo kBuiltinInt = { "int", static_cast<uint32_t>(TypeKindBits::Prim),
                               nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr };
const TypeInfo kBuiltinFloat = { "float", static_cast<uint32_t>(TypeKindBits::Prim),
                                 nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr };
const TypeInfo kBuiltinBool = { "bool", static_cast<uint32_t>(TypeKindBits::Prim),
                                nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr };
const TypeInfo kBuiltinString = { "string", static_cast<uint32_t>(TypeKindBits::Str),
                                  nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr };
```

> ⚠️ 上面 4 行已按**阶段 3 完成后的 10 字段** `TypeInfo` 写（末位 `nullptr` = `auraName`）。**阶段 1 单独提交时**，`TypeInfo` 还是 9 字段 ⇒ 该行尾必须**少写一个** `nullptr`：即 `..., nullptr, 0u, nullptr };`。阶段 3 第 5 步给 `TypeInfo` 追加 `auraName` 时**同批**把这里补成 10 值（本稿按最终形态给全，实施时按提交顺序取 9 值/10 值）。

**新增**（`kAnnotCount` 之后、查表函数注释之前）：

```cpp
AURA_META_WEAK const ParamInfo kParamTable[] = { { nullptr, nullptr, false, false } };
AURA_META_WEAK const uint32_t  kParamCount = 0;
AURA_META_WEAK const FieldInfo kFieldTable[] = { { nullptr, nullptr, 0u, false } };
AURA_META_WEAK const uint32_t  kFieldCount = 0;
AURA_META_WEAK const SymbolInfo kMethodTable[] = {
    { nullptr, nullptr, 0u, SymbolKind::Fn, nullptr, nullptr, 0u, nullptr, 0u, nullptr }
};
AURA_META_WEAK const uint32_t  kMethodCount = 0;
AURA_META_WEAK const TypeInfo  kContainerTypeTable[] = {
    { nullptr, 0u, nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr }
};
AURA_META_WEAK const uint32_t  kContainerTypeCount = 0;
// 阶段 2 引入的两张投影表（`Entry::metadata()/params()` 消费；阶段 1 提交时先放着无妨，未被引用）
AURA_META_WEAK const FieldInfo kAnnotFieldTable[] = { { nullptr, &kBuiltinString, 0u, false } };
AURA_META_WEAK const uint32_t  kAnnotFieldCount = 0;
AURA_META_WEAK const FieldInfo kParamAsFieldTable[] = { { nullptr, nullptr, 0u, false } };
AURA_META_WEAK const uint32_t  kParamAsFieldCount = 0;
```

> 测试 exe 没有生成码 ⇒ 这些 weak 空表兜底；生成程序里 CodeGen 发强定义覆盖。

#### 1.3 `runtime/builtin/reflect.cpp`：删匿名 namespace 的 4 条定义，`kBuiltinTypes` 改指向

**删除**（`:21-28` 的 4 条 `const meta::TypeInfo kBuiltinInt = ...` 等）。

**修改**（`:29-33`）：

```cpp
// 新（保留 BuiltinTypeRow，改指向导出符号）
struct BuiltinTypeRow { const char* name; const meta::TypeInfo* info; };
const BuiltinTypeRow kBuiltinTypes[] = {
    { "int",    &meta::kBuiltinInt    }, { "float", &meta::kBuiltinFloat },
    { "bool",   &meta::kBuiltinBool   }, { "string", &meta::kBuiltinString },
};
```

**同步修改** `invoke` 的 `:175`：

```cpp
// 旧
    r.type_ = &kBuiltinInt;                            // K6 ③：结果也是可推断类型（int）
// 新
    r.type_ = &meta::kBuiltinInt;                      // P0-1：改指向导出符号（阶段 2 会进一步按 kind 分派）
```

> `typeByName` 遍历 `kBuiltinTypes` 的语义不变（`reflect.type("int")` 仍命中同一对象）。

#### 1.4 `src/CodeGen/MetaCollect.h`：三个 Rec + 两个既有结构追加 + collector/merger 扩展

**新增**（在 `MountedAnnot` 之后、`MetaSymbolRec` 之前）：

```cpp
// feature-21 P8（B1）：符号子表的收集记录（**不含 C++ 语法**）
struct ParamRec { std::string name; std::string typeName; bool isGc = false; bool hasDefault = false; };
struct FieldRec { std::string name; std::string typeName; bool isGcPointer = false; };
```

**修改 A**（`MetaSymbolRec`，`:50` 的 `annotations` **之前**追加两字段——不，红线要求末位；既有字段 `annotations` 之后追加）：

```cpp
    // ---- feature-21 P8（B1）：符号子表数据（追加在既有字段之后）----
    std::string returnTypeName;        // 返回类型的 Aura 名（"" = void / 未知 ⇒ 渲染 nullptr）
    std::vector<ParamRec> params;      // 形参表（顺序 = 声明序）
```

**修改 B**（`MetaTypeRec`，`annotations` 之后追加）：

```cpp
    // ---- feature-21 P8（B1/D10/D11）：类型子表数据与限定名 ----
    std::string auraQualifiedName;     // Aura 限定名 = 文件 stem + "." + 类型名（如 "a.Color"）
    std::vector<FieldRec> fields;      // 非泛型 record 才有内容（D10：泛型声明级恒空）
    bool isGeneric = false;            // true ⇒ 声明级 fields/methods/typeParams 全 0（D10）
```

**修改 C**（`MetaCollector` 构造加第 3 参，带默认值 —— 既有 2 参调用点零改动）：

```cpp
    MetaCollector(std::string moduleKey, std::string nsStem, std::string headerStem = "")
        : moduleKey_(std::move(moduleKey)), nsStem_(std::move(nsStem)),
          headerStem_(std::move(headerStem)) {}
    // 访问器（MetaMerger::addModule 记录用）
    const std::string& headerStem() const { return headerStem_; }
private:
    std::string headerStem_;   // 模块头文件名 stem（External 模式 include "<stem>.aura.h" 用）
```

**修改 D**（`MetaMerger`：`typeIndexOf_` + 每模块 header stem 列表 + 访问器）：

```cpp
    // ---- feature-21 P8（B1）：类型名 → kTypeTable 下标（C++ 限定名 / Aura 裸名 / Aura 限定名）----
    const std::unordered_map<std::string, uint32_t>& typeIndex() const { return typeIndexOf_; }
    // 每模块 header stem（addModule 调用序；与 moduleBase_ 同序）
    const std::vector<std::string>& headerStems() const { return headerStems_; }

private:
    std::unordered_map<std::string, uint32_t> typeIndexOf_;
    std::vector<std::string> headerStems_;
```

#### 1.5 `src/CodeGen/MetaCollect.cpp`：`addModule` / `finalize` 同步

**修改 A**（`addModule`，在 `anonBase_.push_back(...)` 之前插入一行）：

```cpp
    // feature-21 P8：记录本模块 header stem（External 模式的 `#include "<stem>.aura.h"` 用）
    headerStems_.push_back(mc.headerStem());
```

**修改 B**（`finalize` 的类型循环，`:181-183`）：

```cpp
// 旧
    for (MetaTypeRec& rec : types_) {
        rec.index = nextTypeIndex_++;
    }
// 新
    typeIndexOf_.clear();
    for (MetaTypeRec& rec : types_) {
        rec.index = nextTypeIndex_++;
        // 三个键都登记：裸名（既有向后兼容）/ C++ 限定名（ns::Name，渲染 offsetof 与 owner 用）
        // / Aura 限定名（阶段 3 的 typeByName 两级匹配用）。
        typeIndexOf_[rec.name] = rec.index;
        if (!rec.nsName.empty()) typeIndexOf_[rec.nsName + "::" + rec.name] = rec.index;
        if (!rec.auraQualifiedName.empty()) typeIndexOf_[rec.auraQualifiedName] = rec.index;
    }
```

#### 1.6 `src/CodeGen/CodeGen.h`：新增两个成员

**新增**（`private:` 段，`registeredTypes_` 附近）：

```cpp
    // feature-21 P8（B1）：record 声明体（Aura 类型名 → RecordType AST；AST 常驻，只读）
    //   用途：generate() 末尾的类型收集循环只有名字（registeredTypes_ 键），需要声明体才能
    //   收集 fields（name/typeName/isGcPointer）。在 genRecordStruct 内登记。
    std::unordered_map<std::string, const RecordType*> recordBodyOf_;
```

#### 1.7 `src/CodeGen/CodeGen.cpp`：收集 params / returnTypeName / fields / auraQualifiedName

**新增 A**（文件级辅助，放在 `namespace Aura {` 内、`genDecl` 之前：

```cpp
// ============================================================
// feature-21 P8（B1）：TypeExpr → Aura 类型名（供 kParamTable/kFieldTable 的 TypeInfo 取址）
//
// 为什么不用 mapType：mapType 产出 **C++ 名**（"int32_t" / "aura_rt::GcString*"），而
//   typeIndexOf_ 的键是 **Aura 名**（"int" / "string" / "Point"）。二者不可互推。
// 返回 "" ⇒ 渲染 nullptr（仅 void/未知类型允许，见铁律 7）。
// ============================================================
static std::string auraTypeNameOf(const TypeExpr& t) {
    if (auto* n = dynamic_cast<const NamedType*>(&t)) {
        std::string s;
        for (const auto& p : n->namespacePrefix) s += p + ".";
        s += n->name;
        if (!n->typeArgs.empty()) {
            s += "<";
            for (size_t i = 0; i < n->typeArgs.size(); ++i) {
                if (i) s += ", ";
                s += n->typeArgs[i] ? auraTypeNameOf(*n->typeArgs[i]) : std::string("?");
            }
            s += ">";
        }
        return s;
    }
    if (auto* l = dynamic_cast<const ListType*>(&t))
        return "Array<" + (l->elementType ? auraTypeNameOf(*l->elementType) : std::string("?")) + ">";
    if (auto* g = dynamic_cast<const GenericTypeRef*>(&t))
        return g->name;
    return "";
}
```

**修改 B**（`genRecordStruct`，`DeclGen.cpp:95-120` 的字段循环之后插入；注意 `DeclGen.cpp` 才是该函数所在文件——**本条落 `src/CodeGen/DeclGen.cpp`**）：

```cpp
    // feature-21 P8（B1）：登记声明体 + 字段投影（Aura 名 / GC 指针性）。
    //   isGcPointer 判据 = 与下方 ptrFields 同源（mapType 产物以 '*' 结尾）；
    //   接口视图（值类型含 self）**不算** GC 指针字段（is_gc_pointer=false，由 desc 子偏移管）。
    recordBodyOf_[name] = &body;
    {
        MetaTypeRec rec;                       // 只借用字段容器；真正的 MetaTypeRec 在 generate() 末尾建
        for (auto& f : body.fields) {
            FieldRec fr;
            fr.name = f.name;
            fr.typeName = f.type ? auraTypeNameOf(*f.type) : std::string();
            const std::string ct = f.type ? mapType(*f.type) : std::string();
            fr.isGcPointer = !ct.empty() && ct.back() == '*';
            rec.fields.push_back(std::move(fr));
        }
        recordFieldsOf_[name] = std::move(rec.fields);
    }
```

> 为避免在 `genRecordStruct` 里构造一次性 `MetaTypeRec`，实际实现用**另一个成员** `std::unordered_map<std::string, std::vector<FieldRec>> recordFieldsOf_;`（与 `recordBodyOf_` 同批加到 `CodeGen.h`）。`recordBodyOf_` 仍保留给「收集循环需要判断是否泛型/取字段序」的场合；两者同源、同批填。

**修改 C**（`CodeGen.cpp:784-801` 的类型收集循环，补 `auraQualifiedName` / `isGeneric` / `fields`）：

```cpp
        for (const auto& [name, isHeap] : registeredTypes_) {
            if (fnNames.contains(name)) continue;   // 函数名不是类型
            MetaTypeRec trec;
            trec.name = name;
            trec.kind = enumTypes_.contains(name) ? (1u << 9) : (1u << 0);
            trec.nsName = nsName_;
            trec.descSymbol = "";
            // feature-21 P8（B1/D11）：Aura 限定名 = 文件 stem + "." + 类型名（与编译期
            //   Evaluator.cpp:56-58 的 moduleNameOf 同口径：stem，不是 moduleName，不是别名）。
            trec.auraQualifiedName = std::filesystem::path(sourceFile_).stem().string() + "." + name;
            // feature-21 P8（D10）：泛型**声明**级 fields/methods/typeParams 全 0（布局随实参变化）。
            trec.isGeneric = typeAliasTemplateParams_.contains(name);
            if (!trec.isGeneric) {
                auto fit = recordFieldsOf_.find(name);
                if (fit != recordFieldsOf_.end()) trec.fields = fit->second;
            }
            metaCollector_->collectType(std::move(trec));
        }
```

> `sourceFile_` 已存在（`CodeGen.h:1391`，`generate()` 的 `sourcePath` 参数赋值）。`#include <filesystem>` 若未引入需补（`CodeGen.cpp` 顶部）。

**修改 D**（`CodeGen.cpp:903-925` 的 FunDecl 收集，补 `returnTypeName` / `params`）：

```cpp
        if (declarationsOnly && metaCollector_) {
            MetaSymbolRec rec;
            rec.name    = f->name;
            rec.file    = sourceFile_;
            rec.defLine = static_cast<uint32_t>(decl.line);
            rec.kind    = 0;
            rec.flags   = (f->throws ? (1u << 0) : 0u)
                        | (coroutineFunctions_.contains(f->name) ? (1u << 1) : 0u);
            rec.ownerName = "";
            rec.nsName    = nsName_;
            rec.isFrame   = true;
            // feature-21 P8（B1）：返回类型 + 形参表
            rec.returnTypeName = f->returnType ? auraTypeNameOf(*f->returnType) : std::string();
            for (const auto& p : f->params) {
                ParamRec pr;
                pr.name = p.name;
                pr.typeName = p.type ? auraTypeNameOf(*p.type) : std::string();
                if (p.type) {
                    const std::string ct = mapParamType(*p.type);
                    pr.isGc = isGcPointerType(ct);      // 与 DeclGen.cpp:102 同判据（'*' 结尾）
                }
                pr.hasDefault = (p.defaultExpr != nullptr);
                rec.params.push_back(std::move(pr));
            }
            const std::string symKey = rec.name;
            frameSeqOf_[symKey] = metaCollector_->collectSymbol(std::move(rec));
        }
```

**修改 E**（`CodeGen.cpp:933-949` 的 MethodDecl 收集，同款补 `returnTypeName` / `params`；`ownerName` 保持既有 `:942` 不动）：

```cpp
            rec.isFrame   = true;
            // feature-21 P8（B1）：方法同样带返回类型与形参表（kMethodTable 行要用）
            rec.returnTypeName = m->returnType ? auraTypeNameOf(*m->returnType) : std::string();
            for (const auto& p : m->params) {
                ParamRec pr;
                pr.name = p.name;
                pr.typeName = p.type ? auraTypeNameOf(*p.type) : std::string();
                if (p.type) pr.isGc = isGcPointerType(mapParamType(*p.type));
                pr.hasDefault = (p.defaultExpr != nullptr);
                rec.params.push_back(std::move(pr));
            }
```

> `mapParamType` / `isGcPointerType` 都是 `CodeGenerator` 成员（`CodeGen.h:453` / `:550`），在 `genDecl` 内可直接调。

#### 1.8 `src/main.cpp`:685-686——`MetaCollector` 传第 3 参（原始 modStem）

```cpp
// 旧
        Aura::MetaCollector localMeta(mod->sourcePath,
                                      Aura::ModuleManager::sanitizeId(moduleKeyOfPath(mod->sourcePath)));
// 新
        // P0-新2：第 3 参必须是**未 sanitize** 的原始 stem —— 模块头文件名就是它
        // （main.cpp:708-709 的 `<stem>.aura.h`），而第 2 参是 sanitize 过的 thunk 前缀。
        Aura::MetaCollector localMeta(mod->sourcePath,
                                      Aura::ModuleManager::sanitizeId(moduleKeyOfPath(mod->sourcePath)),
                                      moduleKeyOfPath(mod->sourcePath));
```

#### 1.9 `src/CodeGen/MetaEmit.cpp`：三张新子表 + 既有两表补列 + External include/pragma

**修改 A**（`emitMetaImpl`，`:335-343`——表段之前按模块序 include 各模块头 + `<cstddef>` + pragma）：

```cpp
// 新（整个 emitMetaImpl 函数）
std::string emitMetaImpl(const MetaMerger& merger, bool reflectUsed) {
    std::ostringstream o;
    o << "#include \"aura.meta.h\"\n";
    o << "#include <cstddef>\n";        // P0-新2：offsetof 需要（FieldInfo.offset）
    // P0-新2：每模块头（record 的**完整定义**在这里；aura.meta.h 只有 extern）——
    //   缺它 ⇒ `offsetof(aura_mod_a::Point, x)` 报「类型未声明」，不是 -Winvalid-offsetof。
    for (const std::string& stem : merger.headerStems()) {
        if (stem.empty()) continue;
        o << "#include \"" << stem << ".aura.h\"\n";
    }
    o << "\n";
    // record 派生 aura_rt::GcObject（DeclGen.cpp:89）⇒ 非 standard-layout，offsetof 属
    // 「条件支持」，GCC 报 -Winvalid-offsetof（先例 array.tcc:871-877）。pragma 必须包住
    // **表定义段**（放在 namespace 外、文件级；push/pop 配平，不得靠全局 -w 掩盖）。
    o << "#pragma GCC diagnostic push\n";
    o << "#pragma GCC diagnostic ignored \"-Winvalid-offsetof\"\n";
    o << renderThunkDecls(merger);
    o << "\n";
    o << renderTables(merger, reflectUsed);
    o << "#pragma GCC diagnostic pop\n";
    return o.str();
}
```

**修改 B**（`renderTables`，`kSymbolTable` 行渲染 `:203-217`——补 `owner` / `params` / `returnType`）。**先**在函数体开头（`o << "namespace aura_rt::meta {\n";` 之后）加入两个局部 lambda：

```cpp
    // ---- feature-21 P8（B1）：类型名 → TypeInfo 取址表达式 ----
    // 规则（铁律 7）：用户类型 → "&kTypeTable[i]"；内置标量 → "&kBuiltinInt" 等；
    //   容器/泛型实例（阶段 2）→ "&kContainerTypeTable[j]"；void/未知 → "nullptr"。
    auto typeInfoRef = [&](const std::string& auraName) -> std::string {
        if (auraName.empty() || auraName == "void") return "nullptr";
        static const std::map<std::string, const char*> kBuiltin = {
            {"int", "&kBuiltinInt"}, {"float", "&kBuiltinFloat"},
            {"bool", "&kBuiltinBool"}, {"string", "&kBuiltinString"},
        };
        if (auto b = kBuiltin.find(auraName); b != kBuiltin.end()) return b->second;
        auto it = merger.typeIndex().find(auraName);
        if (it != merger.typeIndex().end()) return "&kTypeTable[" + std::to_string(it->second) + "]";
        auto ct = merger.containerIndex().find(auraName);   // 阶段 2 引入
        if (ct != merger.containerIndex().end())
            return "&kContainerTypeTable[" + std::to_string(ct->second) + "]";
        return "nullptr";   // 仅 void / 未知类型到此（调试期由 T7/T8 断言兜住）
    };
    // 参数表段偏移（前缀和）；params 为空 ⇒ "nullptr"
    auto paramRef = [&](const MetaSymbolRec& s) -> std::string {
        if (s.params.empty()) return "nullptr";
        auto it = merger.paramBase().find(&s);
        return it == merger.paramBase().end() ? "nullptr"
             : "kParamTable + " + std::to_string(it->second);
    };
```

> 为让「段偏移」由 `MetaMerger` 统一算（渲染期不重算前缀和），`MetaMerger` 增加三个**只读缓存**：
> `std::unordered_map<const MetaSymbolRec*, uint32_t> paramBase_;`、
> `const FieldInfo*` 侧用 `typeFieldBase_`（键 = `const MetaTypeRec*`）、
> `methodBase_`（键 = `const MetaTypeRec*`）。它们在 `finalize()` 末尾按 `symbols_` / `types_`
> 的**稳定地址**填充（`symbols_` / `types_` 已在 `finalize` 后不再改动 ⇒ 地址稳定）。
> `containerIndex()` 在阶段 2 第 6 步加入（本阶段返回空 map，用 `return {};` 的临时对象**不行**——
> 必须给一个**成员**空 map：`const std::unordered_map<std::string, uint32_t>& containerIndex() const;`
> 阶段 1 的实现为 `return containerIndex_;`，成员恒空）。

**修改 C**（`kSymbolTable` 行，`:203-217` 的循环体替换）：

```cpp
    o << "const SymbolInfo  kSymbolTable[] = {\n";
    for (const MetaSymbolRec& s : syms) {
        o << "    { " << lit(s.name) << ", " << lit(s.file) << ", " << s.defLine
          << ", " << symbolKindName(s.kind)
          << ", " << typeInfoRef(s.ownerName)                 // owner（方法 = 所属类型；函数 = nullptr）
          << ", " << paramRef(s) << ", " << s.params.size()   // params / paramCount
          << ", " << typeInfoRef(s.returnTypeName)            // returnType
          << ", " << symbolFlagsExpr(s.flags)
          << ", ";
        if (s.thunkName.empty())
            o << "nullptr },\n";
        else
            o << "&" << thunkRef(s.nsName, s.thunkName) << " },\n";
    }
    o << "};\n";
```

**修改 D**（`kTypeTable` 行，`:239-249` 的循环体替换——补 `fields` / `methods` / `typeParams`）：

```cpp
    o << "const TypeInfo    kTypeTable[]   = {\n";
    for (const MetaTypeRec& t : tys) {
        // D10：声明级 fields/methods/typeParams —— 非泛型 record 填 fields 段，泛型恒 0。
        const std::string fieldsRef =
            (t.isGeneric || t.fields.empty()) ? "nullptr"
            : "kFieldTable + " + std::to_string(fieldBaseOf(&t));
        const std::string fieldCount = (t.isGeneric || t.fields.empty()) ? "0" : std::to_string(t.fields.size());
        const bool hasMethods = !t.isGeneric && merger.hasMethods(t.name);
        const std::string methodsRef = hasMethods ? "kMethodTable + " + std::to_string(methodBaseOf(&t)) : "nullptr";
        const std::string methodCount = hasMethods ? std::to_string(merger.methodCountOf(t.name)) : "0";
        o << "    { " << lit(t.name) << ", static_cast<uint32_t>(" << typeKindExpr(t.kind)
          << "), nullptr, "
          << fieldsRef << ", " << fieldCount << ", "
          << methodsRef << ", " << methodCount << ", "
          << "nullptr, 0 },\n";   // typeParams：声明级恒 0（D10）；阶段 3 末尾补 auraName 列
    }
    o << "};\n";
```

> `fieldBaseOf` / `methodBaseOf` / `merger.hasMethods` / `merger.methodCountOf` 都是本阶段给
> `MetaMerger` 加的**只读查询**（键 = `const MetaTypeRec*`），它们在 `finalize()` 里算好：
> 字段段 = 按 `types_` 序、每个非泛型 record 的 `fields` 顺序拼接；
> 方法段 = 按 `types_` 序、每个类型把 `symbols_` 里 `ownerName == t.name` 的行**按声明序**拷贝。

**新增 E**（三张子表的定义段，插在 `o << "const uint32_t    kTypeCount     = ...";`（`:249`）之后）：

```cpp
    // ============================================================
    // feature-21 P8（B1）：三张子表（kParamTable / kFieldTable / kMethodTable）
    // ⚠️ 零长度数组非法 ⇒ 每张表为空时发**占位单条** + Count = 0（既有 kAnnotTable 先例）。
    // ⚠️ 顺序无关：三张表都用 `extern` 声明（meta.h），互相引用只出现在上面的表行里。
    // ============================================================
    {
        // ---- kParamTable ----
        std::ostringstream p;
        uint32_t pn = 0;
        for (const MetaSymbolRec& s : syms) {
            for (const ParamRec& pr : s.params) {
                p << "    { " << lit(pr.name) << ", " << typeInfoRef(pr.typeName)
                  << ", " << (pr.isGc ? "true" : "false")
                  << ", " << (pr.hasDefault ? "true" : "false") << " },\n";
                ++pn;
            }
        }
        if (pn == 0) {
            o << "const ParamInfo  kParamTable[] = { { nullptr, nullptr, false, false } };\n";
            o << "const uint32_t   kParamCount   = 0;\n";
        } else {
            o << "const ParamInfo  kParamTable[] = {\n" << p.str() << "};\n";
            o << "const uint32_t   kParamCount   = " << pn << ";\n";
        }
        // ---- kFieldTable ----
        std::ostringstream f;
        uint32_t fn = 0;
        for (const MetaTypeRec& t : tys) {
            if (t.isGeneric) continue;
            for (const FieldRec& fr : t.fields) {
                // offsetof 的 record 名 = C++ 命名空间 + safeName(类型名)；成员名 = safeName(字段名)
                //   （DeclGen.cpp:97 用 safeName(f.name) 生成成员 ⇒ 必须同源）。
                std::string q = t.nsName.empty() ? "" : (t.nsName + "::");
                q += CodeGenerator::safeName(t.name);
                f << "    { " << lit(fr.name) << ", " << typeInfoRef(fr.typeName)
                  << ", static_cast<uint32_t>(offsetof(" << q << ", "
                  << CodeGenerator::safeName(fr.name) << "))"
                  << ", " << (fr.isGcPointer ? "true" : "false") << " },\n";
                ++fn;
            }
        }
        if (fn == 0) {
            o << "const FieldInfo  kFieldTable[] = { { nullptr, nullptr, 0u, false } };\n";
            o << "const uint32_t   kFieldCount   = 0;\n";
        } else {
            o << "const FieldInfo  kFieldTable[] = {\n" << f.str() << "};\n";
            o << "const uint32_t   kFieldCount   = " << fn << ";\n";
        }
        // ---- kMethodTable：每类型一段 SymbolInfo（同 owner 连续；组内声明序）----
        std::ostringstream m;
        uint32_t mn = 0;
        for (const MetaTypeRec& t : tys) {
            if (t.isGeneric) continue;
            for (const MetaSymbolRec& s : syms) {
                if (s.kind != 1) continue;                 // SymbolKind::Method
                if (s.ownerName != t.name) continue;
                m << "    { " << lit(s.name) << ", " << lit(s.file) << ", " << s.defLine
                  << ", SymbolKind::Method, " << typeInfoRef(s.ownerName)
                  << ", " << paramRef(s) << ", " << s.params.size() << "u"
                  << ", " << typeInfoRef(s.returnTypeName)
                  << ", " << symbolFlagsExpr(s.flags) << ", ";
                if (s.thunkName.empty()) m << "nullptr },\n";
                else                     m << "&" << thunkRef(s.nsName, s.thunkName) << " },\n";
                ++mn;
            }
        }
        if (mn == 0) {
            o << "const SymbolInfo kMethodTable[] = { { nullptr, nullptr, 0u, SymbolKind::Method,"
                 " nullptr, nullptr, 0u, nullptr, 0u, nullptr } };\n";
            o << "const uint32_t   kMethodCount   = 0;\n";
        } else {
            o << "const SymbolInfo kMethodTable[] = {\n" << m.str() << "};\n";
            o << "const uint32_t   kMethodCount   = " << mn << ";\n";
        }
        // ---- kContainerTypeTable（阶段 2：容器/组合/泛型实例/匿名 record）----
        //   两遍：先发每条的「类型实参静态数组 + 实例字段静态数组」，再发表行（聚合初始化不能嵌套花括号）。
        std::ostringstream c;
        uint32_t cn = 0;
        for (const MetaTypeRec& t : merger.allContainerTypes()) {
            const uint32_t ci = cn;
            if (!t.typeParams.empty()) {
                o << "static const TypeInfo* const _ctp_" << ci << "[] = { ";
                for (size_t k = 0; k < t.typeParams.size(); ++k) {
                    if (k) o << ", ";
                    o << typeInfoRef(t.typeParams[k]);
                }
                o << " };\n";
            }
            if (!t.fields.empty()) {
                o << "static const FieldInfo _ctf_" << ci << "[] = {\n";
                for (const FieldRec& fr : t.fields) {
                    o << "    { " << lit(fr.name) << ", " << typeInfoRef(fr.typeName)
                      << ", static_cast<uint32_t>(offsetof(" << t.cppName << ", "
                      << CodeGenerator::safeName(fr.name) << "))"
                      << ", " << (fr.isGcPointer ? "true" : "false") << " },\n";
                }
                o << "};\n";
            }
            c << "    { " << lit(t.name) << ", static_cast<uint32_t>(" << typeKindExpr(t.kind) << ")"
              << ", nullptr"
              << ", " << (t.fields.empty() ? "nullptr" : ("_ctf_" + std::to_string(ci)))
              << ", " << t.fields.size()
              << ", nullptr, 0"
              << ", " << (t.typeParams.empty() ? "nullptr" : ("_ctp_" + std::to_string(ci)))
              << ", " << t.typeParams.size()
              << ", " << lit(t.auraQualifiedName) << " },\n";
            ++cn;
        }
        if (cn == 0) {
            o << "const TypeInfo  kContainerTypeTable[] = {"
                 " { nullptr, 0u, nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr } };\n";
            o << "const uint32_t  kContainerTypeCount   = 0;\n";
        } else {
            o << "const TypeInfo  kContainerTypeTable[] = {\n" << c.str() << "};\n";
            o << "const uint32_t  kContainerTypeCount   = " << cn << ";\n";
        }
        // ---- kAnnotFieldTable（阶段 2：Entry::metadata() 的投影，按 kAnnotTable 行序展开）----
        std::ostringstream af;
        uint32_t afn = 0;
        for (const auto& a : merger.annotations()) {
            for (uint32_t k = 0; k < a.fieldCount; ++k) {
                af << "    { " << lit(a.fieldNames[k]) << ", &kBuiltinString, 0u, false },\n";  // 注解值就是 string
                ++afn;
            }
        }
        if (afn == 0) {
            o << "const FieldInfo kAnnotFieldTable[] = { { nullptr, &kBuiltinString, 0u, false } };\n";
            o << "const uint32_t  kAnnotFieldCount   = 0;\n";
        } else {
            o << "const FieldInfo kAnnotFieldTable[] = {\n" << af.str() << "};\n";
            o << "const uint32_t  kAnnotFieldCount   = " << afn << ";\n";
        }
        // ---- kParamAsFieldTable（阶段 2：Entry::params() 的投影，按 kSymbolTable 行序展开）----
        std::ostringstream pf;
        uint32_t pfn = 0;
        for (const MetaSymbolRec& s : syms) {
            for (const ParamRec& pr : s.params) {
                pf << "    { " << lit(pr.name) << ", " << typeInfoRef(pr.typeName) << ", 0u, "
                   << (pr.isGc ? "true" : "false") << " },\n";
                ++pfn;
            }
        }
        if (pfn == 0) {
            o << "const FieldInfo kParamAsFieldTable[] = { { nullptr, nullptr, 0u, false } };\n";
            o << "const uint32_t  kParamAsFieldCount   = 0;\n";
        } else {
            o << "const FieldInfo kParamAsFieldTable[] = {\n" << pf.str() << "};\n";
            o << "const uint32_t  kParamAsFieldCount   = " << pfn << ";\n";
        }
    }
```

> `offsetof` 的成员名必须与 `DeclGen.cpp:97` 的 `safeName(f.name)` 输出逐字一致（同源调用，不手写拼名）。

> ⚠️ `CodeGenerator::safeName` 是 `static` public 成员（`CodeGen.cpp:1005` 定义、`CodeGen.h` public 段声明）。`MetaEmit.cpp` 已 include `CodeGen.h` ⇒ 可直接调。

**本阶段测试**：T7、T8、T9、T9b、T9c；**回归**：`test/rt/test_reflect.cpp` 的 9 字段 `TypeInfo` 聚合（阶段 3 加 `auraName` 后变 10 字段，尾字段省略合法 ⇒ 既有行不必逐个改，但 `test_reflect.cpp:57-60` 的 `kFakeInt` 需补一个 `nullptr` 或保持省略——**保持省略**，零改动）。

**本阶段出口**：三张表非空且计数正确；External 模式 `aura.meta.cpp` 可独立编译；全量 **1848 + 5**。

> **风险**：`offsetof` 在 Inline 模式同 TU 可见（record 定义就在上方），无需 include；`-Winvalid-offsetof` 的 push/pop 在 `renderTables` 外层（`emitMetaImpl`）包住整个表段，Inline 模式由 `emitTablesInline` 不包 pragma —— 因为 Inline 模式的 record 与表同 TU，且该警告在 `-w` 下不致命。**统一做法**：两个入口都包 pragma（把 push/pop 也加进 `emitTablesInline`，与 `emitMetaImpl` 同款），避免模式间行为分叉。

---

### 阶段 2：B2 reflect 类型族 + `Any` v2

**目标**：运行期 `reflect` 库对齐规范 §10.2；`Any` 成为「类型已知统一表示」（A1–A4）。

**前置门禁**：阶段 1 已提交（`kParamTable` 等 extern 契约 + 内置 4 标量导出）。

**文件清单**：`runtime/builtin/reflect.h/.cpp`、`runtime/gc/ptr_layout.h`（**新建**）、`runtime/builtin/array.tcc`、`runtime/builtin/optional.h`、`runtime/meta.h`、`runtime/builtin/reflect_tables.cpp`、`src/Sema/SemType.h/.cpp`、`src/Sema/BuiltinRegistry.h`、`src/Sema/Assignability.cpp`、`src/Sema/SemTypeUtils.cpp`、`src/Sema/Checker/ExprInfer.cpp`、`src/CodeGen/TypeMap.cpp`、`src/CodeGen/ExprGen.cpp`、`src/CodeGen/StmtLet.cpp`、`src/CodeGen/DeclFun.cpp`、`src/CodeGen/StmtControl.cpp`、`src/CodeGen/CodeGen.h/.cpp`、`src/CompileTime/Evaluator.cpp`、`builtins/reflect.aurai`、`test/rt/test_reflect.cpp`。

#### 2.1 `runtime/gc/ptr_layout.h`（新建）

```cpp
#pragma once
// ============================================================
// runtime/gc/ptr_layout.h — feature-21 Phase 8
//
// 值类型内 GC 指针布局的统一 trait（接口视图 / Any / 将来 Variant 共用）。
// 目的：ArrayChunk<T>::desc() / Optional<T>::desc() 各加一条 `GcPtrLayout<T>::count > 0`
//   分支，用统一公式拿「值内 GC 指针的子偏移」，不再三处各写一套。
//
// ⚠️ 本头**只放主模板**：具体特化（Any）写在它的定义处（runtime/builtin/reflect.h），
//   因为特化需要完整类型。模板特化在实例化点可见即可 ⇒ array.tcc/optional.h 只 include
//   本头（不 include reflect.h），`Array<Any>` / `Optional<Any>` 在用户代码里实例化时
//   特化已声明。
// ============================================================
#include <cstddef>

namespace aura_rt {

template <class T>
struct GcPtrLayout {
    static constexpr size_t count = 0;
    static constexpr const size_t* offsets() { return nullptr; }
};

} // namespace aura_rt
```

#### 2.2 `runtime/builtin/reflect.h`：`Any` 四类 + 静态工厂 + `GcPtrLayout<Any>` + 新 API

**修改 A**（`Any` 整块，替换 `:57-67`）：

```cpp
// K6 ①：`Any` 是**运行期值**（可进 GC 堆），**不是**句柄视图。
// feature-21 P8（A2/A3）：四类表示 + 首次定型；union 三通道对齐 `CallArg::Kind`（callable.h:114）。
struct Any {
    enum class Kind : uint8_t { I64, F64, Ptr, Nonev };
    const meta::TypeInfo* type_ = nullptr;   // 首次定型后恒非空（动态 Any 定型前为 nullptr）
    Kind kind = Kind::Nonev;
    union { int64_t i; double f; GcObject* p; } v{};

    Type type() const;
    // ---- 读取面（A3）：按 kind 取值，不做跨 kind 转换（禁止静默当 int）----
    int64_t  as_int() const;
    double   as_float() const;
    GcObject* as_ptr() const;
    GcString* as_string() const;   // Ptr + type_ == &meta::kBuiltinString ⇒ (GcString*)v.p；否则空串
    // ---- 构造面（测试与 runtime 内部统一入口；避免 union 聚合初始化在各处各写一遍）----
    static Any of_int(const meta::TypeInfo* t, int64_t x) {
        Any a; a.type_ = t; a.kind = Kind::I64; a.v.i = x; return a;
    }
    static Any of_float(const meta::TypeInfo* t, double x) {
        Any a; a.type_ = t; a.kind = Kind::F64; a.v.f = x; return a;
    }
    static Any of_ptr(const meta::TypeInfo* t, GcObject* x) {
        Any a; a.type_ = t; a.kind = Kind::Ptr; a.v.p = x; return a;
    }
    static Any none(const meta::TypeInfo* t) {
        Any a; a.type_ = t; a.kind = Kind::Nonev; a.v.i = 0; return a;
    }
};
```

**修改 B**（文件末尾、`} // namespace aura_rt::reflect` **之后**追加特化）：

```cpp
} // namespace aura_rt::reflect

// ============================================================
// feature-21 P8（P0-2 / design §4.1）：GcPtrLayout<Any> 特化
// ⚠️ 必须在此处（Any 定义之后）：array.tcc / optional.h 的模板在实例化点才查特化。
// ============================================================
namespace aura_rt {
template <>
struct GcPtrLayout<reflect::Any> {
    static constexpr size_t kOff[1] = { offsetof(reflect::Any, v.p) };
    static constexpr size_t count = 1;
    static constexpr const size_t* offsets() { return kOff; }
};
} // namespace aura_rt
```

**修改 C**（`Field` / `Entry` 扩展；`Type` 已够用）：

```cpp
// Field（:22-27）不变 —— `type()` 已在阶段 1 之后返回真 TypeInfo。
// Entry（:50-55）追加 4 个视图方法 + 字段值读取：
struct Entry {
    uint8_t  indexKind = 0;
    uint32_t index = 0;
    GcString* name() const;
    GcString* kind() const;
    // ---- feature-21 P8（P1-3 / F13）：消费 AnnotEntry 的字段名/值 ----
    Array<Field>* metadata() const;     // 挂载字段（type = &kBuiltinString —— 注解字段值在 Aura 侧就是 string）
    Array<Field>* params() const;       // 符号形参（复用 kParamTable）
    Optional<Type>* ret() const;        // 返回类型（void ⇒ none）
    Optional<Type>* owner() const;      // 方法所属类型（函数 ⇒ none）
};
```

**修改 D**（公共 API 追加，`:78-86` 之后）：

```cpp
// feature-21 P8（P0-3 / P1-4）：运行期 TypeInfo 查找（装箱点用；index 在生成期未知）
//   查找面 = kBuiltinTypes（4 标量）→ kContainerTypeTable → kTypeTable（两轮：bit10 优先）
//   兜底 = Debug 《cassert》assert / Release 静态 kUnknownTypeInfo（design §7）
const meta::TypeInfo* typeInfoOf(std::string_view name);
// feature-21 P8（P2-4）：invoke 的接收者槽位约定 —— args[0] = 接收者（与 meta.h:72-73 一致）
//   （签名不变，语义写在这里；实现在 .cpp）
```

> `reflect.h` 顶部需 `#include <string_view>` 与 `#include "gc/ptr_layout.h"`。

#### 2.3 `runtime/builtin/reflect.cpp`：`typeByName` 扩容器表 + `typeInfoOf` + `invoke` 放开四类

**修改 A**（`typeByName`，`:49-64` 追加第三循环 + 二级匹配）：

```cpp
const meta::TypeInfo* typeByName(std::string_view n) {
    for (const BuiltinTypeRow& r : kBuiltinTypes)          // K1：内建类型先命中
        if (n == r.name) return r.info;
    // D31：先查 bit10（#type 视图），再查运行期类型
    for (uint32_t i = 0; i < meta::kTypeCount; ++i) {
        const meta::TypeInfo* ti = meta::kTypeTable + i;
        if (ti->name && n == ti->name
            && (static_cast<uint32_t>(ti->kind) & static_cast<uint32_t>(meta::TypeKindBits::CompileTime)))
            return ti;
    }
    // feature-21 P8（P1-4）：容器/组合/泛型实例/匿名 record
    for (uint32_t i = 0; i < meta::kContainerTypeCount; ++i) {
        const meta::TypeInfo* ti = meta::kContainerTypeTable + i;
        if (ti->name && n == ti->name) return ti;
    }
    for (uint32_t i = 0; i < meta::kTypeCount; ++i) {
        const meta::TypeInfo* ti = meta::kTypeTable + i;
        if (ti->name && n == ti->name) return ti;
    }
    // ⚠️ **本阶段（阶段 2）到此为止**：`auraName`（D11）在阶段 3 第 5 步才追加到 `TypeInfo`，
    //   这里**不得**引用 `ti->auraName`（否则阶段 2 单独提交时编译失败，见 §1.12 R-9 与终审 P0-6）。
    //   阶段 3 第 5 步会在 `return nullptr;` 之前补两个「限定名」循环（本稿在该步给出替换文本）。
    return nullptr;
}
```

> `TypeInfo` 的末位字段是 `const char* auraName`（§2 3.10），按**字段**访问（`ti->auraName`，无括号）。

**修改 B**（匿名 namespace 末尾、`} // namespace` 之前追加 `kUnknownTypeInfo` 与 `typeInfoOf` 的实现）：

```cpp
// 文件顶部（与既有 #include <string> 同处）：
#include <cassert>   // 项目**没有** AURA_ASSERT / AURA_CHECK 宏（2026-12-03 全仓 grep 实证）

// feature-21 P8（P1-3 / design §7）：typeInfoOf 的兜底 —— **静态**、长存、name 非空。
// 语义：正常路径永不命中；命中 = 收集面遗漏 = 编译器内部 bug。
const meta::TypeInfo kUnknownTypeInfo = {
    "<unknown>", 0u, nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr
};
// ⚠️ 字段数按 §1.12 的 R-9 约定：上面 10 值是阶段 3 完成后的形态；**阶段 2 单独提交时去掉末位 `nullptr`**（9 值）。
```

```cpp
// 公共入口（reflect.h 声明）：一个查找逻辑、两个入口（P1-4 第 2 点）
const meta::TypeInfo* typeInfoOf(std::string_view name) {
    const meta::TypeInfo* ti = typeByName(name);
    if (ti) return ti;
    // Debug：标准 assert（<cassert>；**不依赖**项目自定义宏）；Release：返回静态未知条目（不静默合成、不崩）
#ifndef NDEBUG
    assert(false && "Any packing site not collected");
#endif
    return &kUnknownTypeInfo;
}
```

> **为什么不用 `AURA_DEBUG` / `AURA_ASSERT`**：`AURA_DEBUG` 只出现在 `src/` 的少量 `#ifdef`（`AstWalk.h:190`、`ExpandConst.cpp:341`），**全仓没有** `AURA_ASSERT` / `AURA_CHECK` / `AURA_VERIFY` 的定义（2026-12-03 grep 实证）。用标准 `<cassert>` 的 `assert` + `#ifndef NDEBUG` 是唯一无需新增基础设施的写法；`runtime/` 既有构建未定义 `NDEBUG` ⇒ Debug 构建生效、Release（`-DNDEBUG`）走静态兜底。

**修改 C**（`callable`，`:144-147`：判定不变，注释更新为「生产者 = 阶段 2 的 Fun 容器条目」）。

**修改 D**（`invoke`，`:149-178` 整块替换 —— 四类实参 + method 接收者 + 四类结果）：

```cpp
Any invoke(const Entry& entry, const Array<Any>* args) {
    if (entry.indexKind != 0 || entry.index >= meta::kSymbolCount)
        throw make_type_error("reflect.invoke: entry is not callable");
    const meta::SymbolInfo* sym = symbolAt(entry.index);
    if (!sym || !sym->materialize)
        throw make_type_error("reflect.invoke: symbol is not materializable");
    const uint32_t argcIn = args ? static_cast<uint32_t>(args->length) : 0;
    // P2-4：方法条目 ⇒ args[0] = 接收者（与 meta.h:72-73 的 recvOrNull[0] 一致）
    const bool isMethod = (sym->kind == meta::SymbolKind::Method);
    if (isMethod && argcIn == 0)
        throw make_type_error("reflect.invoke: method entries need a receiver as args[0]");
    constexpr size_t kMaxInvokeArgs = 16;
    const uint32_t argc = argcIn - (isMethod ? 1u : 0u);
    if (argc > kMaxInvokeArgs) throw make_type_error("reflect.invoke: too many arguments");
    CallArg argv[kMaxInvokeArgs]{};
    for (uint32_t i = 0; i < argc; ++i) {
        const Any& a = (*args)[i + (isMethod ? 1u : 0u)];
        // K6 ②：禁止「未知类型」的 Any 进 invoke
        if (!a.type_)
            throw make_type_error("reflect.invoke: Any without a known type is forbidden");
        switch (a.kind) {                              // P2-2：按 Kind 分派，不再一律 asInt
            case Any::Kind::I64:  argv[i] = CallArg::of(a.v.i); break;
            case Any::Kind::F64:  argv[i] = CallArg::of(a.v.f); break;
            case Any::Kind::Ptr:  argv[i] = CallArg::of(a.v.p); break;
            case Any::Kind::Nonev: argv[i] = CallArg::none();   break;
        }
    }
    // 接收者：materialize(recvOrNull) 的非空分支（接收者放 recvOrNull[0]）
    CallableErased* e = nullptr;
    if (isMethod) {
        const Any& r = (*args)[0];
        if (r.kind != Any::Kind::Ptr || !r.v.p)
            throw make_type_error("reflect.invoke: method receiver must be a non-null object");
        CallArg recv[1];
        recv[0] = CallArg::of(r.v.p);
        e = sym->materialize(recv);
    } else {
        e = sym->materialize(nullptr);
    }
    if (!e) throw make_type_error("reflect.invoke: materialize returned null");
    const CallArg result = e->invokeErased(e, argv, argc);
    // P1-1/P2-2：结果按 Kind 分派（Four-way）；返回类型以 sym->returnType 为准，
    //   缺失 ⇒ 按 kind 取对应内置标量（可推断类型，K6③）。
    switch (result.kind) {
        case CallArg::Kind::I64:
            return Any::of_int(sym->returnType ? sym->returnType : &meta::kBuiltinInt, result.v.i);
        case CallArg::Kind::F64:
            return Any::of_float(sym->returnType ? sym->returnType : &meta::kBuiltinFloat, result.v.f);
        case CallArg::Kind::Ptr:
            return Any::of_ptr(sym->returnType, result.v.p);
        case CallArg::Kind::Nonev:
            return Any::none(sym->returnType ? sym->returnType : &meta::kBuiltinInt);
    }
    throw make_type_error("reflect.invoke: unknown result kind");
}
```

> `CallArg::none()` 与 `CallArg::of(...)` 三个重载、`v.i/v.f/v.p` 均按 `callable.h:114` 契约（四个 `Kind`）；实施前用 `grep -n "struct CallArg" -A 20 runtime/builtin/callable.h` 复核三处重载名与字段名（**本稿按仓库既有用法 `CallArg::of(x)` / `CallArg::none()` 书写**，见 `reflect.cpp:167` 现有调用）。

**修改 E**（新增 `Entry::metadata/params/ret/owner` 与 `Any::as_*`）：

> **结构约束**：`Field` 持有 `const meta::FieldInfo*`（`reflect.h:22-27`），而 `AnnotEntry::fieldNames` 是 `const char* const*`、`SymbolInfo::params` 是 `const ParamInfo*` ⇒ **都不能**直接喂 `Field`。故本阶段新增**两张长存的投影表**（`FieldInfo` 4 字段，全部由 `renderTables` 渲染）：
>
> ```cpp
> // runtime/meta.h（阶段 2 追加）
> extern const FieldInfo kAnnotFieldTable[];  extern const uint32_t kAnnotFieldCount;
> extern const FieldInfo kParamAsFieldTable[]; extern const uint32_t kParamAsFieldCount;
> ```
>
> - `kAnnotFieldTable`：按 `kAnnotTable` 行序展开每条注解的字段，行 = `{ name, &kBuiltinString, 0u, false }`（注解字段值在 Aura 侧**就是 `string`**——`AnnotEntry.fieldValues` 存的是原值文本 ⇒ 用 `&kBuiltinString` 而不是 `nullptr`，`Field.type().name()` 因此可读为 `"string"`；这是**补齐**而非降级）。
> - `kParamAsFieldTable`：按 `kSymbolTable` 行序展开每个符号的形参，行 = `{ name, type, 0u, is_gc }`（`offset` 对形参无意义 ⇒ 0）。

```cpp
// reflect.cpp：匿名 namespace 内的两张投影表的前缀和（规模小，线性扫）
uint32_t annotFieldBase(uint32_t annotIdx) {
    uint32_t base = 0;
    for (uint32_t i = 0; i < annotIdx && i < meta::kAnnotCount; ++i) base += meta::kAnnotTable[i].fieldCount;
    return base;
}
uint32_t paramAsFieldBase(uint32_t symIdx) {
    uint32_t base = 0;
    for (uint32_t i = 0; i < symIdx && i < meta::kSymbolCount; ++i) {
        const meta::SymbolInfo* s = meta::kSymbolTable + i;
        if (s->params) base += s->paramCount;
    }
    return base;
}
```

```cpp
// reflect.cpp：Entry 的四件套
Array<Field>* Entry::metadata() const {
    auto* arr = Array<Field>::make(0);
    if (indexKind != 0) return arr;                       // 类型条目无挂载字段
    for (uint32_t i = 0; i < meta::kAnnotCount; ++i) {
        const meta::AnnotEntry& a = meta::kAnnotTable[i];
        if (a.indexKind != 0 || a.index != index) continue;
        const uint32_t base = annotFieldBase(i);
        for (uint32_t k = 0; k < a.fieldCount; ++k) {
            const uint32_t at = base + k;
            if (at < meta::kAnnotFieldCount) arr->append(Field{&meta::kAnnotFieldTable[at]});
        }
    }
    return arr;
}
Array<Field>* Entry::params() const {
    auto* arr = Array<Field>::make(0);
    if (indexKind != 0 || index >= meta::kSymbolCount) return arr;
    const meta::SymbolInfo* s = symbolAt(index);
    if (!s || !s->params) return arr;
    const uint32_t base = paramAsFieldBase(index);
    for (uint32_t i = 0; i < s->paramCount; ++i) {
        const uint32_t at = base + i;
        if (at < meta::kParamAsFieldCount) arr->append(Field{&meta::kParamAsFieldTable[at]});
    }
    return arr;
}
Optional<Type>* Entry::ret() const {
    if (indexKind != 0 || index >= meta::kSymbolCount) return make_none<Type>();
    const meta::SymbolInfo* s = symbolAt(index);
    if (!s || !s->returnType) return make_none<Type>();
    return make_optional(Type{s->returnType});
}
Optional<Type>* Entry::owner() const {
    if (indexKind != 0 || index >= meta::kSymbolCount) return make_none<Type>();
    const meta::SymbolInfo* s = symbolAt(index);
    if (!s || !s->owner) return make_none<Type>();
    return make_optional(Type{s->owner});
}
```

> 两张投影表的顺序**必须**与 `kAnnotTable` / `kSymbolTable` 同源：`renderTables` 按同一循环序逐条展开 ⇒ 前缀和即上面的 `annotFieldBase` / `paramAsFieldBase`（无第二套顺序）。

```cpp
// reflect.cpp：Any 的读取面（A3：不做跨 kind 转换，禁止静默当 int）
int64_t  Any::as_int()   const { return kind == Kind::I64 ? v.i : 0; }
double   Any::as_float() const { return kind == Kind::F64 ? v.f : 0.0; }
GcObject* Any::as_ptr()  const { return kind == Kind::Ptr ? v.p : nullptr; }
GcString* Any::as_string() const {
    // 只有「Ptr 通道 + 类型是内置 string」才转型；其余返回空串（与 as_int/as_float 的默认值语义一致）
    return (kind == Kind::Ptr && type_ == &meta::kBuiltinString)
               ? static_cast<GcString*>(v.p)
               : GcString::make("");
}
// 运行期 type_of（规范 §10.3：由值探类型；Phase 8 的值形态 = Any，任意值经隐式装箱进入）
Type type_of(const Any& v) { return Type{v.type_}; }
```

> `params()` / `ret()` / `owner()` 的**投影渲染**与三张子表同批（`renderTables` 的 `kParamAsFieldTable` 段、`kAnnotFieldTable` 段）；`reflect.cpp` 只做查表（上面已给完整实现）。

#### 2.4 `runtime/builtin/array.tcc` / `optional.h`：`GcPtrLayout` 分支

**修改 A**（`array.tcc`，插在 `} else if constexpr (is_iface_view_v<T>) { ... return d; }`（`:913`）之后、`} else {`（`:914`）之前）：

```cpp
    } else if constexpr (GcPtrLayout<T>::count > 0) {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
        // feature-21 P8（P0-2）：值类型内含 GC 指针（Any / 将来的 Variant）——
        // 元素是值，但元素内第 0 个子偏移是 GC 指针（GcPtrLayout<T>::offsets()[0]）。
        // 与 is_iface_view 分支同模式：isPtrArray=false + elemGCOffset=子偏移。
        static const InlineArrayField inlineFields[] = {
            { sizeof(ArrayChunk), offsetof(ArrayChunk, used), false,
              static_cast<uint32_t>(sizeof(T)),
              static_cast<int32_t>(GcPtrLayout<T>::offsets()[0]) }
        };
        static const TypeDescriptor d = {
            sizeof(ArrayChunk) + AURA_ARRAY_CHUNK_CAP * sizeof(T),
            2, ptrOffsets,
            1, inlineFields
        };
#pragma GCC diagnostic pop
        return d;
```

**修改 B**（`optional.h`，插在 `is_iface_view_v<T>` 分支（`:40-51`）之后、`else`（`:52`）之前）：

```cpp
        } else if constexpr (GcPtrLayout<T>::count > 0) {
            // feature-21 P8（P0-2）：值类型内含 GC 指针（Any）——value_ 起始 + 子偏移
            static const size_t offsets[] = {
                offsetof(Optional<T>, value_) + GcPtrLayout<T>::offsets()[0]
            };
            static const TypeDescriptor d = {
                sizeof(Optional<T>), 1, offsets, 0, nullptr, nullptr
            };
            return d;
```

> `optional.h` 需 `#include "../gc/ptr_layout.h"`；`array.tcc` 需 `#include "../gc/ptr_layout.h"`（按 `array.tcc` 既有 include 风格补）。

#### 2.5 `src/Sema/SemType.h/.cpp`：`AnySemType`

**新增**（`SemType.h`，`EnumSemType` 之后）：

```cpp
// feature-21 P8（A1/A2）：Any 的语义类型。inner 非空 = 编译期已推导；空 = 动态（首次定型）。
struct AnySemType : SemType {
    std::unique_ptr<SemType> inner;
    [[nodiscard]] bool equals(const SemType& other) const override;
    [[nodiscard]] std::string toString() const override;
    [[nodiscard]] std::unique_ptr<SemType> clone() const override;
};
```

**实现**（`SemType.cpp`，与既有 `EnumSemType` 三件套同风格）：

```cpp
bool AnySemType::equals(const SemType& other) const {
    auto* o = dynamic_cast<const AnySemType*>(&other);
    if (!o) return false;
    if (!inner || !o->inner) return !inner && !o->inner;   // 都空 ⇒ 等；一空一非空 ⇒ 不等
    return inner->equals(*o->inner);
}
std::string AnySemType::toString() const { return inner ? ("Any<" + inner->toString() + ">") : "Any"; }
std::unique_ptr<SemType> AnySemType::clone() const {
    auto n = std::make_unique<AnySemType>();
    if (inner) n->inner = inner->clone();
    return n;
}
```

#### 2.6 `src/Sema/BuiltinRegistry.h`：`Any` 保持不透明（零改动）

`{"Any", {"Any", false, true, BuiltinPrim::Other, "aura_rt::reflect::Any"}}`（`:302`）**不动**——`AnySemType` 由 Sema 在 `semTypeFromAuraName` 特判产生（与 `Callable` 同款，见 `:290-295` 的注释）。

#### 2.7 `src/Sema/Assignability.cpp` / `SemTypeUtils.cpp` / `ExprInfer.cpp`：`AnySemType` 波及面

**Assignability.cpp**（`isAssignable` 开头，`any` 规则优先级最高）：

```cpp
    // feature-21 P8（A4）：T → Any 恒真（任何类型都能装箱）；Any → T 按 inner（空则放行，
    // 运行期校验 —— A2）。必须放最前：否则 Any 会落到「其他类型不能满足」的兜底。
    if (auto* targetAny = dynamic_cast<const AnySemType*>(&target)) {
        if (auto* src = dynamic_cast<const AnySemType*>(&source)) {
            if (!targetAny->inner || !src->inner) return true;   // 动态一侧放行
            return isAssignable(*targetAny->inner, *src->inner);
        }
        return true;                                              // T → Any
    }
    if (auto* sa = dynamic_cast<const AnySemType*>(&source)) {
        if (!sa->inner) return true;                              // 动态 Any → T：运行期校验
        return isAssignable(target, *sa->inner);                  // A1：静态 inner 判
    }
```

> 注意 `auto* targetAny = ...` 必须写在 `if` 的初始化位（上面已给）；不要写成 `dynamic_cast` 重复两次。

**SemTypeUtils.cpp**：
- `containsUnboundGenericParam`：`AnySemType` ⇒ 递归 `inner`（空 ⇒ false）。
- `applyGenericMap`：`AnySemType` ⇒ 克隆并递归替换 `inner`。
- `callableOriginsFromType`（`:633-639`）**不得**把 `AnySemType` 当 erased（它不在该函数的输入面 —— `Any` 不是可调用值；保持零改动，但加一行注释说明）。

**ExprInfer.cpp**：`let` 声明、形参、返回、数组字面量、`RecordExpr` 字段的推断写入点 —— `Any` 标注时产生 `AnySemType{inner = 初始化器推断}`：

```cpp
// 在 let 的标注处理处（decl.type 命中 NamedType "Any"）：
//   decl.inferredType = make_unique<AnySemType>();
//   inner = init 推断类型（可为空）；**D1.1 铁律**：含未绑定泛型 ⇒ inner 必须置空（动态 Any）：
//   if (initType && containsUnboundGenericParam(*initType)) inner = nullptr;
//   （否则 anyTypeNameOf 会返回 "T"，typeInfoOf("T") 命中 kUnknownTypeInfo —— 终审 P1-3）
```

#### 2.8 `src/CodeGen`：装箱与替换

**A1（声明点替换）** —— `mapSemType`（`TypeMap.cpp:506`）新增：

```cpp
    if (auto* a = dynamic_cast<const AnySemType*>(&semType)) {
        // A1：能推断 ⇒ **不生成 Any**，直接用 inner 的 C++ 类型（零成本）
        // A2：推断不出 ⇒ 运行期 Any 值
        return a->inner ? mapSemType(*a->inner) : std::string("aura_rt::reflect::Any");
    }
```

**A2（使用点装箱）** —— 新增两个 `CodeGenerator` 成员（`CodeGen.h` 的 `public:` 段声明、`ExprGen.cpp` 定义）：

```cpp
// CodeGen.h（public 段，genExpr 附近）
    // feature-21 P8（A2）：SemType → Aura 类型名（typeInfoOf 的键；与容器表的去重键同源）
    static std::string anyTypeNameOf(const SemType& t);
    // feature-21 P8（A2）：把 <exprValue> 装箱成 Any（按 inner 的 C++ 类别选 Kind）
    std::string genAnyBoxing(const SemType& inner, const std::string& exprValue);
```

```cpp
// ExprGen.cpp
std::string CodeGenerator::anyTypeNameOf(const SemType& t) {
    if (auto* r = dynamic_cast<const RecordSemType*>(&t)) return r->canonicalName;
    if (auto* e = dynamic_cast<const EnumSemType*>(&t))
        return e->canonicalName.empty() ? e->name : e->canonicalName;
    if (auto* p = dynamic_cast<const PrimSemType*>(&t)) {
        switch (p->kind) {
            case PrimSemType::Int:    return "int";
            case PrimSemType::Float:  return "float";
            case PrimSemType::Bool:   return "bool";
            case PrimSemType::String: return "string";
        }
    }
    if (auto* l = dynamic_cast<const ListSemType*>(&t))
        return "Array<" + anyTypeNameOf(*l->elementType) + ">";
    if (auto* o = dynamic_cast<const OptionalSemType*>(&t))
        return "Optional<" + anyTypeNameOf(*o->elementType) + ">";
    return t.toString();          // 联合/泛型实例：toString 与 kContainerTypeTable 的去重键同源
}

std::string CodeGenerator::genAnyBoxing(const SemType& inner, const std::string& v) {
    const std::string name = anyTypeNameOf(inner);
    const std::string ti =
        "aura_rt::reflect::typeInfoOf(\"" + escapeStringLiteral(name) + "\")";
    if (auto* p = dynamic_cast<const PrimSemType*>(&inner)) {
        if (p->kind == PrimSemType::Int || p->kind == PrimSemType::Bool)
            return "aura_rt::reflect::Any::of_int(" + ti + ", " + v + ")";
        if (p->kind == PrimSemType::Float)
            return "aura_rt::reflect::Any::of_float(" + ti + ", " + v + ")";
        return "aura_rt::reflect::Any::of_ptr(" + ti + ", static_cast<aura_rt::GcObject*>(" + v + "))";
    }
    if (isHeapSemType(&inner) || isIfaceView(&inner))
        return "aura_rt::reflect::Any::of_ptr(" + ti + ", static_cast<aura_rt::GcObject*>(" + v + "))";
    // 含堆联合（Variant*）也落 Ptr 通道（Variant 派生 GcObject）
    if (dynamic_cast<const UnionSemType*>(&inner))
        return "aura_rt::reflect::Any::of_ptr(" + ti + ", static_cast<aura_rt::GcObject*>(" + v + "))";
    // 值语义 enum：`_Tag` 是不可直接转 int 的壳 struct（`struct Color { _Tag _tag; }`）
    //   ⇒ 必须取 `_tag` 成员再转（直接 static_cast<int64_t>(v) 编不过，终审 P1-2）。
    if (dynamic_cast<const EnumSemType*>(&inner))
        return "aura_rt::reflect::Any::of_int(" + ti + ", static_cast<int64_t>((" + v + ")._tag))";
    // 其余（None 等）：Any 只有三条通道 ⇒ 走 Ptr 的 nullptr（`typeInfoOf` 仍带类型名）
    return "aura_rt::reflect::Any::of_ptr(" + ti + ", nullptr)";
}
```

**调用点**（`genExpr` 的「目标位要求 `Any`」处，两类）：

```cpp
    // ① 实参位（invoke 的 [Any] 形参 / Callable 的 Any 参数）：
    //    inner 非空 ⇒ genAnyBoxing(*inner, genExpr(实参))
    //    inner 空   ⇒ 直接 genExpr(实参)（运行期 Any 值透传）
    // ② 返回位：return 的 Any 分支（见 2.8 的 genReturnStmt 段）
```

**`genTypeDescriptor` 的 Any 字段**（`DeclGen.cpp` 的 `ptrFields` 收集处追加分支 + `TypeMap.cpp:716-724` 的渲染扩展）：

```cpp
// DeclGen.cpp（:104 的 isIfaceViewTypeName 分支之后）
        } else if (cppType == "aura_rt::reflect::Any") {
            // feature-21 P8（P0-2）：record 含 Any 字段 ⇒ 追加子偏移（随 record 活，不加根）
            // 编码 "f+<CppType>#<memberPath>"：渲染为 offsetof(Rec,f) + offsetof(<CppType>, <memberPath>)
            ptrFields.push_back(safeName(f.name) + "+" + cppType + "#v.p");
        }
```

```cpp
// TypeMap.cpp（:717-723 的 if/else 展开处替换）
                if (plus != std::string::npos) {
                    const std::string tail = pf.substr(plus + 1);
                    const auto hash = tail.find('#');
                    if (hash == std::string::npos) {
                        // 既有语义：视图 self 子偏移
                        cpp << "offsetof(" << fullName << ", " << pf.substr(0, plus)
                            << ") + offsetof(" << tail << ", self)";
                    } else {
                        // feature-21 P8：任意成员路径（Any 的 v.p）
                        cpp << "offsetof(" << fullName << ", " << pf.substr(0, plus)
                            << ") + offsetof(" << tail.substr(0, hash) << ", "
                            << tail.substr(hash + 1) << ")";
                    }
                } else {
                    cpp << "offsetof(" << fullName << ", " << pf << ")";
                }
```

**`src/CodeGen/StmtLet.cpp:41` 的栈上 Any 根**（Ref 模式）：

```cpp
// 在 :746-780 的五分支链**之后**（不是分支内部）插入：
    // feature-21 P8（P0-2 第三路径）：静态类型 Any 的局部变量 —— `v.p` 是 GC 指针，
    //   声明后立刻发 Ref 模式根（gc.h:92 `GcRootHandle(T& ref)`；ptr_ref_ 指向 Any::v.p 的
    //   地址 ⇒ 之后 `a = <新 Any>` 改同一地址，GC 读到新值）。
    //   A1 已替换成具体类型的场景不产生 Any ⇒ 本处只在真出现 Any 时发。
    if (!init.empty() && type == "aura_rt::reflect::Any") {
        writeLine(cpp, "aura_rt::GcRootHandle<aura_rt::GcObject*> _any_h_"
                  + std::to_string(recordAllocCounter_++) + "(" + varName + ".v.p);");
    }
```

**`src/CodeGen/DeclFun.cpp:211-222` 的 Any 形参根**：

```cpp
// 形参 for 循环内，与 isGcPointerType / isIfaceViewTypeName 同级追加分支：
        if (ptype == "aura_rt::reflect::Any") {
            out << "  aura_rt::GcRootHandle<aura_rt::GcObject*> _any_p_" << varName
                << "(" << varName << ".v.p);\n";
        }
```

**`src/CodeGen/StmtControl.cpp:28` 的 Any 返回值根**（在「普通 return 表达式」的生成分支里判定 `currentReturnCppType_ == "aura_rt::reflect::Any"`）：

```cpp
// 生成的文本形态（不是手写 C++）：
//   aura_rt::reflect::Any __ret = <expr>;
//   aura_rt::GcRootHandle<aura_rt::GcObject*> __gcroot_ret(__ret.v.p);
//   return __ret;
```

**闭包捕获 Any 的根**（`src/CodeGen/ExprClosure*.cpp` 的闭包工厂）：对捕获成员发 `GcRootHandle<GcObject*>(__closure-><member>.v.p)`——落点与既有「Value 模式 Global」同处；T16b 覆盖。

#### 2.8-A `Any` 槽的 GC 扫描契约（D13，阶段 2 补批 3）

> **背景（主 Agent 独立复现）**：`Any` 装 int/float 后进 GC 堆（record 字段 / `Array<Any>` / `Optional<Any>` / 闭包捕获槽），`gc_force()` 时把 union `v.p` 那 8 字节（`42` / `2.5` 的位模式）当 `GcObject*` 解引用 ⇒ **exit `0xC0000005`**。
> 根因：§2.8 的旧编码把 `v.p` **子偏移**塞进 `ptrFieldOffsets`；`TypeDescriptor` 无类型信息 ⇒ 无条件解引用。**内部编码 `"f+Any#v.p"` 一并退役**（`grep -rn "#v.p"` 仅剩 `change.md` 历史记录）。

**(a) `runtime/types.h` 结构扩展（已落地）**

```cpp
struct InlineArrayField {
    uint32_t offset;
    uint32_t lengthOffset;
    bool     isPtrArray;
    uint32_t elemStride;
    int32_t  elemGCOffset;
    int32_t  elemAnyKindOffset = -1;  // D13：>=0 ⇒ 元素是 Any，kind 字段在元素内的偏移
    int32_t  elemAnyPtrOffset  = -1;  // D13：>=0 ⇒ 同上，v.p 在元素内的偏移
};                                    // 28B

struct TypeDescriptor {
    uint32_t        size;
    uint32_t        ptrFieldCount;
    const size_t*   ptrFieldOffsets;

    // D13：Any 槽表 —— 指向 `reflect::Any` 对象**起始**的偏移数组
    uint32_t        anySlotCount = 0;
    const size_t*   anySlotOffsets = nullptr;

    uint32_t              inlineArrayFieldCount = 0;
    const InlineArrayField* inlineArrayFields = nullptr;
    void (*finalizer)(GcObject* self) = nullptr;
    const TypeDescriptor* (*dynamicDesc)(GcObject* self) = nullptr;
};
```

> 结构体变大（`TypeDescriptor` 48B → 64B、`InlineArrayField` 20B → 28B）；全仓无 `sizeof(TypeDescriptor)/sizeof(InlineArrayField)` 静态断言（`grep` 实测），runtime 内所有 5/6/7 元素聚合初始化同批补齐（见 (f)），生成代码的 3 元素初始化因省略尾字段而零改动。

**(b) 唯一扫描判定式（`runtime/gc` 四消费端同源）**

```cpp
auto* a = reinterpret_cast<aura_rt::reflect::Any*>(base + desc->anySlotOffsets[i]);
if (a->kind == aura_rt::reflect::Any::Kind::Ptr && a->v.p) {
    /* mark / tryMark 入队 / SATB 旧值 / compact 按 forwarded 重写 v.p */;
}
// I64 / F64 / Nonev：跳过（位模式不是引用，绝不入队/解引用）
```

`Array<Any>` 元素：`elemAnyKindOffset >= 0` 分支（**优先于** `elemGCOffset`），元素地址 = `base + iaf.offset + j*iaf.elemStride`。

**(c) 四条路径的生成侧编码**

| 路径 | 产物形态 | 代码落点 |
| :-- | :-- | :-- |
| record `Any` 字段 | `static const size_t _Rec_anys[] = { offsetof(Rec, f) };` + `_desc = { sizeof(Rec), N, ptrs, 1, _Rec_anys }` | `src/CodeGen/DeclGen.cpp:109-118`（`anyFields` 收集）+ `src/CodeGen/CodeGen.h:674-681`（参数）+ `src/CodeGen/TypeMap.cpp:722-790`（非模板/模板两分支渲染） |
| `Array<Any>` | `InlineArrayField{ ..., elemGCOffset=GcPtrLayout<T>::offsets()[0]（布局查询，不参与扫描）, elemAnyKindOffset=offsetof(Any,kind), elemAnyPtrOffset=offsetof(Any,v.p) }` | `runtime/builtin/array.tcc:917-940` |
| `Optional<Any>` | `anySlotOffsets = { offsetof(Optional<T>, value_) }`（`ptrFieldCount=0`） | `runtime/builtin/optional.h:53-62` |
| 闭包捕获 `Any` | `static const size_t _anys[] = { __builtin_offsetof(cls, cap_x) };` + `_anyCnt` + `_desc = { sizeof, _cnt, _ptrs, _anyCnt, _anys }`；该槽不进 `_ptrs/_cnt` | `src/CodeGen/ExprClosureCallableObj.cpp:385-430`、`ExprClosureOldPath.cpp:352-410` |

> **闭包槽的「槽类型 = Any」判定**：生成期由 `anyValueVarNames_`（`CodeGen.h` 新成员）选择——`DeclFun.cpp` 三处 Any 形参分支、`StmtLet.cpp:806-812` 的 Any 局部根处登记；生成代码里另用 `std::is_same_v<decltype(cls::cap_x), aura_rt::reflect::Any>` 复核（复核失败 ⇒ `_anyCnt` 少计，安全退化为「不追踪」而非崩）。既有 5 个锁定 `viewSlotCoreCond`/`_cnt/_ptrs` 字符串的 CodeGen 用例**逐字未变**（无 Any 槽的闭包输出与补批 3 前一致）。

**(d) GC 消费端（四处 + 内联数组）**

| 消费端 | 落点 | 动作 |
| :-- | :-- | :-- |
| mark（串行） | `runtime/gc/mark_sweep.cpp` `markFields` / `markInlineArrayFields` | `kind==Ptr` ⇒ `markObject(v.p)`；元素同理 |
| mark（并行） | `runtime/gc/parallel_mark.cpp` `scanObjectFields` | `kind==Ptr` ⇒ `tryMark` 入本地栈 |
| 晋升记忆集 | `runtime/gc/mark_sweep.cpp` `promoteToOld` | `kind==Ptr` 才 `generation()==0` 检查 |
| compact 重写 | `runtime/gc/compact.cpp` `updateObjectFields` / `updateInlineArrayElements` / `updateObjectAllFields` | `kind==Ptr` 且 `forwarded()` ⇒ `v.p = forwardingPtr()` |
| SATB 收尾 | 写屏障（`safepoint.cpp:55`） | 不变：字段赋值侧只在 `kind==Ptr` 时传 `&v.p`（非 Ptr 传 `nullptr`，补批 2 已实现）⇒ 旧值不是引用，不入队 |

**(e) 兼容性要点（实施实证）**

- `GcPtrLayout<Any>::offsets()[0]` 保留（`ArrayChunk`/`Optional`/闭包的**布局查询**用），但扫描不再无条件消费；
- `GcViewSlot<Any>` 特化保留（`viewSlotCoreCond` 判据串逐字不变），**闭包 Any 槽已从 `_ptrs/_cnt` 剔除**，该特化只在「泛型 record 延迟字段实例化为 Any」这一未覆盖边缘仍被使用（**遗留**：`Box<Any>` 的 `_desc` 延迟判定仍走 `GcViewSlot<Any>`，见 §2.8-A 遗留）；
- `#v.p` 编码分支保留但**无生产者**（grep 只剩历史文档）。

**(f) 同批兼容修正（结构体变大的连带面）**

- runtime 聚合初始化补齐：`callable.h`（2）、`iterator.h`（7）、`variant.h`（4）、`tuple.h`（1）、`optional.h`（4）、`array.tcc`（6）、`mutex.cpp`（3）、`string.cpp`（1）、`thread_channel.h`（1）、`test/rt/test_enum_gc.cpp`（1，测试内 desc **构造**、非断言）；
- 生成侧 6 元素适配器 desc：`DeclGen.cpp:559-560/609-610` ⇒ `{ sizeof, 1, _o, 0, nullptr, 0, nullptr, nullptr }`；
- **缺陷 2 同批修正**：`src/Sema/Checker/ExprInfer.cpp:693-704` 的 `containsUnresolvedGeneric` 对内置非泛型类型（`Type/Field/Method/Entry/Any/Config`）优先判「已解析」——`fun takeT(x: Any) -> Type` 调用 `takeT(5)` 不再误报 `cannot infer type parameter(s)`。

#### 2.9 `runtime/meta.h` + `CodeGen`：`kContainerTypeTable`

**收集规则**（design §3.2 三行表，D10）：

| 类型形态 | `fields` / `methods` / `typeParams` |
| :-- | :-- |
| 非泛型 record（`kTypeTable` 行） | 阶段 1 已填真值 |
| 泛型声明（`kTypeTable` 行） | 全 0（`isGeneric`） |
| 泛型实例（`kContainerTypeTable` 行） | 全填：`fields` = 实例化 `offsetof(Pair<int32_t, aura_rt::GcString*>, f)`；`methods` = 实例段；`typeParams` = `{&int, &string}` |
| `[T]` / `Optional<T>` / `T\|U` / fun / 匿名 record | `fields/methods` = 0；`typeParams` = 实参各自的 `TypeInfo*` |

`MetaMerger` 增加 `containerIndexOf_`（name → 下标）、`containerTypes_`（`std::vector<MetaTypeRec>`）与 `containerIndex()/allContainerTypes()` 访问器（同 `typeIndexOf_` 的模式）；`MetaCollector` 增加 `collectContainerType(MetaTypeRec)`。

**`MetaTypeRec` 追加两个字段**（`MetaCollect.cpp` 的 `addModule` 合并时按名去重）：

```cpp
// MetaCollect.h（MetaTypeRec 末位追加）
    std::string              cppName;      // 已代换的 C++ 名（如 "aura_mod_a::Pair<int32_t, aura_rt::GcString*>"）——offsetof 用
    std::vector<std::string> typeParams;   // 类型实参的 Aura 名（如 {"int","string"}）——渲染期 typeInfoRef
```

**`anyPackingSites_` 的定义与登记**（P0-8：终审指出的「无生产者」）：

```cpp
// CodeGen.h（private 段）
    // feature-21 P8（A4/P0-8）：所有「被装箱进 Any」的 inner 类型（去重键 = anyTypeNameOf）
    std::vector<const SemType*> anyPackingSites_;
    // 递归登记 inner 及其元素（List/Optional/Union/Func/Generic 的成员名见 SemType.h:111/208/74/118/183）
    void registerAnyPackingSite(const SemType& t);
    // generate() 末尾调用：把 anyPackingSites_ 转成 MetaTypeRec 交给 collector
    void collectContainerTypes_();
```

> 🔴 **`anyPackingSites_` 的所有权（P2-1 定案）**：`std::vector<const SemType*>` 存的是**裸指针**，只允许登记「由 AST / `AnySemType::inner` 长期持有」的 `SemType`（这些对象的寿命 ≥ `generate()`）。
> **禁止**登记 `resolveType(...)` / `applyGenericMap(...)` 返回的 `unique_ptr` **临时值**（函数返回即析构 ⇒ 悬垂，与 `checkBound` 的保活问题同源）。
> 若某装箱点的 `inner` 只存在于临时对象里，**先**把它挂到 `anyPackingSites_` 的伴生 `std::vector<std::unique_ptr<SemType>> anyPackingOwned_;`（登记时 `push_back` 保活），再存裸指针。
> 自查方式：`grep -n "registerAnyPackingSite(" CodeGen`——每个调用点后面跟的必须是 `*inner`（`AnySemType` 的成员）或 `*t`（AST 派生），不得是 `.get()` 之外的临时表达式。

```cpp
// ExprGen.cpp：genAnyBoxing 的**第一行**就登记（保证「装箱点集合」与「实际生成的装箱表达式」同源）
std::string CodeGenerator::genAnyBoxing(const SemType& inner, const std::string& v) {
    registerAnyPackingSite(inner);            // ← P0-8 的唯一登记点
    const std::string name = anyTypeNameOf(inner);
    ...
}

void CodeGenerator::registerAnyPackingSite(const SemType& t) {
    const std::string n = anyTypeNameOf(t);
    for (const SemType* s : anyPackingSites_)
        if (s && anyTypeNameOf(*s) == n) return;      // 去重
    anyPackingSites_.push_back(&t);                   // 生命周期：SemType 由 AST/推断结果持有，编译期内长存
    if (auto* l = dynamic_cast<const ListSemType*>(&t)) {
        if (l->elementType) registerAnyPackingSite(*l->elementType);
    } else if (auto* o = dynamic_cast<const OptionalSemType*>(&t)) {
        if (o->elementType) registerAnyPackingSite(*o->elementType);
    } else if (auto* u = dynamic_cast<const UnionSemType*>(&t)) {
        for (const auto& v2 : u->variants) if (v2) registerAnyPackingSite(*v2);
    } else if (auto* f = dynamic_cast<const FuncSemType*>(&t)) {
        for (const auto& p : f->paramTypes) if (p) registerAnyPackingSite(*p);
        if (f->returnType) registerAnyPackingSite(*f->returnType);
    }
    // GenericSemType（泛型实参）：单个形参无 TypeInfo，登记其 resolvedName 的实例即可，不递归到 "T" 本身
}

void CodeGenerator::collectContainerTypes_() {
    if (!metaCollector_) return;
    for (const SemType* s : anyPackingSites_) {
        if (!s) continue;
        const std::string name = anyTypeNameOf(*s);
        if (name.empty() || name == "void" || name == "T") continue;   // 未绑定泛型不产生行（P1-3）
        MetaTypeRec rec;
        rec.name     = name;
        rec.cppName  = mapSemType(*s);                 // 已代换的 C++ 名（offsetof 用；标量/record 亦适用）
        rec.kind     = containerKindOf(*s);            // Array/Optional/Union/Fun/GenericInst/Record(匿名)
        rec.isGeneric = false;
        rec.auraQualifiedName = qualAuraNameOf(name);
        // 类型实参（list/optional/union/fun/泛型实例）
        collectTypeParamNames(*s, rec.typeParams);
        // 泛型实例的字段：取泛型声明的字段名 + 已代换的类型名（recordFieldsOf_ 同源）
        if (auto* rs = dynamic_cast<const RecordSemType*>(s)) { if (!rs->isTuple) fillInstanceFields(*s, rec); }
        metaCollector_->collectContainerType(std::move(rec));
    }
}
```

> 上述 5 个辅助（`containerKindOf` / `qualAuraNameOf` / `collectTypeParamNames` / `fillInstanceFields` / `addContainer` 的去重）都是**本批新增的小函数**，签名如上；实现按 `SemType` 的具体子类分支（`SemType.h` 的成员名已在上文逐字列出），不引入新数据结构。
> **渲染侧闭环（P2-2）**：`MetaMerger` 在 `addModule`（`MetaCollect.h:217`）里除 `symbols_/types_/anonFrames_` 外**也要合并 `containerTypes_`**（按 `MetaTypeRec.name` 去重，重复者保留首次），并在 `finalize()` 里给每个容器行分配 `index`（`containerIndexOf_`）；`MetaEmit` 的 `kContainerTypeTable` 渲染段（§2 1.9-E）只读 `merger.allContainerTypes()`——**收集 ↔ 合并 ↔ 渲染**三段缺一不可。
> `generate()` 末尾的调用顺序：类型收集（`registeredTypes_`）→ `collectContainerTypes_()` → `collectAnnotations` → `finalize()`（容器行必须参与 `finalize` 的下标分配）。

#### 2.10 `builtins/reflect.aurai`：`Any` 的读取面 + `Entry` 四件套 + `type_of`

```cpp
type Any
fun (self Any) type() -> Type ...
fun (self Any) as_int() -> int ...
fun (self Any) as_float() -> float ...
fun (self Any) as_string() -> string ...      // Ptr + type==kBuiltinString ⇒ GcString*；否则空串
// ⚠️ 不声明 `is_ptr()`：规范 §10.2 的 `Any` 只约束「必须能推断出具体类型」，未定义该 API；
//   值域判断用 `type().kind()` / `type().name()`（与 Field/Method 一致）。

type Entry
fun (self Entry) name() -> string ...
fun (self Entry) kind() -> string ...
fun (self Entry) metadata() -> [Field] ...
fun (self Entry) params() -> [Field] ...
fun (self Entry) ret() -> Optional<Type> ...
fun (self Entry) owner() -> Optional<Type> ...

// 规范 §10.3 / §10.4：`type_of(v) -> reflect.Type`（由值探类型）。
// Phase 8 的实参形态 = Any：任意具体值经 A2/A4 隐式装箱进 Any（能推断时 A1 直接替换，
//   推断不出时运行期 Any）⇒ `type_of(5)` / `type_of("s")` / `type_of(p)` 全部可用。
fun reflect.type_of(v: Any) -> Type ...
```

> 桥接名必须与 `BuiltinRegistry` 的 `methods_` 表逐条对应（`reflect` 模块的方法表在 `BuiltinRegistry.cpp` 的 `auraiInterfaces`/`methods_` 处注册；实施时以 `grep -n '"reflect\."' src/Sema/BuiltinRegistry.cpp` 的实际登记为准确认是否需要补条目）。

#### 2.11 `src/CompileTime/Evaluator.cpp`：F32 收口（编译期 `#reflect.Type`）

`callMethodOn` 的 `\x1freflect.Type` 分派（`:1089-1097`）扩成：

```cpp
        if (obj.s == "\x1freflect.Type") {
            auto field = [&](const char* n) -> Value {
                for (size_t i = 0; i < obj.names.size() && i < obj.elems.size(); ++i)
                    if (obj.names[i] == n) return obj.elems[i];
                return Value::makeString("");
            };
            if (name == "name") co_return field("name");
            if (name == "kind") co_return field("kind");
            if (name == "id")   co_return field("id");          // F32：id 是字段，也开放方法读
            // fields()/methods()/params()：数据源 = TypeIndex 的声明骨架（**不是**运行期 kTypeTable）
            if (name == "fields" || name == "methods" || name == "params")
                co_return co_await typeViewMembers(obj, name, at);
            fail(at, "'reflect.Type." + name + "' is not implemented yet (Phase 5)");
        }
```

`typeViewMembers` 的实现要点（本阶段新增成员函数）：
- `fields`：`TypeEntry::decl` → `TypeDecl` → `RecordType` 的 `fields` → 每项 `\x1freflect.Field` 视图（`names={"name","type"}`）。
- `methods`：`typeMethods_`/`DeclIndex` 的该方法集 → `\x1freflect.Symbol` 视图（`names={"name"}`）。
- `params`：`MethodDecl`/`FunDecl` 的形参 → `\x1freflect.ParamSpec` 视图（`names={"name","type"}`，与 `makeParamSpec` 同源）。

**本阶段测试**：T10–T20b（见 §3）。

**本阶段出口**：规范 §10.5 示例可写；全量 **1848 + 13**。

---

### 阶段 3：enum 变体表 + `variants()` + `value()` + 文档

**目标**：原 Phase 8 的 enum 消费面完整落地（依赖阶段 1 的表与阶段 2 的 `Any`）。

**前置门禁**：阶段 1、2 已提交。

#### 3.1 `runtime/meta.h`：`VariantInfo` 七字段 + `kEnumVariantTable`

```cpp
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
extern const VariantInfo kEnumVariantTable[];
extern const uint32_t   kEnumVariantCount;
```

#### 3.2 `runtime/builtin/reflect_tables.cpp`：weak 兜底

```cpp
AURA_META_WEAK const VariantInfo kEnumVariantTable[] = {
    { nullptr, nullptr, 0u, 0u, 0, nullptr, nullptr }
};
AURA_META_WEAK const uint32_t kEnumVariantCount = 0;
```

#### 3.3 `src/CodeGen/MetaCollect.h`：`EnumVariantRec` + 合并通路（P0-1 复核）

```cpp
// feature-21 P8（D3）：一条 enum 变体记录
struct EnumVariantRec {
    std::string enumName;      // 枚举 Aura 裸名
    std::string name;          // 变体名
    uint32_t    tag = 0;
    uint32_t    valueKind = 0; // 0/1/2/3
    int64_t     scalar = 0;
    std::string getterName;    // 仅指针类非空（"_valgetter_<Variant>" 的 C++ 限定引用）
    std::string getterNs;      // getter 所在 C++ 命名空间
    std::string valueTypeName; // 绑定类型 Aura 名
};
// MetaCollector 追加：std::vector<EnumVariantRec> enumVariants_;  + collectEnumVariant + 访问器
// MetaMerger  追加：std::vector<EnumVariantRec> enumVariants_;  + addModule 里 push_back + 访问器
```

#### 3.4 `src/CodeGen/CodeGen.cpp:782-802`：收集 enum 变体

**收集条件**（F34/P1-新3 的正确口径）：遍历 `registeredTypes_`，对 `enumTypes_.contains(name)` 者按 `EnumSemType::variants` 收集。**导入 enum 不在 `registeredTypes_` 里**（F34）⇒ 本模块不产导入 enum 的行（行由声明模块产，F33 探针实证）。

```cpp
            // feature-21 P8（D6）：enum 变体收集（形态 1/2）
            if (auto et = enumTypes_.find(name); et != enumTypes_.end()) {
                const EnumSemType& en = *et->second;
                for (size_t i = 0; i < en.variants.size(); ++i) {
                    const EnumVariantSem& v = en.variants[i];
                    EnumVariantRec vr;
                    vr.enumName = name;
                    vr.name = v.name;
                    if (en.plainInt) {
                        vr.tag = static_cast<uint32_t>(v.intValue);
                        vr.valueKind = 0;
                        vr.scalar = 0;
                    } else {
                        vr.tag = static_cast<uint32_t>(i);
                        // 取值口径（design §5.1 五行表）：
                        //   绑定 int/bool → kind 1、scalar=值
                        //   绑定 float   → kind 2、scalar=位模式
                        //   绑定 string/record → kind 3、getter
                        //   绑定 enum 壳/None（值语义）→ kind 1、scalar=_Tag 整数值
                        fillVariantPayload(vr, v, *et->second);
                    }
                    metaCollector_->collectEnumVariant(std::move(vr));
                }
            }
```

`fillVariantPayload` 的**完整实现**（终审 P1-5：不再是「要点」）：

```cpp
// EnumVariantRec（MetaCollect.h）末位新增：valueKind / scalar / getterName / valueTypeName
void CodeGenerator::fillVariantPayload(EnumVariantRec& r, const EnumVariantSem& v,
                                       uint32_t variantIndex) {
    r.name = v.name;
    r.tag  = v.hasExplicitValue ? static_cast<uint32_t>(v.intValue) : variantIndex;
    const ASTNode* ve = v.valueExpr;
    if (!ve) { r.valueKind = 0; r.scalar = 0; return; }          // 形态 1：无 payload
    r.valueTypeName = v.valueType ? anyTypeNameOf(*v.valueType) : std::string();
    if (auto* il = dynamic_cast<const IntLiteral*>(ve)) {
        r.valueKind = 1; r.scalar = il->value; return;
    }
    if (auto* bl = dynamic_cast<const BoolLiteral*>(ve)) {
        r.valueKind = 1; r.scalar = bl->value ? 1 : 0; return;   // bool 走 I64（Any 无 Bool 通道）
    }
    if (auto* fl = dynamic_cast<const FloatLiteral*>(ve)) {
        r.valueKind = 2; double d = fl->value;
        std::memcpy(&r.scalar, &d, sizeof(double)); return;       // 位模式（design §5.1）
    }
    if (dynamic_cast<const StringLiteral*>(ve) || dynamic_cast<const RecordExpr*>(ve)) {
        r.valueKind = 3;                                          // 指针类
        r.getterName = "_valgetter_" + safeName(v.name);          // 与 §2 3.5 的生成名同源
        return;
    }
    // 其余 = 值语义（另一 enum 壳 / None）：按 `_Tag` 整数走 I64（唯一无损表示）
    r.valueKind = 1; r.scalar = static_cast<int64_t>(v.intValue);
}
```

> 调用点（§2 3.4 前文的循环里）：`fillVariantPayload(r, v, static_cast<uint32_t>(i))`，`i` = 变体在 `en.variants` 中的下标（形态 2 的 `tag`）。
> `getterName` 只在 `valueKind == 3` 时非空；`MetaEmit` 渲染 `VariantInfo.getter` 时按 `getterName.empty() ? "nullptr" : "&" + nsName + "::" + shell + "::" + getterName`。

#### 3.5 `src/CodeGen/DeclEnum.cpp`：生成 `_valgetter_<Variant>`

**落点**：`emitBoundValueAccessors` 的单变体末尾（`:313` 的 `cpp << "}\n";` 之后、循环下一轮之前），**仅** `cppTy.back() == '*'`（指针类）时生成：

```cpp
        // feature-21 P8（4-①）：getter（仅指针类）—— 复用 `_val_*`，不重写取值逻辑。
        //   `_val_*` 返回 GcString* / record*（都是指针），直接转型为 const void*。
        if (cppTy.back() == '*') {
            const std::string gname = "_valgetter_" + safeName(v.name);
            h << "    static const void* " << gname << "();\n";
            cpp << "const void* " << shell << "::" << gname << "() {\n"
                << "    return static_cast<const void*>(" << shell << "::" << accName << "());\n"
                << "}\n";
        }
```

> 值语义的形态 2（另一 enum 壳 / `None`）**不生成 getter**，由 `scalar` 承载（`valueKind = 1`）。

#### 3.6 `src/CodeGen/MetaEmit.cpp`：渲染变体表（`if (reflectUsed)`，D5）

插在 `kTypeCount` 之后、注解表段之前：

```cpp
    // ============================================================
    // feature-21 P8（D5）：enum 变体表 —— **门控在 if (reflectUsed) 内**（零成本红线：
    //   无 `import reflect` 且无注解 ⇒ 产物逐字节零变化）。
    // ============================================================
    if (reflectUsed) {
        std::ostringstream v;
        uint32_t vn = 0;
        for (const auto& r : merger.enumVariants()) {
            v << "    { " << lit(r.enumName) << ", " << lit(r.name) << ", " << r.tag << "u, "
              << r.valueKind << "u, " << r.scalar << "LL, ";
            if (r.getterName.empty()) v << "nullptr";
            else v << "&" << (r.getterNs.empty() ? "" : r.getterNs + "::") << r.getterName;
            v << ", " << (r.valueTypeName.empty() ? "nullptr" : lit(r.valueTypeName)) << " },\n";
            ++vn;
        }
        if (vn == 0) {
            o << "const VariantInfo kEnumVariantTable[] = { { nullptr, nullptr, 0u, 0u, 0LL, nullptr, nullptr } };\n";
            o << "const uint32_t    kEnumVariantCount   = 0;\n";
        } else {
            o << "const VariantInfo kEnumVariantTable[] = {\n" << v.str() << "};\n";
            o << "const uint32_t    kEnumVariantCount   = " << vn << ";\n";
        }
    }
```

#### 3.7 `src/Sema/BuiltinRegistry.h`：`VariantSpec` 映射

```cpp
            // feature-21 P8（D3）：VariantSpec 句柄视图（不透明值类型，同 Type/Field/Method/Entry）
            {"VariantSpec", {"VariantSpec", false, true, BuiltinPrim::Other, "aura_rt::reflect::VariantSpec"}},
```

> `reflect.aurai` 的 `type VariantSpec` 必须**同批**加入（否则 Sema 找不到类型名）；`BuiltinRegistry` 的 `methods_` 需补 `("VariantSpec","name")` / `("tag")` / `("value")` / `("Type","variants")` 四条（同表风格）。

#### 3.8 `runtime/builtin/reflect.h/.cpp`：`VariantSpec` + `Type::variants()` + `value()`

```cpp
// reflect.h
struct VariantSpec {
    const meta::VariantInfo* info_ = nullptr;
    GcString* name() const;
    int64_t   tag() const;
    Optional<Any>* value() const;
};
// Type 追加：Array<VariantSpec>* variants() const;
```

```cpp
// reflect.cpp（design §5.2 逐字 + v3 的 typeInfoOf）
GcString* VariantSpec::name() const { return GcString::make(info_ && info_->name ? info_->name : ""); }
int64_t VariantSpec::tag() const { return info_ ? static_cast<int64_t>(info_->tag) : 0; }

Optional<Any>* VariantSpec::value() const {
    if (!info_ || info_->valueKind == 0) return make_none<Any>();
    const meta::TypeInfo* ti = typeInfoOf(info_->valueTypeName ? info_->valueTypeName : "");
    Any a;
    if (info_->valueKind == 1) {
        a.type_ = ti; a.kind = Any::Kind::I64; a.v.i = info_->scalar;
    } else if (info_->valueKind == 2) {
        a.type_ = ti; a.kind = Any::Kind::F64;
        std::memcpy(&a.v.f, &info_->scalar, sizeof(double));
    } else {
        GcObject* p = static_cast<GcObject*>(const_cast<void*>(info_->getter ? info_->getter() : nullptr));
        GcRootHandle<GcObject*> root(p);        // 装箱窗口保护（design §4.1(c) 第五行）
        a.type_ = ti; a.kind = Any::Kind::Ptr; a.v.p = p;
    }
    return make_optional(a);
}

Array<VariantSpec>* Type::variants() const {
    auto* arr = Array<VariantSpec>::make(0);
    if (!info_) return arr;
    for (uint32_t i = 0; i < meta::kEnumVariantCount; ++i) {
        const meta::VariantInfo& v = meta::kEnumVariantTable[i];
        if (v.enumName && info_->name && std::string_view(v.enumName) == info_->name)
            arr->append(VariantSpec{&v});
    }
    return arr;
}
```

#### 3.9 `builtins/reflect.aurai`：`VariantSpec` 声明

```cpp
type VariantSpec
fun (self VariantSpec) name() -> string ...
fun (self VariantSpec) tag() -> int ...
fun (self VariantSpec) value() -> Optional<Any> ...

// Type 追加（放在 Type 的方法块里）
fun (self Type) variants() -> [VariantSpec] ...
```

#### 3.10 `TypeInfo.auraName`（D11）

**meta.h**（`TypeInfo` 末位追加）：

```cpp
struct TypeInfo {
    const char*            name;
    uint32_t               kind;        // TypeKindBits 位组合
    const TypeDescriptor*  desc;
    const FieldInfo*       fields;  uint32_t fieldCount;
    const SymbolInfo*      methods; uint32_t methodCount;
    const TypeInfo* const* typeParams; uint32_t typeParamCount;
    // feature-21 P8（D11）：Aura 限定名（文件 stem + "." + 类型名，如 "a.Color"）；内置标量 = nullptr
    const char* auraName;
};
```

**MetaEmit.cpp**：`kTypeTable` 行渲染补第 10 列（`lit(t.auraQualifiedName)` 或 `nullptr`）；`kContainerTypeTable` 同款。

**reflect_tables.cpp**：weak 行补一个 `nullptr`（9 → 10 字段）。

**`Type::name()` 保持裸名**（P2-3 定案）：`reflect.h:44` 的 `name()` 继续 `info->name`；`auraName` **只**用于 `typeByName` 的限定名匹配。

**本阶段测试**：T21–T32b。

**本阶段出口**：`variants()` 能遍历形态 1/2；`value()` 对 string/record 也能读；跨模块 `variants()` 在导入方命中（T11）；全量 **1848 + 13**。

---

### 阶段 4：B3 编译期方法（形态 5/6）

**目标**：`#Command{...}.describe()` 可用（`#X` 接收者的编译期方法进索引并可调用）。

**前置门禁**：阶段 1 已提交（方法收集面稳定；阶段 4 不改元数据表）。

**文件清单**：`src/CompileTime/DeclIndex.h/.cpp`、`src/CompileTime/Evaluator.cpp`。

#### 4.1 `src/CompileTime/DeclIndex.h`：`MethodInfo` 追加 `isComptime`

```cpp
// 旧（:31-36）
struct MethodInfo {
    const MethodDecl* decl = nullptr;
    std::vector<std::string> typeParams;
    std::string modulePath;
    bool isPublic = false;
};
// 新（末位追加；既有聚合初始化/字段访问零改动）
struct MethodInfo {
    const MethodDecl* decl = nullptr;
    std::vector<std::string> typeParams;
    std::string modulePath;
    bool isPublic = false;
    bool isComptime = false;   // feature-21 P8：`#X` 接收者的编译期方法（形态 5/6）
};
```

#### 4.2 `src/CompileTime/DeclIndex.cpp:94-98`：不再 `continue`

```cpp
// 旧
        if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
            if (m->isConstructor || isComptimeMethod(*m)) continue;
            methods_.push_back(MethodInfo{.decl = m, .typeParams = typeParamsOf(*m),
                                          .modulePath = modulePath, .isPublic = m->isPublic});
            continue;
        }
// 新
        if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
            // feature-21 P8（F17）：`#X` 接收者的编译期方法**进索引**（不再 continue ⇒ 永不入索引）；
            //   构造器仍排除（其物化形态与编译期调用无关）。
            if (m->isConstructor) continue;
            methods_.push_back(MethodInfo{.decl = m, .typeParams = typeParamsOf(*m),
                                          .modulePath = modulePath, .isPublic = m->isPublic,
                                          .isComptime = isComptimeMethod(*m)});
            continue;
        }
```

#### 4.3 `src/CompileTime/DeclIndex.cpp:124-146`：`method()` 的接收者 key 归一化

**先实测**（§6 前置实测项 #1）：`MethodDecl::receiverType` 对 `#Command` 的实际存储形态是 `"#Command"` 还是 `"\x1fmeta.Command"`。两种形态都必须命中 ⇒ 归一化函数：

```cpp
namespace {
// feature-21 P8：接收者类型名归一化 —— 剥 `#` 与 `\x1fmeta.` 两种哨兵前缀。
//   实测依据：`MethodDecl::receiverType` 是源码字符串（`Stmt.h:661`），解析器对 `#X` 接收者
//   是否保留 `#` 由 DeclParser 决定（§6 前置实测项 #1 必须在实施前跑一次探针确认）；
//   本函数对两种形态都归一，从而**不依赖**该实测结论 —— 这是唯一自洽的写法。
std::string normalizeReceiverKey(const std::string& t) {
    std::string s = t;
    if (s.rfind("\x1fmeta.", 0) == 0) s = s.substr(6);
    if (!s.empty() && s[0] == '#') s = s.substr(1);
    return s;
}
} // namespace
```

```cpp
// method() 循环内（:132-140）
    const std::string base = normalizeReceiverKey(baseTypeName(receiverType));
    for (const auto& m : methods_) {
        if (!m.decl || m.decl->name != name) continue;
        if (normalizeReceiverKey(baseTypeName(m.decl->receiverType)) != base) continue;
        // 编译期方法只对 `#X` 接收者的调用可见；运行期方法只对具名类型可见。
        // （同模块优先/跨模块 pub 的既有规则不变）
        if (m.modulePath == currentModule) return &m;
        if (m.isPublic) { if (!pub) pub = &m; ++pubCount; }
    }
```

#### 4.4 `src/CompileTime/Evaluator.cpp:1119-1131`：`callMethodOn` 剥前缀

```cpp
// 旧（:1119-1124）
    if (obj.kind != Value::Kind::Record)
        fail(at, "method '" + name + "' is not available on this compile-time value");
    bool ambiguous = false;
    const MethodInfo* mi = index_.method(obj.s, name, modulePath_, &ambiguous);
    if (ambiguous) fail(at, "ambiguous public method '" + name + "' on '" + obj.s + "'");
    if (!mi) fail(at, "undefined method '" + name + "' on '" + obj.s + "'");
// 新
    if (obj.kind != Value::Kind::Record)
        fail(at, "method '" + name + "' is not available on this compile-time value");
    bool ambiguous = false;
    // feature-21 P8（F17）：`#Command{...}` 的 obj.s 是 `\x1fmeta.Command`，
    //   而索引键归一为 `Command`；两处必须同一归一（DeclIndex 的 normalizeReceiverKey）。
    //   ⇒ 传入**已归一**的接收者名，索引侧再归一一次是幂等的。
    std::string recvKey = obj.s;
    if (recvKey.rfind("\x1fmeta.", 0) == 0) recvKey = recvKey.substr(6);
    if (!recvKey.empty() && recvKey[0] == '#') recvKey = recvKey.substr(1);
    const MethodInfo* mi = index_.method(recvKey, name, modulePath_, &ambiguous);
    if (ambiguous) fail(at, "ambiguous public method '" + name + "' on '" + recvKey + "'");
    if (!mi) fail(at, "undefined method '" + name + "' on '" + obj.s + "'");
```

#### 4.5 `evalMetaConstruct`：`Value::s` 与索引 key 统一

`evalMetaConstruct` 产出 `Value{.kind=Record, .s = "\x1fmeta.<T>"}`（既有，§6 前置实测项 #2 复核确切拼法）。**不改变**该哨兵（它是全仓既有约定，改它会波及 `matchDeclaredType` 的 `\x1fmeta.` 剥除等）。只保证 4.4 的调用侧归一 ⇒ **本条无代码改动**，仅留痕。

**本阶段测试**：T33、T34、T35。

**本阶段出口**：形态 5/6 可用；全量 **1848 + 3**。

---

### 阶段 5：B4 `#where` 消费者 + B5 注解器目标 / `target.func`

**目标**：`#fun` 注解器的 `#where` 生效；注解器可贴多目标；`#X{...}` 在 `#type`/`#fun` 上**不静默**；`target.func()` 语义按 D8 留痕。

**前置门禁**：阶段 1 已提交（`implHas` 面不变；阶段 6 才精确化）。

**文件清单**：`src/CompileTime/MountTarget.h`、`src/CompileTime/AnnotatePass.cpp`、`src/Sema/Checker/MetaMountChecker.cpp`、`src/CompileTime/EvalPass.cpp`、`src/CompileTime/QuoteSubstitute.cpp`（只核对）。

#### 5.1 `src/CompileTime/MountTarget.h`：注解器目标白名单辅助（单一真源）

```cpp
// feature-21 P8（B4）：注解器的 `#where` ⇒ 可贴目标集合。
//   语义：`#where { type }` ⇒ 只允许贴在 type 上；`#where { type, method }` ⇒ 二者；
//   无 `#where` ⇒ 不限制（全部可贴目标）。
//   ⚠️ 与 `mountTargets()` 同源（四目标白名单），不得另写一套字符串。
inline bool annotatorAllowsTarget(const WhereClause* w, const std::string& target) {
    if (!w || w->items.empty()) return true;
    for (const WhereItem& it : w->items)
        if (it.target == target) return true;
    return false;
}
```

> `MountTarget.h` 已存在（`MetaMountChecker.cpp:19` include 它）；本函数加在该头的 `namespace ct` 内，`#include "../AST/Stmt.h"`（WhereClause）由该头既有 include 提供（实施时确认；缺则补）。

#### 5.2 `src/Sema/Checker/MetaMountChecker.cpp:234-292`：消费注解器的 `#where`

**修改**（`checkMetaMounts` 的 `if (rec.meta->mountWhere)` 块之前，先判「注解器是否允许本声明类别」）：

```cpp
        // feature-21 P8（B4）：注解器自身的 `#where` 限制「能贴哪些目标」。
        //   `rec.meta->mountWhere` 是**注解器声明**（`#type T #where {...}` / `#fun f #where {...}`）
        //   的约束；与下面「被挂载声明的 #where 校验」是两件事，顺序不能换。
        const std::string declTarget = ct::declMountTarget(*rec.decl);   // "fun"/"method"/"type"/"interface"
        if (!declTarget.empty() && !ct::annotatorAllowsTarget(rec.meta->mountWhere, declTarget)) {
            error(*rec.at, "metadata '" + rec.meta->name + "' cannot be mounted on '" + declTarget
                          + "' (its '#where' restricts targets)");
            continue;
        }
```

> `ct::declMountTarget(const Decl&)` 是本阶段新增的**唯一**「声明 → 目标名」映射（与 `ct::mountTargetMatches` 同源）：
> ```cpp
> inline std::string declMountTarget(const Decl& d) {
>     if (dynamic_cast<const FunDecl*>(&d))       return "fun";
>     if (dynamic_cast<const MethodDecl*>(&d))    return "method";
>     if (dynamic_cast<const TypeDecl*>(&d))      return "type";
>     if (dynamic_cast<const InterfaceDecl*>(&d)) return "interface";
>     return "";
> }
> ```

#### 5.3 `src/CompileTime/EvalPass.cpp:148-151`：`#X{...}` 在 `#type`/`#fun` 上**报错**（F19a，P1-2）

**旧**（`:150-151`）：

```cpp
    for (auto& d : program.decls) {
        if (!d || isComptimeDecl(*d)) continue;
```

**新**：

```cpp
    for (auto& d : program.decls) {
        if (!d) continue;
        if (isComptimeDecl(*d)) {
            // feature-21 P8（F19a）：`#type`/`#fun` 上的 `#X{...}` 构造前缀**不支持**（规范 §6.2
            //   的四目标是 type/method/interface/fun，`#type`/`#fun` 声明自身不在其中）。
            //   P1-2 要求「实现或报错，不得静默」→ 选**报错**：实现会让「元数据挂在元数据声明上」
            //   产生一层无消费方的记录（`#type` 不进运行期类型表），语义模糊。
            for (auto& p : d->metaPrefixes) {
                if (auto* mc = dynamic_cast<MetaConstructExpr*>(p.get()))
                    diag_.error(mc->line, mc->col,
                                "metadata '" + mc->typeName + "' cannot be mounted on a compile-time "
                                "declaration ('#type' / '#fun'); mount it on a type/method/interface/fun");
            }
            continue;
        }
```

> **判据 = §6.2 四目标**（与 `ct::mountTargets()` 同源）。既有合法用例不受影响：合法写法把 `#X{}` 贴 `type`/`fun`（运行期声明）或 `method`，不属于 `isComptimeDecl` 分支。

#### 5.4 `src/CompileTime/AnnotatePass.cpp:55-70`：注解器多目标

**旧**（`:55-70`，节选）：

```cpp
void AnnotatePass::applyAnnotators(Decl& d) {
    ...
                diag_.error(p->line, p->col, "annotators are only supported on 'fun' in Phase 6");   // D9
    ...
                diag_.error(p->line, p->col, "annotators are only supported on 'fun' in Phase 6");
```

**新**（**`fun` + `method` 两目标**；`type`/`interface` 明确报错 —— 主人 2026-12-03 澄清后的定案）：

> **规范依据（主人原话 + 规范行号）**：注解器（`#fun` 返回 `Code`）= 替换目标**函数体**（`question.txt:511-533`），所以能贴的只有**有函数体的声明** = `fun` 与 `method`；`type`/`interface` 没有体 ⇒ 明确报错。
> `#where` 的界因此按**消费者**分：`#fun`（注解器）→ `{fun, method}`；`#type`（元数据类型）→ `{fun, method, type, interface}`，其中 `interface` **接受但本轮不强制**（主人 2026-12-03：「interface 暂时静默丢弃，因为这里语义不定」= 不实现其语义，也不因此报错）。两套集合分别由**新增**的 `ct::annotatorTargets()` 与既有的 `ct::mountTargets()`（`MountTarget.h:11-14`，四界**不动**）提供，**不得**再用同一张集合。

```cpp
// MountTarget.h（追加；既有 mountTargets() 四界**不动**，它服务 `#type` 的挂载校验）
inline const std::set<std::string>& annotatorTargets() {
    static const std::set<std::string> k{"fun", "method"};   // 注解器 = 替换函数体 ⇒ 只有这两个
    return k;
}
```

```cpp
void AnnotatePass::applyAnnotators(Decl& d) {
    // 注解器可贴 fun / method；type / interface 明确报错（没有函数体可替换）
    const bool isFun = dynamic_cast<FunDecl*>(&d) != nullptr;
    const bool isMethod = dynamic_cast<MethodDecl*>(&d) != nullptr;
    for (auto& p : d.metaPrefixes) {
        auto* mc = dynamic_cast<MetaCallExpr*>(p.get());
        if (!mc) continue;
        if (!isFun && !isMethod) {
            diag_.error(mc->line, mc->col,
                        std::string("annotators can be applied to 'fun'/'method' only (got '")
                        + ct::declMountTarget(d) + "'); annotators replace the target function "
                          "body, so 'type'/'interface' targets are not supported");
            continue;
        }
        // 构造器：没有「普通函数体」语义可替换（P1-1 终审：此检查必须在派发处）
        if (isMethod && static_cast<MethodDecl&>(d).isConstructor) {
            diag_.error(mc->line, mc->col, "annotators cannot be applied to a constructor");
            continue;
        }
        // 注解器自身的 `#where` 只能写 fun/method（越界 ⇒ 诊断）
        const MetaTypeInfo* info = metaRegistry_ ? metaRegistry_->find(mc->typeName, modulePath_, nullptr) : nullptr;
        const WhereClause* w = nullptr;
        if (info) {
            if (auto* fd = dynamic_cast<const FunDecl*>(info->decl))           w = fd->mountWhere.get();
            else if (auto* td = dynamic_cast<const MetaTypeDecl*>(info->decl)) w = td->mountWhere.get();
        }
        const std::string declTarget = isFun ? "fun" : "method";
        if (w && !ct::annotatorAllowsTarget(w, declTarget)) {
            diag_.error(mc->line, mc->col,
                        "annotator '" + mc->typeName + "' cannot be applied to '" + declTarget
                        + "' (its '#where' restricts targets; annotators allow fun/method only)");
            continue;
        }
        applyOne(d, *mc);          // ← 泛化后的入口（见下），内部按 FunDecl/MethodDecl 分派
    }
}
```

**`applyOne` 泛化（`fun` + `method` 共用一条路径；**完整实现**，无省略）**：

```cpp
// AnnotatePass.h（private）
struct AnnotTargetView {
    const Decl*                 decl    = nullptr;
    std::vector<Param>*         params  = nullptr;   // FunDecl::params / MethodDecl::params
    std::unique_ptr<BlockStmt>* body    = nullptr;
    bool                        throws  = false;
    const TypeExpr*             retType = nullptr;
    std::string                 selfName;            // 非空 = method：闭包前置 self 形参
    std::string                 selfType;            // 方法接收者的 Aura 类型名
};
static AnnotTargetView viewOf(Decl& d);
void applyOne(Decl& d, const MetaCallExpr& mc);      // 新签名（原 applyOne(FunDecl&, ...) 删除）
```

```cpp
// AnnotatePass.cpp：viewOf 的完整实现
AnnotatePass::AnnotTargetView AnnotatePass::viewOf(Decl& d) {
    AnnotTargetView v;
    if (auto* f = dynamic_cast<FunDecl*>(&d)) {
        v.decl    = f;
        v.params  = &f->params;
        v.body    = &f->body;
        v.throws  = f->throws;
        v.retType = f->returnType.get();
        return v;                                   // fun：selfName 为空
    }
    auto* m = dynamic_cast<MethodDecl*>(&d);
    if (!m) return v;
    v.decl    = m;
    v.params  = &m->params;
    v.body    = &m->body;
    v.throws  = m->throws;
    v.retType = m->returnType.get();
    v.selfName = m->receiverName.empty() ? std::string("self") : m->receiverName;
    v.selfType = m->receiverType;                   // Aura 接收者名（如 "Point"）
    return v;
}

// AnnotatePass.cpp：applyOne 的完整实现（步骤 1–6 与 Phase 6 原函数体逐字同构，
//   只把 `f.`/`f->` 换成 `v.`；逻辑零改动）
void AnnotatePass::applyOne(Decl& d, const MetaCallExpr& mc) {
    AnnotTargetView v = viewOf(d);
    // 1. 解析注解器（D1/D2/D3）
    const auto* ref = dynamic_cast<const MetaValueRefExpr*>(mc.callee.get());
    if (!ref) { diag_.error(mc.line, mc.col, "annotator name must be a '#fun' identifier"); return; }
    const std::string name = ref->name;
    bool amb = false;
    const FunInfo* fi = index_.fun(name, modulePath_, &amb);
    if (amb) { diag_.error(mc.line, mc.col, "ambiguous compile-time function '#" + name + "'"); return; }
    if (!fi) { diag_.error(mc.line, mc.col, "undefined compile-time function '#" + name + "'"); return; }         // D1
    if (!fi->isComptime) { diag_.error(mc.line, mc.col, "annotator '" + name + "' must be declared with '#fun'"); return; }  // D2
    const FunDecl& ann = *fi->decl;
    if (!isCodeReturn(ann)) { diag_.error(mc.line, mc.col, "annotator '" + name + "' must return 'Code'"); return; }         // D3

    // 2. 目标泛型（D15）——fun 看 typeParams，method 看 receiverTypeArgs（同一诊断）
    const bool genericTarget =
        v.selfName.empty() ? !static_cast<const FunDecl*>(v.decl)->typeParams.empty()
                           : !static_cast<const MethodDecl*>(v.decl)->receiverTypeArgs.empty();
    if (genericTarget) {
        diag_.error(mc.line, mc.col,
                    "annotators on generic functions/methods are not supported (Phase 8)");
        return;
    }
    // 2b. 构造器（派发处已挡；此处为防御，保证 applyOne 单独被调也不织入构造器）
    if (!v.selfName.empty() && static_cast<const MethodDecl*>(v.decl)->isConstructor) {
        diag_.error(mc.line, mc.col, "annotators cannot be applied to a constructor"); return;
    }

    // 3. 注解器必须有 target（末位 `#reflect.Target`）
    const std::string tParam = targetParamName(ann);
    if (tParam.empty()) {
        if (hasTargetParam(ann)) {
            diag_.error(mc.line, mc.col,
                        "annotator '" + name + "' must declare 'target' as its last parameter"); return;   // D6
        }
        diag_.error(mc.line, mc.col,
                    "'#" + name + "' is not an annotator (missing a 'target: #reflect.Target' parameter)"); return;  // D22
    }

    // 4. 绑定实参（D4/D5/D13/D14/D23）
    std::vector<Value> args = bindArgs(mc, ann, tParam);
    if (!ok_) return;

    // 5. 构造 Target（funcBody = 当前体的闭包；method 时闭包前置 self 形参）
    ct::MountRecord rec;
    rec.decl       = v.decl;                 // `MountRecord.decl` 是 `const Decl*` ⇒ fun/method 都可指
    rec.at         = &mc;
    rec.modulePath = modulePath_;
    Value target   = ev_.makeTargetView(rec);
    target.funcBody = makeClosure(v);
    args.push_back(std::move(target));

    // 6. 调用 + 写回（M2 逐注解器捕获；C5 EvalFailure 只有 node）
    try {
        Evaluator::CurrentMountGuard g(ev_, &rec);
        Value code = ev_.callAnnotator(ann, fi->typeParams, std::move(args), tParam, mc);   // C4 顺序
        if (!code.code) {
            diag_.error(mc.line, mc.col, "internal error: annotator returned an empty Code value"); return;   // M4
        }
        v.body->reset(static_cast<BlockStmt*>(code.code->clone().release()));                // N6：写回落点 = 目标体
        checkNestedAnnotator(**v.body, diag_);                                              // H5：D10
    } catch (const EvalFailure& e) {
        const int line = e.node ? e.node->line : mc.line;
        const int col  = e.node ? e.node->col  : mc.col;
        diag_.error(line, col, e.message);
    }
}
```

> **与原实现的 diff 只有三处**：① 入口签名 `FunDecl&` → `Decl&` + `viewOf`；② 泛型检查从 `f.typeParams` 扩成「fun: typeParams / method: receiverTypeArgs」；③ `f.body` → `v.body`、`&f` → `v.decl`。其余（`index_.fun` / `isCodeReturn` / `targetParamName` / `bindArgs` / `makeTargetView` / `callAnnotator` / `checkNestedAnnotator` / 诊断文案）**逐字不变**。

```cpp
// makeClosure 泛化：method 的情况把接收者作为**首个形参** `self` 放进闭包，
//   于是 `target.func()` 的展开 `(fun(self, sql){原体})(self, sql)` 在方法体内成立
//   （`self` 是方法体作用域里的既有名字 ⇒ QuoteSubstitute 的「按形参名传实参」天然可用）。
std::shared_ptr<FunExpr> makeClosure(const AnnotTargetView& v) {
    auto c = std::make_unique<FunExpr>();
    if (!v.selfName.empty()) {
        Param self;
        self.name = v.selfName;
        self.type = std::make_unique<NamedType>();       // 类型 = 接收者 Aura 名（如 "Point"）
        static_cast<NamedType&>(*self.type).name = v.selfType;
        c->params.push_back(std::move(self));
    }
    for (const auto& p : *v.params) c->params.push_back(cloneParam(p));
    c->throws = v.throws;
    if (v.retType) c->returnType.reset(static_cast<TypeExpr*>(v.retType->clone().release()));
    if (*v.body) c->body.reset(static_cast<BlockStmt*>((*v.body)->clone().release()));
    c->line = v.decl->line; c->col = v.decl->col;
    return std::shared_ptr<FunExpr>(c.release());
}
```

> **泛型约束**：`#fun` 的泛型检查（原 `if (!f.typeParams.empty())` 报错）同步扩到方法——`!m->receiverTypeArgs.empty()` ⇒ `annotators on generic methods are not supported (Phase 8)`；`isConstructor` 的 method 也报错（构造器没有可替换的普通体语义）。

> `MetaRegistry` 需 include（`CompileTime/MetaRegistry.h`）；`metaRegistry_` / `modulePath_` 是 `AnnotatePass` 既有成员（`AnnotatePass.cpp:87-109` 已用 `metaRegistry_` 的等价通路——实施时以 `runAnnotators(...)` 的实参为准；若成员名不同，用同一处既有变量）。

#### 5.5 `src/Sema/Checker/MetaMountChecker.cpp:241-243`：interface 挂载（F21）

**裁定（本稿）**：**维持报错**，但更正文案（D18 的「Phase 5 暂缺」措辞已过时）。理由：interface 不进 `kTypeTable`（`CodeGen.cpp:782-802` 的收集面只含 `registeredTypes_`），挂载记录到不了运行期 ⇒ 「实现」需要先把 interface 拉进类型表（独立重构，超出 Phase 8 范围）。这不是降级：语义上 interface 本来就不是运行期元数据目标，规范 §6.2 的 `interface` 目标指「注解器可被 `#where { interface }` 选中」，而非「interface 可被注解」。

```cpp
// 旧
                error(at, "annotating an interface is not supported in Phase 5 (recorded gap D18)");
// 新
                error(at, "annotating an interface is not supported (interfaces are not runtime "
                          "metadata targets; '#where { interface }' selects annotators, it does not "
                          "make interfaces mountable)");
```

#### 5.6 `src/CompileTime/QuoteSubstitute.cpp:199-223`：`target.func()`（D8，**只核对 + 留痕**）

**实现不变**。核对项（本节是验收清单，不改代码）：

| 核对点 | 现状（逐字） | 结论 |
| :-- | :-- | :-- |
| 闭包带原函数形参 | `:208-213`：`call->callee = tv.funcBody->clone();` + 对每个 `p.name` 造 `Identifier` 实参 | ✅ 实参 = 形参**当前值**（调用点求值） |
| 同名局部变量遮蔽 | `:205`：`!shadowed(targetParam_)` 为假 ⇒ 不展开、走 `:219-222` 兜底递归 | ✅ 与 D8 一致（**不是**「实参被遮蔽」） |
| 产物形态 | `(fun(sql){...})(sql)`（`call->callee` + `call->args`） | ✅ 不改 |

**文档留痕**（阶段 7 复核）：`READMEs/17-compile-time.md:607` =「实参是形参当前值」、`:608` =「`target` 被同名变量遮蔽时不展开」。

#### 5.7 `AnnotatePass` 默认参数 / 泛型目标

- 默认参数：`applyOne` 的 `injectSplice` 对 `f.params` 逐项判 `defaultExpr`（`:246-262` 已有 `namedTypeOf` 通路）⇒ **放开泛型目标**只需把 `:109` 的硬报错改为「允许，但默认值不进织入」：

```cpp
// 旧（:107-109）
                diag_.error(mc->line, mc->col,
                    "annotators on generic functions are not supported (Phase 6)"); return;
// 新
                // feature-21 P8（B5）：泛型目标放行 —— 注解器只做**声明级**织入，
                //   不实例化泛型体 ⇒ 无「泛型上下文无法生成 C++」问题；
                //   默认参数照常参与织入（与 :246-262 同源）。
```

**本阶段测试**：T36、T37、T38、T39、T40、T41、T42、T42b。

**本阶段出口**：`#where` 在 `#fun` 注解器上生效；注解器贴点多目标；`#X{...}` 无静默丢弃；`target.func` 语义按 D8 留痕；全量 **1848 + 8**。

---

### 阶段 6：B7 类型位求值 + B8 泛型精确化

**目标**：`[0; #n]` / `#fixed(int, 16)` 可求值；泛型约束**精确**（不再静默放宽）。

**前置门禁**：阶段 5 已提交（`#where` 的消费面稳定；阶段 6 改的是 `implHas` 的比较精度）。

**文件清单**：`src/CompileTime/EvalPass.cpp`、`src/Module/ExpandConst.cpp`、`src/Sema/SemAnalyzer.h/.cpp`、`src/Sema/Checker/DeclChecker.cpp`、`src/Sema/Checker/MetaMountChecker.cpp`、`src/Sema/Assignability.cpp`、`src/Sema/Checker/ExprInfer.cpp`、`src/Sema/Checker/CallInfer.cpp`、`src/Sema/SemTypeUtils.cpp`、`src/Module/ModuleManager.h`、`test/sema/test_sema_where.cpp`、`READMEs/17-compile-time.md`、`plan/feature-21-phase7.md`（只加注记）、`change.md` §5 边界 10。

#### 6.1 `src/CompileTime/EvalPass.cpp:377-419`：`walkDecl` 遍历类型槽

**新增**（在 `walkDecl` 开头、`if (isComptimeDecl(d)) return;` 之前）：

```cpp
void EvalPass::walkDecl(Decl& d) {
    // feature-21 P8（B7，F23）：类型位求值 —— 数组长度与 `#fixed(...)` 里的 `#const` 必须求值。
    //   既有 walkDecl 只走 body / 默认参数 ⇒ `[0; #n]` / `#fixed(int, #n)` 永不求值（静默留 #n）。
    //   位置：**声明级**（不受 isComptimeDecl 早退影响 —— `#type` 的字段类型同样要能求值）。
    if (phase_ == Phase::Meta) {
        if (auto* td = dynamic_cast<TypeDecl*>(&d))      walkTypeExpr(td->type.get());
        if (auto* fd = dynamic_cast<FunDecl*>(&d)) {
            if (fd->returnType) walkTypeExpr(fd->returnType.get());
            for (auto& p : fd->params) walkTypeExpr(p.type.get());
        }
        if (auto* md = dynamic_cast<MethodDecl*>(&d)) {
            if (md->returnType) walkTypeExpr(md->returnType.get());
            for (auto& p : md->params) walkTypeExpr(p.type.get());
            for (auto& ta : md->implTypeArgs) walkTypeExpr(ta.get());
        }
        if (auto* id = dynamic_cast<InterfaceDecl*>(&d)) {
            for (auto& sig : id->methods) {
                if (sig.returnType) walkTypeExpr(sig.returnType.get());
                for (auto& p : sig.params) walkTypeExpr(p.type.get());
            }
        }
    }
    if (isComptimeDecl(d)) return;
    ...
```

`walkTypeExpr`（新增成员，递归下钻类型槽里的**表达式位**）：

```cpp
void EvalPass::walkTypeExpr(TypeExpr* t) {
    if (!t) return;
    // 数组长度：`[T; N]` 的 N 是表达式位
    if (auto* l = dynamic_cast<ListType*>(t)) {
        walkTypeExpr(l->elementType.get());
        if (l->length) walkExpr(l->length, moduleRuntimeNames_);
        return;
    }
    // `#fixed(int, 16)` / `#fixed(int, #n)`：NamedType 的 typeArgs（Sema 侧把 `#fixed` 落成 NamedType）
    if (auto* n = dynamic_cast<NamedType*>(t)) {
        for (auto& a : n->typeArgs) walkTypeExpr(a.get());
        return;
    }
    if (auto* u = dynamic_cast<UnionType*>(t)) { for (auto& x : u->types) walkTypeExpr(x.get()); return; }
    if (auto* r = dynamic_cast<RecordType*>(t)) { for (auto& f : r->fields) walkTypeExpr(f.type.get()); return; }
    if (auto* tp = dynamic_cast<TupleTypeExpr*>(t)) { for (auto& e : tp->elementTypes) walkTypeExpr(e.get()); return; }
    if (auto* fn = dynamic_cast<FunctionType*>(t)) {
        for (auto& p : fn->paramTypes) walkTypeExpr(p.get());
        walkTypeExpr(fn->returnType.get());
        return;
    }
    if (auto* en = dynamic_cast<EnumTypeExpr*>(t)) { for (auto& b : en->bindingTypes) walkTypeExpr(b.get()); return; }
}
```

> `ListType::length` 是否存在需以 `src/AST/Type.h` 的实际字段名为准（本稿按 `length` 书写；`grep -n "struct ListType" -A 6 src/AST/Type.h` 复核，若字段名为 `sizeExpr`/`lengthExpr` 则同名替换）。`#fixed` 的落地形态由 `Sema/TypeResolver` 决定（`§`6 前置实测项 #3）。

#### 6.2 `src/Module/ExpandConst.cpp:209-215`：`typeSlot` 从叶改为可下钻

```cpp
// 旧
    void typeSlot(std::unique_ptr<TypeExpr>& slot) {
        if (!slot) return;
        // 类型位是叶（§8.5）：走同一入口只为覆盖计数/统一路径；正常不会发生替换。
        std::unique_ptr<ASTNode> proxy(slot.release());
        exprSlot(proxy);
        slot.reset(dynamic_cast<TypeExpr*>(proxy.release()));
    }
// 新
    void typeSlot(std::unique_ptr<TypeExpr>& slot) {
        if (!slot) return;
        // feature-21 P8（B7）：类型位**不再是叶** —— 至少数组长度表达式可被展开
        //   （`[0; #n]` / `#fixed(int, #n)`）。下钻后仍用同一 exprSlot 处理表达式位。
        if (auto* l = dynamic_cast<ListType*>(slot.get())) {
            typeSlot(l->elementType);
            if (l->length) exprSlot(l->length);      // 长度是表达式位
            return;
        }
        if (auto* n = dynamic_cast<NamedType*>(slot.get())) {
            for (auto& a : n->typeArgs) typeSlot(a);
            return;
        }
        if (auto* r = dynamic_cast<RecordType*>(slot.get())) {
            for (auto& f : r->fields) typeSlot(f.type);
            return;
        }
        if (auto* u = dynamic_cast<UnionType*>(slot.get())) {
            for (auto& x : u->types) typeSlot(x);
            return;
        }
        if (auto* tp = dynamic_cast<TupleTypeExpr*>(slot.get())) {
            for (auto& e : tp->elementTypes) typeSlot(e);
            return;
        }
        if (auto* fn = dynamic_cast<FunctionType*>(slot.get())) {
            for (auto& p : fn->paramTypes) typeSlot(p);
            typeSlot(fn->returnType);
            return;
        }
        if (auto* en = dynamic_cast<EnumTypeExpr*>(slot.get())) {
            for (auto& b : en->bindingTypes) typeSlot(b);
            return;
        }
        // 其余（GenericTypeRef / 标量命名类型）：保持叶语义（计数口径不变）
        std::unique_ptr<ASTNode> proxy(slot.release());
        exprSlot(proxy);
        slot.reset(dynamic_cast<TypeExpr*>(proxy.release()));
    }
```

#### 6.3 `recordImplIfaces_` 全链路精确化（F24/F36，P1-7）

**(a) 数据结构**（`SemAnalyzer.h:643`）——**统一用新建头 `src/Sema/ImplRec.h`**（P0-3 定案：**不在类内定义**）：

**新建 `src/Sema/ImplRec.h`**（完整内容）：

```cpp
#pragma once
// ============================================================
// feature-21 Phase 8（P0-3）：显式 impl 记录 —— SemAnalyzer 与 ModuleExports 共用
//   ⚠️ 必须独立成头：`ModuleManager.h` 的 `ModuleExports::impls` 也要用它，
//      而 `ModuleManager.h` 不能反向 include `SemAnalyzer.h`（循环依赖）。
// ============================================================
#include <string>

namespace Aura {
struct MethodDecl;   // 前向：AST 节点（全编译期常驻，ImplRec 只存指针）

struct ImplRec {
    std::string iface;                    // 接口名（裸名，如 "Iterator"）
    const MethodDecl* implDecl = nullptr; // 携带 implTypeArgs 的 AST 节点（比较时现解析、用完即弃）
};
} // namespace Aura
```

**`SemAnalyzer.h`**：删掉类内的 `struct ImplRec`，改为顶部 `#include "Sema/ImplRec.h"`，成员与访问器保留：

```cpp
// 旧
    std::map<std::string, std::set<std::string>> recordImplIfaces_;
// 新（ImplRec 来自 Sema/ImplRec.h，**不在类内重复定义**）
    // feature-21 P8（B8，v6 纠正）：**不得**存 `const SemType*`（resolveType 返回 unique_ptr，
    //   implTypeArgs->inferredType 全仓无写回 ⇒ 裸指针必悬垂）。存 AST 指针（全编译期常驻）。
    std::map<std::string, std::vector<ImplRec>> recordImplIfaces_;
    // 只读访问器：set → vector 的改动收敛到一处（4 个既有消费者必须同批改，见下）
    bool hasIface(const std::string& recKey, std::string_view iface) const {
        auto it = recordImplIfaces_.find(recKey);
        if (it == recordImplIfaces_.end()) return false;
        for (const ImplRec& r : it->second) if (r.iface == iface) return true;
        return false;
    }
    const std::vector<ImplRec>* implsOf(const std::string& recKey) const {
        auto it = recordImplIfaces_.find(recKey);
        return it == recordImplIfaces_.end() ? nullptr : &it->second;
    }
```

**(b) 记录侧**（`DeclChecker.cpp:239-248`）：

```cpp
// 旧
            if (!key.empty())
                recordImplIfaces_[key].insert(m->implInterface);
// 新
            if (!key.empty())
                recordImplIfaces_[key].push_back(ImplRec{ m->implInterface, m });
```

**(c) 其余 4 处既有消费者**（`set<string>` → `vector<ImplRec>` 会**编不过**，必须同批改）：

| 文件:行 | 旧 | 新 |
| :-- | :-- | :-- |
| `Assignability.cpp:154-155` | `auto it = recordImplIfaces_.find(srcRec->canonicalName); if (it != ... && it->second.count("Iterator")) return true;` | `if (hasIface(srcRec->canonicalName, "Iterator")) return true;` |
| `Assignability.cpp:310-312` | `if (it == recordImplIfaces_.end()) return false; return it->second.count(iface->name) > 0;` | `return hasIface(rec->canonicalName, iface->name);`（保留 `empty canonicalName` 的短路） |
| `ExprInfer.cpp:581-583` | `auto it = recordImplIfaces_.find(...); bool hasCmp = it != end && it->second.count("Comparable") > 0;` | `const bool hasCmp = hasIface(ltRec->canonicalName, "Comparable");` |
| `DeclChecker.cpp:257-264` | `for (auto& [recKey, ifaces] : recordImplIfaces_) for (auto& ifaceName : ifaces) { ... }` | `for (auto& [recKey, recs] : recordImplIfaces_) for (const ImplRec& rec : recs) { const std::string& ifaceName = rec.iface; ... }` |

**(d) 消费侧 `implHas`**（`MetaMountChecker.cpp:115-129`）——精确比较：

**声明块**（`SemAnalyzer.h:664-669`，**必须同批改**，否则定义与声明不符）：

```cpp
// 旧
    bool implHas(const std::string& typeName, const std::string& iface) const;
    bool implHas(const SemType& concrete, const std::string& iface,
                 const std::vector<const SemType*>& implArgs) const;
// 新（都去 const；string 版的第 3 参**只在声明处**带默认值）
    bool implHas(const std::string& typeName, const std::string& iface,
                 const std::vector<const SemType*>* implArgs = nullptr);
    bool implHas(const SemType& concrete, const std::string& iface,
                 const std::vector<const SemType*>& implArgs);
```

**string 版定义**（`MetaMountChecker.cpp:115` 起）：

```cpp
// 新（SemType 版 + string 版；string 版**不是**转调，而是各自的实现，但共用 implArgs 比较核心）
// 🔴 两个重载都**去掉 `const`**：函数体内要调非 const 的 `resolveType`（`SemAnalyzer.h:97`）。
//   调用点全部在非 const 上下文（`checkGenericWhere` / `evaluateBound` / `checkBound`）⇒ 安全。
bool SemAnalyzer::implHas(const std::string& typeName, const std::string& iface,
                          const std::vector<const SemType*>* implArgs) {
    const std::string key = recordTypeKey(typeName);
    if (const std::vector<ImplRec>* recs = implsOf(key)) {
        const ImplRec* match = nullptr;
        int matchCount = 0;
        for (const ImplRec& r : *recs) {
            if (r.iface != iface) continue;
            match = &r; ++matchCount;
        }
        if (matchCount == 0) return builtinImpl(typeName, iface);       // 内置 fallback（D9）
        if (!implArgs || implArgs->empty() || matchCount > 1) {
            // 调用方没给实参（或给不出）：同名接口**唯一**实现才命中，多份不猜（P1-2 定案）
            // P1-6：**空 vector 也视为「未约束实参」**（`impl Iterator` 这种裸接口约束的常态）
            return matchCount == 1 ? true : false;
        }
        // 精确比较：现场解析 implDecl->implTypeArgs（容器保活，照抄 evaluateBound 的 resolved 模式）
        const std::vector<std::unique_ptr<TypeExpr>>& src = match->implDecl->implTypeArgs;
        if (src.size() != implArgs->size()) return false;
        std::vector<std::unique_ptr<SemType>> resolved;
        resolved.reserve(src.size());
        for (const auto& ta : src) resolved.push_back(ta ? resolveType(*ta) : nullptr);
        for (size_t k = 0; k < src.size(); ++k) {
            const SemType* a = resolved[k].get();
            const SemType* b = (*implArgs)[k];
            if (!a || !b) return false;
            if (!a->equals(*b)) return false;
        }
        return true;
    }
    return builtinImpl(typeName, iface);
}
```

> `implHas(string)` 原签名是 **2 参**（`:664`）；新签名加第 3 参**带默认值** `= nullptr`（既有 2 参调用零改动）。
> **默认值只写在声明**（`SemAnalyzer.h`）；定义处**不得**重复写 `= nullptr`（C++ 禁止）。
> **P1-6（终审）定案**：`implHas` 把「`implArgs == nullptr` **或** `implArgs->empty()`」都视为「调用方未约束实参」——
> 上面条件已写成 `if (!implArgs || implArgs->empty() || matchCount > 1) { return matchCount == 1; }`，
> 否则「无实参的 `impl Iterator`」会因 `src.size() != 0` 被误判为不匹配。

**SemType 版定义**（`MetaMountChecker.cpp:126-129` 整体替换；Phase 7 的调用点 `evaluateBound`（`SemAnalyzer.cpp:586`）零改动）：

```cpp
// 旧（Phase 7）
bool SemAnalyzer::implHas(const SemType& concrete, const std::string& iface,
                          const std::vector<const SemType*>& /*implArgs*/) const {
    return implHas(semTypeDisplayName(concrete), iface);   // 复用旧重载（含 S2b 的内置 fallback）
}
// 新（Phase 8：把 implArgs 真正传下去；内置 fallback 由 string 版统一负责）
bool SemAnalyzer::implHas(const SemType& concrete, const std::string& iface,
                          const std::vector<const SemType*>& implArgs) {
    return implHas(semTypeDisplayName(concrete), iface, &implArgs);
}
```

**(e) 调用点**（`checkBound`，`MetaMountChecker.cpp:149/:155/:161`）——`checkBound` **非 const**（`SemAnalyzer.h:656`），`resolveType` 非 const（`:97`）⇒ 直接现解析。

**为什么不用 lambda 返回指针数组**：保活容器（`unique_ptr`）一旦在 lambda 内析构，返回的裸指针立刻悬垂。⇒ 保活容器与指针数组**都在 `checkBound` 的局部作用域**里活到 `implHas` 返回之后：

```cpp
// checkBound 的 Bound::Kind::Impl 分支开头（三处调用之前）：
    // Bound 的结构**不改**（`implArgs` 是 `vector<shared_ptr<TypeExpr>>`，值语义、3 处
    //   WhereClause 拷贝依赖它，见 Stmt.h:380-384）。此处现解析，保活到 implHas 返回。
    std::vector<std::unique_ptr<SemType>> keepAlive;
    std::vector<const SemType*> boundArgPtrs;
    keepAlive.reserve(b.implArgs.size());
    for (const auto& te : b.implArgs) {
        keepAlive.push_back(te ? resolveType(*te) : nullptr);
        boundArgPtrs.push_back(keepAlive.back().get());
    }
    // 三处调用改为：
    //   implHas(receiverTypeName(*m), b.name, &boundArgPtrs)
    //   implHas(t->name,             b.name, &boundArgPtrs)
```

**(f) `builtinImpl`（F25/D9）**：`MetaMountChecker.cpp:98-107` **一字不改**；精确版对空 args 命中即通过（`matchCount == 0` ⇒ `builtinImpl`）。

#### 6.4 `ModuleExports::types` 带 where + 跨模块 impl 导出（F26/F28/F37）

**(a) 载体**（`ModuleManager.h:38-47`）：

```cpp
struct ModuleExports {
    std::string nsName;
    std::unordered_map<std::string, std::unique_ptr<SemType>> types;
    std::unordered_map<std::string, FuncExport> funcs;
    std::unordered_map<std::string, FuncExport> ctors;
    std::unordered_map<std::string, std::vector<InterfaceSemType::MethodSig>> methods;
    // ---- feature-21 P8（P1-8）：跨模块泛型 type 的 where + 显式 impl ----
    std::unordered_map<std::string, const WhereClause*> typeWhere;          // 类型名 → 泛型约束
    std::unordered_map<std::string, std::vector<ImplRec>> impls;            // recordKey → 显式 impl
};
```

> `ImplRec` 定义在 `SemAnalyzer.h`（Sema 侧）；`ModuleManager.h` 需前向可用 ⇒ 把 `ImplRec` 定义**上移**到 `src/Sema/SemType.h` 或新建 `src/Sema/ImplRec.h`（推荐后者，`ModuleManager.h` 与 `SemAnalyzer.h` 都 include 它，避免循环）。**本稿按新建 `src/Sema/ImplRec.h` 写**：
> ```cpp
> #pragma once
> #include <string>
> namespace Aura {
> struct MethodDecl;   // 前向
> struct ImplRec { std::string iface; const MethodDecl* implDecl = nullptr; };
> } // namespace Aura
> ```

**(b) 填充侧**（`SemAnalyzer.cpp:348-374`，行号以实施时实际函数体为准 —— 终审 P2-5）：

```cpp
                case SymKind::TypeAlias:
                    e.types[name] = sym.type ? sym.type->clone() : ErrorSemType::make();
                    e.typeWhere[name] = sym.where;            // feature-21 P8（P1-8）：类型侧 where
                    ...
// extractExports 末尾（循环外）：
    // P0-4（终审）：容器类型不同（std::map vs std::unordered_map）⇒ **不能整体赋值**，逐条拷。
    for (const auto& [recKey, recs] : recordImplIfaces_) e.impls.emplace(recKey, recs);
    return e;
```

**(c) 导入侧**（`SemAnalyzer.cpp:291-299`）：

```cpp
    for (auto& [name, type] : exports.types) {
        Symbol sym;
        sym.kind = SymKind::TypeAlias;
        sym.name = alias.empty() ? name : (alias + "." + name);
        sym.type = type->clone();
        if (sym.type) qualifyRecordTypes(sym.type, alias);
        // feature-21 P8（P1-8）：跨模块泛型 type 的 where 随类型一起导入
        if (auto it = exports.typeWhere.find(name); it != exports.typeWhere.end())
            sym.where = it->second;
        symtab_.defineGlobal(std::move(sym));
    }
    // 显式 impl：合并进本模块 map（键 = alias + "::" + recordKey，与 importedMethods_ 的 :310 同款）
    for (const auto& [key, recs] : exports.impls) {
        const std::string qkey = alias.empty() ? key : (alias + "::" + key);
        auto& dst = recordImplIfaces_[qkey];
        dst.insert(dst.end(), recs.begin(), recs.end());
    }
```

**(d) 生命周期**：`WhereClause*` 指向依赖模块 AST（`ModuleInfo::ast` 编译期常驻，`main.cpp:652-677`）⇒ 只读安全（与 `FuncExport.where` 同款）。

**(e) 消费侧**：跨模块泛型 `type` 引用处（`TypeResolver` / `DeclChecker` 的泛型实参检查）读 `sym.where` 执行 `checkWhere`，与函数 where 同一入口。

#### 6.5 `src/Sema/Checker/CallInfer.cpp`：union 分支补 `genericMap` 求值（F27）

在 union 推断分支的返回类型计算处，对每个变体的泛型实参走 `applyGenericMap`（与 record 分支同款）；未绑定的泛型参数保留（不擦除）。**代码**（终审 P1-7 要求的可执行形态）：

```cpp
// 落点：CallInfer 的 union 分支——构造出 `UnionSemType` 之后、返回它之前。
//   （定位方式：`grep -n "UnionSemType" src/Sema/Checker/CallInfer.cpp`，Phase 7 实测在 `:380-419` 一带；
//    变量名 `genericMap` / `u` 以实际函数体为准，本段是**形状**而非编号承诺。）
    for (auto& vt : u->variants) {                 // u = 本分支新建的 UnionSemType
        if (!vt) continue;
        vt = applyGenericMap(*vt, genericMap);     // feature-21 P8（F27）：与 record/ctor 分支同款
    }
```

> `applyGenericMap` 的签名与 record 分支一致（`SemTypeUtils.h`）；`genericMap` 是该分支既有的 `std::map<std::string, const SemType*>`。
> 若实测发现 union 分支**没有** `genericMap` 变量（只在外层有），则把它作为参数传入该分支的 helper——**不得**为了省事擦除变体。

#### 6.6 `src/Sema/SemTypeUtils.cpp:633-639`：`callableOriginsFromType` 保留含未绑定泛型的 origins（F27）

```cpp
// 旧
    if (auto* f = dynamic_cast<const FuncSemType*>(&initTy)) {
        if (containsUnboundGenericParam(f)) return {};
        return originsOf(initTy);
    }
// 新
    if (auto* f = dynamic_cast<const FuncSemType*>(&initTy)) {
        // feature-21 P8（F27）：含未绑定泛型的签名**保留** origins（调用点据此做约束检查）；
        //   擦除只发生在「生成 C++ 包装」侧（ExprClosure），不在 Sema 的 origins 面。
        return originsOf(initTy);
    }
```

> ⚠️ 这条改动会让既有「未绑定泛型闭包 → erased」的用例从「无 origins」变成「有 origins」。回归面：`test/sema/test_sema_functype.cpp`、`test/compile_time/*`。若出现期望 erased 的失败用例，**先复核**是否属于「本应精确」的路径（T49 断言 Callable 标注约束生效），不得为了绿灯回退本改动。

#### 6.7 `src/CompileTime/Evaluator.cpp:1042-1056` 的 union 分支 — 无改动

（F27 的消费者在 6.5/6.6；编译期求值不受影响。）

#### 6.8 D9 文档落点（代码一字不改）

- `MetaMountChecker.cpp:98-107` **不动**（`int`/`float`/`bool` → `Comparable`；`string` → `Comparable`+`Stringer`）。
- `READMEs/17-compile-time.md` 的 `#where`/`impl` 章节：把标量豁免写成**规范级说明**（现自述于 `:498`），补「为什么」（标量无法声明 impl 方法）。
- `READMEs/03-types.md` 标量章节交叉引用。
- `issues/features/feature-21-progress.md` 记录「规范 §11 的标量豁免以 READMEs/17 为准（v0.4.2 修订）」。

#### 6.9 同步 Phase 7 的裸名降级表述（P1-5，终审要求）

| 落点 | 旧 | 新 |
| :-- | :-- | :-- |
| `test/sema/test_sema_where.cpp:180-189`（W13b） | `TEST(sema_where, w13b_bare_name_match_is_known_degradation)` + `EXPECT_NO_ERRORS(diag);` | 改名 `w13b_impl_typeargs_mismatch_is_rejected`，断言 `EXPECT_DIAG_CONTAINS(diag, "does not implement")`（源码不变） |
| `test/sema/test_sema_where.cpp`（新增 **W13c**） | — | 同形但 `impl Iterator<int>` + `Iterator<int>` ⇒ `EXPECT_NO_ERRORS(diag)`（正向锁定） |
| `change.md` §5 边界 10（Phase 7 稿） | 「按裸名匹配」 | 「Phase 8 起**精确比较**：`impl Iterator<int>` 与 `<string>` 不再等价；同实参照常通过」 |
| `READMEs/17` 的 `#where` 使用限制表 | 「接口泛型实参按裸名」 | 「已精确比较（Phase 8）」 |
| `plan/feature-21-phase7.md` 相关边界行 | （无注记） | 追加一行：`> ⚠️ 已被 Phase 8 取代（implHas 改为精确比较，见 change.md 阶段 6）。` |

**本阶段测试**：T43、T44、T45、T46、T47、T48、T49、T50、T50b。

**本阶段出口**：类型位求值可用；泛型约束精确（含跨模块 type 与 impl 实参）；内置标量豁免已文档化；全量 **1848 + 9**。

---

### 阶段 7：B10 文档收尾

**目标**：READMEs 与实现/规范完全对齐。

**前置门禁**：阶段 0–6 全部提交（文档描述的实现必须在盘上）。

**文件清单**：`READMEs/17-compile-time.md`、`READMEs/03-types.md`、`READMEs/09-pattern-matching.md`、`READMEs/02-lexical.md`、`READMEs/appendix-b-cheatsheet.md`、`plan/known-degradations.md`。

#### 7.1 「运行期 collect 可读挂载」的表述（F31，**两处**）

| 位置 | 现状（实测） | 改为 |
| :-- | :-- | :-- |
| `READMEs/17-compile-time.md:424` | 「…`reflect.collect` 可在**运行期**读出挂载表」 | 「可在运行期读出挂载**条目**（`name()`/`kind()`）；字段值经 `Entry.metadata()` 读（Phase 8）」 |
| `READMEs/17-compile-time.md:514` | 表格行「运行期 `collect` 可读（5b）」 | 「运行期 `collect` 可读（5b 起；字段值见 `Entry.metadata()`，Phase 8）」 |

> ⚠️ **不是** `:538-541`（那是「类型名非限定 / 类型可见性 / `Any` 5b 仅承载 int / 零成本」另四条）。`:540` 的「`Any` 5b 仅承载 int」**必须**同批改（阶段 2 已完成四类）——否则阶段 7 的 `grep 无「5b」` 出口会红。

#### 7.2 `READMEs/17 §17.2.2`：无括号插入按 AST（B6）

保留 AST 语义（`#N*2` = 14），注明规范 §8.6.2 的文本展开作废（v0.4.2 修订）。

#### 7.3 `READMEs/03-types.md`：enum 章节 + `Any` 语义

- enum：`kind() == "enum"`、`variants()` / `value()` 形态（阶段 3 已含）。
- `Any`：A1–A4 四条铁律 + 「`[2, "d"]` 允许（联合 `int|string`）/ 同一位置定型后不可换」+ 「`typeInfoOf` 查不到 = 编译器 bug」。

#### 7.4 `READMEs/09-pattern-matching.md`：enum 匹配（阶段 3 已含，只补 `kind` 值域）

#### 7.5 `READMEs/02-lexical.md`：软关键字补 `pub` / `and` / `or` / `not` / `#where`

#### 7.6 `READMEs/17` 的诊断速查：补本阶段全部新文案

| 文案（逐字） | 产生点 |
| :-- | :-- |
| `metadata '<X>' cannot be mounted on '<target>' (its '#where' restricts targets)` | 阶段 5-1（Sema） |
| `annotator '<X>' cannot be applied to '<target>' (its '#where' restricts targets)` | 阶段 5-4 |
| `annotators can be applied to 'fun'/'method' only (got 'type')` | 阶段 5-4 |
| `metadata '<X>' cannot be mounted on a compile-time declaration ('#type' / '#fun'); mount it on a type/method/interface/fun` | 阶段 5-3 |
| `annotating an interface is not supported (interfaces are not runtime metadata targets; …)` | 阶段 5-5 |
| `cannot assign 'string' to 'Any<int>'`（A3 编译期） | 阶段 2 |
| `'Any' already holds 'int', cannot store 'string'`（A3 运行期） | 阶段 2 |

#### 7.7 D8 / D9 留痕复核

- D8：`READMEs/17:607-608` 两行（实参 = 形参当前值 / `target` 被同名变量遮蔽时不展开）与 `QuoteSubstitute.cpp:199-223` 逐字对应。
- D9：`READMEs/17` 的标量豁免段与 `MetaMountChecker.cpp:98-107` 逐字一致（`int`/`float`/`bool` → `Comparable`；`string` → `+Stringer`）。

#### 7.8 `plan/known-degradations.md` 台账回写

- D 段：已裁定项标「已裁定（Phase 8）」。
- B1 条（现写 `MetaMountChecker.cpp:105-113` + 「Phase 8 后再做精确实参」）→ 标「Phase 8 修复（精确比较已落地，见 change.md 阶段 6）」。
- 新增两条已关闭缺口：F35（`TypeInfo.auraName`）、F23（类型位求值）。

**本阶段出口**：`grep -rn "5b" READMEs/17-compile-time.md` 无「仅承载 int」类过时表述；`grep -n "target.func" READMEs/17-compile-time.md` 命中 607/608；全量 + `Examples` 17/17 + `example/test.aura` md5 不变。

---

## §3 测试方案（T1–T50b = 57 条 + W13b/W13c）

> **编号口径**：本稿沿用 plan v7 的字母后缀体系 —— 57 条独立用例 = `T1–T50b`（`T9b/T9c/T15b/T20b/T32b/T42b/T50b` 均为独立编号）。**T1–T57 的「57」与本表的「57 条」是同一个量**，不是 57 个连号（plan 从未用 T51–T57）。`T16b` / `T16c` 是 T16 的**子断言**，单独成节只为可读性，**不重复计数**。

### 3.0 driver 约定（三条通道）

| 通道 | 用途 | 形态 |
| :-- | :-- | :-- |
| **A. `runMetaPipeline`** | 编译期管线（`#reflect` / `#where` / 注解器 / 类型位求值） | 复制 `test/compile_time/test_by_predicate.cpp:63-109` 的同名函数到本批两个新文件（**各自一份**，避免跨文件依赖）：parse → `CompilationDriver::expandSingleFile` → `DeclIndex/TypeIndex/MetaRegistry` → `EvalPass(meta)` → `EvalPass(expr)` → `SemAnalyzer::setMetaContext` + `analyze` |
| **B. 运行期直调** | `reflect.h/.cpp` 的 `Any` / `Entry` / `Type` / `VariantSpec` | `test/rt/test_reflect_enum.cpp` 提供**强定义**静态表（`namespace aura_rt::meta` 内），覆盖 `reflect_tables.cpp` 的 weak 空表；调 `TEST(ReflectEnumRuntime, ...)` |
| **C. `analyzeSource`** | 语法/诊断类（`#where` 限制、A3 编译错、`#X{}` 报错） | `test/sema/test_sema_where.cpp` 风格：`analyzeSource(src, diag)` + `EXPECT_DIAG_CONTAINS` / `EXPECT_NO_ERRORS` |

**断言宏**（`test/framework/test_framework.h`）：`TEST(Suite, Name)`、`EXPECT_TRUE/EXPECT_FALSE/EXPECT_EQ/EXPECT_CONTAINS`、`ASSERT_TRUE`；辅助 `EXPECT_DIAG_CONTAINS(diag, sub)` 宏按 `test_by_predicate.cpp:49-56` 原样复制。

**新增文件**（D7，CMake GLOB `CONFIGURE_DEPENDS` 自动纳入，`test/CMakeLists.txt:52-54`）：

- `test/compile_time/test_reflect_enum.cpp`：T1–T4、T7–T9（CodeGen 产物断言走 `compileSource`）、T20b、T33–T42b、T43–T50b。
- `test/rt/test_reflect_enum.cpp`：T5、T6、T10–T20、T21–T32b。

---

### 3.1 阶段 0：T1–T7（7 条；实施后以实测源码为准，见 §10.2）

> ⚠️ **实施修正（2026-12-03，实测）**：本节 T2/T3/T4/T6 的**最初草案**在真实管线上跑不通，已按实测改写如下（实施稿即最终版）。三处修正的原因：
> ① `#reflect.type_of(#reflect.type(#Color))` 恒走 `evalReflectTypeOf` 的 **Record** 分支（`\x1freflect.Type` → `"reflect.Type"`，既有 X7 回归已断言该 name）⇒ kind 恒 `"record"`；必须用**枚举值**（`Color.Red`）才落到 `Value::Kind::Enum`。
> ② `#H{}` 必须**紧跟**被挂载的声明（`#H{}` 后写 `type P`），放文件末尾会报 `metadata construct must be followed by a declaration`。
> ③ 阶段 0 时 `TypeInfo` 仍是 **9 字段**（`auraName` 在阶段 3 追加，见 §1.12 R-9）；新增 T7 把落点 ②（`kindNameOfInfo`）从「不可达」变「可达」。

#### T1 —— `#reflect.type(#Color).kind() == "enum"`（冒烟）

- **意图**：编译期 `#reflect.type` 路径（D1 落点 ④）的管线冒烟。
- **驱动**：A（`runMetaPipeline`）。
- **源码**：

```
enum type Color = { Red, Green, Blue }
#const K = #reflect.type(#Color).kind()
#fun check() -> bool { return #reflect.type(#Color).kind() == "enum" }
```
- **断言**：`EXPECT_TRUE(ok)`；`EXPECT_FALSE(diag.hasErrors())`。
- **说明**：`#const K` 未被引用时 ExpandConst 只删不展开 ⇒ 本用例**只作冒烟**，真实判别力由 **T3 的正/负例**与 **T7** 承担。

#### T2 —— `#reflect.type_of(<enum 值>).kind() == "enum"`（落点 ③）

- **意图**：`evalReflectTypeOf` 的 `Value::Kind::Enum` 分支。
- **驱动**：A。
- **源码**（**实测修正**：必须传枚举值，不能传 `#reflect.type(...)` 视图）：

```
enum type Color = { Red }
#type H #where { type : by #is_enum } = { }
#fun is_enum(t: #reflect.Target) -> bool {
    return #reflect.type_of(Color.Red).kind() == "enum"
}
#H{}
enum type Color2 = { A }
```
- **断言**：`EXPECT_NO_ERRORS(diag)`（谓词 false ⇒ `cannot be mounted here`）。
- **落点**：`test/compile_time/test_reflect_enum.cpp`。

#### T3 —— `by #f` 谓词里按 `kind() == "enum"` 分支（判别力）

- **意图**：编译期 kind 在谓词上下文（`#reflect.Target`）可用。
- **驱动**：A。
- **源码**（正例走落点 ④；负例把 `"enum"` 改 `"record"`）：

```
enum type Color = { Red }
#type H #where { type : by #is_enum } = { }
#fun is_enum(t: #reflect.Target) -> bool {
    return #reflect.type(#Color).kind() == "enum"
}
#H{}
enum type Color2 = { A }
```
- **断言**：正例 `EXPECT_TRUE(ok)` + `EXPECT_FALSE(diag.hasErrors())`；负例 `EXPECT_DIAG_CONTAINS(diag, "cannot be mounted here")`。

#### T4 —— `#reflect.Type` 视图（`#type` 合成记录）kind 仍为 `"type"`

- **意图**：`#type` 视图的 kind 是 `"type"`（bit10 优先），不能被 bit9 分支误伤。
- **驱动**：A。
- **源码**（**实测修正**：`#H{}` 紧跟 `type P`）：

```
#type Tag = { name: string }
#fun is_type(t: #reflect.Target) -> bool {
    return #reflect.type(#Tag).kind() == "type"
}
#type H #where { type : by #is_type } = { }
#H{}
type P = { x: int }
```
- **断言**：`EXPECT_NO_ERRORS(diag)`。

#### T5 —— 运行期 `reflect.type("Color").kind() == "enum"`

- **意图**：`kindNameOf` 的 Enum 分支（落点 ⑤）。
- **驱动**：B（强定义 `kTypeTable`，含一行 `{ "Color", static_cast<uint32_t>(TypeKindBits::Enum), nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u }` —— **9 字段**，阶段 0 的 `TypeInfo` 尚未追加 `auraName`）。
- **源码**（C++ 测试体）：`auto* t = type(GcString::make("Color")); ASSERT_TRUE(t); EXPECT_EQ(t->unwrap().kind()->view(), "enum");`
- **断言**：`EXPECT_EQ(std::string(k->view()), "enum")`；`EXPECT_NE(std::string(k->view()), "record")`。

#### T6 —— `Entry.kind()` 对类型条目返回 `"enum"`

- **意图**：`Entry::kind()` 走 `kindNameOf(&kTypeTable[index])`（`reflect.cpp:102`）。
- **驱动**：B（`kTypeTable` 同上）。
- **注意（实测）**：本用例**不**定义 `kAnnotTable` —— `Entry{1,0}.kind()` 不经 `collect`；而 `test/rt/test_reflect.cpp:46` 已强定义 `kAnnotTable`，同 exe 再定义会链接失败。
- **断言**：`EXPECT_EQ(Entry{1u,0u}.kind()->view(), "enum")`。

#### T7 —— `#reflect.Target.params[*].type.kind()` 对 enum 形参 == `"enum"`（落点 ② 收口）

- **意图**：`kindNameOfInfo` 的 `case K::Enum` 原先**不可达**（`parseTypeInfo` 一律 `Kind::Record`）；阶段 0 增补 `parseTypeInfo` 的 `TypeIndex` 判定后该分支**可达**。
- **驱动**：A。
- **源码**（正例 = enum 形参；负例 = `int` 形参）：

```
enum type Color = { Red }
#type H #where { fun : by #p_is_enum } = { }
#fun p_is_enum(t: #reflect.Target) -> bool {
    for p in t.params {
        if p.type.kind() == "enum" { return true }
    }
    return false
}
#H{}
fun g(c: Color) { }
```
- **断言**：正例 `EXPECT_NO_ERRORS(diag)`；负例（`fun h(n: int)`）`EXPECT_DIAG_CONTAINS(diag, "cannot be mounted here")`。

---

### 3.2 阶段 1：T7–T9c（5 条）

#### T7 —— 非泛型 record 的 `fieldCount > 0` 且内置标量字段的 `FieldInfo.type` 非空

- **意图**：`kFieldTable` 真值 + P0-1（内置 4 标量可寻址）。
- **驱动**：CodeGen 产物断言（`compileSource` + `EXPECT_CONTAINS(unit.impl + unit.metaImpl, ...)`）+ 运行期直调（T7 的双断言）。
- **源码**：

```
type Point = { x: int, name: string }
```
- **断言**：产物含 `"x", &kBuiltinInt, static_cast<uint32_t>(offsetof(Point, x)), false` 与 `"name", &kBuiltinString`；运行期 `Type{&kTypeTable[0]}.fields()->length == 2`，`fields[0].type().name()->view() == "int"`。
- **落点**：`test/compile_time/test_reflect_enum.cpp`（产物）+ `test/rt/test_reflect_enum.cpp`（直调）。

#### T8 —— fun 行 `paramCount > 0` 且内置标量形参的 `ParamInfo.type` 非空

- **意图**：`kParamTable` 真值 + `kSymbolTable.params` 指向它。
- **驱动**：产物断言。
- **源码**：

```
fun add(a: int, b: int) -> int { return a + b }
```
- **断言**：产物含 `{ "a", &kBuiltinInt, false, false }` 与 `kSymbolTable` 行里 `kParamTable + 0, 2u`；运行期 `Entry{0,0}.params()->length == 2`。

#### T9 —— `kMethodTable` 逐条名字 = `"Point.move"` 形态、`owner` 指向类型、`methodCount` 正确

- **意图**：每类型一段（防错序/串类型）。
- **驱动**：产物断言 + 运行期。
- **源码**：

```
type Point = { x: int }
fun (self Point) move(dx: int, dy: int) { }
fun helper() { }
fun (self Point) norm() -> int { return 0 }
```
- **断言**：`kMethodTable` 段内条目名**逐条**为 `{"Point.move", "Point.norm"}`（顺序 = 声明序）；`kTypeTable[0].methodCount == 2`；`kTypeTable[0].methods[0].owner == &kTypeTable[0]`；`kSymbolTable` 的**行序与 index 不变**（`kSymbolTable[1].name == "Point.move"`、`[2] == "helper"`、`[3] == "Point.norm"`）。

#### T9b —— `FieldInfo.offset` 与运行时 `offsetof` 一致（含 External 跨模块）

- **意图**：`offsetof` 表达式正确（含 record 派生 `GcObject` 的非 standard-layout 情形）。
- **驱动**：运行期直调 + 双文件探针。
- **源码**：

```
// a.aura: type Point = { x: int, y: int, name: string }
// main.aura: import "a.aura" as a; let p: a.Point = { x = 1, y = 2, name = "n" }
```
- **断言**：`&reinterpret_cast<const char*>(&p.x) - reinterpret_cast<const char*>(&p) == kFieldTable[0].offset`；`offsetof(aura_mod_a::Point, y) == kFieldTable[1].offset`（shell 探针，非单测）。
- **落点**：`test/rt/test_reflect_enum.cpp` + `scripts/f21_p8_probe_enum_import/` 同款双文件。

#### T9c —— 多文件 External 模式的表 TU 能编过（P0-新2 回归）

- **意图**：`emitMetaImpl` 的 `#include "<stem>.aura.h"` + `<cstddef>` + pragma。
- **驱动**：shell 探针（`aurac a.aura main.aura --cpp out -S` → 编译 `out/aura.meta.cpp`）。
- **断言**：`aura.meta.cpp` 第 1-4 行含 `#include "aura.meta.h"`、`#include <cstddef>`、`#include "a.aura.h"`、`#include "main.aura.h"`；`g++ -fsyntax-only -I runtime -I out out/aura.meta.cpp` 退出码 0。

---

### 3.3 阶段 2：T10–T20b（13 条）

#### T10 —— `Any` 四类装箱与读取

- **驱动**：B。
- **源码（C++）**：

```cpp
const meta::TypeInfo* ti = &meta::kBuiltinInt;
Any a = Any::of_int(ti, 42);
EXPECT_EQ(a.as_int(), 42); EXPECT_TRUE(a.as_float() == 0.0); EXPECT_TRUE(a.as_ptr() == nullptr);
Any f = Any::of_float(&meta::kBuiltinFloat, 1.5); EXPECT_TRUE(f.as_float() == 1.5);
```
- **断言**：四类各自 `kind` 正确；跨 kind 读取返回零值（**不**做转换）。

#### T11 —— `[2, "d"]` 推断为联合 `int|string`（A3 允许）

- **驱动**：C（`analyzeSource`）。
- **源码**：

```
fun f() { let a: [Any] = [2, "d"] }
```
- **断言**：`EXPECT_NO_ERRORS(diag)`；产物（`compileSource`）含 `aura_rt::Array<aura_rt::Variant<int32_t, aura_rt::GcString*>>*`。

#### T12 —— `let a: Any = 5; a = "s"` 编译错（A3 禁止）

- **驱动**：C。
- **源码**：

```
fun f() { let a: Any = 5  a = "s" }
```
- **断言**：`EXPECT_DIAG_CONTAINS(diag, "cannot assign 'string' to 'Any<int>'")`（**文案必须与本稿 §7.6 一致**；若 Sema 既有 assign 文案是 `type mismatch`，则以实际文案为准并同步 §7.6 —— 二者只能有一个真源）。

#### T13 —— 动态 `Any` 首次定型

- **驱动**：B（构造 `Any a; a.type_ = nullptr;` 后模拟两次写入路径的 runtime helper）。
- **断言**：首次写 `int` 后 `kind == I64`；再写 `string` 走运行期检查分支 ⇒ `catchTypeError` 命中 `already holds 'int'`（若本阶段只提供 helper、不接 Sema，则 T13 断言 helper 的 kind 检查函数）。

#### T14 —— `invoke` 四类实参（int/float/string/record）

- **驱动**：B（`kSymbolTable` 强定义 + 四个 fake materialize）。
- **断言**：`CallArg::of(v.i/v.f/v.p)` 分派正确；结果四类各回一种（`of_int/of_float/of_ptr/none`）。

#### T15 —— `invoke` 的 method 接收者 = `args[0]`（P2-4）

- **驱动**：B。
- **断言**：`Entry{0, <method idx>}` + `args[0]` 为接收者 ⇒ 成功；`args` 空 ⇒ TypeError 文案含 `receiver`。

#### T15b —— 泛型实例 `Pair<int,string>` 的容器条目 `fields` / `typeParams` 非空（D10）

- **驱动**：产物断言 + 运行期。
- **源码**：

```
type Pair<A, B> = { first: A, second: B }
fun f(p: Pair<int, string>) { let a: Any = p }
```
- **断言**：`kContainerTypeTable` 含 `"Pair<int, string>"`；`fieldCount == 2`；`typeParams == {&kBuiltinInt, &kBuiltinString}` 且 `typeParamCount == 2`；`kTypeTable` 的 `Pair` 行 `fieldCount == 0 && methodCount == 0 && typeParamCount == 0`（声明级全 0）。

#### T16 —— `Entry.metadata()` 读挂载字段值（F13）

- **驱动**：B（`kAnnotTable` + `kAnnotFieldTable`）。
- **断言**：`Entry{0,0}.metadata()->length == 2`；`metadata()[0].name()->view() == "name"`；**`metadata()[0].type().name()->view() == "string"`**（`kAnnotFieldTable` 行填 `&kBuiltinString`，不得为 nullptr）。

#### T16b（子断言）—— 闭包捕获 `Any` 后触发 GC

- **驱动**：B + `GcHeap` 手动 `collect`（ASAN 模式跑）。
- **断言**：GC 后闭包内 `Any` 的 `v.p` 仍指向同内容（非悬垂）；无 ASAN 报错。

#### T16c（子断言）—— `Array<Any>` 中 string 在 GC 后仍可读

- **驱动**：B。
- **断言**：`ArrayChunk<Any>::desc()` 的 `inlineArrayFields[0].elemGCOffset == offsetof(Any, v.p)`；GC 后元素 `as_ptr()` 内容不变。

#### T17 —— `type_of` 运行期

- **驱动**：B。
- **断言**：`type_of(obj)` 返回对象 desc 对应的 `TypeInfo`（用 `_desc` 地址反查）；未知对象 ⇒ `"<unknown>"`。

#### T18 —— `callable`（生产者 = 阶段 2 的 Fun 容器条目）

- **驱动**：B（`kContainerTypeTable` 一条 `TypeKindBits::Fun`）。
- **断言**：`callable(Any::of_ptr(funTi, obj))` 为 true；对 `int` 条目为 false。

#### T19 —— `invoke` 结果按 `sym->returnType` 建 `Any`

- **驱动**：B。
- **断言**：`returnType == &kBuiltinFloat` 且结果 F64 ⇒ `r.type_ == &kBuiltinFloat`；`returnType == nullptr` ⇒ 回落到 kind 对应内置标量。

#### T20 —— `typeInfoOf` 正常路径不返回 `"<unknown>"`

- **驱动**：B。
- **断言**：`typeInfoOf("int") == &kBuiltinInt`；`typeInfoOf("Point") != nullptr`；`typeInfoOf("Nope")->name == std::string_view("<unknown>")`（Release 分支；Debug 下该调用会断言 ⇒ 测试只在 Release 跑或 `#ifndef AURA_DEBUG` 包裹）。

#### T20b —— 编译期 `#reflect.Type.id()/fields()/methods()`（F32）

- **驱动**：A。
- **源码**：

```
type Point = { x: int, y: int }
fun (self Point) move() { }
#fun ok(t: #reflect.Target) -> bool {
    let ty = #reflect.type(#Point)
    return ty.id() > 0 and ty.fields().len() == 2 and ty.methods().len() == 1
}
#type H #where { type : by #ok } = { }
#H{}
```
- **断言**：`EXPECT_NO_ERRORS(diag)`。

---

### 3.4 阶段 3：T21–T32b（13 条）

#### T21 —— `variants()` 形态 1

- **驱动**：B（`kEnumVariantTable` 三行 + `kTypeTable` 的 `"Color"` 行）。
- **断言**：`Type{&colorTi}.variants()->length == 3`；`variants()[0].name() == "Red"`；`tag() == 0`；`value()` 为 `none`。

#### T22 —— `variants()` 形态 2 标量

- **驱动**：B。
- **断言**：绑定 float 的变体：`value()` 为 some，`kind == F64`，`as_float() == 1.5`。

#### T23 —— `variants()` 空表

- **驱动**：B（无变体的 enum 行）。
- **断言**：`variants()->length == 0`（不崩）。

#### T24 —— 跨模块 `variants()` 在导入方命中（D6）

- **驱动**：双文件探针 + 运行期。
- **断言**：`out/aura.meta.cpp` 只有**一行** `"Color"`；导入方 `type("Color").variants()->length == 3`。

#### T25 —— `value()` 形态 2 string（getter 路径）

- **驱动**：B（`getter` 指向一个返回 `GcString*` 的静态函数）。
- **断言**：`value()->unwrap().kind == Ptr` 且 `as_ptr() != nullptr`；GC 后仍有效（getter 内 root）。

#### T26 —— `value()` 形态 2 record

- **驱动**：B。
- **断言**：`value()->unwrap().type_->name == "Point"`。

#### T27 —— `value()` 形态 2 `None`（值语义）

- **驱动**：B（`valueKind = 1`、`scalar = 0`、`valueTypeName = "None"`）。
- **断言**：`value()->unwrap().kind == I64`。

#### T28 —— `kind == "enum"` 在运行期 `Entry.kind()`

- **驱动**：B。
- **断言**：同 T6 的断言（独立用例编号；B 的表条目不同）。

#### T29 —— `VariantSpec` 不透明类型行为与 `Field` 一致

- **驱动**：C（`analyzeSource`）。
- **源码**：`fun f() { let v: reflect.VariantSpec }`（不可构造 ⇒ 预期 Sema 报「无法构造不透明类型」或放行；按 `reflect.Type` 的既有行为对齐）。
- **断言**：与 `let t: reflect.Type` 的现有诊断**逐字一致**（复制该用例的期望）。

#### T30 —— `variants()` 对非 enum 类型恒空

- **驱动**：B。
- **断言**：`type("Point").variants()->length == 0`。

#### T31 —— 变体表门控（D5）：无 `import reflect` ⇒ 产物无 `kEnumVariantTable`

- **驱动**：`compileSource`（`cfg.reflectUsed = false`）。
- **断言**：`EXPECT_TRUE(unit.metaImpl.find("kEnumVariantTable") == std::string::npos)`。

#### T32 —— `Type::name()` 保持裸名（P2-3）

- **驱动**：B。
- **断言**：`type("a.Color")` 命中后 `Type.name()->view() == "Color"`（**不是** `"a.Color"`）。

#### T32b —— `typeByName("a.Color")` 经 `auraName` 限定命中

- **驱动**：B（`kTypeTable` 一行的 `auraName = "a.Color"`）+ 产物断言。
- **断言**：`type("a.Color").has_value()`；`type("x.Color")`（别名 ≠ stem）返回 none（**正确行为**，注释写清）；产物断言 `kTypeTable` 行含 `", \"a.Color\""`。

---

### 3.5 阶段 4：T33–T35（3 条）

#### T33 —— `#Command{name="/x"}.describe()`

- **驱动**：A。
- **源码**：

```
#type Command = { name: string }
fun (self #Command) describe() -> string { return "cmd:" + self.name }
#fun probe() -> bool {
    let c = #Command{ name = "/x" }
    return c.describe() == "cmd:/x"
}
```
- **断言**：`EXPECT_NO_ERRORS(diag)`；若 describe 返回错值，`probe` 的调用点无判别力 ⇒ 改用 `#type H #where { type : by #probe }` 包裹（通过 = true）。

#### T34 —— `#Command` 作 `#const` 的存储

- **驱动**：A。
- **源码**：

```
#type Command = { name: string }
#fun probe() -> bool {
    let c = #Command{ name = "/y" }
    return c.name == "/y"
}
#type H #where { type : by #probe } = { }
#H{}
```
- **断言**：`EXPECT_NO_ERRORS(diag)`。

#### T35 —— 方法内 `self` 字段访问

- **驱动**：A。
- **断言**：同 T33 的 `self.name` 路径；再补一个 `self` 上调用另一编译期方法的用例（`c.describe().len() > 0`）。

---

### 3.6 阶段 5：T36–T42b（8 条）

#### T36 —— `#where { fun }` 的注解器**不能**贴 type

- **驱动**：C。
- **源码**：

```
#type Tag = { name: string }
#fun tagger(x: #reflect.Target) #where { fun } { }
#tagger{}
type P = { x: int }
```
- **断言**：`EXPECT_DIAG_CONTAINS(diag, "cannot be mounted on 'type' (its '#where' restricts targets)")`。

#### T37 —— 非 Code 的 `#fun` 写 `#where` ⇒ 明确报错

- **驱动**：C。
- **源码**：

```
#fun bad(x: #reflect.Target) #where { fun } -> bool { return true }
#type H #where { type : by #bad } = { }
#H{}
type P = { x: int }
```
- **断言**：`EXPECT_DIAG_CONTAINS(diag, "cannot be mounted on 'type'")`（`#where` 限制生效）。

#### T38 —— 注解器贴 method：**真的织入**（不是只放行）

- **驱动**：C/A。
- **源码**：

```
fun mark() -> int { return 7 }
#fun Mark(target: #reflect.Target) -> Code { return Aura { mark() } }
type P = { x: int }
#Mark()
fun (self P) m() -> int { return 1 }
```
- **断言**：`EXPECT_NO_ERRORS(diag)`；**产物断言**：`P::m` 的函数体**被替换**——含 `mark()`、**不含** `return 1`（这才能证明 `applyOne` 对 `MethodDecl` 真的跑了、`injectSplice` 把 splice 落进 method body）。
- **反向断言**（同批）：`#Mark()` 贴 `type Q = { y: int }` ⇒ 恰好 1 条 `annotators can be applied to 'fun'/'method' only`。

#### T39 —— interface 挂载（维持报错，F21）

- **驱动**：C。
- **源码**：

```
#type Tag = { name: string }
interface I { foo() -> int }
#Tag{ name = "t" }
#tagger{}   // 若用 #tagger 需先声明；本用例用 #Tag{}
```
- **断言**：`EXPECT_DIAG_CONTAINS(diag, "annotating an interface is not supported")`（新文案）。

#### T40 —— `#X{}` 贴 `#type` ⇒ 明确报错（F19a）

- **驱动**：C。
- **源码**：

```
#type Tag = { name: string }
#Tag{ name = "x" }
#type M = { n: int }
```
- **断言**：`EXPECT_DIAG_CONTAINS(diag, "cannot be mounted on a compile-time declaration")`。

#### T41 —— `target.func()` 形参重赋值后读到**新值**（D8）

- **驱动**：A。
- **源码**：

```
#fun apply_sql(sql: string) -> string { return target.func() }
fun run(q: string) -> string { return q }
#fun probe() -> bool {
    let r = #apply_sql("SELECT 1")
    return r == "SELECT 1"
}
```
- **断言**：`EXPECT_NO_ERRORS(diag)`（若 `target.func` 不是新值，产物字符串错 ⇒ 运行时断言；本用例以「编译期产物含 `(fun(sql)` 形态 + 运行 example」双保险）。

#### T42 —— 同名局部变量命中 `shadowed()` 时**不展开**（既有行为回归锁定）

- **驱动**：A。
- **源码**：

```
#fun f(target: int) -> string { return "x" }
fun g() -> string { return #f(1) }
```
- **断言**：`EXPECT_NO_ERRORS(diag)`；产物**不含** `target.func` 展开痕迹（既有行为，不改）。

#### T42b —— `#X{...}` 在 `#fun` 上「不静默」

- **驱动**：C。
- **源码**：

```
#type Tag = { name: string }
#Tag{ name = "x" }
#fun cf() -> int { return 1 }
```
- **断言**：`EXPECT_DIAG_CONTAINS(diag, "cannot be mounted on a compile-time declaration")`（**二者之一**：本稿选报错；若改为实现，则断言产物含该记录且无诊断——**不得**两边都不断言）。

---

### 3.7 阶段 6：T43–T50b（9 条）

#### T43 —— 数组长度求值 `[0; #n]`

- **驱动**：C。
- **源码**：

```
#const N = 4
fun f() -> [int] { let a: [int; #N] = []  return a }
```
- **断言**：`EXPECT_NO_ERRORS(diag)`；产物含长度常量 `4`（不是 `#N`）。

#### T44 —— `#fixed(int, 16)` 求值

- **驱动**：C。
- **源码**：

```
#const W = 16
type Buf = #fixed(int, #W)
fun f() { let b: Buf }
```
- **断言**：`EXPECT_NO_ERRORS(diag)`；产物含 `16`。

#### T45 —— `impl Iterator<int>` 与 `<string>` 不再等价（W13b 改向）

- **驱动**：C。
- **源码**：同 W13b（`test/sema/test_sema_where.cpp:180-189`）。
- **断言**：`EXPECT_DIAG_CONTAINS(diag, "does not implement")`。

#### T46 —— 同实参照常通过（W13c 正向）

- **驱动**：C。
- **源码**：

```
type S = { v: int }
fun (self S impl Iterator<int>) next() -> Optional<int> { return none() }
fun collect(it: <It>) where { It impl Iterator<int> } { }
fun caller() { let s: S = { v = 1 }; collect(s) }
```
- **断言**：`EXPECT_NO_ERRORS(diag)`。

#### T47 —— 跨模块 `where`（函数）

- **驱动**：双文件探针。
- **断言**：依赖模块的 `fun need<T> where { T impl Cmp }` 在导入方调用不满足约束 ⇒ 诊断命中。

#### T48 —— union 分支检查

- **驱动**：C。
- **源码**：

```
type A = { x: int }
type B = { y: int }
fun (self A impl Comparable<A>) cmp(o: A) -> int { return 0 }
fun f(v: A | B) { if v == v { } }
```
- **断言**：`EXPECT_DIAG_CONTAINS(diag, "does not implement Comparable")`（B 分支缺 impl）。

#### T49 —— `Callable` 标注约束生效（F27）

- **驱动**：C。
- **源码**：

```
fun need(f: Callable<int>) -> int { return f(1) }
fun g<T>(x: T) -> T { return x }
fun caller() { let c: Callable<int> = g  need(c) }
```
- **断言**：`EXPECT_NO_ERRORS(diag)`（`callableOriginsFromType` 保留 origins 后，`g` 的约束按 `int` 检查）。

#### T50 —— `implHas` 精确比较后**无 ASAN 报错**

- **驱动**：C + ASAN 模式。
- **断言**：T45/T46 在 ASAN 下跑一遍无 `AddressSanitizer` 输出（`ImplRec` 存 AST 指针、现场解析无悬垂）。

#### T50b —— 跨模块泛型 **type** 的 where 生效（`typeWhere`）

- **驱动**：双文件探针。
- **源码**：

```
// a.aura: type Grid<T> where { T impl Comparable<T> } = { item: T }
// main.aura: import "a.aura" as a; fun f(g: a.Grid<int>) { }
```
- **断言**：`int` 满足内置 `Comparable` ⇒ 通过；换 `type Q = { z: int }`（无 impl）⇒ 诊断命中 `does not implement`。

---

### 3.8 Phase 7 同步：W13b / W13c（不计入 57 条）

| 编号 | 文件:行 | 旧 | 新 |
| :-- | :-- | :-- | :-- |
| **W13b** | `test/sema/test_sema_where.cpp:180-189` | `w13b_bare_name_match_is_known_degradation` + `EXPECT_NO_ERRORS` | `w13b_impl_typeargs_mismatch_is_rejected` + `EXPECT_DIAG_CONTAINS(diag, "does not implement")`；注释改为「Phase 8 起精确比较」 |
| **W13c** | 同文件（W13b 之后新增） | — | 同形源码但 `impl Iterator<int>` + 要求 `Iterator<int>` ⇒ `EXPECT_NO_ERRORS(diag)` |

> **交叉自查（硬要求）**：W13b 的源码与 T45 相同、断言方向相同；W13c 与 T46 相同。**两处只能有一个真源**：T45/T46 放在新文件 `test/compile_time/test_reflect_enum.cpp` 会与 `test_sema_where.cpp` 的 W13b/W13c 重复 → **本稿裁定：T45/T46 不新建用例，直接复用 W13b/W13c**（即阶段 6 的「+9」里 T45/T46 计入的是**修改/新增既有文件的两个用例**）。§4 的交叉表按此口径。

---

## §4 边界与降级（实现 ↔ 测试交叉自查表）

> 每条边界：实现章节 → 测试编号 → 是否「已知限制」（+ 理由）。**数字必须与 §2 的实现一致**（差 1 会让全量单测红，见 `AGENTS.md` §三-2）。

| 编号 | 边界 | 实现章节 | 测试 | 已知限制？ |
| :-: | :-- | :-- | :-- | :-- |
| E-1 | enum 的 `kind` 编译期/运行期 5 条路径 | §2 阶段 0 | T1–T6 | 否 |
| E-2 | `#type` 合成记录仍是 `"type"`（bit10 优先） | §2 阶段 0-⑤ | T4 | 否 |
| E-3 | `ParamInfo.has_default` 末位追加、既有 3 值聚合合法 | §2 1.1 | T8 | 否 |
| E-4 | 内置 4 标量 `TypeInfo` 可被生成表取址 | §2 1.2/1.3 | T7/T8 | 否 |
| E-5 | `kMethodTable` 每类型一段、`kSymbolTable` 序不变 | §2 1.9-C/E | T9 | 否 |
| E-6 | External 模式 `offsetof` 可见性（include 模块头 + cstddef + pragma） | §2 1.9-A | T9b/T9c | 否 |
| E-7 | 泛型**声明**级 fields/methods/typeParams 全 0 | §2 1.6/1.9-D（D10） | T15b 的反向断言 | 否（语义上不存在） |
| E-8 | 泛型**实例**级全填（进 `kContainerTypeTable`） | §2 2.9（D10） | T15b | 否 |
| E-9 | `Any` 四类 + 跨 kind 读取返回零 | §2 2.2 | T10 | 否 |
| E-10 | `[2,"d"]` = 联合、`Any` 换型编译错 | §2 2.7 | T11/T12 | 否 |
| E-11 | 动态 `Any` 首次定型 + 后续类型校验 | §2 2.2/2.8 | T13 | 否 |
| E-12 | `Any` 的 GC 三路径（Array/Optional/record 字段） | §2 2.4/2.8 | T16b/T16c（子断言） | 否 |
| E-13 | `Any` 的根保护五条（局部/形参/返回/闭包/runtime 窗口） | §2 2.8 + design §4.1(c) | T16b（闭包）；参数/返回无独立用例 ⇒ **以 T16b + 产物断言覆盖** | **部分**：形参/返回的根是「产物形态」断言（`EXPECT_CONTAINS` 产物含 `GcRootHandle<aura_rt::GcObject*> _any_p_`），无独立 GC 压测 |
| E-14 | `typeInfoOf` 兜底 = 断言 / 静态未知条目 | §2 2.3-B | T20 | 否（Debug 下断言路径不测，Release 测 `<unknown>`） |
| E-15 | `typeByName` 两级匹配、无「尾段唯一」 | §2 2.3-A/3.10 | T32/T32b | 否（别名 ≠ stem 时不命中 = **正确**） |
| E-16 | 变体表门控 `reflectUsed` | §2 3.6（D5） | T31 | 否 |
| E-17 | 形态 2 的 getter 仅指针类；值语义走 `scalar` | §2 3.5 | T22/T25/T26/T27 | 否 |
| E-18 | 跨模块变体表（声明模块产行、导入方不重复） | §2 3.4（D6） | T24 | 否 |
| E-19 | 注解器 `#where` 限制目标 | §2 5.1/5.2/5.4 | T36/T38 | 否 |
| E-20 | `#X{}` 在 `#type`/`#fun` 上不静默 | §2 5.3 | T40/T42b | 否（选**报错**） |
| E-21 | interface 挂载维持报错（文案更正） | §2 5.5 | T39 | **是**（已知限制：interface 不进 `kTypeTable`，挂载到不了运行期） |
| E-22 | `target.func()` 实时读形参 / 遮蔽不展开 | §2 5.6（D8） | T41/T42 | 否 |
| E-23 | 类型位求值（数组长度 / `#fixed`） | §2 6.1/6.2 | T43/T44 | **部分**：只覆盖数组长度与 `#fixed` 的表达式位；其它类型槽（record 字段类型内的表达式）走同一递归 ⇒ 无独立用例 |
| E-24 | `implHas` 精确比较（长度 + 逐项 equals） | §2 6.3 | T45/T46/T50 | 否 |
| E-25 | 同名接口多份实现且调用方无实参 ⇒ 不猜（返回 false） | §2 6.3(d) | 无独立用例 ⇒ **以 T45 的负例覆盖**（`<string>` 与 `<int>` 两份时不再恒通过） | **是**（已知语义：调用方给不出实参时不猜，宁可报错） |
| E-26 | 跨模块 `typeWhere` / `impls` | §2 6.4 | T47/T50b | 否 |
| E-27 | `callableOriginsFromType` 保留未绑定泛型 origins | §2 6.6 | T49 | **是**：会让既有 erased 用例改变行为，回归面需全量确认 |
| E-28 | D9 内置标量豁免（代码不改） | §2 6.8 | 既有 W11a 用例（不改） | 否（文档化） |
| E-29 | `callable()` 的 Fun 生产者 = `kContainerTypeTable` 条目 | §2 2.2/2.9 | T18 | 否 |
| E-30 | `typeParams` 声明级 = `nullptr`（不是空表） | §2 1.9-D | T15b 反向断言 | 否 |

> **自查结论**：§2 的每条边界都有对应测试（E-13/E-21/E-23/E-25/E-27 标注了已知限制与理由）；**没有任何「§2 写了、§3 不测、也没写理由」的条目**。

---

## §5 回滚与提交粒度

### 5.1 提交边界（每阶段一次 commit）

| 阶段 | commit 范围 | 回滚方式 |
| :-: | :-- | :-- |
| 0 | `SemAnalyzer.cpp/.h`、`Evaluator.cpp`、`reflect.cpp` | `git revert <sha>` |
| 1 | `meta.h`、`reflect_tables.cpp`、`reflect.cpp`、`MetaCollect.h/.cpp`、`CodeGen.h/.cpp`、`DeclGen.cpp`、`MetaEmit.cpp`、`main.cpp`、`test/rt/test_reflect.cpp` | `git revert <sha>`；**注意** `meta.h` 的表 extern 是阶段 2/3 的前置契约 ⇒ 只回滚本阶段即可（阶段 2/3 未提交时无依赖） |
| 2 | `reflect.h/.cpp`、`ptr_layout.h`（新建）、`array.tcc`、`optional.h`、`SemType.h/.cpp`、`Assignability.cpp`、`SemTypeUtils.cpp`、`ExprInfer.cpp`、`TypeMap.cpp`、`ExprGen.cpp`、`StmtLet.cpp`、`DeclFun.cpp`、`StmtControl.cpp`、`Evaluator.cpp`、`reflect.aurai`、`test/rt/test_reflect.cpp`（`Any` 聚合改写法） | `git revert <sha>`；`test_reflect.cpp` 的 5 处 `Any{&kFakeInt, 7}` 必须**同批**改回 |
| 3 | `meta.h`、`reflect_tables.cpp`、`MetaCollect.h/.cpp`、`CodeGen.cpp`、`DeclEnum.cpp`、`MetaEmit.cpp`、`BuiltinRegistry.h`、`reflect.h/.cpp`、`reflect.aurai`、`test/rt/test_reflect.cpp` | `git revert <sha>`（`TypeInfo` 10 字段 ⇒ 9 字段要同批） |
| 4 | `DeclIndex.h/.cpp`、`Evaluator.cpp` | `git revert <sha>` |
| 5 | `MountTarget.h`、`AnnotatePass.cpp`、`MetaMountChecker.cpp`、`EvalPass.cpp` | `git revert <sha>` |
| 6 | `EvalPass.cpp`、`ExpandConst.cpp`、`SemAnalyzer.h/.cpp`、`DeclChecker.cpp`、`MetaMountChecker.cpp`、`Assignability.cpp`、`ExprInfer.cpp`、`CallInfer.cpp`、`SemTypeUtils.cpp`、`ModuleManager.h`、`ImplRec.h`（新建）、`test/sema/test_sema_where.cpp` | `git revert <sha>`；W13b/W13c 与 §5 边界 10 同批 |
| 7 | 5 个 README + `plan/known-degradations.md` | 纯文档，`git revert` 零风险 |

### 5.2 文件级回滚清单（按「删/增」）

| 类型 | 文件 |
| :-- | :-- |
| **新建** | `runtime/gc/ptr_layout.h`、`src/Sema/ImplRec.h`、`test/compile_time/test_reflect_enum.cpp`、`test/rt/test_reflect_enum.cpp` |
| **只增不删**（回滚 = 删除新增段） | `runtime/meta.h` 的 extern 块 + 两个末位字段、`MetaCollect.h` 的三个 Rec、`MetaEmit.cpp` 的三张子表段、`builtins/reflect.aurai` 的新增行 |
| **改既有语义**（回滚风险最高） | `runtime/builtin/reflect.cpp`（`invoke` 四类）、`src/Sema/Checker/MetaMountChecker.cpp`（`implHas` 精确化）、`src/Sema/SemTypeUtils.cpp`（`callableOriginsFromType`）、`src/CompileTime/EvalPass.cpp`（`#X{}` 报错） |

---

## §6 风险与前置实测项

> 每条给**两个候选方案**（不留 placeholder）；实施前必须先跑一次探针（10 分钟内可完成）。

### R-1 `MethodDecl::receiverType` 对 `#Command` 的实际存储形态

- **风险**：阶段 4 的 key 归一化若按错形态写死 ⇒ `#X` 方法查不到（`undefined method`）。
- **候选 A（本稿采用）**：`normalizeReceiverKey` **同时剥** `#` 与 `\x1fmeta.` 两种前缀 —— 对两种形态都成立，不依赖实测结论。
- **候选 B**：实测后只剥一种（代码更短，但换一种写法就失效）。⇒ **选 A**。
- **探针**：`scripts/f21_p8_probe_receiver/` 写 `#type C = { n: int }` + `fun (self #C) d() -> int { return 1 }`，在 `DeclIndex::addModule` 后打印 `m->receiverType`（临时 `std::fprintf(stderr, ...)`，探针后删除）。

### R-2 `extractExports` / `importExports` 的实际行号

- **风险**：plan 写的 `:348-375` / `:291-299` 可能随重构偏移 ⇒ 改错地方。
- **候选 A（本稿）**：以**函数体内容**为锚（`e.types[name] = sym.type ? ...`、`exports.types` 循环），行号仅作导航。
- **候选 B**：严格按行号改（一旦偏移就会改错）。⇒ **选 A**；实施前 `grep -n "ModuleExports SemAnalyzer::extractExports" src/Sema/SemAnalyzer.cpp` 复核。

### R-3 interface 挂载：实现 vs 维持报错

- **风险**：plan 允许二选一；选错会让 T39 与文档冲突。
- **候选 A（本稿采用）**：**维持报错** + 更正文案（interface 不进 `kTypeTable`，挂载到不了运行期）。
- **候选 B**：实现 —— 需把 interface 拉进 `kTypeTable`（改 `registeredTypes_` 收集面 + `kTypeTable` 语义），超出 Phase 8 范围、且会让 `kTypeCount` 变化（影响 T9 的 index 断言）。⇒ **选 A**。

### R-4 `ListType` 的数组长度字段名

- **风险**：§2 6.1/6.2 按 `l->length` 书写；实际字段名可能是 `sizeExpr` 等。
- **候选 A（本稿）**：按 `length` 写，实施前 `grep -n "struct ListType" -A 8 src/AST/Type.h` 复核并同名替换（单点、两处）。
- **候选 B**：先用 `static_assert` 探测（无必要）。⇒ **选 A**。

### R-5 `CallArg` 的构造重载名

- **风险**：§2 2.3-D 用 `CallArg::of(...)` / `CallArg::none()`；若实际是 `CallArg::I64(...)` 等，`invoke` 整块编不过。
- **候选 A（本稿）**：按 `reflect.cpp:167` 的既有 `CallArg::of((*args)[i].asInt)` 书写（**现网可用**）。
- **候选 B**：按 `callable.h:114` 的枚举手写 `CallArg c; c.kind = ...; c.v.i = ...;`（更啰嗦但零歧义）。若 A 的三参重载缺失 ⇒ 立即切 B。

### R-6 `reflect` 模块方法在 `BuiltinRegistry` 的注册点

- **风险**：`reflect.aurai` 新增 `as_int`/`metadata`/`variants` 等方法后，若 `BuiltinRegistry` 的 `methods_` 无对应条目，Sema 会报「方法不存在」。
- **候选 A（本稿）**：在 `BuiltinRegistry.h` 的 `methods_` 表补四条（`("VariantSpec","name")` 等），与 `auraiInterfaces()` 的 `...` 桥接声明同批。
- **候选 B**：依赖 `.aurai` 的 `...` 声明自动注册（若本仓对该形态有自动通路，则零改动）。实施前 `grep -n "auraiInterfaces" src/Sema/BuiltinRegistry.cpp` 确认 `reflect.aurai` 的方法是如何进 `methods_` 的。

### R-7 断言机制（**已实测，不再是风险**）

- **实测（2026-12-03）**：全仓 `src/` + `runtime/` **没有** `AURA_ASSERT` / `AURA_CHECK` / `AURA_VERIFY` 的任何定义；`AURA_DEBUG` 仅出现在 `AstWalk.h:190`、`ExpandConst.cpp:341` 的 `#ifdef`（无统一宏头）。
- **定案**：用标准 `<cassert>` 的 `assert`，包在 `#ifndef NDEBUG` 里（§2 2.3-B 已按此写）。**不再有候选方案**。

### R-8 `AnnotatePass` 的 `MetaRegistry` 成员名

- **风险**：§2 5.4 用 `metaRegistry_` / `modulePath_`；若实际成员名不同 ⇒ 编不过。
- **候选 A（本稿）**：按 `MetaMountChecker.cpp:30-35` 的 `setMetaContext` 同款命名（Sema 侧），AnnotatePass 侧按 `grep -n "metaRegistry_\|modulePath_" src/CompileTime/AnnotatePass.cpp` 复核。
- **候选 B**：改用 `runAnnotators(...)` 的实参传入（若 AnnotatePass 不持成员）。⇒ 按实测定。

### R-9 内置 4 标量的 9/10 字段切换

- **风险**：阶段 1 单独提交时 `TypeInfo` 是 9 字段，而 §2 1.2 已按 10 字段写（含 `auraName`）⇒ 阶段 1 编译失败。
- **候选 A（本稿）**：**按提交顺序**写 —— 阶段 1 的 `reflect_tables.cpp` 用 9 值、阶段 3 第 5 步补第 10 个 `nullptr`。
- **候选 B**：阶段 1 就把 `auraName` 字段加上（把 D11 的字段早移到阶段 1），阶段 3 只加渲染列。⇒ **选 A**（严格按 plan 的阶段划分）。

### R-10 `kContainerTypeTable` 的 `typeParams` 元素类型

- **风险**：`TypeInfo::typeParams` 是 `const TypeInfo* const*`（指向指针数组），而 `kContainerTypeTable` 行内要指向**另一些** `TypeInfo` 的地址 ⇒ 需要一张 `static const TypeInfo* kTypeParams_<i>[] = { &kBuiltinInt, &kBuiltinString };` 的辅助数组。
- **候选 A（本稿）**：`renderTables` 为每个容器条目先发静态数组，再发 `kContainerTypeTable` 行引用它（与 `kAnnotNames_<i>` 同模式）。
- **候选 B**：`typeParams` 指向 `kContainerTypeTable + off`（要求实参本身也是容器条目；标量实参做不到）。⇒ **选 A**。

---

## §7 文件总表（按阶段）

| 阶段 | 文件（新建标 ★） | 关键函数 / 结构 |
| :-: | :-- | :-- |
| 0 | `src/Sema/SemAnalyzer.cpp/.h`、`src/CompileTime/Evaluator.cpp`、`runtime/builtin/reflect.cpp` | `semTypeKind`、`kindNameOfInfo`、`evalReflectTypeOf`、`#reflect.type` 的 TypeIndex 分支、`kindNameOf` |
| 1 | `runtime/meta.h`、`runtime/builtin/reflect_tables.cpp`、`runtime/builtin/reflect.cpp`、`src/CodeGen/MetaCollect.h/.cpp`、`src/CodeGen/CodeGen.h/.cpp`、`src/CodeGen/DeclGen.cpp`、`src/CodeGen/MetaEmit.cpp`、`src/main.cpp`、`test/rt/test_reflect.cpp` | `ParamInfo.has_default`、`kParamTable/kFieldTable/kMethodTable`、`kBuiltinInt…`、`MetaSymbolRec::{returnTypeName,params}`、`MetaTypeRec::{auraQualifiedName,fields,isGeneric}`、`auraTypeNameOf`、`typeInfoRef`、`renderTables`、`emitMetaImpl` |
| 2 | `runtime/gc/ptr_layout.h`★、`runtime/builtin/reflect.h/.cpp`、`runtime/builtin/array.tcc`、`runtime/builtin/optional.h`、`runtime/meta.h`、`runtime/builtin/reflect_tables.cpp`、`src/Sema/SemType.h/.cpp`、`src/Sema/BuiltinRegistry.h`、`src/Sema/Assignability.cpp`、`src/Sema/SemTypeUtils.cpp`、`src/Sema/Checker/ExprInfer.cpp`、`src/CodeGen/TypeMap.cpp`、`src/CodeGen/ExprGen.cpp`、`src/CodeGen/StmtLet.cpp`、`src/CodeGen/DeclFun.cpp`、`src/CodeGen/StmtControl.cpp`、`src/CompileTime/Evaluator.cpp`、`builtins/reflect.aurai`、`test/rt/test_reflect_enum.cpp`★ | `GcPtrLayout<T>`、`Any::{Kind,of_int,of_float,of_ptr,none,as_*}`、`typeInfoOf`、`kUnknownTypeInfo`、`invoke` 四类、`Entry::{metadata,params,ret,owner}`、`AnySemType`、`mapSemType`、`genTypeDescriptor` 的 `#` 编码 |
| 3 | `runtime/meta.h`、`runtime/builtin/reflect_tables.cpp`、`src/CodeGen/MetaCollect.h/.cpp`、`src/CodeGen/CodeGen.cpp`、`src/CodeGen/DeclEnum.cpp`、`src/CodeGen/MetaEmit.cpp`、`src/Sema/BuiltinRegistry.h`、`runtime/builtin/reflect.h/.cpp`、`builtins/reflect.aurai`、`READMEs/03`、`READMEs/09` | `VariantInfo`（7 字段）、`kEnumVariantTable`、`EnumVariantRec`、`TypeInfo.auraName`、`_valgetter_<V>`、`VariantSpec::{name,tag,value}`、`Type::variants` |
| 4 | `src/CompileTime/DeclIndex.h/.cpp`、`src/CompileTime/Evaluator.cpp` | `MethodInfo.isComptime`、`normalizeReceiverKey`、`callMethodOn` 剥前缀 |
| 5 | `src/CompileTime/MountTarget.h`、`src/CompileTime/AnnotatePass.cpp`、`src/Sema/Checker/MetaMountChecker.cpp`、`src/CompileTime/EvalPass.cpp`、`src/CompileTime/QuoteSubstitute.cpp`（只核对） | `annotatorAllowsTarget`、`declMountTarget`、`applyAnnotators`、`checkMetaMounts`、`collectMounts` 的 `#X{}` 报错 |
| 6 | `src/CompileTime/EvalPass.cpp`、`src/Module/ExpandConst.cpp`、`src/Sema/ImplRec.h`★、`src/Sema/SemAnalyzer.h/.cpp`、`src/Sema/Checker/DeclChecker.cpp`、`src/Sema/Checker/MetaMountChecker.cpp`、`src/Sema/Assignability.cpp`、`src/Sema/Checker/ExprInfer.cpp`、`src/Sema/Checker/CallInfer.cpp`、`src/Sema/SemTypeUtils.cpp`、`src/Module/ModuleManager.h`、`test/sema/test_sema_where.cpp` | `walkTypeExpr`、`typeSlot`、`ImplRec`、`hasIface`/`implsOf`、`implHas`（3 参）、`ModuleExports::{typeWhere,impls}`、`callableOriginsFromType` |
| 7 | `READMEs/17-compile-time.md`、`READMEs/03-types.md`、`READMEs/09-pattern-matching.md`、`READMEs/02-lexical.md`、`READMEs/appendix-b-cheatsheet.md`、`plan/known-degradations.md`、`plan/feature-21-phase7.md`（只加注记） | 文档 |
| 测试 | `test/compile_time/test_reflect_enum.cpp`★、`test/rt/test_reflect_enum.cpp`★（D7）；改：`test/rt/test_reflect.cpp`、`test/sema/test_sema_where.cpp` | 见 §3 |

**统计**：新建 5 个文件（`ptr_layout.h`、`ImplRec.h`、两个测试文件 + 本节标注的 `§7` 无新建）；修改 40 个文件；纯文档 7 个。

---

## §8 终审项 → 实现落点对照（`out.md` v6：2 P0 + 5 P1 + 7 P2）

| 编号 | 终审问题 | 实现落点 | 测试落点 |
| :-: | :-- | :-- | :-- |
| **P0-1** | 内置标量 `TypeInfo` 在匿名 namespace，生成表取不到址 | §2 阶段 1 的 1.1-B（`meta.h` 4 条 extern）+ 1.2（定义移 `reflect_tables.cpp`、不加 weak）+ 1.3（`reflect.cpp` 删匿名定义、改指向）+ 1.9-B（`typeInfoRef` 用 `&kBuiltinInt`） | T7、T8、T20 |
| **P0-2** | `reflect-any-design.md` 未同步 v6 | 外部文档已升 **v3**（本次实施稿按其 §4.1 / §3.2 / §5.1 逐字落：`GcPtrLayout`（§2 2.1/2.4/2.8）、容器表三行规则（§2 2.9）、`VariantInfo` 七字段（§2 3.1）、`_valgetter_*`（§2 3.5）） | E-12/E-13/E-17 对应的 T16b/T16c/T22/T25–T27 |
| **P1-1** | 形态 2 取 `valueExpr` AST 文本 vs 运行期 getter | §2 阶段 3-4（收 `valueKind`/`valueTypeName`，不存 AST 文本）+ 3.5（`_valgetter_<V>` 仅指针类；值语义走 `scalar`） | T22、T25、T26、T27 |
| **P1-2** | GC 边界漏函数参数 / 返回值 / runtime 临时 | §2 2.8（`genFunDecl` 形参根、`genReturnStmt` 的 `__ret` 根、`VariantSpec::value()` 的 `GcRootHandle` 窗口）+ design §4.1(c) 五条 | T16b/T16c；形参/返回以产物断言（E-13） |
| **P1-3** | `typeInfoOf` 兜底无静态落点 | §2 2.3-B（`kUnknownTypeInfo` 静态 + `<cassert>` assert / Release 返回） | T20 |
| **P1-4** | `auraName` 未裁定 + §5 笔误 | §2 3.10（D11：末位追加 + `name()` 保持裸名）；`plan` §5 边界 4 的 `nsName` 笔误在 v7 已改（本稿 §1.11 用 `auraName`） | T32、T32b |
| **P1-5** | Phase 7 的 W13b 与精确化冲突 | §2 6.9（W13b 改断言报错 + W13c 新增 + `change.md` §5 边界 10 + `READMEs/17` + phase7 plan 注记） | W13b/W13c（= T45/T46 的真源） |
| **P2-1** | `§9.2` 历史行（`methods` 直指 `kSymbolTable`） | plan v7 §9.2 已加「已被 v5 取代」；本稿 §1.3 不再复述旧设计 | E-5 |
| **P2-2** | `reflect.cpp:167/176` 的 `asInt` 读写点 | §2 2.3-D（`invoke` 整块替换：按 `Any::Kind` 分派 + `of_int/of_float/of_ptr/none`） | T14、T19 |
| **P2-3** | `Type::name()` 与 `auraName` 语义 | §2 3.10（`name()` 保持 `info->name`；`auraName` 只用于 `typeByName`） | T32 |
| **P2-4** | `invoke` 的 method 接收者槽位 | §2 2.3-D（`args[0]` = 接收者，与 `meta.h:72-73` 一致） | T15 |
| **P2-5** | `extractExports` 行号 | §2 6.4(b) 注明「以实施时实际函数体为准」+ §6 R-2（以函数体内容为锚） | T50b |
| **P2-6** | 内置表 `auraName` | §2 1.2（4 条 `auraName = nullptr`，裸名匹配足够） | T7/T8 |
| **P2-7** | `checkBound` 的 const | §2 6.3(e)：`checkBound` **非 const**（`SemAnalyzer.h:656`）、`resolveType` 非 const（`:97`）⇒ 直接调，无替代入口 | T45/T46/T50 |
| **D13（补批 3）** | `Any` 槽把 `v.p` 子偏移放进 `ptrFieldOffsets` ⇒ I64/F64 的位模式被当 `GcObject*` 解引用（0xC0000005） | §2.8-A（`TypeDescriptor.anySlotOffsets` + `InlineArrayField.elemAny*` + 四路径编码 + 五消费端 kind-aware + 缺陷 2 修正） | rt `T28–T31`、compile_time `T28–T30`；负例 `.tmpout/fix2/g2_intfield.aura` / `g_gc_anyfield.aura` 转正 |

---

## §9 实施前的自检清单（交给实施 Agent）

1. 读 `scripts/f21_p8_change_brief.md` 与本文件 §0/§1，确认基线与红线。
2. 跑 §6 的 R-1 / R-4 / R-5 / R-6 / R-7 / R-8 探针（10 分钟），把结论写回本文件 §6 的对应条目（**只改结论行，不改方案**）。
3. 按阶段 0 → 7 串行提交；每阶段末跑全量单测并记录 `1848 + N`。
4. **不要**为了绿灯修改测试断言（除 §2 6.9 明确要求的 W13b 改向 + W13c 新增）。
5. 每阶段完成后检查 `example/test.aura` 的 md5（红线 `5f1760a5a360f4139d176434775abddd`）。
6. **D13 自查（补批 3 起）**：`grep -rn "anySlotOffsets" runtime src` 确认 Any 槽**未**同时进 `ptrFieldOffsets`（判据：`grep -n "_ptrs\|_anys"` 同槽不同现）；`grep -rn '"#v.p"\|+Any#v.p' src` 无生产者；`Any` 四路径 × {int,float,string} 探针 aurac/g++/run 三关 exit 0。

---

## §10 实施稿审查修订单（`out.md` 的 8 P0 + 7 P1，2026-12-03 第二轮）

> 本稿在落盘后经一轮独立审查（8 P0 + 7 P1）；下表逐条给出**修改落点**。凡涉及「不改代码只改设计口径」的，都在对应章节写了**依据**（规范行号或源码实测）。

| 编号 | 问题 | 修法落点 |
| :-: | :-- | :-- |
| **P0-1** | `AURA_ASSERT` 全仓不存在 | §2 2.3-B：改 `#include <cassert>` + `#ifndef NDEBUG assert(...)`；§1.11 与 §6 R-7 同步（实测：`AURA_ASSERT/AURA_CHECK/AURA_VERIFY` 零定义，`AURA_DEBUG` 只在 2 个 src 文件出现） |
| **P0-2** | 两张投影表无 weak 兜底、无渲染 | §2 1.2 补 4 条 weak（`kAnnotFieldTable/kAnnotFieldCount/kParamAsFieldTable/kParamAsFieldCount`）；§2 1.9-E 补两段 `renderTables` 渲染（与 `annotFieldBase/paramAsFieldBase` 同序）；§1.12 补 extern |
| **P0-3** | `ImplRec` 定义位置自相矛盾 | §2 6.3(a)：**统一新建 `src/Sema/ImplRec.h`**，类内 `struct` 删除；`SemAnalyzer.h`/`ModuleManager.h` 都 include 它 |
| **P0-4** | `e.impls = recordImplIfaces_` 容器类型不匹配 | §2 6.4(b)：改逐条 `for (auto& [k,v] : recordImplIfaces_) e.impls.emplace(k, v);` |
| **P0-5** | `implHas(...) const` 调非 const `resolveType` | §2 6.3(d)：两个 `implHas` 重载**都去掉 `const`**（声明 `SemAnalyzer.h:664/668-669` 同步）；调用点全在非 const 上下文 |
| **P0-6** | 阶段 2 的 `typeByName` 引用阶段 3 的 `auraName` | §2 2.3-A：阶段 2 版本**删掉**两段 `auraName` 循环，留「阶段 3 第 5 步再补」的显式说明 |
| **P0-7** | `as_string()/is_ptr()` 只声明无实现 | §2 2.1（Any 结构）补 `as_string()`；§2 2.3-E 补实现（`type_ == &meta::kBuiltinString` 才转型，否则空串）；**`is_ptr()` 从 `reflect.aurai` 删除**（规范未定义该 API） |
| **P0-8** | `anyPackingSites_` 未定义、容器表无渲染 | §2 2.8 补 `registerAnyPackingSite`（`genAnyBoxing` 首行登记）+ `collectContainerTypes_()`；§2 2.9 补 `MetaTypeRec::{cppName,typeParams}`、`containerTypes_/allContainerTypes()`；§2 1.9-E 补容器表两遍渲染（类型实参/实例字段静态数组 + 行） |
| **P1-1** | `type_of` 签名与实现缺失 | §2 2.10：改 `fun reflect.type_of(v: Any) -> Type`（规范 §10.3 `type_of(v)`；任意值经隐式装箱进入）；`reflect.cpp` 补 `Type type_of(const Any&)` |
| **P1-2** | `genAnyBoxing` 对 enum 的 `static_cast<int64_t>` 非法 | §2 2.8 兜底分支改：enum ⇒ `static_cast<int64_t>((v)._tag)`；其余 ⇒ `of_ptr(nullptr)`；联合恒为 `Variant*` ⇒ 已由 `UnionSemType` 分支命中 |
| **P1-3** | 未绑定泛型 ⇒ `inner` 未置空 | §2 2.7 ExprInfer：`if (containsUnboundGenericParam(*initType)) inner = nullptr;`（design §1.1 铁律）；`collectContainerTypes_` 再跳过 `"T"` |
| **P1-4** | 注解器贴 method/type/interface「只放行无消费方」 | §2 5.4（v9 按主人 2026-12-03 澄清）：注解器可贴 **`fun` + `method`**（`applyOne` 泛化、method 的闭包前置 `self` 形参，`injectSplice` 既有已扫 method body）；`type`/`interface` **明确报错**；`#where` 按消费者分两套：`annotatorTargets()={fun,method}` 与既有 `mountTargets()` 四界（`interface` 对 `#type` 接受但不强制） |
| **P1-5** | `fillVariantPayload` 只有要点 | §2 3.4 补**完整函数体**（valueKind/scalar/getterName 的 AST 判别 + 位模式） |
| **P1-6** | 空 vector 与 nullptr 未区分 | §2 6.3(d)：`!implArgs || implArgs->empty() || matchCount > 1` 同视为「未约束实参」 |
| **P1-7** | union 分支只有一句话 | §2 6.5 补 `for (auto& vt : u->variants) vt = applyGenericMap(*vt, genericMap);` + 定位方式 |

**P2 处理**：`AURA_DEBUG`⇒已改 `<cassert>`；`recordAllocCounter_`⇒见 §2 2.8 的局部计数器写法；`escapeStringLiteral`⇒`CodeGenerator::escapeStringLiteral`（`ExprGen.cpp:17` 实测存在）；`isHeapSemType/isIfaceView`⇒`CodeGen` 成员（`ExprGen.cpp:36/171` 实测）；`recordFieldsOf_`⇒§2 1.6/1.7 注释已提、本单补进 `CodeGen.h` 修改块；`genRecordStruct` 形参名⇒实施时读 `DeclGen.cpp:74` 的实际形参；`rec.meta->mountWhere` 只覆盖 `#type`⇒§2 5.4 的 `#fun` 分支已按 `FunDecl::mountWhere` 写；`containerIndexOf_`⇒§2 2.9 已并入 `MetaMerger` 修改块；T7 断言串⇒按 `nsName::Point` 写（§3.2 已注明 External 形态）。

### 10.1 第三轮审查（`change.md` v2）闭合记录 — 2 P1 + 4 P2

| 编号 | 问题 | 修法落点 |
| :-: | :-- | :-- |
| **P1-1** | 阶段 5 的 `viewOf`/`applyOne` 是半代码（省略号 + 死代码 + 构造器检查缺失） | §2 5.4 换成**完整实现**：`viewOf(Decl&)` 全文（fun/method 两分支取 `params/body/throws/retType/selfName/selfType`）；`applyOne` 的步骤 1–6 **逐字展开**（含全部诊断与 `CurrentMountGuard`/`callAnnotator`/`checkNestedAnnotator`）；删除 `&& false` 死代码；构造器检查**两处**——`applyAnnotators` 派发处（主）+ `applyOne` 步骤 2b（防御） |
| **P1-2** | 阶段 6 的 `implHas` 声明缺失、SemType 版函数体没给 | §2 6.3(d) 补 **`SemAnalyzer.h:664-669` 声明块**（两版都去 `const`；`= nullptr` 只写声明）+ **SemType 版完整定义**（`return implHas(semTypeDisplayName(concrete), iface, &implArgs);`，注明 `evaluateBound` 调用点零改动） |
| P2-1 | `anyPackingSites_` 裸指针所有权 | §2 2.8 加「只登记 AST/`AnySemType::inner` 长期持有者；临时值走伴生 `anyPackingOwned_` 保活」的硬约束 + 自查口径 |
| P2-2 | 容器表的合并/渲染闭环 | §2 2.9 补：`MetaMerger::addModule` 也合并 `containerTypes_`（按名去重）、`finalize` 分配 `index`、`MetaEmit` 只读 `allContainerTypes()` |
| P2-3 / P2-4 | `matchCount > 1` 的择优、StmtLet/DeclFun 局部变量名 | 前者登记为后续项（不阻塞）；后者保留「实施时按实际签名核对」并在 §6 R-4/R-8 同款免责声明覆盖 |

### 10.2 阶段 0 实施记录（2026-12-03 已落地 + 独立复核）

**状态**：✅ 完成。编译 `aurac` ✓、`libaura_rt.a` ✓、单测 **1855/1855**（基线 1848 + 7）；`example/test.aura` md5 `5F1760A5A360F4139D176434775ABDDD` 未变。

**落地清单**（5 处 + 1 注释 + 1 处收口）：

| # | 文件:行 | 内容 |
| :-: | :-- | :-- |
| 0.1 | `src/Sema/SemAnalyzer.cpp:630` | `EnumSemType → "enum"` |
| 0.2 | `src/CompileTime/Evaluator.cpp:351` | `case K::Enum: return "enum";` |
| 0.3 | `src/CompileTime/Evaluator.cpp:487` | `evalReflectTypeOf` 的 enum 分支 → `"enum"` |
| 0.4 | `src/CompileTime/Evaluator.cpp:1051-1063` | `#reflect.type` 的 `TypeIndex` 命中：按 `TypeDecl::type` 是否 `EnumTypeExpr` 判 `"enum"` |
| 0.5 | `runtime/builtin/reflect.cpp:42-43` | `kindNameOf` 的 `Enum` 分支，**置于 `Record` 之前** |
| 0.6 | `src/Sema/SemAnalyzer.h:229` | 注释值域补 `enum` |
| **0.7（收口）** | `src/CompileTime/Evaluator.cpp:1321-1332` | `parseTypeInfo` 的 fallback：经 `TypeIndex::find` 判「已知 enum 名」⇒ `Kind::Enum`。**原因**：原实现一律 `Kind::Record` ⇒ 落点 0.2 的 `case K::Enum` **不可达**（`kindNameOfInfo` 唯一入口是 `makeParamSpec → parseTypeInfo`），`#reflect.Target.params[*].type.kind()` 对 enum 形参错报 `"record"`。收口后 5 条 kind 路径**全部可达**，T7 覆盖 |

**测试**：`test/compile_time/test_reflect_enum.cpp`（T1–T4、T7）+ `test/rt/test_reflect_enum.cpp`（T5–T6），共 **7 条**，全绿。

### 10.3 阶段 1 实施记录（2026-12-03 已落地 + 独立复核 + 1 项裁定 A）

> **（承 §10.2）阶段 0 的 §3.1 草案 4 处实测修正**：① T2 改 `type_of(Color.Red)`（视图恒 "record"）；② T3 用 `#reflect.type(#Color)` 保判别力；③ T4 `#H{}` 紧跟 `type P`；④ T6 的 `TypeInfo` 为 **9 字段**（R-9）且不重复定义 `kAnnotTable`（`test/rt/test_reflect.cpp:46` 已强定义）。

**状态**：✅ 完成。`aurac` ✓ / `libaura_rt.a` ✓ / 单测 **1860/1860**（基线 1855 + 5）；`example/` 端到端 `aurac` rc=0、运行 rc=0；`test.aura` md5 `5F1760A5A360F4139D176434775ABDDD` 未变；External 模式 `g++ -fsyntax-only out/aura.meta.cpp` **exit 0**。

**新增第 1.10 步（实施中裁定 A，补 change.md 漏项）——生成模块头补 `#pragma once`**：

- **问题（实测）**：`emitMetaImpl` 按 1.9 include `a.aura.h` + `main.aura.h`，而 `main.aura.h` 自身 `#include "a.aura.h"`；生成头**无 include guard** ⇒ `error: redefinition of 'struct aura_mod_a::Point'`（T9c 的真 g++ 探针必红）。
- **修法**：`src/CodeGen/CodeGen.cpp` 在 header 的 **include 块之后、`namespace` 之前**发 `#pragma once`（位置见 `header << "\n";` 之后）。
  - **不能放首行**：`test/codegen/test_codegen_meta.cpp:483-485` 断言 header 前缀**逐字节**等于 `#include "aura.meta.h"\n`。
  - `#pragma once` 首次包含即登记、二次包含整文件跳过 ⇒ diamond import 一并根治；Inline/External 同一处生效。
- **验证**：`a.aura.h` 前 6 行 = `#include "aura.meta.h"` / `#include "aura_rt.h"` / 空行 / `#pragma once` / 空行 / `namespace aura_mod_a {`；`g++ -std=gnu++20 -fsyntax-only -w -I runtime -I out out/aura.meta.cpp` → **exit 0**。

**落地清单（10 个实现文件 + 2 个测试文件）**：`runtime/meta.h`（`ParamInfo.has_default` 末位 + 四组 extern + 内置 4 条 extern）、`runtime/builtin/reflect_tables.cpp`（内置 4 条**非 weak** + 新表 weak）、`runtime/builtin/reflect.cpp`（删匿名 4 条、`kBuiltinTypes` 改指）、`src/CodeGen/MetaCollect.h/.cpp`（三个 Rec + collector/merger 扩展 + 前缀和）、`src/CodeGen/CodeGen.h/.cpp`（`safeName` 移 public、`auraTypeNameOf`、两个 record 成员、收集）、`src/CodeGen/DeclGen.cpp`（`recordFieldsOf_` 登记）、`src/CodeGen/MetaEmit.cpp`（三张新表 + 两表补列 + include/pragma）、`src/main.cpp`（headerStem 第 3 参）、新增 T7/T8/T9/T9c/T9b。

**与 change.md 的偏差（6 条，均已接受）**：① `auraTypeNameOf` 落为 `CodeGenerator` 静态成员（跨 TU 调用，文件级 static 不可行）；② `genRecordStruct` 直接填 `recordFieldsOf_`（1.7 注已允许）；③ `safeName` 仅**移动声明**到 public（1.9 注称 public，实测 private）；④ `kContainerTypeTable/kAnnotFieldTable/kParamAsFieldTable` 的**生成码强定义**留给阶段 2（本批只有 weak 兜底 + 空访问器）；⑤ 额外触达 `DeclGen.cpp`（1.7 要求，简报文件表漏列）；⑥ **1.10（`#pragma once`）为本批新增步骤**。

### 10.4 阶段 2 实施记录（2026-12-03 已落地 + 独立复核 + 3 批补批 + D13）

> **状态**：✅ 完成。三处构建 ✓；单测 **1889 / 1889 / 0 failed**（基线 1860 → +29）；`example/compile.cmd` + `test.exe` rc=0；`example/used/1..6.aura` 逐个 aurac/g++/run **0/0/0**；`example/test.aura` md5 `5F1760A5A360F4139D176434775ABDDD` 未变。

**落地范围（主体 2.1–2.11）**：`runtime/gc/ptr_layout.h` 新建；`Any` 四通道 + `Entry` 四件套 + `typeInfoOf`/`type_by_name` 三级 + `invoke` 四类实参/结果 + `as_*` + `type_of`；`GcPtrLayout<Any>`/`GcViewSlot<Any>`；`Array`/`Optional` 子偏移分支；`AnySemType` 与波及 6 处（Assignability A3、GenericSubstitution、ExprInfer 联合推断、StmtChecker 回填、mapSemType A1 替换、containsUnboundGenericParam）；五条 GC 根（局部 `_any_h_`/形参 `_any_p_`/返回 `__gcroot_ret`/闭包槽/record 字段）；容器表「收集 ↔ 合并 ↔ 渲染」闭环（`anyPackingSites_` + `collectContainerTypes_`）；`reflect.aurai` 读取面（无 `is_ptr`）。测试 T10–T20b（13 条）。

**补批 1（实参位装箱，+5 → 1878）**：主 Agent 独立复现「`fun take(x: Any)` + `take(5)` 生成坏 C++」⇒ 新增 `genAnyParamBoxing`（`ExprCall.cpp:613-626` 具名函数/ctor、`ExprMethodCall.cpp:752-771` 方法复用 `methodParamCppTypes_`）+ `genAnyElemListExpr`（`[Any]` 元素级装箱，`MethodCall:698-743` 含内置 `.aurai` 桥接）。7 类实参 × 3 形态探针矩阵 **21/21**。

**补批 2（字段面 + 读取面，+4 → 1882）**：主 Agent 独立复现三次 ⇒ ① `genRecordFieldValue` 补 Any 字段装箱（连带 `CanonicalPropagation.cpp:92` 对 Any 早退，否则 `propagateCanonicalName` 把 inner 抹成裸 Any）；② `isHeapSemType(AnySemType)=false` + `ExprAccess` 字段赋值（先 barrier 后赋值、`fieldAddr=&a.v.p`、I64 传 nullptr）；③ `CallInfer` typeKey 增 `"Any"`，`as_int/as_float/as_string/type` 可解析；④ `isValueSemReceiver` 修正链式调用的 `->`/`.`。

**补批 3（D13 kind-aware GC 扫描，+7 → 1889）**：主 Agent 独立复现 **0xC0000005**（`Any` 装 int + `gc_force()`）—— `v.p` 是 union，I64/F64 时存整数位模式，而 desc 只有偏移没有类型 ⇒ GC 无条件当指针解引用。**主人裁定 A 方案**（见 D13）：`TypeDescriptor` 增 `anySlotCount/anySlotOffsets`（指向 Any 对象起始），`InlineArrayField` 增 `elemAnyKindOffset/elemAnyPtrOffset`；mark/parallel_mark/promote/compact 共 8 个循环一律 `kind == Ptr` 才处理；四路径（record 字段、`Array<Any>`、`Optional<Any>`、闭包捕获槽）生成侧统一改编码。崩溃负例 `g2_intfield`/`g_gc_anyfield` 三关转正（`42` / `first·second·42`）。顺带修 `containsUnresolvedGeneric` 对内置非泛型类型（`Type/Field/Method/Entry/Any/Config`）的误判 ⇒ `takeT(5)` 可用。

**文档同步**：`plan/reflect-any-design.md` → **v4**（§4.1 重写 + 崩溃反例 + 四路径表 + 闭包捕获行）；change.md 新增 **§2.8-A**；`plan/feature-21-phase8-decisions.md` 增 **D13**；裁定表与 §8/§9 同步。

**接受的偏差**：① `Array<Any>` 的 `elemGCOffset` 保留 `offsetof(Any,v.p)`（既有 T16c 断言锁死），消费端以 `elemAnyKindOffset >= 0` 为**第一分支**，`elemGCOffset` 降级为布局查询；② 闭包 Any 槽判定用「生成期 `anyValueVarNames_` + 生成代码 `std::is_same_v` 复核」，保证 5 个锁定字符串用例逐字未变；③ `TypeDescriptor` 48B→64B、`InlineArrayField` 20B→28B，全仓聚合初始化同批补齐（含 `thread_channel.h`、适配器 desc 串、`test_enum_gc.cpp` 的 desc 构造）。

**已知遗留（已登记，不属阶段 2 验收项）**：
- **bug-100**：泛型实参为 `Any`（`Box<Any>`）生成 `Box<auto>` 坏 C++（`TypeMap.cpp:662` 的 `"auto"` 兜底 + Sema 未把 `Any` 解析成 `AnySemType`）；连带 `TypeMap` 模板分支的延迟字段渲染需走 D13。
- **bug-101**：方法返回的闭包变量无法调用（`f()` vs `f.get()->invoke(...)`），与 `Any` 无关（参数换 `int` 同样复现）。
- 暂不处理：`[[Any]]` 嵌套元素级装箱、函数值调用（`let f: fun(Any)->string = take`）的 Any 形参装箱（feature-06 旧路径）、`reflect.invoke` 无真实标注夹具的端到端用例。

### 10.5 阶段 3 实施记录（2026-12-03 已落地 + 独立复核）

> **状态**：✅ 完成。三处构建 ✓；单测 **1902 / 1902 / 0 failed**（1889 → +13，T32–T44）；`example/compile.cmd` + `test.exe` rc=0；`example/used/1..6.aura` 全部 0/0/0；`example/test.aura` md5 `5F1760A5A360F4139D176434775ABDDD` 未变。

**落地（3.1–3.10）**：`runtime/meta.h:96-107` `VariantInfo` 七字段 + extern；`reflect_tables.cpp:83-86` weak 兜底；`MetaCollect.h:44-57` `EnumVariantRec`（八字段含 `getterNs`）+ collector/merger 双通路；`CodeGen.cpp:829-852` 收集（只遍历 `registeredTypes_`，F34/D6）+ `:907-937` `fillVariantPayload`（int/bool→kind1、float→kind2 memcpy 位模式、string/record→kind3+getter、其余·值语义→kind1 `_Tag`）；`DeclEnum.cpp:186-194/236/339` `_valgetter_<Variant>`（**string 分支也必须产**，否则 kind3 取到悬空符号）；`MetaEmit.cpp:308-332` 变体表渲染（整段 `if (reflectUsed)`）；`BuiltinRegistry.h:309/367-370` + `reflect.aurai:9,12-16`；`reflect.h:63-66/110-120` + `reflect.cpp:138-171`（`value()` 用 `typeInfoOf` + `GcRootHandle` 窗口；`variants()` 裸名匹配）；`meta.h:88` `TypeInfo.auraName` + `MetaEmit.cpp:295-302/344/355-366` 第 10 列 + `reflect.cpp:64-77` 两级限定名查找。

**`TypeInfo` 9 → 10 值全仓清单（10 处，仅补尾值/尾列，断言零改）**：`reflect_tables.cpp` 内置 4 条（38/40/42/44）、`kTypeTable` weak（59）、`kContainerTypeTable` weak（77）；`reflect.cpp:84` `kUnknownTypeInfo`；`test/rt/test_reflect.cpp:89`、`test/rt/test_reflect_enum.cpp:31`（Color 尾 = `"a.Color"`，D11 用）、`test/rt/test_reflect_any.cpp:30`；`MetaEmit.cpp` 三处渲染。

**验证（主 Agent 独立复跑）**：`a.exe` → `name=Color / kind=enum / count=2 / v=Red/0 / v=Green/1`；`d.exe` → `s=HI / stype=string / wtype=Pt / wstr=[]`（record 不误转 string）；**零成本判据**：`plain2`（有 enum、无 `import reflect`）产物 `kEnumVariant` 出现 **0** 次，`plain3`（同源 + import）**2** 次；`runtime/meta.h:88` 确认 `auraName` 末位。

**接受的偏差**：① 3.4 收集调用用 `static_cast<uint32_t>(i)`（原文三参签名不符）；② 形态 1 的 `scalar` 按 change.md 取 0（design §5.1 写 `tag`，kind=0 时该字段不被读）；③ **3.5 补漏**：原文只写形式 B（`cppTy.back()=='*'`）产 getter，但 string 分支（形式 A）前有 `continue`，不补则 kind3 的 string 变体取到悬空符号 ⇒ 两分支共用 helper；④ 3.6 getter 拼名含壳名 `&[ns::]<safeName(Enum)>::_valgetter_X`（原文未含）；⑤ 额外必要修复：`CallInfer.cpp:1031-1044` `needsElem` 对具体元素名 `Optional` 误报「cannot infer element type」；`isValueSemReceiver` 提为 `CodeGenerator::isValueSemType`，for-in 变量（AST 无 `inferredType`）按 `valueTypeVarNames_`/`forElemValueVars_` 登记，消除 `v->name()` 坏 C++ 与 `GcRootHandle<VariantSpec>` 假根；⑥ 测试编号按 **T32** 起（原文 T21–T32b 与阶段 2 补批 T21–T31 撞号）；⑦ D5 的「逐字节一致」在 D11 尾列落地后不可能字面成立 ⇒ 判据改为「产物中 `kEnumVariantTable/Count` 零出现」。

**遗留**：① 既有 reflect 句柄视图（`Type/Field/Method/Entry/Config`）接收者仍生成 `GcRootHandle<T>` **假根**（阶段 2 的 T27 断言 `_h.get().name()` 锁死），建议后续统一修产物 + 断言；② 形态 2 的「值语义 enum 壳/None」`scalar` 仅有产物断言（T43 前缀），无 Aura 层运行期读取入口；③ 与阶段 2 遗留一致：bug-100 / bug-101 未修。

### 10.6 阶段 4 实施记录（2026-12-04 已落地 + 独立复核 + 1 处规格升级）

> **状态**：✅ 完成。三处构建 ✓；单测 **1905 / 1905 / 0 failed**（1902 → +3，T45–T47）；`example/compile.cmd` + `test.exe` rc=0（末行 `=== All complex closure tests passed ===`）；`example/test.aura` md5 `5F1760A5A360F4139D176434775ABDDD` 未变。

**落地（4.1–4.5）**：`DeclIndex.h:37` `MethodInfo` 末位加 `bool isComptime = false;`；`DeclIndex.cpp:113` 编译期方法**不再 `continue`**（构造器仍排除，置 `isComptime = isComptimeMethod(*m)`）；`DeclIndex.cpp:36` 新增 `normalizeReceiverKey`（剥 `\x1fmeta.` 6 字节与 `#`），`:147/:150` 两侧归一；`Evaluator.cpp:1185` `callMethodOn` 调用侧同一归一（幂等）；4.5 哨兵不变，无代码改动。

**规格升级（本阶段唯一改既有断言处）**：`test/compile_time/test_eval.cpp` 的 `CompileTimeDeclIndex.SkipsConstructorAndComptimeMethod` 原断言「`#X` 接收者方法**查不到**」正是 4.2（F17）要废除的旧行为，与新契约逻辑互斥。经主 Agent 裁定按**最小修订**更新：保留「构造器被跳过」，改为「`method("Command","describe")` 与 `method("#Command","describe")` 均非空且 `isComptime == true`」，并在测试内留痕（阶段 4 语义升级）。测试条数未减少。**change.md 阶段 4 原稿漏列该测试的连带修改**，本条即补记。

**验证（主 Agent 独立复跑）**：`aura_tests` 1905/1905 exit 0；`example/` 端到端 rc=0；md5 未变。

**前置探针（4.3 的实测依据）**：临时在 `DeclIndex::addModule` 打 stderr 探针，实测 `method=describe receiverType='#Command'` ⇒ `MethodDecl::receiverType` 存的是 **`"#Command"`**（`DeclParser.cpp:943` 按 `hashRecv` 拼 `#`；`Stmt.h:699-701` 亦据此判编译期方法）。调用侧 `Evaluator.cpp:276` 产出 `"\x1fmeta." + name` ⇒ **两侧前缀不同**，故 4.3/4.4 必须同一归一（已做，且幂等）。探针已撤除（`grep "S4-PROBE" src/` 无残留）后重新构建。

**T45–T47 的判别力（重要）**：`#fun` 体**默认不被求值**（`EvalPass.cpp:378` 对 `isComptimeDecl` 直接 return）⇒ change.md 原文「只写一个从未调用的 `#fun probe()`」实测 **aurac rc=0，无判别力**（未实施 4.2 也照样绿）。三条用例统一改为 `#type H #where { type : by #probe }` 包裹，`probe` 带 1 个 `t: #reflect.Target` 形参（`by` 谓词必须恰 1 参，`EvalPass.cpp:260`）；负例把期望串改动一个字符即红（`... predicate returned false`），证明编译期方法**真被求值**。

**观察（未改，留作后续）**：① `method()` 只做 key 归一、**未用 `isComptime` 区分调用来源**；若同名运行期方法与编译期方法并存，按声明序先命中（现有测试未覆盖）。② `ct::DeclIndex::methodsOf` 未归一 ⇒ `Type.methods()` 不会列出 `#X` 方法（query 键为裸类型名，行为未变）。

**遗留**：无新增；阶段 2 的 bug-100 / bug-101 仍待修。

### 10.7 阶段 5 实施记录（2026-12-04 已落地 + 独立复核 + 3 处规格升级）

> **状态**：✅ 完成。三处构建 ✓；单测 **1913 / 1913 / 0 failed**（1905 → +8，T48–T55）；`compile_time` 分类 135/135；`example/compile.cmd` + `test.exe` rc=0；`used/1..6` 逐个 0/0/0；`example/test.aura` md5 `5F1760A5A360F4139D176434775ABDDD` 未变。

**落地（5.1–5.7）**：`MountTarget.h:26/39/44` 新增 `declMountTarget` / `annotatorTargets()={fun,method}` / `annotatorAllowsTarget`（`:11-14` `mountTargets()` 四界未动）；`MetaMountChecker.cpp:237-249` 元数据 `#where` 目标越界精确诊断 + `:257` interface 文案更新；`EvalPass.cpp:150-163` `#X{}` 贴 `#type`/`#fun` 不再静默；`AnnotatePass.h:33-53` + `.cpp` 的 `AnnotTargetView`/`viewOf`/`makeClosure`/`applyOne(Decl&,...)` 泛化（method 首形参 `self`，`applyOne` 与原 FunDecl 版逐字同构）；5.6 `QuoteSubstitute.cpp` 代码未动（核对表：`:205` 遮蔽、`:207-213` 形参当前值、产物 `(fun(self,sql){...})(self,sql)`）。

**语义升级（3 个 TEST，均已留痕）**：① `test_annotator.cpp:483` `B5D9TargetIsNotFun`：type 文案由「only supported on 'fun' in Phase 6」→「can be applied to 'fun'/'method' only (got 'type')」，comptime method 子用例换成 interface 以保留第二反例；② `:590` `B5D15GenericTargetRejected` → `Allowed`（5.7 放行，加产物断言）；③ `:717` `B6AnnotatorOnMethodRejected` → `Accepted`（method 成为合法目标）。除这 3 个外既有断言一字未改。

**关键偏差（均为实测修正）**：① **5.4 的 `#where` 来源**：原文用 `metaRegistry_->find()` 查注解器，但 `MetaRegistry` 只登记 `MetaTypeDecl`（`MetaRegistry.cpp:16`），注解器是 `#fun` ⇒ `info` 恒 nullptr、校验成**死码**；改为用 `index_.fun(name)` 已取的 `ann.mountWhere`（`AnnotatePass.cpp:164`），否则阶段出口不可达。② **5.4 的泛型硬报错与 5.7 放行矛盾** ⇒ 按 5.7 放行，不实现该检查。③ **5.2 消费面**：`rec.meta` 是 `MetaTypeDecl` ⇒ 该检查实际只消费 `#type` 元数据的 `#where`；注解器的 `#where` 由 5.4 消费（两套分开，符合主人定案）。④ **T50/T51 需两段结构**：源码直接写会被 Parser/ExpandConst 双白名单先拒（文案不同），到不了 5.3 ⇒ 每条含「源码直接写（断言 Parser 文案）+ AST 注入（断言 5.3 文案）」两段。⑤ **T48/T49 源码调整**：原文 T36 的 `#tagger{}`（花括号）里 tagger 是 `#fun` ⇒ 先报 `undefined compile-time type 'tagger'`，不可行；T48 改用 `#type Tag #where { fun }` 直接覆盖 5.1/5.2，T49 做「正向 method 织入 + 反向 `#where { method }` 贴 fun 被拒」。

**遗留**：① `annotatorTargets()` 的消费者是 `applyAnnotators` 的目标合法性判定；「interface 接受但不强制」落在 `#type` 的 `mountTargets()` 四界（未动），**无独立测试**（本阶段 8 条不含 interface 用例）；② 阶段 2 的 bug-100 / bug-101 仍待修。

### 10.8 阶段 6 实施记录（2026-12-04 已落地 + 独立复核 + 2 处卡点裁定）

> **状态**：✅ 完成（2 条测试因**语法不存在**顺延）。三处构建 ✓；单测 **1918 / 1918 / 0 failed**（1913 → +5）；`example/compile.cmd` + `test.exe` rc=0；md5 `5F1760A5A360F4139D176434775ABDDD` 未变。

**落地（6.1–6.9）**：① 6.1 `EvalPass::walkDecl` 在 `isComptimeDecl` 早退前遍历类型槽 + 新增 `walkTypeExpr`（List/Named typeArgs/Union/Record/Tuple/Function/Enum 全节点下钻）；② 6.2 `ExpandConst::typeSlot` 从叶改为同款递归；③ 6.3 **新建 `src/Sema/ImplRec.h`** + `recordImplIfaces_` 改 `map<string,vector<ImplRec>>` + **5 处消费者同批改**（`Assignability`×2、`ExprInfer`、`DeclChecker`、`MetaMountChecker`）+ `implHas` 两版去 `const` 并**精确比较**（`implArgs` 空/多份不猜）；④ 6.4 `ModuleExports` 加 `typeWhere`/`impls`，导出/导入两侧（容器不同 ⇒ 逐条 `emplace`）；⑤ 6.5 `CallInfer` union 分支逐变体 `applyGenericMap`；⑥ 6.6 `callableOriginsFromType` 保留含未绑定泛型的 origins；⑦ 6.7 无改动；⑧ 6.8/6.9 文档。

**卡点 1（裁定 A：不顺延实现语法）**：change.md 6.1/6.2 假设的「类型位表达式」在本语言**根本不存在** —— `ListType` 无 `length` 字段（`src/AST/Type.h:30`）、`TypeParser.cpp` 只认 `[T]`（`[int; #N]` 报 `expected ']'`）、`#fixed` 全仓零定义。实现 `[T; N]`/`#fixed` 属**新语言特性**（Parser+AST+Sema+CodeGen 全链路），超出 Phase 8 范围 ⇒ **T43/T44 顺延**，6.1/6.2 的通用递归保留（语法落地后即刻生效）。已登记 `plan/known-degradations.md` **F1**。

**卡点 2（裁定：授权改 W15b）**：6.6 使 `test_sema_where.cpp` 的 W15b 从「erased 降级」变为「精确 where 检查」⇒ 断言互斥。按语义升级最小修订：改名 `w15b_callable_annotation_keeps_where`，断言 `does not implement 'Cmp'` + `required by 'where { T`，并加**反向断言**「不得再出现 `erased 'Callable' call`」。测试条数不变。

**测试对照（原计划 9 → 实际 5）**：T43/T44（类型位求值）**无法验证**（卡点 1）；T45/T46 归入同一原因；实际新增 5 条 —— W13c（impl 精确正向）、T47（6.3 精确比较）、T48（6.5 union）、T49（6.6 origins）、T50b（6.4 跨模块）；W13b 改名不增数。

**语义升级清单**：① `W13b`：`w13b_bare_name_match_is_known_degradation` → `w13b_impl_typeargs_mismatch_is_rejected`（裸名等价 → 精确拒绝）；② `W15b`：`w15b_callable_annotation_erases_where` → `w15b_callable_annotation_keeps_where`。除此之外既有断言零改。

**遗留**：① `[T; N]` / `#fixed` 语法未实现（F1 台账）；② 阶段 2 的 bug-100 / bug-101 仍待修。

### 10.9 阶段 7 实施记录（2026-12-04 文档收尾 + 实测纠正 3 处）

> **状态**：✅ 完成。代码/测试零改动；`READMEs/02`、`READMEs/03`、`READMEs/09`、`READMEs/17`、`plan/known-degradations.md` 全部对齐实现。

**落地（7.1–7.8）**：① 7.1 `READMEs/17` 三处表述更新（`:427`/`:517`/`:520`/`:543`），「`Any` 5b 仅承载 int」改为四类；② 7.2 §17.2.2 标注规范 §8.6.2 文本展开作废、以 AST 语义为准；③ 7.3 `READMEs/03` 新增 §3.7 `Any`（A1–A4 铁律 + GC 契约）与 enum 小节（`variants()`/`value()`/`auraName`）；④ 7.4 `READMEs/09` 补 `kind()` 值域表并修正两个不可编译旧示例；⑤ 7.5 `READMEs/02` 关键字表；⑥ 7.6 `READMEs/17:657-665` 补 9 条诊断文案、删除过时的「annotators only supported on 'fun' in Phase 6」；⑦ 7.7 D8/D9 留痕（行号后移至 `:610/:611`）；⑧ 7.8 台账：§C 的 C1–C3/C8 回写「已修复」、§F 追加 F35/F23。

**实测纠正 change.md 三处**：① `pub`/`and`/`or`/`not` 是**硬关键字**（`TokType.cpp:95-128`），非「软关键字」；② `#where` 是 `#` + 软关键字 `where` 的组合，非独立 token；③ `Entry.metadata()` **只返回字段名**（类型恒 `string`），**字段值无运行期读取面**（`AnnotEntry.fieldValues` 未暴露）——文档不能写「字段值经 metadata() 读」。

### 10.10 Phase 8 收口补批（s6-fix1/2/3，2026-12-04）

> 阶段 6/7 收口时主 Agent 复核发现 4 个实测缺陷，三批补批全部落地并独立复核。**最终全量 1922/1922**。

**s6-fix1（B4 真修）**：change.md 6.5 的落点 `CallInfer.cpp:593-626` 实为「union **接收者**的方法调用」（无 `genericMap`）；B4 真落点是 `inferCallableCall` 的**多签名分支**（`:403-442`）。实现：候选逐个 `collectGenericMapping` + `evaluateWhere(..., quiet=true)` 静默判定（`evaluateWhere`/`evaluateBound`/`callTypePredicate` 增加 `quiet=false` 形参，默认值保证既有 3 处调用零改动）；全部候选被排除时区分文案 `no variant satisfies its 'where' constraints`。T65 覆盖（修复前 0 诊断 → 修复后 1 条）。

**s6-fix2（C/A 修复 + B 判定）**：
- **C（P0 崩溃）**：根因是**既有 UAF** —— `propagateCanonicalName` 把初始化器 `inferredType` 指向可变的 `sym->type`，`inferAssign` 替换 `sym->type` 时旧对象释放 ⇒ `genErasedInitValue` 读悬垂 vtable（ASAN `heap-use-after-free` 实证）。修复：`inferAssign` 替换前 `typeStore_.push_back(std::move(sym->type))` 保活；单/多签名返回类型 `applyGenericMap` 实例化；`registeredTypes_.contains` → `find + isHeap`；赋值位签名以 value 自身为准；`genErasedInvoke` 右值先物化再包根。**6.6 回归判定 = 否**（用「无 where/无多签名」探针在早退版与当前版复现同一崩溃）。
- **A（`Any` 变量/形参赋值）**：`genAssignExpr` 的装箱链补 `AnySemType` 分支，复用 `genAnyParamBoxing`；排除字段位（`!isGcFieldAssignment`）防双重装箱。
- **B（`return None`）判定既有缺陷**：`isNoneCallExpr` 只认 `none()` 调用、不认 `NoneLiteral`；本阶段相关代码 0 行 diff ⇒ 交 s6-fix3 修。

**s6-fix3（主人裁定方案 B + B 缺陷修复）**：
- **多态函数值 → `Callable` 改为 Sema 编译期诊断**（撤掉 s6-fix2 的「运行时抛 `runtime_error`」占位——那是静默降级）。判据：target 是 `CallableSemType` 且 init 是含未解析泛型的 `FuncSemType`（`containsUnresolvedGeneric`，模板参数与内置类型视为已解析）；调用点 `checkLetDecl`/`checkConstDecl`/`inferAssign`；文案 `polymorphic function value (with unbound type parameters) cannot be stored in 'Callable'; use an unannotated 'let' instead`。级联抑制：`inferCallableCall` 的 erased 分支加 `!diag_.hasErrors()`。
- **`return None` 修复**：`isNoneCallExpr` 增 `NoneLiteral` 分支 ⇒ `make_none<elem>()`（原为 `make_optional<T>(NoneType)` 坏 C++）。
- **测试改造（4 条，均为语义升级）**：W15b → `..._rejects_polymorphic_value`；T65 → `..._multi_origin_erased_dispatch`（改具体签名，保留多签名 CG 覆盖）；T66 → `..._no_uaf`（`identity(a)` 保住 UAF 面）；T49 → `..._rejects_generic_function`（`Callable<int>` 的 `<int>` 被静默忽略是既有缺口，按裁定 A 改测试、不开特例）。
- **判别力实证**（三个临时构建，均已恢复）：关 T5 ⇒ T68 红（`expected 2 'make_none', got 0`）；关 UAF 保活 ⇒ T66 崩（0xC0000005）；关 T2 判据 ⇒ T49 旧形态产物 `CallableErased<int32_t>*` ⇒ g++ `'CallableErased' is not a template`（证明该形态本就不被支持）。

**最终验收（主 Agent 独立复跑）**：三处构建 ✓；`aura_tests` **1922 / 1922 / 0 failed**；`example/compile.cmd` + `test.exe` rc=0；`example/used/1` 编译+运行 rc=0；`example/test.aura` md5 `5F1760A5A360F4139D176434775ABDDD` 未变；诊断探针三组（多态负例 rc=1 + 正确文案 / Callable 拷贝正例 rc=0 / `return None` aurac+g++ 双 0）。

**Phase 8 遗留清单（全部已登记或入台账）**：
- `issues/bugs/`：bug-127（`Box<Any>` 生成 `Box<auto>`）、bug-128（方法返回闭包不可调用）；
- `plan/known-degradations.md`：F1（`[T; N]`/`#fixed` 语法未实现）、B4（已修）、B5/B6/B8（未修，非阶段目标）；
- 新增待登记（本批实测，既有缺陷）：① 内置非泛型类型带类型实参被静默忽略（`Callable<int>` 的 `<int>`）；②「返回函数值/Callable 的 return 路径」缺 erased 包装 3 例；③ 实参位多态函数值判据未纳入（复用 `rejectPolymorphicCallableInit` 即可）。

