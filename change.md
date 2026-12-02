# change.md — feature-21 Phase 7 实施稿：`where`（泛型约束）

> **权威计划**：[plan/feature-21-phase7.md](plan/feature-21-phase7.md)（**v4，终审通过**）。
> **前置状态**：Phase 6 已提交 `268ffed`；全量单测 **1825/1825**；`bug-126`（隐式类型参数）已修复。
> **本稿覆盖**旧 change.md（Phase 6 实施稿）；旧版备份：`backups/change-md/change.md.20261202_192029.pre-f21-phase7.md`。
> **纪律**：实现代码精确可执行、无 placeholder；`example/`、`question.txt`、`problem.txt` 禁碰。
> **裁定记录**：Q1 = C′（内置 impl 表 + runtime helper + CodeGen 泛型分发）；Q3 = B″（`FuncSemType::where`）；Q2/Q4–Q7 按 plan §2。

---

## §0 实施顺序（一次一个阶段，每阶段编译 + 全量单测）

```
S1   结构校验 + where 载体（Symbol/FuncExport）    → W1–W10；≥1825 全绿
S2   impl 检查 + MethodSig 载体 + checkCallArgs     → W11–W13、W17
S2b  Q1-C′（runtime helper + CodeGen 泛型分发）     → max(int)/max(Point)
S3   by #f（Evaluator 接入 + makeReflectTypeView）  → W14
S4   Q3-B″（FuncSemType.where + 8 处挂接）          → W15–W16
S5   测试收尾 + 文档                                → 全量 + example 回归
```

---

## §1 文件改动总表

| 文件 | 动作 | 批次 |
| :-- | :-- | :-: |
| `src/Sema/Symbol.h` | 改：加 `const WhereClause* where` | S1 |
| `src/Module/ModuleManager.h` | 改：`FuncExport::where`（S1）、`ModuleExports::methods` 随 `MethodSig::where`（S2） | S1/S2 |
| `src/Sema/Checker/DeclChecker.cpp` | 改：3 处 `Symbol::where` 填充 + `MethodSig::where` | S1/S2 |
| `src/Sema/Checker/TypeResolver.cpp` | 改：`declareInterface` 填 `Symbol::where` | S1 |
| `src/Sema/SemAnalyzer.h` / `.cpp` | 改：`checkGenericWhere` / `evaluateWhere` / `resolveSelfTarget` / `importFuncSymbol` 填 where / `cloneMethodSig` 补字段 / `#fun`·`#type` 遍历 / `ctIndex`·`typeIndex` 注入 / `~SemAnalyzer()` | S1–S4 |
| `src/Sema/SemType.h` | 改：`MethodSig::where`（S2）、`FuncSemType::where`（S4） | S2/S4 |
| `src/Sema/SemType.cpp` | 改：`FuncSemType::clone` 复制 where | S4 |
| `src/Sema/SemTypeUtils.cpp` | 改：`joinOrigins` 保留 where 非空者 | S4 |
| `src/Sema/GenericSubstitution.cpp` | 改：`checkCallArgs` 末尾 `const WhereClause*` + where 求值 | S2 |
| `src/Sema/Checker/CallInfer.cpp` | 改：9 处调用点传 where；返回边界挂接（S4） | S2/S4 |
| `src/Sema/Checker/MetaMountChecker.cpp` | 改：`implHas` 新旧双重重载 + 内置 fallback（S2b） | S2/S2b |
| `src/Sema/TypeResolution.cpp` | 改：`applyTypeArgs` where 检查（跳过 `GenericTypeRef`）；`resolveType` 接口实例化检查 | S2 |
| `src/AST/Stmt.h` | 改：`Bound::implArgs`（`shared_ptr<TypeExpr>`） | S2 |
| `src/Parser/DeclParser.cpp` | 改：`parseBound` 保留 `implArgs` | S2 |
| `runtime/builtin/interfaces.h` | 改：`#include "string.h"` + `compare_any` / `to_string_any` | S2b |
| `src/CodeGen/CodeGen.h` | 改：`isUnboundGenericInScope` 私有辅助声明 | S2b |
| `src/CodeGen/ExprBinary.cpp` | 改：`+` 分支改用该辅助 | S2b |
| `src/CodeGen/ExprMethodCall.cpp` | 改：泛型 `cmp`/`to_string` 分发 | S2b |
| `src/CompileTime/Evaluator.h` / `.cpp` | 改：`makeReflectTypeView` public | S3 |
| `src/main.cpp` | 改：`ctIndex` 生命周期提升 + Sema 注入 | S3 |
| `test/sema/test_sema_where.cpp` | **新增** W1–W17 | S1–S4 |
| `READMEs/17-compile-time.md`、`READMEs/03-types.md` | 改：状态 + 语义 | S5 |

---

## §2 逐文件改动

### 2.1 S1：`where` 载体与结构校验

#### 2.1.1 `src/Sema/Symbol.h`

在 `Symbol` 结构内（`kind` 等字段旁）加：

```cpp
    // feature-21 Phase 7：泛型约束（指向 Decl 持有的 WhereClause；Program 全程存活）
    // 用 WhereClause* 而非 Decl* —— 只承载「约束」，避免跨模块携带整棵 AST 的耦合。
    const struct WhereClause* where = nullptr;
```

> `Symbol` 含 `unique_ptr` ⇒ 不可拷贝，插入走 `defineGlobal(std::move(sym))`，加字段零拷贝风险。

#### 2.1.2 `src/Module/ModuleManager.h`

`struct FuncExport` 加：

```cpp
    const struct WhereClause* where = nullptr;   // feature-21 Phase 7：跨模块函数的泛型约束
```

> **批次要点（终审 P1）**：本字段必须在 **S1** 加（S1 的 `importFuncSymbol` 要用），不是 S2。

#### 2.1.3 `src/Sema/Checker/DeclChecker.cpp`：3 处 `Symbol::where`

| 位置 | 填什么 |
| :-- | :-- |
| `:415-472`（`fun` 分支） | `sym.where = f->where.get();`（`f` 是 `FunDecl*`；`Decl::where` 是 `unique_ptr<WhereClause>`） |
| `:476-498`（方法分支） | `sym.where = m->where.get();` |
| `:350-356`（`type` 前向） | **`fwd.where = t->where.get();`** —— 审查 1.5：该处变量是 `Symbol fwd;` 与 `TypeDecl* t`（`sym`/`d` 不存在），在 `defineGlobal(std::move(fwd))` **之前**赋值 |

**不要**给 enum 前向（`:532-537`）填——`EnumTypeExpr` 无 `typeParams`，原稿 §5.1 不含 enum。

#### 2.1.4 `src/Sema/Checker/TypeResolver.cpp`：`declareInterface`（`:380`）

```cpp
    // 审查 1.6：形参是 `const InterfaceDecl& i`（引用），不是 `decl` 指针
    sym.where = i.where.get();           // interface 的泛型约束
```

#### 2.1.5 `src/Sema/SemAnalyzer.cpp`：`importFuncSymbol`（`:244-261`）

```cpp
    sym.where = f.where;                 // 跨模块：带出依赖模块的泛型约束（指针指向其 AST，Sema 前已全部加载）
```

#### 2.1.6 `src/Sema/SemAnalyzer.h` / `.cpp`：`checkGenericWhere`

声明（`SemAnalyzer.h`，与 `checkMetaMounts` 并列）：

```cpp
    // feature-21 Phase 7：`where` 结构校验 + `Self` 的声明期约束检查
    void checkGenericWhere(const Decl& decl);
    // `Self` → 方法所属类型（非泛型 receiver；泛型 receiver 返回空并在调用处报错）
    std::string resolveSelfTarget(const Decl& decl) const;
```

