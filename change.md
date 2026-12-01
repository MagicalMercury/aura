# change.md — feature-21 Phase 6 实施稿：`Aura{...}` 引述 与 `#fun -> Code` 注解器

> **权威计划**：[plan/feature-21-phase6.md](plan/feature-21-phase6.md)（v1，终审 **Approve**）。
> **状态：已实施（2026-12-01）**——P6-A1…A5 / P6-B1,B2 / P6-T（测试批）/ P6-C（端到端）全部落地；全量单测 **1780 → 1820/1820**；`example/` 回归通过、`test.aura` md5 未变。实施期偏差与遗留见 **§7 实施偏差汇总**。
> **前置状态**：Phase 4 / 5 / 5c 已提交（`40e74a5` + `abb775a`），基线 **1780/1780**。
> **本稿覆盖**旧 change.md（5c 实施稿）；旧版备份：`backups/change-md/change.md.20261130_210512.pre-f21-phase6.md`。
> **纪律**：实现代码精确可执行、无 placeholder；`example/`、`question.txt`、`problem.txt` 禁碰。

---

## §0 实施顺序（一次一个阶段，每阶段编译 + 单测）

```
P6-A1  Sentinel/Value/type_of        → 全量绿（无行为变化）
P6-A2  ValueAst + QuoteSubstitute    → 编译通过
P6-A3  evalQuote + S-A               → A1–A5、A11–A13 绿
P6-A4  S-B / S-C                     → A6/A7 绿 + 全量回归
P6-A5  CodeSpliceStmt + S-E          → A8/A9/A10 绿
P6-B1  #reflect.Target 形参实证       → 最小用例通过
P6-B2  funcBody + target.func 展开    → A2/B3 绿
P6-B3  AnnotatePass（识别/绑定/调用）  → D1–D7、D13–D15 绿
P6-B4  写回 + 叠加 + D9/D10           → B1–B4、B6 绿
P6-B5  S-D + CodeSpliceStmt 注入      → A8–A10 + B 全绿
P6-C   端到端集成                      → C1–C4 绿
```

---

## §1 文件改动总表

| 文件 | 动作 | 行数估计 |
| :-- | :-- | :-- |
| `src/CompileTime/Value.h` | 改：`kCodePrefix` + `code`/`funcBody` + `equals`/`toString` | +25 |
| `src/CompileTime/Sentinel.h` | 改：`stripMeta` 认 `\x1fcode` | +2 |
| `src/CompileTime/ValueAst.h` | **新增**（迁出 `valueToAst` / `typeExprFromString`） | ~25 |
| `src/CompileTime/ValueAst.cpp` | **新增**（从 `EvalPass.cpp:40-65,703-832` 迁移） | ~160 |
| `src/CompileTime/QuoteSubstitute.h` | **新增** | ~30 |
| `src/CompileTime/QuoteSubstitute.cpp` | **新增** | ~230 |
| `src/CompileTime/AnnotatePass.h` | **新增** | ~55 |
| `src/CompileTime/AnnotatePass.cpp` | **新增** | ~260 |
| `src/CompileTime/Evaluator.h` | 改：`FunctionFrameGuard`、`evalQuote`、`callAnnotator`、`currentFrame` | +30 |
| `src/CompileTime/Evaluator.cpp` | 改：帧守卫、`evalQuote`、`callAnnotator`、`type_of` 特判、S-A | ~110 |
| `src/CompileTime/EvalPass.h` | 改：删 `valueToAst`/`typeExprFromString` 声明 | −8 |
| `src/CompileTime/EvalPass.cpp` | 改：S-D、`walkStmt` 跳过、改用 `ct::valueToAst`、删迁移实现 | −140 |
| `src/AST/Stmt.h` | 改：`CodeSpliceStmt` | +16 |
| `src/AST/AstWalk.h` | 改：`StmtWalker` 加分支 | +3 |
| `src/ASTPrinter.cpp` | 改：`CodeSpliceStmt::print` | +8 |
| `src/Module/ExpandConst.cpp` | 改：S-E 语句位分支 + `stmtChildren` | +18 |
| `src/Sema/Checker/ExprInfer.cpp` | 改：S-B 文案 | ~3 |
| `src/CodeGen/ExprGen.cpp` | 改：S-C 诊断 | ~4 |
| `src/Sema/SemAnalyzer.cpp`（`checkStmt`，:175） | 改：`CodeSpliceStmt` 泄漏防御 | +3 |
| `src/CodeGen/StmtGen.cpp` | 改：`CodeSpliceStmt` 泄漏防御 | +3 |
| `src/main.cpp` | 改：单文件拆 `run()` + 单/多文件插 AnnotatePass | +40 |
| `test/compile_time/test_quote.cpp` | **新增** | ~330 |
| `test/compile_time/test_annotator.cpp` | **新增** | ~300 |
| `test/compile_time/test_annotator_integration.cpp` | **新增** | ~120 |

---

## §2 逐文件改动

### 2.1 `src/CompileTime/Value.h`

**为什么 `kCodePrefix` 放这里**：`Value::equals` / `toString` 是 inline、在本文件内实现，必须看到常量；而 `Sentinel.h` 已经 `#include "Value.h"`，反向 include 会成环。

```cpp
// ---- 新增 include ----
#include <memory>
#include <string_view>
#include "../AST/Stmt.h"      // BlockStmt / FunExpr 完整定义（shared_ptr 析构要求）

namespace Aura::ct {

// feature-21 Phase 6：`Aura{...}` 的类型名哨兵（1 字节 0x1f + "code"，共 5 字节）。
// 定义在 Value.h 而非 Sentinel.h：equals/toString 是 inline 且在本文件内。
// ⚠️ 必须写成相邻字面量拼接：单个 `"\x1fcode"` 里 `\x1fc` 会被当成**一个**十六进制转义
//    （0x1FC > 0xFF 越界）⇒ GCC 报 `hex escape sequence out of range`，实际退化成 0xfc + "ode"。
//    这是 P6-A1 实测踩到的坑，后续任何 `Aura{}`/`Code` 相关字面量一律照此写法。
inline constexpr std::string_view kCodePrefix = "\x1f" "code";

struct Value {
    // ... 现有字段不动 ...

    // ---- feature-21 Phase 6（C1/H3）----
    std::shared_ptr<BlockStmt> code;      // 非空 = Code 值（kind=Record, s=kCodePrefix）
    std::shared_ptr<FunExpr>   funcBody;  // 仅 Target 值：`target.func` 的闭包（§B.3）
};
```

`equals` 的 Record 分支前加一行（`Value.h:73-82` 的 `case Kind::List/Record/Optional/Union:` 里面）：

```cpp
        case Kind::List:
        case Kind::Record:
        case Kind::Optional:
        case Kind::Union: {
            if (s == kCodePrefix) return ident == o.ident;      // ← 新增：Code 按身份比较
            if (hasValue != o.hasValue || variant != o.variant || s != o.s) return false;
            // ... 其余不动 ...
        }
```

`toString` 的 `case Kind::Record:` 开头加：

```cpp
        case Kind::Record: {
            if (s == kCodePrefix) return "<Code>";               // ← 新增
            // ... 其余不动 ...
        }
```

> ⚠️ `funcBody` **不参与** `equals` / `toString` / `type_of`（与 `ident` 同款旁路）。

### 2.2 `src/CompileTime/Sentinel.h`

`stripMeta` 认 Code 哨兵（`kCodePrefix` 从 `Value.h` 可见——本文件已 include 它）：

```cpp
// 元数据实例的内部名：`\x1fmeta.<T>` → `<T>`；`\x1fcode` → `Code`（Phase 6）
inline std::string stripMeta(const std::string& s) {
    if (s == kCodePrefix) return "Code";
    return sentinelStrip(s, kMetaPrefix);
}
```

`reflectViewTypeName` 不用改：`\x1fcode` 既不是 `\x1freflect` 也不是 `\x1fmeta`，会落到 `stripMeta` ⇒ `"Code"`。

> `type_of` 的 **kind** 是另一处：见 §2.9 的 `evalReflectTypeOf` 特判（M10）。

### 2.3 `src/CompileTime/ValueAst.h` / `ValueAst.cpp`（新增）

**H2**：把 `EvalPass` 的 private `valueToAst` / `typeExprFromString` 迁出。

`ValueAst.h`：

```cpp
#pragma once
// feature-21 Phase 6（H2）：编译期 Value → 运行期 AST 字面量。
// 从 EvalPass 迁出（原为 private static），供 Evaluator / QuoteSubstitute 共用。
#include <memory>
#include <string>

namespace Aura {
struct ASTNode;
struct TypeExpr;
}
namespace Aura::ct {
class Value;

// 值 → 字面量 AST。位置由调用点传入（回写点 = 原表达式的位置）。
std::unique_ptr<ASTNode> valueToAst(const Value& v, int line = 0, int col = 0);
// 类型串 → TypeExpr（`[T]` ⇒ ListType；`Foo<...>` ⇒ 带 typeArgs 的 NamedType）。
std::unique_ptr<TypeExpr> typeExprFromString(const std::string& text, int line, int col);
}
```

`ValueAst.cpp`：**逐字搬运** `EvalPass.cpp:28-65` 的匿名 namespace helpers（`trimCopy` / `hasTopLevel` / `splitTopLevel`）+ `:703-832` 的两个函数体；只做两件事：

1. 去掉 `EvalPass::` 前缀，放进 `namespace Aura::ct`；
2. `valueToAst` 的**递归调用**改成同文件直接 `valueToAst`。

> **§四-4**：`ValueAst.cpp` 必须 `#include "Value.h"`（`Value::Kind` 完整定义）+ `<memory>` + `<string>`；`ValueAst.h` 里对 `ASTNode`/`TypeExpr` 只需前置声明。

> 搬运后 `EvalPass.cpp` 删除 `:40-65`（若 helpers 仅被这两个函数使用——`grep trimCopy|hasTopLevel|splitTopLevel` 确认）与 `:703-832`，并把 4 处调用点改为 `ct::valueToAst(...)`：
> `:617`（EvalExpr）、`:636`（EvalBlockExpr）、`:647`（MetaCallExpr）、`:657`（MetaMemberExpr）。

