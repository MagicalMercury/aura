---
type: bug_report
module: src/CodeGen（imp l 归属 + 方法发射）
sub_module: 导入 record impl **本地**接口
status:
  - pending_fix
  - researching
severity:
  - high
discover_date: 2026-12-13
discovered_by: 外审报告 BUG-S（Lead 复核确认；裁定可能触及架构级决定）
related_issues:
  - bug-170（同族，已修）
tags:
  - codegen
  - modules
  - interface
  - adapter
  - architecture
---

# [ ] bug-171 —— 导入 record impl 本地接口：方法裸名 + 适配器归错模块

> **一句话摘要**：`fun (self Pt impl LocalShape) side()`（`Pt` 来自 import、`LocalShape` 本地）时：
> ① 方法被发射成 `int32_t Pt::side()`——**给别的模块的 struct 加成员**（C++ 不可能）；
> ② 适配器被归到 record 的模块（`aura_mod_ct_lib::PtLocalShape`），而那里根本没生成；
> ③（探针额外暴露）方法体内 `FrameSlot<Pt*> _this(…)` 的 `Pt` 也是裸名；
> ④ thunk 里 `__c->cap_recv->side()` 依赖同一个方法名。

## 1. 调研背景与发现

- **发现时间**：2026-12-13（外审 BUG-S；Lead 裁定「适配器应由 impl **声明**所在模块生成」）。
- **触发场景**：`scripts/_ct2_probe/ct_s_main.aura`。
- **本批处置**：**按简报 §1 的 171 条款停下**（「若发现比预期更深、或影响
  `genIfaceAdapter` 的 `owner->method()` 调用约定，立刻停下回报剩余工作量与设计冲突」）。
  实际探针暴露的是 **4 类**损坏（简报只列 2 类），且修法必然触及方法**发射形态**，
  已超出「改归属规则」的范围。

## 2. 根因分析（已定位到行）

| # | 产物损坏 | 发射点 | 根因 |
| :-- | :--- | :--- | :--- |
| ① | `int32_t Pt::side() { … }` | `DeclGen.cpp` 的 `genMethodDecl`（方法定义） | 无条件把 `receiverType` 当**本模块** struct 拼 `Rec::method`，未判 receiver 是否为导入 record |
| ② | `FrameSlot<Pt*> _this(_rf_0, this)` | 同上（方法体入口的 self 根化） | `self` 的类型串同样走裸 `receiverType` |
| ③ | `aura_mod_ct_lib::PtLocalShape` | `UnionBoxing.cpp` 的 `genRecordToViewIIFE`（`:147-149` 用 `importedRecordNs` 给适配器加 ns） | 适配器名按**record 的模块**判定，而 impl 声明在**本模块**。bug-170 修完本地 record×导入接口后，这条反向组合仍走旧判据 |
| ④ | `__c->cap_recv->side()` | `ExprClosureArgs.cpp` 的方法值物化（`__invoke` 内 `receiver->method()`） | 依赖 ① 的成员函数存在 |

## 3. 为什么这是架构级（不能就地打补丁）

C++ 里**无法给另一个翻译单元的 struct 加成员**。要让 ① 合法，只能把 impl 方法发射成
**自由函数**（例如 `int32_t PtLocalShape_side(Pt* self)`）—— 而这会连锁影响三个发射点：

1. **方法定义**：`genMethodDecl` 对「receiver 是导入 record」的 impl 改发自由函数
   （方法体里的 `self.x` → `self->x`，`_this` 根化的类型名同时要修）；
2. **适配器 body**：`genIfaceAdapter`/`FromSemType` 的 `owner->method()` 调用约定改为
   `自由函数(owner)`（**这就是简报点名的 `owner->method()` 约定**）；
3. **方法值物化**：`genCallableObjValueWrap` 的 `__invoke` 里 `cap_recv->side()` 同样要改；
   且 `p.side`（方法值）的接收者类型是导入 record，需要与「本模块 record 方法值」区分。

另外需要一个**命名方案**（自由函数名要避开用户函数名冲突，且跨模块可见性要正确——
若 `Pt` 的模块也要能调用，则函数得导出；但 impl 只在本模块声明 ⇒ 只在本模块 impl 里可见即可，
可放匿名或模块 ns 内）。

## 4. 实测复现矩阵

| 探针 | 修复前 | 期望（修复后） | 状态 |
| :--- | :--- | :--- | :--- |
| `scripts/_ct2_probe/ct_s_main.aura` | g++ `'Pt' has not been declared`（`int32_t Pt::side()`）+ `'aura_mod_ct_lib::PtLocalShape' has not been declared` + `'struct aura_mod_ct_lib::Pt' has no member named 'side'` | 编过，输出 `9` | ❌ 未修 |

## 5. 建议的后续方案（供裁定）

**方案 A（自由函数，范围最小）**：只对「receiver 是导入 record 的 impl 方法」改发
`<Rec><Iface>_<method>(<Rec>* self, …)` 自由函数，适配器与 thunk 三处同步调用它。
改动点：`genMethodDecl` 分支 + `genIfaceAdapter*` 的 body 分支 + `genCallableObjValueWrap`
的 `__invoke` 分支。估计 ~150-250 行，风险中等（三处必须一致，否则仍是坏 C++）。

**方案 B（Sema 直接拒绝）**：若「给导入 record 实现接口」不是设计承诺的能力，可在 Sema 层
报「cannot implement a local interface for an imported type」——**最省**，但会**取走一项语言能力**，
需 Lead 先在设计记录里确认该能力是否被承诺（`READMEs/07-methods-interfaces.md` 未明说）。

**方案 C（把 impl 挪进 record 的模块）**：违反「impl 由声明处归属」的直觉，且跨模块写别的模块
产物，不建议。

## 6. 回归验证清单

- [ ] `ct_s_main` 输出 `9`
- [ ] 产物 md5 22/22
- [ ] `aura_tests` 2086+/0
- [ ] `used/1..6` 6/6
- [ ] `example/test.aura` md5 不变

## 7. 附加资源与产物

- 复现探针：`scripts/_ct2_probe/ct_s_main.aura` + `ct_lib.aura`
- 修复前产物：`scripts/_tmp/b2_s1/`（保留供修复后对比）

---
**当前状态**：2026-12-13 调研完成（**待裁定**：方案 A / B 需要设计侧确认）
