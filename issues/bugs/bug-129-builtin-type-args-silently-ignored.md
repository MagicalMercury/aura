---
type: bug_report
module: src/Sema（`semTypeFromAuraName` / 内置类型实参校验）
sub_module: 内置**非泛型**类型带类型实参时被静默忽略：`Callable<int>` 与 `Callable` 在 SemType 层不可区分，`<int>` 被丢弃；用户以为写了「具体签名」，实际是「类型擦除的 Callable」
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-04
discovered_by: feature-21 P8 s6-fix3 实施期（T49 冲突排查）；主 Agent 复核确认
related_issues:
  - "[[feature-21-compile-time-metadata-system]]"
  - bug-101
tags:
  - sema
  - builtin
  - type-args
  - silent-ignore
---

# [x] bug-129 —— 内置非泛型类型的类型实参被静默忽略（`Callable<int>` 的 `<int>` 被丢弃）

## 1. 现象

```aura
fun need(f: Callable<int>) -> int { return f(1) }
```

`Callable` 是内置非泛型类型（`src/Sema/BuiltinRegistry.h:295`），`semTypeFromAuraName("Callable")` **无条件**返回 `CallableSemType`（`src/Sema/SemTypeUtils.cpp:98-101`），**`<int>` 类型实参被静默丢弃**；Sema 不校验内置类型的类型参数个数。

后果：`Callable<int>` 与 `Callable` 在 SemType 层完全不可区分；用户以为得到了「具体签名的 Callable」，实际拿到的是类型擦除容器。

## 2. 证据（实测）

- `SemTypeUtils.cpp:98-101`：`Callable` → `CallableSemType` 无实参处理；
- `BuiltinRegistry.h:295`：`Callable` 登记为非泛型；
- feature-21 P8 s6-fix3 的 T49 改造时实测：关闭「多态函数值拒绝」判据后，`let c: Callable<int> = g`（`g<T>`）的产物是 `CallableErased<int32_t>*` ⇒ g++ `error: 'aura_rt::CallableErased' is not a template` —— 证明该形态**从来没被正确支持过**。

## 3. 影响

- 用户写出看似「带具体签名」的 `Callable<int>`，编译器不报错也不生效；
- 与「不接受静默降级」的口径直接冲突（比报错更糟：用户无从得知）。

## 4. 修复方向

1. 在 `resolveType` / `semTypeFromAuraName` 的内置类型分支增加**类型实参个数校验**：内置非泛型类型（`Callable`、`Type`、`Field`、`Method`、`Entry`、`VariantSpec` 等）带 `typeArgs` / `GenericTypeRef` 实参 ⇒ 报错：
   `'Callable' expects 0 type arguments (got 1)`
2. 影响面扫一遍：`Callable<int>` 之外还有 `Type<T>`、`Entry<T>` 等误用；
3. 相关测试：`test/sema/` 增加负例；确认 `Iterator<T>`（是真泛型）不受影响。

> 注：这是**独立于 feature-21** 的 Sema 缺口，不与 Phase 8 的收口绑定。

---

## 8. 修复记录（2026-12-05，B2 批）

- **状态**：`fixed`
- **根因（确认）**：`semTypeFromAuraName("Callable")` 无条件返回 `CallableSemType`（`SemTypeUtils.cpp:98-101`），`<int>` 被丢弃；其余内置非泛型类型（`Type/Field/Method/Entry/Config/VariantSpec`）经 `semTypeFromAuraName` 得到 `GenericSemType`（`SemTypeUtils.cpp:114-118`），在 `resolveType` 的 `NamedType + typeArgs` 块走 `materializeCanonicalName` ⇒ 拼出 `aura_rt::reflect::Type<int>` 之类的坏 C++ / 错语义，全程零诊断。
- **修法**：`resolveType` 的 `NamedType + typeArgs` 块新增**内置类型实参校验**：
  - 真泛型内置 `{Optional, Iterator, channel, sync.Channel}` ⇒ 保持 `materializeCanonicalName`（白名单 `kGenericBuiltinTypes`）；
  - 其余命中 `BuiltinRegistry::findType` 的内置类型 ⇒ `'<name>' expects 0 type arguments (got N)`；
  - 未命中 registry 的类型保持既有兜底（不误伤 ErrorSemType / 自定义类型路径）。
  - ⚠️ 判据**不能**用「result 是否 `GenericSemType`」——`Type/Field/...` 也是该表示（实测）。
- **改动文件与行号**：
  - `src/Sema/Checker/TypeResolver.cpp:17-20`（`kGenericBuiltinTypes` 白名单）、`:74-104`（新分支 + 去重守卫）；
  - `src/Sema/SemAnalyzer.h:605-610`（`reportedBuiltinTypeArgs_` 去重集合——同一 `NamedType` 在声明期被 `resolveType` 多次，否则实测同位置报 2 条）；
  - `test/sema/test_sema_where.cpp:242-280`（T49 改为 `t49_builtin_type_args_rejected_on_callable`：单点源码 + 恰好 1 条 + 文案断言 + 反向断言不走多态/erased 文案）；
  - `test/sema/test_sema_b2.cpp`（新增 `SemaB2.Bug129BuiltinNonGenericTypeArgsRejectedRealGenericsPass`：6 个非泛型负例各恰 1 条 + 5 个真泛型正例不误伤）。
- **验证**：
  - 探针 `.tmpout/b2/p_callable_int.aura` ⇒ aurac rc=1，**恰好 1 条** `'Callable' expects 0 type arguments (got 1)`；
  - 探针 `.tmpout/b2/p_generic_ok.aura`（`Optional<int>` / `Iterator<int>` / `channel<int>` / `sync.Channel<int>`）⇒ rc=0；
  - 全量 **1924 / 1924 / 0 failed**（基线 1922 + 本批新增 2 条）；
  - `example/compile.cmd` + `test.exe` 双 rc=0；`used/1..6` 0/0/0；`example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 未变。
