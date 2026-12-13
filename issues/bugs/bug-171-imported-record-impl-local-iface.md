---
type: bug_report
module: src/CodeGen（impl 方法发射 + 适配器归属）
sub_module: 导入 record impl **本地**接口
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 外审报告 BUG-S（Lead 复核确认；触及架构级决定，业主 2026-12-13 定稿 `out.md`）
related_issues:
  - bug-170（同族）
  - bug-172（下游既有缺口，详见该笔记）
tags:
  - codegen
  - modules
  - interface
  - adapter
  - architecture
---

# [x] bug-171 —— 导入 record impl 本地接口：方法裸名 + 适配器归错模块

> **一句话摘要**：`fun (self Pt impl LocalShape) side()`（`Pt` 来自 import、`LocalShape` 本地）时
> ① 方法被发射成 `int32_t Pt::side()`——**给别的模块的 struct 加成员**（C++ 不可能）；
> ② 方法体内 `FrameSlot<Pt*> _this(...)` 的 `Pt` 也是裸名；
> ③ 适配器被归到 record 的模块（`aura_mod_ct_lib::PtLocalShape`），而那里根本没生成；
> ④ 方法值 thunk 里 `__c->cap_recv->side()` 依赖同一个成员。
>
> **最终方案（业主定稿 `out.md`）= 适配器单轨**：接口方法只住在适配器里
> （`Adapter::methodImpl`，header 声明 / cpp 定义），record 不再生成 impl 方法成员；
> 调用点靠编译期映射 `recordMethodIface_` 识别 ⇒ 直调 `methodImpl`（零分配）、
> 方法值转发 `methodImpl`、接口视图走 `methodFn`。**不用自由函数、不改 record 布局、不查运行期表。**

## 1. 调研与定性（2026-12-13）

- **发现**：外审 BUG-S；Lead 裁定「适配器应由 impl **声明**所在模块生成」。
- **首轮评估**（本批初版）：探针暴露 4 类损坏（简报只列 2 类），且 ① 在 C++ 里**无法**用成员函数实现
  ⇒ 判定「架构级」，停下报了两个方案（A 自由函数 / B Sema 拒绝）。
- **业主定稿**：选**第三条路**（`out.md`）——适配器单轨，既不用自由函数也不拒绝语法。

## 2. 根因分析（4 类损坏的发射点）

| # | 产物损坏 | 发射点 | 根因 |
| :-- | :--- | :--- | :--- |
| ① | `int32_t Pt::side() { … }` | `DeclFun.cpp` `genMethodDecl` | 无条件把 `receiverType` 当**本模块** struct 拼 `Rec::method` 成员定义 |
| ② | `FrameSlot<Pt*> _this(_rf_0, this)` | 同上（body 入口 self 根化） | `recvFullType` 恒为 Sema 源名，未过 `recordCppName` |
| ③ | `aura_mod_ct_lib::PtLocalShape` | `UnionBoxing.cpp:149` `genRecordToViewIIFE` | 适配器名按 **record 的模块** 算前缀；且生成守卫 `registeredTypes_.contains(rec)` 把「导入 record 的本地 impl」误跳过 |
| ④ | `__c->cap_recv->side()` | `ExprClosureArgs.cpp` 方法值 `__invoke` | 依赖 ① 的成员函数存在 |

## 3. 实施：S1 → S2

### S1（数据层 + 单源 helper；验收 = md5 **22/22 零漂移**）

| 文件 | 内容 |
| :--- | :--- |
| `CodeGen.h` | ① `recordMethodIface_`（`recordKey → method → iface`）；② `struct AdapterName {bare, ns, full()}` + `ifaceAdapterCppName()`；③ `adapterImplDeclared_`（S2 补的最终门槛） |
| `CodeGen.cpp` | `recordMethodIface_` 在 `interfaceImplementations_` **同一循环、同一 `m->receiverType` 键**登记；`ifaceAdapterCppName()` 实现 |
| `DeclGen.cpp` ×2 | `genIfaceAdapter` / `genIfaceAdapterFromSemType` 的 `adapterName` 改走 helper（纯重命名） |

### S2（单轨切换，**必须同批**）

