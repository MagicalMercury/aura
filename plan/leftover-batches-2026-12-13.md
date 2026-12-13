# 遗留项批次划分与实施方案（待业主审查）—— 2026-12-13

> **本文性质**：`plan/` 草案，**供业主单独审查**，不是 `change.md`。
> **来源**：外审 19 条（A–S）之外，本轮修复过程中**新发现**的遗留项。
> 外审 19 条本身的处置见 `plan/ct-bugs-review-2026-12-13.md`（17 已修 + 1 文档 + B/K 在批 7）。
>
> **本文只处理 6 条遗留**，并给出批次划分。审查通过后，各批次再按 §5 逐条写施工简报。

---

## 0. 一览

| # | 遗留项 | 性质 | 现状 | 建议批次 | 需业主裁定 |
| :-- | :-- | :-- | :-- | :-- | :-- |
| **L1** | 接口**视图值**经 erased thunk 被当 `GcObject*` | 真 bug（与 bug-172 同族，未修部分） | ❌ 实测仍红 | **批 8** | ✅ 装策略 |
| **L2** | 多签名 `Callable` 不传 `calleeSig` | 真 bug（批 5 引入的窄口子） | ⚠️ 潜在错配，无探针 | **批 8** | ❌ |
| **L3** | 方法位**同层**重声明未检查 | 缺口（bug-182 的方法版） | ⚠️ 未验 | **批 8** | ✅ 是否要 |
| **L4** | 容器矩阵三条待查（元组 / `Box<[Any]>` / 接口参数） | 未探明 | ❔ 探针待补 | **批 8**（只查不改） | ❌ |
| **L5** | bug-173 的**方法位** `-> Any` 未特化 | 刻意不做，已登记 | ⚠️ 半同步会产坏 C++ | 视需要 | ❌ |
| **L6** | bug-173 的**闭包返回位** `fun() -> Any` | 刻意不做，需 feature-06 | — | 暂缓 | ❌ |

**批 8 = L1 + L2 + L3 + L4（探明）**。L5/L6 建议明确「不做」或另立 feature 单。

---

## 1. L1：接口视图值经 erased thunk 被当 `GcObject*`

### 1.1 现象（实测，2026-12-13）

探针 `scripts/_tmp/t7/b171_iface_direct.aura`（bug-171 的验证 B —— **本模块场景**，`NodeRec`/`Node` 同文件；
不是跨模块复现件）：

```aura
interface Node {
    next() -> Node
    apply(f: fun(U) -> U) -> int
    val() -> int
}
type NodeRec = { n: int }
fun (self NodeRec impl Node) next() -> Node { let self2: Node = self; return self2 }
// ...
fun main(io: Io) throws {
    let r: NodeRec = { n = 5 }
    let nd: Node = r
    let n2 = nd.next()                       // ← 接口方法返回**视图值**
    let v = n2.val()
    io.println(str(v + r.apply(fun(x: int) -> int { return x + 1 })))
}
```

```
$ ./build/aurac.exe ... --cpp .../x.cpp -S     # aurac 通过
$ g++ ... x.cpp
x.cpp:230:45: error: invalid 'static_cast' from type 'Node' to type 'aura_rt::GcObject*'
```

### 1.2 根因

同一句兜底（`src/CodeGen/ExprClosureArgs.cpp:36`）：

```cpp
bool erasedIsPtrCpp(const std::string& t) {
    if (t == "int32_t" || t == "double" || t == "bool") return false;
    if (t == "void" || t == "aura_rt::NoneType") return false;
    return true;   // 其余一律 GC 指针  ← 接口视图 Node 落这里
}
```

**接口视图是 C++ 值类型结构体**，由 `src/CodeGen/DeclGen.cpp:300-316` 生成——
**这是既有机制，与 bug-171 单轨无关**（单轨改的是 impl 方法体发射到哪里，不改视图 struct 的形态）：

```cpp
// scripts/_tmp/p7v/x.cpp 实测产物
struct Node {
  Node (*nextFn)(aura_rt::GcObject* self) = nullptr;      // 纯虚方法 → 每个一个函数指针
  int32_t (*valFn)(aura_rt::GcObject* self) = nullptr;
  aura_rt::GcObject* self = nullptr;                      // ← self 是**最后**字段
  Node next() { return nextFn(self); }
  int32_t val() { return valFn(self); }
};
```

