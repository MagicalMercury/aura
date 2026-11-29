# feature-21 Phase 4 / 4b 计划（v5：无 `#where` 挂载 + 初步 reflect）

- **Date**：2026-11-15（v5：按第三轮外审 4🔴/12🟡 修订；v1 备份 `plan/feature-21-phase4.md.v1.bak`（已删除），v2–v4 已并入本版）
- **权威依据**：`question.txt` v0.4.1（主人设计原稿，**未改动**）§4、§6、§10、§13；`issues/features/feature-21-compile-time-metadata-system.md` Phase 4/5/6 交付（`:163-177`）、验收（`:188-196`）、裁定（`:228-236`）；`feature-10-reflection-library.md`（**仅落地形态**：§2/§3/§4/§6；§11 冻结为历史存档，见其 §12.1）
- **源码取证**：§3（本轮实读）
- **性质**：草案，待主人审阅放行；未落地代码

---

## 0. 标记约定（沿用 Phase 3）

| 标记 | 含义 |
| :--- | :--- |
| **【规范】** | `question.txt` 明文 |
| **【新增】** | 原稿未定义，本计划主动引入 |
| **【阶段切分】** | 原稿有语义，本阶段不做、归后续 |
| **【新增收窄】** | 原稿要求/沉默、本计划主动限制——需主人裁定 |
| **【补口】** | Phase 1–3 遗留 |
| **【待裁定】** | 原稿 §13 待定或本计划新增待定 |

---

## 1. 目标与阶段划分（阶段编号已统一）

主人 2026-11-15 裁定：**先做「`#type` 任意（无 `#where`）挂载」+「初步 reflect」**。

| 阶段 | 范围 | 出口 |
| :-: | :--- | :--- |
| **Phase 4a** | `#type`（**无 `#where`**）挂载：MetaRegistry 登记、**挂载表**、字段校验、独立值构造、同一配置器两次 | 原稿 §4.1–§4.3（无 `#where` 部分）+ 负例 |
| **Phase 4b** | **初步 reflect（编译期）**：`reflect.Type` 表示 + `type_of` / `type_equal` / `collect`；`reflect` 单例调用机制 | 接口表 Phase=4b 的函数可用；零成本 |
| **Phase 5** | 完整 reflect（运行期静态表/裁剪/`invoke`/`call` + `type()`/`target`/`metadata` + `callable`）+ 五界校验（`throws`/`impl`/`Pack` + `by #f`/`Self impl`）+ **`#fun` 返回 `Code` 检查** | 原稿 §6.7 四组 + §4.4 检查 |
| **Phase 6** | **`#fun` 注解器织入**（`Aura{...}`/`target.func`）+ `#type` 方法执行 | 原稿 §4.4 织入 / §7.4 |

> **阶段归属最终口径（修正第三轮外审 🔴-4）**：`Code` 的**检查**在 Phase 5；`Code` 的**织入**在 Phase 6。全文（§1 / D4 / A9 / 验收）统一按此表述。

> **与 feature-21 §5 阶段表的偏离（需主人认可）**：原稿把「五界 + Code 检查」放在 Phase 4；v5 拆出 4a/4b，把带界挂载 + `by #f`/`Self impl` + Code 检查移到 Phase 5。理由：五界中两项硬依赖 reflect（原稿 #22/#23）。

---

## 2. 原稿依据（R1–R30）

（同 v4；行号为本轮实读）

### 2.1 `#type` / 挂载 / `#where`

| 编号 | 原稿位置 | 要求 |
| :-: | :--- | :--- |
| R1 | §4.1 `:171` | 字段类型在编译期值域；字段值编译期常量 |
| R2 | §4.2 `:181-183` | 构造同 record；禁未知字段/类型不符（**通例**） |
| R3 | §4.3 `:192` | 可挂载点（`#type`/`#fun` 按 B-01 排除） |
| R4 | §4.3 `:198-201` | 同一配置器两次报错（按类型、展开后） |
| R5 | §4.3 `:205-207` | `#type` 先于 `#fun`；各自从近到远 |
| R6 | §4.4 `:215-222` | `#X{...}` 只登记；`#X(...)` 返回 Code 织入；非 Code 报错 |
| R7 | §4.5 `:231-233` | `#type` 方法是编译期方法，挂载不自动调用 |
| R8 | §4.6 `:235-243` | 当值来用 |
| R9 | §4.7 `:245-248` | 编译期类型边界 |
| R10–R16 | §6.1–§6.7 `:358-449` | `#where` 宿主/目标/五界/连接词/签名/时机/例集 |

### 2.2 reflect 库

| 编号 | 原稿位置 | 要求 |
| :-: | :--- | :--- |
| R21 | §10.1 `:856-863` | 只读视图（静态数据、非 GC、句柄）；例外 `Any`/`Instance` |
| R22 | §10.2 `:865-893` | 类型族（§5.1）；`kind` 值域（§5.2）；`Any` 约束 |
| R23 | §10.3 `:895-907` | 七个内置函数（§5.3）；Q12 待裁 |
| R24 | §10.4 `:909-923` | 双态；`target`/`metadata` 仅编译期；零成本 |
| R25 | §10.5 `:925-938` | 运行期消费示例 |
| R26 | §10.6 `:940-964` | 建模甲：预定义 `#type` + 单例 `#const`；`#reflect.type(T)` 形态待 #20 |
| R27–R30 | §13 `:1017-1035` | #7/#11/#19/#20/#22/#23/#24/#26 |

---

## 3. 源码现状（本轮实读）

