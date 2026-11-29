# feature-21 Phase 5 计划（v7：定稿——三轮外审 + 主人 20 条裁定 + 最终轮 5🔴 修订）

- **Date**：2026-11-16（v7：**定稿**——第 13 条改 B（条目 id）、P5-D21/D22 定案；`change.md` 已按本版写入）
- **依据**：`question.txt` v0.4.1（原稿）§4.4 / §6.1–§6.7 / §7 / §10 / §13；feature-21 Phase 5/6；feature-10 §2/§3/§4/§12；调研 `scripts/f21_p5_recon_report.md`；三轮外审 `out.md`；**主人裁定**（20 条，见 §10 决议表）
- **前置**：Phase 4a/4b（1769/1769）

---

## 0. 标记约定（沿用 Phase 3；每条偏离必须带标记 + D 编号）

| 标记 | 含义 |
| :--- | :--- |
| **【规范】** | 原稿明文 |
| **【新增】** | 原稿未定义，本计划主动引入 |
| **【阶段切分】** | 原稿有语义，本阶段不做、归后续 |
| **【新增收窄】** | 原稿要求/沉默、主动限制 |
| **【补口】** | 前期遗留 |
| **【待裁定】** | 仍待主人/后续裁定（本版**只保留未决项**） |

---

## 1. 目标与划分（按主人裁定重排）

| 批 | 范围 | 出口 |
| :-: | :--- | :--- |
| **5a** | 四界校验（`throws`/`impl I`/`Self impl I`/`{...}`）+ `#where` 目标类别/重复检测 + `#reflect` **建模甲改造**（预定义 `#type` + `#const`）+ 编译期 `#reflect.type(#T)`（**仅类型实参**）与 `type_of` 复杂类型 | §6.7 第一、二、四组；W1–W7/W11/W12/W13/W14/W15 |
| **5b** | 运行期静态表扩列 + **最小 `Any/Config`** + `invoke`/`call` + 完整 `Entry` + `collect`（编译期 + 运行期**双态**）+ 按模块裁剪 + `MountTable→CodeGen` 通道 + `builtins/reflect.aurai` | V1–V7 |
| **5c** | `by #f`（`#reflect.Target`）+ `#reflect.target()`/`metadata()` + `Target` 字段（待 reflect 库） | X1–X3 |

**主人裁定带来的范围变化**：

- **`#fun` 返回 `Code` 检查 → 移 Phase 6**（第 17 条选 B：等 Phase 6 定义 `Code` 类型）。5a **不做** Code 检查，`#ann()` 前缀保持现状报 `annotator metadata is not implemented yet (Phase 6)`（D25，【阶段切分】）；原稿 §4.4 的「Phase 5 交付」因此**推迟**（记录在 §11）。
- **非 `Code` 的 `#fun` 带 `#where`：P5 不做**（第 6 条：P5 结束后立刻做 warning 机制；本版不实现该检查，D26，【阶段切分】）。
- **`#reflect` 改为建模甲**（第 14 条选 B）：预定义 `#type Reflect` + 单例 `#const reflect`，不再用硬编码名字检查（D27）。
- **不做字符串形态 `type("P")`**（第 8 条选 B）：编译期只收类型实参 `#T`（D28）。
- **5b 做最小 `Any/Config` + `invoke/call` + 完整 `Entry`**（第 9/10 条选 B）。
- **裁剪按模块**（第 16 条选 B）。

---

## 2. 原稿依据（R1–R22）

| 编号 | 原稿位置 | 要求 |
| :-: | :--- | :--- |
| R1 | §6.3 `:377-387` | 五界；`Self impl` 仅 method；`by #f` 收 `#reflect.Target` |
| R2 | §6.4 `:391-395` | `:` 可省；`Self` 非介词；顶层 OR；同目标重复报错 |
| R3 | §6.6 `:415` | 挂载时检查 |
| R4 | §6.7 `:419-449` | 四组例集 |
| R5 | §4.4 `:215-222` | 挂载点 `#fun` 必须返回 `Code`（**本阶段不做，见 D25**） |
| R6 | §6.1 `:358-363` | `#where` 宿主；非 Code `#fun` 的 `#where`「无意义」（**P5 不处置，D26**） |
| R7 | §10.2 `:865-893` | reflect 类型族 / `kind` 词表 |
| R8 | §10.3 `:895-907` | 七个内置函数（Q12 待裁） |
| R9 | §10.4 `:909-923` | 双态；`target`/`metadata` 仅编译期；零成本 |
| R10 | §10.6 `:940-964` | 建模甲 |
| R11 | §10.1 `:856-863` | 只读视图；`Any`/`Instance` 例外 |
| R12 | §13 `:1021` | #11 `method impl I` 判定（**已裁：存在语义**） |
| R13 | §13 `:1028-1035` | #19/#22/#23/#24/#25/#26 |
| R14 | feature-10 §3.2 | CallableObj 契约 |
| R15 | feature-10 §4 | 零成本裁剪 |
| R16 | feature-10 §12.3 | Phase 5 与 feature-10 API 同批 |
| R17 | §10.2 `:883` | `InterfaceEntry`（#6 待裁） |
| R18 | §10.4 `:913-920` | 编译期 `callable` 形态 |
| R19 | §6.2 `:367-373` | 目标四类 |
| R20 | §4.5 `:231-233` | `#type` 方法执行（Phase 6） |
| R21 | §4.1 `:172` | **编译期类型不参与运行期类型系统**（第 11 条裁定的原稿依据） |
| R22 | §13 `:1007-1035` | 原稿待裁定全表（§11 列 P5 相关项） |