### 2.4 `src/AST/Stmt.h`：`CodeSpliceStmt`

放在 `ReturnStmt` 之前（`Stmt.h:122` 的 `QuoteExpr` 后面即可）：

```cpp
// feature-21 Phase 6（R4/戊）：语句位 `#c`（c = #make()）的占位。
// ExpandConst 产出、AnnotatePass 求值后原地铺开语句。
struct CodeSpliceStmt : Stmt {
    std::unique_ptr<ASTNode> value;   // 待求值的 `#make()` 表达式（克隆）

    void print(std::ostream& os, int indent) const override;   // 实现在 ASTPrinter.cpp
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<CodeSpliceStmt>();
        if (value) n->value = value->clone();
        n->line = line; n->col = col;
        return n;
    }
};
```

### 2.5 `src/AST/AstWalk.h`：`StmtWalker` 加分支

`StmtWalker::walk`（`AstWalk.h:189-233`）在 `ExprStmt` 分支后加：

```cpp
// AstWalk.h 匿名 namespace（astwalk_detail）里先加 concept 守卫：
template <typename V>
concept VisitsCodeSplice = requires(V& v, const CodeSpliceStmt& n) { v.visit(n, v); };

// StmtWalker 分派链（ExprStmt 之后、声明节点之前）：
        if (auto* n = dynamic_cast<const CodeSpliceStmt*>(&stmt)) {
            if constexpr (astwalk_detail::VisitsCodeSplice<V>) return v.visit(*n, v);
            else { (void)n; return false; }
        }
```

> **⚠️ 实施修正（P6-A2 实测）**：原先写的 `return v.visit(*n, v);` **编不过**——`StmtWalker` 的 9 个 visitor（`AssignTargetCollector` / `CallTargetScanner` / `CaptureArgScanner` / `CoroScanner` / `IdRefCollector` / `DeclaredCollector` / `CallGraphCollector` / `DeclaredNameCollector` / `SpawnBodyScanner`）**全都没有** `visit(const CodeSpliceStmt&, V&)` 重载，模板实例化直接 `no matching function`。concept 守卫下「未提供重载 ⇒ `return false`」，与本分支加入前的行为等价；将来谁需要遍历，给它补一个重载即自动生效（不必再动 `AstWalk.h`）。
> `forEachExprChild` **不需要**改：`CodeSpliceStmt` 是 `Stmt`，不进表达式槽。它的 `value` 由 `ExpandConst::TreeWalker::stmtChildren` 与 `EvalPass::walkStmt` 各自处理。另注：`AstWalk.h` 末尾 `forEachExprChild` 的兜底 `assert(false)` 包在 `#if defined(AURA_DEBUG)` 里，而该宏**全仓库从未定义**（P6-A2 核实）⇒ 未处理节点实际是静默 no-op；P6-A5 建议顺手补 `if (dynamic_cast<CodeSpliceStmt*>(&node)) return;` 作为防御。

### 2.6 `src/ASTPrinter.cpp`：`CodeSpliceStmt::print`

```cpp
// feature-21 Phase 6（R4）
void CodeSpliceStmt::print(std::ostream& os, int indent) const {
    printIndent(os, indent);                 // §三-1：ASTPrinter 用的是 printIndent（不是 pad）
    os << "CodeSpliceStmt\n";
    if (value) value->print(os, indent + 1);
}
```

> `pad` / `print(os, indent + 1)` 用文件内既有写法（与相邻 `print` 实现同款）。
> **⚠️ 实施修正（P6-A2 实测）**：`ASTPrinter.cpp` **没有**「分派链」——`print` 是每个节点各自的虚成员实现（`grep dynamic_cast` = 0 命中），所以只需写 `CodeSpliceStmt::print` 这一份实现，**不需要挂链**。

### 2.7 `src/Module/ExpandConst.cpp`：S-E

`expandStmtUnquote`（`:781-793`）在 `QuoteExpr` 分支后加：

```cpp
        if (dynamic_cast<MetaCallExpr*>(ce->value.get())) {
            // feature-21 Phase 6（R4/戊）：语句位 Code 注入——使用点克隆，不查表。
            auto ph = std::make_unique<CodeSpliceStmt>();
            ph->value = ce->value->clone();
            ph->line = u.line;
            ph->col  = u.col;
            deliverStmt(std::move(ph), sink, depth + 1);
            return;
        }
```

并在 `TreeWalker::stmtChildren`（`:288-340`）里加 `CodeSpliceStmt` 分支（把 `value` 当表达式槽处理，保证展开 pass 能进入）：

```cpp
    if (auto* cs = dynamic_cast<CodeSpliceStmt*>(&s)) { exprSlot(cs->value); return; }
```

`ExpandConst.h` / `.cpp` 的 include 加 `"../AST/Stmt.h"` 已有 ⇒ `CodeSpliceStmt` 可见。

### 2.8 `src/CompileTime/Evaluator.h`

> **§三-1（成员顺序）**：嵌套类 `FunctionFrameGuard` 访问外围类的 `functionFrame_` / `frameTargetParam_` **是合法的**（嵌套类是外围类的成员，可访问其私有成员）——GCC/Clang 均接受。为避免实现者的疑虑，实施时把这两个私有成员声明放在 `FunctionFrameGuard` **之前**（纯风格，不影响合法性）。

**public** 段（与 `callMountPredicate` 并列）：

```cpp
    // ---- feature-21 Phase 6（N2）：注解器调用（对照 5c 的 callMountPredicate）----
    // `targetParam` = 注解器声明的 target 形参名（空串 = 无）；由 AnnotatePass 传入。
    Value callAnnotator(const FunDecl& f, const std::vector<std::string>& typeParams,
                        std::vector<Value> args, const std::string& targetParam,
                        const ASTNode& at);

    // ---- feature-21 Phase 6（F1 + M2）：函数调用帧守卫 ----
    // 同时携带本帧的 target 形参名：普通 callFun 传空串 ⇒ 内层 `Aura{}` 不会误用外层注解器的 target。
    struct FunctionFrameGuard {
        Evaluator& ev;
        const Env* savedFrame;
        std::string savedTarget;
        FunctionFrameGuard(Evaluator& e, const Env* f, std::string targetParam)
            : ev(e), savedFrame(e.functionFrame_),
              savedTarget(std::move(e.frameTargetParam_)) {
            ev.functionFrame_ = f;
            ev.frameTargetParam_ = std::move(targetParam);
        }
        ~FunctionFrameGuard() {
            ev.functionFrame_ = savedFrame;
            ev.frameTargetParam_ = std::move(savedTarget);
        }
        FunctionFrameGuard(const FunctionFrameGuard&) = delete;
        FunctionFrameGuard& operator=(const FunctionFrameGuard&) = delete;
    };
```

**private** 段（与 `evalMetaConstruct` 并列）：

```cpp
    // ---- feature-21 Phase 6 ----
    // F1：evalBlock 每层新建 Env（Evaluator.cpp:713-716），形参在 callFun 的 local 里。
    //     evalQuote 沿 parent 上溯到本帧为止：可见形参/外层 let，不吃调用者局部变量。
    const Env* functionFrame_ = nullptr;
    std::string frameTargetParam_;            // M2：当前帧的 target 形参名（普通 #fun = 空串）

    // A 部分：引述求值。`targetParam` = target 形参名（可为空）。
    Task<Value> evalQuote(const QuoteExpr& q, Env& env, const std::string& targetParam);
```

> `evalQuote` 放 **private**（`evalExpr` 是 public 且它内部转发；`QuoteSubstitute` 不直接调它）。
> **M2 的关键**：`callFun` 增加**带默认值的末尾形参** `const std::string& targetParam = {}`（见 §2.9(a)）——现有 5c 调用点无需改，普通 `#fun` 调用自动清空 target 名。

### 2.9 `src/CompileTime/Evaluator.cpp`

**(a) `callFun` 签名 + 帧守卫**：`callFun`（`Evaluator.cpp:864`）签名末尾加**带默认值的形参**：

```cpp
Task<Value> Evaluator::callFun(const FunDecl& f, const std::vector<std::string>& typeParams,
                               std::vector<Value> args,
                               const std::vector<std::string>& explicitTypes, Env& callerEnv,
                               const std::string& targetParam) {   // M2：仅注解器调用传非空
    // ... 原有参数绑定逻辑不动 ...
    CallGuard guard(*this, f.name, f.line, f.col);
    if (depth_ > limits_.maxCallDepth) fail(f, "compile-time call depth exceeded");
    FunctionFrameGuard frameGuard(*this, &local, targetParam);   // F1 + M2：帧 + 本帧 target 名
    EvalResult r = co_await evalBlock(*f.body, local);
    // ... 其余不动 ...
}
```

头文件声明同步加默认值：`..., Env& callerEnv, const std::string& targetParam = {});`（5c 的 `callMountPredicate` 等现有调用点**无需改动**）。

**(b) S-A**：`evalExpr` 的 `:249-253` 把 `QuoteExpr` 从 fail 列表里摘出：

```cpp
    if (auto* q = dynamic_cast<const QuoteExpr*>(&node)) {
        // feature-21 Phase 6：引述求值；target 名取自**当前帧**（M2）
        co_return co_await evalQuote(*q, env, frameTargetParam_);
    }
    if (dynamic_cast<const MetaConstructExpr*>(&node) ||
        dynamic_cast<const MetaValueRefExpr*>(&node) ||
        dynamic_cast<const FunExpr*>(&node))
        fail(node, "expression is not supported in Phase 3 compile-time evaluation");
```

> **M2 的闭环**：`frameTargetParam_` 由 `FunctionFrameGuard` 在 `callFun` 里设置并随栈恢复——普通 `#fun` 调用传默认空串 ⇒ 内层 `Aura{}` 自动看到空 target，不会误用外层注解器的名字；`callAnnotator` 走非空路径。

**(c) `evalQuote` 实现**：

