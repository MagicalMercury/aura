# `reflect.Any` 完整实现方案 v4（主人 2026-12-02 三条修正 + 2026-12-03 终审同步 + 补批 3 kind-aware 扫描）

> **v4 变更（2026-12-03，阶段 2 补批 3 / D13）**：
> ⑥ **§4.1 修正为 kind-aware 扫描**：v3 的「只补子偏移」在 `kind ∈ {I64,F64}` 时**必然崩溃**（`v.p` 那 8 字节是整数/浮点位模式，GC 无条件当 `GcObject*` 解引用 ⇒ `0xC0000005`）。改为：
>   - `TypeDescriptor` 新增 `anySlotCount / anySlotOffsets`（**指向 Any 对象起始**的偏移表）；扫描/重写按 `Any::kind` 判断——`kind==Ptr` 才处理 `v.p`，其余跳过；
>   - `InlineArrayField` 新增 `elemAnyKindOffset / elemAnyPtrOffset`（`Array<Any>` 元素）；
>   - 四条存储路径（record 字段 / `Array<Any>` / `Optional<Any>` / 闭包捕获槽）**统一**进 Any 槽表，**不得**再把 `v.p` 子偏移塞进 `ptrFieldOffsets`；
>   - 文档 §4.1(b) 表补第 4 行（闭包捕获槽）、新增「崩溃反例」小节。
>   详见 `change.md` §2.8-A 与 `plan/feature-21-phase8-decisions.md` D13。

> **v3 变更（2026-12-03，按 `out.md` v6 终审 P0-2/P1-1/P1-3）**：① §2.2 的内置 `TypeInfo` 来源改为 **`aura_rt::meta::kBuiltinInt` 等导出符号**（原写 `reflect::kBuiltinInt` 无法从匿名 namespace 取址，见 plan 阶段 1 的 P0-1）；② 装箱统一走 **`typeInfoOf(name)` 运行期查找**（`&kTypeTable[i]` 的 index 在生成期未知）；③ 新增 **§4.1 `Any` 的 GC 契约**（`GcPtrLayout<Any>` + 三处 desc 子偏移 + 五条根保护路径）；④ §5 的 `typeByName` 全部改 `typeInfoOf`，并补 `VariantInfo` 七字段的渲染规则与 `_valgetter_*` 命名；⑤ §7 补 `typeInfoOf` 兜底 = 断言（不静默合成）。

> **主人修正**：
> 1. **「禁止降级实现」** —— `list` / `optional` / `union` **必须能装箱**，不允许用「无 TypeInfo ⇒ 报错」绕过。
> 2. **「为什么要拆包？能在编译期推断出来的在 codegen 阶段直接把类型替换上去好了啊！不能推断出来的，留作 `Any`，等待运行时调用」**
> 3. **「`Any` 禁止表示任何类型，运行时的推断按照第一次执行到那里时 `Any` 所代表的类型 ⇒ 禁止 `let a: [Any] = [2, 'd']`」**

---

## §0 语义（v2 定稿）

`Any` 是**类型占位符**，不是运行期擦除容器：

| # | 铁律 | 实现含义 |
| :-: | :-- | :-- |
| **A1** | **能推断 ⇒ 编译期替换为具体类型**（零成本，**不产生 `Any`**） | `let a: Any = 5` ⇒ CodeGen 生成 `int32_t a = 5`；`a` 的静态类型就是 `int` |
| **A2** | **推断不出 ⇒ 留 `Any`，运行时首次定型** | `Any = { type_; Kind; union }`，第一次执行到赋值/返回时确定 `type_`/`kind`，**之后固定** |
| **A3** | **定型后不可换类型**（编译期或运行时） | · **编译期**：`let a: Any = 5` 的 inner=`int` ⇒ `a = "s"` **编译错**（inner 不兼容）<br>· **运行时**：动态 `Any`（inner 空）首次执行时定型，之后写入的 `kind` 必须一致 ⇒ 运行期 `TypeError`<br>· ⚠️ **`let a: [Any] = [2, "d"]` 是允许的** —— 推断为**联合类型** `int \| string`（C++ `Variant<int32_t, GcString*>`），不是「一个 Any 混两种类型」 |
| **A4** | **所有可推导类型都能装箱**（禁止降级） | `list`/`optional`/`union` **必须**有 `TypeInfo` 生产者；不存在「无 TypeInfo ⇒ 报错」的绕过 |

