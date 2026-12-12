---
type: bug_report
module: src/Parser / src/AST / src/Sema / src/CodeGen（方法声明通道）
sub_module: 方法的**显式类型参数表** `fun (self Rec) m<T>(...)` 整条通道缺失
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-12
discovered_by: 业主指出（「泛型函数这个限制我解禁了，泛型方法忘了解吗」）；Lead 复核确认
related_issues:
  - feature-21 Phase 3（L1）—— 显式泛型表 `fun id<T, U>(...)` 的解禁，当时只做了顶层函数与 `#fun`
tags:
  - parser
  - ast
  - sema
  - codegen
  - generics
  - method
---

# [x] bug-161 —— 方法的显式类型参数表从未解禁（函数侧已解禁，方法侧整条通道缺失）

> **一句话摘要**：`fun firstOf<T>(a: T, b: T) -> T` 可用（feature-21 Phase 3 L1 解禁），
> 但同形的方法 `fun (self Box) m<T>(s: Show, x: T)` 在**解析器**就报
> `expected '(' after method name (got "<")` —— 因为 `parseMethodDecl` 从不解析方法名后的 `<T>`，
> 且 `MethodDecl` **根本没有 `typeParams` 字段**。

## 1. 调研背景与发现

- **发现时间**：2026-12-12
- **触发场景**：Lead 在 bug-159/160 的「泛型形态排查」中写了
  `pub fun (self Box) give_gen<T>(s: Show, x: T) -> string`，报
  `expected '(' after method name (got "<")`，**一度误判为「语言不支持泛型方法」**。
  业主指出「泛型函数这个限制我解禁了，泛型方法忘了解吗」⇒ Lead 复核后确认**是遗漏**。
- **实测对照**（同一台机器、同一 HEAD）：

  | 写法 | 结果 |
  | :--- | :--- |
  | `fun firstOf<T>(a: T, b: T) -> T { return a }` | ✅ 编过，生成 `template<typename T> T firstOf(T a, T b)` |
  | `fun (self Box) give_gen<T>(s: Show, x: T) -> string` | ❌ `expected '(' after method name (got "<")` |
  | `fun (self Box) give_gen(s: Show, x: <T>) -> string`（**参数类型引入**的等价写法） | ✅ 编过，输出 `A(1)/3` |

- **影响范围**：只能用「参数类型引入」的隐式写法表达泛型方法；想写显式 `<T>` 就不行。
  语义上二者大多等价，但**显式形态是已解禁的语言特性**，方法侧缺席属实现遗漏（不是设计取舍）。

## 2. 根因分析（Root Cause Analysis）

### 2.1 代码路径追踪

- **函数侧（已解禁）**：`src/Parser/DeclParser.cpp:741-745`
  ```cpp
  // feature-21 Phase 3（L1）：可选显式泛型表 `fun id<T, U>(...)`。
  parseOptionalTypeParams(decl->typeParams);
  [[maybe_unused]] TypeParamScope typeScope(*this, decl->typeParams);
  consume(TokType::LParen, "expected '(' after function name");
  ```
- **方法侧（缺失）**：`src/Parser/DeclParser.cpp:978-986`
  ```cpp
  auto& nameTok = consumeMemberName();
  decl->name = nameTok.lexeme;
  if (decl->name == decl->receiverType) decl->isConstructor = true;
  consume(TokType::LParen, "expected '(' after method name");   // ← 直接吞 '('，没有 <T> 分支
  ```
- **AST 侧**：`src/AST/Stmt.h:670-681` `MethodDecl` 只有 `receiverTypeArgs`（**接收者**的泛型参数，
  如 `fun (self Stack<T>)` 的 `T`），**没有方法自己的 `typeParams`**。
- `parseOptionalTypeParams` 全仓只有 2 个调用点：`DeclParser.cpp:414`（`#fun`）与 `:744`（普通函数）。