- 视图**不继承 `GcObject`**，不能 `static_cast<GcObject*>`；
- **尺寸 = Fn 字段数 × 8 + 8(self)**，而 Fn 字段数 = **纯虚方法数**：
  默认方法不占 Fn 字段（由视图内默认方法体承接）；`CppBridge` 与含**自由裸泛型**的方法
  （`ifaceMethodHasFreeGeneric`）**跳过生成**（`DeclGen.cpp:305-310`）。
  本探针的 `apply(f: fun(U) -> U)` 就是自由泛型 ⇒ **不生成 `applyFn`**，
  故 `Node` 只有 2 个 Fn + self = **24 字节**，已超过 `CallArg::Inline` 的 16 字节槽。
- **尺寸随方法数线性增长**：4 个纯虚方法 = 40B。⇒ 任何「固定扩槽」方案都对方法数不封闭（见 L1-b）。

⇒ 既不能当指针，也不能内联。

### 1.3 为什么 bug-172 的解法（`Optional<Any>` 装箱）不能直接套用

bug-172 处理的是 `aura_rt::reflect::Any`——它**能被 A4 装箱**（`Any::of_ptr` 等构造面齐备）。
接口视图**没有装箱构造面**：没有任何 `A4` 意义上的 TypeInfo，也没有「视图 → 堆对象」的转换器。

### 1.4 三个候选方案（**需业主裁定**）

| 方案 | 做法 | 优点 | 代价 |
| :-- | :-- | :-- | :-- |
| **L1-a 视图装箱容器**（推荐） | runtime 放**模板** `template<typename View> struct IfaceViewBox final : GcObject { View v; };`；**由 CodeGen 为每个接口生成** `IfaceViewBox<View>` 的 `desc`（`GcPtrLayout`：按视图真实指针字段注册偏移，`self` 在**最后**字段，`DeclGen.cpp:316`），thunk 两端装箱/拆箱 | 完整保真、语义干净、对方法数**封闭** | 模板与 desc 分家：runtime 只有模板，desc 必须跟着接口视图 struct 一起生成（CodeGen 已有 `isIfaceViewTypeName` 注册面可用作判据） |
| **L1-b `CallArg` 扩槽** | 把 `CallArg::v.buf[16]` 扩到 `[32]`，视图按 `Inline` 走 | 零装箱、零 alloc | ① **对方法数不封闭**——4 个纯虚方法 = 40B 就装不下，扩到 32 只覆盖 ≤3；② 改 `CallArg` 布局（当前 `sizeof` 已因 `ValueVariant` 是 24B）⇒ 所有 thunk/函数值/跨模块边界重编；③ `inlineAs` 的 `static_assert` 要跟着改 |
| **L1-c 拒绝：接口方法不能返回接口** | Sema 报错「interface method cannot return an interface view」 | 零风险、零成本 | **缩小语言能力**；`next() -> Node` 这类链表遍历是自然写法，砍掉很痛 |

**本鲸鱼娘倾向 L1-a**（`IfaceViewBox`），理由：L1-b 动的是全局 ABI，风险面远超收益；L1-c 砍能力。
但 L1-a 需要业主确认「**接口视图可以出现在运行期堆上**」这个语义是否被接受——
因为视图是「静态类型投影」，把它装箱成 GC 对象等于承认它有一等身份。

> **裁定点 ①**：L1 走 a / b / c 哪条？

### 1.5 L1-a 的施工方向

> **⚠️ 实施修正（2026-12-13，批 10 落地，commit `6f0d971`）——本节的「runtime 模板」最终没采用。**
>
> 实际做法：**runtime 零改动，CodeGen 直接为每个接口生成具体 struct** `<View>Box`
> （`struct NodeBox final : GcObject { Node v; static desc() {...} };`），
> 而非 `IfaceViewBox<View>` 模板 + CodeGen 特化 desc。
>
> **理由**：两者对 `GcObject` 语义完全等价，但具体 struct 少一层模板间接、少一个 runtime 头依赖，
> 且 desc 与视图 struct 在同一处生成（`genInterfaceDecl`，紧邻输出），不存在「模板在 runtime、
> desc 在 CodeGen」的分家感。命名用 `ifaceViewBoxName`（**第一个 `<` 之前插 `Box`**：
> `Node`→`NodeBox`、`Comparable<Pt*>`→`ComparableBox<Pt*>`）——**不能**简单 `cppTy + "Box"`
> （会产出 `Comparable<Point*>Box` 坏 C++）；生成侧用 `name + "Box"`，两处规则互逆并已互相注释。
>
> **代价**：内置接口（`aura_rt::Stringer` / `Comparable<T>` / `Iterator<T>` 的 runtime 手写视图）
> 没有 box ⇒ 过 thunk 仍坏 C++。批 10 用白名单**刻意排除**（否则生成不存在的类型），
> 该遗留已登记为 **bug-193**，批 11 用「runtime 手写三个 box + 判据放行」闭环。
> 若将来改回模板方案，bug-193 会自然消失——这是模板方案的唯一额外收益。

