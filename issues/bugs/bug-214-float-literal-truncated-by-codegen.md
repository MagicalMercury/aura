---
type: bug_report
module: src/CodeGen（genFloatLiteral 用 std::to_string 只保留 6 位小数）
sub_module: float 字面量在代码生成阶段被截断/归零（`1e-7` ⇒ `0.000000`）⇒ `str(1.23456789012345)` 等复现失真
status:
  - fixed
severity:
  - high
discover_date: 2026-12-15
related_issues:
  - bug-213
tags:
  - codegen
  - float
  - literal
  - precision
---

# [x] bug-214 —— float 字面量在代码生成阶段被 `std::to_string` 截断为 6 位小数（`1e-7` ⇒ `0`）

> **一句话摘要**：`src/CodeGen/ExprGen.cpp:379-381` 的 `genFloatLiteral` 直接
> `return std::to_string(e.value);`（固定 6 位小数）。源码 `let a = 1.23456789012345`
> 生成 `double a = 1.234568;`；`let b = 1e-7` 生成 `double b = 0.000000;`（**直接变 0**）。
> **修复（批 F3 并入，2026-12-15，Lead 裁定）**：`genFloatLiteral` 改最短往返发射
> （`std::to_chars`，失败回退 `%.17g`；无 `.`/e 的最短文本补 `.0` 保 C++ 浮点字面量，
> 避免 `1.0 / 3.0` 退化为整数除法）；与 F3 的 `str(float)` 运行期格式（`runtime/builtin/string.cpp`
> `GcString::from(double)` / `append(double)`，`std::to_chars` 最短往返）同口径。
> 实测 `f3b`：`literal a=1.23456789012345 | literal b=1e-07`，与运行期解析路径一致。

## 1. 调研背景与发现

- **发现时间**：2026-12-15（批 F3 探针 `scripts/_tmp/b26/f3a.aura` / `f3b.aura`）
- **发现经过**：修完 F3（`str(float)` 改 `std::to_chars` 最短往返）后，探针里
  `str(1.23456789012345)` 仍输出 `1.234568`；查生成 C++ 发现字面量本身已变成 `1.234568`，
  与 `str` 无关。改用 `float("1.23456789012345")`（运行期解析）Output 正常往返。
- **触发场景**：
  ```aura
  fun main(io: Io) throws {
      let a = 1.23456789012345
      let b = 1e-7
      io.println("literal a=" + str(a) + " | parsed a=" + str(float("1.23456789012345")))
      io.println("literal b=" + str(b) + " | parsed b=" + str(float("1e-7")))
  }
  ```
- **实测输出（`scripts/_tmp/b26/f3b.aura`，F3 修后）**：
  ```
  literal a=1.234568 | parsed a=1.23456789012345
  literal b=0 | parsed b=1e-07
  ```
- **生成 C++ 证据**（`scripts/_tmp/b26/out_f3b/f3b.cpp:63-64`）：
  ```cpp
  double a = 1.234568;
  double b = 0.000000;
  ```

## 2. 根因分析（Root Cause Analysis）

- `src/CodeGen/ExprGen.cpp:379-381`：
  ```cpp
  std::string CodeGenerator::genFloatLiteral(const FloatLiteral& e) {
      return std::to_string(e.value);
  }
  ```
  `std::to_string(double)` 等价于 `printf("%f")`：固定 6 位小数。于是：
  - 小数位 > 6 的尾数被四舍五入（`1.23456789012345` ⇒ `1.234568`）；
  - 绝对值 < 5e-7 的数被截成 `0.000000`（`1e-7` ⇒ 0）；
  - 大数走定点展开（`1e21` ⇒ `1000000000000000000000.000000`，虽能往返但冗长）。
- 同类调用点：`src/CodeGen/DeclEnum.cpp:251` 的枚举关联值浮点字面量也走 `genFloatLiteral`
  （行 248-251），同一问题。
