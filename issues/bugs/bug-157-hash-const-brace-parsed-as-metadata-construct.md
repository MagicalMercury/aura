---
type: bug_report
module: src/Parser（ExprParser.cpp / DeclParser.cpp）
sub_module: `#name{` 元数据构造的前瞻判据
status:
  - fixed
severity:
  - high
discover_date: 2026-12-12
discovered_by: plan/COMPILER_ISSUES.md §3（外部 Linux Release 构建实测）+ Lead 本机复现
related_issues:
  - bug-118（同一报告的 §2 E3：解析失败后的级联放大）
tags:
  - parser
  - metadata
  - ambiguity
  - compile-time
  - diagnostics
---

# [x] bug-157 —— `#const N = 3` 之后的 `#N {` 被无条件当作元数据构造，合法代码解析失败

> **一句话摘要**：只要 token 流出现 `# IDENT {`，`parseHashExpr` 就无条件按元数据构造
> `#Tag{ f = v }` 解析，无法与「编译期常量引用 `#N` + 语句块 `{`」区分 ⇒
> `if a != #N { ... }` 这种完全合法的写法报 `expected '=' in metadata field (got ".")`。

## 1. 调研背景与发现

- **发现时间**：2026-12-12（`../../plan/done/COMPILER_ISSUES.md` §3 由外部 Linux 构建实测报告；Lead 用最小件本机复现）
- **触发场景**：编译期常量出现在**语句块前**的表达式位置——`if` / `while` 条件为编译期常量：
  ```aura
  #const N = 3
  fun main(io: Io) {
      let a = 1
      if a != #N { io.println("ne") } else { io.println("eq") }
  }
  ```
- **影响范围**：凡「`#CONST` 作为条件表达式的右操作数、紧跟 `{`」的**运行期**代码都编不过。
  因为是纯语法层歧义，加括号 `(#N)` 即可绕过——但用户不会预期要绕过。
- **旁证**：报告方项目 `ct_report` 已被迫在 `tables.aura` / `main.aura` 里加括号规避。

## 2. 根因分析（Root Cause Analysis）

### 2.1 代码路径追踪

- **Parser 端（语句/表达式位）**：`src/Parser/ExprParser.cpp:498-499`
  ```cpp
  if (peekAt(1).type == TokType::Identifier && peekAt(2).type == TokType::LBrace)
      return parseMetaSuffix(parseMetaConstructAfterHash(), hashTok);   // #X{...}
  ```
  只判「`#` + Identifier + `{`」就进构造分支，**不看 `{` 里面是什么**。
- **Parser 端（声明前缀位）**：`src/Parser/DeclParser.cpp:206` 同款无条件判据
  （声明位 `#N {` 较罕见，但判据应保持同源）。
- **构造本身**：`src/Parser/DeclParser.cpp:235-253` `parseMetaConstructAfterHash()`
  按 `IDENT = expr, ...` 循环 ⇒ 遇到 `io`（Identifier）后要 `=`，得到 `.` ⇒ 报
  `expected '=' in metadata field (got ".")`。
- **级联**：构造分支失败后 `parseBlock` 无法回到「`#N` 裸名 + 块」的解释，继续吐出
  `expected expression` / `expected '{' (got "else")`（见 bug-118 §1.3 同类问题）。

### 2.2 关键逻辑细节

- `#` 的其它形态都已单独分支且互不冲突：
  `#(` → EvalExpr（:480）、`#{` → EvalBlockExpr（:490）、`#f(` → 编译期调用（:501）、
  `#f<` → 泛型调用前瞻（:505）、裸名 → `MetaValueRefExpr`（:508）。
- **只有 `#name{` 这一格靠「后随 `{`」硬猜**。
- 真正的元数据构造形态是封闭的（`DeclParser.cpp:242-251`）：`{}` 或 `{ IDENT = expr, ... }`
  ⇒ 字段表前瞻可区分大部分形态。
- **但纯前瞻不够**：`if 1 != #N { }`（空块）会被前瞻误判成空构造 `#N{}`，
  `while a < #N { a = a + 1 }`（块首赋值）会被误判成字段表 ⇒ 还必须叠加**位置判据**（见 §5.1：
  `{` 是不是语句体由位置决定），这与 record 字面量已经采用的
  「`suppressNamedRecordLiteral_` + 前瞻」配对完全同构。

## 3. 影响范围（Scope）

