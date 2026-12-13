---
type: bug_report
module: src/Sema（MetaMountChecker）
sub_module: interface 挂载检查被 `#where` 守卫短路
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-13
discovered_by: 外审报告 BUG-T（Lead 复核确认根因）
related_issues:
  - bug-176（同批）
tags:
  - sema
  - meta
  - interface
---

# [x] bug-178 —— 元数据挂到 interface 上静默 no-op

> **一句话摘要**：`#type Mark = { tag: string = "x" }` + `#Mark{}` + `interface BadI { … }`
> 编译通过，但 `reflect.collect("Mark")` 返回 0 条 —— 既不报错也不生效。

## 1. 根因（复核已定）

`src/Sema/Checker/MetaMountChecker.cpp` 的 `checkMetaMounts()` 里，interface 检查被
**嵌套在 `if (rec.meta->mountWhere)` 内部** ⇒ 只有带 `#where` 声明的元数据才会走到
interface 分支。普通 `#Mark{}` 挂到 interface 上时整段跳过，于是静默通过、
运行期也查不到（interface 不进 `kTypeTable`）。

依据文档 §17.6.4 / §17.7：「interface 不是运行期元数据目标」。

## 2. 修复

`src/Sema/Checker/MetaMountChecker.cpp`：把 interface 检查**移出** `#where` 守卫，
放在 `checkMetaMounts` 的记录循环里、`if (rec.meta->mountWhere)` **之前**：

```cpp
if (rec.meta && dynamic_cast<const InterfaceDecl*>(rec.decl)) {
    error(at, "annotating an interface is not supported (interfaces are not runtime "
              "metadata targets; '#where { interface }' selects annotators, it does not "
              "make interfaces mountable)");
    continue;
}
```

要点：
- 判据是「**被挂载声明自身**是 `InterfaceDecl`」，与「`#where { interface }`
  作为注解器筛选目标」是两件事 —— 后者仍然合法、不受影响；
- `continue` 保证不再走 `checkWhere` / 字段校验（避免级联诊断）；
- 运行期侧无需改动（interface 到不了 `kTypeTable`）。

## 3. 验证

```
[ct178_iface_mount] AURAC-FAIL rc=1
    Compilation failed with 1 error(s):
    error: annotating an interface is not supported (interfaces are not runtime metadata targets;
    '#where { interface }' selects annotators, it does not make interfaces mountable)
```
（探针 `scripts/_ct2_probe/ct178_iface_mount.aura`）

合法用法未被误杀：`aura_tests` 全量通过（含 `test_sema_meta_mount` /
`test_annotator_targets` 等 §17.7 相关用例）。

## 4. 回归

- `aura_tests`：**2086 / 2086 / 0**
- md5 基线：**22/22**（零漂移）
- `used/1..6`：**6/6**
- `example/test.aura` md5 不变

## 5. 遗留

- 带 `#where` 的元数据挂到 interface 上：修前后都会报错（旧路径走的是 `#where` 内的
  那一段），现在统一走新位置、文案一致 ⇒ 无行为回归。
- 其他「非运行期元数据目标」的声明类别（如更细的 enum 变体级挂载）若也有同类嵌套守卫，
  建议用同一模式排查；本批只修本条复现的 interface。

---
**当前状态**：2026-12-13 已修复并验证