| # | 事实 | 证据 | 影响 |
| :-: | :--- | :--- | :--- |
| S1 | `MetaTypeDecl{name, typeParams, mountWhere, fields}`；**`fields` 是 `std::vector<Param>`**（`Param{name, type, defaultExpr}`） | `Stmt.h:436-454`；`Param` 定义在 `Stmt.h` | 登记/字段校验；**修正 v4 笔误「FieldDecl」** |
| S2 | `FunDecl::throws`、`FunDecl::mountWhere`、`MetaTypeDecl::mountWhere` | `Stmt.h:402/413/439` | Phase 5 匹配 |
| S3 | `Decl::metaPrefixes`（`MetaConstructExpr`/`MetaCallExpr`） | `Stmt.h:383` | 挂载前缀 |
| S4 | `Bound::Kind` 无 Self；`parseBound` 无分支 | `Stmt.h:361`；`DeclParser.cpp:481-514` | Phase 5 待裁（P4-7） |
| S5 | `throws`/`by`/`{...}`/`impl` 可解析 | 探针 | Phase 5 语法就绪 |
| S6 | `MetaConstructExpr` 无 typeArgs；Parser 只认 `#Name{` | `Expr.h:122-139`；`ExprParser.cpp:498-499` | 泛型构造（P4-2） |
| S7 | `Evaluator::evalExpr` 不支持清单含 **`MetaConstructExpr` 与 `FunExpr`** | `Evaluator.cpp:172-175`（`FunExpr` 在 `:174`） | 4a 需补构造求值；**`callable(FunExpr)` 4b 不可实现（外审 🔴-2）** |
| S8 | `EvalPass::walkDecl` 对 `isComptimeDecl` return、**不遍历 `metaPrefixes`** | `EvalPass.cpp:172-205` | 字段值/默认值求不到（【补口】） |
| S9 | `EvalPass::walkExpr` 对 `MetaConstructExpr` 整体 return | `EvalPass.cpp:312-325` | 同上 |
| S10 | `SemAnalyzer(DiagnosticEngine&)` 无注入口；`analyze()` = declare 全遍 → check | `SemAnalyzer.h:31`；`SemAnalyzer.cpp:13-21` | 注入 + 插入点 |
| S11 | `declareDecl` 跳过 `isComptimeDecl`；`recordImplIfaces_` 在 pass1 末尾 | `DeclChecker.cpp:325-327/237-240` | 校验在 pass1 后 |
| S12 | 多文件 Sema `async` 并行 | `main.cpp:391-441` | registry 只读 |
| S13 | `#reflect` 编译期 fail | `Evaluator.cpp:243` | 4b 需实现 |
| S14 | `DeclIndex` 不登记 `#` 接收者方法（`isComptimeMethod`） | `DeclIndex.cpp:95` | `#reflect` 方法分派**不能**走 `#type` 方法表（→ §5.5） |
| S15 | `main.cpp`：**EvalPass（`:171`）在 Sema（`:191`）之前**；多文件 `:353` EvalPass、`:391-441` Sema | `main.cpp` | **挂载表必须在 EvalPass 构建**（外审 🔴-1） |
| S16 | `Value` 字段：`kind/i/f/b/s/variant/elems/names/type/hasValue/ident`；`ident` 是 **bug-121 容器身份** | `Value.h:34-48` | `reflect.Type` 表示**不复用 ident**（→ §5.5） |
| S17 | `isComptimeDecl` 已在 Sema/CodeGen 过滤 | `Stmt.h:683-691`；`CodeGen.cpp:239` | 零成本 |
| S18 | 前缀白名单已拒挂 `#type`/`#fun` | `DeclParser.cpp:114-126`；`ExpandConst.cpp:709-720` | B-01 已落地 |
| S19 | `runtime/meta.h` 只有 `kTypeTable`/`TypeKindBits`（GC 布局，无名字） | feature-10 §1 | 运行期 reflect 需扩（Phase 5） |
| S20 | `builtins/` 无 `reflect` | 实测 | 4b 预定义类型族 |
| S21 | 现有代码**无挂载表**（无 MountTable/MetaTable）；`MetaRegistry` 也不存在 | 全仓 grep 0 | 4a 要新建（外审 🟡-7） |
| S22 | `#reflect.type_of(42).kind()` 的 AST = `MetaCallExpr(MetaMemberExpr(MetaCallExpr(MetaMemberExpr(MetaValueRefExpr("reflect"),"type_of"),[42]),"kind"))` | 由 `parseMetaSuffix`（`ExprParser.cpp:521-539`）推得 | 需方法分派（→ §5.5） |

---

## 4. Phase 4a 设计

### 4.1 范围

| 做 | 不做 |
| :--- | :--- |
| `MetaRegistry` 登记（名字/泛型参数/字段/默认值；可见性复用 DeclIndex） | `#where` 界校验（**挂载到声明时**报 `'#where' validation is not implemented yet (Phase 5)`；**声明本身照常解析**） |
| **`MountTable` 构建**（EvalPass 阶段 B；多文件 main 级两遍，§4.3） | `MetaCallExpr` 注解器前缀（报 `annotator metadata is not implemented yet (Phase 6)`） |
| 字段校验（未知/缺必填/类型不符/默认值；匹配表见 §4.7） | 泛型构造（P4-2） |
| **独立值构造：仅编译期语境**（`#const` 初值 / `#{}` 内 / 注解字段实参，原稿 §9.2） | `let x = #X{...}`（运行期绑定持有编译期类型 ⇒ **报错**，§4.5） |
| 挂载顺序记录（反序，0 = 最近） | `#type` 方法执行（Phase 6） |
| 同一配置器两次（按展开后类型） | 运行期产物（不接 CodeGen） |
| 挂载顺序记录（反序，0 = 最近） | |

### 4.2 数据结构：`MetaRegistry` 与 `MountTable`（外审 🟡-7）