1. **`runtime/` 只放模板，不写特化**：
   ```cpp
   template <typename View> struct IfaceViewBox final : GcObject { View v; };
   ```
   ⚠️ **不能**在 runtime 写 `GcPtrLayout<IfaceViewBox<View>>` 的特化——`View` 是 CodeGen 为每个接口
   生成的用户 TU 类型，runtime **无法预知**。
2. **`desc` 由 CodeGen 生成**：在生成接口视图 struct 的地方（`DeclGen.cpp:300-316`）顺带输出
   `IfaceViewBox<View>` 的 `GcPtrLayout` / desc，按视图**真实指针字段**注册偏移
   ——`self` 是**最后**字段（`DeclGen.cpp:316`，字段名 `self`，`offsetof(View, self)` 可用），
   纯虚方法的 `Fn` 是函数指针（**不是 GC 指针，别注册**）。
3. **视图识别**：`erasedIsPtrCpp` 判定旁加「接口视图」分支，判据复用既有的
   `isIfaceViewTypeName`（`CodeGen.cpp:337`）+ `isImportedIfaceViewTypeName`，
   不要另造集合。
4. **验收**：`b171_iface_direct.aura`（本模块场景）输出 `11`；并按 §3 风险表补
   **1 方法 / 4 方法 / 空接口（只有 self）** 三种视图探针。

---

## 2. L2：多签名 `Callable` 不传 `calleeSig`

### 2.1 现象与根因

bug-172 的修复（批 5）给 `genErasedInvoke` 加了 `calleeSig` 参数，用于让**形参是 `Any`** 的实参
按**形参类型**打包（而不是实参自身类型），保证与适配端同源。

但调用点有 `origins.size() == 1` 的守卫：

```
src/CodeGen/ExprAccess.cpp:358    if (ctgt->origins.size() == 1) erasedSig = ctgt->origins[0].get();
src/CodeGen/ExprCall.cpp:301      if (erasedCalleeTy && erasedCalleeTy->origins.size() == 1)
src/CodeGen/StmtLet.cpp:677       if (dct->origins.size() == 1) sig = dct->origins[0].get();
src/CodeGen/StmtLet.cpp:1023      if (dct->origins.size() == 1) sig = dct->origins[0].get();
```

⇒ **多签名 `Callable`（联合了多个函数签名）不传 `calleeSig`**，实参退回按自身类型打包。
若某被调函数的形参是 `Any`，运行期会报 `callable expects (...Any...), got mismatched arguments`
（批 5 实测过这个错，是它对单签名场景修掉的）。

### 2.2 影响面

- **只在「多签名 `Callable` + 形参含 `Any`」这一交叉时暴露**；
- 无既有探针覆盖 ⇒ 当前是**潜在缺陷**，不是已复现缺陷。

### 2.3 修复方向

多签名时无法确定唯一 `calleeSig`。两条路：

| 方案 | 做法 |
| :-- | :-- |
| **L2-a 运行期按实际目标签名打包** | `genErasedInvoke` 在多签名时**生成运行期分支**：按 `sigId` 或目标函数指针切到对应形参表打包 |
| **L2-b 调用点诊断**（推荐） | 在**调用点**判断：实参匹配到哪个 origin，**仅当该 origin 的形参含 `Any` 且实参类型无法按该形参打包时**报 `ambiguous callable with 'Any' parameters; narrow the callable explicitly` |
| 不行：粗放诊断 | 「多签名且任一 origin 含 `Any`」就报 ⇒ **误伤**「多签名但实际调用的 origin 不含 `Any`」的合法场景 |

**本鲸鱼娘倾向 L2-b**：显式窄化本来就是设计推荐的做法（`READMEs/03-types.md:302`
「收窄赋值 = 编译期报错…不做动态降级」），而且 L2-a 的运行期分支成本高、覆盖率低。

