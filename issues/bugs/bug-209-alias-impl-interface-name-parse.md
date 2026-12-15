---
type: bug_report
module: src/Parser（方法 / impl 声明接收者解析）
sub_module: `fun (self T impl lib.I)` 的 interface 名只收裸 Identifier，别名点号形态解析失败
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-12-15
related_issues:
  - bug-148
  - bug-171
tags:
  - parser
  - interface
  - cross-module
  - alias
  - impl
---

# [ ] bug-209 —— 别名 import 的接口名不能用于 impl 声明（`fun (self LSq impl lib.Shape)` 解析失败）

> **一句话摘要**：`import "lib.aura" as lib` 后，本地 record 用别名限定名实现导入接口
> （`fun (self LSq impl lib.Shape) area() -> int { … }`）在 Parser 就报
> `expected ')' after receiver (got ".")`——`impl` 后的接口名只接受**单个裸 Identifier**。

## 1. 调研背景与发现

- **发现时间**：2026-12-15（批 E1 跨模块 `[Interface]` 列表补测时，`scripts/_tmp/b25/e1y_alias.aura`）
- **触发场景**：E1 跨模块补测按 Lead 裁定测「import 的接口 + 跨模块 record」两种 import 形态。
  非别名形态 `fun (self LSq impl Shape)` 可用（e1y_plain 输出 `len1=1 | len2=2 | sum=13`）；
  别名形态 `fun (self LSq impl lib.Shape)` 解析失败。
- **影响范围**：凡想用别名 import 的接口做 `impl` 的跨模块实现都写不出来（只能改非别名 import
  或把接口声明拉到本模块）。与 bug-148（接口身份精确性）、bug-171（impl 方法单轨适配器）
  的跨模块面相邻，但本条只是 **Parser 语法缺口**。

## 2. 根因分析（Root Cause Analysis）

### 2.1 代码路径追踪

- **Parser**：`src/Parser/DeclParser.cpp:1039-1048` —— `fun (self User impl Greetable)` 的解析：
  ```cpp
  if (match(TokType::Impl)) {
      auto& implTok = consume(TokType::Identifier, "expected interface name after 'impl'");
      decl->implInterface = implTok.lexeme;
      if (match(TokType::Less)) { … 泛型实参 … }
  }
  ```
  只消费**一个** `Identifier`，不接受 `alias . Interface`（`lib` 后遇到 `.` 就走到
  `:1050 consume(TokType::RParen, "expected ')' after receiver")` 报错）。实跑报错：
  ```
  error: expected ')' after receiver (got ".")
  error: expected member name after '.' (got ".")
  error: expected '(' after method name (got ".")
  ```
- **接收者类型侧**：`self LSq` 是本地类型，能正常解析；坏点在 `impl` 后的接口名。
- **Sema / CodeGen 侧（后续面，供修复时一并核对）**：`implInterface` 目前按裸名存储/查表
  （`interfaceImplementations_` / `recordMethodIface_` / `hasIface` / 适配器名
  `safeName(record)+iface`）。若 Parser 开始接受 `alias.Interface`，需同步决定
  `implInterface` 的规范形态（裸名？`alias::Iface`？`aura_mod_x::Iface`？）以及
  `impl` 接口身份是否沿用 bug-148 的精确比较规则，避免把 `lib.Shape` 当本地 `Shape`。

## 3. 影响范围（Scope）

- **受影响**：别名 import 的接口（用户接口；内置接口如 `Stringer`/`Comparable` 不需限定名）在
  `fun (self T impl <限定名>)` 位置 ⇒ 解析失败。同类 `impl` 声明里的带点限定名都受影响。
- **不受影响**（实测对照）：
  - 非别名 import：`fun (self LSq impl Shape) area()` 正常（e1y_plain）；
  - 本模块接口 `fun (self Sq impl Shape)` 正常（E1 探针 e1a/e1b/e1c…）；
  - 本地 record impl 导入接口（非别名）正常（e1y_plain / e2e 的本地用户接口 Desc）。

## 4. 实测复现矩阵（Validation Matrix）

| 测试文件 | 测试场景描述 | 预期结果 | 当前实际结果 | 状态/备注 |
| :--- | :--- | :--- | :--- | :--- |
| `scripts/_tmp/b25/e1y_alias.aura` | 别名 import + 本地 record `impl lib.Shape` | 解析通过并按跨模块 impl 生成 | 3 条 Parser 报错（`expected ')' after receiver (got ".")` 等） | ❌ 复现（bug-209） |
| `scripts/_tmp/b25/e1y_plain.aura` | 非别名 import + 本地 record `impl Shape` | 通过 | `len1=1 \| len2=2 \| sum=13`，exit=0 | ✅ 不误伤 |
| `scripts/_tmp/b25/e2e.aura` | 非别名 import record + 本地**用户接口** `Desc` impl | 通过 | 输出 `d9`，exit=0 | ✅ 不误伤 |
| `scripts/_tmp/b25/e1x_alias.aura` | 别名 import；record/接口都来自 lib（无需 impl 本地） | 通过 | `len1=1 \| len2=3 \| sum=17`，exit=0 | ✅ 对照 |

## 5. 修复方案（Fix Plan）

> ⚠️ 本次仅登记，**不动代码**（Lead 裁定另立）。

- **方向**：Parser 的 `impl` 后接口名改为「可选的 `Identifier` 链（`.`/`::` 限定）」或复用
  `parseType` 的命名类型解析；Sema/ CodeGen 的 `implInterface` 规范化键（建议与 bug-148 的
  接口身份口径一致）——具体由后续修复批设计。
- **判据/回归**：别名 import impl 可用；非别名、本地 impl 与既有适配器名（bug-171 单轨）
  零漂移；`e1y_plain`/`e2e`/`e1x_*` 保持通过。

## 6. 回归验证清单（Regression Checklist）

- [ ] `e1y_alias` 编译通过并输出 `len1=1 | len2=2 | sum=13`
- [ ] `e1y_plain` / `e2e` / `e1x_alias` / `e1x_plain` 保持通过
- [ ] 本模块 `impl Shape` 与非别名 `impl Shape` 产物不变
- [ ] `aura_tests` 全量 + `used` 回归（Lead 跑）

## 7. 附加资源与产物

- **复现目录**：`scripts/_tmp/b25/`
  - `e1x_lib.aura`（`pub interface Shape` + `pub type Sq` + `pub fun (self Sq impl Shape) area()`）
  - `e1y_alias.aura`（别名 import + 本地 `LSq impl lib.Shape`）
  - 对照：`e1y_plain.aura`、`e1x_alias.aura`、`e1x_plain.aura`、`e2e.aura`

---
**当前状态**：`2026-12-15` 登记（pending_fix，待 Lead 安排）