---

## 3. 源码现状（S1–S21；行号以实施当天为准）

（S1–S20 同 v2/v3；新增）

| # | 事实 | 证据 | 影响 |
| :-: | :--- | :--- | :--- |
| S21 | feature-10 的「收集形态」= feature-13 的 GlobalSymbolTable（两表同源），**没有**现成的 `MountTable→CodeGen` 通道 | feature-10 §2.1 `:112`；§12 | 5b 走 B 方案：新建显式通道（D29） |
| S22 | `SymbolInfo` 布局（`runtime/meta.h:56-76`）扩展会改变所有生成初始化器 | 同 S1 | 不得改布局（独立 `kAnnotTable`） |
| S23 | `EvalPass::collectMounts` 只把值放 `MountRecord.fields`，**不回写 AST** | `EvalPass.cpp:219-239` | 回写由 5b 的通道方案负责（D29） |

---

## 4. 五界矩阵 + 界×目标适用矩阵（含裁定结果）

### 4.1 五界处置

| 界 | 5a/5b/5c | 裁定/标记 |
| :--- | :--- | :--- |
| `throws` | 5a（fun/method；type/interface ⇒ **报错**） | 第 5 条选 A；【新增】（D15） |
| `impl I` | 5a（method→接收者/type→自身；fun/interface ⇒ **报错**；裸名比较） | 第 3/4 条选 A；【规范】+【新增】 |
| `{...}` | 5a（AND、**禁嵌套**） | 【规范】 |
| `Self impl I` | 5a（**复用 `Kind::Impl` + `selfTarget` 开关**；仅 `#where` 且仅 method） | 第 1 条选 B / 第 2 条选 A（B-06 保持：Self 非关键字，是 reflect 内置变量） |
| `by #f` | 5c | 第 19 条选 A；【阶段切分】 |

### 4.2 界 × 目标矩阵（标注哪些是【新增】）

| 界 | `fun` | `method` | `type` | `interface` |
| :--- | :-: | :-: | :-: | :-: |
| `throws` | ✅ | ✅ | ❌ 报错【新增】 | ❌ 报错【新增】 |
| `impl I` | ❌ 报错【新增】 | ✅ 接收者 | ✅ 自身 | ❌ 报错【新增】 |
| `Self impl I` | ❌ 报错【新增】 | ✅ 接收者所属类型 | ❌ 报错【新增】 | ❌ 报错【新增】 |
| `{...}` | 递归 | 递归 | 递归 | 递归 |
| `by #f` | 5c【新增】 | 5c【新增】 | 5c【新增】 | 5c【新增】 |

（`by #f` 原稿仅给 method 示例（`:439`），其余三类的适用性是【新增】，5c 裁定。）

---

## 5. 设计

### 5.1 四界校验（5a）

`MetaMountChecker::checkMetaMounts` 替换 `MetaMountChecker.cpp:90-92` 的「`'#where' validation is not implemented yet (Phase 5)`」：

- 目标类别（R19）；界：
  - `throws`：`FunDecl::throws || MethodDecl::throws`；type/interface ⇒ `'throws' bound is not defined for '<kind>' targets`（第 5 条 A）；
  - `impl I`：method → `recordImplIfaces_[recordTypeKey(receiver)]` 含裸名；type → 自身；fun/interface ⇒ `'impl' bound is not defined for '<kind>' targets`（第 3/4 条 A）；
  - `Self impl I`（**仅 method**）：接收者类型是否 impl I；非 method ⇒ `'Self impl' is only valid for 'method'`；
  - `{...}`：递归 AND；Pack 嵌套在 `parseBound` 报 `'{...}' cannot nest`；
  - `by #f`：5c 前报 `'by #f' bounds require #reflect (Phase 5c)`。
- **重复目标**：`parseWhereClause` 加 `seen`；文案按 `isMount` 区分（§5.2）。
- **报错锚点**：前缀节点（第 18 条选 B）；**载具**：`MountRecord` 增 `const ASTNode* at`（`MountTable.h` 同步；`collectMounts` 填 `mc`），`checkMetaMounts` 用 `rec.at` 定位（审查 🟡-1）。
- **Code 检查不做**：`#ann()` 前缀保持 `EvalPass.cpp:189-191` 的 Phase 6 报错（D25）。

