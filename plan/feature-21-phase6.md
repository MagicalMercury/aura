# feature-21 Phase 6 实施方案：`Aura{...}` 引述 与 `#fun -> Code` 注解器

> 版本：**v1**（2026-11-30）。
> 说明：本文件是 Phase 6 的正式实施方案（版号从 v1 起）。此前的讨论稿——被外审驳回的初稿、
> 两次重组稿——留在 `backups/plan/feature-21-phase6.md.v1-20261129_175208.pre-rework.md` 与
> `backups/plan/feature-21-phase6.md.v2-20261130_194515.pre-two-part-rework.md`，不再是权威。
> 权威原稿：`question.txt` §7.4（:511-582）、§4.3（:203-211）、§8.4（:623-633）、§13 #19。
>
> **标记约定**（全文每个设计小节开头都有）：
> `【原稿】` = `question.txt` 已明确要求；`【扩展】` = 本方案新增、原稿未提；
> `【收紧】` = 原稿提到但本方案缩小了范围；`【裁定】` = 原稿自相矛盾、由主人拍板。

---

## §0 组织原则：`Aura{...}` 是主能力，注解器织入是它的**特殊应用**

**本 Phase 的实质是让 `Aura{...}` 引述落地**；`#fun -> Code` 注解器织入是「把引述产物拿来用」的**一个特殊应用**——原稿里唯一给出形态的应用，但不是引述的唯一用途。

| 层次 | 能力 | 输入 | 输出 | 原稿状态 |
| :-- | :-- | :-- | :-- | :-- |
| **主能力** | `Aura{...}` 引述 → `Code` 值 | 语法块 + 当前 `#fun` 的形参作用域 | `Code` 值 | 【原稿】决策 2（:535-542） |
| **特殊应用** | `#fun -> Code` 注解器 + 织入 | 声明前缀 `#X(...)` + 一个 `Code` 值 | 改写后的目标函数体 | 【原稿】§7.4 示例（:513-524） |
| **交点** | 两者串起来 | 主能力造的 `Code` 喂给应用 | 织入结果 | 【原稿】唯一示例 |

**为什么把主能力抽出来单独做**：

- 原稿只用「注解器」这一个消费者举例，但引述本身有独立语义——记录哪些 AST、替换哪些名字、和 Phase 2 的 `#const` 拼接怎么区分。这些语义不依赖注解器。
- 抽出来后，注解器只是「调用方」。后续的消费者（Phase 7 的 `method` 目标、运行期注解表）都复用同一套引述语义。
- 工程上两部分可**各自独立测试**，出问题时定位面小得多。

## §0.1 与原稿的差异（全部条目，逐条标记）

| # | 条目 | 标记 | 说明 |
| :-: | :-- | :-: | :-- |
| 1 | `Aura{...}` 是引述，记录内部代码的 AST、不执行 | 【原稿】 | §7.4 决策 2（:535-537） |
| 2 | 引述时替换注解器作用域的值（`tag` → 实际值） | 【原稿】 | :538-541 |
| 3 | 其余名字保留，织入后由目标声明的作用域解析 | 【原稿】 | :542 |
| 4 | `Code` 值的三个合法位置 + 禁止表达式位 | 【原稿】列出 / 【收紧】见 #12 | :580-581 |
| 5 | 多注解器叠加从近到远（内层成为外层 `target.func`） | 【原稿】 | :582 |
| 6 | `#fun X(...) -> Code` + 声明前缀 `#X(...)` 挂载 | 【原稿】 | :513-524 |
| 7 | **`Aura{...}` 可独立于注解器使用**（定义一个返回 `Code` 的 `#fun` 但不挂载） | **【扩展】** | 原稿**没有**这种例子；本方案据此把主能力与特殊应用解耦，各自可测（A1–A10） |
| 8 | **`Code` 值的 `type_of` / `equals` / `toString` 不变量** | **【扩展】** | 原稿只说「记录 AST」，未定义值语义；不定就会重演 bug-121 |
| 9 | **`target` 显式形参 + 编译器自动追加末位实参** | 【裁定】 | 原稿 :514 签名显式、:540 说「隐式参数」、:522 调用点只给一个实参——自相矛盾，主人拍板选「显式 + 自动追加」 |
| 10 | 织入 = **闭包（带原函数形参）** `(fun(sql: string) -> R throws? { ... })(sql)` | 【原稿】形态 + 【扩展】细节 | :565 已给闭包形态；:573-575 把「具体形式」留空，本方案定死 throws 透传、返回类型克隆、**形参原样搬进闭包并在调用点传同名值**（H1） |
| 11 | **只支持 `fun` 目标** | **【收紧】** | 原稿未限种类；`method`/`type`/`interface` 留 Phase 7（D9） |
| 12 | `#const c = Aura{...}`（绑定 `Code` 值）与语句位注入 | 【原稿】**且 Phase 2 已实现** | :580 的两个位置。`Aura{...}` 的类型就是 `Code`，`#const` 绑定的即 `Code` 值；Phase 2 以 `QuoteExpr` 拼接实现（F10；`test_const_expand.cpp:510/607/637`）。P6 **不改动**，只加回归（A5） |
| 13 | **`Code` 型 `#fun` 的 `#where` 不消费** | **【收紧】** | 原稿 :576 列为待定；`checkWhere` 依赖 Sema 数据，而 AnnotatePass 在 Sema 前（G4） |
| 14 | 注解器**体内（引述之外）**`#reflect.target()` / `metadata()` 可用 | 【扩展】 | 原稿 §4.3（:203-211）的理由是「`#fun` 注解器可能读 `#reflect.target()`」；合成 `MountRecord` + `CurrentMountGuard` 支撑。**引述体内只用 `target` 形参**（`#reflect.target()` 写进 `Aura{}` 报 D19，N7） |
| 15 | **实参必须全命名**（`tag = value`） | 【收紧】 | 原稿示例是命名实参；位置实参不支持（D4） |
| 16 | **`target` 必须是最后一个形参** | **【扩展】** | 原稿示例如此，但未规定；约束后注入逻辑无歧义（D6） |
| 17 | **`target.func` 的闭包带原函数形参**（`(fun(sql: string) -> R { ... })(sql)`） | **【扩展】且【修正】** | 原稿 :528-533 说「已绑定实参的闭包」；**不靠捕获**（F3 的 heap 报错是死分支，捕获 behaviour 不可靠），改为形参原样搬进闭包、调用点传当前作用域名。**由此删掉 D8**（原稿示例 `sql: string` 是堆类型，捕获式会让原稿示例必败） |
| 18 | **不递归 + D10 诊断** | 【原稿】待定 → 【收紧】 | §13 #19 原为待裁；P6 选「不递归 + 明确诊断」 |
| 19 | **泛型目标不支持** | **【收紧】** | 原稿未提；D15 |
| 20 | **已有桩的接线（S-A ~ S-E）** | **【扩展】** | 原稿未提；不改则功能不可达（§3） |
| 21 | **`#const c = #make()` + 语句位 `#c`** | **【扩展】** | 原稿 :580 把它列为合法位置，但 Phase 2 只支持 `Aura{}` 形态；本方案用 `CodeSpliceStmt`（使用点克隆）补上，**不动 `ConstTable` 生命周期**（R4） |
| 22 | **注解器必须声明 `target`；无 target 的 `#fun -> Code` 是 Code 生产者** | 【原稿】示例 + 【裁定】 | 原稿示例都有 target；**主人确认**按签名区分二者：有 `target: #reflect.Target` = 注解器（声明前缀位），无 = 生产者（语句位/`#const`/表达式位），误用报 **D22** |

