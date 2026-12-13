# bug-171 裁定材料：跨模块 impl 的**方法发射形态**

> 日期：2026-12-13
> 用途：供业主裁定「导入 record + 本地 interface 的 impl」是**实现**还是**拒绝**
> 现状：`issues/bugs/bug-171-imported-record-impl-local-iface.md`（`pending_fix / researching`）
> 现象：当前产**坏 C++**（编译不过），不是「行为错误」

---

## 0. 一句话

Aura 的方法在 C++ 里生成成**成员函数** `Rec::method()`。当 record 来自别的模块、而 impl 写在本模块时，
`Rec` 是别人的 `struct` —— C++ **不允许**在另一个 TU 给它加成员 ⇒ 必须改方法的**发射形态**（架构级），
或者**拒绝**这种 impl。

---

## 1. 现象：四类损坏（真实产物，当前 HEAD）

### 1.1 复现源

```aura
// ct_lib.aura
pub type Pt = { x: int }
```

```aura
// ct_s_main.aura
import "ct_lib.aura"

interface LocalShape {
    side() -> int
}

fun (self Pt impl LocalShape) side() -> int {   // ← record 导入、interface 本地
    return self.x
}

fun main(io: Io) {
    let p: Pt = { x = 9 }
    let s: LocalShape = p
    io.println(str(s.side()))
}
```

### 1.2 生成的 `ct_s_main.aura.cpp`（关键行）

```cpp
// ① 方法定义：给 aura_mod_ct_lib::Pt 加成员 —— 该 struct 在另一个 header 里
int32_t Pt::side() {
  aura_rt::RootFrame _rf_0;
  // ② self 根化：类型串也是裸名
  aura_rt::FrameSlot<Pt*> _this(_rf_0, this);
  return _this.get()->x;
}

// 局部变量声明（这条是对的，作为对照）
aura_mod_ct_lib::Pt* p_raw = aura_rt::gc_alloc<aura_mod_ct_lib::Pt>(&aura_mod_ct_lib::Pt::_desc);

// ③ 适配器名：前缀用了 **record 的模块**（aura_mod_ct_lib），但该模块对这次 impl 一无所知
auto* _ad = aura_rt::gcConstruct<aura_mod_ct_lib::PtLocalShape>(
                &aura_mod_ct_lib::PtLocalShape::desc(), _ar);
return aura_mod_ct_lib::PtLocalShape::view(_ad);

// ④ 方法值物化：成员调用
return __c->cap_recv->side();
```

### 1.3 g++ 报错（首条）

```
error: 'Pt' has not been declared
error: 'PtShape' / 'PtLocalShape' was not declared
```

### 1.4 四类损坏的归属

| # | 损坏 | 发射点 | 是否在简报里提过 |
| :-- | :-- | :-- | :-- |
| ① | `int32_t Pt::side()` | `DeclFun.cpp:787` `genMethodDecl` | 提过 |
| ② | `FrameSlot<Pt*>` | 同上（方法体 self 根化的类型串） | **未提**（子 Agent 新发现） |
| ③ | `aura_mod_ct_lib::PtLocalShape` | `UnionBoxing.cpp` `genRecordToViewIIFE`（按 record 的模块判前缀） | 提过 |
| ④ | `__c->cap_recv->side()` | 方法值物化 `__invoke` | **未提** |

> ①②③④ 必须**同时**改好，否则仍是坏 C++ —— 这是「架构级」的判据。

---

## 2. 对照：本模块 impl 时一切正常

同样的代码，若 `Pt` 与 `LocalShape` 与 impl 全在**同一模块**（或 record/interface 都在 lib）：

```cpp
// ct_p_main（本地 record Circ + 导入 interface Shape）—— 已由 bug-170 修好
struct CircShape final : aura_rt::GcObject {
  Circ* owner;
  explicit CircShape(Circ* o) : owner(o) {}
  static int32_t areaFn(aura_rt::GcObject* self) {
    return static_cast<CircShape*>(self)->owner->area();   // ← 转发到 record 的成员
  }
  static aura_mod_ct_lib::Shape view(CircShape* o) { return {&areaFn, o}; }
  static const aura_rt::TypeDescriptor& desc() { ... }
};
```

关键：适配器**转发到 `owner->method()`**。这个约定要求 record 上有该成员函数 —— 而 171 的场景里做不到。

---

## 3. 根因：三条发射路径各自的判据

### 3.1 方法定义（① ②）