> **`Any` 与「装箱」的关系**：
> - **声明点**：能推断 ⇒ 不装箱（A1）。
> - **使用点**（`invoke(e, [a])`、`VariantSpec.value()` 等**要求 `Any` 的边界**）：装箱一次（A4 保证任何类型都有 `TypeInfo` 可装）。
> - **runtime 返回值**（`invoke` 结果、`value()`）：按 `Any` 动态值处理（A2）。

---

## §1 Sema 侧：`AnySemType{inner}`

```cpp
// src/Sema/SemType.h
// feature-21 Phase 8：Any 的语义类型。inner 非空 = 编译期已推导（A1）；空 = 动态（A2）。
struct AnySemType : SemType {
    std::unique_ptr<SemType> inner;   // nullptr = 运行时首次定型
    bool equals(const SemType& o) const override;   // 都空 ⇒ 等；一空一非空 ⇒ 不等；都非空 ⇒ inner 判等
    std::string toString() const override;          // "Any<int>" / "Any<?>"
    std::unique_ptr<SemType> clone() const override;
};
```

### 1.1 推导规则

| 场景 | `inner` | CodeGen |
| :-- | :-- | :-- |
| `let a: Any = 5` | `int` | **`int32_t a = 5`**（A1，无 Any） |
| `let a: Any = "s"` | `string` | `GcString* a = ...` |
| `let a: Any = [1, 2]` | `[int]` | `Array<int32_t>* a = ...` |
| `let a: Any = some(1)` | `Optional<int>` | `Optional<int32_t>* a = ...` |
| `let a: Any = 1 \| "x"` | `int \| string` | 联合类型 C++ 表示 |
| `let a: [Any] = [2, "d"]` | **`int \| string`**（联合推断，**允许**） | `Array<Variant<int32_t, GcString*>>` |
| `fun f(x: <T>) { let a: Any = x }`（T 未绑定） | **nullptr（动态）** | 运行时 `Any`（首次执行时 T 的实参类型） |
| `invoke(...)` 的返回值 | 由 `SymbolInfo.returnType` 决定；为空 ⇒ 动态 | — |

### 1.2 可赋值性

```cpp
// T → Any：恒真（A4 禁止降级 ⇒ 任何类型都可装箱）
// Any → T：若 src.inner 非空 ⇒ 按 inner 判（A1）；若空 ⇒ 运行期检查（A2）——但**编译期**放行并生成运行期校验
```

### 1.3 A3 的检查（定型后不可换类型）

**允许 —— 编译期联合推断**：

```cpp
// [2, "d"] 期望 [Any] ⇒ 元素类型取并集 ⇒ inner = UnionSemType{ int, string }
// CodeGen：Array<Variant<int32_t, GcString*>>（复用既有联合类型机制）
```

**禁止 —— 编译期**：

```cpp
let a: Any = 5      // inner = int
a = "s"             // ❌ cannot assign 'string' to 'Any<int>'
```

**禁止 —— 运行时（动态 Any）**：

```cpp
// inner 空的动态 Any：首次执行时定型 int；之后 a = "s" ⇒ 运行期 TypeError:
// "'Any' already holds 'int', cannot store 'string'"
```

> **判据总结**：`Any` 的「类型」是**位置**的属性（一个变量/元素位），不是「值」的属性。同一位置定型后不可换；不同的元素位可以各自是联合类型的一部分。

---

## §2 CodeGen 侧

### 2.1 声明点：编译期替换（A1）

```cpp
// genLet / 形参绑定 / 返回位：若 SemType 是 AnySemType 且 inner 非空
//   ⇒ 直接用 mapSemType(*inner) 的类型渲染，**不生成 Any 包装**
```

### 2.2 使用点：装箱（A4）

```cpp
// 实参位 / 返回位要求 Any 时：
//   inner 非空 ⇒ "aura_rt::reflect::Any{ aura_rt::reflect::typeInfoOf(\"<TypeName>\"), Kind::X, <value> }"
//   inner 空   ⇒ 直接传运行期 Any 值
```