### 2.2 关键逻辑细节

- **`receiverTypeArgs` ≠ `typeParams`**：前者来自接收者类型（`Stack<T>`），后者是本方法独立引入的
  类型变量（`m<T>`）。两者语义不同，**不能复用同一字段**（否则 `fun (self Stack<T>) m<U>` 无法区分）。
- CodeGen 侧方法生成（`DeclFun::genMethodDecl`）**已经在用模板前缀**（接收者泛型：`template<typename T>`，
  见 `DeclGen.cpp:181` 注释「类内函数模板声明 template<...> 前缀（与定义侧 genMethodDecl 对齐）」）
  ⇒ 方法级类型参数只需**并入同一模板参数表**，机制上是通的。
- 因此本 bug 的边界是「整条通道缺失」，不是「语义不支持」。

## 3. 影响范围（Scope）

- **受影响**：任何想用显式 `<T>` 声明泛型方法的代码（解析期就失败，无降级）。
- **不受影响**：用「参数类型引入」（`x: <T>`）写的泛型方法（等价写法，当前可用）；
  接收者泛型方法 `fun (self Stack<T>)`（`receiverTypeArgs` 已有通道）。

## 4. 实测复现矩阵（Validation Matrix）

| 测试文件 | 测试场景描述 | 预期结果（修复后） | 当前实际结果（修复前） | 状态/备注 |
| :--- | :--- | :--- | :--- | :--- |
| `scripts/_tmp/t7/fn.aura` | 顶层 `fun firstOf<T>(a: T, b: T)` | 编过 | ✅ 编过（对照组，已解禁） | 不误伤 |
| `scripts/_ci_probe/t6_lib.aura` 的 `give_gen<T>` 形态 | 方法 `fun (self Box) give_gen<T>(...)` | 编过，`b.give_gen(a, 3)` ⇒ `A(1)/3` | ❌ `expected '(' after method name (got "<")` | 复现 |
| `scripts/_ci_probe/t6_*`（`x: <T>` 隐式写法） | 参数类型引入的泛型方法 | 编过 | ✅ `A(1)/3` | 现有替代路径 |

## 5. 修复方案（Fix Plan）

1. **AST**：`MethodDecl` 新增 `std::vector<std::string> typeParams`（**不复用** `receiverTypeArgs`），
   并补进 `clone()`。
2. **Parser**：`parseMethodDecl` 在 `consumeMemberName()` 之后、`consume(LParen)` 之前插入
   ```cpp
   parseOptionalTypeParams(decl->typeParams);
   [[maybe_unused]] TypeParamScope typeScope(*this, decl->typeParams);
   ```
   （与函数侧 `:741-745` 逐字同构；`TypeParamScope` 必须覆盖参数/返回类型与方法体的解析。）
3. **Sema**：方法签名解析与方法体作用域把 `decl.typeParams` 纳入（对齐 `FunDecl::typeParams` 的既有处理；
   注意方法还有 `receiverTypeArgs`，两者**都**要进作用域）。
4. **CodeGen**：`genMethodDecl` 的 `template<...>` 前缀把「接收者泛型」与「方法泛型」**合并**
   （去重同名参数），并确认调用点 `b.m(...)` 的实参顺序与模板推导正常。
5. **文档**：`READMEs/07-methods-interfaces.md`（方法定义语法）补一句「方法可带显式泛型表
   `fun (self Rec) m<T>(...)`，语义同 §6.2 泛型函数」。
6. **单测**：parser 级（AST 里 `typeParams` 正确）+ codegen 级（生成 `template<typename T>` 前缀）各一条。

## 6. 回归验证清单（Regression Checklist）

- [ ] `fun (self Box) give_gen<T>(s: Show, x: T)` 编过并正确运行
- [ ] 接收者泛型方法 `fun (self Stack<T>)` 不受影响（产物 md5 22/22）
- [ ] 隐式写法 `x: <T>` 仍可用
- [ ] `aura_tests` 基线不降、`used/1..6` 6/6、md5 22/22