```cpp
// feature-21 Phase 6（A 部分）：`Aura{...}` → Code 值。
Task<Value> Evaluator::evalQuote(const QuoteExpr& q, Env& env, const std::string& targetParam) {
    if (!q.block) fail(q, "empty quote");
    // 1. 克隆引述体（写回/展开时还会再 clone，见 §A.1 所有权规则）
    std::shared_ptr<BlockStmt> body(
        static_cast<BlockStmt*>(q.block->clone().release()));

    // 2. 作用域感知替换（Part A 独立文件）
    QuoteSubstitute sub(env, functionFrame_, targetParam, diag_);
    if (!sub.run(*body)) co_return makeNone();            // 诊断已记

    // 3. 包成 Code 值
    Value v;
    v.kind = Value::Kind::Record;
    v.s    = std::string(kCodePrefix);
    v.code = std::move(body);
    v.ident = newIdentity();                              // bug-121 同源（Evaluator.h:219-220）
    co_return v;
}
```

**(d) `callAnnotator`**：

```cpp
// feature-21 Phase 6（N2）：注解器调用 + 返回 Code 校验（D7）。
Value Evaluator::callAnnotator(const FunDecl& f, const std::vector<std::string>& typeParams,
                               std::vector<Value> args, const std::string& targetParam,
                               const ASTNode& at) {
    Env env;                                              // 注解器无自由变量（与谓词同口径）
    Value v = callFun(f, typeParams, std::move(args), {}, env, targetParam).wait();   // M2：随帧携带
    if (!(v.kind == Value::Kind::Record && v.s == kCodePrefix))
        fail(at, "annotator '" + f.name + "' must return 'Code'");   // D7
    return v;
}
```

> `targetParam` 的识别（「最后一个形参且类型是 `#reflect.Target`」）在 **`AnnotatePass.cpp` 的匿名 namespace** 里做（Evaluator 不该知道注解器约定），见 §2.11。

**(e) `type_of` 特判**（M10）：`evalReflectTypeOf`（`:445-462`）的 `Kind::Record` 分支：

```cpp
        case Value::Kind::Record:
            if (v.s == kCodePrefix) { name = "Code"; kind = "code"; break; }   // ← 新增
            name = reflectViewTypeName(v.s); kind = "record"; break;
```

**(f) 身份分配**：复用既有的 `Evaluator::newIdentity()`（`Evaluator.h:219-220`），**不新增计数器**。

### 2.10 `src/CompileTime/QuoteSubstitute.h` / `.cpp`（新增，**Part A**）

`QuoteSubstitute.h`：

```cpp
#pragma once
// feature-21 Phase 6（Part A）：`Aura{...}` 的作用域感知名字替换。
// 归 Part A（H5）——Evaluator::evalQuote 依赖它，必须与 B 部分解耦。
#include <memory>
#include <set>          // C1：scopes_ 用 std::set
#include <string>
#include <vector>
#include "../AST/Stmt.h"
#include "../Diag/DiagnosticEngine.h"   // 实施修正（P6-A2）：DiagnosticEngine 在 Aura 命名空间，
                                        // `class DiagnosticEngine;` 在 Aura::ct 内会声明出 Aura::ct::DiagnosticEngine ⇒ 实参无法绑定

namespace Aura::ct {
class Env;
struct Value;           // C1：Value 只需前置声明（参数/返回都是引用）

class QuoteSubstitute {
public:
    QuoteSubstitute(const Env& env, const Env* frame,
                    std::string targetParam, DiagnosticEngine& diag);
    // 返回 false = 已产生诊断（调用方不再产出 Code 值）
    bool run(BlockStmt& body);
private:
    bool expr(std::unique_ptr<ASTNode>& slot);
    bool stmt(Stmt& s);
    bool block(BlockStmt& b);                       // 已压入作用域
    bool visible(const std::string& name, Value& out) const;
    bool shadowed(const std::string& name) const;
    bool isTarget(const Value& v) const;            // H1：不用 static（与 .cpp 定义一致）

    const Env& env_;
    const Env* frame_;
    std::string targetParam_;
    DiagnosticEngine& diag_;
    std::vector<std::set<std::string>> scopes_;
    bool ok_ = true;
};
}
```

> **C1 的三处修正**：① `#include <set>`；② `struct Value;` 前置声明；③ **删除 `bindNames`**（`ForStmt` 没有 `vars`、`ForEachStmt` 不存在——`stmt()` 已内联处理绑定名）。
> `QuoteSubstitute.cpp` 的 include 必须含 **`../AST/AstWalk.h`**（`forEachExprChild`）+ **`Value.h`**（`Value` 完整定义）+ `Sentinel.h` + `ValueAst.h` + `Evaluator.h` + `../Diag/DiagnosticEngine.h`。

`QuoteSubstitute.cpp` 核心（完整可执行骨架）：