---

## §1 原稿要点（`question.txt` §7.4，原样摘录）

```aura
#fun Logged(tag: string, target: #reflect.Target) -> Code {
    return Aura {
        log_enter(tag)
        let r = target.func()
        log_exit(tag)
        return r
    }
}
#Logged(tag = "db")
fun query(sql: string) -> Row { return db.exec(sql) }
```

- **决策 1**：`target.func` 是「已绑定实参的闭包」——编译器把「原函数体 + 已绑定实参」打包成 `fun() -> R`，注解器调用 `target.func()` 即执行原函数，**参数不写**。
- **决策 2**：`Aura{...}` 是引述（模型甲「引述时替换」）：引述时注解器作用域的值已替换进去（`tag` → `"db"`，`target` → 反射句柄）；**其余名字保留**，织入后由目标声明的作用域解析。
- **已知约束**：`Code` 值三位置（挂载应用 / 语句注入 / `#const` 绑定）；**禁止表达式位**；多注解器叠加**从近到远**。

---

## §2 本轮裁定

| # | 裁定 | 内容 |
| :-: | :-- | :-- |
| **R1** | `target` 的传递 | **显式形参**（`target: #reflect.Target`，必须是最后一个形参）；AnnotatePass **自动追加** Target 实参；调用点只写业务实参。注解器体内（**引述之外**）`#reflect.target()` / `metadata()` 可用（`CurrentMountGuard`）；**引述体内只用 `target` 形参**——`#reflect.target()` 写进 `Aura{}` 会原样保留、织入后 `currentMount_` 已复位，故报 **D19**。 |
| **R2** | `target.func()` 的织入 | **闭包带原函数形参**：`(fun(sql: string) -> R throws? { <原体> })(sql, ...)`。形参原样搬进闭包、**调用点传当前作用域里的同名值**，不依赖捕获（F3） |
| **R3** | P6 支持的目标 | **只 `fun`**；`method` / `type` / `interface` 报诊断，留 Phase 7 |
| **R4** | `#const c = #make()` 的支持方式 | **方案戊（使用点克隆）**：语句位 `#c` 产出 `CodeSpliceStmt{clone}`，AnnotatePass 求值后原地铺开。**不保活 `ConstTable`**；声明前缀位与表达式位已是现成行为（§3 F16） |
| **C1**（继承） | `Code` 的承载 | `Value` 加 **`std::shared_ptr<BlockStmt> code`**（H3 定死），复用 `Sentinel.h` 哨兵，**不扩** `Value::Kind` |
| **A1**（继承） | `Target.func` | 创建 Target 时构造**带原函数形参的闭包**放进值（`Value::funcBody`）；`evalQuote` 见到 `target.func()` 直接生成 `CallExpr{克隆(funcBody), args=各形参名}`，**不需要占位节点** |
| **B2**（继承） | `AnnotatePass` | 位置细化为 **EvalPass A+B 之后、C 之前**；单文件也要拆 `run()`（§6） |

---

## §3 现状事实（已逐条复核，附 `文件:行号`）

### 已存在、可直接复用的

| # | 事实 | 证据 |
| :-: | :-- | :-- |
| F1 | `Aura{...}` 已解析为 `QuoteExpr{block}`（含 clone） | `ExprParser.cpp:341`；`Stmt.h:123-132` |
| F2 | 闭包语法 `fun (params) throws? -> Ret? { }`；`FunExpr` 有 `throws`/`returnType`/`body` | `ExprParser.cpp:548-570`；`Stmt.h:715-731` |
| F3 | 闭包捕获分析存在，但**「堆对象不可捕获」的报错分支是死代码**：`:50` 先 `contains(name)` 就 `continue`，`:54` 再对**同一个 map** `find(name)`；且该 map 存的是**类型名/函数名**，变量名（如 `sql`）从不命中 | `ExprClosureCaptures.cpp:40-61`（`:50`、`:54-59`） |
| F4 | `callFun` 已实现完整调用（位置绑定 / 默认值 / `unify` / 调用栈守卫） | `Evaluator.cpp:864-903` |
| F5 | 5c 已实证：`#` 前缀类型的形参可接收 Record 值（谓词走同一路径） | `Evaluator.cpp:404-413` |
| F6 | 规则 4 的守卫已存在：`guarded()` 拦 `\x1f` 前缀 | `EvalPass.cpp:600-610` |
| F7 | `#reflect.target()` 需 `currentMount_`；已有 `CurrentMountGuard` | `Evaluator.h:105-119` |
| F8 | `#reflect.Target` 类型位合法（`#` 前缀存进 `NamedType`） | `TypeParser.cpp:196-212` → `NamedType{name:"Target", namespacePrefix:["#reflect"]}` |
| F9 | Sema 完全跳过 `#fun` 声明 | `SemAnalyzer.cpp:122` |
| F10 | `#const` + `QuoteExpr` 三位置拼接已由 Phase 2 完成 | `ExpandConst.cpp:733-736`（声明位）、`:787-792`（语句位）、`:508-513`（表达式位报错） |
| F11 | `#const` 在收敛轮被全部删除 | `CompilationDriver.cpp:411,449`；`ExpandConst.cpp:863-883` |
| F12 | 两遍 EvalPass：A+B 全模块 → C 全模块 → Sema | `main.cpp:427-450` |
| F13 | `type_of(Record)` 硬编码 `kind="record"` | `Evaluator.cpp:458` |
| F14 | `Value::equals` 对 Record 只比 `s/names/elems` | `Value.h:65-86` |
| F15 | `Value` 无 `code` / `funcBody` 字段 | `Value.h:33-48` |
| F16 | **`#const` 三种值形态的现状**：`QuoteExpr` 三位置齐备；`MetaCallExpr` 声明前缀位保留、表达式位克隆替换、**语句位报错** | `ExpandConst.cpp:733-736,750-753,514-519,787-790` |
| F17 | 新 AST 节点不接线会 `assert`：`forEachExprChild` 与 `TreeWalker::stmtChildren` 都是兜底 assert | `AstWalk.h:182`；`ExpandConst.cpp:340` |
| F18 | 单文件用合并入口 `EvalPass::run()`（A+B+C 一趟）；`runMetadata`/`runExpressions` 是 public 可拆 | `main.cpp:212-221`；`EvalPass.h:52-53` |

### 四处「已有桩」，P6 必须改（v2 漏项）