```cpp
// src/CompileTime/MetaRegistry.h（新）
struct MetaTypeInfo {
    const MetaTypeDecl* decl = nullptr;
    std::string modulePath;
    bool isPublic = false;
};
class MetaRegistry {                       // 可见性复用 DeclIndex（同模块优先/pub/ambiguous）
public:
    void addModule(const std::string& path, const Program& prog);
    const MetaTypeInfo* find(const std::string& name, const std::string& fromModule,
                             bool* ambiguous = nullptr) const;
};

// src/CompileTime/MountTable.h（新）
struct MountField { std::string name; Value value; };      // 已求值（含默认值）
struct MountRecord {
    const Decl*        decl = nullptr;     // 被挂载声明
    const MetaTypeDecl* meta = nullptr;    // 配置器定义
    std::string        modulePath;
    std::vector<MountField> fields;        // 按 #type 字段顺序；缺省已填
    int order = 0;                         // 同一声明内：0 = 最近（反序）
};
struct MountTable {
    std::vector<MountRecord> records;      // 稳定序：模块路径字典序 → 声明序 → order
    std::vector<const MountRecord*> byAnnotator(const std::string& name) const;
};
```

**归属与生命周期（统一口径，修正外审 🟡-1）**：
- **`MountTable` 由 `main` 持有**（单文件一个；多文件 **一个全局**，跨模块汇总）；
- 每个 `EvalPass` 的 **B 阶段向该表追加记录**（`MountRecord.modulePath` 标识来源模块）；
- **Sema 只读消费**：`checkMetaMounts` **只处理 `record.modulePath == 本模块` 的记录**（多文件下每个模块的 SemAnalyzer 拿到同一张全局表，必须按模块过滤，否则重复报错——外审 🟡-2）；
- 4b 的 `collect` 在 **C 阶段**读该表（单文件：同一 EvalPass 的 B 之后；多文件：全部模块 A+B 之后，见 §4.3）。

### 4.3 EvalPass 子阶段（外审 🔴-1：元数据先于普通表达式）

`EvalPass::run` 拆成三段（同一遍 AST，三个子阶段）：

| 子阶段 | 内容 | 说明 |
| :-: | :--- | :--- |
| **A 元数据求值** | ① 所有 `MetaTypeDecl::fields[].defaultExpr` 求值；② 非编译期声明的 `metaPrefixes` 字段值求值；③ `MetaConstructExpr::fields[].value` 求值（只回写字段槽） | 需 `MetaRegistry`（`evalMetaConstruct` 用）。**本阶段显式拒绝 `#reflect.collect`**（表未建，外审 🟡-3）：遇 `MetaCallExpr(callee=MetaMemberExpr(reflect,"collect"))` ⇒ 报 `'#reflect.collect' is not available while evaluating metadata (use it in a normal expression)` |
| **B 挂载表构建** | 按声明 + 前缀收集 `MountRecord`（重复检查按展开后 `typeName`；同声明内反序 `order`） | 向 main 持有的全局表**追加**；失败即诊断 |
| **C 普通表达式求值** | 原 `walkDecl/walkExpr`（`#(...)`/`#{}`/`#reflect.collect`/`#const` 引用） | `#reflect.collect` 只在 C 可用（表已就绪） |

**多文件：main 级两遍（修正外审 🔴-2）**——`main.cpp` 多文件当前是「逐模块 EvalPass → 全部后 Sema」；若每个模块的 C 紧跟自己的 B，模块 1 的 `collect` 会早于模块 2 的 B，结果依赖模块顺序。因此：

1. **第一遍（全模块 A+B）**：对每个模块运行 `EvalPass::runMetadata()`（A + B），向全局 `MountTable` 追加；
2. **第二遍（全模块 C）**：对每个模块运行 `EvalPass::runExpressions()`（C），此时全局表完整，`collect` 与 R-13 的「全局可见 + 稳定序」自洽；
3. 之后才进入 Sema（per-module，只读表、按模块过滤）。

单文件：同一 `EvalPass::run()` 内部顺序 A → B → C 即可（等价于两遍的特例）。

**MetaRegistry 构建时点**：`main` 中 **EvalPass 之前**（单文件 `:171` 前、多文件 `:353` 前）。
**Sema 的 `checkMetaMounts`**：消费 `MountTable` 做「字段类型校验 + 挂载点类别 + 带 `#where` 报未支持」，**只处理本模块记录**，不重新发现。

### 4.4 字段求值（【补口】）

同 §4.3 A 阶段：三处求值，只写字段槽（`MetaConstructExpr::fields[i].value` / `Param::defaultExpr`），构造/声明节点保留。

### 4.5 独立值构造：仅限编译期语境（修正外审 🔴-1）

原稿 §9.2（`:830-844`）的编译期语境**只有**：`#const` 初值 / 数组长度 / 注解字段实参 / `#fun`·编译期方法体 / 类型位置 / `#where by` / `where by`——**`let` 初始化不在其中**；§4.7（`:247-248`）明确「禁止运行期变量持有编译期类型」。

- **允许**：
  - `#const CFG = #Ev{ event = "J" }`（`#const` 初值，R8）；
  - `#{ let x = #Ev{ event = "J" }; return x.event }`（编译期块内）；
  - 注解字段实参：`#Tag{ child = #Ev{ event = "J" } }`。
- **禁止**（必须报错）：
  - `let x = #Ev{ event = "J" }` ⇒ `compile-time type 'Ev' cannot be used in runtime code`；
  - `fun f() { let x = #Ev{...} }` 同理。
- **实现两处**：
  1. `Evaluator::evalMetaConstruct`：注入 `MetaRegistry`；按 `#type` 定义构造 `Value::Kind::Record{s=typeName, names, elems}`；缺省字段用 `defaultExpr` 求值；字段校验与挂载前缀同源；
  2. **`valueToAst` 守卫（泛化，外审 🔴-1 第 3 点）**：回写前查 `MetaRegistry`——若 `Value.s` 命中某个 `#type` 名，或 `s` 属于 `reflect.*` 视图 ⇒ 报错（不得生成运行期 `RecordExpr`）。这堵住 `#(#CFG)` 之类间接路径。
