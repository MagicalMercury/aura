# `scripts/f21_p8_bugfix_plan.md` 审查报告

> 审查对象：2026-12-04 缺陷修复计划（pending_fix 8 + blocked 6，批次 B1–B8）
> 审查方式：逐项对照当前工作区源码 + `issues/bugs` 实际状态 + `git status`。
> 裁决：**需修改（Changes Requested）——1 项 P0（基线不成立）+ 4 项 P1（计划事实过时/与未提交改动重叠）+ 若干 P2**。

---

## 0. 核心结论

计划本身的结构（一次一批、串行、每批复核、三处构建 + 全量 + example 回归）**符合仓库缺陷工作流**；编号（最大 130）、pending_fix 8 个、blocked 6 个均与实际笔记一致。但有两个致命的现状偏差：

1. **工作区存在大量未提交的 feature-21 Phase 8 实施改动**（`git status` 40+ 文件：`runtime/builtin/reflect.h/.cpp`、`reflect_tables.cpp`、`meta.h`、`BuiltinRegistry` 相关、`AnySemType` 已出现在 `Assignability.cpp`/`GenericSubstitution.cpp`/`CallInfer.cpp`/`CodeGen.h`/`SemType.cpp` 等）——计划假设的「Phase 7 已提交、1848 全绿」干净基线**不成立**。
2. **bug-106 已在源码修复**（`TokType.cpp:37` 已有 `{TokType::Pub, "pub"}`、`:78` 已有 `{TokType::Hash, "#"}`；`test/lexer/test_toktype.cpp:80-83` 已强化为「全枚举不得返回 `???`」）——计划 B1 的根因与修法全部过时。

---

## 1. P0：必须先在计划里解决

### P0-1 ❌ 未识别工作区里的未提交 P8 改动，批量修复没有干净基线

`git status --short`（本次实测）显示未提交修改至少包括：

```
M runtime/builtin/reflect.h / reflect.cpp / reflect_tables.cpp
M runtime/meta.h / types.h / array.tcc / optional.h / callable.h
M builtins/reflect.aurai
M src/CodeGen/CodeGen.h / CodeGen.cpp / DeclEnum.cpp / DeclFun.cpp / DeclGen.cpp
M src/CodeGen/ExprCall.cpp / ExprClosureArgs.cpp / ExprClosureCallableObj.cpp / ExprGen.cpp
M src/CodeGen/MetaCollect.cpp / MetaEmit.cpp(可能) / TypeMap.cpp(可能)
M src/Sema/Assignability.cpp / GenericSubstitution.cpp / CanonicalPropagation.cpp ...
```

且 `AnySemType` 已出现在 `Sema/Assignability.cpp:15/23`、`GenericSubstitution.cpp:65`、`CallInfer.cpp:1027/1141`、`CodeGen.h:486-497`、`SemType.cpp:156`；`BuiltinRegistry.h:302/309` 已有 `Any` 与 `VariantSpec` 映射——**Phase 8 的实施已进行到阶段 2/3 一带但未提交**。

**后果**：

- 子 Agent 在脏工作区修 bug，会把 P8 改动混入 bug 修复 diff，无法归因/回滚；
- 计划验收用的「1848 全绿」基线已失真（当前工作区全量数未知）；
- bug-127/129/130 的修复点可能已被 P8 改动覆盖或移动，按旧行号修会冲突。

**修法**：开工前先做**基线裁定**（写进计划 §〇）：

1. 把 P8 工作区改动提交为一个 WIP 提交（或 stash / 独立分支），并在干净基线上重跑 `aura_tests` 记录**实际**基线；
2. 或明确「bugfix 批次在 P8 WIP 之上串行」，但每批的 diff 必须限定文件清单、验收必须基于同一 WIP 基线；
3. 计划里的「1848」改为「基线以开工前实测为准」。

---

## 2. P1：计划事实/落点需更新

### P1-1 ❌ bug-106 已修，B1 是空批次

证据（本次实测）：

