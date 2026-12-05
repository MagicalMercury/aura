---
type: bug_report
module: src/CodeGen（`mapSemType` 的 `GenericSemType` 分支：泛型实参为 `Any` 时落 `"auto"` 兜底）+ src/Sema（`Any` 作为泛型实参未解析为 `AnySemType`）
sub_module: `type Box<T> = { a: T }` + `let b: Box<Any> = { a = 42 }` ⇒ 生成 `__builtin_offsetof(Box<auto>, a)` 与 `Box<auto>* b_raw` ⇒ **g++ 编不过**（`template argument 1 is invalid`）
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-03
discovered_by: 主 Agent 在 feature-21 Phase 8 阶段 2 收口探针中发现（`.tmpout/lead_probe_genbox.aura`）
related_issues:
  - "[[feature-21-compile-time-metadata-system]]"
  - feature-21 P8（`Any` v2 / D13）
tags:
  - codegen
  - generics
  - any
  - bad-cpp
---

# [x] bug-127 —— 泛型实参为 `Any` 时生成 `Box<auto>`（坏 C++）+ `Box<Any>` 的 Any 字段不被追踪

## 1. 复现

```aura
import reflect

type Box<T> = { a: T }

fun main(io: Io) throws {
    let b: Box<Any> = { a = 42 };
    gc_force();
    io.println("ok");
}
```

```
.\build\aurac.exe .tmpout\lead_probe_genbox.aura --cpp .tmpout\lead_probe_genbox.cpp -S   # exit 0
g++ -std=gnu++20 -w -I runtime -I .tmpout .tmpout\lead_probe_genbox.cpp ...                # exit 1
```

## 2. 症状（产物片段）

```cpp
const TypeInfo kContainerTypeTable[] = {
    { "Box<auto>", ... },                                  // 容器行名
};
const FieldInfo kFieldTable[] = {
    { "a", nullptr, static_cast<uint32_t>(__builtin_offsetof(Box<auto>, a)), false },
};
...
Box<auto>* b_raw = aura_rt::gc_alloc<Box<aura_rt::reflect::Any>>(&Box<aura_rt::reflect::Any>::_desc);
```

同类正确形态：`gc_alloc<Box<aura_rt::reflect::Any>>` 是对的，只有**名字映射**与 **offsetof 渲染**用了 `Box<auto>`。

## 3. 根因（已定位）

- `src/CodeGen/TypeMap.cpp:662`：`mapSemType` 的 `GenericSemType` 分支，`resolvedName` 为空时依次查 `defaultArgMaterializedTypes_`、`BuiltinRegistry::findType`，都未命中 ⇒ `return "auto";`
- `Any` 不在 `BuiltinRegistry` 的类型表里（它是 `reflect.aurai` 声明的类型，C++ 名 `aura_rt::reflect::Any` 由 `mapSemType(AnySemType)` 提供），而 `Box<Any>` 的实参在 Sema 侧是 `GenericSemType{name="Any", resolvedName=""}` 而非 `AnySemType`。
- 结果：容器行/字段表的 `cppName` 与局部变量类型都退化成 `auto`。
- 连带：即使名字修好，`Box<Any>` 实例的 desc 字段偏移仍需走 D13 的 `anySlotOffsets`（`TypeMap` 模板分支的延迟字段渲染），否则会落回 `GcViewSlot<Any>` 的普通 ptr 表（I64 时同款崩溃面）。

## 4. 影响

- 泛型 record 实例化 `Box<Any>` 完全不可用（编译期就失败，不是运行期）。
- 当前仅影响「泛型实参写成 `Any`」的形态；`Pair<int,string>` 等正常（T15b 已覆盖）。

## 5. 修复方向（供后续批次）

1. Sema：`Any` 作为泛型实参时解析为 `AnySemType`（或在 `GenericSemType` 上标 `resolvedName = "aura_rt::reflect::Any"`）。
2. CodeGen：`mapSemType` 的 `GenericSemType` 分支加内置名下特判（`Any` ⇒ `aura_rt::reflect::Any`），与 `mapNamedType` 的口径一致。
3. `TypeMap` 模板分支：延迟字段渲染若实例化为 `Any`，desc 走 `anySlotOffsets`（D13），并补 `test/codegen` 产物断言。
4. 验收：上述探针 aurac/g++/run 三关 0/0/0；`Box<int>` 等既有形态零回归。

## 6. 修复记录

- 修复日期：2026-12-05（B4 批）
- 修复者：s6fix3-worker
- 主 Agent 裁定：**该改的旧断言就去改**（「desc 没有 any 槽」是 D13 扩展前的旧设计，锁定它的断言本就该更新）。

### 6.1 两个真实根因（§3 的定位需要修正一半）

**① `Box<auto>`（坏 C++）**——不在 `mapSemType`，而在 **Sema 的 `semTypeToCppName`**：

`materializeCanonicalName`（`TypeResolution.cpp:313`）用
`semTypeToCppName(resolveType(<泛型实参>))` 拼 canonicalName；`Any` 经
`resolveNamedType` → `semTypeFromAuraName("Any")` 得到 **`AnySemType`**
（`SemTypeUtils.cpp:105`），而 `semTypeToCppName` **没有 AnySemType 分支**
⇒ 落到函数尾 `return "auto";`（原 `:369`）⇒ canonicalName = `Box<auto>`。
CodeGen 侧 `mapSemType(AnySemType)` 本身是对的（所以 `gc_alloc<Box<reflect::Any>>` 一直正确），
只有字符串物化这条路坏。