### 5.2 `Self impl` 的解析（第 1/2 条裁定）

**裁定**：`Self` **不是关键字**（保持 B-06），它是 **reflect 库的内置变量**（代表「目标所属类型」）；`Self impl I` 是「target = Self（内置变量）、界 = impl I」的**普通界**。

- `Bound` **不新增 Kind**；加 `bool selfTarget = false;`（`Kind::Impl` 时有效）；
- `parseBound` **改名 `allowMount`**（同时兼管 `throws` 与 `Self`；`where` 泛型侧传 `false`，`#where` 传 `true`，审查 🟡-3）：
  ```cpp
  // `:` 后：Self impl <I> ⇒ Bound{Kind::Impl, selfTarget=true, interfaceName=I}
  //       自 `Self` 起消费 2 个 token（Self + impl），再接接口名
  ```
- `Self` 出现在其它位置（`where` 的 target 位）保持现状（已合法，S5）；
- 覆盖 `ASTPrinter`（`selfTarget` 打印为 `Self impl I`）、`clone`/copy；
- 语义（Sema）：`selfTarget` 的 `impl` 界 ⇒ 目标 method 的**所属类型**是否 impl `I`；非 method ⇒ 报错（4.2 矩阵）。

### 5.3 `#reflect` 建模甲改造（第 14 条裁定；D27；审查 🔴-1 修法 A）

**裁定**：预定义 `#type Reflect` + 单例 `#const reflect`（建模甲的**语义**）；**实现载体 = Evaluator 全局 Value 绑定表**（不写 const 表）：

- **为什么不能走 const 表**（审查 🔴-1）：`ConstTable` 只存 AST（`ExpandConst.h:39-48`），无法存 Value 哨兵；且 `ExpandConst` 早于 EvalPass（`main.cpp:158-165` vs `:174`），「EvalPass 在 run 前注入」对 `ResidualWalker` 不可见；
- **实现**：`Evaluator` 新增 `std::unordered_map<std::string, Value> builtinBindings_`（初始化含 `reflect` → 哨兵 `Value{s="\x1freflect"}`）；`evalExpr` 的 `MetaValueRefExpr` 分支**先查 `builtinBindings_`**（取代 4b 的 `name=="reflect"` 硬编码特判）；
- `#type Reflect` 仅作语义声明（文档），**不**合成 `Program::decls` 条目；
- **保留名**：`reflect` 是内置名，用户声明同名 `#const/let/type reflect` ⇒ `'reflect' is a builtin name`（P5-D21，新裁定项）；
- `callMethodOn` 的 `\x1freflect` 分派保留（方法实现层）；
- D27 只宣称「名字→值」走**绑定表**，不宣称 const 表；与 4b 差异 = 硬编码特判 → 绑定表查询。

### 5.4 编译期 reflect：`type` / `type_of`（第 7/8/11 条裁定；审查 🔴-5）

**TypeIndex（恢复设计）**：
```cpp
// src/CompileTime/TypeIndex.h（新）
struct TypeEntry { std::string name; const Decl* decl; std::string modulePath; bool isPublic; bool isMeta; };
class TypeIndex {
public:
    void addModule(const std::string& path, const Program& prog);   // TypeDecl/InterfaceDecl/EnumDecl/MetaTypeDecl
    const TypeEntry* find(const std::string& name, const std::string& fromModule, bool* ambiguous = nullptr) const;
};
```
- 构建：`main` 在 **EvalPass 之前**（与 MetaRegistry/DeclIndex 同批）；`Evaluator::setTypeIndex` 注入；
- 可见性：同模块优先 / 跨模块仅 pub / 多 pub ambiguous（审查 🔴-5 第 3 点）。