```cpp
#include "QuoteSubstitute.h"
#include "Evaluator.h"            // Env
#include "Sentinel.h"
#include "Value.h"                // Value 完整定义（.h 里只前置声明）
#include "ValueAst.h"
#include "../AST/AstWalk.h"      // H2：forEachExprChild
#include "../Diag/DiagnosticEngine.h"

namespace Aura::ct {

QuoteSubstitute::QuoteSubstitute(const Env& env, const Env* frame,
                                 std::string targetParam, DiagnosticEngine& diag)
    : env_(env), frame_(frame), targetParam_(std::move(targetParam)), diag_(diag) {}

bool QuoteSubstitute::run(BlockStmt& body) {
    scopes_.clear();
    scopes_.emplace_back();                       // 函数体最外层作用域
    if (!block(body)) return false;
    return ok_;
}

bool QuoteSubstitute::shadowed(const std::string& name) const {
    for (const auto& s : scopes_)
        if (s.count(name)) return true;
    return false;
}

bool QuoteSubstitute::visible(const std::string& name, Value& out) const {
    if (!frame_) return false;                    // §三-7：不在 #fun 帧内 ⇒ 不替换（避免查到 EvalPass 局部变量）
    for (const Env* e = &env_; e; e = e->parent) {
        if (auto it = e->locals.find(name); it != e->locals.end()) { out = it->second; return true; }
        if (e == frame_) break;                   // F1：在函数调用帧处截断
    }
    return false;
}

bool QuoteSubstitute::isTarget(const Value& v) const {
    return v.kind == Value::Kind::Record && v.s == "\x1freflect.Target";
}

// R1：`quotable` 必须在 `expr()` **之前**可见（普通函数无「类内后置定义」）
namespace {
bool quotable(const Value& v) {
    return v.kind == Value::Kind::Int   || v.kind == Value::Kind::Float
        || v.kind == Value::Kind::Bool  || v.kind == Value::Kind::String
        || v.kind == Value::Kind::None;
}
}  // namespace

bool QuoteSubstitute::block(BlockStmt& b) {
    for (auto& s : b.stmts) {
        if (!s) continue;
        if (!stmt(*s)) return false;
    }
    return true;
}

bool QuoteSubstitute::stmt(Stmt& s) {
    // §三-8：引述体内的 CodeSpliceStmt（`Aura { #c }`）不支持——注入阶段在注解器之前，不会回头处理它
    if (auto* ph = dynamic_cast<CodeSpliceStmt*>(&s)) {
        diag_.error(ph->line, ph->col, "code injection is not allowed inside 'Aura{...}'");
        ok_ = false; return false;
    }
    // 块：新作用域
    if (auto* n = dynamic_cast<BlockStmt*>(&s)) {
        scopes_.emplace_back();
        const bool ok = block(*n);
        scopes_.pop_back();
        return ok;
    }
    // let / const：初始化式**先**处理，名字**后**入栈（M3：`let x = x` 的右侧按外层解析）
    if (auto* d = dynamic_cast<LetDecl*>(&s)) {
        if (d->initializer && !expr(d->initializer)) return false;
        scopes_.back().insert(d->name);
        return true;
    }
    if (auto* d = dynamic_cast<ConstDecl*>(&s)) {
        if (d->initializer && !expr(d->initializer)) return false;
        scopes_.back().insert(d->name);
        return true;
    }
    // #fun / method 体不替换（M2）
    if (dynamic_cast<FunDecl*>(&s) || dynamic_cast<MethodDecl*>(&s)) return true;

    if (auto* n = dynamic_cast<ExprStmt*>(&s))   return expr(n->expr);
    if (auto* n = dynamic_cast<ReturnStmt*>(&s)) return expr(n->expr);
    if (auto* n = dynamic_cast<ThrowStmt*>(&s))  return expr(n->expr);

    if (auto* n = dynamic_cast<IfStmt*>(&s)) {
        if (!expr(n->condition)) return false;
        if (n->thenBranch) { scopes_.emplace_back(); const bool ok = block(*n->thenBranch); scopes_.pop_back(); if (!ok) return false; }
        for (auto& ei : n->elseIfs) {
            if (!expr(ei.condition)) return false;
            if (ei.body) { scopes_.emplace_back(); const bool ok = block(*ei.body); scopes_.pop_back(); if (!ok) return false; }
        }
        if (n->elseBranch) { scopes_.emplace_back(); const bool ok = block(*n->elseBranch); scopes_.pop_back(); if (!ok) return false; }
        return true;
    }
    if (auto* n = dynamic_cast<WhileStmt*>(&s)) {
        if (!expr(n->condition)) return false;
        if (!n->body) return true;
        scopes_.emplace_back(); const bool ok = block(*n->body); scopes_.pop_back();
        return ok;
    }
    if (auto* n = dynamic_cast<ForStmt*>(&s)) {            // 字段是 itemName（不是 vars）
        if (!expr(n->iterable)) return false;
        scopes_.emplace_back();
        scopes_.back().insert(n->itemName);
        const bool ok = n->body ? block(*n->body) : true;
        scopes_.pop_back();
        return ok;
    }
    if (auto* n = dynamic_cast<LoopStmt*>(&s)) {
        if (!n->body) return true;
        scopes_.emplace_back(); const bool ok = block(*n->body); scopes_.pop_back();
        return ok;
    }
    if (auto* n = dynamic_cast<TryCatchStmt*>(&s)) {
        if (n->tryBody) { scopes_.emplace_back(); const bool ok = block(*n->tryBody); scopes_.pop_back(); if (!ok) return false; }
        if (n->catchBody) {
            scopes_.emplace_back();
            if (!n->catchVar.empty()) scopes_.back().insert(n->catchVar);
            const bool ok = block(*n->catchBody);
            scopes_.pop_back();
            if (!ok) return false;
        }
        return true;
    }
    if (auto* n = dynamic_cast<SyncStmt*>(&s)) {
        if (n->maxExpr && !expr(n->maxExpr)) return false;
        if (!n->body) return true;
        scopes_.emplace_back(); const bool ok = block(*n->body); scopes_.pop_back();
        return ok;
    }
    if (auto* n = dynamic_cast<SyncForStmt*>(&s)) {
        if (n->maxExpr && !expr(n->maxExpr)) return false;
        if (!expr(n->iterable)) return false;
        scopes_.emplace_back();
        scopes_.back().insert(n->itemName);
        const bool ok = n->body ? block(*n->body) : true;
        scopes_.pop_back();
        return ok;
    }
    if (auto* n = dynamic_cast<SpawnStmt*>(&s)) {
        for (auto& a : n->args) if (!expr(a)) return false;
        if (n->callExpr && !expr(n->callExpr)) return false;
        scopes_.emplace_back();
        for (auto& p : n->params) scopes_.back().insert(p.name);
        for (auto& b : n->body) if (b && !stmt(*b)) { scopes_.pop_back(); return false; }
        scopes_.pop_back();
        return true;
    }
    if (auto* n = dynamic_cast<MatchStmt*>(&s)) {
        if (!expr(n->expr)) return false;
        for (auto& c : n->cases) {
            scopes_.emplace_back();
            bool ok = true;
            if (auto* cb = dynamic_cast<BlockStmt*>(c.body.get())) ok = block(*cb);
            else if (c.body) ok = expr(c.body);
            scopes_.pop_back();
            if (!ok) return false;
        }
        return true;
    }
    if (auto* n = dynamic_cast<LockStmt*>(&s)) {
        for (auto& e : n->lockExprs) if (!expr(e)) return false;
        if (!n->body) return true;
        scopes_.emplace_back(); const bool ok = block(*n->body); scopes_.pop_back();
        return ok;
    }
    // Break / Continue / Import / 其它无表达式槽的语句：不处理
    return true;
}
```

**字段名对照（已逐个核实 `src/AST/Stmt.h`）**：

| 节点 | 字段 |
| :-- | :-- |
| `LetDecl` / `ConstDecl` | `name` / `initializer` |
| `IfStmt` | `condition` / `thenBranch` / `elseIfs[]`（`ElseIfBranch{condition, body}`）/ `elseBranch` |
| `WhileStmt` | `condition` / `body` |
| `ForStmt` | **`itemName`** / `iterable` / `body` |
| `LoopStmt` | `body` |
| `TryCatchStmt` | `tryBody` / `catchVar` / `catchBody` |
| `SyncStmt` | `body` / `maxExpr` / `isThread` |
| `SyncForStmt` | `maxExpr` / **`itemName`** / `iterable` / `body` / `isThread` |
| `SpawnStmt` | `params[]` / `args[]` / **`body[]`（`vector<unique_ptr<Stmt>>`）** / `callExpr` |
| `MatchStmt` | `expr` / `cases[]`（`MatchCase{pattern, body}`；body 可能是 `BlockStmt`） |
| `LockStmt` | `lockExprs[]` / `body` |

> `FunExpr` 体**不进入**（M2）；其余表达式槽经 `expr()` 递归。

`QuoteSubstitute::expr` 关键分支：

```cpp
bool QuoteSubstitute::expr(std::unique_ptr<ASTNode>& slot) {
    if (!slot) return true;

    // C9：`#reflect.target()` 形态 = MetaCallExpr{callee=MetaMemberExpr{base=MetaValueRefExpr("reflect"), member="target"}}
    //     它若被原样带进 Code，织入后 C 阶段会报 "only available during mount evaluation" ⇒ 这里直接 D19。
    if (auto* mcall = dynamic_cast<MetaCallExpr*>(slot.get())) {
        auto* mm = dynamic_cast<MetaMemberExpr*>(mcall->callee.get());
        auto* mbase = mm ? dynamic_cast<MetaValueRefExpr*>(mm->base.get()) : nullptr;
        if (mm && mbase && mbase->name == "reflect" && mm->member == "target") {
            diag_.error(mcall->line, mcall->col,
                        "'target' may only be used as 'target.func()' in a quote");   // D19
            ok_ = false; return false;
        }
    }

    // target.func() → 闭包调用（§B.5）
    if (auto* mc = dynamic_cast<MethodCallExpr*>(slot.get())) {
        if (auto* obj = dynamic_cast<Identifier*>(mc->object.get());
            obj && targetParam_.size() && obj->name == targetParam_
            && mc->method == "func" && mc->args.empty()) {
            Value tv;
            if (visible(targetParam_, tv) && isTarget(tv) && !shadowed(targetParam_)) {
                if (!tv.funcBody) { diag_.error(mc->line, mc->col, "'target.func' is unavailable here"); return false; }
                auto call = std::make_unique<CallExpr>();
                call->callee = tv.funcBody->clone();
                for (const auto& p : tv.funcBody->params) {
                    auto id = std::make_unique<Identifier>();
                    id->name = p.name; id->line = mc->line; id->col = mc->col;
                    call->args.push_back(std::move(id));
                }
                call->line = mc->line; call->col = mc->col;
                slot = std::move(call);
                return true;
            }
        }
        // 兜底递归
        if (!expr(mc->object)) return false;
        for (auto& a : mc->args) if (!expr(a)) return false;
        return true;
    }

    // 普通标识符
    if (auto* id = dynamic_cast<Identifier*>(slot.get())) {
        const std::string name = id->name;
        if (shadowed(name)) return true;                       // M7：遮蔽优先
        Value v;
        if (!visible(name, v)) return true;                    // 其余名字保留
        if (isTarget(v)) {                                     // target 非 func() 用法
            diag_.error(id->line, id->col, "'target' may only be used as 'target.func()' in a quote");  // D19
            ok_ = false; return false;
        }
        if (!quotable(v)) {                                    // D20
            diag_.error(id->line, id->col,
                "value of type '" + reflectViewTypeName(v.s) + "' cannot be quoted into a Code");
            ok_ = false; return false;
        }
        slot = valueToAst(v, id->line, id->col);
        return true;
    }

    // 其余节点：递归（FunExpr 体跳过）
    if (auto* fe = dynamic_cast<FunExpr*>(slot.get())) return true;    // M2
    // M2 补充：`forEachExprChild` 会把 `QuoteExpr::block` / `EvalBlockExpr::block` 以
    // `unique_ptr<ASTNode>` 代理形式回调（AstWalk.h:167-170 + visitBlockSlot）；
    // 但它是 Stmt，`forEachExprChild` 对 Stmt 会 assert（:182）⇒ 必须在这里跳过。
    // 语义后果：嵌套 `Aura{}` / `#{...}` 内的名字**不替换**，且 P6 不支持嵌套引述（会留到 Sema → D11）。
    forEachExprChild(*slot, [&](std::unique_ptr<ASTNode>& child) {
        if (!ok_ || !child) return;
        if (dynamic_cast<Stmt*>(child.get())) return;      // Block 代理：不下钻
        expr(child);
    });
    return ok_;
}
```

> `quotable(v)`：`Int/Float/Bool/String/None` 为 true，其余 false（D20）。**定义已上移到 `expr()` 之前**（R1）。
> `forEachExprChild` 的签名是 `template<class F> void forEachExprChild(ASTNode& node, F&& f)`，回调形参为 `std::unique_ptr<ASTNode>&`（`AstWalk.h:65-70`）——直接照用即可。

### 2.11 `src/CompileTime/AnnotatePass.h` / `.cpp`（新增）

`AnnotatePass.h`：

```cpp
#pragma once
// feature-21 Phase 6（B2）：注解器应用 + 织入 + 语句位 Code 注入。
// 位置：EvalPass A+B 之后、C 之前（main.cpp）。
#include <map>          // H3：bindArgs 的 std::map
#include <string>
#include <vector>
#include "DeclIndex.h"
#include "Evaluator.h"
#include "MountTable.h" // H3：ct::MountRecord 的完整定义（按值定义）
#include "Value.h"
#include "../AST/Stmt.h"
#include "../Diag/DiagnosticEngine.h"

namespace Aura { struct Program; }
namespace Aura::ct {
class MetaRegistry;
class MountTable;
class TypeIndex;

class AnnotatePass {
public:
    AnnotatePass(DiagnosticEngine& diag, const DeclIndex& index, std::string modulePath,
                 const MetaRegistry* registry, const MountTable* mounts,
                 const TypeIndex* typeIndex);
    // 返回 false = 有诊断
    bool run(Program& program);

private:
    // 语句位 Code 注入（R4/戊）；C7：递归进入所有嵌套 block
    void injectSplice(Decl& d);
    bool spliceInBlock(BlockStmt& b);
    // H6：语句位 `#c` 的「Code 生产者」识别（D1/D2/D21）
    const FunDecl* resolveCodeProducer(const MetaCallExpr& mc);
    // 注解器应用（B 部分）
    void applyAnnotators(Decl& d);
    void applyOne(FunDecl& f, const MetaCallExpr& mc);
    // D18：`#fun`/method 体内的 CodeSpliceStmt
    void scanComptimeBodies(Decl& d);
    // 实参绑定（D4/D5/D13/D14/D21）；返回不含 target 的业务实参
    std::vector<Value> bindArgs(const MetaCallExpr& mc, const FunDecl& ann,
                                const std::string& targetParam);