`src/CodeGen/DeclFun.cpp:787`：

```cpp
std::string sig = sigRet + " " + recvFullType + "::" + methodCppName + "(";
```

- `recvFullType` 是本模块 record 的 C++ 名（`Pt`）。
- **无条件**加 `::` ⇒ 永远是成员函数定义。
- ② 的 `FrameSlot<Pt*>` 是同一函数里方法体生成时用的类型串（同样未加模块前缀）。

### 3.2 适配器名（③）

`src/CodeGen/UnionBoxing.cpp` 的 `genRecordToViewIIFE`：

- 适配器名 = `<Rec><Iface>`，前缀按「**record（或被 impl 的类型）的归属模块**」决定。
- 但 impl 声明在**本模块**，适配器也应该由**本模块**生成（`aura_mod_ct_s_main::PtLocalShape`）。
- 现在按 record 的模块算 ⇒ 指向 `aura_mod_ct_lib::PtLocalShape`，而 lib 根本没生成这个 struct。

### 3.3 方法值物化（④）

`__c->cap_recv->side()` —— 方法值（`let f = p.side` 之类）的 `__invoke` 里，接收者用成员调用形态。

---

## 4. C++ 层面的硬约束（决定方案空间）

| 事实 | 出处 | 后果 |
| :-- | :-- | :-- |
| 成员函数必须在 `struct` / `class` **定义内**声明 | C++ 语言规则 | 无法在 TU 外给已有 struct 加成员 |
| 导入 record 的产物是 `struct Pt : aura_rt::GcObject { int32_t x; ... };` | `ct_lib.aura.h:8` | 它**不是 final**，但…… |
| ……对象指针是 `Pt*`（GC 分配，`_desc` 固定） | `gc_alloc<aura_mod_ct_lib::Pt>` | 不能当作派生类指针用 ⇒ 派生 struct 无意义（见 §6.6） |
| 适配器是 `struct <Rec><Iface>`，转发 `owner->method()` | §2 的 `CircShape` | 适配器**依赖** record 上的成员 |

⇒ **只有两条出路**：改方法发射形态（自由函数），或拒绝这种 impl。

---

## 5. 设计依据查证（结论：**未承诺，也未禁止**）

| 来源 | 内容 | 对本问题的结论 |
| :-- | :-- | :-- |
| `READMEs/07-methods-interfaces.md` §7.1 / §7.4 | impl 语法 `fun (self Receiver impl Interface) method(...)`；**未提**接收者必须本模块声明 | 没承诺 |
| `READMEs/12-modules.md` | 模块与导入语义（含 §12「import 不透传」），**未提 impl** | 没承诺 |
| `READMEs/17-compile-time.md:503` | 「**跨模块 impl 关系已导出**（Phase 8）」——说的是 impl **可见性**（lib 内 record+iface 的 impl，导入方能看到） | **不是** 171 的场景 |
| `plan/done/question.txt`（权威原稿） | 全文无 orphan rule / 外部类型实现 的讨论 | 没承诺 |

**对比 BUG-K（`throw` 的 `path`）**：那条 `READMEs/10` §10.1 **明确列了 `path`** ⇒ 业主裁定「实现侧补齐」。
171 **没有任何承诺** ⇒ 性质不同：不是「欠债」，是「未设计的语法」。

---

## 6. 方案推导

### 6.1 方案 A1：双轨（只为「导入 record 的 impl 方法」发自由函数）

**思路**：方法发射形态按「接收者是否本模块声明」分两轨。

生成形态（示意）：

```cpp
namespace aura_mod_ct_s_main {

// 定义侧：自由函数，self 显式当第一个形参
int32_t PtLocalShape_side(aura_mod_ct_lib::Pt* self) {
  aura_rt::RootFrame _rf_0;
  aura_rt::FrameSlot<aura_mod_ct_lib::Pt*> _this(_rf_0, self);   // ② 一并带前缀
  return _this.get()->x;
}

// 适配器：转发到自由函数（不再是 owner->side()）
struct PtLocalShape final : aura_rt::GcObject {
  aura_mod_ct_lib::Pt* owner;
  static int32_t sideFn(aura_rt::GcObject* self) {
    return PtLocalShape_side(static_cast<PtLocalShape*>(self)->owner);   // ← 变化点
  }
  ...
};
}
```

**必须同步改的三处**（缺一即坏 C++）：