- **`#reflect.type(#T)`（仅类型实参，第 8 条 B；仅非泛型类型名，审查 🟡-12）**：
  - **ExpandConst 豁免不依赖 TypeIndex/MetaRegistry**（时序不可能——ExpandConst 早于它们，审查 🔴-5）：改为 `CompilationDriver` 内从 `WorkingMap` 扫描**本模块顶层类型名集合**（四类声明名）；豁免**仅限 `#reflect.type(...)` 实参位置**，且只对本模块可见名生效（审查 🟡-8，防 `#const E` 被同名 `#type E` 全局遮蔽）；
  - 求值期 `MetaCallExpr` 的 callee=`MetaMemberExpr(reflect,"type")`、实参为 `MetaValueRefExpr{"X"}` ⇒ **按 AST 名字查类型、不 evalExpr 实参**（审查 🟡-1）；
  - 解析顺序（**第 11 条选 B：单一类型名字空间，`#type` 优先**）：编译期 `#reflect.type(#X)` 与**运行期** `reflect.type("X")` **都先查 `MetaRegistry`（`#type`），命中即用；未命中再查 `TypeIndex`（运行期类型）**；同名 `#type E` 与 `type E` 并存时 `#type` 优先，不再有「两个命名空间同名 type」的歧义；
    - **偏离原稿 §4.1 `:172`**（「编译期类型不参与运行期类型系统」）：运行期 `reflect.type("E")` 命中 `#type` 时返回**编译期类型视图**（只读，仅 `name()`/`kind()` 有值，`fields()/methods()` 为空）；标【新增收窄】+ D31（主人 2026-11-16 裁定：为避免同名歧义接受此偏离）；
    - **数据源（审查 🔴-3）**：`#type` 原本不进 `kTypeTable`（`CodeGen.cpp:776` 跳过 `isComptimeDecl`）⇒ 5b 为每个 `MetaTypeDecl` 生成**合成 `MetaTypeRec`**（name + kind，`fields/methods` 空；`TypeKindBits` 加「编译期」位），与运行期类型同表发射；**只发射 `pub` 的 `#type`**（运行期无「调用模块」上下文，私有 `#type` 不进运行期表——P5-D22 待裁确认）；
- **`type_of` 复杂类型**（审查 🟡-2）：用 `TypeInfo::params`（`typeOf` 的 List/Optional/Union 分支填的是 `params`，不是 `typeArgs`）；`Array<T>`/`Optional<T>`/`Union` 的 `name()`/`kind()` 按 §10.2 词表写死期望（`array`/`optional`/`union`）；空容器/`none()` 降级（`"unknown"`）；
- **`type_equal`（第 13 条选 B：条目 id）**：`reflect.Type` 值 = `Record{s="\x1freflect.Type", names={"name","kind","id"}, elems={name, kind, int}}`；`id` 由 `TypeIndex` 登记时分配（与 `MetaRegistry` 统一 id 空间，`#type` 与运行期类型同表）；`type_equal` 比较 `id` 字段；D14 改【新增】。

### 5.5 5b：静态表 + Any/Config + 通道（第 9/10/15/16 条裁定）

1. **`MountTable→CodeGen` 显式通道（第 15 条 B；D29；审查 🟡-2/3/4）**：
   - `main`：EvalPass 之后把 `MountTable` 序列化为 `AnnotSerialized{modulePath, declKind, ownerName, declName, annotator, fields(string→原值文本)}`（per module）；
   - **配对规则**：与 `MetaSymbolRec` 按 `(moduleKey, kind, ownerName, name)` 配对（`MetaSymbolRec.name` 是 Aura 限定名如 `"Player.heal"`——序列化必须带 `ownerName`，审查 🟡-2）；
   - **`literalText` 口径**：新增 `Value→文本` 序列化器（`ct::Value::toString` 是调试格式、字符串不带引号，不可直接用）；**存「原值文本」**，`MetaEmit::lit()` 统一转义一次（审查 🟡-4）；
   - **`reflectUsed_` 数据源**：`main` 汇总「任一模块 import reflect」→ 经 `CodeGenConfig`/`MetaCollector` 传到 `MetaEmit`（审查 🟡-3）；
   - 传给 `CodeGenerator`/`MetaCollector`：`MetaCollector::collectAnnotations(modulePath, serialized)`；
   - 理由：feature-10 的收集形态是 GlobalSymbolTable（S21），无现成挂载表通道；
2. **`kAnnotTable`（不改 `SymbolInfo` 布局，S22）**：
   - `MetaSymbolRec/MetaTypeRec.annotations`；`MetaMerger` 合并（**跟随 `addModule` 追加序**，不二次排序——审查 🟡-8）；
   - `index` 取 `MetaMerger::finalize()` 之后的 `MetaSymbolRec.index`/`MetaTypeRec.index`；
   - 结构：`{ indexKind: 0=symbol/1=type; index: uint32; annotator; fields; fieldCount }`；
3. **按模块裁剪（第 16 条 B）**：全局 `reflectUsed_ = 任一模块 import reflect`；为真时生成 `kAnnotTable`；**无 import 的模块不产出注解数据**（模块级 gate）；为假时完全不生成（V5）；feature-18 的 `kSymbolTable`/`kFrameDesc` 不裁（审查 🟡-7）；
4. **最小 `Any/Config`（第 9/10 条 B；审查 🔴-2：Aura 无映射类型、`...` 仅接口/函数签名）**：
   - **不透明类型 + C++ 桥接方法**（先例：`builtins/path.aurai:10` 的裸 `type Path`）：
     ```aura
     type reflect.Any
     fun (self reflect.Any) type() -> reflect.Type ...
     type reflect.Config
     fun (self reflect.Config) get(key: string) -> string ...
     ```
   - `reflect.Entry` 完整族（`FunEntry/MethodEntry/RecordEntry/InterfaceEntry` + `metadata: [Metadata]`）；
   - `Metadata = { annotator: string, config: reflect.Config }`；
   - `Any` 约束沿用 §10.2（调用前可推断具体类型）；V1/V3 断言改为经 `get(...)`/`type()` 访问（不写 `config["side"]` 下标）；