    DiagnosticEngine& diag_;
    const DeclIndex& index_;
    std::string modulePath_;
    const MetaRegistry* metaRegistry_;
    const MountTable* mounts_;
    const TypeIndex* typeIndex_;
    Evaluator ev_;                    // C2：自建 Evaluator（N2），走构造初始化列表
    bool ok_ = true;
};
}
```

**构造函数实现**（`AnnotatePass.cpp`）：

```cpp
AnnotatePass::AnnotatePass(DiagnosticEngine& diag, const DeclIndex& index, std::string modulePath,
                           const MetaRegistry* registry, const MountTable* mounts,
                           const TypeIndex* typeIndex)
    : diag_(diag), index_(index), modulePath_(std::move(modulePath)),
      metaRegistry_(registry), mounts_(mounts), typeIndex_(typeIndex),
      ev_(diag, index, modulePath_, EvalLimits{}) {          // 注意：modulePath_ 声明在 ev_ 之前
    ev_.setMetaRegistry(metaRegistry_);
    ev_.setMountTable(mounts_);
    ev_.setTypeIndex(typeIndex_);
}
```

> **C2**：数据成员与成员函数**必须**在类定义里声明（不能只写在 `.cpp`）；`Evaluator ev_` 无默认构造 ⇒ 必须走初始化列表，且 `modulePath_` 的声明顺序要在 `ev_` 之前。

**前置声明（C1）**：下面这些自由函数在 `applyOne` / `spliceInBlock` 里被调用，但定义写在**本节末尾**——C++ 要求调用点可见声明，所以必须先在**文件顶部**（匿名 namespace 内）声明：

```cpp
namespace {
bool isCodeReturn(const Decl& d);
std::string targetParamName(const FunDecl& f);
bool hasTargetParam(const FunDecl& f);
std::shared_ptr<FunExpr> makeClosure(const FunDecl& f);
void checkNestedAnnotator(const BlockStmt& body, DiagnosticEngine& diag);
}
```

`AnnotatePass.cpp` 主流程（可执行骨架）：

```cpp
bool AnnotatePass::run(Program& program) {
    // ① 语句位 Code 注入（M1：必须在注解器织入之前）
    for (auto& d : program.decls) if (d) injectSplice(*d);
    // ② 注解器应用（从近到远）
    for (auto& d : program.decls) if (d) applyAnnotators(*d);
    // ③ D18：`#fun`/`#method` 体内残留 CodeSpliceStmt
    for (auto& d : program.decls) if (d) scanComptimeBodies(*d);
    return !diag_.hasErrors();
}
```

`applyAnnotators`：

```cpp
void AnnotatePass::applyAnnotators(Decl& d) {
    if (isComptimeDecl(d)) {
        // M2：`#type`/`#fun` 上贴 `#ann()` 不能静默消失
        for (auto& p : d.metaPrefixes)
            if (dynamic_cast<MetaCallExpr*>(p.get())) {
                diag_.error(p->line, p->col, "annotators are only supported on 'fun' in Phase 6");   // D9
                break;
            }
        return;
    }
    if (!dynamic_cast<FunDecl*>(&d)) {
        // 有 MetaCallExpr 前缀但不是 fun ⇒ D9
        for (auto& p : d.metaPrefixes)
            if (dynamic_cast<MetaCallExpr*>(p.get())) {
                diag_.error(p->line, p->col, "annotators are only supported on 'fun' in Phase 6");
                return;
            }
        return;
    }
    auto& f = static_cast<FunDecl&>(d);
    // 从近到远：metaPrefixes 源码序 ⇒ rbegin
    for (auto it = f.metaPrefixes.rbegin(); it != f.metaPrefixes.rend(); ++it) {
        auto* mc = dynamic_cast<MetaCallExpr*>(it->get());
        if (!mc) continue;
        applyOne(f, *mc);
        *it = nullptr;                        // 已消费（终审 §三-4）
    }
    // C6：真实清除（不是占位）——C++20 的 std::erase_if
    std::erase_if(f.metaPrefixes,
                  [](const std::unique_ptr<ASTNode>& p) { return p == nullptr; });
}
```

`applyOne(f, mc)`：

```cpp
void AnnotatePass::applyOne(FunDecl& f, const MetaCallExpr& mc) {
    // C3：callee 是 unique_ptr<ASTNode>，取 MetaValueRefExpr::name（不是字符串）
    const auto* ref = dynamic_cast<const MetaValueRefExpr*>(mc.callee.get());
    if (!ref) { diag_.error(mc.line, mc.col, "annotator name must be a '#fun' identifier"); return; }
    const std::string name = ref->name;

    // 1. 解析注解器（D1/D2/D3）
    bool amb = false;
    const FunInfo* fi = index_.fun(name, modulePath_, &amb);
    if (amb) { diag_.error(mc.line, mc.col, "ambiguous compile-time function '#" + name + "'"); return; }
    if (!fi) { diag_.error(mc.line, mc.col, "undefined compile-time function '#" + name + "'"); return; }   // D1
    if (!fi->isComptime) {
        diag_.error(mc.line, mc.col, "annotator '" + name + "' must be declared with '#fun'"); return;   // D2
    }
    const FunDecl& ann = *fi->decl;
    if (!isCodeReturn(ann)) {
        diag_.error(mc.line, mc.col, "annotator '" + name + "' must return 'Code'"); return;              // D3
    }

    // 2. 目标泛型（D15）
    if (!f.typeParams.empty()) {
        diag_.error(mc.line, mc.col,
                    "annotators on generic functions are not supported (Phase 6)"); return;
    }

    // 3. 注解器**必须**有 target（主人 2026-11-30：没有 Target 的 `#fun -> Code` 不是注解器，是 Code 生产者）
    const std::string tParam = targetParamName(ann);      // 仅「末位是 #reflect.Target」时非空
    if (tParam.empty()) {
        if (hasTargetParam(ann)) {
            diag_.error(mc.line, mc.col,
                        "annotator '" + name + "' must declare 'target' as its last parameter"); return;   // D6
        }
        diag_.error(mc.line, mc.col,
                    "'#" + name + "' is not an annotator (missing a 'target: #reflect.Target' parameter)"); return;  // D22
    }

    // 4. 绑定实参（D4/D5/D13/D14/D23）
    std::vector<Value> args = bindArgs(mc, ann, tParam);
    if (!ok_) return;

    // 5. 构造 Target（funcBody = 当前 body 的闭包）
    ct::MountRecord rec;
    rec.decl = &f;
    rec.at   = &mc;
    rec.modulePath = modulePath_;
    Value target = ev_.makeTargetView(rec);
    target.funcBody = makeClosure(f);                     // §B.5
    args.push_back(std::move(target));

    // 6. 调用 + 写回（M2：逐注解器捕获；C5：EvalFailure 只有 node）
    try {
        Evaluator::CurrentMountGuard g(ev_, &rec);
        Value code = ev_.callAnnotator(ann, fi->typeParams, std::move(args), tParam, mc);   // C4 顺序
        if (!code.code) {
            diag_.error(mc.line, mc.col, "internal error: annotator returned an empty Code value"); return;   // M4
        }
        f.body.reset(static_cast<BlockStmt*>(code.code->clone().release()));                // N6
        // H5：D10——新 body 顶层声明上若还有注解器前缀，说明是嵌套应用
        checkNestedAnnotator(*f.body, diag_);
    } catch (const EvalFailure& e) {
        const int line = e.node ? e.node->line : mc.line;
        const int col  = e.node ? e.node->col  : mc.col;
        diag_.error(line, col, e.message);
    }
}
```

> **D22 的语义（主人确认）**：`#fun make(x: int) -> Code` **不是注解器**——它是 Code 生产者，走语句位注入（`#const c = #make(1)` + `#c`）/ `#const` / 表达式位；只有带 `target: #reflect.Target` 形参的才是注解器，才能作声明前缀。
> **M1/M1-revised**：上一轮「允许无 target 的注解器」已撤销。
```

> **C5**：`EvalFailure` 只有 `node` / `message` / `stack`（`Evaluator.h:44-47`），**没有** `line`/`col`。
> **M1**：`targetParamName` 只在「末位形参是 `#reflect.Target`」时返回名字；`hasTargetParam` 判断任意位置是否存在——两者一起才能区分「无 target（合法）」与「有但不在末位（D6）」。
> **C4**：`callAnnotator(ann, typeParams, args, tParam, mc)`——`tParam` 在 `mc` 之前。

`makeClosure(f)`（§B.5）——**定义见本节「五个 helper」代码块（`:1122` 附近）**，与其余四个 helper 同处一个匿名 namespace（R2）；本节的调用点（`applyOne`）靠 `:769` 的前置声明可见。要点：

- `cloneParam`（`src/AST/Stmt.h:22`，inline）搬形参 —— H1：闭包**带原函数形参**，不靠捕获；
- 深拷贝 `throws` / `returnType` / `body`，并拷贝 `line`/`col`；
- **不加 `static`**：匿名 namespace 已提供内部链接，加了反而可能与前置声明的链接性判断混淆。

`injectSplice`（§B.8 / R4）：

