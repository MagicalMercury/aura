# 最终审查报告：plan/feature-21-phase5c.md v3

- **审查对象**：[feature-21-phase5c.md](file:///d:/you/Aura/plan/feature-21-phase5c.md)（v3，359 行）
- **审查方式**：复核二轮 N1–N18 的修法落点 + 对 v3 新增伪代码/接口做定向源码比对
- **结论**：**需修改（Changes Requested）**——架构与设计已收敛，仅剩 **4 项必修**（1 处编译错、1 处结构错、1 处声明语法错、1 个不可执行测试）与 8 项建议；修完即可进入实施

---

## 1. 二轮问题复核（N1–N18）

| # | 状态 | 证据 |
| :-: | :---: | :--- |
| N1 返回契约 | ✅ | §3.4.3 统一返回 `bool`；§3.4.2 直接 `bool passed = ...`（但 error 语义见 F5） |
| N2 `*fi->typeParams` | ✅ | §3.4.2 已改 `fi->typeParams`（[DeclIndex.h:25](file:///d:/you/Aura/src/CompileTime/DeclIndex.h#L25)） |
| N3 模块过滤 | ✅ | §3.4.1 `rec.modulePath != modulePath_ → continue` + 空 meta/mountWhere 跳过 |
| N4 可变访问 | ✅ | §3.4.1/§4 `recordsMutable()` |
| N5 `literalText` 定义 | ✅ | §3.7 给 inline 定义 + `<string>/<string_view>/Value.h` |
| N6 Guard 可见性 | ✅ | §3.2 `Evaluator` public 嵌套类（声明语法见 F3） |
| N7 `makeTargetView` 可见性 | ✅ | §3.1/§4 public |
| N8 `lastMountFail_` 清空 | ⚠️ | 每条记录前清空已写；同记录内跨 item 残留见 F7 |
| N9 X4 文案 | ❌ | 伪代码取 `e.msg`（字段实为 `message`，见 F1） |
| N10 下标/Pack/findByResult | ⚠️ | 下标循环 + findByResult 已写；Pack 递归结构错（F2） |
| N11 `targetNameOf` 兜底 | ✅ | §3.1 `""` + `declKindName` 的 `"decl"` |
| N12 顺序语义 | ✅ | §3.3 明写「表序 = 反序收集序」 |
| N13 `displayNameOfComptimeValue` | ⚠️ | 收敛到 `reflectViewTypeName`，裸 `\x1freflect` 有行为差异（F6） |
| N14 Optional 优先级 | ✅ | §3.1 先 `TypeInfo::Kind`，Record 误判才 fallback |
| N15 Pack 伪代码 | ❌ | 已补分支，但递归把 `Bound` 当 `WhereItem` 传（F2） |
| N16 annotator 注释 | ✅ | §3.3 已改 |
| N17 可见 ≠ 已校验 | ✅ | §3.2/§3.3 注明 |
| N18 X5 Optional 断言 | ✅ | §6 X5 增 `p.type.kind()=="optional"` |

---

## 2. 必修项（F1–F4）

### F1 `e.msg` 字段不存在（编译错）🔴

- §3.4.2（:149）`record(itemIndex, packPath, name, false, e.msg);`
- `EvalFailure` 只有 `node` / `message` / `stack`（[Evaluator.h:38-44](file:///d:/you/Aura/src/CompileTime/Evaluator.h#L38-L44)；现有消费点 `handleFailure` 用 `f.message`，[EvalPass.cpp:93-101](file:///d:/you/Aura/src/CompileTime/EvalPass.cpp#L93-L101)）。
- 改为 `e.message`。这是 N9 修法的落点，改完 X4 文案即符合预期。

### F2 Pack 递归把 `Bound` 当 `WhereItem` 传（结构错）🔴

§3.4.2 伪代码：

```
evalByForItem(rec, itemIndex, item, packPath):
    if (!mountTargetMatches(rec.decl, item.target)) return;
    ...
    } else if (item.bound.Kind == Bound::Kind::Pack) {
        for (k, sub) in item.bound.pack.enumerate():
            evalByForItem(rec, itemIndex, sub, packPath);   // ← sub 是 Bound，无 .target/.bound
```

- 函数首行就访问 `item.target`，而 `sub` 是 `Bound`（[Stmt.h:360-365](file:///d:/you/Aura/src/AST/Stmt.h#L360-L365)）⇒ 实现必然编不过或需临时绕开。
- 应拆两层：
  - `evalByForItem(rec, itemIndex, const WhereItem& item, path)`：只做 target 匹配 + 分派；
  - `evalByForBound(rec, itemIndex, const Bound& b, path)`：`By` ⇒ `evalOneBy`；`Pack` ⇒ 对 `b.pack[k]` 递归 `evalByForBound`（push/pop `k`）。
- 同一缺陷在 §3.6 的 Sema 侧不存在（Pack 递归直接对 `Bound`），所以只需修 EvalPass 伪代码。

### F3 `struct ct::MountRecord;` 前向声明语法非法 🟠

- §3.2 与 §4 文件表均写 `struct ct::MountRecord;`（Evaluator.h / SemAnalyzer.h）。
- 带限定名的 elaborated-type-specifier **不能引入新类型**；且两个头的命名空间环境不同：
  - [Evaluator.h:33-38](file:///d:/you/Aura/src/CompileTime/Evaluator.h#L33-L38) 已在 `namespace Aura::ct` 内 ⇒ 写 `struct MountRecord;`；
  - [SemAnalyzer.h:19-25](file:///d:/you/Aura/src/Sema/SemAnalyzer.h#L19-L25) 在 `namespace Aura` 内，已有 `namespace ct { class MetaRegistry; class MountTable; }` ⇒ 在该块内加 `struct MountRecord;`。

### F4 X7 第二个断言不可执行（测试无效）🟠

- §6 X7 追加：`type_of(#reflect.type_of(#Player))`。
- `#reflect.type_of` 会**求值实参**（[Evaluator.cpp:879-883](file:///d:/you/Aura/src/CompileTime/Evaluator.cpp#L879-L883)）；`#Player` 是 `MetaValueRefExpr`，只有 `#reflect` 有内置绑定，`#Player` 作为值会落到 "expression is not supported" 失败。
- 正确写法：
  - `#reflect.type_of(#reflect.type(#Player))`（`type` 按 AST 名查，不 evalExpr），或
  - `#reflect.type_of(42)`（验证 Record→"reflect.*" 之外的 prim 路径，不覆盖 Y11 目标）。
- 建议保留前者，并断言 `.name()=="reflect.Type"`。

---

## 3. 建议项（F5–F12）

| # | 位置 | 问题与建议 |
| :-: | :--- | :--- |
| **F5** | §3.4.2:147 / §3.5 | `ByResult.error` 契约自相矛盾：§3.5 注释「error 非空=求值/签名错；空+passed=false=返回 false」，但 :147 对 `passed=false` 也写 error（"predicate returned false"）⇒ §3.6 的 `!br->passed` 分支永远不可达，R4 的区分失效。建议：false 时写 `error=""`，由 Sema 统一生成文案 |
| **F6** | §3.7 / N13 | 收敛 `displayNameOfComptimeValue` 时，裸 `\x1freflect`（`#reflect` 对象）在现实现经 `substr(1)` 得 `"reflect"`；`reflectViewTypeName` 不匹配 `"\x1freflect."` 前缀 ⇒ 原样返回哨兵串。建议 helper 增 `s=="\x1freflect" → "reflect"` 分支，或 EvalPass 只替换带 `.` 的情形 |
| **F7** | §3.6:197 | `lastMountFail_` 只在记录开头清空：同一记录内 item0 `by` false 写入原因后，item1 的 `throws`/`impl` false 返回时仍会拼接 item0 的原因（误导）。建议每个 item 失败时覆盖/清空，或只保留「最后一个失败项」的原因 |
| **F8** | §3.4.2:139 | `if (!fi || ambiguous)` 的 `ambiguous` 未声明；`DeclIndex::fun` 需要 `bool*` 出参（[DeclIndex.h:44-45](file:///d:/you/Aura/src/CompileTime/DeclIndex.h#L44-L45)）。伪代码补 `bool amb=false; fi=index_.fun(name,modulePath_,&amb);` |
| **F9** | §3.2:68-81 | 访问段混排：注释称 `currentMount_` 为 private，但代码块无 `private:`（前文是 public 段）⇒ 照抄会变 public；且嵌套类定义在成员声明之前。建议先 `private: const ct::MountRecord* currentMount_ = nullptr;`，再 `public: struct CurrentMountGuard {...};` |
| **F10** | §3.6:200 | Sema 仍用局部 `kMountTargets`/`declMatchesTarget`，而 §4 说四界白名单迁入 `MountTarget.h`；实现时须真正共用同一函数与常量，避免 Sema/EvalPass 再分叉（这正是 N3 的根因） |
| **F11** | §6 X6 | 「`#Tag{name="q"}` 失败」若与 `p` 挂在**同一方法**上，会先触发 `collectMounts` 的重复注解错误（[EvalPass.cpp:208-211](file:///d:/you/Aura/src/CompileTime/EvalPass.cpp#L208-L211)），而不是谓词 false。测试需写明两个不同声明 |
| **F12** | §3.3 | `metadata()`/`Target.params` 构造的 List 未设置 `v.type`；`type_of(metadata())` 会得到 `Array<unknown>`。当前用例不触发，建议在 helper 里顺手 `v.type = typeOf(v)`（或文档标注不支持） |

---

## 4. 全链路复核

- **构建系统**：✅ 无 CMake 改动；`Sentinel.h`/`MountTarget.h` header-only；新测试由 `test/CMakeLists.txt:46-50` GLOB 自动纳入。
- **Runtime**：✅ 纯编译期，零运行期产物变化。
- **编译期链路**：❌ F1（字段名）、F2（结构）、F3（声明语法）必须修；其余路径与现有 5a/5b 代码兼容（`checkBound/checkWhere` 仅内部调用，`MountTable` 新增访问器不影响现有只读消费）。
- **多文件**：✅ N3 过滤后，全局 `MountTable`（[main.cpp:400-401](file:///d:/you/Aura/src/main.cpp#L400-L401)）逐模块求值不再重复；`currentMount_` 指向表内元素，add 与求值分离，无悬垂。
- **回归**：`type_of` 对 `\x1freflect.*` 的 name 改变不命中现有断言（`test_eval.cpp:951-971` 仅 int/type_equal；`:1058` 的诊断串来自 `displayNameOfComptimeValue` 的 `\x1freflect.Type` 分支，与 `reflectViewTypeName` 输出一致）。
- **诊断可达性**：X2/X4 在 F1 修复后可达（EvalPass 不再 `diag_.error`，Sema 单条拼接）。

---

## 5. 已知限制评估

| 限制 | 结论 |
| :--- | :--- |
| 泛型侧 `by #f`（Phase 7） | 可接受，R3 已按现状改写 |
| `Target.metadata` 不做（由 `metadata()` 提供） | 可接受 |
| 运行期 `Entry.metadata` 不做 | 可接受 |
| `typeNameOf` 丢 `namespacePrefix`（Y2） | 可接受（已声明），注意 `ParamSpec.type.name` 对 `mod.Point` 只余 `Point` |
| `metadata()` 可见 ≠ 已校验（N17） | 可接受，需在 README 写明 |
| `metadata()` 顺序 = 表序（N12） | 可接受，已写明 |

---

## 6. 最终裁决

- [ ] 通过（Approve）
- [x] **需修改（Changes Requested）**——仅 4 项，均为一两行级修正；修完即建议 **Approve**

**必修（4 项）**

1. **F1** §3.4.2 `e.msg` → `e.message`。
2. **F2** §3.4.2 拆 `evalByForItem` / `evalByForBound`，Pack 递归传 `Bound` 而非 `WhereItem`。
3. **F3** 前向声明按命名空间改写：`Evaluator.h` 用 `struct MountRecord;`；`SemAnalyzer.h` 在现有 `namespace ct { … }` 块内加 `struct MountRecord;`（删除 `struct ct::MountRecord;`）。
4. **F4** X7 第二断言改为 `type_of(#reflect.type(#Player))`。

**建议（8 项）**：F5–F12（见 §3），其中 F5（`ByResult.error` 契约）与 F10（Sema/EvalPass 共用四界判定）建议随 5c-3/5c-4 一并落地，避免诊断语义与判定分叉。
