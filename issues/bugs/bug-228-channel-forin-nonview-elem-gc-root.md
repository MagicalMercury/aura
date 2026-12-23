---
type: bug_report
module: src/CodeGen（for-in channel 元素绑定）+ src/Sema/CodeGen 类型根化
sub_module: channel<T> / sync.Channel<T> for-in 非视图元素在循环体内跨 GC/compact 时未根化（是为既有缺口）
status:
  - pending_fix
severity:
  - high
discover_date: 2026-12-23
related_issues:
  - bug-204（sync.Channel 元素根化）
  - bug-227（string + Optional 静默 true）
tags:
  - codegen
  - gc
  - compact
  - channel
  - for-in
  - dangling
---

# [ ] bug-228 —— channel for-in 非视图元素跨循环体 GC 未根化

> **一句话摘要**：`for v in ch` 的协程 `channel<T>` 与 `sync.Channel<T>` 循环都把每轮元素解包成 `auto v = _opt->unwrap();`（非接口视图分支），`v` 是栈/协程帧里的裸 T；若元素是 `GcString*`/record 指针/union/`Any`/`GcPtrLayout` 多 GC 字段值类型，循环体内发生 `gc_force()`/分配触发 compact 后，`v` 及其内部 GC 字段仍是旧地址甚至对象已被回收。接口视图分支已有 `var_raw + ViewRoot`，不受影响。本缺陷为 N-26 之前既有缺口，N-26 按 plan §2.8 明确未扩展，现登记为独立待修 bug。

## 1. 调研背景与发现
- 发现时间：2026-12-23（N-26 计划审查 C6；实施后 Lead 复核确认，未在 N-26 内修复）。
- 触发场景（示意，channel<string> + 循环体内 GC）：
  ```aura
  let ch: channel<string> = channel(4)
  sync {
      spawn (ch: channel<string>) {
          ch.send("hello")
          ch.close()
      }
      spawn (ch: channel<string>, io: Io) {
          for v in ch {
              gc_force()                 // 触发 mark/compact；v 是裸 GcString*
              io.println("v=" + v)       // 可能读旧地址/UAF
          }
      }
  }
  ```
- 同类元素形态：record 指针（非接口视图）、union（含 GC 分支）、`Any`（仅 `Kind::Ptr` 需要根）、`GcPtrLayout` 多 GC 字段值类型；纯值 `int/float/bool` 不受影响。
- 影响路径：`sync.Channel`/`sync thread` 的 for-in、协程 `channel<T>` 的 for-in 均经同一个 `emitRecvDecl` 非视图分支。

## 2. 根因分析
### 2.1 代码路径追踪
- `src/CodeGen/StmtControl.cpp:712-720`（`emitRecvDecl`）：
  - 接口视图元素：`auto <var>_raw = _opt->unwrap(); aura_rt::ViewRoot<...> <var>(<var>_raw);` —— `self` 由 ViewRoot 根化并跟随 compact（既有 N-08 修复）；
  - 非视图元素：`auto <var> = _opt->unwrap();` —— 仅声明裸变量，无 `GcRootHandle`、无帧槽 `_rf_N.add(...)`、无 RootFrame。
- `src/CodeGen/StmtControl.cpp:723-768`（sync thread / sync.Channel for-in）与 `:770-781`（协程 channel for-in）都调用该 `emitRecvDecl`，因此两类通道的非视图元素都有此问题。
- `runtime/builtin/channel.h` 的 `Optional<T>::unwrap()` 返回 `value_` 的按值拷贝 `T`；`Optional<T>* _opt` 本身只是 `auto` 局部变量，未登记为 GC 根，无法替循环变量保活/更新元素。
- 循环体每轮会执行 `aura_rt::gc_safepoint()`（`StmtControl.cpp` 各分支），且用户体可调用 `gc_force()` 或触发 alloc；compact 搬移对象后裸 `v` 不会被原地更新。
- （N-26 相关边界）`_opt` 从 `co_await receive` 到 `is_none()`/`unwrap()` 之间无 GC 点，故 N-26 的 `_opt` 本身不是本缺陷的悬垂源；本缺陷是 `unwrap` 后循环变量 `v` 跨循环体生命周期的根化缺失。

### 2.2 关键逻辑细节
- 该缺口在 N-26 之前就有（旧生成码为 `auto v = co_await ch->receive();`，同样裸值）；N-26 改为 Optional 解包后行为等价，未扩大也未修复。
- 接口视图元素已有正确根化；只能针对**非视图**元素补根，不能给所有元素加 `GcRootHandle`（纯值/假根、`ForElemValueVars` 语义会回归）。
- 循环变量是每轮新声明的块作用域变量；若每轮登记帧槽而不清理会累积，需要按现有 `FrameSlot`/循环复用模式（如字符串 for-in 先声明到块外+单次登记，或每轮 RAII 根在轮末注销）。