| # | 位置 | 现状 | P6 动作 |
| :-: | :-- | :-- | :-- |
| **S-A** | `Evaluator.cpp:249-253` | `QuoteExpr` → `fail("expression is not supported in Phase 3 compile-time evaluation")` | **改为 `co_return co_await evalQuote(...)`**（A 部分入口） |
| **S-B** | `ExprInfer.cpp:34-42` | 含 `QuoteExpr` 在内的一串报 `"compile-time expressions are not supported yet (feature-21 Phase 3)"` | 文案改 `"compile-time expression cannot be used in runtime code"`；`Meta*` 各节点按各自语义分流 |
| **S-C** | `ExprGen.cpp:271-278` | 静默生成 `/* unsupported compile-time expression */` | 改**诊断报错**（防御：Sema 应已拦，漏到这里即内部错误） |
| **S-D** | `EvalPass.cpp:195-198` | 声明前缀位的 `MetaCallExpr` → `"annotator metadata is not implemented yet (Phase 6)"` | **删除**，交 AnnotatePass（B 部分入口） |
| **S-E** | `ExpandConst.cpp:781-793`（`expandStmtUnquote`） | 语句位裸名：只有 `QuoteExpr` 走 `spliceStmts`，其余一律报 `'#c' cannot be used as a statement` | **加 `MetaCallExpr` 分支** ⇒ 产出 `CodeSpliceStmt{value=clone}`（方案戊，R4） |

> S-A / S-D 是两部分的「开关」：A 换掉 S-A 才能在 `#fun` 里求值引述；B 换掉 S-D 才能走到 AnnotatePass。
> S-E 是 `#const c = #make()` 的唯一缺口：另两个位置已可用（F16）。

### 裁定时用到的（外审 S1–S11 复核结论）

| # | 事实 | 证据 |
| :-: | :-- | :-- |
| G1 | `#name` 才产生 `MetaValueRefExpr`；`tag` 是普通 `Identifier` | `DeclParser.cpp:159-170` |
| G2 | `target.func()` 解析为 `MethodCallExpr{object, method="func"}` | `ExprParser.cpp:262-279` |
| G3 | 解析器无命名实参：`tag = "db"` → `AssignExpr` | `ExprParser.cpp:9-25` |
| G4 | `checkWhere` 是 Sema 私有且要 `MountRecord` | `SemAnalyzer.h:609` |

---

# Part A：`Aura{...}` 引述 → `Code` 值

## §A.1 值表示与不变量

> 【原稿】`#fun ... -> Code { return Aura { ... } }`——`Aura{...}` 表达式的**类型就是 `Code`**（:514-521）。
> 【扩展】原稿只说「记录内部代码的 AST」（:537），**未定义**值的表示、身份与 `type_of`。这些为扩展。

**类型名统一**：`Aura{...}` 的类型叫 `Code`。所以凡是持有 `Aura{...}` 产物的常量、形参、返回值，类型都是 `Code`——`#const c = Aura{...}` 里的 `c` 是 `Code`，`#fun f(...) -> Code` 的返回也是 `Code`，二者同一个名字、同一个类型。**不存在「引述语法」与「Code 值」两套东西**，只有 `Code` 这一种值。

`Value` 加两个字段（`CompileTime/Value.h`）：

```cpp
std::shared_ptr<BlockStmt> code;      // 非空 = Code 值（H3：直接用 BlockStmt，不用 QuoteExpr）
std::shared_ptr<FunExpr>   funcBody;  // 仅 Target 值：`target.func` 的闭包（§B.3）
```

> `Value.h` 需 `#include "../AST/Stmt.h"`（`BlockStmt` / `FunExpr` 完整定义——`shared_ptr` 析构要求完整类型）。
> **所有权规则（H3）**：Code 值可被多次使用 ⇒ **每次写回 `decl->body` 或展开调用都必须 `clone()`**；`Value::code` 自身只读。

- `kind` 保持 `Kind::Record`，`s = kCodePrefix`（`Value.h` 新增 `inline constexpr std::string_view kCodePrefix = "\x1f" "code";`；**必须拆成相邻字面量**——`"\x1fcode"` 里 `\x1fc` 是越界 hex 转义）。
- **不扩 `Kind`**：`\x1f` 前缀自动被 `containsComptimeOnly()` 认作编译期专值 ⇒ 规则 4 零新增代码。

三条不变量（一次定死，避免重演 bug-121）：

| 项 | 语义 |
| :-- | :-- |
| `equals` | Code 按 **`ident` 身份**比较：`if (s == kCodePrefix) return ident == o.ident;`。创建时分配唯一 `ident`（复用 bug-121 的分配器）。 |
| `toString` | `"<Code>"`（不打印 AST） |
| `type_of` | `{name: "Code", kind: "code"}`。在 `Evaluator.cpp:456-460` 的 `Kind::Record` 分支**加一句特判**（不走 `reflectViewTypeName` 的 record 默认）。 |

## §A.2 引述求值（替换规则）

> 【原稿】模型甲「引述时替换」：`tag` → 实际值、`target` → 反射视图（:535-541）。
> 【扩展】替换的节点级实现、作用域感知、**名字 → 值的来源**（`Env`）——原稿只说「值已被替换进去」。
> 【收紧】只替换**能回写成 AST 的字面量类型**（D20）；**不进入嵌套 `FunExpr::body`**（M2）。

**入口**：`Evaluator::evalQuote(const QuoteExpr& q, Env& env)`，接在 **S-A**。

**名字 → 值从哪来（H7 + F1）**：沿 `Env` 的 `parent` 链查，**查到「函数调用帧」为止**。

- **坑**：`evalBlock` 每次调用都新建 `Env local; local.parent = &env`（`Evaluator.cpp:713-716`）。所以 `Aura{}` 求值时的 `env` 是**函数体 block** 的 Env，而形参在它的 **parent**（`callFun` 的 `local`，`Evaluator.cpp:872`）——「只查 `env.locals`」会连 `tag` 都替换不到，主示例必败。
- **修法**：`callFun` 在 `evalBlock(*f.body, local)` 之前压一个 `FunctionFrameGuard(*this, &local)`（RAII 记录 `Evaluator::functionFrame_`）；`evalQuote` 从 `env` 沿 `parent` 上溯，**查到 `functionFrame_`（含）为止**：
  - 覆盖形参 + 函数体内所有外层 `let`；
  - 在 `functionFrame_` 截断 ⇒ 不会把**调用者**的局部变量当成「本层」（N5 的诉求）。
- 嵌套 `#fun` 调用会压新帧，天然只看到自己的调用链。
- 注解器的**默认参数在 P6 不支持**（F2）：见 §B.2 的 D14 收紧；因此 `evalQuote` 不需要考虑「默认值里的 `Aura{}`」这种时序。

**替换算法**（`CompileTime/QuoteSubstitute.{h,cpp}`，归 **Part A**，H5）：