```cpp
void AnnotatePass::injectSplice(Decl& d) {
    if (isComptimeDecl(d)) return;                        // C8：D18 归 scanComptimeBodies
    if (auto* f = dynamic_cast<FunDecl*>(&d); f && f->body) spliceInBlock(*f->body);
    // MethodDecl::body 也是 unique_ptr<BlockStmt>（Stmt.h:651）
    if (auto* m = dynamic_cast<MethodDecl*>(&d); m && m->body) spliceInBlock(*m->body);
}

// C7：收集语句的**直接子块**（与 QuoteSubstitute::stmt 同清单；SpawnStmt 体不支持，见下）
static void childBlocks(Stmt& s, std::vector<BlockStmt*>& out) {
    if (auto* b = dynamic_cast<BlockStmt*>(&s)) { out.push_back(b); return; }   // H4：裸块 `{ ... }`
    if (auto* n = dynamic_cast<IfStmt*>(&s)) {
        if (n->thenBranch) out.push_back(n->thenBranch.get());
        for (auto& ei : n->elseIfs) if (ei.body) out.push_back(ei.body.get());
        if (n->elseBranch) out.push_back(n->elseBranch.get());
        return;
    }
    if (auto* n = dynamic_cast<WhileStmt*>(&s))   { if (n->body) out.push_back(n->body.get()); return; }
    if (auto* n = dynamic_cast<ForStmt*>(&s))     { if (n->body) out.push_back(n->body.get()); return; }
    if (auto* n = dynamic_cast<LoopStmt*>(&s))    { if (n->body) out.push_back(n->body.get()); return; }
    if (auto* n = dynamic_cast<TryCatchStmt*>(&s)) {
        if (n->tryBody)   out.push_back(n->tryBody.get());
        if (n->catchBody) out.push_back(n->catchBody.get());
        return;
    }
    if (auto* n = dynamic_cast<SyncStmt*>(&s))    { if (n->body) out.push_back(n->body.get()); return; }
    if (auto* n = dynamic_cast<SyncForStmt*>(&s)) { if (n->body) out.push_back(n->body.get()); return; }
    if (auto* n = dynamic_cast<LockStmt*>(&s))    { if (n->body) out.push_back(n->body.get()); return; }
    if (auto* n = dynamic_cast<MatchStmt*>(&s)) {
        for (auto& c : n->cases)
            if (auto* cb = dynamic_cast<BlockStmt*>(c.body.get())) out.push_back(cb);
        return;
    }
    // SpawnStmt::body 是 vector<unique_ptr<Stmt>>（不是 BlockStmt）⇒ P6 不注入 spawn 体；
    // 其中的 CodeSpliceStmt 会留到 C/Sema，命中 D16 泄漏防御。
}

bool AnnotatePass::spliceInBlock(BlockStmt& b) {
    // C7：先递归所有嵌套块（自底向上），保证 if/while/for 等内部的占位也被处理
    std::vector<BlockStmt*> kids;
    for (auto& s : b.stmts) if (s) childBlocks(*s, kids);
    for (auto* cb : kids) spliceInBlock(*cb);

    // 再处理当前层的直接 CodeSpliceStmt
    std::vector<std::unique_ptr<Stmt>> out;
    out.reserve(b.stmts.size());
    for (auto& s : b.stmts) {
        if (!s) { out.push_back(nullptr); continue; }
        if (auto* ph = dynamic_cast<CodeSpliceStmt*>(s.get())) {
            // H6：先识别 Code 生产者（D1 未定义 / D2 非 #fun / D21 带 target），再求值
            if (auto* mcp = dynamic_cast<MetaCallExpr*>(ph->value.get())) {
                if (!resolveCodeProducer(*mcp)) continue;
            }
            try {
                Env env;
                Value v = ev_.evalExpr(*ph->value, env).wait();
                if (!(v.kind == Value::Kind::Record && v.s == kCodePrefix)) {
                    diag_.error(ph->line, ph->col, "'#c' is not a Code value");   // D17
                    continue;
                }
                if (!v.code) {                                                    // M4：判空
                    diag_.error(ph->line, ph->col, "internal error: empty Code value");
                    continue;
                }
                for (const auto& st : v.code->stmts) {
                    if (!st) continue;
                    auto cp = std::unique_ptr<Stmt>(static_cast<Stmt*>(st->clone().release()));
                    // 注入进来的语句若自身含嵌套块，也要递归（块里可能还有占位）
                    std::vector<BlockStmt*> inner;
                    childBlocks(*cp, inner);
                    for (auto* ib : inner) spliceInBlock(*ib);
                    out.push_back(std::move(cp));
                }
            } catch (const EvalFailure& e) {
                const int line = e.node ? e.node->line : ph->line;
                const int col  = e.node ? e.node->col  : ph->col;
                diag_.error(line, col, e.message);
            }
            continue;
        }
        out.push_back(std::move(s));
    }
    b.stmts = std::move(out);
    return true;
}
```

**`scanComptimeBodies`（D18）与 `bindArgs`（D4/D5/D13/D14）**：

```cpp
// D18：`#fun` / `#method` 体内出现 CodeSpliceStmt（injectSplice 已跳过它们）
void AnnotatePass::scanComptimeBodies(Decl& d) {
    if (!isComptimeDecl(d)) return;
    BlockStmt* body = nullptr;
    if (auto* f = dynamic_cast<FunDecl*>(&d))        body = f->body.get();
    else if (auto* m = dynamic_cast<MethodDecl*>(&d)) body = m->body.get();
    if (!body) return;
    std::vector<BlockStmt*> stack{body};
    while (!stack.empty()) {
        BlockStmt* cur = stack.back();
        stack.pop_back();
        for (auto& s : cur->stmts) {
            if (!s) continue;
            if (auto* ph = dynamic_cast<CodeSpliceStmt*>(s.get())) {
                diag_.error(ph->line, ph->col,
                            "code injection is not allowed inside a '#fun' body");   // D18
                continue;
            }
            std::vector<BlockStmt*> kids;
            childBlocks(*s, kids);
            for (auto* k : kids) stack.push_back(k);
        }
    }
}

// 注解器实参绑定：全命名、target 不许手写、不支持默认参数
std::vector<Value> AnnotatePass::bindArgs(const MetaCallExpr& mc, const FunDecl& ann,
                                          const std::string& targetParam) {
    std::vector<const Param*> business;
    for (const auto& p : ann.params)
        if (p.name != targetParam) business.push_back(&p);

    std::vector<Value> out;                      // ← 按形参序的输出
    std::map<std::string, Value> named;
    Env env;                                     // 实参求值环境（注解器无自由变量）
    for (auto& a : mc.args) {
        auto* as = a ? dynamic_cast<AssignExpr*>(a.get()) : nullptr;
        auto* id = as ? dynamic_cast<Identifier*>(as->target.get()) : nullptr;
        if (!as || !id) {
            diag_.error(a ? a->line : mc.line, a ? a->col : mc.col,
                        "annotator arguments must be named ('tag = value')");     // D4
            ok_ = false; return {};
        }
        const std::string n = id->name;
        if (!targetParam.empty() && n == targetParam) {
            diag_.error(as->line, as->col, "'target' is injected by the compiler; do not pass it");  // D5
            ok_ = false; return {};
        }
        if (named.count(n)) {
            diag_.error(as->line, as->col, "duplicate annotator argument '" + n + "'");              // D13
            ok_ = false; return {};
        }
        Value v;
        try { v = ev_.evalExpr(*as->value, env).wait(); }
        catch (const EvalFailure& e) {
            const int line = e.node ? e.node->line : as->line;
            const int col  = e.node ? e.node->col  : as->col;
            diag_.error(line, col, e.message);
            ok_ = false; return {};
        }
        named.emplace(n, std::move(v));
    }
    // M1（D23）：未知实参名（形参表里没有这个名字）
    for (const auto& [n, unused] : named) {
        bool known = false;
        for (const auto* p : business) if (p->name == n) { known = true; break; }
        if (!known) {
            diag_.error(mc.line, mc.col, "unknown annotator argument '" + n + "'");   // D23
            ok_ = false; return {};
        }
    }
    // P6：不支持默认参数 ⇒ 缺任何业务形参都是 D14（F2）
    for (const auto* p : business) {
        auto it = named.find(p->name);
        if (it == named.end()) {
            diag_.error(mc.line, mc.col, "missing annotator argument '" + p->name + "'");            // D14
            ok_ = false; return {};
        }
        out.push_back(it->second);
    }
    return out;
}
```

**五个 helper（R2：前置声明与唯一定义必须在同一个匿名 namespace）**——`AnnotatePass.cpp` 顶部（§2.11「前置声明（C1）」，`:769`）的那段 `namespace { ... }` 只是**声明**；下面这块是五个函数的**唯一**定义处，它们整体包在**同一个** `namespace { ... }` 内。两条 C++ 语义在这里同时成立：

1. 同一 TU 内的多个 `namespace { ... }` 块指的是**同一个**未命名命名空间（`[namespace.unnamed]`），所以 `:769` 的声明与下面这块的定义配对成立，不违反「同一 namespace」；
2. 但**不能**把定义裸写在全局作用域：那样 `isCodeReturn` 等就成了外部链接的另一个实体，而所有调用点看到的仍是匿名 namespace 里的**声明** ⇒ 链接期 `undefined reference`（R2 的原意）。

`cloneParam` 来自 `Stmt.h:22`（inline），`childBlocks` 在 §B.8 `:923` 已定义（本块之前）。`resolveCodeProducer` 是成员函数，不在此列。

```cpp
namespace {

// 返回类型是否为 `Code`（NamedType{name:"Code"}）
bool isCodeReturn(const Decl& d) {
    const auto* f = dynamic_cast<const FunDecl*>(&d);
    if (!f || !f->returnType) return false;
    const auto* nt = dynamic_cast<const NamedType*>(f->returnType.get());
    return nt && nt->name == "Code" && nt->namespacePrefix.empty();
}

// 末位形参是 `#reflect.Target` ⇒ 返回其名；否则空串
std::string targetParamName(const FunDecl& f) {
    if (f.params.empty()) return {};
    const Param& p = f.params.back();
    const auto* nt = dynamic_cast<const NamedType*>(p.type.get());
    if (!nt || nt->name != "Target" || nt->namespacePrefix.empty()) return {};
    return nt->namespacePrefix.back() == "#reflect" ? p.name : std::string{};
}

// 任意位置是否有 `#reflect.Target` 形参（用于区分 D6）
bool hasTargetParam(const FunDecl& f) {
    for (const auto& p : f.params) {
        const auto* nt = dynamic_cast<const NamedType*>(p.type.get());
        if (nt && nt->name == "Target" && !nt->namespacePrefix.empty()
            && nt->namespacePrefix.back() == "#reflect") return true;
    }
    return false;
}

// H1 / R2：把注解器的 `#fun` 声明复制成一个可调用的闭包体（带原形参，不靠捕获）
// 调用点：`§B.5 applyOne` 里的 `target.funcBody = makeClosure(f)`（该处靠顶部前置声明可见）
std::shared_ptr<FunExpr> makeClosure(const FunDecl& f) {
    auto c = std::make_unique<FunExpr>();
    for (const auto& p : f.params) c->params.push_back(cloneParam(p));   // H1：形参搬进闭包
    c->throws = f.throws;
    if (f.returnType) c->returnType.reset(static_cast<TypeExpr*>(f.returnType->clone().release()));
    if (f.body) c->body.reset(static_cast<BlockStmt*>(f.body->clone().release()));
    c->line = f.line; c->col = f.col;
    return std::shared_ptr<FunExpr>(c.release());
}

// H5（D10）：织入后的 body 若还有 `MetaCallExpr` 前缀 ⇒ 嵌套注解器应用（M3：递归进嵌套块）
void checkNestedAnnotator(const BlockStmt& body, DiagnosticEngine& diag) {
    std::vector<const BlockStmt*> stack{&body};
    while (!stack.empty()) {
        const BlockStmt* cur = stack.back();
        stack.pop_back();
        for (const auto& s : cur->stmts) {
            if (!s) continue;
            if (const auto* d = dynamic_cast<const Decl*>(s.get())) {
                for (const auto& p : d->metaPrefixes)
                    if (dynamic_cast<const MetaCallExpr*>(p.get())) {
                        diag.error(p->line, p->col,
                                   "nested annotator application is not supported (Phase 6)");   // D10
                        return;
                    }
            }
            // M3：递归进所有嵌套块（`childBlocks` 只读收集指针，const_cast 安全）
            std::vector<BlockStmt*> kids;
            childBlocks(*const_cast<Stmt*>(s.get()), kids);
            for (auto* k : kids) stack.push_back(k);
        }
    }
}
}  // namespace   // R2: 与顶部 :769 的前置声明同属一个未命名命名空间
```

**`resolveCodeProducer`（成员，H6）**——语句位的「Code 生产者」识别：

```cpp
const FunDecl* AnnotatePass::resolveCodeProducer(const MetaCallExpr& mc) {
    const auto* ref = dynamic_cast<const MetaValueRefExpr*>(mc.callee.get());
    if (!ref) { diag_.error(mc.line, mc.col, "code producer must be a '#fun' identifier"); return nullptr; }
    bool amb = false;
    const FunInfo* fi = index_.fun(ref->name, modulePath_, &amb);
    if (amb) { diag_.error(mc.line, mc.col, "ambiguous compile-time function '#" + ref->name + "'"); return nullptr; }
    if (!fi) { diag_.error(mc.line, mc.col, "undefined compile-time function '#" + ref->name + "'"); return nullptr; }   // D1
    if (!fi->isComptime) {
        diag_.error(mc.line, mc.col, "'#" + ref->name + "' must be declared with '#fun'"); return nullptr;               // D2
    }
    if (hasTargetParam(*fi->decl)) {
        diag_.error(mc.line, mc.col,
                    "'#" + ref->name + "' requires a target and cannot be used in statement position");                  // D21
        return nullptr;
    }
    return fi->decl;
}
```

> `#fun` 体内出现 `CodeSpliceStmt` ⇒ **D18**（`scanComptimeBodies`，扫描 `isComptimeDecl` 的 `FunDecl`/`MethodDecl` 体）。