## 3. 影响范围
- 所有对非视图 GC 元素通道做 `for` 遍历、且循环体内会分配/触发 GC/compact（包括 `io.println` 拼字符串、`gc_force()`）的用户代码；可能产生错值/崩溃（UAF）。
- 不影响：接口视图元素 for-in（已 ViewRoot）；纯值元素；直接 `receive().unwrap()` 后由 `let` 帧槽根化的绑定；N-26 的 receive Optional 契约本身。

## 4. 实测复现矩阵
| 写法 | 当前结果 | 期望 | 判定 |
| --- | --- | --- | --- |
| `channel<string>` for-in，体内 `gc_force()` 后使用 `v` | 待补探针（本轮未跑专项；按代码路径判断 `v` 未根化） | `v` 始终正确/被根更新 | ❌ 待复现 |
| `channel<Shape>` for-in（接口视图），体内 `gc_force()` 后调用 `v.area()` | 既有 N-08/Path 覆盖，ViewRoot 正常 | 正常 | ✅ |
| `channel<int>` for-in | 纯值，无 GC 指针 | 正常 | ✅ |
| `sync.Channel<string>` for-in，体内 `gc_force()` | 同裸变量路径（待补探针） | 正常 | ❌ 待复现 |
| `channel<union>` / `Any` / `GcPtrLayout` 值类型 for-in + GC | 按代码路径未根化 | 内部 GC 字段更新 | ❌ 待复现 |

## 5. 修复方案
- 在 `StmtControl.cpp` 的 for-in 元素声明/清理处，按通道元素类型为非视图元素补根：
  1. GC 指针 T（`GcString*`/record 指针/元组等）：将循环变量登记为帧槽/根句柄（注意每轮声明复用与循环结束注销；可参考字符串 for-in 的「块外声明+单次登记」或 `FrameSlot`）；
  2. 接口视图 T：保持现有 `ViewRoot`（不重复）；
  3. `Any` T：仅 `Kind::Ptr` 时登记 `v.p`（kind-aware，参考 N-26 `recv_awaiter` 的 Any 分支）；
  4. `GcPtrLayout<T>::count > 0` 值类型：按 `offsets()` 逐偏移登记（参考 `runtime/task.h` / `channel.h` 的多偏移根）；
  5. 纯值/ValueVariant：不登记（零开销/不误扫）。
- 检查 `valueTypeVarNames_`/`viewRootVarNames_`/`forElemValueVars_` 与 `cleanupChanElem` 的作用域清理，确保每轮赋值时根槽跟随（不能在 compact 后写旧地址），且块退出后不泄漏根。
- 不得用 `GcCompactSuspendGuard` 或禁用 compact 规避（违反 `runtime/gc/gc.h:183-192` 硬规矩）。
- 新增测试：
  - `test/rt` 白盒：对 `channel<string>`、接口视图、`Any`、`TwoGcValue` 的 for-in 等价解包路径（或直接 Aura compile+run 体）在循环体内 `gc_force()`，断言元素内容正确、地址随 compact 更新、根计数回落；
  - Aura compile+run：`channel<string>`/`channel<union>`（含 string 分支）for-in + 体内 `gc_force()`；
  - sync.Channel 同形态回归；接口视图/纯值不回归。
- 本缺陷与 N-26 解耦：N-26 已提交并验收（`bfd9c51`），本 bug 另立修复批次，不重开 N-26。

## 6. 回归验证清单
- [ ] `channel<string>` / `sync.Channel<string>` for-in 体内 `gc_force()` 后输出正确、无 UAF。
- [ ] record 指针/union/Any（Ptr）/GcPtrLayout 多字段元素 for-in + GC 正确。
- [ ] 接口视图 for-in（N-08）与 `channel<int>` 纯值 for-in 不回归。
- [ ] 每轮不泄漏根计数；循环结束/提前 break/throw 时根正确注销。
- [ ] 全量 `aura_tests`、`used 1..6`、md5 与 A/B 回归通过（按修复批次流程）。

## 7. 附加资源与产物
- N-26 plan：`plan/n26_channel_receive_optional_plan.md` §2.8、§3.3
- N-26 review：`issues/review/n26_channel_receive_optional_plan_review.md` C6
- N-26 实施记录：`scripts/n26_impl_result.md` §6 遗留 4
- 代码坐标：`src/CodeGen/StmtControl.cpp:712-720, 723-768, 770-781`
- 相关技能：`aura-channel-gc-root-and-compact-guard` §4.5–§4.8

---
**当前状态**：`2026-12-23` 登记，pending_fix（另立 CodeGen/GC 修复批次）