5. **`invoke`/`call` 在 5b**（第 9 条 B）：查 `SymbolInfo.materialize` → `CallableErased` → `invokeErased`；`materialize == nullptr` ⇒ 运行期 Error（审查 🟡-8/3.2）；
6. **`collect` 双态**（第 15 条补充：reflect 分编译期/运行期两部分）：
   - 编译期 `#reflect.collect(name)` 读 `MountTable`（4b 已实现）；
   - 运行期 `reflect.collect(name)` 读 `kAnnotTable`（5b）。

### 5.6 5c（`by #f` / `target` / `metadata`）

- `by #f`（第 19 条 A）：5c；`#reflect.target()` 需 `Evaluator::currentMount_`；
- `Target` 字段集合（第 20 条 B）：**待 reflect 库设计**（P5-D4 保留）；
- `#reflect.metadata()`：形态待 Q12。

---

## 6. 差异表（D1–D31）

| # | 原稿 | 本计划 | 标记 | 裁定/理由 |
| :-: | :--- | :--- | :--- | :-: |
| D1 | Phase 5 = 五界 + by #f + 完整 reflect | 拆 5a/5b/5c；三批全过才算 Phase 5 | **【新增收窄】** | 第 19 条 A |
| D2 | §6.3 `Self impl` | 复用 `Kind::Impl` + `selfTarget`；`parseBound(allowMount)` | **【新增】实现细节** | 第 1 条 B / 第 2 条 A（B-06 保持） |
| D3 | §6.1 `#fun` 的 `#where` + Code 检查 | **Code 检查移 Phase 6**；`#ann()` 保持现状报错 | **【阶段切分】** | **第 17 条 B** |
| D4 | §4.4 织入 | Phase 6 | 【阶段切分】 | — |
| D5 | §10.6 建模甲 | **改为预定义 `#type` + `#const`**（第 14 条 B） | 【规范】 | D27 |
| D6 | §10.4 `type(#T)` | **仅类型实参**（不做字符串） | **【新增收窄】** | 第 8 条 B |
| D7 | `Any/Instance/Config/Const` | 5b 做**最小 `Any/Config`**；`Instance/Const` 仍不做 | **【新增】** | 第 9/10 条 B |
| D8 | 运行期注解（`collect`） | 独立 `kAnnotTable`（不改 `SymbolInfo`） | **【新增】** | S22 |
| D9 | 零成本裁剪 | 全局 import gate + **按模块**不产注解数据 | 【规范】 | 第 16 条 B |
| D10 | `method impl I`（#11） | **存在语义 + 裸名** | 【规范】（已裁） | 第 3 条 A |
| D11 | 跨模块 impl | 仅本模块（未裁项保留） | **【新增收窄】** | P5-D6 |
| D12 | `type`/`interface` 挂载可见性 | 扩 `MetaTypeRec.annotations`；interface 缺口**记文档** | 【阶段切分】/【新增收窄】 | 第 12 条 A |
| D13 | `#where` 同目标重复 | Parser 检查 + 文案区分 | 【规范】 | — |
| D14 | `type_equal` 条目 id | **升级条目 id**（`TypeIndex` 分配） | **【新增】** | 第 13 条 B |
| D15 | 界×目标矩阵（fun/interface 报错） | 4.2 矩阵；**标记【新增】** | **【新增】** | 第 4/5 条 A |
| D16 | 非 Code `#fun` 的 `#where` | **P5 不做**（P5 后做 warning） | **【阶段切分】** | 第 6 条 |
| D17 | `#reflect.callable` 编译期 | 5a/5b 不做 | 【阶段切分】 | R18 |
| D18 | `interface` 挂载的运行期条目 | 不产 `InterfaceEntry`（缺口） | **【待裁定】** | 第 12 条 A + #6 |
| **D18'** | **v5 裁定（2026-11-24 主人拍板 M2）** | interface 挂载**本轮不做**：`checkMetaMounts` 对 interface 目标报 `annotating an interface is not supported in Phase 5 (recorded gap D18)`；interface 不进 `kTypeTable` ⇒ 到不了运行期；补 W16 用例 | **【已裁定】** | change.md v5 §0/§4.2/§8.3/§11.1 |
| D19 | `type_of` 复杂类型 | 用 `TypeInfo::params`；空容器降级 | 【新增】 | 审查 🟡-2 |
| D20 | 5a/5b 分批合入 | 必须标「5c 未完成」 | **【新增收窄】** | 第 19 条 A |
| **D25** | **§4.4 Phase 5 交付 Code 检查** | **推迟 Phase 6**（第 17 条 B） | **【阶段切分】** | 原稿 §4.4 的 Phase 5 出口落空 → §11 记录 |
| **D26** | **§6.1 非 Code `#fun` 的 `#where`** | **P5 不处置**（P5 后 warning） | **【阶段切分】** | 第 6 条 |
| **D27** | **§10.6 建模甲** | 预定义 `#type Reflect` + `#const reflect` 注入 | **【新增】实现路径** | 第 14 条 B |
| **D28** | **`type("string")` 形态** | **不做**（仅 `#T` 实参） | **【新增收窄】** | 第 8 条 B |
| **D29** | **注解数据通道** | `MountTable` 序列化 → `MetaCollector`（新通道） | **【新增】** | 第 15 条 B；S21 |
| **D30** | **`Self` 是 reflect 内置变量** | 非关键字；`selfTarget` 语义由 Sema 解释 | **【新增】说明** | 第 1/2 条裁定 |
| **D31** | **`type()` 单一名字空间（`#type` 优先）** | 编译期/运行期 `type()` 都先查 `MetaRegistry`；运行期命中返回编译期视图 | **【新增收窄】** | 第 11 条 B（主人 2026-11-16）；偏离 §4.1 `:172` |