- 注意与 F3 的区别：F3 只改 `runtime/builtin/string.cpp` 的 `GcString::from(double)` /
  `append(double)`，**不改变生成产物**；本 bug 修 `genFloatLiteral` 会改变所有含 float
  字面量的生成 C++ 文本 ⇒ **md5 基线与 `example/used/6.aura` 的输出注释会受影响**
  （`used/6.aura` 是测试域，禁止修改，需 Lead 核对其期望/基线）。

## 3. 影响范围（Scope）

- **受影响**：所有含 float 字面量的 Aura 程序：小数位 > 6 的被截断；绝对值 < 5e-7 的
  （含 `1e-7` 这类科学计数法负指数）变成 0；枚举关联 float 值同理。
- **不受影响**：由运算/转换产生的 float 值（`0.1 + 0.2`、`float(s)`、`/` 等）——它们不经
  `genFloatLiteral`。`str(float)` 格式本身由 F3 修复（`std::to_chars` 最短往返）。

## 4. 实测复现矩阵（Validation Matrix）

| 测试文件 | 测试场景描述 | 预期结果（修复后） | 当前实际结果 | 状态/备注 |
| :--- | :--- | :--- | :--- | :--- |
| `scripts/_tmp/b26/f3b.aura` | `let a = 1.23456789012345; str(a)` | `1.23456789012345` | 修前 `1.234568`；修后 `literal a=1.23456789012345` | ✅ 已修 |
| `scripts/_tmp/b26/f3b.aura` | `let b = 1e-7; str(b)` | `1e-07` | 修前 `0`；修后 `literal b=1e-07` | ✅ 已修（不再归零） |
| `scripts/_tmp/b26/f3b.aura` | `float("1.23456789012345")` / `float("1e-7")` | 往返正确 | `1.23456789012345` / `1e-07` | ✅ 对照（运行期解析不走字面量路径） |

## 5. 修复方案（Fix Plan）

> **已按 Lead 裁定并入批 F3 落地（2026-12-15）—— 实际改动与验收见 §8。**

- **方向**：`genFloatLiteral` 改用与 F3 同源的**最短可往返**格式（`std::to_chars`，无格式
  参数；失败回退 `%.17g`），并在生成文本中保证 C++ 词法上是**浮点**字面量（实测：裸 `1`
  会让 `1.0 / 3.0` 退化成整数除法 `1 / 3` = `0` ⇒ 最短文本无 `.`/e 时补 `.0`，如 `7.0`；
  `1e-07`/`1e+21` 已含 e 不动）。注意 `-0.0`、`inf`、`nan` 的生成形式（Aura 字面量一般
  不会出现 inf/nan；`Lexer.cpp:238` 对 ERANGE 报 `floating point literal out of range`）。
- **判据**：`f3b` 输出 `literal a=1.23456789012345 | parsed a=1.23456789012345`、
  `literal b=1e-07 | parsed b=1e-07`；`CodeGen*` 相关单测全绿；含 float 字面量的
  md5 基线重新核对（Lead 执行）。
- **风险**：生成 C++ 文本对所有 float 字面量变化（如 `1.000000` ⇒ `1.0`），md5 基线大范围漂移；
  `DeclEnum.cpp:251` 枚举关联值同源。

## 6. 回归验证清单（Regression Checklist）

- [x] `scripts/_tmp/b26/f3b.aura` 两行输出均与解析路径一致
- [x] `str(int)` / `string` 字面量生成不回归；`CodeGen` 376/0、`CodeGenEnum` 41/0、`CodeGenEnumImport` 3/0、`CodeGenCrossModule` 31/0 全绿
- [ ] 含 float 字面量的 md5 基线、`example/used/6.aura` 由 Lead 复核（Lead 执行）

## 7. 附加资源与产物

- **复现目录**：`scripts/_tmp/b26/`
  - `f3a.aura`（F3 往返矩阵，`float("...")` 规避字面量截断）
  - `f3b.aura`（字面量 vs 运行期解析对照）
- **来源**：批 F3 探针实测

## 8. 修复记录（批 F3 并入，2026-12-15，Lead 裁定）

### 8.1 改动