**为什么是 `typeInfoOf(name)` 而不是 `&<TypeInfo>`**：CodeGen 生成函数体发生在 `MetaMerger::finalize()` **之前**（`MetaCollect::h` 的 index 分配在收集完成后），此刻 `&kTypeTable[i]` 的 `i` 未知 ⇒ 只能生成运行期查找。

**`typeInfoOf` 的查找面**（`reflect.cpp` 的 `typeByName` 同源实现）：`kBuiltinTypes`（4 标量）→ `kContainerTypeTable`（容器/实例/匿名 record）→ `kTypeTable`（用户声明类型）→ 兜底见 §7。

| inner 类别 | `TypeInfo` 来源 |
| :-- | :-- |
| 内置标量 `int`/`float`/`bool`/`string` | **`aura_rt::meta::kBuiltinInt/Float/Bool/String`**（阶段 1 从 `reflect.cpp` 匿名 namespace **导出到 `meta.h`**；`namespace aura_rt::meta` 内可裸名取址） |
| 用户 record / enum | `kTypeTable` 条目（阶段 1：`fields`/`methods` 真值；阶段 3：`auraName`） |
| **`list` / `optional` / `union` / fun / 泛型实例 / 匿名 record** | **`kContainerTypeTable`**（阶段 2 第 6 步，按需生成 + 去重，规则见 §3.2） |

> ⚠️ **禁止**：任何一类 inner 在装箱时因「查不到 TypeInfo」而报错或填 `nullptr`（A4 红线）。收集完备性由 CodeGen 保证，`typeInfoOf` 找不到即编译器 bug（§7）。

### 2.3 动态 `Any`（A2）

```cpp
// inner 空的唯一 CodeGen 产物：运行期 Any 值
struct Any { const meta::TypeInfo* type_; Kind kind; union { int64_t i; double f; GcObject* p; } v; };
// 首次赋值：写入 type_/kind/v；后续赋值：运行期校验 kind 一致（不一致 ⇒ 运行时 TypeError）
```

---

## §3 `TypeInfo` 生产者（A4：禁止降级，必须补）

`kTypeTable` 只收**用户声明类型**（`CodeGen.cpp:798-800` 注释）+ 内置 4 标量。要让 `list`/`optional`/`union` 能装箱，必须新增**容器/组合类型的 TypeInfo 生成**：

### 3.1 新表（`runtime/meta.h`）

```cpp
// feature-21 Phase 8：容器/组合类型的 TypeInfo（按需生成，去重）
// 与用户类型分开表，避免污染 kTypeTable 的既有「用户声明类型」契约
extern const TypeInfo kContainerTypeTable[];
extern const uint32_t kContainerTypeCount;
```

### 3.2 生成规则（`CodeGen` 的元数据收集阶段）

```cpp
// 遍历所有「被装箱进 Any 的 inner 类型」+ 它们的递归元素：
//   [int]        ⇒ 1 条 { "Array<int>", TypeKindBits::Array, nullptr, ... }
//   Optional<int> ⇒ 1 条 { "Optional<int>", TypeKindBits::Optional, ... }
//   int | string  ⇒ 1 条 { "int | string", TypeKindBits::Union, ... }
//   Pair<int,string>（泛型实例）⇒ 1 条 { "Pair<int, string>", Record, desc,
//                                fields=&kFieldTableInst[i], fieldCount=n,
//                                methods=&kMethodTableInst[j], methodCount=m,
//                                typeParams={&int, &string}, typeParamCount=2 }
// 去重键 = canonicalName / toString()
```

**规则（对应 `feature-21-phase8-decisions.md` D10）**：