1. 克隆引述体：`shared_ptr<BlockStmt>(static_cast<BlockStmt*>(q.block->clone().release()))`。
2. 以该 `BlockStmt` 为根做作用域感知遍历：
   - 维护 `std::vector<std::set<std::string>> scopes`；进入 `BlockStmt` 压栈、离开弹栈；
   - **`let`/`var` 的初始化式先处理，名字后入栈**（M3：`let x = x` 里的右侧 `x` 按外层解析）；
   - `FunExpr` 形参名、`ForEach` 绑定名入栈；
   - **`Identifier`**：名字在 `env` 里且未被内层作用域遮蔽 ⇒
     - 值是 `target` 形参 ⇒ **不替换**（见下条），出现在非 `func()` 位置报 **D19**；
     - 值是 `Int/Float/Bool/String/None` ⇒ `ValueAst::valueToAst(值)` 替换（H2：共享 helper）；
     - 其它类型（Record/Enum/List/…）⇒ **D20**（`valueToAst` 会写出 `\x1f` 哨兵名，进运行期 AST 必炸）；
   - **`MethodCallExpr{object=Identifier(t), method="func", args 空}`**：`t` 是 `target` 形参 ⇒ 替换为
     `CallExpr{ callee = 克隆(funcBody), args = { Identifier(p.name) | p ∈ funcBody->params } }`（§B.5）；
   - **不进入嵌套 `FunExpr::body`**（M2，【收紧】）：嵌套闭包体里的名字不替换，织入后按目标作用域解析；若解析不到就是普通的未定义名错误。
3. 返回 `Value{ kind=Record, s=kCodePrefix, code=<上面的 block>, ident=新身份 }`。

**`target` 绝不走 `valueToAst`**：外审 S1 已证 `valueToAst(Target)` 会生成带 `\x1freflect.Target` 的 `RecordExpr` 写进运行期 AST。target 在引述体里**只允许** `target.func()` 这一种用法（D19，M4）。

**引述体内 `#reflect.target()` 不支持（H4）**：`#reflect.target()` 依赖 `currentMount_`（F7），而 `Aura{}` 里的编译期节点按「原样保留」处理（下一段）⇒ 织入后 C 阶段执行时 `currentMount_` 已复位，必然报 `only available during mount evaluation`。与其留这个坑，不如**在引述体内直接报 D19**；`#reflect.target()` 在注解器体内（引述外）照常可用。

**两个边界（M6/M7）**：

- **嵌套闭包体不检查**（M6）：`Aura { ... fun() { #reflect.target() } ... }` 里的 `#reflect.target()` 不在替换遍历范围内，**不会**报 D19；织入后它是个未定义名，留给普通诊断。
- **遮蔽优先**（M7）：引述体内若 `let target = ...` 遮蔽了形参，按局部变量处理、**不报 D19**；作用域栈命中先于「是否 target 形参」的判定。

**引述体内的其他编译期节点**（M2 修正：引述时一律「原样保留」，但**织入后谁求值**分三种）：

| 节点 | 织入后的实际走向 |
| :-- | :-- |
| `#(...)`（`EvalExpr`） | C 阶段正常求值 ✓ |
| `#X{...}`（`MetaConstructExpr`） | 运行期表达式位 ⇒ C 报 `compile-time type '<T>' cannot be used in runtime code`（**不是**「正常求值」） |
| 嵌套 `Aura{...}` | `EvalPass::walkExpr` 对 `QuoteExpr` **直接 return**（`EvalPass.cpp:579-580`）⇒ 原样留到 Sema ⇒ **D11**。P6 **不支持**嵌套引述 |

> 旧稿写「织入后由 C 阶段正常求值」是**事实错误**（审查 M2，主人确认是 bug）：C 只求值 `#(...)`。
> **实现注意**：`forEachExprChild` 会把 `QuoteExpr::block` / `EvalBlockExpr::block` 以 `unique_ptr<ASTNode>` **代理**回调（`AstWalk.h:167-170` + `visitBlockSlot:50-56`），而它对 `Stmt` 会 `assert`（`:182`）⇒ `QuoteSubstitute::expr` 的兜底必须跳过 `Stmt` 代理。

## §A.3 与 Phase 2 的边界（一句话判据）

> 【原稿】把「`#const` 绑定」列为 Code 的三个合法位置之一（:580）。
> 【原稿】**且 Phase 2 已实现**：`#const c = Aura{...}` + 裸 `#c` 拼接是既有能力（`test_const_expand.cpp:510/607/637`）。Part A 只负责 **`#fun` 体内**的求值——两个位置各归各的，**P6 不改 Phase 2**。

| 位置 | 谁处理 | 产物 |
| :-- | :-- | :-- |
| `#const c = Aura{...}` + 裸 `#c` 引用 | **Phase 2（ExpandConst）** | **语义上等价于把 `Code` 注入**（这符合原稿 :580 的意思）；**实现**是 AST 拼接——Phase 2 之后 `c` 与 `HashConstDecl` 都不存在、也没有 Value（M9：别据此写「取 `c` 的值」的代码） |
| `#const c = #make()` + 语句位 `#c` | **ExpandConst → AnnotatePass**（P6 新增，R4/S-E） | 产出 `CodeSpliceStmt`；AnnotatePass 求值 ⇒ 必须是 `Code` ⇒ 原地铺开语句；注解器**不得带 `target` 形参**（D21）；callee 识别复用 **D1/D2/D17**（N10：不存在 / 非 `#fun` / 返回非 Code） |
| `#const c = #make()` + 声明前缀位 `#c` | **Phase 2 保留 + P6 织入**（**仅当 `#make` 是注解器**：带 `target` 形参） | 前缀换成 `#make()` 克隆（既有 :750-753），由 AnnotatePass 消费；`#make` 无 `target` ⇒ **D22**（它是 Code 生产者，不是注解器） |
| `#const c = #make()` + 表达式位 `let x = #c` | **Phase 2 克隆 + EvalPass C** | 替换为 `#make()` 调用；返回 `Code` 时被 `guarded()` 按规则 4 拦下 |
| `#fun` 体内的 `Aura{...}` | **Part A（Evaluator）** | `Code` 值，**替换本层形参** |
| `#fun make(x: int) -> Code`（**无 target**） | **Code 生产者，不是注解器** | 可走语句位注入（A8）/ `#const` / 表达式位求值；**声明前缀位 ⇒ D22** |

判据是**求值点**（Evaluator 求值 vs ExpandConst 拼接），不是 `Env`（外审 J3：ExpandConst 在 Evaluator 之前，没有 `Env`）。`QuoteExpr` 节点本身 Phase 2 从不展开。

## §A.4 A 部分诊断

| ID | 触发 | 文案 |
| :-: | :-- | :-- |
| **D11** | `Aura{...}` 出现在运行期表达式位（`ExprInfer` 路径） | `compile-time expression cannot be used in runtime code` |
| **D12** | 引述体引用了**外层** `#fun` 的形参（非本层） | 不特殊诊断：保留原名，织入后由目标作用域解析；解析不到就是普通的未定义名错误 |
| **D19** | 引述体内 `target` 出现在 `func()` 之外（含 `#reflect.target()`、`target.name`、`target.func(1)`） | `'target' may only be used as 'target.func()' in a quote` |
| **D20** | 引述体引用的已绑定值无法回写成 AST（Record/Enum/List/…） | `value of type '<T>' cannot be quoted into a Code` |

## §A.5 A 部分测试（`test/compile_time/test_quote.cpp`）

