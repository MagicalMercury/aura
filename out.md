# change.md 终审报告（Phase 7 实施稿 v2）

> 终审对象：`change.md`（Phase 7 实施稿，已按上轮 16 类 P0 修订）
> 对照基线：上轮 out.md（16 P0 + 4 P1 + 4 P2）
> 终审方式：逐条复核修订 + 源码实证（行号为当前仓库实测）。
> 裁决：**需修改（Changes Requested）——仅剩 5 项 P0 + 5 项 P1**。上轮 16 类 P0 已闭合 11 类，设计方向全部正确，修完 P0 即可开工。

---

## 0. 终审结论摘要

| 上轮问题 | 状态 | 说明 |
| :-- | :-: | :-- |
| 1.1 `WhereItem.bound` 值/指针 | ✅ | 已改 `item.hasBound` + `item.bound`（`Stmt.h:382-386`） |
| 1.2 不存在的成员/辅助 | ⚠️ | `typeSymbols_`/`ok_`/`typeNameOf`/`kindOf` 已替换；但 `canonicalNameOf`/`genericNameOf` 仍未定义（P0-5） |
| 1.3 `checkComptimeWhere` 无 program | ✅ | 已改 `checkComptimeWhere(const Program&)` |
| 1.4 `MethodDecl::typeParams` | ✅ | 已改 `receiverTypeArgs + params/return` 收集；**但 FunDecl 漏参数收集（P0-1）** |
| 1.5 type 前向变量名 | ✅ | 已改 `fwd.where = t->where.get()` |
| 1.6 `declareInterface` 形参 | ✅ | 已改 `i.where.get()` |
| 1.7 `checkCallArgs` 签名 | ⚠️ | 前 7 参已对齐；**`defaultCount` 丢默认值（P0-2）** |
| 1.8 `evaluateBound` 未声明 | ✅ | 已补声明 |
| 1.9 `applyTypeArgs` 无 decl/at | ✅ | 已改 `sym.where`/`sym.typeParams`/`*typeArgs.front()` |
| 1.10 `resolveType` 接口变量 | ⚠️ | 已改 `interfaceSym`/`n`，但仍注明「实施时 grep 改名」——P1-10 |
| 1.11 `:377` S2 引用 `sig.where` | ✅ | S2 传 `nullptr`，S4 再改 |
| 1.12 `symWhere` 未定义 | ✅ | 已改为 `sig.where` 说明 |
| 1.13 `joinOrigins` 去 const cast | ✅ | 已改 `*it = o` 替换 shared_ptr |
| 1.14 id 类型 / find 返回值 | ✅ | 已改 `uint32_t` + `entry->id` |
| 1.15 `Value` 命名空间 | ✅ | 已用 `ct::Value` |
| 1.16 `lookupComptimeFun`/Evaluator 构造 | ✅ | `DeclIndex::fun(name, module, bool*)` 与 `FunInfo{decl,isComptime}` 实测匹配（`DeclIndex.h:23-26/44-45`）；Evaluator 已创建——**但注入调用点参数不一致（P0-3）** |

**新发现 P0**：`collectDeclTypeParams` 对 FunDecl 漏参数泛型（W3/W13 会红）、`checkCallArgs` 丢 `defaultCount` 默认值、`setComptimeDeps` 调用点参数不一致、SemAnalyzer.h 缺三个 `ct::` 前置声明、`canonicalNameOf`/`genericNameOf` 未定义。

---

## 1. P0：必须修（否则编译红 / 测试红）

### P0-1 ❌ `collectDeclTypeParams` 对 `FunDecl` 只读 `typeParams`，漏参数中的旧式 `<T>`

**证据链**：

1. `TypeParser.cpp:42-50`：旧式 `<T>` 在 `parsePrimaryType` 中直接生成 `GenericTypeRef`，**不会**写入 `decl->typeParams`。
2. `DeclParser.cpp:694-708`：`collectImplicitTypeParams` 只扫**返回类型**中的 NamedType（且需命中 where 目标或单大写字母），**不扫参数**。
3. `DeclChecker.cpp:457-469`：Sema 在 `sym.typeParams.empty()` 时，才从 **params/return** 的 `forEachGenericRef` 收集——说明 `FunDecl::typeParams` 本身可能不完整。

**后果**（直接测试失败）：

- W3：`fun f(a: <T>, b: <U>) -> T where { T impl Comparable, U impl Stringer }`——`U` 只在参数中，`decl->typeParams` 不含 U ⇒ S1 误报 `'U' is not a type parameter`。
- W13：`fun collect(it: <It>) -> [int] where { It impl Iterator<int> }`——返回类型 `[int]` 不含 It ⇒ `decl->typeParams` 可能为空 ⇒ S1 误报。

**修法**（与 `DeclChecker.cpp:457-469` 同源）：

```cpp
if (auto* f = dynamic_cast<const FunDecl*>(&decl)) {
    out.insert(f->typeParams.begin(), f->typeParams.end());
    for (const auto& p : f->params) collectGenericRefsFromType(p.type.get(), out);
    collectGenericRefsFromType(f->returnType.get(), out);
    return;
}
```