- 覆盖原稿 §4.6 ①（`#const CFG = #X{...}`）②（`#CFG.priority`）；③ `.describe()` → Phase 6。

### 4.6 顺序与重复

- 从近到远 = `metaPrefixes` 反序（索引 0 = 最近，S15 v4 起约定）。
- 同一配置器两次：按展开后 `typeName` 判定（`#const` 不能绕过）；跨模块同名 `#type` ambiguous 在 registry 查找阶段先报。

---

### 4.7 字段类型匹配表（外审 🟡-10）

`MountRecord.fields` 是**已求值**的 `Value`；`MetaTypeDecl.fields[].type` 是 `TypeExpr`。字段校验需要一张最小匹配表：

| 声明字段类型（`TypeExpr`） | 允许的 `Value` | 说明 |
| :--- | :--- | :--- |
| `int` | `Kind::Int` | 严格；`float` 不隐式转 `int` |
| `float` | `Kind::Float` 或 `Kind::Int` | 【新增】int→float 提升（原稿未写；→ R-14） |
| `bool` | `Kind::Bool` | |
| `string` | `Kind::String` | |
| `[T]` | `Kind::List`，元素逐个匹配 `T` | 空 list 需上下文（沿用 Phase 3 规则） |
| `Optional<T>` / `T \| None` | `Kind::Optional`（payload 匹配 `T`）或 `Kind::None` | |
| record `R` | `Kind::Record` 且 `s` 匹配 `R`（registry 可见） | |
| enum `E` | `Kind::Enum` 且 `s == E` | |
| 泛型 `T` | **跳过**（本阶段无实例化） | P4-2 |
| 其它（未解析/union） | 报错 `unsupported metadata field type` | |

---

## 5. Phase 4b 设计：初步 reflect（编译期）

### 5.1 内置类型族全表（接口表·类型）

> 列：**成员 / 成员类型 / 可空 / 含义 / 来源 / Phase**。行内「—」= 无该成员。**原稿类型名一律不带 `#`**（`#reflect.Type` 的写法作废，见 D25）。

| 类型 | 形态 | 成员 | 成员类型 | 可空/默认 | 含义 | 来源 | Phase |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :-: |
| `reflect.Type` | 只读视图 | `name()` | `-> string` | 非空 | 显示名（`"Player"`/`"Array<int>"`） | R22 | **4b** |
| | | `kind()` | `-> string` | 非空 | 类型种类（§5.2） | R22 | **4b** |
| | | `fields()` | `-> [reflect.FieldSpec]` | 可空列表 | record 专有；其余 `[]` | R22 | 5 |
| | | `methods()` | `-> [reflect.MethodEntry]` | 可空列表 | record/interface 专有 | R22 | 5 |
| `reflect.ParamSpec` | record | `name` | `string` | 必填 | 参数名 | R22 | 5 |
| | | `type` | `reflect.Type` | 必填 | 参数类型视图 | R22 | 5 |
| | | `has_default` | `bool` | 必填 | 有无默认值 | R22 | 5 |
| `reflect.FieldSpec` | record | `name` | `string` | 必填 | 字段名 | R22 | 5 |
| | | `type` | `reflect.Type` | 必填 | 字段类型视图 | R22 | 5 |
| | | `is_pointer` | `bool` | 必填 | 是否指针/堆类型 | R22 | 5 |
| `reflect.FunEntry` | record | `kind` | `string` | 必填 | `"fun"` | R22 | 5 |
| | | `name` | `string` | 必填 | 限定名 | R22 | 5 |
| | | `params` | `[reflect.ParamSpec]` | 可空列表 | 参数 | R22 | 5 |
| | | `ret` | `reflect.Type` | 必填 | 返回类型 | R22 | 5 |
| | | `metadata` | `[reflect.Metadata]` | 可空列表（4b 部分填充见 §5.4） | 挂载元数据 | R22 | 5 |
| `reflect.MethodEntry` | record | `kind` | `string` | 必填 | `"method"` | R22 | 5 |
| | | `name` | `string` | 必填 | 方法名 | R22 | 5 |
| | | `params` | `[reflect.ParamSpec]` | 可空列表 | 参数 | R22 | 5 |
| | | `ret` | `reflect.Type` | 必填 | 返回类型 | R22 | 5 |
| | | `owner` | `reflect.Type` | 必填 | 所属类型 | R22 | 5 |
| | | `metadata` | `[reflect.Metadata]` | 可空列表 | 挂载元数据 | R22 | 5 |
| `reflect.RecordEntry` | record | `kind` | `string` | 必填 | `"record"` | R22 | 5 |
| | | `name` | `string` | 必填 | 限定名 | R22 | 5 |
| | | `fields` | `[reflect.FieldSpec]` | 可空列表 | 字段 | R22 | 5 |
| | | `methods` | `[reflect.MethodEntry]` | 可空列表 | 方法 | R22 | 5 |
| | | `metadata` | `[reflect.Metadata]` | 可空列表 | 挂载元数据 | R22 | 5 |
| `reflect.InterfaceEntry` | record | `kind` | `string` | 必填 | `"interface"` | R22 | 5 |
| | | `name` | `string` | 必填 | 接口名 | R22 | 5 |
| | | `methods` | `[reflect.MethodEntry]` | 可空列表 | 方法 | R22 | 5 |
| | | `metadata` | `[reflect.Metadata]` | 可空列表 | 挂载元数据 | R22 | 5 |
| `reflect.Metadata` | record | `annotator` | `string` | 必填 | 注解器/`#type` 名 | R22 | 5 |
| | | `config` | `reflect.Config` | 必填 | 元数据配置 | R22 | 5 |
| `reflect.Config` | record | ⚠️ 字段待裁（Q12） | — | — | `#type` 字段的反射形态 | R22 | **待裁定 R-6** |
| `reflect.Const` | record | ⚠️ 字段待定 | — | — | 编译期常量反射形态 | R22 | **待裁定 R-6** |
| `reflect.Any` | **record 类型**（原稿 `type reflect.Any = { ... }`） | ⚠️ 字段待定 | — | — | 运行期值（例外，非视图）；**调用前必须可推断具体类型** | R22 | **待裁定 R-6** |
| `reflect.Instance` | 运行期值类型 | ⚠️ 定义待定 | — | — | R21 提到的例外 | R21 | **待裁定 R-7** |
| `reflect.CallableEntry` | **union** | — | `reflect.FunEntry \| reflect.MethodEntry` | — | 可调用条目 | R22 | 5 |
| `reflect.Entry` | **union** | — | `reflect.CallableEntry \| reflect.RecordEntry \| reflect.InterfaceEntry` | — | 条目总集 | R22 | 5 |
| `#reflect.Target` | 编译期视图（仅编译期） | ⚠️ 字段待裁（#24） | — | — | 挂载点视图 | R28 | **待裁定 R-4** |