| # | 用例 | 断言 |
| :-: | :-- | :-- |
| **A1** | `#fun f(x: int) -> Code { return Aura { let y = x; } }` | 求值成功，`type_of(#f(1))` ⇒ `{name:"Code", kind:"code"}` |
| **A2** | 形参替换 | 引述体里 `x` 变为字面量 `1`（检查 Code 内 AST） |
| **A3** | 遮蔽：`Aura { let x = 99; let y = x; }` | 内层 `x` **不替换**，保留标识符 |
| **A4** | 非形参名字保留 | `log_enter(tag)` 里 `log_enter` 不被替换，`tag` 被替换 |
| **A5** | `#const c = Aura{...}` + 裸 `#c` 回归 | **已存在能力**（Phase 2）；确认 P6 的改动没有破坏它 |
| **A6** | `let x = #f(1)`（Code 进运行期表达式位） | `compile-time type 'Code' cannot be used in runtime code` |
| **A7** | Code 身份：两次 `#f(1)` 的 `==` | 不相等（`ident` 不同） |
| **A8** | `#const c = #make()` + 语句位 `#c` | `Code` 的语句被原地铺开（R4 / T1） |
| **A9** | A8 放在 `if` / 嵌套 block 里 | 注入到对应 block（T2） |
| **A10** | `#const c = #make()` 但 `#make` 返回 `int` + 语句位 `#c` | `'#c' is not a Code value`（D17） |
| **A11** | 引述体内 `target.name` / `target.func(1)` / `#reflect.target()` | `'target' may only be used as 'target.func()' in a quote`（D19） |
| **A12** | 引述体引用一个 record 类型的已绑定值 | `value of type '<T>' cannot be quoted into a Code`（D20） |
| **A13** | `#fun F(tag: string) -> Code { let t = tag + "!"; return Aura { log(t) } }` | `t` 被替换为 `"db!"` 字面量（F1 修好后可见函数体内局部变量） |

## §A.6 A 部分阶段

| 阶段 | 内容 | 验收 |
| :-: | :-- | :-- |
| **P6-A1** | `Sentinel.h` 加 `kCodePrefix`；`Value` 加 `code` + `equals`/`toString`；`type_of` 特判 | 全量单测绿（无行为变化） |
| **P6-A2** | `Evaluator::evalQuote` + `QuoteSubstitute`（Part A 独立文件，H5） | A2/A3/A4 绿 |
| **P6-A3** | 换掉 **S-A**（`Evaluator.cpp:249-253`） | A1 绿 |
| **P6-A4** | **S-B** 文案 + **S-C** 改诊断 | A6/A7 绿；全量回归 |
| **P6-A5** | **S-E**：`CodeSpliceStmt` 节点 + `AstWalk`/`ExpandConst`/`ASTPrinter` 接线 + 语句位分支 + Sema/CodeGen 泄漏防御（D16） | A8/A9/A10 绿 |

---

# Part B：`#fun -> Code` 注解器

## §B.1 声明与识别

> 【原稿】`#fun Logged(tag: string, target: #reflect.Target) -> Code`（:514）。
> 【扩展】「怎么判定一个 `#fun` 是注解器」的三步规则；`Code` 只是语法上的 `NamedType`，不需要类型系统认识它。

**声明**：普通 `#fun`，返回类型写 `Code`：

```aura
#fun Logged(tag: string, target: #reflect.Target) -> Code { ... }
```

- `Code` 在语法上就是 `NamedType{name:"Code"}`——**不需要**类型系统认识它（Sema 跳过 `#fun`，F9）。
- **识别 `target` 形参**：`Param::type` 是 `NamedType` 且 `namespacePrefix` 末项 `== "#reflect"` 且 `name == "Target"`（F8 的形态）。

**判定「这是注解器」**（AnnotatePass 内，按序）：

1. `DeclIndex::fun(name, modulePath)` 命中；否则 **D1**。
2. `decl->isComptime` 为真；否则 **D2**。
3. `decl->returnType` 是 `NamedType{name:"Code"}`；否则 **D3**。

## §B.2 应用点与实参绑定

> 【原稿】`#Logged(tag = "db")` 的命名实参形态（:522）。
> 【扩展】按名解释 `AssignExpr`、全命名约束（D4）、重复/缺失诊断（D13/D14）——原稿没写绑定算法。
> 【扩展】`target` 由编译器注入、用户手写即报错（D5）。

**应用点**：`decl->metaPrefixes` 里的 `MetaCallExpr`（声明前缀位，Phase 2 的 R-9 已保留，F10）。

**实参解释**（外审 S3：解析器无命名实参 AST）：

输入形如 `MetaCallExpr{ callee="Logged", args=[AssignExpr{target=Identifier("tag"), value="db"}] }`。

| 步骤 | 规则 | 失败 |
| :-- | :-- | :-- |
| 1 | 每个 `arg` 若是 `AssignExpr` 且 `target` 是 `Identifier` 且名字命中某形参 ⇒ **按名绑定**（求值 `value`） | — |
| 2 | 否则（非 `AssignExpr`） ⇒ **D4**（P6 只接受全命名） | D4 |
| 3 | 同名重复绑定 ⇒ **D13** | D13 |
| 4 | 用户手写 `target = ...` ⇒ **D5** | D5 |
| 5 | 缺任何业务参数 ⇒ **D14**（即使有默认值，见下方裁定） | D14 |

> **M12/N4/F2（实参向量）**：`callFun` 是**严格位置绑定**（`Evaluator.cpp:878-890`：`k < args.size()` 就用 `args[k]`）。而注入的 `target` 在**末位** ⇒ 只要业务参数有省略，`target` 就会**错位绑到前一个业务形参**上（反例：`#fun F(a: int = 1, target)` + `#F()` ⇒ `a` 绑成 Target、`target` 缺参）。
>
> **P6 的裁定：注解器不支持默认参数**——`target` 之前的业务形参**必须全部显式给实参**，缺任何一个 ⇒ **D14**（即使该形参有默认值）。原稿示例 `#Logged(tag = "db")` 不受影响（`tag` 无默认、已给）。这条同时消掉了「临时 Env 求默认式」与「默认式里出现 `Aura{}`」两个复杂度。

> 不改解析器：`AssignExpr` 只是被 AnnotatePass「按名解释」，AST 形态不变。

## §B.3 `target` 注入

> 【裁定】原稿 :514 写显式形参、:540 又说「隐式参数」——主人拍板：**显式形参 + 编译器自动追加末位实参**。
> 【扩展】`Value::funcBody`（`shared_ptr<FunExpr>`）：创建 Target 时把**当前 `decl->body` 包成闭包**塞进去（原稿把 `func` 的表示留到 reflect 库，:571-573）。
> 【扩展】保留 `CurrentMountGuard`，让**注解器体内（引述之外）**的 `#reflect.target()` / `metadata()` 可用（§4.3 :203-211 的理由）；引述体内只认 `target` 形参（D19）。

