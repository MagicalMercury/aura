---
type: bug_report
module: src/Parser（parseMethodDecl 的 receiver 泛型实参段）
sub_module: 嵌套类型实参作 receiver（`fun (self Stack<Array<int>>) m()`）⇒ 1 条根因 + 7 条级联噪音
status:
  - fixed
severity:
  - low
discover_date: 2026-12-13
discovered_by: 批 15（bug-197）核实「嵌套实参现状」时实测发现
fixed_date: 2026-12-13
fixed_by: 批 16（报 1 条可执行建议 + 吞掉整个 `<...>` 继续解析）
related_issues:
  - bug-197（同源探针：该批只处理「非形参的扁平实参名」；嵌套实参在 Parser 就被拦下，与本批无关）
tags:
  - parser
  - error-recovery
  - generic
  - receiver
---

# [x] bug-198 —— 嵌套类型实参作 receiver：Parser 报 1 条根因 + 7 条级联噪音

> **一句话摘要**：`fun (self Stack<Array<int>>) m()` 本应只报一条「实参名不合法」类诊断，
> 实际 `aurac` 报 **8 条** Parser 错误，后 7 条全是第一条的级联（错误恢复不跳到 `)`）。

## 0. 语义定论（业主 2026-12-13 追问后确认，**动手前必读**）

### 0.1 这个写法「本来就没有语义」

`fun (self Stack<Array<int>>) m()` 字面意思是：**只给「元素类型是 `Array<int>` 的 Stack」
这一个特化写 `m`**（`Stack<int>` / `Stack<string>` 都拿不到 `m`）。

跨语言对照：

| 语言 | 有「单方法特化」吗 | 形态 |
| :-- | :-: | :-- |
| **Rust** | ✅ 有 | `impl Stack<Vec<i32>> { fn m(&self) {} }`（concrete impl） |
| **C++** | ⚠️ 只能整体特化 | `template<> struct Stack<Array<int>> {...}`；**不允许**只特化一个成员函数 |
| **Swift** | ⚠️ 换写法 | `extension Stack where Element == [Int]`（用 `where` 约束，不是塞具体类型） |
| Kotlin / TS / Haskell | ❌ 无等价能力 | — |

**Aura 从未设计这条路** ⇒ 它不是「限制」，而是**没有定义的写法**。

### 0.2 用户 99% 是想写 `Stack<T>`

- 想让方法对**所有** `Stack` 可用 ⇒ **必须**写 `Stack<T>`（这才是常态需求）；
- 想让方法只对某个特化生效 ⇒ 才需要具体类型 —— 而 Aura 没有这个能力。

⇒ 写 `Stack<Array<int>>` 的人**多半是误以为「要把类型写具体」**。

### 0.3 因此本条的定论

| 项 | 定论 |
| :-- | :-- |
| 支持嵌套实参？ | **不支持，也不该支持**（无特化方法语义） |
| 期望几条诊断？ | **1 条** |
| 文案要求 | 必须**引导用户改写 `Stack<T>`**（这是本条的真正价值，不是「拦住非法输入」） |
| 根因 | `parseMethodDecl` 的 receiver 泛型段 `consume` 失败后**不返回 `nullptr`** ⇒ 上层没机会 `synchronize()` |

⚠️ **不要**把本条做成「实现嵌套实参支持」（那需要 `receiverTypeArgs: vector<string>` →
`vector<TypeExpr>` 的全链路升级，且语义仍未定义）。

## 1. 现象（实测，2026-12-13）

```aura
// scripts/_tmp/b15/c8_nested_arg.aura
type Stack<T> = { items: [T] }

fun (self Stack<Array<int>>) m() -> int { return 1 }

fun main(io: Io) { io.println("ok") }
```

`aurac` ⇒ `rc=1`，**8 条** error：

```
error: expected '>' after type parameters (got "<")          ← 根因
error: expected ')' after receiver (got "<")
error: expected member name after '.' (got "<")
error: expected '(' after method name (got ">")
error: expected parameter name (got ">")
error: expected ')' after parameters (got ">")
error: expected '{' (got ">")
error: expected declaration (got ">")
```