### 5.2 `kind` 值域（R22 / R30）

`"prim"` / `"string"` / `"array"` / `"optional"` / `"union"` / `"iterator"` / `"record"` / `"interface"` / `"generic_instance"` / `"fun"`。

> ⚠️ 原稿值域**不含 `"none"`、`"enum"`**（R22 `:891`）——`None` 值与 enum 类型的 `kind()` 返回什么，列入 **R-12**。4b 暂定：`None` → `"prim"`（待裁）、enum → `"record"`（待裁）。

### 5.3 内置函数全表（双态 R24）

| # | 函数 | 编译期签名 | 运行期签名 | 参数 | 返回 | 错误语义 | Phase | 来源/待裁 |
| :-: | :--- | :--- | :--- | :--- | :--- | :--- | :-: | :--- |
| F1 | `type_of` | `#reflect.type_of(v) -> reflect.Type` | `reflect.type_of(v) -> reflect.Type` | `v: 任意值` | 类型视图 | 4b：仅支持标量/record（复杂类型规则见 §5.6） | **4b** / 5 | R24 |
| F2 | `type_equal` | `#reflect.type_equal(a, b) -> bool` | 同 | `a,b: reflect.Type` | 同一条目 ⇒ true | 非类型实参 ⇒ 编译错误 | **4b** / 5 | R24 |
| F3 | `callable` | —（**4b 不提供**） | `reflect.callable(x) -> bool` | `x: 任意值` | 是否可调用 | 永不失败 | **5** | 🔴-2 移出 4b |
| F4 | `collect` | `#reflect.collect(name: string) -> [reflect.Entry]` | `reflect.collect(annotator: string) -> [reflect.Entry]` | 编译期：`#type` 名；运行期：注解器名 | 条目列表 | 未匹配 ⇒ `[]`；名非法 ⇒ 编译错误 | **4b**（仅编译期）/ 5 | **【新增】**（原稿双态表无编译期 collect）+ R-1 |
| F5 | `type` | `#reflect.type(#T: type) -> reflect.Type`（形态待 #20） | `reflect.type(name: string) -> Optional[reflect.Type]` | — | 类型视图 | 运行期不存在 ⇒ `None` | **5** | 4b 不做（D24） |
| F6 | `target` | `#reflect.target() -> #reflect.Target` | — | 无参 | 挂载点视图 | 非挂载上下文 ⇒ 编译错误 | 5 | R-4 |
| F7 | `metadata` | `#reflect.metadata(...) -> ...`（形态待定） | — | 待定 | 当前挂载的元数据 | 待定 | 5 | R-6 |
| F8 | `invoke` | — | `reflect.invoke(entry: reflect.CallableEntry, args: [reflect.Any]) -> reflect.Any` | 条目 + 参数 | 调用结果 | 签名不符/非可调用 ⇒ 运行期 `Error` | 5 | R-8 |
| F9 | `call` | — | `reflect.call(type_name: string, method_name: string, args: [reflect.Any]) -> reflect.Any` | 类型名+方法名+参数 | 调用结果 | 未找到 ⇒ 运行期 `Error` | 5 | R-8 |

**双态差异（R24）**：`type`（编译期类型实参 / 运行期字符串）、`target`/`metadata`（仅编译期）、`collect` 编译期为【新增】、其它同名同义。

**零成本（R24）**：4b 不接 CodeGen，天然满足；验收 B6 逐字节。

### 5.4 4b 的 Entry 部分填充（外审 🟡-12）

- 4b 的 `#reflect.collect` 返回的 `Entry` **只填 `kind` / `name`**（`metadata` 为空列表）；`params/ret/fields/methods` 留空（Phase 5 填）。
- 在文档与验收注明「4b 是部分填充」，避免 Phase 5 误判兼容。

### 5.5 调用机制（外审 🔴-3 的核心新增）

**问题链**：`#reflect.type_of(42).kind()` 的 AST 是
`MetaCallExpr(callee=MetaMemberExpr(base=MetaValueRefExpr("reflect"), member="type_of"), args=[42])`（S22）。
`MetaValueRefExpr("reflect")` 求值需要 `reflect` 绑定；`reflect.Type` 值的 `.kind()` 需要方法分派。

**设计（三步，均标【新增】实现选择）**：

1. **`reflect` 单例注入**：`Evaluator` 内置（不写用户 const 表）——
   **在 `evalExpr` 的"不支持清单"（`Evaluator.cpp:171-175`，含 `MetaValueRefExpr`）之前**新增分支：`MetaValueRefExpr` 且 `name == "reflect"` ⇒ 返回哨兵 `Value{kind=Record, s=内部保留标记}`；**不要**照抄现有 fail 结构（外审 🟡-5）。
   **保留标记（外审 🟡-4）**：哨兵的 `s` 用**源码不可能产生**的字符串（如 `"\x1freflect"` / `"\x1freflect.Type"`），避免与用户 `type reflect.Type` / `module reflect` 碰撞；`valueToAst` 遇该前缀直接报错（编译期专属）。