- **位置约束**：`target` 必须是**最后一个**形参（原稿示例即如此）；否则 **D6**。
- **注解器必须有 `target`（D22，主人 2026-11-30 确认）**：没有 `target: #reflect.Target` 形参的 `#fun -> Code` **不是注解器**——它是「Code 生产者」，可以**当成正常的 Aura 块**走语句位注入 / `#const` 绑定 / 表达式位求值（A8/A9），但**不能**作为声明前缀 `#X(...)` 应用（那会报 D22）。**区分依据是签名**：有 Target ⇒ 注解器；无 Target ⇒ 生产者。
- **值构造**：
  1. 合成 `MountRecord{ decl = 目标声明, at = 前缀位置, modulePath = 当前模块 }`；
  2. `Value t = evaluator_->makeTargetView(rec)`（5c 已有，F7）；
  3. `t.funcBody = 带形参的闭包(当前 decl->body)` —— **形参原样搬进闭包**（H1），**此刻 body 是「当前版本」**：内层注解器已织入则拿到的就是内层产物，叠加语义自然成立；
  4. 塞进实参表末尾。
- **为什么包成闭包而不是存声明指针**：`evalQuote` 见到 `target.func()` 可直接生成 `CallExpr{克隆(funcBody), args=各形参名}`，**不需要占位节点、不需要织入期第二趟遍历**（§B.5）。
- **为什么不靠捕获**（H1）：原稿示例的 `sql: string` 是**堆类型**（`BuiltinRegistry.h:270`，`GcString*`）；闭包捕获堆变量的报错分支是**死代码**（F3），捕获是否安全无保障。改成「形参搬进闭包 + 调用点传目标作用域的同名值」后，**与堆/栈无关**，D8 一并删除。
- **`#reflect.target()` / `metadata()` 在注解器体内（引述之外）可用**：调注解器期间设 `Evaluator::CurrentMountGuard(*evaluator_, &rec)`（R1）；引述体内的部分见 §A.2 的 D19。

## §B.4 注解器调用

> 【扩展】复用 `callFun` 的调用机制——原稿只规定「编译器供应 target」，未规定注解器怎么被调起来。

**`callFun` 是 private**（`Evaluator.h:121` 起的 `private:` 段），AnnotatePass 调不到。按 5c 的范式（`callMountPredicate`，`Evaluator.h:97-100`）加一个 **public 包装**：

```cpp
// Evaluator.h（public 段，与 callMountPredicate 并列）
Value callAnnotator(const FunDecl& f, const std::vector<std::string>& typeParams,
                    std::vector<Value> args, const ASTNode& at);
```

```cpp
// Evaluator.cpp
Value Evaluator::callAnnotator(const FunDecl& f, const std::vector<std::string>& typeParams,
                               std::vector<Value> args, const ASTNode& at) {
    Env env;                                   // 注解器无自由变量（与谓词同口径）
    Value v = callFun(f, typeParams, std::move(args), {}, env).wait();
    if (!(v.kind == Value::Kind::Record && v.s == kCodePrefix))
        fail(at, "annotator '" + f.name + "' must return 'Code'");   // D7
    return v;
}
```

**AnnotatePass 的 Evaluator 从哪来（N2）**：`EvalPass::evaluator_` 是 private（`EvalPass.h:80`），不能借用。AnnotatePass **自建**一个，依赖注入与 `EvalPass::ensureEvaluator`（`EvalPass.cpp:90-96`）同口径：

```cpp
Evaluator ev(diag, index, modulePath, limits);
ev.setMetaRegistry(&metaRegistry);
ev.setMountTable(&mountTable);
ev.setTypeIndex(&typeIndex);
```

`DeclIndex` / `MetaRegistry` / `MountTable` / `TypeIndex` 在主流程里都活到 AnnotatePass 之后（`main.cpp:400-415` 在块外持有）；`modulePath` 与 EvalPass 用同一个字符串（`main.cpp:404-406` 的注释约束）。

> **M2（异常）**：`callAnnotator` 里用 `fail(...)` 报 D7，那是 `EvalFailure` **异常**。AnnotatePass 必须**逐注解器** `try { ... } catch (const EvalFailure& e) { 记诊断 }`，否则一个注解器失败会中断整趟（与 5c 的 `evalOneBy` 同款，`EvalPass.cpp:308-314`）。
> **M3（limits）**：`Evaluator` 构造的 `limits` 用 `EvalLimits{}` 默认值，与 `EvalPass` 构造同口径（`EvalPass.h:45-46`）。
> `FunctionFrameGuard`（F1）由 `callFun` 自己压栈——**改 `callFun` 本体**，不是 `callAnnotator` 的局部包装，这样 5c 谓词调用也能受益。

- `unify` 对 `#reflect.Target` 形参接收 Target 值：与 5c 谓词同路径（F5 实证）。**P6-B 第一件事**先用最小 `#fun f(t: #reflect.Target) -> bool { return true }` 复跑一遍确认（实证纪律）。

## §B.5 织入

> 【原稿】闭包形态 `(fun() -> Row { ... })()`（:565，示例已画出）；叠加「从近到远」（:582）。
> 【扩展】闭包在**创建 Target 时**就构造好（`Value::funcBody`），`evalQuote` 直接展开成调用——**无占位节点、无第二趟遍历**；闭包**带原函数形参**、调用点传同名实参（H1，不靠捕获）；写回时机、泛型/递归的限制（D15/D10）——原稿把「织入产物形态」整体留空（:575）。

**闭包构造**（§B.3 第 3 步的展开）：

```cpp
auto closure = std::make_unique<FunExpr>();
for (const auto& p : decl.params)             // H1：形参原样搬进闭包（不靠捕获）
    closure->params.push_back(cloneParam(p));
closure->throws = decl.throws;
if (decl.returnType) closure->returnType.reset(decl.returnType->clone());
closure->body.reset(static_cast<BlockStmt*>(decl.body->clone().release()));  // ← 此刻的 body
t.funcBody = std::shared_ptr<FunExpr>(closure.release());
```

**`evalQuote` 的展开**：见到 `target.func()`（`MethodCallExpr`，object 绑定到 target 形参）⇒ 直接生成

```
CallExpr{ callee = 克隆(funcBody),
          args   = { Identifier(p.name) | p ∈ funcBody->params } }
```

即 `(fun(sql: string) -> Row { <原体> })(sql)`——**实参取自目标函数作用域的形参名**，不依赖捕获。占位节点与后续替换**都不需要**。

**流程**（对单个「声明 + 注解器链」）：

0. **先做 `CodeSpliceStmt` 注入**（M1）：把目标函数体里的占位语句求值成代码铺开——这样下面构造的 `funcBody` 捕获的是**注入后的 body**，注入的语句不会因织入被丢掉。（顺序定死：注入 → 注解器。）
1. 按**从近到远**（`metaPrefixes.rbegin()`，与 `collectMounts` 同序）遍历。
2. 每个注解器：构造 Target（`funcBody` = 当前 `decl->body` 的闭包）→ 绑定实参 → `callFun` → 得 `Code`。
3. **写回**：`decl->body.reset(static_cast<BlockStmt*>(code.code->clone().release()))`——**必须 clone**（N6：Code 值可多次使用，不能 move 走共享 AST）。
4. 下一轮（外层）构造新 Target 时，`decl->body` 已是上轮结果 ⇒ `funcBody` 自动是内层产物 ⇒ 叠加语义成立（原稿 :582，外审 S7 的矛盾在此消解）。
5. 全部处理完，`decl->body` 即最终体。