只有第 1 条对用户有意义，其余 7 条是恢复过程产生的噪音。

## 2. 根因

`Parser::parseMethodDecl`（`src/Parser/DeclParser.cpp:976-982`）的 receiver 泛型实参段：

```cpp
if (match(TokType::Less)) {
    do {
        auto& tp = consume(TokType::Identifier, "expected type parameter name");
        decl->receiverTypeArgs.push_back(tp.lexeme);      // 只收 Identifier
    } while (match(TokType::Comma));
    consume(TokType::Greater, "expected '>' after type parameters");
}
```

`Stack<Array<int>>` 的第一个实参名是 `Array`（Identifier ✓），但紧跟 `<` 而不是 `,`/`>` ⇒
`consume(TokType::Greater)` 报根因错误。**此后不跳到 receiver 的 `)`**，解析器继续按
「方法名 / 参数列表 / 方法体」消费剩余 token，逐段各报一条 ⇒ 级联。

## 3. 影响

- 诊断噪音：用户看到 8 条，真实原因只有第一条。
- **不是静默失效**：rc=1，编译器确实拒绝了这段源码（不会生成坏 C++）。
- 与 bug-197 无耦合：bug-197 处理的是「扁平但非形参」的实参名（`Stack<int>`），
  那类在 Sema 拦；嵌套实参在 Parser 就停下，**到不了 Sema**。

## 4. 修复方向（建议）

在 receiver 泛型实参段失败后做**局部错误恢复**：跳到接收者的 `RParen` 再继续，
而不是让后续解析段各自踩空。例如：

```cpp
if (match(TokType::Less)) {
    do { ... } while (match(TokType::Comma));
    if (!check(TokType::Greater)) {
        error("expected '>' after type parameters");
        while (!atEnd() && !check(TokType::RParen) && !check(TokType::Greater)) advance();
        match(TokType::Greater);
    } else advance();
}
```

⚠️ 动这条前要确认「嵌套实参是否**应该**支持」：若打算让 `Stack<Array<int>>` 合法（即把
`receiverTypeArgs` 从 `vector<string>` 升级成 `vector<TypeExpr>`，与 `implTypeArgs` 同形态），
那本条应改成「功能实现」而不是「错误恢复」。当前 `bug-197` 的裁定是**不支持特化 receiver**，
但**嵌套的形参实参**（如 `Stack<Box<T>>`）是另一件事，需要单独定语义。

## 5. 备注

- 优先级低：实践中没人这么写，且不影响正确性（rc=1）。
- 发现场景：批 15 的 bug-197 修复记录 §5.5 明确要求「一并核实嵌套实参现状」，
  实测后登记本条，未在批 15 内修（属 Parser 错误恢复，与 Sema 收紧不同域）。

---

## 7. 修复记录（2026-12-13，批 16）

### 7.1 语义前提（§0 已裁定，本批不再讨论）

**不支持嵌套，也不该支持**。本批做的不是「实现嵌套实参」，而是：
**8 条垃圾 → 1 条能看懂的话，且引导用户改写 `Stack<T>`**。验收口径按此。

### 7.2 根因（补一个批 15 没写到的关键点）

§2 写了「`consume` 失败不中断 ⇒ 级联」，但**改法不能简单地 `return nullptr`**：

| 调用方 | `parseDecl()` 返回 nullptr 时 | 后果 |
| :-- | :-- | :-- |
| `Parser::parse()`（`Parser.cpp:123-133`） | **自带恢复循环**（跳到下一个 `Fun`/`Let`/`Type`/…） | 安全 |
| `Parser::parseAurai()`（`:141-151`） | **没有任何 else 分支**，直接 `while (!atEnd())` 继续 | 若 token 未前进 ⇒ **死循环** |

`parseAurai()` 用于 `.aurai`（`builtins/*.aurai` 走它）⇒ 在这里 `return nullptr` 而 token
停在原地会让内置库解析挂死。`Parser::synchronize()`（`Parser.cpp:85`）只有 `parseBlock()` /
`parseQuoteBlock()` 会调，**顶层声明循环不走它**。