---

## 7. 验收

### 7.1 5a

| # | 用例 | 期望 |
| :-: | :--- | :--- |
| W1 | `#where { method : impl Tickable }` + 接收者 impl | 通过 |
| W2 | 同上 + 未 impl | `cannot be mounted here` |
| W3 | `#where { type : impl Comparable }` + record impl | 通过 |
| W4 | `#where { method : Self impl Tickable }` + `fun (self Player impl Tickable) tick()` | 通过（新解析） |
| W5 | 同上 + 未 impl | `cannot be mounted here` |
| W6 | `{throws, impl Tickable}` | AND 正确 |
| W7 | `#where { fun, method }` | OR 正确 |
| W11 | `#where { fun, fun }` | `duplicate target 'fun'` |
| W12 | `#reflect.type(#Player)`（类型实参）/ `type_of([1,2])` / `type_of(none())` | 类型实参按名字查；`type_of([1,2])` ⇒ `Array<int>`/`array`；`type_of(none())` ⇒ **`"None"/"prim"`**（保持 4b 现实现，审查 🟡-5） |
| W13 | `#type Box<T> = { value: T }` + `#Box{ value = 1 }` + `#where { fun }` | 通过 |
| W14 | `#where { type : throws }` | `'throws' bound is not defined for 'type' targets` |
| W15 | `#where { method : {{throws}} }`（**双层**嵌套 Pack；单层 `{throws, impl T}` 合法——审查 🔴-4） | 解析期 `'{...}' cannot nest` |
| ~~W8/W9/W10~~ | Code 检查用例 | **移 Phase 6**（D25） |

### 7.2 5b

| # | 用例 | 期望 |
| :-: | :--- | :--- |
| V1 | `import reflect` + `#type E` 挂 `fun`/`type` + `reflect.collect("E")` | 条目 + `metadata[0].config` 有值（完整 Entry） |
| V2 | `reflect.type("Player")` / `type_of(v)` / `type_equal`；同名 `#type E`+`type E` ⇒ `type("E")` 命中 `#type E` | 正确（单一名字空间，`#type` 优先——第 11 条 B，D31；W12b 从 5a 移来，审查 🟡-6） |
| V3 | `reflect.callable(f)` / `invoke(entry, [..])` / `call("P","m",[..])` | 正确（最小 Any/Config） |
| V4 | 无 `import reflect` + 无注解 | 产物**零变化**（逐字节） |
| V5 | 有注解但**全局无 import** | `kAnnotTable` 不生成 |
| V6 | `interface` 挂载（缺口） | 文档说明 `collect` 不可见 |
| V7 | `materialize == nullptr` 的条目 `invoke` | 运行期 `Error` |

### 7.3 5c

| # | 用例 | 期望 |
| :-: | :--- | :--- |
| X1 | `#where { method : {throws, by #small_params} }` + `#fun small_params(t: #reflect.Target) -> bool` | §6.7 第三组通过 |
| X2 | `#reflect.target()` 在注解器内 | 返回最小 Target（字段待 P5-D4） |
| X3 | `#reflect.metadata()`（形态待 Q12） | 5c 定 |

### 7.4 回归

- 全量单测（**以实施当天实测为基线，不写死数字**）；
- `example/test.aura` md5 不变；`example/compile.cmd` + `test.exe`；
- 零成本逐字节（V4）；
- Phase 4 的 A9 用例保持现状（D25 后仍报 Phase 6），**无需翻转**。

---