**收紧的边界**：

| 项 | 规则 |
| :-- | :-- |
| 目标种类 | 只 `fun`；`method`/`type`/`interface` ⇒ **D9** |
| 泛型 `fun` | P6 不做：`decl->typeParams` 非空 ⇒ **D15** |
| 嵌套注解 | 织入产物里若再有 `MetaCallExpr`（D10，检测见下） | 
| 闭包体 | 永不为空（`decl->body` 必有 block） |

**D10 的检测机制（N1 修正）**：只扫**织入 block 内的 `Decl` 节点**的 `metaPrefixes`——若其中有 `MetaCallExpr`，说明一层注解器前缀被搬进了函数体 ⇒ **D10**。**不要扫表达式位的 `MetaCallExpr`**：`#fact(3)` 这类普通编译期值调用按 §A.2 原样保留、由 C 阶段求值，扫到它就会误杀。 

## §B.6 B 部分诊断

| ID | 触发 | 文案 |
| :-: | :-- | :-- |
| **D1** | 注解器名不存在 | `undefined compile-time function '#Logged'` |
| **D2** | 名字解析到非 `#fun` | `annotator 'Logged' must be declared with '#fun'` |
| **D3** | 返回类型不是 `Code` | `annotator 'Logged' must return 'Code'` |
| **D4** | 实参非命名形态 | `annotator arguments must be named ('tag = value')` |
| **D5** | 手写 `target` 实参 | `'target' is injected by the compiler; do not pass it` |
| **D6** | `target` 不在末位 | `annotator 'Logged' must declare 'target' as its last parameter` |
| **D7** | 返回非 Code | `annotator '<name>' must return 'Code'`（**实施口径以此为准**：`change.md §2.9(d)` 的代码是最新定稿；原表的 `annotator 'Logged' returned '<T>'; 'Code' expected` 未落地） |
| **D9** | 目标非 `fun` | `annotators are only supported on 'fun' in Phase 6` |
| **D10** | 产物里再出现注解器前缀 | `nested annotator application is not supported (Phase 6)` |
| **D13** | 同名参数重复 | `duplicate annotator argument '<name>'` |
| **D14** | 缺参数 | `missing annotator argument '<name>'` |
| **D15** | 泛型目标 | `annotators on generic functions are not supported (Phase 6)` |
| **D16** | `CodeSpliceStmt` 泄漏到 C/Sema/CodeGen | 内部错误（AnnotatePass 必须清空） |
| **D17** | 语句位 `#c` 的值不是 `Code` | `'#c' is not a Code value` |
| **D18** | `CodeSpliceStmt` 出现在 `#fun` 体内 | `code injection is not allowed inside a '#fun' body` |
| **D21** | 语句位 `#c` 的注解器带 `target` 形参（语句位没有目标声明可注入） | `'#make' requires a target and cannot be used in statement position`（M7；不要让它落到 D14「缺参数」） |
| **D22** | 声明前缀位的 `#fun -> Code` **没有** `target` 形参（它不是注解器） | `'#make' is not an annotator (missing a 'target: #reflect.Target' parameter)` |

## §B.7 B 部分测试（`test/compile_time/test_annotator.cpp`）

| # | 用例 | 断言 |
| :-: | :-- | :-- |
| **B1** | 最小注解器：`#fun Noop(target: #reflect.Target) -> Code { return Aura {} }` + **`#Noop()`（必须带括号）**，目标是 **void `fun`**（N8：非 void 目标会被替换成空 block ⇒ Sema 报「缺 return」） | 目标体**被替换为空 block**（H6：织入是**替换**不是包裹；原 B1 写「不变」与语义冲突） |
| **B2** | 原稿示例（`#Logged(tag="db")` + `query(sql: string)`） | 生成代码含 `log_enter("db")` / `log_exit("db")`；运行顺序正确 |
| **B3** | `target.func()` 执行原体 | `query` 的 `db.exec(sql)` 被调用，`sql` 作为**实参传入**（不是捕获） |
| **B4** | 叠加 `#A` + `#B` | 外层包裹内层（`A→B→原体→B→A`） |
| **B5** | 诊断 D1–D10、D13–D18、D21（D11/D12/D19/D20 属 A 部分，见 A11/A12） | 各自文案（逐个 `TEST`） |
| **B6** | 非 `fun` 目标 | D9 |

## §B.8 B 部分阶段

| 阶段 | 内容 | 验收 |
| :-: | :-- | :-- |
| **P6-B1** | 复跑 `#reflect.Target` 形参绑定（最小 `#fun`，`callFun` 路径） | 实证通过（F5 复核） |
| **P6-B2** | `Value::funcBody` + 闭包构造 + `evalQuote` 的 `target.func()` 展开 | 编译通过；A2/B3 绿 |
| **P6-B3** | `AnnotatePass` 骨架：识别 / 绑定 / 调用（先不写回，只校验返回 `Code`） | D1–D7、D13–D15 绿 |
| **P6-B4** | 写回 + 叠加 + D9/D10 | B1–B4、B6 绿 |
| **P6-B5** | 换掉 **S-D** + `CodeSpliceStmt` 注入（D16–D18） | A8–A10 + B 部分全绿 |

> **N9（`#fun` 体内的 `CodeSpliceStmt`）**：AnnotatePass 正常只遍历运行期声明；必须在收尾阶段**额外扫描 `isComptimeDecl` 的函数体**，发现 `CodeSpliceStmt` ⇒ **D18**。否则它会一路留到 Evaluator，被报成 `unsupported statement`（而不是明确的「不能在 `#fun` 体内注入」）。

---

## §6 交点：管线与集成

> 【扩展】AnnotatePass 的插入位置——原稿完全没提管线。规则 4（禁止表达式位）的实现落点 `guarded()` 是复用既有设施（F6）。

`main.cpp` 的插入点（两遍 EvalPass 之间）：

```
DeclIndex / MetaRegistry / TypeIndex 构建
  ↓
第一遍：全模块 runMetadata（A+B）      ← 元数据 + 挂载表 + by 谓词
  ↓
【新增】AnnotatePass：注解器应用 + 织入 + CodeSpliceStmt 注入
  ↓
第二遍：全模块 runExpressions（C）     ← 织入产物里的 #(...) 就地求值 + 规则 4
  ↓
Sema
```

- **为什么不是两遍之后**（外审 S9）：C 已跑完 ⇒ 织入的 `#(...)` 不会被求值、`guarded()` 不生效。
- **多文件路径**：`main.cpp:428-450` 已经是拆开的两遍，插在中间即可，`EvalPass` 内部零改动。
- **单文件必须拆**（F18）：现在是 `eval.run(*program)` 一趟跑完（`main.cpp:212-221`），改为 `runMetadata()` → AnnotatePass → `runExpressions()`（两个方法都是 public，`EvalPass.h:52-53`）。
- **多模块顺序**：逐模块跑，顺序无关（每个目标只看自己的 `metaPrefixes`）。
- **生命周期（M5）**：`ctIndex` / `metaReg` / `mounts` / `typeIndex` 必须活到 AnnotatePass **结束**——`main.cpp:400-415` 已经在块外持有，实施时别写成局部临时。

