---
type: bug_report
module: src/CodeGen（`mapSemType` 的 `GenericSemType` 分支：泛型实参为 `Any` 时落 `"auto"` 兜底）+ src/Sema（`Any` 作为泛型实参未解析为 `AnySemType`）
sub_module: `type Box<T> = { a: T }` + `let b: Box<Any> = { a = 42 }` ⇒ 生成 `__builtin_offsetof(Box<auto>, a)` 与 `Box<auto>* b_raw` ⇒ **g++ 编不过**（`template argument 1 is invalid`）
status:
  - pending_fix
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

# [ ] bug-127 —— 泛型实参为 `Any` 时生成 `Box<auto>`（坏 C++）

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