实现（`SemAnalyzer.cpp`，紧挨 `checkMetaMounts` 定义之后）：

```cpp
// feature-21 Phase 7：`where` 的结构校验（不依赖 Evaluator/DeclIndex）。
// 注意：目标集合读 **Parser 之后** 的 decl.typeParams —— bug-126 会把返回类型里的
//      自由单大写字母（T/U…）自动追加进来，只看显式 `<>` 会误杀 make_mapper。
// ---- 辅助：收集类型表达式里的 GenericTypeRef 名（MethodDecl 无 typeParams 字段）----
static void collectGenericRefsFromType(const TypeExpr* t, std::set<std::string>& out) {
    if (!t) return;
    if (auto* g = dynamic_cast<const GenericTypeRef*>(t)) { out.insert(g->name); return; }
    if (auto* n = dynamic_cast<const NamedType*>(t)) {
        for (const auto& a : n->typeArgs) collectGenericRefsFromType(a.get(), out);
        return;
    }
    if (auto* l = dynamic_cast<const ListType*>(t))  { collectGenericRefsFromType(l->elementType.get(), out); return; }
    if (auto* u = dynamic_cast<const UnionType*>(t)) { for (const auto& v : u->types) collectGenericRefsFromType(v.get(), out); return; }
    if (auto* f = dynamic_cast<const FunctionType*>(t)) {
        for (const auto& p : f->paramTypes) collectGenericRefsFromType(p.get(), out);
        collectGenericRefsFromType(f->returnType.get(), out);
        return;
    }
}

// ---- 辅助：某声明「已引入的类型参数」集合（Parser 之后的最终状态）----
// 终审 P0-1：旧式 `<T>` **不写入 decl->typeParams**（TypeParser.cpp:42-50 直接产 GenericTypeRef）
// ⇒ 必须扫 params/return；MethodDecl 无 typeParams 字段 ⇒ 只能靠 receiverTypeArgs + 类型扫描。
// 终审 P2-11 建议：优先复用既有的 `forEachGenericRef`（SemAnalyzer.h:213 / DeclChecker.cpp:59-90），
// 它已覆盖 RecordType/TupleTypeExpr 全部分支；本函数保留仅作对外壳。
void SemAnalyzer::collectDeclTypeParams(const Decl& decl, std::set<std::string>& out) const {
    if (auto* f = dynamic_cast<const FunDecl*>(&decl)) {
        out.insert(f->typeParams.begin(), f->typeParams.end());
        for (const auto& p : f->params) collectGenericRefsFromType(p.type.get(), out);   // 旧式 <T>
        collectGenericRefsFromType(f->returnType.get(), out);
        return;
    }
    if (auto* t = dynamic_cast<const TypeDecl*>(&decl)) {
        out.insert(t->typeParams.begin(), t->typeParams.end()); return;
    }
    if (auto* i = dynamic_cast<const InterfaceDecl*>(&decl)) {
        out.insert(i->typeParams.begin(), i->typeParams.end()); return;
    }
    if (auto* mt = dynamic_cast<const MetaTypeDecl*>(&decl)) {
        out.insert(mt->typeParams.begin(), mt->typeParams.end()); return;
    }
    if (auto* m = dynamic_cast<const MethodDecl*>(&decl)) {
        out.insert(m->receiverTypeArgs.begin(), m->receiverTypeArgs.end());      // Stack<T> 的 T
        for (const auto& p : m->params) collectGenericRefsFromType(p.type.get(), out);
        collectGenericRefsFromType(m->returnType.get(), out);
    }
}

// ---- 辅助：接口名存在性（符号表查询；接口经 declareInterface 注册为 SymKind::Interface）----
bool SemAnalyzer::isInterfaceName(const std::string& name) const {
    const Symbol* s = symtab_.lookupGlobal(name);      // ⚠️ lookupGlobal 的实际名字以 SymbolTable 为准
    return s && s->kind == SymKind::Interface;
}

// ---- 前三条校验（结构）；allowSelf=false 用于 `#fun`/`#type` ----
void SemAnalyzer::checkWhereTargets(const Decl& decl, bool allowSelf) {
    if (!decl.where) return;
    std::set<std::string> declared;
    collectDeclTypeParams(decl, declared);

    std::function<void(const Bound&)> checkBoundNames = [&](const Bound& b) {
        if (b.kind == Bound::Kind::Impl && !isInterfaceName(b.name))
            error(decl, "unknown interface '" + b.name + "' in 'where'");
        if (b.kind == Bound::Kind::Pack)
            for (const auto& sub : b.pack) checkBoundNames(sub);
    };

    for (const auto& item : decl.where->items) {
        if (item.target == "Self") {
            if (!allowSelf) error(decl, "'Self' is only allowed in method 'where' clauses");
            continue;                                   // Self 的约束检查在 checkGenericWhere 第 4 条
        }
        if (!declared.count(item.target)) {
            error(decl, "'" + item.target + "' is not a type parameter of this declaration");
            continue;
        }
        if (item.hasBound) checkBoundNames(item.bound);  // ← bound 是**值**（Stmt.h:382-386）
    }
}

// ---- `where` 完整校验：结构 + `Self` 声明期约束 ----
void SemAnalyzer::checkGenericWhere(const Decl& decl) {
    if (isComptimeDecl(decl)) return;      // P1-2.1：`#fun`/`#type` 交 checkComptimeWhere，避免重复报错
    if (!decl.where) return;

    const bool isMethod = dynamic_cast<const MethodDecl*>(&decl) != nullptr;
    checkWhereTargets(decl, isMethod);
    if (!isMethod) return;

    // 第 4 条：`Self` 的声明期约束（仅方法、仅 impl 界）
    const std::string selfTarget = resolveSelfTarget(decl);
    for (const auto& item : decl.where->items) {
        if (item.target != "Self") continue;
        if (selfTarget.empty()) {
            error(decl, "generic receiver is not supported in 'where { Self ... }' (Phase 7)");
            break;
        }
        std::function<void(const Bound&)> checkImpl = [&](const Bound& b) {
            if (b.kind == Bound::Kind::Impl && isInterfaceName(b.name) && !implHas(selfTarget, b.name))
                error(decl, "'" + selfTarget + "' does not implement '" + b.name + "'");
            if (b.kind == Bound::Kind::Pack)
                for (const auto& sub : b.pack) checkImpl(sub);
        };
        if (item.hasBound) checkImpl(item.bound);
    }
}

// Self → 方法所属类型（非泛型 receiver 才返回名字）
std::string SemAnalyzer::resolveSelfTarget(const Decl& decl) const {
    const auto* m = dynamic_cast<const MethodDecl*>(&decl);
    if (!m) return {};
    if (!m->receiverTypeArgs.empty()) return {};     // 泛型 receiver 不支持（Q2）
    return m->receiverType;                          // 跨模块带限定名时与 recordTypeKey 的一致性见 §5-11
}
```

> **`SymbolTable` 查询 API 的实测点**：`symtab_.lookupGlobal` 的实际名字/返回类型以 `src/Sema/SymbolTable.*` 为准（审查 §1.2 指出 plan 里的 `typeSymbols_` 不存在）。同理 `error(decl, ...)` 是 `SemAnalyzer` 既有成员（`const ASTNode&` 重载）。

调用点（`SemAnalyzer.cpp:13-19` 的 `analyze()`，`checkMetaMounts()` 同层之后）：

```cpp
    for (auto& d : program.decls) if (d) checkGenericWhere(*d);
    checkComptimeWhere(program);      // 2.1.7