2. **`reflect` 方法分派**：`callMethodOn` 在「内建白名单 → record 用户方法」之前，特判 `obj.s == "reflect.Reflect"`：
   - `type_of` / `type_equal`（4b）→ 求值实参、返回类型视图；
   - `collect`（4b）→ 读 `MountTable`（EvalPass 阶段 C 已就绪）；
   - `type` / `target` / `metadata` / `invoke` / `call` → 报 `not implemented yet (Phase 5)`。
3. **`reflect.Type` 值的方法**：`callMethodOn` 特判 `obj.s == "reflect.Type"`：
   - `name()` / `kind()` 读 record 字段返回；
   - `fields()` / `methods()` → Phase 5（报未支持）。

**为什么不用 `#type` 方法表**：`DeclIndex` 明确不登记 `#` 接收者方法（S14），且 Phase 3 无编译期方法分派——走内置白名单是最省且不阻塞 Phase 5 重构的路径。**这是【新增】实现选择**（语言层 `#reflect.xxx(...)` 语法不变）。

### 5.6 `type_of` 的 name/kind 推导规则（外审 🟡-6）

| `Value` | `name()` | `kind()` | 4b |
| :--- | :--- | :--- | :-: |
| Int | `"int"` | `"prim"` | ✅ |
| Float | `"float"` | `"prim"` | ✅ |
| Bool | `"bool"` | `"prim"` | ✅ |
| String | `"string"` | `"string"` | ✅ |
| None | `"None"` | `"prim"`（⚠️值域无 none，R-12） | ✅/待裁 |
| List<T> | `"Array<T>"`（`T` 用递归 name） | `"array"` | 5（复杂泛型名） |
| Optional<T> | `"Optional<T>"` | `"optional"` | 5 |
| Record | `typeName`（限定名） | `"record"` | ✅（基本） |
| Enum | `typeName` | `"record"`（⚠️值域无 enum，R-12） | 待裁 |
| Union | 待定 | `"union"` | 5 |

- **4b 保证**：int/float/bool/string/record/None 的 name/kind；复杂泛型/union 归 Phase 5（标【阶段切分】）。
- **泛型 record 的 name() 降级（外审 🟡-7）**：`Value.s` 只有类型名，泛型实参在 `Value.type->typeArgs`；4b 的 `name()` 对泛型实例**返回基名**（`"Box"`，不拼 `<int>`），泛型实例归 Phase 5。
- **`type_equal` 比较（外审 🟡-6）**：按 `name()` 的限定名字符串比较，**不使用 `Value::ident`**（S16：ident 是 bug-121 的容器 `==` 身份）。这是**近似**（原稿语义是「同一表条目」）：两个模块同名的非 `pub` 类型会被误判为同一条目；4b 接受近似并在文档标注，Phase 5 换「条目 id」精确比较。

### 5.7 `reflect.Type` 的编译期表示

- `Value::Kind::Record`，`s = "\x1freflect.Type"`（**保留标记**，外审 🟡-4），`names = ["name","kind"]`，`elems = [StringLit, StringLit]`。
- **不用** `Value::ident`（S16 语义冲突）；`type_equal` 按 `s`/名字字段比较。
- **`valueToAst` 守卫（泛化，外审 🔴-1 第 3 点）**：回写前查 `MetaRegistry`——
  - `s` 以 `"\x1f"` 开头（reflect 视图）⇒ 报错；
  - `s` 命中某个 `#type` 名（编译期类型）⇒ 报错 `compile-time type '<T>' cannot be used in runtime code`；
  - 这样 `#(#CFG)` / `#(some(#Ev{...}))` 之类间接路径全部堵住（不只 `reflect.Type`）。

---

## 6. 差异表（D1–D27）