## 7. 附加资源与产物

- **对照探针**：`scripts/_tmp/t7/fn.aura`（函数侧 ✅）
- **复现探针**：`scripts/_ci_probe/t6_lib.aura`（把 `give_gen` 改回 `<T>` 形态即复现）

---
**当前状态**：2026-12-12 **已修复**（AST/Parser/Sema/CodeGen 四层打通 + README + 单测）

---

## 8. 修复记录（2026-12-12）

### 8.8 留档：这条通道曾被误判为「语言不支持」

Lead 在 T5 的提交信息里写过「泛型方法 `fun (self Box) m<T>(...)` 语言不支持」，**业主当场纠正**：
泛型函数这个限制早在 feature-21 Phase 3（L1）就解禁了，方法侧只是**忘了解禁**。
⇒ 结论：这是**实现遗漏**，不是设计取舍。本条留档，避免以后再被当成「既定限制」而放过。

（旁证：本批改动全部是「把函数侧已有的机制补到方法侧」—— 没有一处需要新语义设计。）

### 8.1 根因（四层缺口，逐层实测）

| 层 | 缺口 | 位置 |
| :--- | :--- | :--- |
| AST | `MethodDecl` 只有 `receiverTypeArgs`（接收者泛型），**没有**方法自己的 `typeParams` | `src/AST/Stmt.h:670` 邻域 |
| Parser | `parseMethodDecl` 在 `consumeMemberName()` 之后**直接** `consume(LParen)`，从不解析 `<T>` | `src/Parser/DeclParser.cpp:978-986` |
| Sema | 方法声明作用域不注册方法泛型 ⇒ 参数/返回类型里的 `T` 会被当未定义类型 | `DeclChecker.cpp` 的 `MethodDecl` 分支 |
| （CodeGen） | **不需要改** —— 既有 `collectMethodTParams` 机制已经能扫出方法泛型并生成成员模板前缀 | — |

### 8.2 改动

| 文件 | 位置 | 意图 |
| :--- | :--- | :--- |
| `src/AST/Stmt.h` | `MethodDecl`（`receiverTypeArgs` 之后）+ `clone()` | 新增 `std::vector<std::string> typeParams`，注释写明与接收者泛型是**两个独立集合** |
| `src/Parser/DeclParser.cpp` | `parseMethodDecl`（`consumeMemberName()` 之后、`consume(LParen)` 之前） | 插入 `parseOptionalTypeParams(decl->typeParams)` + `TypeParamScope`，与函数侧 `:742-745` 逐字同构 |
| `src/ASTPrinter.cpp` | `MethodDecl::print` | 名字后输出 `<T, U>`（与接收者泛型分列） |
| `src/Sema/Checker/DeclChecker.cpp` | `MethodDecl` 声明分支 | 泛型名进 `Function` 作用域（照抄函数侧注册顺序）+ `sym.typeParams = m->typeParams` |
| `READMEs/07-methods-interfaces.md` | §7.1 末尾 | 新增「方法可以带自己的显式类型参数」小节 + 接收者/方法两个泛型集合的说明 |
| `test/parser/test_parser_decl.cpp` | `MethodGenericReceiver` 之后 | 2 条 parser 用例 |
| `test/codegen/test_codegen_generic.cpp` | `GenericTemplateGenerated` 之后 | 2 条 CodeGen 用例 |

### 8.3 红线 1 证明：`receiverTypeArgs` 与 `typeParams` 共存