⇒ 改法选「**报一条 + 吞掉整个 `<...>`（含嵌套）+ 继续正常解析**」：
token **必然前进**，本条声明仍能解析完，既不级联、也不触碰任何恢复机制。

### 7.3 改动（**只改 receiver 那一段**）

`src/Parser/DeclParser.cpp` 的 `parseMethodDecl`，原 6 行替换为：

```cpp
if (match(TokType::Less)) {
    bool wellFormed = true;
    do {
        if (!check(TokType::Identifier)) { wellFormed = false; break; }
        auto& tp = advance();
        decl->receiverTypeArgs.push_back(tp.lexeme);
    } while (match(TokType::Comma));
    // 拿到名字后若不是 `,`/`>`（典型：`Array<int>` 的 `<`）⇒ 嵌套/畸形实参
    if (wellFormed && !check(TokType::Greater)) wellFormed = false;
    if (!wellFormed) {
        error("receiver type arguments must be type parameter names (e.g. '"
              + decl->receiverType + "<T>'), not a concrete type; write '"
              + decl->receiverType + "<T>' to define a method for all '"
              + decl->receiverType + "' instantiations");
        int depth = 1;                      // 进入时已消费外层 '<'
        while (!atEnd()) {
            if (check(TokType::Less)) { ++depth; advance(); }
            else if (check(TokType::Greater)) { --depth; advance(); if (depth == 0) break; }
            else if (check(TokType::RParen) || check(TokType::LBrace) || check(TokType::Semicolon))
                break;                      // 不吞过接收者边界（畸形输入如漏写 '>'）
            else advance();
        }
        decl->receiverTypeArgs.clear();     // 别把半截名字留给 Sema ⇒ 否则 bug-197 再报一条（2 条）
    } else {
        advance();                          // 消费配对的 '>'
    }
}
```

三个设计点：

1. **`decl->receiverTypeArgs.clear()`** —— 若保留已读到的 `Array`，Sema 的 bug-197 判据
   会再报一条 `not an instantiation ('Stack<Array>')` ⇒ **变 2 条**。清空是「一条诊断」的必要条件。
2. **深度计数吞 token** —— 不止「跳到 `)`」，而是按 `<`/`>` 层数精确配对，
   三层嵌套 `Stack<Array<Array<int>>>` 也能一次吞干净（实测 1 条）。
3. **`RParen`/`LBrace`/`Semicolon` 边界保护** —— 畸形输入（如漏写 `>`）时不被吞过头，
   留给既有的 `consume(RParen)` 报。

### 7.4 `impl` 那段为什么一个字都没动（红线 §2.4）

`parseMethodDecl` 里紧随其后有**另一个** `match(TokType::Less)`（`impl` 之后、接口实参）：

```cpp
if (match(TokType::Impl)) {
    ...
    if (match(TokType::Less)) {   // ← 这里允许**具体类型**！
```

`fun (self Point impl Comparable<Point>)` 的 `<Point>` 是**接口的类型实参**，
**允许且必须允许**具体类型。本批只改了 receiver 那一段，`impl` 段字符未动 ——
单测 `ParserDecl.ImplTypeArgsAllowConcreteType` 锁死（断言 `implTypeArgs.size()==1`），
另有探针 `scripts/_tmp/b16/n5_impl_concrete_arg.aura` ⇒ `rc=0 / cpp=True`。

### 7.5 验收（8 → 1，且不是特判 `Array`）

| 探针 | 形态 | 修前 | 修后 |
| :-- | :-- | :-- | :-- |
| `scripts/_tmp/b15/c8_nested_arg.aura` | `Stack<Array<int>>` | **8 条** | **1 条** |
| `scripts/_tmp/b16/n1_array_string.aura` | `Stack<Array<string>>` | — | **1 条** |
| `scripts/_tmp/b16/n2_box_int.aura` | `Stack<Box<int>>`（用户泛型） | — | **1 条** |
| `scripts/_tmp/b16/n3_double_nested.aura` | `Stack<Array<Array<int>>>`（三层） | — | **1 条** |
| `scripts/_tmp/b16/n4_map_flat.aura` | `Map<string, int>`（**扁平**具体实参，不是嵌套） | — | **1 条**（由 bat-15 的 bug-197 Sema 判据拦，Parser 不介入）→ 见 §7.7-1 |
| `scripts/_tmp/b16/n5_impl_concrete_arg.aura` | `fun (self Point impl Cmp<Point>)` | rc=0 | **rc=0 / cpp=True** |
| `scripts/_tmp/b16/n6_legal_forms.aura` | `Stack<T>` + `Pair<A,B>` 组合 | — | **rc=0，跑到可执行输出 `10`** |