| # | 原稿 | v5 | 标记 | 理由 |
| :-: | :--- | :--- | :--- | :--- |
| D1 | §6.3 `by #f`（Phase 4） | Phase 5 | **【新增收窄】** | R28/#23 → P4-1 |
| D2 | §6.3 `Self impl` | Phase 5（不改 Parser） | **【待裁定】** | B-06 + #22 → P4-7 |
| D3 | §4.3 可挂载点 | 四类 | 【规范】+ 裁定 B-01 | S18 |
| D4 | §4.4 Code 检查 | **Phase 5 检查，Phase 6 织入** | **【阶段切分】** | 🔴-4 修正 |
| D5 | §4.1 字段值常量 | EvalPass A 阶段 | 【补口】 | S8/S9 |
| D6 | §6.7 泛型挂载 | 声明侧；构造侧不做 | **【新增收窄】** | S6 → P4-2 |
| D7 | §6.4 重复目标 | Parser 检查（Phase 5） | 【规范】 | R13 |
| D8 | §4.5 `#type` 方法 | 只留 AST（Phase 6 执行） | 【阶段切分】 | — |
| D9 | §4.1 字段类型值域 | 校验 | 【规范】 | bug-124 |
| D10 | §4.3 从近到远 | 反序 | 【新增】 | S15 |
| D11 | 无 `#where` 默认 | Phase 5（4a 不支持带 `#where` 挂载） | 【新增收窄】 | 4a 范围 |
| D12 | `#type` 方法登记 | 不建索引 | 【新增】 | S14 |
| D13 | builtin `pub #type` | 沿用 DeclIndex | 【新增】 | → P4-5 |
| D14 | A-11 | 延后 | 【待裁定】 | → P4-6 |
| D15 | §4.6 当值来用 | 4a 实现 ① ②；③ Phase 6 | 【新增】+【阶段切分】 | R8 |
| D16 | §4.2 独立值构造 | `evalMetaConstruct` 统一 | 【规范】 | R2 |
| D17 | `#type` 可见性 | 内部规则 | **【新增】** | P4-9 |
| D18 | `method impl I` | Phase 5「存在语义」，待裁 | **【待裁定】** | R27 → P4-8 |
| D19 | `impl` 用于 fun/interface | Phase 5 报错 | **【新增】** | — |
| D20 | 非 Code `#fun` 带 `#where` | Phase 5 报错 | **【新增】** | — |
| D21 | 阶段划分（Phase 4 = 五界 + Code） | 拆 4a/4b/5/6 | **【新增收窄】** | 主人裁定 |
| D22 | `#reflect.collect` 编译期形态 | 4b 提供 | **【新增】** | R24 无此形态 → R-1 |
| **D23** | **`callable` 4b** | **4b 不提供（移 Phase 5）** | **【阶段切分】** | 🔴-2：FunExpr 被求值器拒绝（S7） |
| **D24** | **`type()` 4b** | **4b 不提供（移 Phase 5）** | **【阶段切分】** | 形态待 #20；4b 无可验证形态 |
| **D25** | **`#reflect.Type`（v4 新造名）** | **废除；一律 `reflect.Type`** | 【规范】（撤回 v4 偏离） | 原稿 §10.4/§10.6 无 `#` |
| **D26** | **`reflect.Any` 是 record 类型** | **按原稿 `type reflect.Any = { ... }`；字段待 R-6** | 【规范】 | 原稿 §10.2 `:888` |
| **D27** | **`#reflect` 方法（#type 方法）** | **走 Evaluator 内置白名单分派** | **【新增】实现选择** | S14：DeclIndex 不登记 `#` 方法 |
| **D28** | **§9.2 编译期语境** | 独立值构造**仅限** `#const`/`#{}`/注解字段；`let x = #X{...}` 报错 | **【规范】** | 原稿 §4.7/§9.2（外审 🔴-1） |
| **D29** | **多文件 EvalPass 顺序** | main 级两遍：全模块 A+B → 全模块 C | **【新增】实现选择** | 外审 🔴-2；R-13 A |
| **D30** | **`valueToAst` 回写守卫** | 编译期专属类型（`#type` 值 / reflect 视图）一律拒绝回写 | **【新增】/【补口】** | 外审 🔴-1 第 3 点 |
| **D31** | **`reflect` 哨兵标记** | 用源码不可产生的保留前缀（`"\x1f..."`）防碰撞 | **【新增】实现细节** | 外审 🟡-4 |
| **D32** | **`type_equal` 语义** | 4b 按限定名近似；Phase 5 换条目 id | **【新增收窄】** | 原稿「同一表条目」；外审 🟡-6 |

---

## 7. 验收

### 7.1 Phase 4a

| # | 用例 | 期望 |
| :-: | :--- | :--- |
| A1 | `#type Tag = { name: string }` + `#Tag{ name = "x" } fun f() {}` | 通过 |
| A2 | `#type Ev = { event: string, priority: int = 0 }` + `#Ev{ event = "J" }` 挂 method | 通过 |
| A3 | `#A{...} #B{...} fun f()` | 通过 |
| A4 | 未知字段 / 缺必填 / 类型不符 / 默认值非法 | 报错（4 条） |
| A5 | 同一配置器两次（含 `#const` 间接） | `mounted twice` |
| A6 | `let x = #Ev{ event = "J" }` | **报错** `compile-time type 'Ev' cannot be used in runtime code`（原稿 §4.7/§9.2，外审 🔴-1） |
| A6b | `#{ let x = #Ev{ event = "J" }; return x.event }` | 通过（编译期语境） |
| A7 | `#const CFG = #Ev{ event = "J" }` + `#CFG.event` | 通过 |
| A10 | `#type X = { n: int = #reflect.collect("X").len() }`（A 阶段使用 collect） | 报错 `'#reflect.collect' is not available while evaluating metadata` |
| A8 | `#type X #where {...}` **声明本身** | 通过（只解析，不校验） |
| A8b | `#type X #where {...}` **挂载到声明** | 报 `'#where' validation is not implemented yet (Phase 5)` |
| A9 | `#fun` 注解器前缀 | 报 `annotator metadata is not implemented yet (Phase 6)` |

### 7.2 Phase 4b

| # | 用例 | 期望 |
| :-: | :--- | :--- |
| B1 | `#reflect.type_of(42).kind()` / `.name()` | `"prim"` / `"int"` |
| B2 | `#reflect.type_equal(#reflect.type_of(1), #reflect.type_of(2))` | `true` |
| B3 | ~~`#reflect.callable(fun...)`~~ | **移 Phase 5（D23）** |
| B4 | `#reflect.collect("EventRegister")` | 非空；`name`/`kind` 正确、`metadata == []` |
| B5 | `#reflect.collect("不存在")` | `[]` |
| B6 | 无 `import reflect`/无注解程序 | 产物逐字节不变 |
| B7 | `#reflect.type(...)` | 报 `not implemented yet (Phase 5)`（D24） |
| B8 | `#(#CFG)`（把编译期类型值回写运行期） | 报错 `compile-time type '<T>' cannot be used in runtime code`（`valueToAst` 守卫，§5.7；与 A6 同一条文案） |

### 7.3 回归与零成本

- 全量单测：**以实施当天实测为基线**（不写死）。
- `example/compile.cmd` + `test.exe`；`test.aura` md5 不变。
- 零成本：项目根运行 `build\aurac.exe example\test.aura --cpp _zero_cost\before.cpp -S` / `after.cpp`，`fc /b` 一致。

---

## 8. 实施步骤