| 类型形态 | `fields` / `methods` / `typeParams` |
| :-- | :-- |
| 非泛型 record（`kTypeTable` 行） | 阶段 1 填真值（`offsetof(<ns>::<T>, f)`） |
| **泛型声明**（`kTypeTable` 行，如 `Pair`） | **全 0**：`template<typename A,B> struct Pair` 声明级没有确定布局、`A`/`B` 也不是类型（无 `TypeInfo` 可指）——**语义上不存在**该信息，不是降级（`question.txt:868-872` 只要求 `Type.fields()/methods()`，未要求声明级 `typeParams`） |
| **泛型实例**（`kContainerTypeTable` 行，如 `Pair<int,string>`） | **全填**：`fields` = 实例化 `offsetof(Pair<int, string>, f)`；`methods` = 该实例方法段；`typeParams` = `{&<int>, &<string>}`（指向 `kBuiltinTypes`/`kTypeTable`/`kContainerTypeTable` 条目） |

> 上面这张表就是「`type: Any` 的 `Any.type().fields()` 到底能看到什么」的判定依据；T15b 断言泛型实例，T7 断言非泛型 record，二者不冲突。

### 3.3 `Any` 装箱时的查找

```cpp
// typeInfoOf(SemType) → const TypeInfo*
//   标量/record/enum：既有表
//   容器/组合/泛型实例：kContainerTypeTable 按 name 查（CodeGen 生成时已保证存在）
//   name 规范化：与 Any.type().name() 断言同源（canonicalName / toString 二选一，实施时定一个并写进 T15b）
```

> **工作量**：+1 批（CodeGen 收集 + 渲染 + 去重 + 测试）。

---

## §4 运行期 `Any`（A2 的动态分支）

```cpp
struct Any {
    enum class Kind : uint8_t { I64, F64, Ptr, Nonev };
    const meta::TypeInfo* type_ = nullptr;   // 首次定型后恒非空
    Kind kind = Kind::Nonev;
    union { int64_t i; double f; GcObject* p; } v{0};
    Type type() const;                       // 已有
};
```

**首次定型**：`Any` 的第一次写入（赋值 / 返回）设置 `type_`/`kind`/`v`；后续写入若 `kind` 不同 ⇒ 运行期 `TypeError`（A3）。

**拆包**：**不做**（主人明确「为什么要拆包」）。具体类型的值在编译期已替换（A1），不需要从 `Any` 反拆。若用户写 `let x: int = a` 而 `a` 的 `inner` 非空 ⇒ 编译期按 `inner` 判（A1）；`inner` 空 ⇒ 运行期校验（`kind` 必须匹配）。

**与 `CallArg` 的映射（`invoke` 用，`callable.h:114` 的四类一一对应）**：

```cpp
// Any::Kind  →  CallArg::Kind
//   I64  →  CallArg::Kind::I64   ：CallArg::of(a.v.i)
//   F64  →  CallArg::Kind::F64   ：CallArg::of(a.v.f)
//   Ptr  →  CallArg::Kind::Ptr   ：CallArg::of(a.v.p)
//   Nonev→  CallArg::Kind::Nonev ：CallArg::none()
// 反向（invoke 的返回值 → Any）：按 sym->returnType（TypeInfo）建 Any，kind 由 TypeInfo 的
//   Name/kind 位决定：Prim+float ⇒ F64、Str/Record/Interface ⇒ Ptr、其余 ⇒ I64。
```

### 4.1 `Any` 的 GC 契约（v4 修正为 kind-aware；plan 阶段 2 P0-2 的唯一真源）

`Any` 是**值类型**且内含 `GcObject* p`，但它是**带标签的 union**：`kind ∈ {I64,F64,Nonev}` 时 `v` 的 8 字节是整数/浮点**位模式**，不是指针。GC 的 `TypeDescriptor` 若只有「指针字段偏移/内联数组」两种描述能力，就会把 `42` / `2.5` 的位模式当 `GcObject*` 解引用 ⇒ **`0xC0000005`**。因此 v4 的契约是 **kind-aware 扫描**，而不是「补子偏移」。

**(a) 统一 trait（`runtime/gc/ptr_layout.h`）**