| # | 文件:行 | 内容 |
| :-: | :--- | :--- |
| 1 | `DeclFun.cpp:724-730` | `recvFullType` 过 `recordCppName`（修 ②） |
| 2 | `DeclFun.cpp:795-855` | 单轨签名 `Ret Adapter::methodImpl(Rec* __owner, …)`；`Rec::method` 只在 else 分支 |
| 3 | `DeclFun.cpp:869-890` | body：`_this` 帧槽绑 `__owner`（**方法体其余零改动**：`self` 仍经 `mctx.methodThisHandle` → `_this.get()`）；单轨 `out` 强制 **cpp**（避免多 TU 重复定义） |
| 4 | `DeclGen.cpp` ×3（AST 版 / SemType 版 / **Iterator 特判**） | `methodFn` 从「内联 `owner->method()`」改为「`Impl` 声明 + 转发」；`owner` 字段/构造/`Impl` 形参过 `recordCppName`；前向声明只对本模块 record 发（`struct ns::Type;` 非法 C++） |
| 5 | `CodeGen.cpp:900` | 生成守卫：`registeredTypes_.contains(rec)` **或** `recordMethodIface_.contains(rec)`（修 ③ 的后半） |
| 6 | `UnionBoxing.cpp:149` | 归属判据（见 §4，修 ③ 的前半） |
| 7 | `ExprMethodCall.cpp` | 直调命中 ⇒ `Adapter::methodImpl(recv, args…)`（raw / gc 两条路径，修 ① 的消费面） |
| 8 | `ExprClosureArgs.cpp` | 方法值 `__invoke` ⇒ `Adapter::methodImpl(__c->cap_recv, …)`（修 ④） |

## 4. 归属判据（Lead 简报 §1.1；**两个维度**）

```cpp
// UnionBoxing.cpp  genRecordToViewIIFE
const bool localImpl = recordMethodIface_.contains(recBare)
                    || recordMethodIface_.contains(recName);
const std::string adNs = localImpl ? std::string() : importedRecordNs(recName);
const std::string adName = (adNs.empty() ? std::string() : (adNs + "::"))
                         + safeName(recBare) + ifaceBaseName;
```

- **归属** = 「本模块是否有该 record 的 impl **方法体**」⇒ 适配器归本模块（裸名）；
  否则维持 `importedRecordNs(recName)`（跨模块 impl，与改前逐字一致）。
- **名字** = 沿用剥前缀后的裸名拼接（`safeName(recBare) + ifaceBaseName`）。
- ⚠️ **两键都试是必需的**：`recordMethodIface_` 的键是 AST `m->receiverType`（`Pt` / `alias.Pt`），
  而 `recName` 是 Sema canonicalName（`alias::Pt`）。只查一种会漏 ⇒ 实测让 3 条既有 CodeGen 测试红
  （`aura_mod_modA::AShow` 丢前缀）。

## 5. 调用形态（Lead 简报 §1.2：**采纳** `methodImpl` 直调）

| 形态 | 生成 | 分配 |
| :--- | :--- | :--- |
| 直接调用 `p.side()` | `PtLocalShape::sideImpl(p)` | **零** |
| 方法值 `let f = p.side` | `__invoke` 里 `PtLocalShape::sideImpl(__c->cap_recv, a)` | **零** |
| 接口视图 `s.side()` | 视图 `{fn, self}` → `sideFn` → `sideImpl(owner)` | 适配器本来就存在 |

理由：`__c->cap_recv` 就是 owner，`methodFn` 内部也只是 `methodImpl(self->owner)` ⇒ 语义等价，
省掉每次调用一次 `gcConstruct`。**不改变 out.md 任何原则**（单轨、无自由函数、不改 record 布局）。
⚠️ 与 out.md §2 示例的差异 = 方法值也走 `methodImpl`（零分配），已在 §9 记明。

## 6. 实测复现矩阵

| 探针 | 修复前 | 修复后 | 状态 |
| :--- | :--- | :--- | :-: |
| `scripts/_ct2_probe/ct_s_main.aura` | 4 类 g++ 错（`'Pt' has not been declared` / `'aura_mod_ct_lib::PtLocalShape' has not been declared` / `'Pt' has no member named 'side'`） | **`9`** rc=0 | ✅ |
| `scripts/_ct2_probe/ct_p_main.aura`（170 镜像） | — | **`25`** rc=0 | ✅ 不回归 |
| `scripts/_ct2_probe/ct_j_main.aura`（168） | — | **`red`** rc=0 | ✅ 不回归 |
| `scripts/_tmp/t7/b171_iterator.aura`（本模块 record impl 内置 `Iterator<Point>`） | — | **`ok 0`** | ✅ 单轨覆盖 Iterator 特判 |
| `scripts/_tmp/t7/b171_iface_direct2.aura`（自由泛型 `fun(U)->U` + 视图调用 + 直调） | — | **`11`** | ✅ 自由泛型门槛正确 |

## 7. 回归

- `aura_tests`：**2086 / 2086 / 0**
- `used/1..6`：**6/6**
- `example/test.aura`：md5 `5f1760a5a360f4139d176434775abddd` 不变、`aurac=0`
- 产物 md5：重建后 **22/22**

### 7.1 基线重建记录（S2 的预期代价）

**唯一漂移产物对** = `p7_s4_w16` 的 `f21_p7_s4_w16_lib.aura.{h,cpp}`（含 `User impl Cmp` 的 impl 方法）：