> **裁定点 ②**：L2 走 a 还是 b？（本鲸鱼娘推荐 b）

### 2.4 验收

- 新探针：`let f: Callable = cond ? inc : inc2`（两个 origin，其中一个形参是 `Any`）⇒
  L2-b 期望编译期诊断；L2-a 期望运行期正确。
- 回归：单签名的 `ct172_any_param_callable` 仍输出 `5` / `hi`。

---

## 3. L3：方法位同层重声明未检查

### 3.1 现状

bug-182（批 5）给 `let`/`const`/`fun` 加了同层重名检查，但**方法位刻意跳过**：

> 批 5 遗留 4：「方法位重复声明未检查（符号按裸名登记、不同 receiver 同名合法，需按 `Receiver.method` 建键）」

即：`fun (self P) m()` 与 `fun (self Q) m()` **合法**（不同 receiver），但
**同一个 receiver 的两个 `m`**（真正重复）现在查不出来。

### 3.2 需要先验证的事实（施工前必做）

1. 方法符号现在确实按**裸名**登记在同一个 `Scope` 里吗？（读 `DeclChecker.cpp` 的方法注册路径）
2. 同一 receiver 重复方法，当前会怎样？（`aurac` 放行 + g++ `redefinition`？还是别处已有检查？）
3. 若按 `Receiver.method` 建键，`Scope::define` 的 `unordered_map<string, Symbol>` 结构是否够用
   （键可以是 `"P.m"`，但要确认没有别处依赖裸名 `m` 的 lookups）。

### 3.3 修复方向（独立登记表，**不动 `Scope` 键**）

- 在 `DeclChecker` 维护独立表 `recordMethodNames_[receiverCppName].insert(methodName)`，声明时查重；
- 重名诊断与 bug-182 同文案族：`duplicate method 'm' on type 'P'`；
- **必须保持**不同 receiver 同名合法；
- `Scope` 里的**裸名登记原样不动**（改键会波及裸名 lookup / 方法值 / 反射 / `recordMethods_`）。

> **裁定点 ③**：L3 做不做？（本鲸鱼娘倾向做——它是 bug-182 的对称缺口，
> 且「同 receiver 重复方法」同样会生成坏 C++。但若方法符号结构改动风险太大，也可以只登记不修。）

### 3.4 验收

```aura
type P = { x: int }
fun (self P) m() -> int { return 1 }
fun (self P) m() -> int { return 2 }      // ⇒ 期望报 duplicate method
type Q = { y: int }
fun (self Q) m() -> int { return 3 }      // ⇒ 仍合法
```

---

## 4. L4：容器矩阵三条待查 —— **已探明（2026-12-13 Lead 实测）**

| # | 待查项 | 探针 | 实测结果 |
| :-- | :-- | :-- | :-- |
| 4.1 | 元组 `(Any, int)`（由多值返回产生） | `ct_l4_1_tuple` | ❌ **新缺口**：`no match for 'operator=' (operand types are 'aura_rt::reflect::Any' and 'int')` —— 多值返回里 `Any` 元素**没装箱** |
| 4.2 | `Box<[Any]>`（泛型 record 字段是容器） | `ct_l4_2_generic_list_field` | ✅ `1`（泛型字段 × 容器组合已通） |
| 4.3 | `Array<Any>` 作**接口方法**参数 | `ct_l4_3_iface_any_param` | ✅ `2`（适配器单轨 + 容器装箱已配合） |

**⇒ L4 只留一条新缺陷**：元组多值返回的 `Any` 元素装箱缺失（与 bug-183 同族）。

**落点线索（2026-12-13 已摸到）**：多值返回的打包在 `src/CodeGen/StmtControl.cpp` 的 `return` 分支
（`gc_alloc<RecType>(&RecType::_desc)` 之后逐字段赋值，`:126-165`），每个字段走
`genRecordFieldValue(rs, *f.value, f.name, ...)`（`:139`）。元组的 `rs` 是 `isTuple=true` 的
`RecordSemType`，实测产物 `_raw->_0 = 5;` 说明这条路对 `Any` 字段**没装箱**。
⇒ 大概率要修 `genRecordFieldValue` 对 `AnySemType` 字段的处理，或补元组 `rs->fields` 的类型信息。
建议并入批 8，编号顺延（**别占用 bug-187/188**）。