- **受影响**：`if/while/for ... #CONST {`、`let x = #N { ... }` 等一切「`#名字` 后紧跟块」的合法代码。
- **不受影响**：真正的元数据构造 `#Column{ title = "x" }`、空构造 `#Tag{}`、`#(...)`、`#{...}`、
  `#f(...)`、裸 `#N`（不跟 `{`）。

## 4. 实测复现矩阵（Validation Matrix）

| 测试文件 | 测试场景描述 | 预期结果（修复后） | 当前实际结果（修复前） | 状态/备注 |
| :--- | :--- | :--- | :--- | :--- |
| `scripts/_ci_probe/p3_hash_const.aura` | `if a != #N { ... } else { ... }` | 编过，运行输出 `ne` | ❌ 3 条解析错误（首条误导） | 复现 |
| `scripts/_ci_probe/p3b_stmt_headers.aura` | `if` + `while a < #N { a = a + 1 }` + `for` + 第二个 `if` | 编过，输出 `3`/`1`/`2`/`good` | ❌ 7 条解析错误 | 复现（`while` 是层①决定性用例） |
| `scripts/_ci_probe/p3c_empty_block.aura` | `if 1 != #N { }`（**空块**） | 编过，输出 `ok` | ❌ 1 条 `expected '{' (got "io")`（`#N{}` 被当空构造吞掉） | 复现（纯前瞻救不了） |
| 同上（加括号 `(#N)`） | `if a != (#N) { ... }` | 编过 | ✅ 编过 | 绕过路径 |
| `#Column{ title = "x" }`（既有单测） | 真元数据构造 | 编过 | ✅ | 不误伤 |
| `#Tag{}`（空构造） | 空元数据构造 | 编过 | ✅ | **前瞻必须保留此形态** |
| `#N`（不跟 `{`） | 裸编译期常量 | 编过 | ✅ | 不误伤 |

## 5. 修复方案（Fix Plan）

> 2026-12-12 业主补充判据：「在 `{}` 内不可能出现 `#name{ Ident = xxx }`」——`{` 是不是**语句体**
> 由**位置**决定，不由 `{` 里有什么决定。项目里已有逐字同构的先例，必须复用。

- **修复位置**：`src/Parser/ExprParser.cpp:498-499`（主）；`src/Parser.h` + 五个语句头设置点（层①）；
  `src/Parser/DeclParser.cpp:206`（声明前缀位，**保持现状 + 注释说明**）。

### 5.1 层①：位置抑制（主判据）

- **先例**：`suppressNamedRecordLiteral_`（bug #5，`src/Parser.h:263-268`）——「语句头抑制」：
  `parseIfStmt` / `parseWhileStmt` / `parseForStmt` / `parseSyncForRest` / `else if`
  在**语句头表达式**位置置位，防止 `Ident { Ident =`（record 字面量体）与语句体同形
  （`used/5.aura` 的 `for v in ch26 { v26 = v }` 回归红线）。
- **做法**：同一批 save/restore 点对 `#name{` 也生效 ⇒ 语句头位置的 `#name` **一律**落回裸名。
- **配套前瞻**：`ExprParser.cpp:294-317` 里 record 字面量是「位置抑制 + 前瞻（`{ Ident =` / `{}`）」
  配对；`#name{` 分支（`:498`）只是**漏了这对门禁**，补齐即可。

### 5.2 层②：字段表前瞻（辅判据，兜底）

未被层①抑制时：`peekAt(3)==Identifier && peekAt(4)==Assign` 或 `peekAt(3)==RBrace` ⇒ 构造；
其余 ⇒ 裸名。**必须保留 `#Tag{}` 空构造**（`test_by_predicate.cpp` 的 `#H{}` 等十几处依赖）。

### 5.3 歧义残留：**预期归零**

- `#N {}`（空块）：纯前瞻会误判成空构造；层①在语句头拦下 ⇒ 正确。
- `#N { x = 5 }`（块首赋值）：纯前瞻会误判成字段表；层①拦下 ⇒ 正确。
- 实施后若仍有残留，必须列出「哪个语句的语句头没置位」，不得隐瞒。

### 5.4 声明前缀位

`DeclParser.cpp:206` 的 `t2 == LBrace` 只在**声明位置**触发（`#Tag{...}` 贴声明），
**不存在**「`#N` + 语句块」歧义 ⇒ 保持现状 + 加注释，不为对称乱改。

### 5.5 级联抑制

本 bug 修复后该用例不再报错，级联自然消失；**其它**解析失败仍会级联（属 bug-118 的 E3 条目，另案）。