- `src/TokType.cpp:37`：`{TokType::Pub, "pub"},`；
- `src/TokType.cpp:78`：`{TokType::Hash, "#"},`；
- `test/lexer/test_toktype.cpp:80-83`：循环断言 `n != "???"`（弱检查已强化）。

计划 §一 的「反向名表无 Pub/Hash ⇒ 打印 ???」与「测试改断言具体值 + 守护测试」**均已完成**。B1 若照修，子 Agent 会重复添加（`unordered_map` 重复 key 静默覆盖，不报错，但白费一批）或误改。

**修法**：B1 改为「复核上述三处 + 把笔记 `status` 改 `fixed`、标题 `[x]`、追加修复记录（注明修复提交/日期）」，并**从批次表移除**。

### P1-2 ❌ bug-127 的根因已过时（`Any` 已在 BuiltinRegistry）

计划 §四 写「`Any` 不在 `BuiltinRegistry::findType`」。实测 `BuiltinRegistry.h:302` 已有：

```cpp
{"Any", {"Any", false, true, BuiltinPrim::Other, "aura_rt::reflect::Any"}},
```

且 `AnySemType` 已进入 Sema/CodeGen 多个文件（P8 阶段 2 实施中）。`TypeMap.cpp:662` 的 `return "auto"` 仍存在，但 `Box<Any>`/`Box<auto>` 是否仍复现取决于 P8 是否已补 `mapSemType` 的 `AnySemType` 分支（`CodeGen.h:486-497` 已有相关注释与 `containsAnySemType` 声明）。

**修法**：B4 先跑 `lead_probe_genbox.aura` 复现；若已不出现 `Box<auto>`，标记 bug-127 已修（附 P8 落点）；若仍现，按当前 `mapSemType` 的 AnySemType 分支修，不再引用「Any 不在 registry」的旧根因。

### P1-3 ❌ bug-129 的前置扫描漏项、校验落点不准确

- 笔记的修复方向写「在 `resolveType` / `semTypeFromAuraName` 的内置类型分支增加类型实参个数校验」，计划只写「解析内置类型名时…」——但 `semTypeFromAuraName(const std::string&)` **只收 name，拿不到 typeArgs**；校验必须落在 `resolveType` 的 `GenericTypeRef` / `NamedType + typeArgs` 路径（或 `BuiltinRegistry` 的类型实参校验入口）。计划应写死落点。
- 前置扫描 `grep -rn "Callable<\|Type<\|Field<\|Method<\|Entry<\|VariantSpec<"` 漏了 `Any<`（`Any` 已注册为非泛型），且 `VariantSpec` 映射已在 `BuiltinRegistry.h:309` 出现（P8 阶段 3 已实施）——扫描应在当前工作区做，结果可能与计划假设不同。

### P1-4 ❌ bug-128/130 的修复落点与未提交的 P8 s6-fix3 改动重叠

两笔记均标注「feature-21 P8 s6-fix3 实施期发现」，且 `ExprClosureArgs.cpp`、`ExprClosureCallableObj.cpp`、`ExprCall.cpp`、`CodeGen.h` 已在工作区修改。计划 B3 的验收（`lead_probe_methclosure.aura` 三关）与「普通函数形态零回归」需要在 **P8 冻结后的同一基线**上做；否则无法判断失败是 bug 还是 P8 中间态。

**修法**：B3 增加前置条件「P8 工作区已提交/冻结」；修复落点按解冻后的 `genReturnStmt`/`declaredFunRetTypes_` 实测，不引用计划里的旧行号。

### P1-5 ❌ 计划未写「bugfix 与 P8 实施的先后关系」

计划通篇假设独立修 bug，但 P8 正在同一工作区改 `reflect`/`meta`/`CodeGen`/`Sema`。至少需要一条明确约定：

- 先冻结 P8（提交或 stash）→ 再按 B1–B8 串行；或
- 先让 P8 实施走完阶段 0–3（涉及 Any/变体/元数据表）→ 再修 bug（因 bug-127/129/130 与 P8 同源）。

