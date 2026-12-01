# 最终审查报告：change.md（Phase 6 实施稿）

- **对象**：[change.md](file:///d:/you/Aura/change.md)
- **结论**：**需修改（仅 2 处，均为声明顺序/命名空间级）**。上一轮 C1–C4、M1、M2 已全部修正；本轮未发现新的语义错误，只剩代码可达性/链接一致性问题。

---

## 一、上一轮问题复核

| 上轮项 | 状态 | 证据 |
| :--- | :---: | :--- |
| C1 辅助函数先用后定义 | ✅（基本） | 已在 :769-776 增加 `isCodeReturn/targetParamName/hasTargetParam/makeClosure/checkNestedAnnotator` 前置声明 |
| C2 `quotable` 缺失 | ⚠️ | 已补定义（:680-688），但**位置在 `expr()` 之后**（见 R1） |
| C3 `genStmt` 返回 void | ✅ | :1226-1232 已按 `void genStmt(std::ostream&, const Stmt&, bool)` 改写 |
| C4 `QuoteSubstitute.h` 多余围栏 | ✅ | :371-408 已是完整单一代码块 |
| M1 D22 与 plan 冲突 | ✅ | plan §0.1 #22 / §B.3 已同步「注解器必须带 target」，§A.3 也注明无 target ⇒ D22 |
| M2 嵌套 `Aura{}` 表述 | ✅ | :665-668 已改为「不替换；P6 不支持嵌套引述，留到 Sema → D11」 |
| M3 D10 只扫顶层 | ✅ | `checkNestedAnnotator` 已用 `childBlocks` 递归（:1128-1149） |

---

## 二、剩余问题

### R1 `quotable` 在 `expr()` 之后定义，且无前置声明 🔴

- `QuoteSubstitute::expr` 在 :654 调用 `quotable(v)`；
- `quotable` 的定义在 :680-688；
- 全文没有 `quotable` 的前置声明；
- 代码块标注「定义见下」，但 C++ 的函数**必须在调用点之前可见**（普通函数非类成员，不存在“类内后置定义”规则）。

按文档顺序落地 ⇒ `quotable` 未声明 ⇒ 编译错误。

**修法**：把 :680-688 的匿名 namespace 块移到 `QuoteSubstitute::expr` 之前，或在文件顶部（匿名 namespace）加：

```cpp
namespace { bool quotable(const Value& v); }
```

### R2 辅助函数的「前置声明」与「定义」未显式处于同一匿名 namespace，且 `makeClosure` 的 `static` 不一致 🟠

§2.11 的前置声明块（:769-776）明确写了 `namespace { ... }`：

```cpp
namespace {
bool isCodeReturn(const Decl& d);
std::string targetParamName(const FunDecl& f);
bool hasTargetParam(const FunDecl& f);
std::shared_ptr<FunExpr> makeClosure(const FunDecl& f);
void checkNestedAnnotator(const BlockStmt& body, DiagnosticEngine& diag);
}
```

但后面的定义：

- `makeClosure`（:910）写成 **`static std::shared_ptr<FunExpr> makeClosure(...)`**（前置声明无 `static`）；
- `isCodeReturn` / `targetParamName` / `hasTargetParam` / `checkNestedAnnotator`（:1101-1128）所在代码块没有显式 `namespace {` 包裹（文档只写「匿名 namespace」）。

风险：

- 若定义放在 `Aura::ct` 命名空间而非同一个匿名 namespace：`applyOne` 里的调用会命中匿名 namespace 的**只有声明没有定义**的版本 ⇒ 链接期 `undefined reference`；
- 若两者都能被查找（匿名 namespace 的 using-directive + 直接定义），则可能产生重定义/歧义；
- `makeClosure` 的 `static` 与无 `static` 前置声明在「同一匿名 namespace」下虽通常可接受，但若定义落到 `Aura::ct` 就是两个不同实体，必须统一。

**修法（二选一，推荐 1）**：
1. 把 5 个 helper 的**定义**整体放进同一个 `namespace { ... }` 块，并删除 `makeClosure` 的 `static`（匿名 namespace 已提供内部链接）；
2. 或把前置声明块改成与定义完全同形（`static` / 非 `static` 一致），并显式注明定义所在 namespace。

---

## 三、其他检查（无需修改）

- `AnnotatePass.h` 已包含 `<map>` 与 `MountTable.h`；成员/方法声明齐全，`Evaluator ev_` 的初始化列表顺序正确。
- `applyOne` 的 `callAnnotator(ann, fi->typeParams, args, tParam, mc)` 顺序正确；`EvalFailure` 已改用 `e.node->line/col`。
- `applyAnnotators` 的 `std::erase_if` 清洗 `metaPrefixes` 正确。
- `childBlocks` 已覆盖裸 `BlockStmt`、if/while/for/loop/try/sync/lock/match；`spliceInBlock` 递归处理嵌套块与注入块。
- `spliceInBlock` 的 `resolveCodeProducer`（D1/D2/D21）与 `bindArgs`（D4/D5/D13/D14/D23）完整。
- `checkNestedAnnotator` 已递归（D10 覆盖嵌套块）。
- D22 已与 plan/§A.3 同步；嵌套 `Aura{}` 的表述已改为「不支持，留到 Sema D11」。
- `genStmt` 的泄漏防御已按真实 `void` 签名改写；`SemAnalyzer::checkStmt` 入口正确。
- `main.cpp` 单文件拆分/多文件插入 AnnotatePass 的两段代码与 `EvalPass` public 方法一致。
- CMake 无需修改（GLOB_RECURSE），§2.17 已明确。

---

## 四、最终裁决

- [ ] 通过（Approve）
- [x] **需修改（Changes Requested）**——仅 R1、R2，均为声明顺序/命名空间级

**必须修**

1. **R1** 将 `quotable` 定义移到 `QuoteSubstitute::expr` 之前，或加前置声明。
2. **R2** 确保 5 个 helper 的「前置声明」与「定义」处于同一个匿名 namespace，并统一 `makeClosure` 的 `static` 限定（推荐删除 `static`、由匿名 namespace 提供内部链接）。

修完 R1/R2 后，本实施稿可直接进入编码阶段。