### 2.12 `src/CompileTime/EvalPass.h` / `.cpp`

**(a) 删 S-D**：`EvalPass.cpp:195-198` 的 `MetaCallExpr → "annotator metadata is not implemented yet (Phase 6)"` 整段删除（`continue` 保留）。

**(b) `walkStmt` 跳过 `CodeSpliceStmt`**：`walkStmt`（`:467`）开头加：

```cpp
    if (dynamic_cast<CodeSpliceStmt*>(&s)) return;      // Phase 6：交 AnnotatePass
```

**(c) 迁移 `valueToAst`**：**按符号名删除**（§三-4：不要按行号，文件可能已漂移）——删 `EvalPass.h` 里 `valueToAst` / `typeExprFromString` 两条声明、`EvalPass.cpp` 里它们的定义与仅供它们使用的匿名 namespace helpers；4 处调用改 `ct::valueToAst(...)`，并 `#include "ValueAst.h"`。

### 2.13 `src/Sema/Checker/ExprInfer.cpp`（S-B）

`:34-42` 的文案：

```cpp
        error(expr, "compile-time expression cannot be used in runtime code");
```

> `Meta*` 节点是否各自分流：P6 不动它们的既有文案（本次只改 `QuoteExpr` 的语义；`Meta*` 在运行期表达式位仍按既有诊断）。

### 2.14 `src/CodeGen/ExprGen.cpp`（S-C）

`:271-278` 的静默注释改为诊断：

```cpp
    if (dynamic_cast<const QuoteExpr*>(&expr) ||
        dynamic_cast<const MetaConstructExpr*>(&expr) ||
        dynamic_cast<const EvalExpr*>(&expr) ||
        dynamic_cast<const EvalBlockExpr*>(&expr) ||
        dynamic_cast<const MetaValueRefExpr*>(&expr) ||
        dynamic_cast<const MetaCallExpr*>(&expr) ||
        dynamic_cast<const MetaMemberExpr*>(&expr))
        { error(expr, "compile-time expression reached code generation (internal error)"); return "/*error*/"; }
```

> **C10**：必须保留原始七类——`MetaConstructExpr` / `EvalExpr` / `EvalBlockExpr` 漏掉会落进 `return "/* ??? */"`，行为回归。

> 先确认 CodeGen 有 `hasErrors` gate（M11）：`main.cpp` 在 Sema 有错时不进 CodeGen；多文件 `runCgModule` 也受 `diag.hasErrors()` 门控。若确认，此分支只是防御。

### 2.15 泄漏防御：`CodeSpliceStmt` 到 Sema/CodeGen