### P1-6 ⚠️ bug-36/84/100/104/76 的「可独立修」判定需要解冻后复测

计划 B6/B7 的结论（bug-36/84-spawn/100纯计算/104 可独立修）来自笔记的静态分析；但工作区 P8 改动了 `CodeGen`/`Coroutine` 相关文件（`ExprCall`/`ExprGen` 等），这些缺陷的可复现性可能变化。计划应把「先复现、再修」写进每批的前置（B8 已对 bug-76 这么写，B6/B7 也应同款）。

---

## 3. P2：细节

1. **验收基线数字**：计划 §九 写「全量 `aura_tests`（只增不减）」但没给当前数。建议写「基线 = 开工前实测（提交 4c4b5a2 为 1848/1848；工作区 WIP 需重测）」。
2. **bug-119 的前置扫描**（`grep -rn "str(" test/ example/used/`）合理；「大量依赖 ⇒ 先回报」符合批次纪律 ✓。
3. **bug-105 先判定不可达 ⇒ 改 `[x]` + 证据**合理 ✓；建议明确「若可复现，根必须挂协程帧」的具体落点（当前只写"补根"）。
4. **bug-76 先实测**与笔记一致 ✓；「不可修则保持 blocked + 证据」合理。
5. **bug-99 等 feature-19** 与笔记一致 ✓（feature-19 状态 `designing`）。
6. **编号说明**：`issues/bugs` 实际同时存在 100–104 与 127–130，内容不同；「最大 130、新缺陷从 131 起」正确 ✓。
7. **bug-129 的测试落点**：计划写「`test/sema/` 增加负例」，建议写具体文件（如 `test/sema/test_builtin_type_args.cpp`）并纳入 CMake GLOB。
8. **bug-130 形态 1 的语义判定**：计划已写「先判定语义（不允许 ⇒ 改清晰编译错）」✓，建议在 B3 前置里明确「先与主人裁定」。

---

## 4. 已确认正确（应保留）

1. **pending_fix 8 个**（106/129/128/130/127/125/119/105）与 `grep "  - pending_fix"` 完全一致 ✓。
2. **blocked 6 个**（104/99/84/100/76/36）与笔记一致 ✓。
3. **bug-119 根因**：`string.h:218-223` 五个重载 + 容器指针隐转 `bool`——逐字准确 ✓。
4. **bug-129 根因**：`semTypeFromAuraName` 无条件返回 `CallableSemType`（`SemTypeUtils.cpp:101`）+ `BuiltinRegistry.h:295` 非泛型登记——准确 ✓（仅修法落点需细化）。
5. **bug-130 根因/方向**：`genErasedInitValue` 只覆盖 let/赋值位、return 位未接——与 `CodeGen` 现有结构一致 ✓。
6. **bug-128 现象**：方法返回闭包 `f()` 坏 C++、普通函数正常——与笔记/探针一致 ✓。
7. **批次拆分**：B2（Sema 校验）、B3（函数值/return）、B4（CodeGen 映射/闭包 old-path）、B6（协程 main/接口默认方法）、B7（实参/线程 spawn）、B8（实测）按依赖分组合理；一次一批、串行 ✓。
8. **登记收口**：`status: fixed` + `[x]` + 修复记录 + 三处构建 + example/used/md5 ✓（仅基线数字需补）。

---

## 5. 放行条件

**P0**：先裁定「P8 WIP 的冻结/提交方式」，并在计划里写死干净基线与实测基线数。

**P1**（开工前复核）：

1. B1 改为「bug-106 复核 + 更新笔记」（源码与测试已修）；
2. B4 的 bug-127 先复现，按当前 `BuiltinRegistry`（已有 Any）与 `AnySemType` 现状重写根因；
3. B2 的 bug-129 落点改为 `resolveType` 的 typeArgs 校验，扫描补 `Any<`；
4. B3 增加「P8 冻结后定位」前置；
5. B6/B7 每批前置加「先复现」。

修完这些即可按 B1（复核）→ B2 → … 串行开工。