| 处 | 现状 | A1 后 |
| :-- | :-- | :-- |
| 方法定义 | `int32_t Pt::side()` | `int32_t PtLocalShape_side(Pt* self)` |
| 适配器 body | `owner->side()` | `PtLocalShape_side(owner)` |
| 方法值物化 | `__c->cap_recv->side()` | `PtLocalShape_side(__c->cap_recv)` |
| **直接调用** `p.side()` | `p.get()->side()` | `PtLocalShape_side(p.get())` ← 第四处，简报也漏了 |

**代价与风险**：

1. **新判据**：每个方法发射/调用点都要问「接收者是否本模块声明」。
   必须像 `recordCppName` 那样**单源化**（一个 helper），否则就是「同一语义写在四处」——本仓库已因这个
   模式吃过多次亏（bug-147/148/155/156/158 全是）。
2. **双轨本身是架构债**：同一个语言概念（方法）有两种 C++ 形态。以后任何读方法产物的逻辑
   （诊断、帧表、GC 扫描、clang-tidy、md5 基线）都要记得两条路。
3. **直接调用路径要新增分支**：`p.side()` 里 `p: Pt`（导入 record）⇒ 走自由函数；但
   `p.side()` 若 `p` 是本模块 record ⇒ 走成员。而 Aura 层**看不出来**（都是 `p.side()`）——
   判据在 codegen，靠 `SemType` 的 canonicalName 归属。
4. **工作量**：子 Agent 估 150-250 行（它没算「直接调用」这第四处，本鲸鱼娘估 **250-350 行**）。
5. **产物漂移**：MP 只在「导入 record 的 impl」场景变化 ⇒ 现有 md5 基线（22 个）**应该不动**
   （它们都不含这种 impl）—— 这点要实测确认。

### 6.2 方案 A2：全面自由函数（所有方法都改成自由函数）

**思路**：消灭双轨 —— 所有方法一律发 `Rec_method(Rec* self, ...)`。

**优点**：一个语义一个出口，彻底。

**代价**：
- **所有**产物变化 ⇒ md5 基线 22 个**全变**（需重建基线，且要解释每一处漂移）
- 方法调用、方法值、接口适配器、构造函数、帧表、GC 扫描、`MethodDecl` 的所有消费点全部改
- 工作量：**远超 171**，属独立 feature（保守估计 800+ 行 + 全量重新验证）

⇒ **不建议为了一个未承诺的语法做这个**。但它是「如果要做，最终该做的形态」。

### 6.3 方案 B：Sema 拒绝

**诊断**（建议文案）：

```
cannot implement a local interface for an imported type 'Pt';
declare the impl in the module that defines 'Pt'
```

**改动点**（一处）：

- 在 `declareDecl` 的 `MethodDecl` 分支（`DeclChecker.cpp`），对 `implInterface` 非空的方法检查
  `receiverType` 是否本模块声明的 record；若是导入 record ⇒ 报错。
- 判据与 `recordCppName` 的「本模块优先」同源（`registeredTypes_` 命中 = 本模块）。

**优点**：一处改动、零产物漂移、立即把「坏 C++」变成「清晰诊断」。
**代价**：取走一项能力（该能力从未被承诺）。

### 6.4 方案 C：B + 把 A 记为未来特性（推荐）

1. 立即做 B（拒绝 + 文档写明限制，`READMEs/07` §7.4 加一段）
2. 把「跨模块 impl」（含 171 与 A2 的全面自由函数改造）记进 `plan/` 作为**未来特性**
   —— 它应该作为「方法发射形态」的独立设计通盘考虑，而不是为一个场景开双轨

### 6.5 被否掉的方案 D：方法体内联进适配器

**思路**：不生成 `Pt::side()`，直接把方法体塞进适配器的 `sideFn`，用 `owner` 代替 `self`。

**为什么否掉**：
- 只解决**适配器路径**；`p.side()` 直接调用、方法值物化仍需要方法本体
- 方法体进 header 会膨胀（且适配器是 header 里生成的）
- 与方法默认参数、泛型、协程体等机制冲突的风险高

### 6.6 被否掉的方案 E：派生 struct

**思路**：生成 `struct Pt_impl : Pt { ... }`。

**为什么否掉**：对象是 `gc_alloc<aura_mod_ct_lib::Pt>` 分配的 `Pt*`，**不是** `Pt_impl*`；
不能 `static_cast<Pt_impl*>(p)`。除非把所有 `Pt*` 都改成指针别名/虚分派 —— 那是 A2 级别的改造。