**集成测试**（`test/compile_time/test_annotator_integration.cpp`）：

| # | 用例 | 断言 |
| :-: | :-- | :-- |
| **C1** | 原稿示例端到端（编译 + 运行） | 输出 `enter db` / `exit db`，`Row` 正确返回 |
| **C2** | 注解器 Code 里含 `#(...)` | 织入后 C 阶段求值（不报「编译期值进运行期」） |
| **C3** | 注解器读 `#reflect.target().name`（**字段**，N3：Target 是 Record，只有字段访问；`name()` 方法不存在） | 得到目标函数名 `query`（验证 R1 的附加能力） |
| **C4** | `#const c = #make()` 端到端（定义 + 语句位注入 + 编译运行） | 注入的语句进入目标函数体并执行（R4 闭环） |

---

## §7 文件清单

| 部分 | 文件 | 动作 | 内容 |
| :-- | :-- | :-- | :-- |
| 共用 | `src/CompileTime/Sentinel.h` | 改 | `kCodePrefix`；`stripMeta` 补 `\x1fcode` → `Code`（**诊断**走 `reflectViewTypeName`，**`type_of` 走 Evaluator 特判**，M10） |
| **A** | `src/CompileTime/Value.h` | 改 | `code`（`shared_ptr<BlockStmt>`）/ `funcBody`（`shared_ptr<FunExpr>`）；`equals` Code 身份；`toString`（H3） |
| **A** | `src/CompileTime/ValueAst.{h,cpp}` | **新增** | 从 `EvalPass` **迁出** `valueToAst` / `typeExprFromString`（H2：现为 private static，Evaluator 调不到）；EvalPass 改为调用它 |
| **A** | `src/CompileTime/QuoteSubstitute.{h,cpp}` | **新增** | 引述替换器（H5：归 Part A，保证 P6-A2 可独立验收） |
| **A** | `src/CompileTime/Evaluator.h/.cpp` | 改 | `evalQuote`；`type_of` Code 分支；**换 S-A**；`target.func()` 展开；**`FunctionFrameGuard`（F1，改 `callFun` 本体）** |
| **A** | `src/Sema/Checker/ExprInfer.cpp` | 改 | **S-B** 文案 |
| **A** | `src/CodeGen/ExprGen.cpp` | 改 | **S-C** 改诊断（先确认 CodeGen 的 `hasErrors` gate，M11） |
| **A** | `src/AST/Stmt.h` | 改 | `CodeSpliceStmt{value}`（+ clone）——R4 的唯一新节点 |
| **A** | `src/AST/AstWalk.h` / `src/ASTPrinter.cpp` | 改 | 新节点的遍历/打印（F17 的 assert 兜底） |
| **A** | `src/Module/ExpandConst.cpp` | 改 | **S-E**：`expandStmtUnquote` 的 `MetaCallExpr` 分支 → `CodeSpliceStmt`；`stmtChildren` 加分支 |
| **A** | `src/Sema/` 语句检查入口 / `src/CodeGen/StmtGen.cpp` | 改 | `CodeSpliceStmt` 泄漏防御（D16） |
| **B** | `src/CompileTime/AnnotatePass.h/.cpp` | **新增** | **自建 `Evaluator` + 注入 4 个索引（N2）**；识别/绑定/调用/写回；`CodeSpliceStmt` 注入（实参按参数表构造完整位置向量，M12）；`#fun` 体扫描（N9） |
| **B** | `src/CompileTime/Evaluator.h/.cpp` | 改 | **public `callAnnotator` 包装（N2）**——`callFun` 是 private（`Evaluator.h:121`） |
| **B** | `src/CompileTime/EvalPass.cpp` | 改 | **S-D** 删占位诊断；`walkStmt` 跳过 `CodeSpliceStmt` |
| 交点 | `src/main.cpp` | 改 | 多文件两遍之间插 AnnotatePass；**单文件拆 `run()`** |
| A 测试 | `test/compile_time/test_quote.cpp` | 新增 | A1–A13 |
| B 测试 | `test/compile_time/test_annotator.cpp` | 新增 | B1–B6 |
| 集成 | `test/compile_time/test_annotator_integration.cpp` | 新增 | C1–C4 |

---

## §8 风险

| # | 风险 | 缓解 |
| :-: | :-- | :-- |
| R1 | `target.func` 的实参个数与目标形参不一致 | 闭包与实参都由 `decl->params` **同一来源**生成（cloneParam + 同名 Identifier），天然一致 |
| R2 | `CodeSpliceStmt` 泄漏进 C/Sema/CodeGen | D16 内部断言；AnnotatePass 结束时清空 |
| R3 | 作用域感知替换判错（遮蔽） | A3 专测 |
| R4 | 叠加时外层读到内层 body 但 `returnType` 已变 | 只克隆 `returnType`；B4 双向验证 |
| R5 | 注解器跨模块不可见 | 与 `DeclIndex::fun` 同口径（只 pub）；D1 |
| R6 | `ident` 分配与 bug-121 冲突 | 复用同一分配器，全局单调递增 |
| R7 | `unify` 对 `#reflect.Target` 严格匹配 | P6-B1 先实证（F5） |
| R8 | `evalQuote` 的名字查找边界（F1） | 形参在 `evalBlock` 新建 Env 的 **parent**；`callFun` 压 `FunctionFrameGuard`，查找在帧处截断 |

---

## §9 遗留（不进 P6）

1. **`method` / `type` / `interface` 目标**：Phase 7（`self` 捕获、无函数体语义、`func` 不存在时怎么办）。
2. **Code 型 `#fun` 的 `#where`**：P6 解析保留但不消费（G4：`checkWhere` 依赖 Sema 数据，AnnotatePass 在 Sema 前）。
3. **不递归**（§13 #19）：P6 只保证自身的 `#ann()` 不连锁；产物里再有前缀报 D10。
4. **泛型注解器 / 泛型目标**：D15，Phase 7。
5. `MetaCollect.h:265-266` 注释过时（既有遗留）。

## §9.1 实施期注意（终审 §三，非阻塞）

| # | 事项 | 处理 |
| :-: | :-- | :-- |
| 1 | `target.func()` 的实参按**目标形参名**在织入点求值，可能被 Code 内的同名局部变量遮蔽（`Aura { let sql = "x"; target.func() }`） | **文档标为限制**：「Code 内不要声明与目标形参同名的局部变量」。P6 不做唯一名改写 |
| 2 | `FunctionFrameGuard` 只由 `callFun` 压栈 | **明确**：`Aura{}` 只支持 `#fun` 函数体；注解器默认参数已在 P6 关闭（F2），方法体（`callMethod`）不支持引述 |
| 3 | `#fun` 体内 `CodeSpliceStmt` 的 D18 扫描 | 扫描要覆盖 `isComptimeDecl` 的 **`FunDecl` 与 `MethodDecl`** 体 |
| 4 | 已消费的 `metaPrefixes` | 应用后**移除**该 `MetaCallExpr`，避免后续遍历重复处理（Sema/CodeGen 不看前缀，属清洁性） |