## 8. 实施步骤

| 步 | 内容 | 验收 |
| :-: | :--- | :--- |
| P5-0 | 本 plan v4 审查 + 剩余待裁（P5-D14 等） | 主人放行 |
| **P5-1a** | `#where` 同目标重复（文案区分）+ Pack 禁嵌套 | W11/W15 |
| **P5-1b** | `Self impl`（`Bound.selfTarget` + `parseBound(allowMount)` + ASTPrinter/clone） | W4/W5 |
| P5-2 | `MetaMountChecker` 四界 + 矩阵 + 锚点（前缀节点） | W1–W7/W14 |
| P5-3 | `#reflect` 建模甲改造（`#type Reflect` + `#const reflect` 注入） | 5a 编译期 API 仍可用（4b 回归） |
| P5-4 | `ExpandConst` 类型豁免（`#X` 是否类型）+ `#reflect.type(#T)` 求值（不 evalExpr 实参）+ `type_of` 复杂类型（`params`） | W12/W13 |
| P5-5 | `MountTable→MetaCollector` 序列化通道 + `kAnnotTable` + 按模块 gate + `MetaMerger` 合并 | V1/V4/V5 |
| P5-6 | 最小 `Any/Config` + 完整 `Entry` + `invoke`/`call` + `builtins/reflect.aurai` + 白名单 | V2/V3/V7 |
| P5-7 | 5c：`currentMount_` + `target` + `by #f` + `metadata` | X1–X3 |
| P5-8 | 全量 + 零成本 + 文档（含 interface 缺口、§11 待裁） | 全绿 |

---

## 9. 风险（含三轮外审预判）

| # | 风险 | 缓解 |
| :-: | :--- | :--- |
| R1 | ~~`DeclIndex` 悬垂~~ **已因 D25 失效**（Sema 不再需要 `DeclIndex`/`program_`，审查 🟡-7） | — |
| R2 | ~~`SemAnalyzer` 无 `program_`/`FunInfo` 无 `mountWhere`~~ **已因 D25 失效**（Code 检查移 Phase 6） | — |
| R3 | 注解通道（S21 无现成） | 新建序列化通道（D29）；不改 `SymbolInfo` |
| R4 | 序列化配对按 `(moduleKey, kind, ownerName, name)`；缺省字段含默认值 | 同（审查 🟡-2；AST 回写已废弃） |
| R5 | gate 与 V5 | 全局 import gate；模块级不产注解（三轮 🔴-1 + 第 16 条 B） |
| R6 | `Self` 解析误伤用户类型参数名 | 仅 `#where` 且 `:` 后 `Self impl` 路径；`allowMount` 双参 |
| R7 | 建模甲改造影响 4b 回归 | `#const reflect` 注入后 4b 用例通过；哨兵不变 |
| R8 | `type(#T)` 实参不 evalExpr | 按 AST 名字查 TypeIndex/MetaRegistry（审查 🟡-1） |
| R9 | `type_of` 用错字段 | 用 `TypeInfo::params`（审查 🟡-2） |
| R10 | §9 R4 旧前提 | 已同步为通道方案（D29） |

---

## 10. 决议表（主人 20 条裁定 + 仍待定项）

| 条 | 裁定 | 落点 |
| :-: | :--- | :--- |
| 1/2 | `Self` **非关键字**，是 reflect 内置变量；`Self impl` 复用 `Kind::Impl` + `selfTarget`（第 1 条 B、第 2 条 A） | D2/D30；§5.2 |
| 3 | `method impl I` = **存在语义 + 裸名**（A） | D10；§5.1 |
| 4 | `impl` 用于 fun/interface ⇒ **报错**（A） | D15；§5.1 |
| 5 | `throws` 用于 type/interface ⇒ **报错**（A） | D15；§5.1 |
| 6 | 非 Code `#fun` 的 `#where`：**P5 不做**；P5 后立刻做 warning 机制（C） | D26 |
| 7 | `#reflect.type(#T)`：**A**，改法 = 检查 `#X` 是否为 `#` 类型（豁免） | D28 前的 §5.4；P5-4 |
| 8 | **不做字符串形态**（B） | D28 |
| 9 | 5b 做**最小 Any/Config + invoke/call**（B） | D7；§5.5 |
| 10 | 5b **最小 Config + 完整 Entry**（B） | D7；§5.5 |
| 11 | `type()`：**单一名字空间，`#type` 优先**（B）——同名 `#type E` / `type E` 时 `#type` 优先；运行期命中返回编译期视图（偏离 §4.1 `:172`，D31） | D31；§5.4 |
| 12 | interface 缺口**记文档**（A）+ §11 列原稿待裁 | D18；§11 |
| 13 | `type_equal`：**条目 id**（B）——`TypeIndex` 分配 id，`type_equal` 比 id | D14；§5.4 |
| 14 | `#reflect` **改建模甲**（B） | D5/D27；§5.3 |
| 15 | 注解通道：feature-10 **无现成** ⇒ **B（MountTable→CodeGen）** | D29；§5.5 |
| 16 | 裁剪**按模块**（B） | D9；§5.5 |
| 17 | `Code`：**等 Phase 6 定义**（B）⇒ P5 不做 Code 检查 | D25；§1 |
| 18 | 报错锚点 = **前缀节点**（B） | §5.1 |
| 19 | `by #f` 放 **5c**（A） | D1；§5.6 |
| 20 | `Target` 字段：**等 reflect 库**（B） | P5-D4（【待裁定】） |