```

#### 2.1.7 `#fun` / `#type` 的独立遍历

```cpp
// `#fun` / `#type` 是 isComptimeDecl，不走 declareTopLevel ⇒ 单独遍历，只做前三条校验。
void SemAnalyzer::checkComptimeWhere(const Program& program) {
    for (auto& d : program.decls) {
        if (!d || !isComptimeDecl(*d)) continue;
        checkWhereTargets(*d, /*allowSelf=*/false);
    }
}
```

**头文件声明**（`SemAnalyzer.h`，全部要补，否则编译失败）：

```cpp
    void checkGenericWhere(const Decl& decl);
    void checkComptimeWhere(const Program& program);
    void checkWhereTargets(const Decl& decl, bool allowSelf);
    void collectDeclTypeParams(const Decl& decl, std::set<std::string>& out) const;
    bool isInterfaceName(const std::string& name) const;
    std::string resolveSelfTarget(const Decl& decl) const;
    bool evaluateWhere(const WhereClause& where,
                       const std::map<std::string, std::unique_ptr<SemType>>& genericMap,
                       const ASTNode& at);
    bool evaluateBound(const Bound& b, const SemType& concrete,
                       const std::string& target, const ASTNode& at);          // ← 审查 1.8：必须声明
```

**S1 验证**：`test/sema/test_sema_where.cpp` 的 W1–W10；全量 ≥ 1825 全绿。

---

### 2.2 S2：`impl` 实例化检查 + `MethodSig` 载体

#### 2.2.1 `src/Sema/SemType.h`：`MethodSig::where`

```cpp
    struct MethodSig {
        std::string name;
        std::vector<std::unique_ptr<SemType>> paramTypes;
        std::unique_ptr<SemType> returnType;
        bool throws = false;
        bool hasDefault = false;
        bool hasCppImpl = false;
        size_t defaultCount = 0;
        const WhereClause* where = nullptr;    // ← 新增（Phase 7）
    };
```

> `SemType.h` 需前置声明 `struct WhereClause;`（`Aura` 命名空间）。

**5 个构造点**（逐字段赋值即可，全仓无聚合初始化）：

| # | 位置 | 填法 |
| :-: | :-- | :-- |
| 1 | `DeclChecker.cpp:195-216`（`buildTypeMethods`） | `sig.where = m->where.get();` |
| 2 | `GenericSubstitution.cpp:143-151` | 深拷贝时 `n.where = s.where;` |
| 3 | `SemTypeUtils.cpp:212-221` | `n.where = s.where;` |
| 4 | `SemTypeUtils.cpp:438-447` | `n.where = s.where;` |
| 5 | `TypeResolver.cpp:461-466`（interface 方法占位） | `sig.where = nullptr;`（接口方法 where 范围外） |

**+ `cloneMethodSig`**（`SemAnalyzer.cpp:88-98`，在 `:96` 之后补一行）：

```cpp
    n.where = s.where;                     // feature-21 Phase 7：跨模块 where 必须随深拷贝带走
```

#### 2.2.2 `src/Sema/GenericSubstitution.cpp`：`checkCallArgs` 末尾加 where

声明（`SemAnalyzer.h:191-198`）——**审查 1.7：前 7 个参数逐字保持源码签名，只追加第 8 个**：

```cpp
    void checkCallArgs(const ASTNode& callNode,                       // ← 不是 CallExpr&
                       const std::string& calleeName,
                       const std::string& role,                        // ← 不是 const char*
                       const std::vector<const SemType*>& formalTypes,
                       const std::vector<std::unique_ptr<ASTNode>>& args,
                       std::map<std::string, std::unique_ptr<SemType>>& genericMap,
                       size_t defaultCount = 0,                        // ← 终审 P0-2：默认值 0 必须保留（CallInfer.cpp:327 只传 6 个实参）
                       const WhereClause* where = nullptr);
```

定义（`GenericSubstitution.cpp:171-178`，**不重复写默认值**）。

求值插入点：`:229`（conflict 块结束）之后、`:237`（record 字面量传播）之前：

```cpp
    // feature-21 Phase 7：泛型约束的实例化检查（参数位）
    // 审查 1.2：Sema 没有 ok_ 成员 ⇒ 用 diag_ 的错误状态跳过，避免级联误报
    if (diag_.hasErrors()) return;
    if (where) evaluateWhere(*where, genericMap, callNode);
```

#### 2.2.3 `SemAnalyzer::evaluateWhere`

```cpp
// feature-21：对一个 where 子句求值（genericMap = 类型参数 → 实际 SemType）。
// 返回 false = 已报错。Pack 内部 AND。
bool SemAnalyzer::evaluateWhere(const WhereClause& where,
                                const std::map<std::string, std::unique_ptr<SemType>>& genericMap,
                                const ASTNode& at) {
    bool ok = true;
    for (const auto& item : where.items) {
        auto it = genericMap.find(item.target);
        // 审查 P1-2.3：目标未推断出（未使用的类型参数 / 默认参数）时**跳过**，
        // 并在 §5 边界 12 写明「这类情况由既有的 cannot infer 诊断兜底，where 不重复报」
        if (it == genericMap.end() || !it->second) continue;
        if (!item.hasBound) continue;                           // 审查 1.1：hasBound 是标志，bound 是值
        ok = evaluateBound(item.bound, *it->second, item.target, at) && ok;
    }
    return ok;
}

bool SemAnalyzer::evaluateBound(const Bound& b, const SemType& concrete,
                                const std::string& target, const ASTNode& at) {
    switch (b.kind) {
        case Bound::Kind::Impl: {
            // 约束侧的实参先 resolveType 成 SemType（生命周期：见 2.2.4）
            std::vector<std::unique_ptr<SemType>> resolved;
            std::vector<const SemType*> argPtrs;
            for (const auto& te : b.implArgs) {
                resolved.push_back(resolveType(*te));          // 存容器保证存活
                argPtrs.push_back(resolved.back().get());
            }
            if (!implHas(concrete, b.name, argPtrs)) {
                error(at, "'" + semTypeDisplayName(concrete) + "' does not implement '" + b.name + "'"
                          + " (required by 'where { " + target + " ... }')");
                return false;
            }
            return true;
        }
        case Bound::Kind::Pack: {
            bool ok = true;
            for (const auto& sub : b.pack) ok = evaluateBound(sub, concrete, target, at) && ok;
            return ok;
        }
        case Bound::Kind::By:       // S3
        case Bound::Kind::Throws:
            return true;
    }
    return true;
}
```

#### 2.2.3b 两个显示名辅助（审查 1.2：`typeNameOf` / `kindOf` 都不存在）

```cpp
std::string SemAnalyzer::semTypeDisplayName(const SemType& t) const {
    // 终审 P0-5：canonicalNameOf / genericNameOf 全仓不存在 ⇒ 直接取字段
    if (auto* r = dynamic_cast<const RecordSemType*>(&t))  return r->canonicalName;
    if (auto* e = dynamic_cast<const EnumSemType*>(&t))    return e->canonicalName;
    if (auto* g = dynamic_cast<const GenericSemType*>(&t)) return g->name;
    return t.toString();   // 内置标量（终审 P2-4：实际输出需实测；若为 Int/String 则改查 BuiltinRegistry）
}