### 4.4 L7（新发现 2026-12-13，批 7 施工中暴露）：泛型元数据的 `where` 约束**完全没校验**

```aura
interface Named { name() -> string }
#type Container<T> where { T impl Named } = { value: T }

#Container{ value = 5 }      // int 不实现 Named ⇒ 应该报错
// 实际：编译通过并输出 1   （探针 u_b4_constraint_probe）
```

**证据链**（批 7 子 Agent 取证，Lead 采信）：

- `src/Sema/Checker/MetaMountChecker.cpp:324` 注释自承：
  「泛型 T：本阶段不实例化 ⇒ 跳过（plan §4.7；审查 🔴-1 终审）」
- `MetaTypeInfo`（`MetaRegistry.h:26`）只有 `decl` / `modulePath` / `isPublic`，**没有任何 T 绑定**；
- `Evaluator::evalMetaConstruct`（`Evaluator.cpp:266`）只用 `typeName` 找 info，**从不实例化 T**。

⇒ **外审 B 的真实范围比报告大**：不只是「显式类型实参不支持」，而是
**泛型元数据的约束校验整个没实现**。

| 处置 | 内容 |
| :-- | :-- |
| 批 7 已做 | `<...>` 解析（语句位 `ExprParser.cpp:522` + 声明前缀位 `DeclParser.cpp:217`）+ 实参个数校验 ⇒ 语法缺口（`expected declaration (got "<")`）消失 |
| 登记 | **bug-190**（`generic metadata mount never checks T constraints`），排到后续 |
| 约束 | 做的时候**两条路径一起上**（显式 + 推断）。只给显式路径加会造出「`#Container<int>` 校验、`#Container{...}` 不校验」的不对称，比不做更糟 |

> 另记一处**落点坑**：模块级的 `#Container<int>{ value = 5 }` 走的是**语句位** `ExprParser.cpp:522`（`parseHashExpr`），
> **不是**声明前缀位 `DeclParser.cpp:212`。只改后者仍然报 `expected declaration (got "<")`。
> 批 7 子 Agent 先只改 DeclParser、编译验证后照样红，才定位到要两处都改。

### 4.5 顺带界定：缺陷 X 的范围（比预想窄）

| 形态 | 探针 | 结果 |
| :-- | :-- | :-- |
| `take2(inc)`（**实参位**传命名函数给 `fun() -> int` 形参） | `u_l6_fn_int` | ❌ `int (*)()` 转不了 `CallableObj<int32_t>*` |
| `let g: fun() -> int = inc`（**let 赋值位**） | `u_x_let_fun` | ✅ `41` |
| `let c: Callable = inc`（裸 `Callable`） | `ct_r_main` | ✅ `6` |

⇒ **X 只在「实参位 + 具体函数类型形参」这一格坏**，`let` 赋值位和裸 `Callable` 都正常。
修复面比预想小，落点在 `genCallExpr` 的实参装箱分支（不是整个 `genErasedInitValue`）。

---

## 5. L5 / L6：bug-173 的两条刻意不做（建议明确搁置）

### L5：方法位 `-> Any` 特化

`fun (self X) m() -> Any { return 5 }` 目前仍生成 `Any m()`。原因（bug-173 §7）：
方法符号表键与函数不同，**`genMethodDecl` 的签名段（`DeclFun.cpp:693-734`）/ 方法体发射 / 接口适配器**三处必须**同步**特化
（注：仓库里那些提到 `methodSignature` 的地方**都只是注释**，该函数并不存在——引它做落点是错的），
半同步会造出「定义 `int32_t m()`、调用点按 `Any` 定型」的坏 C++。

**建议**：暂搁置。若将来做，必须三处一起改 + 专门探针（含接口方法 `impl` 版本）。

### L6：闭包返回位 `fun() -> Any` —— **原措辞错误，已纠正**

> ⚠️ **v1 写「必须与 feature-06 一起评估」是错的**：
> `issues/features/feature-06-unified-callable-origins.md` 的 `status: [finished]`、
> `done_date: 2026-09-09`；`.trae/documents/项目状态.md:149` 亦写明
> 「feature-06（统一 Callable + origins）→ **done**（2026-09-09，A-D 四阶段闭环）」。
> **feature-06 早已完成**，不能拿它当搁置理由。业主 2026-12-13 指出此误。