| 步 | 内容 | 验收 | 回滚 |
| :-: | :--- | :--- | :--- |
| P4-0 | 本 plan v5 审查 + §10 裁定 | 主人放行 | — |
| P4-1 | `MetaRegistry` + `MountTable` 结构 + main 构建时点（EvalPass 前） | 单测 | 删文件 |
| P4-2 | EvalPass 三子阶段（A 元数据 / B 挂载表 / C 普通表达式） | A 阶段字段值被求值；B 表条目正确 | 回退 EvalPass |
| P4-3 | `evalMetaConstruct` + `setMetaRegistry` | A6/A7 | 回退 |
| P4-4 | Sema 消费 MountTable：字段校验 + 类别 + 带 `#where` 报未支持 | A1–A5/A8b | 回退 |
| P4-5 | 4b：`reflect` 哨兵 + `type_of`/`type_equal` 白名单分派 + `reflect.Type.name/kind` | B1/B2 | 回退 Evaluator |
| P4-6 | 4b：`collect` 读 MountTable（部分填充） | B4/B5 | 回退 |
| P4-7 | 零成本 + 全量 + V 批 + 文档 | 全绿 | — |

---

## 9. 风险

| # | 风险 | 缓解 |
| :-: | :--- | :--- |
| R1 | EvalPass 三子阶段改动面大 | 先 A/B/C 分离但共用遍历；全量 + 零成本 |
| R2 | `reflect` 哨兵与用户 `reflect` 名字冲突 | 哨兵只对 `MetaValueRefExpr("reflect")` 生效；用户 `let reflect = 1` 是运行期名，不受影响（2A(a) 机制） |
| R3 | `reflect.Type` 回写到运行期 | `valueToAst` 检测并报错 |
| R4 | `type_equal` 按名字，同名跨模块歧义 | registry 查找阶段先报 ambiguous |
| R5 | 4b collect 部分填充被误判为完整 | 文档 + B4 显式断言 `metadata == []` |

---

## 10. 待裁定清单

### 10.1 阶段/范围（8 项）

| # | 事项 | 选项 | 推荐 |
| :-: | :--- | :--- | :-: |
| P4-1 | `by #f` | A 推迟 Phase 5 / B 最小 Target 桩 | **A** |
| P4-2 | 泛型构造 | A 不做 / B 补 typeArgs | **A** |
| P4-3 | （**保留号**：原「`Code` 判定」，v5 起归 Phase 5 的 Code 检查；引用时勿当缺失） | — | — |
| P4-4 | 带 `#where` 的挂载（4a） | A 报未支持 / B 静默跳过 | **A** |
| P4-5 | builtin `pub #type` | A 沿用 / B 单独登记 | **A** |
| P4-6 | A-11 | A 延后 / B 本阶段裁 | **A** |
| P4-7 | `Self impl` | A 推迟 / B 推翻 B-06 | **A** |
| P4-8 | `method impl I`（#11） | A 存在语义 / B 无结构匹配 | **A** |
| P4-9 | `#type` 可见性 | A 内部规则 / B 语言规则 | **A** |

### 10.2 reflect 接口（12 项；表已按推荐填写）

| # | 问题 | 选项 | 推荐 |
| :-: | :--- | :--- | :-: |
| R-1 | `collect` 匹配键 | A `#type` 名 / B 注解器名 / C 限定名 | **A** |
| R-1b | `collect` 编译期形态 | A 提供（【新增】）/ B 仅运行期 | **A** |
| R-2 | `reflect.Type` 编译期表示 | A `Record{s,name,kind}`（不用 ident）/ B 新增 Kind | **A** |
| R-3 | `type()` 形态（#20） | A 字符串 / B 类型实参 / C 重载 | **B（Phase 5）** |
| R-4 | `Target` 字段（#24） | Phase 5 再定 | **Phase 5** |
| R-5 | `kind` string/enum（#26） | A string / B enum | **A** |
| R-6 | `Config`/`Const`/`Any`/`metadata()` 字段（Q12） | 待定 | **Phase 5** |
| R-7 | `reflect.Instance` 定义 | 待定 | **待定** |
| R-8 | `invoke/call` 形态（Q12） | A `reflect.invoke(e,args)` / B `e.invoke(args)` | **A（Phase 5）** |
| R-9 | 运行期 reflect 是否 Phase 5 全做 | A 是 / B 再拆 | **A** |
| R-10 | `#interface` 产出 `InterfaceEntry`（#6） | 待裁 | **暂不** |
| **R-11** | **`callable` 为什么 4b 不做** | A 移 Phase 5（推荐）/ B 4b 实现 FunExpr 值 / C 4b 改负向用例 | **A** |
| **R-12** | **`None`/enum 的 `kind()` 值**（原稿值域无 `"none"`/`"enum"`） | A None→"prim"、enum→"record" / B 扩值域（需改原稿） | **A（暂）/B 待 Phase 8** |
| **R-13** | **`collect` 多文件可见性与顺序** | A 全局可见 + 模块路径字典序 + 源码序 / B 仅本模块 | **A** |
| **R-14** | **字段类型 `int → float` 隐式提升**（原稿未写） | A 允许提升 / B 严格相等（`priority = 1` 给 float 字段报错） | **A** |

---

## 11. 版本与外审处理

| 版本 | 变化 |
| :--- | :--- |
| v1 | 初稿（3 界）→ 外审 4🔴 |
| v2 | 五界矩阵 + 差异表 → 外审 5🔴 |
| v3 | 修 5🔴 → 主人裁定「先做无 #where 挂载 + 初步 reflect」 |
| v4 | 拆 4a/4b/5 + reflect 接口表 → 外审 4🔴/12🟡 |
| **v5** | **修 🔴-1（挂载表 schema + EvalPass 三子阶段）、🔴-2（`callable` 移 Phase 5）、🔴-3（`#reflect` 调用机制 §5.5）、🔴-4（阶段编号统一：5=检查/6=织入）；🟡 全 12 项落点；差异表扩到 D27；待裁定扩到 R-13** |