**仍待定（本版不预设）**：P5-D6（跨模块 impl）、P5-D4（Target 字段，5c）。

**已定（主人 2026-11-16）**：P5-D21 = **报错**（`reflect` 保留名）；P5-D22 = **只发射 `pub` 的 `#type`**；P5-D23 = **Entry/Field/Method 收窄为不透明句柄**（BuiltinRegistry 无字段表）；P5-D24 = **类型名非限定**（`Type`，`.aurai` 解析限制）。

---

## 11. 原稿 §13 待裁定（P5 相关项，主人要求列出）

| # | 项 | 状态 | 与 P5 关系 |
| :-: | :--- | :--- | :--- |
| #4 | 四种读取路径的详细触发方案 | 待定 | 5c 的 `target`/`metadata` 读取路径 |
| #5 | `#type` 能否接入接口 | 待定 | 与 interface 挂载缺口（D18）相关 |
| #6 | `#interface` 定位 | 待定 | `InterfaceEntry`（D18） |
| #7/#20 | `typeof` vs `reflect.type_of`；`type(T)` 参数形态 | 待定 | 第 7/8 条已裁**类型实参**；第 11 条 B 定**单一名字空间**；#7 仍待 |
| #11 | `method impl I` 判定 | **已裁**（存在语义） | §5.1 |
| #12 | Q12 reflect 示例一致性 | 待定 | 5b 的 `Entry/Config` 形态（第 9/10 条 B 后需再对齐） |
| #19 | 不递归 / `Aura{}` / 织入形态 | 待 reflect 库 | Phase 6 |
| #22 | `fun`/`method`/`Self` 在 reflect 库中的建模 | 待 reflect 库 | 第 1/2 条裁定（Self = 内置变量）已给出方向 |
| #23 | `by #f` 完整签名 | 待 reflect 库 | 5c |
| #24 | `Target` 字段集合 | 待 reflect 库 | 第 20 条 B → P5-D4 |
| #25 | `target` 替换进 AST 的形式 | 待 reflect 库 | 5c |
| #26 | enum 替换（kind 值域） | 待裁定 | Phase 8 |

**D25 派生的缺口（须登记）**：`#fun` 的 `#where` 也随 Code 检查一起推迟到 Phase 6（原稿 §6.1「Code `#fun` 的 `#where` 在挂载时校验」本阶段不做）；验收不得把 §6.1 算作完成（审查 🟡-10）。

---

## 12. 版本

| 版本 | 变化 |
| :--- | :--- |
| v1/v2/v3 | 初稿 / 一审修订 / 二审修订（见历史） |
| **v4（2026-11-16）** | **按主人 20 条裁定重排**：Code 检查移 Phase 6（D25）、非 Code `#fun` 的 `#where` P5 不处置（D26）、`#reflect` 改建模甲（D27）、不做字符串形态（D28）、注解走 MountTable→CodeGen 通道（D29）、Self 非关键字 + `selfTarget`（D2/D30）、存在语义/报错矩阵/5b 最小 Any/Config/按模块 gate/前缀锚点；并按三轮外审修：`program_`/`fn->decl->mountWhere`、gate 与 V5、§8 补 ExpandConst 豁免/通道步骤、序列化配对、`type_of` 用 `params`、`parseBound(allowMount)`、`MetaMerger` 合并序 |
| **v6（2026-11-16）** | 按最终轮 5🔴/12🟡：D27 改「Evaluator 全局绑定表」（🔴-1）；Any/Config 改不透明类型 + 桥接（🔴-2）；`#type` 合成 `MetaTypeRec` 进运行期表（🔴-3）；W15 改双层 Pack（🔴-4）；恢复 TypeIndex + ExpandConst 改 WorkingMap 扫描（🔴-5）；补 `MountRecord.at`/序列化配对/`literalText` 口径/`reflectUsed_` 数据源；删失效 R1/R2；新增 P5-D21/D22 |
| **v7（2026-11-16）** | **定稿**：主人终裁第 13 条 = **B（条目 id）**；P5-D21 = 报错（`reflect` 保留名）；P5-D22 = 只发射 `pub` 的 `#type`。`change.md` 已按 v7 写入。 |