**实测发现（2026-12-13）：L6 担心的风险已经发生在命名函数上，是 bug-173 的回归。**

#### 缺陷 Y：`A1` 返回位特化**缩窄函数类型**

```aura
fun f() -> Any { return 5 }        // bug-173 特化 ⇒ int32_t f()
let g: fun() -> Any = f            // 期望 CallableObj<Any>
// g++: cannot convert 'CallableObj<int32_t>*' to 'CallableObj<Any>*'
```

不特化时（分支返回类型不一致 ⇒ 退回动态 Any）`f` 才是真 `fun() -> Any`。
⇒ **`A1` 返回位特化与「函数作函数值」的交互没有解决**，且不只影响闭包。

候选修复：
- **(Y-a) 使用面分析**：仅当函数**从未被值化**时才特化（Sema 侧标记）；
- **(Y-b) 返回值协变**：`fun() -> Any` 接受 `fun() -> T`（`T` 是 `Any` 子类型），值化时生成装箱 thunk；
- **(Y-c) 回退 bug-173**：所有 `-> Any` 函数都返回 `Any`，放弃特化（损失 bug-173 的收益）。

本鲸鱼娘倾向 **Y-b**（保 bug-173 收益 + 语言上「返回更具体的类型可以替代更宽的类型」是标准协变规则），
但需要在 Sema 的 `isAssignable` 与 CodeGen 的值化 thunk 两侧配套。

#### 缺陷 X（独立，与 `Any` / bug-173 均无关）：命名函数作 `fun(...)` 实参 ⇒ 裸函数指针

```aura
fun inc() -> int { return 41 }
fun take2(g: fun() -> int) -> int { return g() + 1 }
take2(inc)
// g++: cannot convert 'int (*)()' to 'CallableObj<int32_t>*'
```

- **裸 `Callable`** 形参/变量是好的（`let c: Callable = inc` ⇒ `ct_r_main` 输出 6）；
- 缺口在「**具体函数类型** `fun(...)`」的**实参位**：没有走 `genFnRefCallableObjValue`。
- 这条与 bug-176（导入函数作 `Callable` 值）是**同一机制的两个入口**，建议并入 L2 或单列一条。

**建议**：Y 单列为缺陷（优先级高，它让「返回 `Any` 的函数」不能当 `fun() -> Any` 用）；
X 并入 L2 一起修（都是函数值化入口的事）。原「L6 搁置」的结论**作废**。

---

## 6. 批次划分（建议）

| 批次 | 内容 | 依赖 | 状态 |
| :-- | :-- | :-- | :-- |
| **批 6** | bug-183（容器装箱 6 条）+ bug-184（作用域栈） | — | ✅ 已提交 `b6ff073` / `da548e3`，复核全绿 |
| **批 7** | 外审 **B**（bug-185 泛型 `#type` 显式类型实参）+ 缺陷 **Y**（bug-186 `A1` 返回位特化后不能值化）+ 注释腐化 5 处 | — | ✅ 已提交 `297667f`，复核全绿 |
| **批 8** | 缺陷 **X**（bug-187 实参位命名函数）+ 元组 `Any` 元素（bug-188）+ **L2**（多签名诊断）+ **L3**（方法重声明） | L3 施工前需复核符号结构 | ✅ 已提交 `82c7c79`，复核全绿 |
| **批 9** | **K**（`Error.path`，bug-189）—— 外审最后一条；自定义字段拆出为 **bug-191**（feature 级） | 要动 `runtime/types.h` 的 `Error` 结构 | ✅ 已提交 `f4740b0` / `8185ec3`，复核全绿 |
| **批 10** | **L1**（bug-192 接口视图过 thunk） | — | ✅ 已提交 `6f0d971`；Lead 独立复核全绿（含跨模块补验 `114`） |
| **批 11** | 内置接口视图补 box（**bug-193**，批 10 §8 遗留 1） | — | ✅ 已提交 `0fbdb82`，Lead 独立复验全绿 |
| 作废 | 原「L5/L6 搁置」结论 | L6 已拆成 bug-186 并进批 7；L5 仍搁置 | — |

**顺序**：批 7 → 8 → 9 → 10 → 11。

> ⚠️ **关于「L1 必须排在 bug-171 S2 之后」这条审查意见——不成立**：
> bug-171 的适配器单轨**已落地并提交**（`8facf8f`），`DeclFun.cpp:815-903` 是单轨实现，
> 实测产物 `struct Node { ...; Node next() { return nextFn(self); } }` 正是单轨后形态。
> 所以 L1 **没有**「等 S2」这个前置；唯一要留意的是若将来再改视图/`self` 形态，`desc` 偏移要重验。