// 供 `#reflect.Type` 视图的 kind 字段：record/prim/array/optional/interface/generic
std::string SemAnalyzer::semTypeKind(const SemType& t) const {
    if (dynamic_cast<const RecordSemType*>(&t))      return "record";
    if (dynamic_cast<const EnumSemType*>(&t))        return "record";
    if (dynamic_cast<const ListSemType*>(&t))        return "array";
    if (dynamic_cast<const OptionalSemType*>(&t))    return "optional";
    if (dynamic_cast<const InterfaceSemType*>(&t))   return "interface";
    if (dynamic_cast<const GenericSemType*>(&t))     return "generic";
    return "prim";                                   // int/float/bool/string
}
```

> 两个函数的声明要加进 `SemAnalyzer.h`；`ListSemType`/`OptionalSemType` 的类名以 `SemType.h` 实际为准（`grep 'struct .*SemType'`）。

#### 2.2.4 `implHas` 双重重载（`MetaMountChecker.cpp` + `SemAnalyzer.h`）

**保留旧重载**（`SemAnalyzer.h:614` / `MetaMountChecker.cpp:100`，3 处既有调用零改动）：

```cpp
    bool implHas(const std::string& typeName, const std::string& iface) const;
```

**新增语义类型重载**（`SemAnalyzer.h` 声明 + `MetaMountChecker.cpp` 实现）：

```cpp
// feature-21 Phase 7：SemType 版本。
// 审查 P1-2.4：recordImplIfaces_ 是 map<string, set<string>>（只存**裸接口名**）
// ⇒ 本阶段 **忽略 implArgs、按裸名匹配**（不写误导性的半截分支）；精确实参比较留 Phase 8。
// 该降级同时写进 §5 边界 10 与 W13b 用例。
bool SemAnalyzer::implHas(const SemType& concrete, const std::string& iface,
                          const std::vector<const SemType*>& /*implArgs*/) const {
    return implHas(semTypeDisplayName(concrete), iface);   // 复用旧重载（含 S2b 的内置 fallback）
}
```

> ⚠️ **实施必读**：`implArgs` 的精确比较依赖 `recordImplIfaces_` 的键结构。若它只存裸接口名（当前 `:100-104` 的 `std::set<std::string>`），则 `impl Iterator<int>` 只能做「裸名匹配」——**这属于已知降级**，在 `READMEs/17` 写明「Phase 7 的接口泛型实参只做名字匹配，不做实参精确匹配」，并在 `change.md` 实施偏差里记录。

#### 2.2.5 `Bound::implArgs`（Q5）

`src/AST/Stmt.h`（`Bound`，`:374-380`）：

```cpp
struct Bound {
    // ...
    std::vector<std::shared_ptr<TypeExpr>> implArgs;   // ← 新增：`impl Iterator<int>` 的实参
};
```

> 用 `shared_ptr` 的理由：`Bound` 是**值语义**（无 clone），`WhereClause` 有 3 处 `std::make_unique<WhereClause>(*x)` 拷贝（`Stmt.h:406/442/462`）——`unique_ptr` 会让这 3 处编译失败，`shared_ptr` 无需改。**边界**：`Decl::clone()` 后与克隆体共享 `TypeExpr` 节点（只读，安全），写进 §5。

`src/Parser/DeclParser.cpp`：`parseBound` 两个 impl 分支（`:566-570` Self、`:576-580` 普通）把 `parseType()` 的结果保留：

```cpp
    // 终审 P1-6 / P1-7：保留既有 consume 诊断 + 空指针保护
    if (match(TokType::Less)) {
        while (!check(TokType::Greater) && !atEnd()) {
            auto te = parseType();                          // 可能返回 nullptr（错误恢复路径）
            if (!te) break;                                 // 停止收集，避免存入空 shared_ptr
            b.implArgs.push_back(std::shared_ptr<TypeExpr>(te.release()));
            if (!match(TokType::Comma)) break;
        }
        consume(TokType::Greater, "expected '>' after interface type arguments");   // 与 DeclParser.cpp:569/579 一致
    }
```

> 实际 token 名与 `parseType()` 的返回类型（`unique_ptr<TypeExpr>`）以 `Parser.h:249` 为准。

#### 2.2.6 `applyTypeArgs` 检查（`TypeResolution.cpp:272-281`）

```cpp
    // 审查 1.9：applyTypeArgs 的实际签名 = (unique_ptr<SemType> result, const Symbol& sym, const typeArgs)
    //           没有 decl / at ⇒ 用 sym.typeParams 与 *typeArgs.front()（TypeExpr : ASTNode ✓）
    if (sym.where) {
        std::map<std::string, std::unique_ptr<SemType>> map;
        for (size_t k = 0; k < sym.typeParams.size() && k < typeArgs.size(); ++k) {
            if (!typeArgs[k] || dynamic_cast<const GenericTypeRef*>(typeArgs[k].get())) continue;
            map[sym.typeParams[k]] = resolveType(*typeArgs[k]);
        }
        if (!map.empty()) evaluateWhere(*sym.where, map, *typeArgs.front());
    }
```

#### 2.2.7 `resolveType` 接口实例化检查（复审 P1-7）

**终审 P1-10**：`TypeResolver.cpp:9` 的 `resolveType` 里，`NamedType*` 变量是 **`n`**，符号变量是 **`sym`**（`auto* sym = symtab_.lookup(fullName);`，`:29` 附近）。在 `sym` 查到之后插：

```cpp
    // feature-21 Phase 7：interface 实例化的 where 检查（Box<NonComp>）
    if (sym && sym->kind == SymKind::Interface && sym->where && !n->typeArgs.empty()) {
        std::map<std::string, std::unique_ptr<SemType>> map;
        for (size_t k = 0; k < sym->typeParams.size() && k < n->typeArgs.size(); ++k)
            map[sym->typeParams[k]] = resolveType(*n->typeArgs[k]);
        evaluateWhere(*sym->where, map, *n);       // NamedType : TypeExpr : ASTNode ✓
    }
```

> 插入位置：`TypeResolver.cpp` 的 `resolveType` 中 `auto* sym = symtab_.lookup(fullName);` 之后、`SymKind::TypeAlias` 分支之前/之后均可（两者互斥：interface 与 type 别名是不同 `SymKind`）。

> `#type` 的实例化检查**不在本阶段**（§5 边界 9 / plan §9-6）。

#### 2.2.8 9 个 `checkCallArgs` 调用点传 where

| 位置 | 传什么 |
| :-- | :-- |
| `CallInfer.cpp:160`（`inferCall` 函数） | `sym->where` |
| `:224` | 同上（另一分支） |
| `:327` | 同上 |
| `:377`（`inferCallableCall` 单一签名） | **S2 传 `nullptr`**（`FuncSemType::where` 在 S4 才有字段——审查 1.11）；S4 再把该行改为 `sig.where` |
| `:433` / `:468` | `sym->where` / import 命名空间走 `FuncExport.where` |
| `:716` / `:793` / `:825` | 方法路径：`findRecordMethod(...)->where` |

> 统一写法：把 `const WhereClause*` 作为第 8 实参追加（默认 `nullptr` ⇒ 未传即不检查）。

**S2 验证**：W11–W13、W17；`max` / `collect` / `Grid<NonComp>`；全量 ≥ 1825。

---

### 2.3 S2b：Q1 的 C′（内置 impl 表 + runtime helper + CodeGen 泛型分发）

#### 2.3.1 `runtime/builtin/interfaces.h`

顶部补 include（`GcString` 完整定义）：

```cpp
#include "string.h"          // GcString（view/from 重载表）
```

在 `namespace aura_rt {` 内（`Comparable<T>` 之后）加：