| 文件:行 | 改动 |
| :-- | :-- |
| `src/CodeGen/ExprGen.cpp:7-13`（新 include）、`:19-42`（匿名 ns 新 `formatDoubleShortest`）、`:412-415`（`genFloatLiteral`） | 新增 `formatDoubleShortest(double)`：`std::to_chars` 无格式参数（最短往返），失败回退 `%.17g`；若 `std::isfinite` 且文本不含 `.`/`e`/`E` 则补 `.0`（保 C++ 浮点字面量，避免 `1.0/3.0` → 整数除法）。`genFloatLiteral` 改调用它（`std::to_string` 删除）。 |
| `src/CodeGen/DeclEnum.cpp:251` | 已走 `genFloatLiteral` ⇒ 枚举关联 float 值自动覆盖，未改该文件。 |
| `runtime/builtin/string.cpp:29-42`（顶部匿名 ns 新 `formatDoubleShortest`）、`:117-121`（`GcString::from(double)`）、`:515-519`（`GcString::append(double)`） | F3：`%.6g` 改 `std::to_chars` 最短往返（失败回退 `%.17g`）；`from`/`append` 共用同一 helper；`str(float)`/`s += float` 同口径（输出纯最短文本，不补 `.0`）。 |
| `test/rt/test_string_float_format.cpp`（新增 4 用例，suite `RtStringFormat`） | 关键值文本 + 往返、极端量级（1e-7/1e21/DENORM_MAX/DBL_MAX 等）、`0.3` 与 `0.1+0.2` 文本不同、`append(double)` 与 `from(double)` 一致。 |
| `test/codegen/test_codegen_optional_union.cpp:1033,1048` | 既有断言锁旧文本 `c = 7.000000;`（Lead 批准改）：改期望 `c = 7.0;`（最短往返 + 补 `.0` 保浮点）并同步注释。只动这一处断言。 |
| `READMEs/03-types.md` §3.1 | 新增「`float` ↔ 文本用最短可往返表示」说明（`str(float)`/`s += float`/字面量同口径，示例与「整数值不带 `.0`」注记）。`16-math-module.md` 未讲 `str`，未改。 |
| `builtins/builtin.aurai:7-9` | `str(x)` 注释补 float 最短往返说明。 |

### 8.2 关键实测（踩坑）

- **裸 `1` 不是安全的浮点发射**：第一版只做 `to_chars` 最短文本，探针 `f3a` 里
  `1.0 / 3.0` 变成 `(1 / 3)` ⇒ g++ 整数除法得 `0`（`check(io, 1.0 / 3.0)` 输出 `0`）。
  修后生成 `(1.0 / 3.0)`，输出 `0.3333333333333333`。`CodeGen` 侧补 `.0` 的判据只在
  `std::isfinite(val)` 且无 `.`/`e`/`E` 时生效。
- `str(float)` 保持纯最短文本（`str(1.0)`=`"1"`、`str(1e-7)`=`"1e-07"`），不补 `.0`；
  与 CodeGen 的差别仅在补 `.0`（C++ 词法需要），数值判据/回退逐字同源。
- `f3b` 生成码：`double a = 1.23456789012345;`、`double b = 1e-07;`。
- `f3a` 实跑：12 组值全部 `roundtrip=true`；`append=` 与 `concat=` 逐字一致；
  `1.0/3.0` = `0.3333333333333333`，`float("1.7976931348623157e308")` =
  `1.7976931348623157e+308`。

### 8.3 filter

`RtStringFormat` 4/0、`CodeGen` 376/0、`CodeGenEnum` 41/0、`CodeGenEnumImport` 3/0、
`CodeGenCrossModule` 31/0、`SemaNumeric` 13/0（测试总数 2128 → 2132：纯新增 4 个 rt 用例，
既有 CodeGen 用例数 376 未增删）。

### 8.4 备注

- md5 基线：所有含 float 字面量的生成 C++ 文本变化（如 `7.000000` ⇒ `7.0`、`1.000000` ⇒ `1.0`），
  由 Lead 复核/接受（D4 之后本来就在漂）。
- `example/used/6.aura` 未改（测试域禁改）；由 Lead 验证。

---
**当前状态**：`2026-12-15` 已修（批 F3 并入，随 Lead 复核/提交）
