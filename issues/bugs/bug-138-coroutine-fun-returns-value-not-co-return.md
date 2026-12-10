---
type: bug_report
module: src/CodeGen（协程函数的返回值生成）
sub_module: 含 `sync`/`spawn` 的函数被判定为协程后，`return <值>` 仍按普通值返回生成
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-12-10
discovered_by: feature-15 S7-B4 构造 `[Any]`/concat 探针时发现（两轨皆然 ⇒ 非帧表化引入）
related_issues:
  - feature-15 S7-B4（探针 `scripts/f15_s7b4_probes/pC_concat_coroargs.aura` 的原始形态）
tags:
  - codegen
  - coroutine
  - return
  - gpp-error
---

# [ ] bug-138 —— 函数体内含 `sync {}` 被判定为协程后，`return <普通值>` 仍按值返回生成 ⇒ g++ `cannot convert task<T> to T`

> **一句话摘要**：`fun fetch(i: int) -> string { sync { } return "v" + str(i) }` —— 因为体内有 `sync`，
> CodeGen 把该函数生成为协程（C++ 返回类型 `aura_rt::task<string>`），但生成的 `return` 语句仍然是
> 普通 `return <值>;` ⇒ g++ 报 `cannot convert 'aura_rt::task<aura_rt::GcString*>' to 'aura_rt::GcString*'`。

## 1. 调研背景与发现

- **发现时间**：2026-12-10
- **触发场景**：S7-B4 需要「协程函数调用作实参（产生 `co_await` 前缀实参）」的探针，写出
  `fun fetch(i: int) -> string { sync { } return "v" + str(i) }`（见
  `scripts/f15_s7b4_probes/pC_concat_coroargs.aura` 的初版）。`aurac -S` **通过**，
  但链接阶段 g++ 报错 —— **新旧两条轨（`--no-frame-roots` 与默认 `G1|G2`）完全相同**，
  与 feature-15 帧表化无关。
- **影响范围**：任何「函数声明为非 `task` 的返回类型、但体内含 `sync`（或其它触发协程判定的构造）
  且有 `return <值>`」的写法。

## 2. 根因分析（Root Cause Analysis）

### 2.1 代码路径追踪

- **协程判定**：函数体含 `sync`/`spawn`/`co_await` 时，`declFun` 侧把 C++ 返回类型包装为
  `aura_rt::task<T>`（`src/CodeGen/DeclFun.cpp` 的返回类型映射；`sync` 语句生成 `co_await _ctx.wait_all()`，
  见 `src/CodeGen/StmtSync.cpp:127`）。
- **返回语句**：`src/CodeGen/StmtControl.cpp` `genReturnStmt` 只按「返回类型」分支
  （record / Any / Callable / 兜底直返），**没有**「本函数是协程 ⇒ 必须 `co_return`」的分支 ⇒
  产物里出现 `return <值>;` 而函数体是协程。
- **观测点**：`aurac -S` 之后 g++ 编译产物时：

  ```
  scripts\_tmp\b4c.cpp:158:29: error: cannot convert 'aura_rt::task<aura_rt::GcString*>' to
  'aura_rt::GcString*' in return
  ```

  报错行正是该函数的 `return "v" + str(i);`（被生成成普通 `return`，而函数体已被 `co_await` 化）。

### 2.2 关键逻辑细节

- Sema 侧（`checkSyncStmt` / `checkSpawnStmt`）**没有**限制「协程函数必须返回 `task`/无返回」，
  所以这种写法能过 Sema；CodeGen 也不报错，缺陷被推迟到 g++。
- 因此这是「**静默坏 C++**」类缺陷（Sema 不拦、CodeGen 不报，g++ 才炸），比编译期干净报错更差。
- 备注：上一轮 S7-B4 为让 harness 样本可链接，我把该探针换成了非协程形态
  （`useS(str(1), str(2))`）；**原始形态保存在本笔记的复现里**。

## 3. 影响范围（Scope）

- **受影响**：`fun f(...) -> T { sync { … } … return <T 值> }`；同理含 `spawn` 的函数体（若其协程判定生效）。
- **不受影响**：不含 `sync`/`spawn` 的普通函数；返回 `task<T>`（显式协程）的写法；
  函数体没有 `return`（`void`）的协程函数。

## 4. 实测复现（Validation Matrix）

| 文件 | 场景 | 期望 | 当前实际 | 状态 |
| :--- | :--- | :--- | :--- | :--- |
| `scripts/f15_s7b4_probes/pC_concat_coroargs.aura`（初版，见下） | 体内 `sync {}` + `return string` | Sema 干净报错，或 CodeGen 生成 `co_return` | ❌ `aurac -S` 通过，链接期 g++ `cannot convert task<GcString*> to GcString*` | **缺陷** |
| 对照组（同文件去掉 `sync {}`） | 普通函数 | 编译链接运行通过 | ✅ | 不误伤 |

**最小复现**（原 `pC` 初版）：

```aura
fun fetch(i: int) -> string {
    sync { }
    return "v" + str(i)
}

fun useS(s: string, t: string) -> int {
    return s.len() + t.len()
}

fun main(io: Io) {
    let n = useS(str(1), fetch(2))
    io.println(str(n))
}
```

判据：`.\build\aurac.exe <file> --cpp out.cpp -S`（rc=0）→ `g++ -std=gnu++20 -I runtime out.cpp runtime\build\libaura_rt.a …`（**rc=1**）。

## 5. 修复方案（Fix Plan，**本次只登记不修**）

- **方案 A（诊断侧，最小）**：Sema 在 `checkFunction`/`declareFun` 处判「体内含 sync/spawn 且声明返回类型非
  `task<T>` 且存在 `return <值>`」⇒ 干净报错（引导改成 `-> task<T>` 或去掉 `sync`）。
- **方案 B（CodeGen 侧）**：`genReturnStmt` 增加「本函数为协程 ⇒ 发 `co_return`」分支
  （需确认非协程标量返回的产物零变化；风险：协程帧/临时对象生命周期）。
- **建议**：先 A（Sema 报错口径清晰、风险低），B 作为后续语义增强另议。
- **验证**：本笔记最小复现 + `aura_tests` 全量 + `used/1..6` + harness。

## 6. 回归验证清单（修复时填）

- [ ] 最小复现得到 Sema 干净报错（或 CodeGen 产出可链接的 `co_return`）
- [ ] 对照组（去掉 `sync`）仍通过
- [ ] `aura_tests` 全绿（基线 1987）
- [ ] `used/1..6` 6/6

## 7. 附加资源与产物

- **复现件**：`scripts/f15_s7b4_probes/pC_concat_coroargs.aura` 初版（本笔记 §4 内联）；
  当前该文件已改为非协程形态（harness 样本要求可链接）。
- **发现现场**：`scripts/f15_s7b4_progress.md §七 遗留 2`
- **相关代码**：`src/CodeGen/StmtSync.cpp:127`（`co_await _ctx.wait_all()`）、
  `src/CodeGen/StmtControl.cpp` `genReturnStmt`、`src/CodeGen/DeclFun.cpp`（返回类型 → `task<T>` 映射）

---

**当前状态**：`2026-12-10` 调研完成（待修复；本批仅登记）