```cpp
// ============================================================
// feature-21 Phase 7：泛型比较/字符串化的类型延迟分派
// 泛型函数体是 C++ 模板，`a.cmp(b)` 会原样生成 ⇒ 实例化成 int32_t/Color 时没有 .cmp()。
// 与 plus_generic（string.h:181-188）同款：用 if constexpr 延迟到实例化。
// ============================================================
template <class T>
int32_t compare_any(const T& a, const T& b) {
    if constexpr (std::is_convertible_v<T, GcString*>) {
        auto va = a->view(), vb = b->view();                   // string：string_view 字典序
        return va < vb ? -1 : (vb < va ? 1 : 0);
    } else if constexpr (std::is_arithmetic_v<T>) {
        return a < b ? -1 : (a > b ? 1 : 0);                   // int/float/bool（NaN 视为相等，见边界）
    } else if constexpr (std::is_pointer_v<T>) {
        return a->cmp(b);                                      // record：T*
    } else {
        return a.cmp(b);                                       // enum：值语义（`.`, 不是 `->`）
    }
}

template <class T>
GcString* to_string_any(const T& a) {
    if constexpr (std::is_convertible_v<T, GcString*>) return a;               // string：自身
    else if constexpr (std::is_arithmetic_v<T>)      return GcString::from(a); // 走既有重载表（bool→"true"）
    else if constexpr (std::is_pointer_v<T>)         return a->to_string();    // record
    else                                             return a.to_string();     // enum
}
```

#### 2.3.2 `src/Sema/Checker/MetaMountChecker.cpp`：内置 impl fallback

```cpp
// feature-21 Phase 7（Q1-C′）：内置标量视为 Comparable（string 另加 Stringer）
// 审查 P2-2：内置名与 BuiltinRegistry（int/float/bool/string）对齐，不写 int64/double
static bool builtinImpl(const std::string& typeName, const std::string& iface) {
    static const std::map<std::string, std::set<std::string>> kBuiltin = {
        {"int",    {"Comparable"}},
        {"float",  {"Comparable"}},
        {"bool",   {"Comparable"}},
        {"string", {"Comparable", "Stringer"}},
    };
    auto it = kBuiltin.find(typeName);
    return it != kBuiltin.end() && it->second.count(iface) > 0;
}
```

`implHas(const std::string&, const std::string&)` 的**完整函数体**（审查 P2-3，原函数是单表达式，改写后要保留 `it` 定义）：

```cpp
bool SemAnalyzer::implHas(const std::string& typeName, const std::string& iface) const {
    // recordImplIfaces_ 的键来自 recordTypeKey（DeclChecker.cpp:172），统一走同函数
    auto it = recordImplIfaces_.find(recordTypeKey(typeName));
    if (it != recordImplIfaces_.end() && it->second.count(iface) > 0) return true;   // 用户显式 impl 优先
    return builtinImpl(typeName, iface);                                             // 内置 fallback（S2b）
}
```

#### 2.3.3 `src/CodeGen/CodeGen.h`：私有辅助

```cpp
    // feature-21 Phase 7（S2b）：操作数是否为「本模板内未绑定的泛型参数」。
    // 原为 ExprBinary.cpp `+` 分支的局部 lambda（:132-139），提为成员供 genMethodCall 共用。
    bool isUnboundGenericInScope(const SemType* type) const;
```

实现（`ExprBinary.cpp`，替换原 lambda）：

```cpp
bool CodeGenerator::isUnboundGenericInScope(const SemType* type) const {
    if (!type) return false;
    auto* g = dynamic_cast<const GenericSemType*>(type);
    if (!g || !g->resolvedName.empty()) return false;
    return std::ranges::any_of(currentTParams_, [&](const auto& tp) { return tp == g->name; });
}
```

`+` 分支改为调用成员（行为不变）。

#### 2.3.4 `src/CodeGen/ExprMethodCall.cpp`：泛型 `cmp`/`to_string` 分发

`genMethodCall` 开头（union 判定 `:94-97` 之后、`sync` 特判之前）：

```cpp
    // feature-21 Phase 7（Q1-C′）：泛型 T 上的 cmp/to_string ⇒ runtime if constexpr 分派
    if (e.object && isUnboundGenericInScope(e.object->inferredType)) {
        if (e.method == "cmp" && e.args.size() == 1) {
            std::vector<std::pair<std::string, const SemType*>> gcArgs;
            gcArgs.emplace_back(genExpr(*e.object, isCoroutine), e.object->inferredType);
            gcArgs.emplace_back(genExpr(*e.args[0], isCoroutine), e.args[0]->inferredType);
            return genGcRootedArgs(gcArgs, "aura_rt::compare_any({0}, {1})", isCoroutine);
        }
        if (e.method == "to_string" && e.args.empty()) {
            std::vector<std::pair<std::string, const SemType*>> gcArgs;
            gcArgs.emplace_back(genExpr(*e.object, isCoroutine), e.object->inferredType);
            return genGcRootedArgs(gcArgs, "aura_rt::to_string_any({0})", isCoroutine);
        }
    }
```

**S2b 验证**：`max(1, 2)`（int）与 record 版各一遍；`report` 的 `to_string`；全量 + `example/` 回归。

---

### 2.4 S3：`by #f`（泛型侧谓词）

#### 2.4.1 `src/CompileTime/Evaluator.h` / `.cpp`：`makeReflectTypeView` public

```cpp
    // feature-21 Phase 7：构造 `#reflect.Type` 视图（Sema 侧 `by #f` 用）
    // 审查 1.14：id 用 **uint32_t**（与匿名 namespace 的 makeTypeView(name, kind, uint32_t id) 一致）
    ct::Value makeReflectTypeView(const std::string& name, const std::string& kind, std::uint32_t id);
```

> 审查 1.15：`Value` 在 `namespace Aura::ct` 内（`Value.h:25`）；声明写在 `Evaluator.h`（`namespace Aura::ct`）里可直接用 `Value`，**调用侧在 `Aura` 命名空间必须写 `ct::Value`**。

实现直接转发匿名 namespace 里的 `makeTypeView(name, kind, id)`（`Evaluator.cpp:64-71`）。

#### 2.4.2 `SemAnalyzer` 注入（`SemAnalyzer.h` / `.cpp`）

```cpp
    // SemAnalyzer.h 的前置声明块（:22-27）**必须补**（终审 P0-4）：
    // namespace ct { class DeclIndex; class TypeIndex; class Evaluator; }

    // 成员
    const ct::DeclIndex*  ctIndex_  = nullptr;
    const ct::TypeIndex*  typeIndex_ = nullptr;
    std::unique_ptr<ct::Evaluator> evaluator_;        // 每模块一个（Sema 并行安全）
    ~SemAnalyzer();                                   // ← 必须：unique_ptr<Evaluator> 的不完整类型析构
```

```cpp
SemAnalyzer::~SemAnalyzer() = default;                 // 定义放 .cpp（Evaluator 完整类型可见）