探针 `scripts/_tmp/t6/d_coexist.aura`：
```aura
type Stack<T> = { items: [T], top: int }
fun (self Stack<T>) Stack(n: int) { self.top = n }
fun (self Stack<T>) pair<U>(x: U) -> U { return x }
// main: let s: Stack<int> = Stack(1); io.println(str(s.pair(9)))
```
运行输出 **`9`**，产物（`d_coexist.cpp`）：
```cpp
template<typename T>              // ← 类模板：接收者的 T
struct Stack : aura_rt::GcObject {
  template<typename U>            // ← 成员模板：方法自己的 U（两层前缀，互不覆盖）
  U pair(U x);
```
⇒ 两个字段各管一路，**没有塞进同一字段**（红线 1 达成）。

### 8.4 三件验收探针

| 探针 | 覆盖 | 实际输出 |
| :--- | :--- | :--- |
| `a_explicit`（`fun (self Box) twice<T>(x: T) -> T`） | **本 bug 主验收** | **`42`** |
| `b_implicit`（`give_gen(s: Show, x: <T>)`） | 隐式写法不退化 | **`A(1)3`** |
| `c_receiver`（`type Box<T>` + `fun (self Box<T>) Box(x: T)`） | 接收者泛型不受影响 | **`5`** |
| `d_coexist`（`Stack<T>` + 方法 `pair<U>`） | 红线 1 共存证明 | **`9`** |

跨模块对照（全跑）：`t3s_main` → `A(1)`、`t5_main` → `A(1)`、`t6_main` → **`A(1)/3`**（隐式写法的跨模块版，与简报期望值一致）、`e5_main` → `A(1)`、`e4_main` → `7`。

### 8.5 新增单测（4 条；既有断言零改动）

| 测试 | 断言要点 |
| :--- | :--- |
| `ParserDecl.MethodExplicitTypeParams` | `m<T, U>(x: T)` ⇒ `typeParams == {T,U}` 且 `receiverTypeArgs` 为空 |
| `ParserDecl.MethodReceiverAndOwnTypeParamsCoexist` | `fun (self Stack<T>) pair<U>` ⇒ `receiverTypeArgs == {T}` **且** `typeParams == {U}` |
| `CodeGen.MethodExplicitTypeParamsEmitMemberTemplate` | header 含 `template<typename T>` + `T twice(T x);` |
| `CodeGen.MethodReceiverAndOwnTypeParamsCoexist` | header 含 `U pair(U x);`（成员模板层） |

### 8.6 回归（真实输出）

- `aura_tests` **2072 / 2072 / 0**（2068 + 4）
- 产物 md5 基线 **22 / 22**（接收者泛型既有产物零漂移的硬证据）
- `used/1..6` **6 / 6**
- `example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 不变

### 8.7 偏差与遗留

1. **CodeGen 零改动**（简报 Step 5 预期要「合并模板前缀」，实测既有机制已足够）——
   产物显示类模板 T 与成员模板 U 天然分成两层前缀，不需要合并。这是**比预期更浅**，如实记录。
2. **`compileSource` 测试框架的 `unit.impl` 里看不到方法定义体**（只看到 `Box::_desc` 等）——
   既有 411 个 `compileSource` 用例同样只断言 header，故新增的 CodeGen 单测按同一惯例只断言 header；
   **定义侧前缀与运行结果由端到端探针覆盖**（`a_explicit.cpp` 实测有
   `template<typename T>` + `T Box::twice(T x) {`，且运行输出 42）。此处差异未深究（不影响本 bug 判据），
   如需彻查应单独立项（疑与测试框架的 `generate` 参数形态有关）。
3. **已知边界**：方法泛型 `T` **只出现在返回类型、参数里完全没有**时（如 `fun (self Box) make<T>() -> T`），
   既有 `collectMethodTParams` 是否扫得到未验证（也无法构造有效方法体）。当前覆盖的是「T 出现在参数里」
   这一实际可用形态。
4. `receiverTypeArgs` 与 `typeParams` 在 CodeGen 侧各自产出自己的 `template<...>` 层，
   **是本批唯一正确的形态**（C++ 里类模板 + 成员模板本就两层），未做任何「合并去重」。
