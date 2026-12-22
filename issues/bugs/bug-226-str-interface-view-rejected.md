---
type: bug_report
module: src/Sema（str 内置检查）+ src/CodeGen（str 生成）
sub_module: `str(接口视图)` 被拒：`'str' expects a scalar, 'string', or a type implementing 'Stringer' (got 'interface Shape')`，无替代格式化入口
status:
  - researching
severity:
  - low
discover_date: 2026-12-22
related_issues:
  - bug-148（跨模块接口身份，已修）
  - bug-192（接口视图擦除 thunk 的 GC 对象，相关接口视图族）
tags:
  - sema
  - codegen
  - interface-view
  - str
  - design-pending
---

# [ ] bug-226 —— `str(接口视图)` 被拒，无替代格式化入口

> **一句话摘要**：record 实现接口后，把 record 绑定到接口视图 `v: Shape = q`，再 `str(v)` 会报 `'str' expects a scalar, 'string', or a type implementing 'Stringer' (got 'interface Shape')`；接口视图没有按底层 impl 的 `to_string` 分发的入口。业主裁定（2026-12-22）：先登记 bug，等待设计。

## 1. 调研背景与发现
- 发现时间：2026-12-22（FC4 待裁定项 ⑥，业主裁定：立 bug，等待设计）。
- 触发场景：FC4 探针 `scripts/fc4_repro/17_str_iface_view/str_view.aura`：
  ```aura
  interface Shape { area() -> int }
  type Sq = { s: int }
  fun (self Sq impl Shape) area() -> int { return self.s * self.s }
  fun main(io: Io) {
      let q: Sq = { s = 2 }
      let v: Shape = q
      io.println(str(v))     // ← 'str' expects ... (got 'interface Shape')
  }
  ```
- 影响范围：接口视图值的字符串化；与接口视图的运行时/适配器模型相关。

## 2. 根因分析
### 2.1 代码路径追踪
- **Sema**：`str` 内置检查只识别标量/`string`/实现 `Stringer` 的 record/内置值类型与 enum 等；`InterfaceSemType` 不在白名单，落到 `src/Sema/Checker/CallInfer.cpp` 的 `str` 参数检查报错（探针输出：`'str' expects ... (got 'interface Shape')`）。
- **CodeGen**：`src/CodeGen/ExprCall.cpp` 的 `str` 分支没有接口视图按底层 impl 的 `to_string` 分发路径。
- 接口视图是值视图（含 `self` 指针），运行期可拿到底层对象，但“接口方法到 `to_string` 的适配器选择/空实现处理”尚未设计。

### 2.2 关键逻辑细节
- 直接调用具体 record 的 `str(q)`（Sq 若实现 Stringer）可用；转成接口视图 `v: Shape` 后行为丢失。
- 目前也没有不依赖 `Stringer` 的接口视图格式化入口。

## 3. 影响范围
- 所有把 record 赋给接口视图后调用 `str(view)` 的程序。
- 仅影响格式化路径；接口视图作为值传递/调用方法不受影响。

## 4. 实测复现矩阵
| 写法 | 当前结果 | 期望 | 判定 |
| --- | --- | --- | --- |
| `let q: Sq = ...; let v: Shape = q; str(v)` | 编译错误 `'str' expects ... (got 'interface Shape')` | 按设计支持或给文档化替代入口 | ❌ |
| 直接对具体 record 调用 `str`（实现 Stringer） | 正常 | 正常 | ✅ |

## 5. 修复方案
- 业主裁定（2026-12-22）：先登记 bug，等待设计；本批不实现。
- 设计时需定：
  1. `str(接口视图)` 是否按底层对象实际实现的 `Stringer` 适配器动态分发（要处理未实现 Stringer 的接口视图）；
  2. 运行期接口视图的适配器/方法表如何取得 `to_string`；
  3. 若不做能力，文档是否明确限制并给替代写法。

## 6. 回归验证清单
- [ ] 设计确定后补 Sema/CodeGen 测试覆盖接口视图 `str`。
- [ ] 具体 record 的 `str`/Stringer 路径不回归。
- [ ] 接口视图方法调用与 GC 行为不回归。

## 7. 附加资源与产物
- 探针：`scripts/fc4_repro/17_str_iface_view/str_view.aura`
- 计划条目：`plan/fc4_fix_plan.md` §4 ⑥

---
**当前状态**：`2026-12-22` 已登记，researching（等待设计）