```cpp
// 值类型内 GC 指针布局：接口视图 / Any / 待来的 Variant 共用
template <class T> struct GcPtrLayout {
    static constexpr size_t count = 0;
    static constexpr const size_t* offsets() { return nullptr; }
    static constexpr int32_t anyKindOffset = -1;   // D13：>=0 ⇒ T 是 Any（给出 kind 偏移）
};
template <> struct GcPtrLayout<aura_rt::reflect::Any> {
    static constexpr size_t kOff[1] = { offsetof(aura_rt::reflect::Any, v.p) };
    static constexpr size_t count = 1;
    static constexpr const size_t* offsets() { return kOff; }   // 仅布局查询
    static constexpr int32_t anyKindOffset = offsetof(aura_rt::reflect::Any, kind);
};
// is_iface_view<T> 同款特化：{ offsetof(T, self) }
```

> ⚠️ `offsets()` 在 v4 的语义**降级为「布局查询」**：`ArrayChunk/Optional` 的 desc 用 `anyKindOffset` 判定「T 是 Any」，扫描端不再无条件消费 `offsets()[0]`。

**(b) 四条存储路径的 desc 编码（v4：Any 槽 = **Any 对象起始偏移**）**

| 路径 | 机制 | 落点 |
| :-- | :-- | :-- |
| `record` 含 `Any` 字段 | `genTypeDescriptor` 的 `anySlotOffsets = { offsetof(Rec, f), ... }`（**字段起始**，不含 `offsetof(Any, v.p)`）；该字段**不进** `ptrFieldOffsets` | `src/CodeGen/DeclGen.cpp`（收集 `anyFields`）+ `src/CodeGen/TypeMap.cpp`（渲染 `_<Rec>_anys[]` + desc 第 4/5 字段） |
| `Array<Any>` | `ArrayChunk<T>::desc()` 的 `anyKindOffset >= 0` 分支：`InlineArrayField{ offset=sizeof(ArrayChunk), lengthOffset=offsetof(ArrayChunk,used), isPtrArray=false, elemStride=sizeof(T), elemGCOffset=offsets()[0]（布局查询）, elemAnyKindOffset=offsetof(Any,kind), elemAnyPtrOffset=offsetof(Any,v.p) }` | `runtime/builtin/array.tcc`（`is_pointer_v`/`is_iface_view_v` 两分支之后、普通值分支之前） |
| `Optional<Any>` | `Optional<T>::desc()` 的 `anyKindOffset >= 0` 分支：`anySlotOffsets = { offsetof(Optional<T>, value_) }`（value_ = Any 起始），`ptrFieldCount=0` | `runtime/builtin/optional.h`（`is_pointer_v`/`is_iface_view_v` 之后） |
| 闭包捕获 `Any` | 闭包 desc 的 `_anys[] = { offsetof(cls, cap_x), ... }` + `_anyCnt`（槽起始，kind-aware）；该槽从 `_ptrs/_cnt` 剔除 | `src/CodeGen/ExprClosureCallableObj.cpp` / `ExprClosureOldPath.cpp`（`anyValueVarNames_` 选择 + 生成代码内 `std::is_same_v` 复核） |

**(b2) 扫描/重写判定式（唯一口径，四处消费端同源）**

```cpp
auto* a = reinterpret_cast<aura_rt::reflect::Any*>(base + desc->anySlotOffsets[i]);
if (a->kind == aura_rt::reflect::Any::Kind::Ptr && a->v.p) {
    /* mark / SATB 旧值 / compact 按 forwarded 重写 v.p */;
}
// I64 / F64 / Nonev：跳过（旧值不是引用，不得入 SATB；不得解引用）
```

`InlineArrayField::elemAnyKindOffset >= 0` 时，元素地址 = `base+iaf.offset + j*iaf.elemStride`，按同一判定式处理元素内 `Any`。

**(b3) 崩溃反例（v3 契约的真实后果，已在补批 3 转为正例）**

```aura
import reflect
type ABox = { a: Any }
fun main(io: Io) throws {
    let ab: ABox = { a = 42 };
    gc_force();
    io.println(str(ab.a.as_int()));
}
```

v3 产物：`_ABox_ptrs[] = { offsetof(ABox, a) + offsetof(Any, v.p) }` ⇒ GC 把 `42` 当 `GcObject*` 解引用 ⇒ 运行 **exit `0xC0000005`**（`-1073741819`）。
v4 产物：`_ABox_anys[] = { offsetof(ABox, a) }` + `desc = { sizeof, 0, nullptr, 1, _ABox_anys }` ⇒ `kind==I64` 跳过 ⇒ **exit 0，输出 42**。
负例留存：`.tmpout/fix2/g2_intfield.aura`、`.tmpout/fix2/g_gc_anyfield.aura`（补批 3 验证用，现均 exit 0）。