// 注入：索引 + modulePath_ 一起给（审查 P1-2.6：plan 没写 modulePath_ 由谁赋值，
//       而 callTypePredicate 要用 typeIndex_->find(name, modulePath_)）
void SemAnalyzer::setComptimeDeps(const ct::DeclIndex* idx, const ct::TypeIndex* ti,
                                  std::string modulePath) {
    ctIndex_   = idx;
    typeIndex_ = ti;
    modulePath_ = std::move(modulePath);              // modulePath_ 是既有成员（SemAnalyzer.h:572）
    if (idx) {
        // 审查 1.16：Evaluator 必须在这里**创建并注入**，否则 S3 的 evaluator_-> 是空指针
        evaluator_ = std::make_unique<ct::Evaluator>(diag_, *idx, modulePath_, ct::EvalLimits{});
        if (ti) evaluator_->setTypeIndex(ti);
    }
}
```

> `ct::Evaluator` 的构造签名以 `Evaluator.h` 实际为准（Phase 6 的 `AnnotatePass` 用过同一模式：`ev_(diag, index, modulePath_, EvalLimits{})`）。

#### 2.4.3 `SemAnalyzer::callTypePredicate`

```cpp
// feature-21 Phase 7：调用 `by #f` 谓词（收 #reflect.Type，返 bool）
bool SemAnalyzer::callTypePredicate(const FunDecl& pred, const SemType& concrete, const ASTNode& at) {
    if (!evaluator_) return true;                       // 未注入 ⇒ 保守放行（S3 前）
    const std::string name = semTypeDisplayName(concrete);   // 审查 1.2：typeNameOf 不存在
    const std::string kind = semTypeKind(concrete);          // 同上
    // 审查 1.14：TypeIndex::find 返回 const TypeEntry*，不是整数
    const ct::TypeEntry* e = typeIndex_ ? typeIndex_->find(name, modulePath_) : nullptr;
    const std::uint32_t id = e ? e->id : 0;
    ct::Value view = evaluator_->makeReflectTypeView(name, kind, id);   // 审查 1.15：Aura 内要 ct::
    return evaluator_->callMountPredicate(pred, {}, view, at);
}
```

`evaluateBound` 的 `Bound::Kind::By` 分支：

```cpp
        case Bound::Kind::By: {
            // 审查 1.16：DeclIndex 的查询 API 以实测为准（plan 的 `index_.fun(name, modulePath_)` 未核实）
            const FunDecl* f = lookupComptimeFun(b.name);
            if (!f) { error(at, "unknown compile-time function '#" + b.name + "'"); return false; }
            if (!callTypePredicate(*f, concrete, at)) {
                error(at, "constraint 'by #" + b.name + "' returned false for '"
                          + semTypeDisplayName(concrete) + "'");
                return false;
            }
            return true;
        }
```

`lookupComptimeFun` 的完整实现（审查 1.16：不能留空）：

```cpp
// 从 DeclIndex 查 `#fun` 声明（签名以 src/CompileTime/DeclIndex.h 实测为准）
const FunDecl* SemAnalyzer::lookupComptimeFun(const std::string& name) const {
    if (!ctIndex_) return nullptr;
    bool amb = false;
    const ct::FunInfo* fi = ctIndex_->fun(name, modulePath_, &amb);   // ← 实测签名
    if (amb || !fi || !fi->isComptime) return nullptr;
    return fi->decl;
}
```

#### 2.4.4 `src/main.cpp`：`ctIndex` 生命周期提升

- 单文件：把 `:218` 的 `Aura::ct::DeclIndex ctIndex;` 从 `{}` 块**提到函数级**（与 `:190` 的 `typeIndex` 同层）；
- 多文件：把 `:425` 的 `ctIndex` 提到 `:423` `typeIndex` 同层；
- 注入（**终审 P0-3：三参数 + 取地址**）：
  - 单文件：`sema.setComptimeDeps(&ctIndex, &typeIndex, opts.inputPath);`（`:253` 之后）
  - 多文件：`sema.setComptimeDeps(&ctIndex, &typeIndex, mod->sourcePath);`（`runSemaModule` 内、`:530` 附近）

> **并发边界**：`std::async`（`:577-578`）下每模块独立 `SemAnalyzer` + 独立 `Evaluator`；`DeclIndex`/`TypeIndex` 只读。**若实测出现竞争 ⇒ Plan B**：EvalPass 阶段单线程预计算 `by #f` 判定表，Sema 只查表。

**S3 验证**：W14；谓词内 `#reflect.target()` ⇒ 命中「只在挂载期可用」。

---

### 2.5 S4：Q3 的 B″（隐式闭包约束）

#### 2.5.1 `src/Sema/SemType.h`：`FuncSemType::where`

```cpp
struct FuncSemType : SemType {
    std::vector<std::unique_ptr<SemType>> paramTypes;
    std::unique_ptr<SemType> returnType;
    bool throws = false;
    const WhereClause* where = nullptr;    // ← 新增：来自返回该闭包的声明（Phase 7）
    // equals / clone / toString 按 §2.5.2 处理
};
```

#### 2.5.2 `src/Sema/SemType.cpp`

```cpp
// clone：复制 where（关键，否则返回边界挂接后一 clone 就丢）
std::unique_ptr<SemType> FuncSemType::clone() const {
    auto n = std::make_unique<FuncSemType>();
    for (const auto& p : paramTypes) n->paramTypes.push_back(p->clone());
    if (returnType) n->returnType = returnType->clone();
    n->throws = throws;
    n->where  = where;                     // ← 新增
    return n;
}
// equals：**忽略** where（保守：签名相同即兼容）
// toString：忽略 where
```

#### 2.5.3 返回边界挂接（逐点表）

| 位置 | 载体 | 处置 |
| :-- | :-- | :-- |
| `CallInfer.cpp:161-162`（inferCall 函数） | `sym->where` | 挂 |
| `:303-304`（构造） | 构造器 `Symbol::where` | 挂 |
| `:328-329`（函数类型变量） | — | **跳过**（已随 `FuncSemType` 携带） |
| `:469-470`（import 命名空间） | `FuncExport::where` | 挂 |
| `:717-718`（enum 方法） | `MethodSig::where` | 挂（实际恒空） |
| `:661-677`（接口方法） | `MethodSig::where` | 挂（实际恒空） |
| `:794-807`（record 方法） | `findRecordMethod()->where` | 挂 |
| `:826-827`（record 字段闭包） | — | **跳过** |

统一小工具（`CallInfer.cpp` 内的 lambda 或 `SemAnalyzer` 辅助）：

```cpp
// 若 where 非空且结果可转 FuncSemType ⇒ 挂上去（必要时先 clone）
static void attachWhere(std::unique_ptr<SemType>& ret, const WhereClause* where) {
    if (!where || !ret) return;
    if (auto* f = dynamic_cast<FuncSemType*>(ret.get())) { f->where = where; return; }
}
```

**8 处具体调用（**终审 P1-9**：给出所在函数与返回变量名；实际变量名以源码为准）**：

```cpp
// inferCall（函数分支，返回点 :205 前）
attachWhere(applied, sym ? sym->where : nullptr);
// inferCall（构造，:303-304）
attachWhere(applied, sym ? sym->where : nullptr);
// inferCall（import 命名空间，:469-470）
attachWhere(applied, fe.where);                       // fe = 导入的 FuncExport
// inferMethodCall（record，:794-807）
attachWhere(result, sig ? sig->where : nullptr);      // sig = findRecordMethod(...)
// inferMethodCall（enum，:717-718）
attachWhere(result, sig ? sig->where : nullptr);
// inferMethodCall（接口，:661-677）
attachWhere(result, sig ? sig->where : nullptr);
// 跳过：inferCall :328-329（函数类型变量）、inferMethodCall :826-827（record 字段闭包）
//       —— where 已随 FuncSemType（clone 复制）携带，不需再挂
```

#### 2.5.4 `inferCallableCall` 的检查（`CallInfer.cpp:377` 之后）

```cpp
        // 审查 1.12：该作用域没有 symWhere；S4 阶段这里用 sig.where（S2 阶段该处传 nullptr）
        checkCallArgs(..., nullptr /* 或 sig.where（S4） */);
        // 单一签名分支：闭包调用点的泛型实参已在本函数填充 genericMap
        if (sig.where) evaluateWhere(*sig.where, genericMap, e);
```