---

## 7. 方案对比

| 维度 | A1 双轨 | A2 全面自由函数 | B 拒绝 | C（B + 记特性） |
| :-- | :-- | :-- | :-- | :-- |
| 改动点 | 4 处发射 + 1 个新判据单源 | 全部方法发射与消费点 | **1 处**（Sema） | 1 处 + 文档 + plan |
| 产物 md5 | 基线 22 个应不动（待实测） | **全变** | 不动 | 不动 |
| 工作量 | 250-350 行 | 800+ 行 | ~20 行 | ~30 行 |
| 架构后果 | **双轨债** | 单轨，干净 | 无 | 无 |
| 能力 | 保留 | 保留 | 取走 | 取走（记为未来特性） |
| 当前坏 C++ | 修好 | 修好 | 修好（变诊断） | 修好（变诊断） |
| 与项目原则 | ⚠️ 违反「一个语义一个出口」 | ✅ 符合 | ✅ 符合 | ✅ 符合 |

---

## 8. 推荐：**方案 C**

理由（按权重）：

1. **设计未承诺** —— 四个来源（READMEs 07/12/17、原稿 question.txt）都没说这种 impl 该支持。
   与 BUG-K 的关键区别：K 有 README 明文承诺，171 没有。
2. **A1 违反项目最核心的一条纪律**：这几轮修的 bug（147/148/155/156/158）全败在「同一语义多处抄写」。
   A1 恰好是在方法发射上再造第二条路。
3. **当前状态已经是最差**（坏 C++）。B 把它变成清晰诊断，是**纯改进**，没有能力损失
   （因为这项能力本来就没生效过 —— 用它的代码全都编译不过）。
4. **A2 才是「如果要做」的正确形态**，但它该作为独立特性设计（涉及全部产物与方法机制）。

> 一句话：**171 不该在 bug 修复批次里解决，它该在特性设计里被决定。**

---

## 9. 若选 C 的实施清单

1. `DeclChecker.cpp`：`MethodDecl` 分支加判据 —— `implInterface` 非空且 `receiverType` 是导入 record ⇒
   报 `cannot implement a local interface for an imported type '<T>'; declare the impl in the module that defines '<T>'`
2. `READMEs/07-methods-interfaces.md` §7.4：加一段说明该限制（与 bug-164 的字符串索引同样处理）
3. `plan/` 新增特性草案：`plan/feature-impl-emission-form.md`（方法发射形态：双轨 vs 全面自由函数），
   把 §6.1/§6.2 的推导搬过去作为设计输入
4. 单测：正向（导入 record impl **导入**接口仍可用）＋ 负向（本场景报上述诊断）
5. 回归：`aura_tests` / md5 22 / used 6

## 10. 若选 A1 的实施清单（备查）

1. 新增单源 helper：`methodCppOwnerKind(recvCanonicalName)` → {本模块, 导入}
2. `genMethodDecl`：按 kind 决定 `Rec::method` 还是 `RecIface_method(Rec* self, ...)`；② 的
   `FrameSlot` 类型串一并走 `recordCppName`
3. `genRecordToViewIIFE`：适配器前缀改按 **impl 声明模块**；adapter body 转发改自由函数
4. 方法值物化 `__invoke`：同上
5. **直接调用** `p.side()`（`ExprMethodCall` 的普通方法分支）：按 kind 分派
6. 单测 4 条（四个消费点各一）；回归 + 确认 md5 22/22 不动

---

## 11. 附：与本问题相关的历史

| bug | 什么关系 |
| :-- | :-- |
| bug-148 | 跨模块接口**身份**未按别名限定（Sema 层）——已修 |
| bug-170 | 本地 record impl **导入**接口的适配器未生成 —— 已修（171 的镜像） |
| bug-159 / 160 | 跨模块函数/方法的**接口形参装箱** —— 已修 |
| bug-147 / 155 / 156 / 158 | 跨模块符号的 C++ 名限定单源化 —— 已修 |

> 注：171 是这批跨模块问题里**唯一不是「漏加前缀」而是「形态选错」**的一条
> —— 别把它当成同一类 bug 来处理。

---

## 12. 需要业主拍板的两件事

1. **171 走 C（拒绝 + 记特性）还是 A1（双轨实现）？**
2. 若走 C：是否**同时**修订 `READMEs/07` 明写该限制（本鲸鱼娘建议写，否则下次外审还会报一遍）。