**(c) 栈/帧/窗口上的五条根保护（全部用 `GcRootHandle(T&)` Ref 模式，`gc.h:90-96`；它把 `ptr_ref_` 指到 `Any::v.p` 的**地址**，之后 `a = <新 Any>` 改同一地址，GC 读到新值）**

| 路径 | 落点 | 形态 |
| :-- | :-- | :-- |
| 局部 `let a: Any` | `StmtLet.cpp:41` `genLetStmt` | `GcRootHandle<GcObject*> __gcroot_<n>(a.v.p);` |
| 函数形参 `fun f(a: Any)` | `DeclFun.cpp:59` `genFunDecl` 绑参后 | 同上 |
| `return <Any>` | `StmtControl.cpp:28` `genReturnStmt` | `Any __ret = …; GcRootHandle<GcObject*> __gcroot_ret(__ret.v.p); return __ret;` |
| 闭包捕获 `Any` | 闭包工厂（`ExprClosure*.cpp`） | 对捕获成员发 `GcRootHandle<GcObject*>(__closure-><member>.v.p)` |
| runtime 装箱窗口（`value()`/getter） | `reflect.cpp` | getter 内局部 root 保护「取到指针 → 塞进 `Optional<Any>`」之间 |

> A1 已在编译期替换成具体类型的场景**不产生 Any**，因此上述根保护只在「真正出现 `Any` 值」的路径上发；测试 T16b 覆盖「闭包捕获后触发 GC」，T16c 覆盖「`Array<Any>` 中 string 实参在 GC 后仍可读」。

---

## §5 `VariantSpec.value()`（D3 完整实现）

形态 2 的关联值类型**编译期已知**（`EnumVariantSem::valueType`）⇒ A1：能推断 ⇒ 直接装箱（不产生动态 Any）；只有 `value()` 这条 runtime API 需要运行期 `Any`。

### 5.1 `VariantInfo` 七字段与渲染规则（`runtime/meta.h`）

```cpp
struct VariantInfo {
    const char* enumName;      // 枚举的 Aura 裸名（= kTypeTable 行 name）
    const char* name;          // 变体名
    uint32_t    tag;           // 形态 1 = intValue；形态 2 = 变体下标（DeclEnum.cpp:399-408）
    uint32_t    valueKind;     // 0=无值 1=I64 2=F64 3=Ptr
    int64_t     scalar;        // 1/2 的位模式；值语义 enum 的 tag 也放这里（kind=1）
    const void* (*getter)();   // 仅 3（string/record）非空
    const char* valueTypeName; // 绑定类型的 Aura 名（供 typeInfoOf）
};
```

| 形态 | `valueKind` | `scalar` | `getter` | `valueTypeName` |
| :-: | :-: | :-: | :-- | :-- |
| 形态 1（int 支撑） | 0 | `tag` | `nullptr` | `nullptr` |
| 形态 2 绑定 int / bool | 1 | 值 | `nullptr` | 类型名 |
| 形态 2 绑定 float | 2 | 位模式（`memcpy`） | `nullptr` | 类型名 |
| 形态 2 绑定 string / record | 3 | 0 | `&Shell::_valgetter_<Variant>` | 类型名 |
| 形态 2 绑定 enum 壳 / `None`（值语义） | 1 | `_Tag` 整数值 | `nullptr` | 枚举名 |

### 5.2 `value()` 实现（v3：改用 `typeInfoOf`）

```cpp
Optional<Any>* VariantSpec::value() const {
    if (!v_ || v_->valueKind == 0) return make_none<Any>();
    const meta::TypeInfo* ti = typeInfoOf(v_->valueTypeName);   // 不是 typeByName：必须能查容器表
    Any a;
    if (v_->valueKind == 1) { a.type_ = ti; a.kind = Any::Kind::I64; a.v.i = v_->scalar; }
    else if (v_->valueKind == 2) { a.type_ = ti; a.kind = Any::Kind::F64;
                                   std::memcpy(&a.v.f, &v_->scalar, sizeof(double)); }
    else {
        GcObject* p = static_cast<GcObject*>(const_cast<void*>(v_->getter()));
        GcRootHandle<GcObject*> root(p);      // 装箱窗口保护（§4.1(c) 第五行）
        a.type_ = ti; a.kind = Any::Kind::Ptr; a.v.p = p;
    }
    return make_optional(a);
}
```