更推荐：**直接复用既有 `SemAnalyzer::forEachGenericRef`**（声明 `SemAnalyzer.h:213`，实现 `DeclChecker.cpp:59-90`），删除自写的 `collectGenericRefsFromType`——后者对 `RecordType`/`TupleTypeExpr` 等分支覆盖不全（P2-11）。

### P0-2 ❌ `checkCallArgs` 的 `defaultCount` 丢默认值

change.md §2.2.2 声明：

```cpp
size_t defaultCount,                            // ← 不是 int；默认值只写声明
const WhereClause* where = nullptr);
```

源码声明是 `size_t defaultCount = 0`（`SemAnalyzer.h:198`）。而 `CallInfer.cpp:327` 的调用是：

```cpp
checkCallArgs(e, callee->name, "function", formalTypes, e.args, genericMap);   // 只传 6 个实参
```

⇒ `defaultCount` 无默认值会编译失败。**修法**：`size_t defaultCount = 0, const WhereClause* where = nullptr`（两个默认值都写在声明，定义不写）。

### P0-3 ❌ `setComptimeDeps` 调用点与签名不一致

签名（§2.4.2）是 3 参数：

```cpp
void setComptimeDeps(const ct::DeclIndex* idx, const ct::TypeIndex* ti, std::string modulePath);
```

但 §2.4.4 写：

- 单文件：`sema.setComptimeDeps(&ctIndex, &typeIndex)`（**少 modulePath**）；
- 多文件：`sema.setComptimeDeps(ctIndex, typeIndex)`（**少 modulePath，且未取地址**）。

⇒ 两处都编译失败。**修法**：

```cpp
// 单文件
sema.setComptimeDeps(&ctIndex, &typeIndex, opts.inputPath);
// 多文件（runSemaModule 内；ctIndex/typeIndex 为函数级变量）
sema.setComptimeDeps(&ctIndex, &typeIndex, mod->sourcePath);
```

（或给 `modulePath` 默认值 `= ""`，但仍需补 `&`。）

### P0-4 ❌ `SemAnalyzer.h` 缺 `ct::DeclIndex` / `ct::TypeIndex` / `ct::Evaluator` 前置声明

现有前置声明块（`SemAnalyzer.h:22-27`）只有：

```cpp
namespace ct {
class MetaRegistry;
class MountTable;
struct MountRecord;
struct ByResult;
}
```

change.md 新增的成员 `const ct::DeclIndex*` / `const ct::TypeIndex*` / `std::unique_ptr<ct::Evaluator>` 都**未声明** ⇒ 编译失败。**修法**：在该块补 `class DeclIndex; class TypeIndex; class Evaluator;`（Evaluator 只需前置声明 + `~SemAnalyzer();` 的 `= default` 已覆盖不完整类型析构）。

### P0-5 ❌ `canonicalNameOf` / `genericNameOf` 未定义

§2.2.3b：

```cpp
if (dynamic_cast<const RecordSemType*>(&t))   return canonicalNameOf(t);
if (dynamic_cast<const EnumSemType*>(&t))     return canonicalNameOf(t);
if (dynamic_cast<const GenericSemType*>(&t))  return genericNameOf(t);
```

这两个函数全仓不存在（grep 未命中）⇒ 编译失败。**修法**（直接字段访问）：

```cpp
if (auto* r = dynamic_cast<const RecordSemType*>(&t))  return r->canonicalName;
if (auto* e = dynamic_cast<const EnumSemType*>(&t))    return e->canonicalName;
if (auto* g = dynamic_cast<const GenericSemType*>(&t)) return g->name;
return t.toString();   // int/float/bool/string（需实测 toString 输出）
```

---

## 2. P1：建议本稿修

### P1-6 `parseType().release()` 可能存空指针

§2.2.5：

```cpp
b.implArgs.push_back(std::shared_ptr<TypeExpr>(parseType().release()));
```

`parseType()` 失败可返回 `nullptr`（Parser 的错误恢复路径），存入空 shared_ptr 后 `evaluateBound` 的 `resolveType(*te)` 会**解引用空指针**。**修法**：

```cpp
auto te = parseType();
if (!te) break;                                  // 错误恢复：停止收集
b.implArgs.push_back(std::shared_ptr<TypeExpr>(te.release()));
```

### P1-7 `match(TokType::Greater)` 静默接受缺失 `>`

原 `parseBound` 是 `consume(TokType::Greater, "expected '>' after interface type arguments")`（`DeclParser.cpp:569/579`），change.md 改成 `match(TokType::Greater)` 静默放行——丢失诊断且改变既有行为。**修法**：保留 `consume`（若担心错误恢复，可保留 consume 后 `return b`，与既有 error 路径一致）。

### P1-8 `FuncExport.where` 的 `:334/:338` 赋值代码缺失

§2.5.6 只说「在 `SemAnalyzer.cpp:334`/`:338` 填值」，没有给出代码。需补：