> **union 分支（`:380-419`）无 `genericMap` ⇒ 降级不检查**（§5 边界 2）。

#### 2.5.5 `joinOrigins`（`SemTypeUtils.cpp:584-594`）保留 where

```cpp
// 审查 1.13：dst/src 的元素是 shared_ptr<const FuncSemType> ⇒ **不能**对 d.get() 做去 const 的
// dynamic_cast。改为「相等时用带 where 的 shared_ptr 整体替换」：
    for (const auto& o : src) {
        bool hit = false;
        for (auto it = dst.begin(); it != dst.end(); ++it) {
            if ((*it)->equals(*o)) {
                hit = true;
                if (!(*it)->where && o->where) *it = o;   // 替换成带约束的那份
                break;
            }
        }
        if (!hit) dst.push_back(o);
    }
```

#### 2.5.6 跨模块

`FuncExport::where`（S1 已加）在 `SemAnalyzer.cpp:334`/`:338` 填值（**终审 P1-8：补完整代码**）：

```cpp
        case SymKind::TypeAlias:                                  // 构造器导出
            ...
            e.ctors[name] = buildFuncExport(sym.ctorParams, ctorRet, sym.throws);
            e.ctors[name].where = sym.where;                       // ← 新增
            break;
        case SymKind::Function:                                   // 函数导出
            ...
            e.funcs[name] = buildFuncExport(sym.params, sym.type.get(), sym.throws);
            e.funcs[name].where = sym.where;                       // ← 新增
            break;
```

导入侧 `importFuncSymbol`（S1 已改）会带出。

**S4 验证**：W15（`make_mapper` 负例）；W16（`describe` + 跨模块 record 方法）。

---

### 2.6 S5：文档收尾（审查 P2-1：v1 只列了文件、没写内容）

**`READMEs/17-compile-time.md`**：

| 位置 | 改动 |
| :-- | :-- |
| `:473` | 「`where` … 当前同样**只解析、不检查**」→ **已实现（Phase 7）**：实例化时检查 `impl I` / `by #f` / 多界包；`Self` 在**声明期**检查 |
| `:496` | 阶段表 `| where（泛型约束） | ✅ | ⬜ 实例化检查待 Phase 7 |` → `✅ Phase 7` |
| `:543` | 「泛型侧的 `by #f`（收 `#reflect.Type`）属 Phase 7，本阶段不做」→ `✅ Phase 7 已实现` |
| §17.6.3 末尾 | 新增「限制」段：union 签名分支不检查 / 泛型转发维持 `cannot infer` / 跨模块泛型 `type` 不检查 / `#type` 只做结构校验 / **接口泛型实参按裸名匹配（已知降级）** / 内置标量视为 `Comparable`（`string` 另有 `Stringer`） |

**`READMEs/03-types.md`**：补 `where` 一节（目标 = 类型参数 + `Self`；界 = `impl I` / `by #f` / `{}`；顶层逗号 AND；实例化时检查；`Self` 例外为声明期；`where { T }` 合法）。

**S5 验证**：全量单测 + `example/` 回归（§4）。

---

## §3 测试：`test/sema/test_sema_where.cpp`（W1–W17）

driver 照 `test/sema/test_sema_meta_mount.cpp` 的 `runMetaPipeline` 扩展（评估 `where` 需要：Parser → 符号表 → `checkGenericWhere` → 实例化点）。

| # | 用例 | 期望 |
| :-: | :-- | :-- |
| W1 | `fun f(a: <T>) -> T where { T impl Comparable }` | 通过 |
| W2 | `where { T }` | 通过 |
| W3 | `where { T impl Comparable, U impl Stringer }` | 通过 |
| W4 | `where { T : {impl Comparable, by #is_short} }` | 通过（S3 后） |
| W5 | `where { Point impl Comparable }` | 报「不是该声明的类型参数」 |
| W6 | `where { U impl Comparable }`（U 未引入） | 报 |
| W7 | `where { T impl NoSuchIface }` | 报 |
| W8 | `where { T by #notAFun }` | 报（S3） |
| W9 | `fun (self User) m() where { Self impl Comparable }` | 通过（`User` 实现了 Comparable） |
| W10 | `fun f(...) where { Self impl Comparable }` | 报「Self 只允许在方法里」 |
| W11 | `max(1, 2)` | 通过（S2b 的内置表） |
| W12 | `type Grid<T> where { T impl Comparable }` + `Grid<NonComp>` | 报 |
| W13 | `collect` + `It impl Iterator<int>` 实参是**接口值** `Iterator<string>` | 报（`implHas` 查 `recordImplIfaces_` 必然找不到） |
| W13b | 用户 record 写 `impl Iterator<string>`，传给要求 `Iterator<int>` 的 `collect` | **按裸名匹配 ⇒ 通过**（§5 边界 10 的已知降级；精确比较留 Phase 8） |
| W14 | `#fun is_hashable(t: #reflect.Type) -> bool` + `by #is_hashable` true/false/非 bool | 通过/报/报 |
| W15 | `make_mapper` 闭包调用点（实参不实现 Comparable） | 报（S4） |
| W16 | `describe`（`Self`）+ 跨模块 record 方法 | 本模块过；跨模块带 where |
| W17 | `interface Box<T> where {...}` + `Box<NonComp>` | 报（S2 改动 8） |

---

## §4 验证流程

```powershell
cmake --build build
cmake --build test/build
.\test\build\aura_tests.exe                      # 基线 1825 → 期望 1825 + 新用例
# ⚠️ 下面两条需要在项目根**人工**执行（example/ 禁 AI 触碰）
.\build\aurac.exe example\test.aura --cpp example\test.cpp -o example\test.exe
.\example\test.exe
(Get-FileHash example\test.aura -Algorithm MD5).Hash   # 必须 5F1760A5A360F4139D176434775ABDDD
```

每批结束：编译零错误 + 该批 W 用例全绿 + 全量不低于基线。

---

## §5 边界与注意

1. `where` 只校验约束满足，**不校验 body 内接口方法可用性**（Q7）。
2. **union 签名分支**（`CallInfer.cpp:380-419`）无 `genericMap` ⇒ 不检查。
3. 泛型转发（`T` → 未绑定 `U`）维持 `cannot infer`（Q6）。
4. 泛型 receiver 的 `Self` 不支持（Q2）；接口方法的 `Self` 范围外（§9-3）。
5. **`ModuleExports::types` 不带 where** ⇒ 跨模块泛型 `type` 的约束不检查。
6. **`Bound::implArgs` 用 `shared_ptr`** ⇒ `Decl::clone()` 后共享 `TypeExpr`（只读，安全）。
7. 内置标量：`int`/`float`/`bool`/`string` 视为 `Comparable`，`string` 另有 `Stringer`；用户 record 仍需显式 impl。
8. 浮点 NaN 视为相等（IEEE 全序不要求）。
9. **`#type` 的实例化检查不做**（只结构校验）。
10. **接口泛型实参（`impl Iterator<int>`）当前只做裸名匹配**（`recordImplIfaces_` 是 `map<string, set<string>>`，不存实参）——W13b 固化该降级；精确比较留 Phase 8。
11. **`Self` 的 receiver 名可能带模块限定**（跨模块方法）：旧 `implHas` 内部走 `recordTypeKey`，若限定名与表键不一致会误报——实施时用跨模块 `describe` 用例（W16）验证，必要时在 `resolveSelfTarget` 里做同样的规范化。
12. **`evaluateWhere` 对 `genericMap` 里缺失的目标静默跳过**（类型参数未被推断 / 未使用）：这类情况由既有的 `cannot infer type parameter(s)` 诊断兜底，`where` 不重复报错（审查 P1-2.3 的裁定）。