`c8_nested_arg` 修后完整 stderr（原文）：

```
error: receiver type arguments must be type parameter names (e.g. 'Stack<T>'), not a concrete type; write 'Stack<T>' to
  --> scripts\_tmp\b15\c8_nested_arg.aura:5:22
5 | fun (self Stack<Array<int>>) m() -> int { return 1 }
   |                      ^
```

`aurac rc=1`、`cpp produced: False`（CodeGen 前停下 ⇒ g++ 根本不会被调用）。

全量：`aura_tests` **2106/2106/0**（2096→2102→2106，本批新增 4 条）；`used/1..6` **6/6**；
`xm` **114**；`ct_s_main` **9**；`u_l1_view_param` 105 / `b171_iface_direct` 11 /
`u_l1_builtin_iface` 5 / `ct181_gb_any_param_list` 21 / `u_l6_let_fn` 5 / `ct_h_any_return` 5；
批 15 回归 `boundary5` 1 条 196、`boundary6` 1 条 197；批 13/14 回归各 1 条；
`lead_md5_verify.py` **pass=17 fail=5** 且 5 条 `got` 逐字不变；`example/test.aura` md5 未变。

### 7.6 §2.3「同一函数内其它 consume 点」核查结论（**未扩大改动，回报请示**）

扫了 `parseMethodDecl` 全函数（`DeclParser.cpp:960-1051`）里其它「consume 失败后继续跑」的点：

| 位置 | 现状 | 本批处理 |
| :-- | :-- | :-- |
| `receiverName`（`:966`）、接收者类型（`:970`） | `consume(Identifier)` 失败仍继续 | **未改** |
| `impl` 接口名（`:988`）、`implTypeArgs`（`:990-995`） | 同上；且此处**必须允许**具体类型 | **未改**（红线） |
| 方法名（`:1002` `consumeMemberName`）、`(`（`:1019`）、参数表、`)`（`:1023`） | 同上 | **未改** |
| 返回类型（`:1032`）、方法体（`:1048`） | 同上 | **未改** |

**为什么不动**：这些点若要「失败即中止」，就要同时解决「中止后 token 停在哪」的问题，
而 `parseAurai()` 没有 nullptr 恢复（§7.2）⇒ 每改一处都要配一次定向吞 token，
**牵连面大且没有实测到的级联案例**。按简报 §2.3「成本低才一并修，否则回报」处理 ——
本批只修实测复现的那一处。

### 7.7 遗留

1. **`n4` 的 197 文案精度**：`Map<string, int>` 命中 bug-197 判据时，文案是
   `not an instantiation ('Map<string>')` —— 只显示**第一个**坏实参，不是完整的 `Map<string, int>`。
   根因在 `DeclChecker.cpp` 的 197 诊断拼串处（`recvBase + "<" + badArg + ">"`）。
   ⚠️ **本批改动面限定 `src/Parser/`（简报红线 #9）⇒ 未越界修改**，留作后续小改。
2. **附带发现并登记 bug-199**：`fun (self Pair)`（**省略** receiver 泛型实参）配
   `type Pair<A,B>` ⇒ Sema 放行、CodeGen 生成缺模板实参的 `Pair::plain()` ⇒ g++ 13+ 条。
   这是批 15 那个 receiver 收紧判据的**第三个缺口**（196 接口 / 197 错实参 / 199 无实参）。
   发现方式：本批写「合法形态」反控探针时误写出来的，最小复现后登记。
3. **单测抓不到这类缺陷**：`compileSource` 只生成 C++ 文本、不调 g++ ⇒ 「产物坏」类缺陷
   在 `aura_tests` 里永远绿。判据必须跑到 g++ 链接完成（bug-196 / bug-197 / bug-199 三例）。