- **Sema**：`SemAnalyzer::checkStmt`（[SemAnalyzer.cpp:175](src/Sema/SemAnalyzer.cpp#L175)）开头加
  ```cpp
  if (dynamic_cast<const CodeSpliceStmt*>(&stmt)) {
      error(stmt, "internal error: unresolved code splice");   // Sema 的成员 error(const ASTNode&, const std::string&)
      return;
  }
  ```
- **CodeGen**：`CodeGenerator::genStmt` 的签名是 **`void genStmt(std::ostream& cpp, const Stmt& stmt, bool isCoroutine)`**（[CodeGen.h:714](src/CodeGen/CodeGen.h#L714)）——**返回 void、写 ostream**，不存在 `return ""`：
  ```cpp
  if (dynamic_cast<const CodeSpliceStmt*>(&stmt)) {
      error(stmt, "internal error: unresolved code splice");
      return;                       // 不写任何 C++ 文本
  }
  ```

> **§三-3 / C3**：两处入口已写死，且按真实签名（Sema 用成员 `error`、CodeGen 用 `void`）。

### 2.16 `src/main.cpp`

**(a) 多文件**：`main.cpp:438`（第一遍 `runMetadata` 循环结束）与 `:440`（第二遍 `runExpressions` 开始）之间插入：

```cpp
        // ---- feature-21 Phase 6（B2）：注解器应用 + 织入（A+B 之后、C 之前）----
        for (auto& [path, mod] : mgr.modulesInternal()) {
            if (mod.isBuiltin || !mod.ast) continue;
            Aura::ct::AnnotatePass ann(diag, ctIndex, path, &metaReg, &mounts, &typeIndex);
            if (!ann.run(*mod.ast)) {
                std::cerr << "Compilation failed with " << diag.errorCount() << " error(s):\n";
                diag.print(std::cerr);
                return 1;
            }
        }
```

**(b) 单文件**（`main.cpp:206-222`）：把 `eval.run(*program)` 拆成两段，中间插 AnnotatePass：

```cpp
    {
        auto failFast = [&]() {
            std::cerr << "Compilation failed with " << diag.errorCount() << " error(s):\n";
            diag.print(std::cerr);
            return 1;
        };
        Aura::ct::DeclIndex ctIndex;
        ctIndex.addModule(opts.inputPath, *program);

        Aura::ct::EvalPass evalA(diag, ctIndex, opts.inputPath);
        evalA.setMetaDeps(&metaReg, &mounts);
        evalA.setTypeIndex(&typeIndex);
        if (!evalA.runMetadata(*program)) return failFast();

        Aura::ct::AnnotatePass ann(diag, ctIndex, opts.inputPath, &metaReg, &mounts, &typeIndex);
        if (!ann.run(*program)) return failFast();

        Aura::ct::EvalPass evalC(diag, ctIndex, opts.inputPath);
        evalC.setMetaDeps(&metaReg, &mounts);
        evalC.setTypeIndex(&typeIndex);
        if (!evalC.runExpressions(*program)) return failFast();
    }
```

> `runMetadata` / `runExpressions` 都是 public（`EvalPass.h:52-53`）。

### 2.17 构建文件：**不需要改**

> **M3**：根 `CMakeLists.txt:61-64` 是 `file(GLOB_RECURSE AURA_SOURCES CONFIGURE_DEPENDS "src/*.cpp")`；`test/CMakeLists.txt:65-70` 同样是 `GLOB_RECURSE`。
> 新增的 `src/CompileTime/*.cpp` 与 `test/compile_time/*.cpp` **自动纳入**；`src/CMakeLists.txt` **不存在**。
> 早期草稿里的「修改 CMake」是错误动作——已删除。新增文件直接落盘即可（`cmake --build` 会自动重新配置）。

---

## §3 测试

### 3.1 `test/compile_time/test_quote.cpp`（A1–A13）

用项目自研 `TEST(suite, name)` 框架（与 `test_by_predicate.cpp` 同款）。辅助函数：

```cpp
static std::unique_ptr<Program> parseAura(const std::string& src, DiagnosticEngine& diag);
static bool hasDiag(const DiagnosticEngine& diag, const std::string& needle);
```

| # | 源码要点 | 断言 |
| :-: | :-- | :-- |
| A1 | `#fun f(x: int) -> Code { return Aura { let y = x; } }` + `#const c = #f(1)` | 求值成功；`type_of` 的 name=`Code`、kind=`code` |
| A2 | 同上，检查 Code 内 AST | `y` 的初始化式是 `IntLiteral(1)` |
| A3 | `Aura { let x = 99; let y = x; }` | 内层 `x` 不被替换 |
| A4 | `Aura { log_enter(tag) }`（tag 形参） | `log_enter` 保留，`tag` → StringLiteral |
| A5 | `#const Q = Aura{ let x = 1 }` + 语句位 `#Q`（**回归**） | 仍走 Phase 2 拼接 |
| A6 | `let x = #f(1)`（Code 进运行期表达式位） | `compile-time type 'Code' cannot be used in runtime code` |
| A7 | 两次 `#f(1)` 的值 `==` | 不相等 |
| A8 | `#const c = #make()` + 语句位 `#c` | 语句被铺开 |
| A9 | A8 放在 `if` 块内 | 注入到对应 block |
| A10 | `#make` 返回 `int` + 语句位 `#c` | `'#c' is not a Code value` |
| A11 | `Aura { target.name }` / `target.func(1)` / `#reflect.target()` | D19 文案 |
| A12 | `Aura { cfg }`（cfg 是 record 类型形参） | D20 文案 |
| A13 | `let t = tag + "!"; return Aura { log(t) }` | `t` 被替换为 `"db!"` |

> **A8/A9/A10 走 AnnotatePass**，需要完整管线（parse → 单文件驱动 → EvalPass → AnnotatePass）。若单测框架难以跑完整管线，改用 `test_annotator_integration.cpp` 的「编译 + 取诊断」模式。

### 3.2 `test/compile_time/test_annotator.cpp`（B1–B6）

| # | 用例 | 断言 |
| :-: | :-- | :-- |
| B1 | void `fun` + `#fun Noop(target)->Code{return Aura{}}` + **`#Noop()`（必须带括号，见下）** | 目标体被替换为空 |
| B2 | 原稿示例（`#Logged(tag="db")` + `query(sql: string)`） | 生成代码含 `log_enter("db")` / `log_exit("db")` |

> **⚠️ 实施修正（P6-B2 实测，必读）**：注解器在**声明前缀位必须写成 `#Name(args)`（可为零参 `#Name()`）**。裸 `#Name`（无括号）会被 `ExpandConst` 当作 **`#const` 引用**处理（`ExpandConst.cpp:722-757` / `resolveConst`）⇒ 报 `'#const' reference '#Noop' is not defined`，**永远到不了 `AnnotatePass`**（`applyAnnotators` 只认 `MetaCallExpr` 前缀）。这是 Phase 2 的既有语义，不是 Phase 6 的缺陷；`plan §B.7` 的 B1 原文写的裸 `#Noop` 是笔误，已同步修正。
| B3 | 同上运行 | `db.exec(sql)` 被调用，`sql` 作为实参传入 |
| B4 | `#A` + `#B` 叠加 | 顺序 `A→B→原体→B→A` |
| B5 | D1–D10、D13–D18、D21–D23 各自最小用例 | 文案匹配 |
| B6 | `#A` 挂在 `method` 上 | D9 |

### 3.3 `test/compile_time/test_annotator_integration.cpp`（C1–C4）

编译 + 运行 `example/` 之外的临时工程（用 `ModuleManager` + 生成 C++ 字符串断言，或走 `aurac` 子进程——按现有集成测试惯例二选一）。

| # | 断言 |
| :-: | :-- |
| C1 | 原稿示例端到端编译通过，生成代码含 enter/exit |
| C2 | 注解器 Code 里含 `#(...)`，织入后 C 阶段求值成功 |
| C3 | 注解器读 `#reflect.target().name`（字段）得到 `query` |
| C4 | `#const c = #make()` 端到端 |

---

## §4 验证流程

```powershell
# 1. 编译
cmake --build build
# 2. 单测
.\test\build\aura_tests.exe
# 3. 全量回归（example/test.aura 红线 md5 5f1760a5a360f4139d176434775abddd）
#    aurac 必须在项目根运行
.\build\aurac.exe example\test.aura --cpp example\test.cpp -o example\test.exe
.\example\test.exe
# 4. 基线：1780 → 期望 1780 + 新增（A13 + B6 + C4 + B5 的分条）
```

**每阶段验收**：编译零错误 + 该阶段新增 TEST 全绿 + 全量不低于基线。

---

## §5 边界与注意（终审 §三）

1. **`target.func()` 实参可能被 Code 内同名局部变量遮蔽**（`Aura { let sql = "x"; target.func() }`）——**文档标为限制**，P6 不做唯一名改写。
2. **`FunctionFrameGuard` 只由 `callFun` 压栈**——`Aura{}` 只支持 `#fun` **函数体**；注解器默认参数已关闭（F2）；方法体（`callMethod`）不支持引述。**普通 `#fun` 的默认参数表达式里也不得出现 `Aura{}`**（此刻帧未建立 ⇒ `visible()` 一律 false，替换不到任何名字）——文档需写明。
3. **`#fun` 体内 `CodeSpliceStmt` 扫描**要覆盖 `FunDecl` 与 `MethodDecl` 体 ⇒ D18。
4. **已消费的 `metaPrefixes`** 应用后置空并 erase（避免重复处理）。
5. **`displayNameOfComptimeValue`**：`\x1fcode` 经 `Sentinel.h::stripMeta` ⇒ `"Code"`，规则 4 的文案自动正确（`compile-time type 'Code' cannot be used in runtime code`）。
6. **`Value::ident` 分配**：**复用 `Evaluator::newIdentity()`**（`Evaluator.h:219-220`，bug-121 的容器身份分配器），与 list/Optional 共用同一 `nextIdentity_`。
7. **闭包体内的 `CodeSpliceStmt`（M3，P6 不支持）**：`ExpandConst` 会下钻闭包体（`FunExpr::body`），但 P6 的注入只覆盖 `FunDecl`/`MethodDecl` 的函数体与普通控制流块 ⇒ 闭包体内的占位会残留，最终由 **D16** 泄漏防御报出。`§2.15` 的两处防御文案要写清这一点，且 `childBlocks` **不进入** `FunExpr::body`（有意为之）。

---

## §6 回滚

```powershell
# 只回滚本 Phase 触碰的文件（§三-9：不要 git checkout -- src/ test/ 一把梭）
git checkout -- src/CompileTime/Value.h src/CompileTime/Sentinel.h `
  src/CompileTime/Evaluator.h src/CompileTime/Evaluator.cpp `
  src/CompileTime/EvalPass.h src/CompileTime/EvalPass.cpp `
  src/AST/Stmt.h src/AST/AstWalk.h src/ASTPrinter.cpp `
  src/Module/ExpandConst.cpp src/Sema/Checker/ExprInfer.cpp `
  src/CodeGen/ExprGen.cpp src/main.cpp

# 新增文件（未追踪）直接删
Remove-Item -ErrorAction SilentlyContinue `
  src/CompileTime/ValueAst.h, src/CompileTime/ValueAst.cpp, `
  src/CompileTime/QuoteSubstitute.h, src/CompileTime/QuoteSubstitute.cpp, `
  src/CompileTime/AnnotatePass.h, src/CompileTime/AnnotatePass.cpp, `
  test/compile_time/test_quote.cpp, test/compile_time/test_annotator.cpp, `
  test/compile_time/test_annotator_integration.cpp
```

> `change.md` / `plan/` / `doc/` 不在 git 追踪范围时（`doc/compile-pipeline.md` 是新增），按需手工删除。

---

## §7 实施偏差汇总（2026-12-01，全部已实测）

> 本节记录**实施期发现、与上面正文不一致**的 9 条；正文对应处已就地加「⚠️ 实施修正」注记，此处只做总览。

| # | 位置 | 文档原写 | 实际落地 | 原因 |
| :-: | :-- | :-- | :-- | :-- |
| 1 | §2.1 `kCodePrefix` | `"\x1fcode"` | `"\x1f" "code"` | `\x1fc` 是一个越界 hex 转义（0x1FC > 0xFF），GCC 报 `hex escape sequence out of range`，实际退化成 `0xfc + "ode"` |
| 2 | §2.5 `StmtWalker` | `return v.visit(*n, v);` | `concept VisitsCodeSplice` 守卫 | 9 个 visitor 均无 `visit(const CodeSpliceStmt&, V&)` 重载 ⇒ 模板实例化 `no matching function`；无重载时 `return false` 与旧行为等价 |
| 3 | §2.6 `ASTPrinter` | 「在分派链里挂上」 | 只写 `CodeSpliceStmt::print` | `ASTPrinter` 没有分派链，`print` 是各节点虚成员实现 |
| 4 | §2.10 `QuoteSubstitute.h` | `class DiagnosticEngine;` 前置声明 | `#include "../Diag/DiagnosticEngine.h"` | `DiagnosticEngine` 属于 `Aura` 命名空间，在 `Aura::ct` 内前置声明会造出 `Aura::ct::DiagnosticEngine`，实参无法绑定 |
| 5 | §2.4 `CodeSpliceStmt` | （早期草稿写 `clone` 字段） | `std::unique_ptr<ASTNode> value` | 正文 §2.4 本就是 `value`；`§2.7/§2.10/§2.15` 全部消费 `value` |
| 6 | §3.2 B1 / `plan §B.7` | `#Noop`（裸名） | **`#Noop()`（必须带括号）** | 裸 `#Name` 走 `#const` 引用通道（`ExpandConst.cpp:722-757`）⇒ `'#const' reference '#Noop' is not defined`，永远到不了 `AnnotatePass` |
| 7 | `plan:444` D7 文案 | `annotator 'Logged' returned '<T>'; 'Code' expected` | `annotator '<name>' must return 'Code'` | 以本稿 §2.9(d) 的实现为准；plan 表格同步修正 |
| 8 | §2.12(a) 删 S-D 的批次 | 排在 P6-B5 | **并入 P6-B2** | 管线是 `EvalPass(A+B) → AnnotatePass`；S-D 在 EvalPass 里就把注解器前缀判死，不删则 `AnnotatePass` 永远走不到。配套把 `test_sema_meta_mount.cpp` 的 A9 改为 `A9AnnotatorPrefixSkippedInEvalPass` |
| 9 | §0 批次划分 | P6-A2 只做 `ValueAst`+`QuoteSubstitute` | **并入 §2.4/2.5/2.6** | `QuoteSubstitute::stmt` 第一段就 `dynamic_cast<CodeSpliceStmt*>` ⇒ 不先定义该节点则 A2 编不过 |

**新增缺陷**：`issues/bugs/bug-125-closure-io-param-codegen-internal-error.md`（`pending_fix`）——闭包形参为 `Io` 时 CodeGen 报 `closure reached the removed old-path generator … own unbound generic`；与 Phase 6 无关（手写闭包即可复现），但「织入到带 `io: Io` 形参的目标」会踩。

**已知限制（不修，写文档）**：D10 嵌套注解器的防御检查从源码**不可达**（块级 `fun` 被 `ExpandConst.cpp:663-668` 拒、块级元数据前缀被 `DeclParser.cpp:117-127` 拒）；单文件现用两个 `EvalPass` 实例（evalA/evalC）⇒ `nextIdentity_` 在 C 阶段从 1 重数。