---

## §6 回滚

```powershell
# 按文件逐个回滚（不要 git checkout -- src/ 一把梭）
git checkout -- src/Sema/Symbol.h src/Module/ModuleManager.h `
  src/Sema/Checker/DeclChecker.cpp src/Sema/Checker/TypeResolver.cpp `
  src/Sema/SemAnalyzer.h src/Sema/SemAnalyzer.cpp `
  src/Sema/SemType.h src/Sema/SemType.cpp src/Sema/SemTypeUtils.cpp `
  src/Sema/GenericSubstitution.cpp src/Sema/Checker/CallInfer.cpp `
  src/Sema/Checker/MetaMountChecker.cpp src/Sema/TypeResolution.cpp `
  src/AST/Stmt.h src/Parser/DeclParser.cpp src/main.cpp `
  runtime/builtin/interfaces.h src/CodeGen/CodeGen.h `
  src/CodeGen/ExprBinary.cpp src/CodeGen/ExprMethodCall.cpp `
  src/CompileTime/Evaluator.h src/CompileTime/Evaluator.cpp

# 新增文件直接删
Remove-Item -ErrorAction SilentlyContinue test/sema/test_sema_where.cpp
```

---

## §7 实施偏差汇总（Phase 7，实施后回写）

> 实施顺序 S1 → S2 → S2b → S3 → S4 → S5 **全部完成**；每批均编译 + 全量单测；最终 **1848/1848 / 0 failed**，`example/` 回归 `aurac` rc=0 + 运行 rc=0，`example/test.aura` md5 未变。
> 下表只记**与本文档原方案不同**的点，实现细节以源码为准。

| # | 批 | 文档怎么写 | 实际怎么做 | 原因 |
| :-: | :-: | :-- | :-- | :-- |
| 1 | S2 | §2.2.8 末尾「S2 验证 W11–W13、W17」 | **W11 推迟到 S2b** | `max(1,2)` 需要 `int` 的内置 impl 表（S2b 才加）；S2 阶段 `implHas("int","Comparable")` 必为 false |
| 2 | S2 | §2.2.3 `evaluateWhere` 只跳过「map 无目标 / 无 bound」 | 额外跳过**未物化**的 `GenericSemType`（`resolvedName` 为空） | `Iterator<string>` 这类**已物化**的内置泛型也以 `GenericSemType` 表示；一律跳过会让 W13 静默通过（假绿）。判据与 `collectGenericMapping`（`GenericSubstitution.cpp:324`）同源 |
| 3 | S2 | §2.2.6 / §2.2.7 未提空实参 | 跳过空 `typeArgs[k]` 与 `GenericTypeRef` 实参 | 泛型上下文（`Box<T>` 出现在泛型声明里）防误报；与 `applyTypeArgs` 的自跳过口径一致 |
| 4 | S2 | §2.2.1 「`cloneMethodSig` 在 `:96` 之后补一行」 | 实际插在 `:101` | `cloneMethodSig` 是**匿名 namespace 自由函数**（非成员），末字段是 `defaultCount` |
| 5 | S2 | §2.2.3b 注「`toString()` 输出需实测」 | 实测 `"int"/"float"/"bool"/"string"`（小写 Aura 名，非 `Int`/`int32_t`） | 测试断言因此只匹配 `does not implement`，不绑类型名 |
| 6 | S2b | §2.3 未规定 W11 的验证方式 | **三件套**：Sema 通过 + CodeGen 产物含 `aura_rt::compare_any` + 端到端探针 | 泛型函数定义发射到 **`unit.header`**（C++ 模板必须定义可见），不是 `unit.impl`；与 `plus_generic` 用例同口径 |
| 7 | S3 | §2.4.3 `callTypePredicate` 直接 `return callMountPredicate(...)` | 加 `try/catch (const ct::EvalFailure&)` + `diag_.errorCount()` 前后比较 | `callMountPredicate` 的 bool 校验**抛异常**（`fail` 是 `[[noreturn]]`），不捕获会逃出 `analyze()` 直达 `main`；且避免「非 bool」被 catch 报一条后又被 `returned false` 重复报（实测 2 条 → 现恰好 1 条） |
| 8 | S4 | §2.5.3 表列 **8 处**挂接 | 实际 **7 处**：`CallInfer.cpp:213/314/470/498/706/750/830` | 表里「`inferCall` 的 import 分支」**不存在**（`lookupGlobal` 全文件只在 `inferMethodCall` 出现）⇒ #3 ≡ #8 |
| 9 | S4 | §2.5.3 表**漏了** `inferFunctorCall` 返回点 | 补第 8 处（`:470`，挂 `m->where`） | S2 已在 `:434` 给 functor 传 `m->where`；返回边界不挂则 `FuncSemType` 链断在 functor 上 |
| 10 | S4 | §2.5.4 假设消费端是 `inferCallableCall` 的 `sig.where` | **⚠️ 推翻**：真实消费端是 `inferCall` 的 FuncSemType 变量分支；`CallInfer.cpp:341-342` 改为 `sym->where ? sym->where : fst->where` | V36 实测：① `let m: Callable = make_mapper()` 被 `callableOriginsFromType`（`SemTypeUtils.cpp:636-637`，含未绑定泛型即 `return {}`）剔除成 erased；② 无标注 `let m = make_mapper()` 走变量分支，但 S2 该处传的是**变量符号**的 `sym->where`（恒 nullptr）⇒ 约束被丢。`inferCallableCall` 的 `sig.where` 保留作防御 / Phase 8 |
| 11 | S4 | §3 测试 W16 一条 | 拆 **W16a/b/c** 三条 | 本模块回归 + 跨模块 `Self` 正例 + 跨模块泛型**负例**（判别用例：只有 `FuncExport.where` 真被填并带过去才会报） |
| 12 | — | （无此条） | 「返回函数类型 CodeGen 缺口」**是误判，不登记 bug** | 实测 `fun f() -> fun(int) -> int { return fun(...) }` 端到端 `aurac` rc=0 + 运行正常（`scripts/f21_p7_s4_fnret.aura`）；误判来源是探针用 `throw` 占位、无 `return` ⇒ C++ `auto` 推导 void |

### 7.1 已知边界（Phase 7 不解决，已写入 README）

1. `Callable` 标注形态的泛型闭包 ⇒ `where` 不可达（origins 被剔除成 erased）；须用无标注 `let m = ...`。
2. 跨模块 **impl 关系**不导出（`recordImplIfaces_` 只含本模块）⇒ 拿 `lib::User` 当 `impl Cmp` 正例可能误报。
3. 接口泛型实参**裸名匹配**（`impl Iterator<int>` ≡ `impl Iterator<string>`），精确实参比较留 Phase 8。
4. `#type` / `#fun` 的 `where` **只做结构校验**，不做实例化检查。
5. 跨模块泛型 `type` 的 `where` 不检查（`ModuleExports::types` 不带 where）。
6. union 签名分支无 `genericMap` ⇒ 不检查；泛型转发（`T` → 未绑定 `U`）维持既有 `cannot infer`。
7. 泛型侧 `#reflect.Type` 视图只有 `name`/`kind`/`id`（无 `params`）；`kind` 对内置标量恒 `"prim"`，`id` 恒 `0`。
8. 跨模块 `by #f` 的 `#fun` 必须 `pub`（`DeclIndex::fun` 跨模块只返回 pub 条目）。