---

## 7. 裁定结果（业主已代裁，2026-12-13）

业主审查 `out.md` 已对 4 个裁定点作出裁决，本文据此更新：

| 编号 | 事项 | **裁定** |
| :-- | :-- | :-- |
| **①** | L1 接口视图过 erased thunk | **a（装箱）**，按修正路径：**runtime 只放模板**，`IfaceViewBox<View>` 的 `desc` **由 CodeGen 为每个接口生成**；b 因「对方法数不封闭 + 动全局 ABI」排除，c 因砍能力排除 |
| **②** | L2 多签名 `Callable` + `Any` 形参 | **b（编译期诊断）**，条件收窄为「**调用点**匹配到的 origin 形参含 `Any` 且无法按该形参打包」时才报 |
| **③** | L3 方法位同层重声明 | **做**，但用**独立登记表**（`recordMethodNames_`），**不改 `Scope` 键** |
| **④** | L5 / L6 | **搁置**，登记到 feature 待办 |

> **对审查意见的两处事实纠正**（本鲸鱼娘逐条核代码后确认）：
>
> 1. **「bug-171 单轨尚未实施」不成立**。`8facf8f` 已提交「impl 方法改适配器单轨」，
>    `DeclFun.cpp:815/871/903` 是单轨实现（`Adapter::methodImpl` 成员定义 + 帧槽绑显式参数），
>    实测产物里 `next()` 通过 `nextFn(self)` 转发，正是单轨后形态。
>    ⇒ 因此「L1 排在 171 S2 之后」这条顺序建议**没有适用前提**，已从 §6 移除。
>    （L1 的现象在单轨前后**都存在**，这一点审查意见本身是对的——视图 struct 是既有机制。）
> 2. **「3 个方法 = 32B」这不适用于本探针**。`apply(f: fun(U) -> U)` 是**自由裸泛型**，
>    按 `ifaceMethodHasFreeGeneric` **不生成 `applyFn` 字段**（`DeclGen.cpp:305-310`），
>    实测 `struct Node` 只有 `nextFn` / `valFn` / `self` = **24B**。
>    但「尺寸随纯虚方法数线性增长、固定扩槽不封闭」这个**结论仍然成立**（4 个纯虚方法 = 40B）。

---

## 8. 通用验收判据（批 8 适用）

1. `aura_tests` 全量：**如实报**（可能增删测例，不凑数）。
2. md5 基线 `python scripts/_tmp/lead_md5_verify.py` ⇒ `SUMMARY pass=22 fail=0`
   （该脚本**已实测可跑**：本鲸鱼娘在批 4/批 5 复核中用它跑出 `pass=22 fail=0`，路径有效）；
   若因 L1 改动而漂移，**逐条列出并说明原因**，由业主批准后重建基线。
3. `example/used/1..6` 全部 rc=0，5.aura 到 `=== K24`。
4. `example/test.aura` md5 = `5f1760a5a360f4139d176434775abddd`（禁改）。
5. 每条遗留都有对应探针，且**修前红、修后绿**的双向证据。

---

## 附录：本文引用的事实来源

| 事实 | 出处 | 验证方式 |
| :-- | :-- | :-- |
| 接口视图报 `static_cast Node → GcObject*` | `scripts/_tmp/t7/b171_iface_direct.aura` | 2026-12-13 Lead 实测 |
| `erasedIsPtrCpp` 兜底判据 | `src/CodeGen/ExprClosureArgs.cpp:33-37` | 读码 |
| `CallArg::Inline` 16 字节上限 | `runtime/builtin/callable.h:127-152`，`inlineAs` 有 `static_assert` | 读码 |
| 多签名守卫 4 处 | `ExprAccess.cpp:358`、`ExprCall.cpp:301`、`StmtLet.cpp:677,1023` | grep |
| 元组无字面量语法 | `READMEs/03-types.md:308-330` | 读文档 |
| `Box<Any>` 单值字段已工作 | `scripts/_ct2_probe/ct_x5_generic_field.aura` ⇒ `5` | 实测 |
| 方法位裸名登记 | 批 5 子 Agent 遗留 4（**待本人复核后再采信**） | 未独立验证 |