## 6. 回归验证清单（Regression Checklist）

- [ ] `p3_hash_const.aura` 编过且运行输出 `ne`
- [ ] 元数据构造全量单测（`#Tag{...}` / `#Tag{}` / 注解器族）保持绿
- [ ] `aura_tests` 全量基线不下降
- [ ] `example/used/1-6.aura` 全量回归
- [ ] `example/test.aura` md5 不变

## 7. 附加资源与产物

- **复现目录**：`scripts/_ci_probe/`（`p3_hash_const.aura`）
- **来源报告**：`../../plan/done/COMPILER_ISSUES.md` §3

---

## 8. 修复记录（2026-12-12）

### 8.1 判据最终形态（两层，与 record 字面量逐字同构）

**层① 位置抑制（主）** —— 复用既有标志而不是另造一套。`suppressNamedRecordLiteral_`
（bug #5 的「语句头抑制」）**改名为 `inStmtHeaderExpr_`**，语义从「抑制具名 record 字面量」
泛化为「**语句头表达式位置**」：**一个位置概念，一个标志，两个消费者共读**。

```cpp
// ExprParser.cpp（parseHashExpr 内，`#name {` 分支）
if (peekAt(1).type == TokType::Identifier && peekAt(2).type == TokType::LBrace) {
    const bool lookaheadMetaField = peekAt(3).type == TokType::Identifier
                                 && peekAt(4).type == TokType::Assign;
    const bool lookaheadMetaEmpty = peekAt(3).type == TokType::RBrace;
    if (!inStmtHeaderExpr_ && (lookaheadMetaField || lookaheadMetaEmpty))
        return parseMetaSuffix(parseMetaConstructAfterHash(), hashTok);   // #X{...}
    // 否则落到下方 MetaValueRefExpr 分支：`#N` 是裸常量，`{` 是语句块
}
```

**为什么选「改名泛化」而不是新增 `suppressMetaConstruct_`**：位置是**同一个**位置
（`if`/`else if`/`while`/`for`/`sync for` 的头表达式），同一个位置上两个消费者都该被抑制。
两个标志会在五个置位点各写两遍 —— 漏写一个就产生半失效状态，正是本项目反复治的
「同一语义多处抄写」病。改名触及面已自查：3 个文件 6 个使用点（`Parser.h` 声明 +
`StmtParser.cpp` 五处 save/置位/恢复 + `ExprParser.cpp` 两个消费者），全部同批改完，
`grep suppressNamedRecordLiteral_` 在 `src/` 下已归零。

**层① 的五个置位点**（`StmtParser.cpp`，逐处 save/置位/恢复，防嵌套语句头污染）：

| # | 位置 | 行 |
| :--- | :--- | :--- |
| 1 | `parseIfStmt` 的 `condition` | `:96-101` |
| 2 | `parseIfStmt` 的 `else if` `condition` | `:107-112` |
| 3 | `parseWhileStmt` 的 `condition` | `:129-134` |
| 4 | `parseForStmt` 的 `iterable` | `:160-165` |
| 5 | `parseSyncForRest` 的 `iterable` | `:293-298` |

**层② 字段表前瞻（辅）**：`{ IDENT =`（字段表）或 `{}`（空构造）才算构造，其余落回裸名。
`peekAt(k)` 自带越界回落末位（`Parser.cpp:31-36`），无需另加边界判断。
**空构造 `#Tag{}` 保留**（`test_by_predicate.cpp` 的 `#H{}` 等依赖它）——既有测试全绿即为证。

**声明前缀位 `DeclParser.cpp:206`**：**保持现状**（未加层①/层②），并在该行加了注释说明
「声明位不存在 `#N` + 语句块歧义（语句块只在函数体内，走 `parseHashExpr`）」——
不为对称乱改（加了反而会把真构造误判成裸名）。

### 8.2 歧义残留：**归零**（逐条实测）

| 形态 | 无层①时会被前瞻误判成 | 实测结果 |
| :--- | :--- | :--- |
| `if a != #N { ... }` | 字段表（`{ io` 不是 `{ IDENT =`，其实前瞻也会落回裸名） | ✅ 编过，输出 `ne` |
| `if 1 != #N { }`（空块） | **空构造 `#N{}`** | ✅ 层①拦下，输出 `ok` |
| `while a < #N { a = a + 1 }` | **字段表**（`{ a =`） | ✅ 层①拦下，`a` 递增到 `3` |
| `for x in #N { }` | 空构造 | ✅ 单测 `HashConstInForAndSyncForHeaders` |
| `sync for y in #N { }` | 空构造 | ✅ 同上 |
| `let x = #Tag{ f = 1 }` | —（真构造） | ✅ 仍 `MetaConstructExpr` |

**没有发现仍残留的语句头**：五个置位点全部覆盖，且 `grep inStmtHeaderExpr_` 在
`StmtParser.cpp` 里恰好 15 行 = 5 组 save/置位/恢复。

### 8.3 探针实测（`scripts/_ci_probe/`，探针内容未改动）

```
p3_hash_const      → ne
p3b_stmt_headers   → ne / 3 / 1 / 2 / good      （简报漏写首个 `ne`：`if a != #N` 在 a=1 时成立）
p3c_empty_block    → ok
```
修复前分别是 3 条 / 7 条 / 1 条解析错误。

### 8.4 新增单测（`test/parser/test_parser_hash.cpp`，4 条；既有断言一条未改）

| 测试 | 锁什么 |
| :--- | :--- |
| `HashConstBeforeBraceParsesAsValueRef` | `if a != #N { }` ⇒ `#N` 是 `MetaValueRefExpr`、`{` 是空 `BlockStmt` |
| `HashConstWhileBlockFirstAssignNotFieldTable` | `while a < #N { a = a + 1 }` ⇒ 裸名 + 含 1 条语句的块（**层①决定性用例**） |
| `HashConstInForAndSyncForHeaders` | `for` / `sync for` 的 iterable 同款（补齐第 4、5 个置位点） |
| `RealMetaConstructUnaffectedByFieldLookahead` | `let x = #Tag{ f = 1 }` 仍解析成 `MetaConstructExpr`（层②不误伤） |

### 8.5 回归（真实输出）

- `aura_tests` **2061 / 2061 / 0**（2057 + 4）
- 产物 md5 基线 **22 / 22**
- `used/1..6` **6 / 6**
- `example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 不变

### 8.6 红线自查

1. **AST 形态与 Sema/CodeGen 消费零改动**：`MetaConstructExpr` / `MetaValueRefExpr` 结构未动，
   `git status` 不含 `src/Sema/`、`src/CodeGen/` 任何文件。
2. **既有 parser 断言一条未改**：`test/parser/test_parser_hash.cpp` 的 diff 只有**新增** 4 条测试
   （外加注释），既有 `TEST(ParserMeta, ...)` 一行未动。
3. **无回溯重解析**：判据只读 `peekAt`，不消费、不重放 token 流；`error()` 计数与 H-1 消费约定不变。
4. **禁碰清单**：`example/`、`scripts/_f15_md5/baseline.json`、`src/Module/`、`src/main.cpp`、
   `test/compile_time/` 均未改（`git status` 为证）。

---
**当前状态**：2026-12-12 **已修复**（两层判据：位置抑制 + 字段表前瞻；歧义残留归零）

## 9. 附：来源报告 §2 E3（「一个错误放大成 6 条」）是本 bug 的**症状**，已随之消失

`../../plan/done/COMPILER_ISSUES.md` §2 E3 描述的现象是「对 `#N {` 解析失败时连续输出 6 条
（`expected field name...` / `expected '='...` / `expected expression...` / `expected '}'...` /
`expected '{'...` / `expected declaration...`）」——**触发源就是本 bug**：那 6 条全是
「`#N` + 语句块被当元数据构造」之后的错误恢复残响。

**修复后实测**（2026-12-12，Lead 独立跑）：

| 探针 | 形态 | 级联条数 |
| :--- | :--- | :--- |
| `p3_hash_const.aura` | 报告原场景（`if a != #N { }`） | 修前 3 条 ⇒ **修后 0 条（编过）** |
| `scripts/_ci_probe/e3_meta_fail.aura` | `#Tag{ x = }` | **1 条** |
| `scripts/_ci_probe/e3_stmt_fail.aura` | `let x =` 悬空 initializer | **1 条** |
| 其它 5 种（类型缺类型 / `if { }` / `#Tag{}` 无声明 / 未闭合数组 / 未定义变量条件） | — | **各 1 条** |

⇒ **E3 不是独立缺陷**，无需另立条目或单独修「跳匹配 `}` 恢复」。
（报告 §2 E3 的「建议跳匹配 `}`」这一条因此不予采纳：症状已消除，改动错误恢复机制反而有回归风险。）