- `ti` **必须非空**：`valueTypeName` 的 `TypeInfo` 由 CodeGen 收集（record → `kTypeTable`；容器/实例 → `kContainerTypeTable`）；查不到 = 收集遗漏 = 编译器 bug（§7），不得静默。
- `typeInfoOf` 与 `typeByName` 同一实现（`reflect.cpp` 的匿名函数），`typeInfoOf` 只是 `reflect.h` 暴露的公共入口（P0-3）。

---

## §6 批次划分（完整实现，约 5 批）

| 批 | 内容 | 出口 |
| :-: | :-- | :-- |
| **A1** | `Any` 四类表示 + `AnySemType` + `Assignability` 的 `T↔Any` + **A3 定型检查** | 单测：`[2,"d"]` ⇒ `int\|string` **通过**；`let a: Any = 5; a = "s"` **编译错** |
| **A2** | CodeGen **声明点替换**（A1）+ 使用点装箱 + 动态 Any 首次定型 | 单测：`let a: Any = 5` 产物是 `int32_t`；`invoke` 实参装箱 |
| **A3** | **`TypeInfo` 生产者**（`list`/`optional`/`union`/fun）：新表 + 收集 + 渲染 | 单测：`[int]` / `Optional<int>` / `int\|string` 的 TypeInfo 存在 |
| **A4** | `invoke` 放开四类（`toCallArg`/`fromCallArg` + `sym->returnType`） | 单测：invoke int/float/string/record |
| **A5** | `VariantInfo` 扩展 + `VariantSpec::value()` + getter | 单测：形态 1 `None` / 形态 2 标量 / 形态 2 record |

> Phase 8 的 S1（kind）/S2（variants 名与 tag）/S3（文档）与 A1–A5 并行；D3 的完整实现 = A1–A5。

---

## §7 必须报错的情形（A3：定型后不可换类型）

| 情形 | 阶段 | 诊断 |
| :-- | :-: | :-- |
| `let a: Any = 5; a = "s"` | 编译期 | `cannot assign 'string' to 'Any<int>'` |
| `let a: Any = [1,2]; a = "s"` | 编译期 | 同上（inner = `[int]`） |
| 动态 `Any` 首次 `int` 后写入 `string` | 运行期 | `TypeError: 'Any' already holds 'int', cannot store 'string'` |
| `typeInfoOf(name)` 查不到（收集遗漏） | 运行期 | **Debug**：`AURA_ASSERT(false && "Any packing site not collected")`；**Release**：返回静态 `kUnknownTypeInfo`（`name="<unknown>"`，其余 0）。**禁止**静默合成临时 `TypeInfo`（必须长存） |

**明确允许**：`let a: [Any] = [2, "d"]` ⇒ 联合类型 `int \| string`（`Variant<int32_t, GcString*>`），**不报错**。

> **不再有以下报错**（A4 禁止降级）：`list` / `optional` / `union` 无 TypeInfo ⇒ **必须支持**。

---

## §8 与 v1 方案的差异

| 项 | v1（已废弃） | v2（本稿） |
| :-- | :-- | :-- |
| 声明点 | 总是装箱 `Any{I64, 5}` | **编译期替换为 `int32_t`**（A1） |
| 拆包 | 需要 `Any → int` 拆包 | **不拆**（A1 已无 Any 可拆） |
| `list`/`optional`/`union` | 报错（无 TypeInfo） | **必须支持**（A4，补 TypeInfo 生产者） |
| `[Any]` 混类型 | 未处理 | **允许**（A3）：`[2,"d"]` ⇒ 联合 `int \| string`；禁止的是**同一位置定型后换类型** |
| 动态 Any | 未定义 | **首次定型 + 后续类型校验**（A2/A3） |