```cpp
case SymKind::TypeAlias:
    ...
    e.ctors[name] = buildFuncExport(sym.ctorParams, ctorRet, sym.throws);
    e.ctors[name].where = sym.where;        // ← 新增
    break;
case SymKind::Function:
    e.funcs[name] = buildFuncExport(sym.params, sym.type.get(), sym.throws);
    e.funcs[name].where = sym.where;        // ← 新增
    break;
```

（`sym.where` 在 S1 已填；`FuncExport.where` 在 S1 已加。）

### P1-9 S4 的 8 处挂接没有具体调用代码

§2.5.3 只有表格 + `attachWhere` 工具，没有写 8 处各自对哪个 `ret` 变量调用 `attachWhere`。实施时容易漏。**修法**：至少列出每处的所在函数与返回变量名（如 `inferCall` 的 `applied`、`inferMethodCall` 的 `result`），或在 change.md 中给出 8 行调用示例。

### P1-10 `resolveType` 接口实例化检查仍是占位

§2.2.7 用 `interfaceSym` / `n`，并注明「实施时先 grep 实际变量名」。这不符合 change.md「精确可执行」的要求。**修法**：先读 `TypeResolution.cpp` 的 `resolveType`/`resolveNamedType`，把实际变量名（如 `n`、`sym`）与接口符号查询写法固定下来。

---

## 3. P2：可随实施修

1. **`collectGenericRefsFromType` 覆盖不全**：未处理 `RecordType`（匿名 record 字段）、`TupleTypeExpr` 等；建议直接用 `forEachGenericRef`（已覆盖 `DeclChecker.cpp:59-90` 的全部分支）。
2. **`SemAnalyzer.h` 的 `evaluateWhere` 声明需要 `WhereClause` 前置声明**（`SemType.h` 已加；`SemAnalyzer.h` 需同样处理），以及 `<map>`/`<memory>`/`<set>`/`<functional>` include。
3. **`isInterfaceName` 的 `lookupGlobal`** 已被 `DeclChecker.cpp:397` 证实存在；跨模块别名接口名（`alias.Iface`）可能查不到，写进边界。
4. **`builtinImpl` 与 `semTypeDisplayName` 的内置名一致性**：`int/float/bool/string` 已对齐 `BuiltinRegistry.h:267/270`；`t.toString()` 对内置标量的实际输出需实测（若输出 `Int`/`String` 而非 `int`/`string`，需改用 BuiltinRegistry 名）。
5. **`semTypeKind` 的 `EnumSemType → "record"`** 与 Phase 8 的 enum 值域调整一致，保留。

---

## 4. 已确认正确（终审通过项）

1. **`DeclIndex` API 匹配**：`fun(name, currentModule, bool* ambiguous)`（`DeclIndex.h:44-45`）与 `FunInfo{ const FunDecl* decl; bool isComptime; }`（`:23-26`）——`lookupComptimeFun` 可编译 ✓。
2. **`recordTypeKey` 行为**：`symtab_.lookup(name)` 失败返回 `""`（`DeclChecker.cpp:172-184`）⇒ 接口值 `Iterator<string>` 查 `recordImplIfaces_` 必不命中 ⇒ W13 报错成立 ✓；用户 record 的 canonicalName 裸名匹配 ⇒ W13b 通过 ✓。
3. **`joinOrigins` 的 `*it = o` 替换**（对照 `SemTypeUtils.cpp:584-586` 的 `shared_ptr<const FuncSemType>`）✓。
4. **`ct::Value` / `uint32_t id` / `TypeEntry::id`**（`Value.h:25`、`Evaluator.cpp:64-71`、`TypeIndex.h:21/27-28`）✓。
5. **`compare_any`/`to_string_any`** 与 plan v4 一致（`string.h:43-51`、`types.h:41-42`）✓。
6. **`checkCallArgs` 前 7 参对齐**（`SemAnalyzer.h:191-198`）——只差 defaultCount 默认值（P0-2）✓。
7. **`applyTypeArgs` 用 `sym.where`/`sym.typeParams`/`*typeArgs.front()`**（`TypeResolution.cpp:272-281`，`TypeExpr : ASTNode` 见 `Type.h:12`）✓。
8. **`parseType()` 返回 `unique_ptr<TypeExpr>`**（`Parser.h:249`）、`atEnd()` 存在（`Parser.h:75`）✓。
9. **`checkGenericWhere` 跳过 `isComptimeDecl`**、`checkComptimeWhere(const Program&)` ✓（避免重复报错）。
10. **`diag_.hasErrors()`** 存在（`SemAnalyzer::analyze` 末尾使用）✓。

---

## 5. 放行条件

1. 修 **P0-1 ~ P0-5**（5 项，均为编译红或 W3/W13 直接失败）；
2. 修 **P1-6 / P1-7 / P1-8 / P1-9**（空指针、诊断、跨模块赋值、8 处挂接代码）；
3. P2 可随实施修。

修完即可开工 S1。当前不建议按稿直接落地。