**② `Box<Any>` + `gc_force()` 崩溃（0xC0000005）**——`GcViewSlot<reflect::Any>` 特化：

`runtime/builtin/reflect.h` 曾把 Any 特化成「视图值槽」，于是模板 record 的 desc 把 Any 槽
**计进 `ptrFieldOffsets`**（偏移 = 槽 + `sizeof(void*)` = `v.p`）。ptr 表是**无条件解引用**
语义 ⇒ `{ a = 42 }` 时把 42 当 `GcObject*` 标记 ⇒ 崩；而装指针载荷时又因表形态不安全而
被 D13 排除在外（实测：撤掉该特化但 desc 仍 3 元素 ⇒ 指针载荷**不被追踪** ⇒
`as_string()` 读已回收字符串 ⇒ 同样 0xC0000005）。
D13 契约（`types.h:121-128`）明确要求：Any 槽只进 `anySlotOffsets`（kind-aware），
且**同一槽不得再出现在 ptrFieldOffsets**。

### 6.2 改动（4 处）

| 文件:行号 | 内容 |
|---|---|
| `src/Sema/SemTypeUtils.cpp:302` | `semTypeToCppName` 补 `AnySemType` 分支 ⇒ `aura_rt::reflect::Any`（与 `mapSemType` / `BuiltinRegistry.h:302` 的 cppType 同源） |
| `runtime/builtin/reflect.h:175` | **撤掉** `GcViewSlot<reflect::Any> : std::true_type` 特化（Any 不再算视图槽 ⇒ 不进 ptr 表），保留完整理由注释（三处 Any 槽落点：非模板 record / 模板 record 条件表 / 闭包捕获） |
| `src/CodeGen/TypeMap.cpp:839` | 模板 record 的 desc 增加 **D13 any 槽表**：`_X_anys<T>`（声明侧 Any 字段恒有效在前 + 「第 i 个确为 Any 的延迟候选字段偏移」条件项在后）+ `_X_anyCnt<T>`；desc 聚合初始化从 3 元素扩为 **5 元素** `{ sizeof, _X_cnt<T>, _X_ptrs<T>, _X_anyCnt<T>, _X_anys<T> }`。无延迟候选的模板（`_Wrap<T>` 等）形态不变 |
| `test/codegen/test_codegen_generic.cpp:842 / :880` | **按 D13 更新 2 条既有断言**（3 元素 → 5 元素），并补注释「D13：模板 desc 增加 any 槽表（Any 按 kind 扫描）」。第 3 条 `Box<T>::_desc`… 之外的 `Wrap<T>`（`:901`）**无需改**：它没有延迟候选，desc 仍 3 元素（实测断言仍通过） |

> 注：`desc` 的**第 4 字段是 `uint32_t anySlotCount`、第 5 字段才是 `const size_t* anySlotOffsets`**
> （`types.h:116-128`）⇒ 聚合初始化只能是 5 元素；把 `_X_anys<T>` 直接写在第 4 位会把指针塞进
> `uint32_t` 字段（等价于 0），GC 反而拿不到槽表。

### 6.3 验证（`.tmpout/b4/`）

| 探针 | aurac | g++ | run | 输出 |
|---|---|---|---|---|
| `genbox.aura`（`Box<Any>{a=42}` + `gc_force()`） | 0 | 0 | **0** | `ok` |
| `genbox_str.aura`（`Box<Any>{a="hello-gc"}` + `gc_force()` + `as_string()`） | 0 | 0 | **0** | **`hello-gc`** |
| `regress_int.aura`（`Box<int>` + `Pair<int,string>` + `gc_force()`） | 0 | 0 | 0 | `7 s` |
| 产物 | — | — | — | 容器行 `{ "Box<Any>", … }`；`__builtin_offsetof(Box<aura_rt::reflect::Any>, a)`；`Box<aura_rt::reflect::Any>* b_raw`；模板 desc 5 元素 |

- 单测：新增 `test/codegen/test_codegen_b4.cpp` 2 条（`B4GenericArgAnyMapsToReflectAny` /
  `B4GenericArgScalarKeepsPtrTable`）。
- 全量：`aura_tests.exe` **1934 tests / 1934 passed / 0 failed**（1930 基线 + B4 新增 4 条，
  其中 2 条既有断言按 D13 更新）。
- `example/`：`compile.cmd` rc=0、`test.exe` rc=0；`test.aura` md5 未变
  （`5f1760a5a360f4139d176434775abddd`）；`used/1..6` 全 0/0。

### 6.4 遗留

- `kContainerParams_0[]` 的类型实参行仍是 `nullptr`：`typeInfoRef("Any")` 在
  `kBuiltinTypes`（4 标量）/ `kTypeTable` 里都查不到 `Any`。不影响编译/运行（只是反射缺一条
  实参元数据），属 feature-21 P8 反射完整性缺口，未在本批纳入。