| 行 | 旧形态 | 新形态 | 为什么变 |
| :--- | :--- | :--- | :--- |
| `.h` | `static int32_t cmpFn(GcObject* self, int32_t other) { return static_cast<UserCmp*>(self)->owner->cmp(other); }` | `:38 static int32_t cmpImpl(User* __owner, int32_t other);` + `:39-41 cmpFn(...) { return UserCmp::cmpImpl(static_cast<UserCmp*>(self)->owner, other); }` | 单轨：方法体搬进 `Impl`，`Fn` 只转发（out.md §4.1） |
| `.cpp:5` | `int32_t User::cmp(int32_t other) {` | `int32_t UserCmp::cmpImpl(User* __owner, int32_t other) {` | 不再给 record 加成员 |
| `.cpp:27` | `return __c->cap_recv->cmp(a0);` | `return UserCmp::cmpImpl(__c->cap_recv, a0);` | 方法值转发（§5） |

其余 20 个产物逐字不变。`scripts/_f15_md5/baseline.json` 只更新这 2 条 md5
（文本级替换，未重新序列化）；该文件在 `.gitignore` 的 `scripts/` 下，**不入库**。

## 8. 断言更新（经 Lead 授权）

`test/codegen/test_codegen_iface_view.cpp:85`（`CodeGen.ImplIteratorRecordElemNextCodegen`）：

```cpp
// 旧（单轨后过期）
EXPECT_CONTAINS(unit.impl, "aura_rt::Optional<Point*>* Point::next()");
// 新
EXPECT_CONTAINS(unit.impl, "aura_rt::Optional<Point*>* PointIterator::nextImpl(Point* __owner)");
```

**断言随单轨形态更新，类型串断言保留**：gap7 要锁的是「record 元素带 `*`」
（`aura_rt::Optional<Point*>*`，与声明侧 `mapType` 一致），只换承载者、不改类型串。
`:87` 的 `nextFn` 断言照旧（声明形态未变）。

## 9. 实施中踩的四个坑（全部实测暴露，均已修）

1. **`__owner` 与首参粘连** ⇒ `cmpImpl(Point* __ownerPoint* other_raw)`。
   171 探针的 `side()` **无参数**所以不暴露；是 `used/6` 的 `cmp(other: Point)` 抓到的
   （`expected ',' or '...' before '*' token`）。修法：单轨分支在 `appendParams` 前**补逗号**。
2. **adapter 会跳过含自由泛型的方法**（`apply(f: fun(U) -> U)`，视图里无法表达 `std::function<U(U)>`），
   而 `genMethodDecl` 没跳过 ⇒ 「有定义无声明」（`no declaration matches`）。
   修法：`adapterImplDeclared_` 作**最终门槛**——单轨 = `recordMethodIface_` 命中 **且**
   适配器确实声明过 `Impl`（时序允许：adapter 在第三遍 A 后、方法定义/调用点在第三遍 B）。
3. **`Iterator` 是特判分支**（不走 `iface.methods` 循环）⇒ 第一轮漏改，`nextImpl` 无声明。
   修法：Iterator 分支同款「`nextImpl` 声明 + `nextFn` 转发」。
4. **别名 import 的归属丢了原始形态** ⇒ 3 条既有 CodeGen 测试红。
   修法：归属查询用 `recBare` 与 `recName` **两键都试**（§4）。

## 10. 红线自查

- ✅ **不使用自由函数**（业主明令）/ 不拒绝语法 / 不改 record 布局与 `_desc`
- ✅ **方法体只有一份**（`methodImpl`）；`methodFn` 仅转发（grep：`DeclGen.cpp` 里 `owner->` 只剩 1 条注释）
- ✅ `recordMethods_` 未改（仍用于「有哪些方法名」与字段/方法同名判定）
- ✅ `recvFullType + "::"`（`Rec::method` 定义）**只剩 `DeclFun.cpp:839` 一处**，在非单轨 else 分支内
- ✅ 测试断言：**仅** Lead 授权的那 1 条（§8）；其余一行未动
- ✅ `baseline.json` 只改授权的那 2 条 md5
- ✅ `example/`、`problem.txt` 未碰

## 11. 遗留

1. **S3（跨模块调用本模块 impl）未做**：`ModuleExports` 需携带 `implMethods`（方法名），
   `collectImportedImpls` 一并写入 `recordMethodIface_`。
2. **S4（泛型接口的模板静态成员定义分离）未做**：当前「泛型 record impl 泛型接口」维持 Sema 现有约束
   （`decl.receiverTypeArgs.empty()` 是单轨前提）。
3. 单轨方法定义恒进 **cpp**（含 `retType == "auto"` / 方法模板参数的 impl 方法）⇒ 跨模块调用它们
   需 S3 补齐可见性；目前无此用例。
4. **下游既有缺口**：返回**接口视图**的 impl 方法（`next() -> Node`）在物化 thunk 里
   `CallArg::of(static_cast<GcObject*>(Node视图))` 坏 C++ —— 该路径本次未动过，已登记 **bug-172**。

---
**当前状态**：2026-12-13 已修复并验证（S1 + S2 完成；S3/S4 另立）
