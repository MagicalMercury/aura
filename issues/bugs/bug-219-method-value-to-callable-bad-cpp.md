---
type: bug_report
module: src/CodeGen（方法值 → Callable 目标的擦除包装）
sub_module: `let c: Callable = p.to_string`（record 方法值作 `Callable` 目标）生成 `CallableErased* c_raw = p.get()->to_string;`（裸成员函数指针未包成 CallableObj/erased）⇒ g++ 转换失败；本地与跨模块同形
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-12-20
discovered_by: feature-24 批 11 后续 bug-216 复验（f24-b6-scout）；Lead 复核确认
related_issues:
  - bug-216（跨模块 impl 方法值链接失败；主现象已修，本条是其 §5 第 4 条残余的独立登记）
  - bug-130（return 位 / 部分 let 位 Callable 包装缺失，已修）
  - bug-176（导入函数赋给 Callable）
  - bug-153（跨模块方法值）
tags:
  - codegen
  - callable
  - method-value
  - bad-cpp
  - pending
---

# [ ] bug-219 —— `let c: Callable = p.to_string`（方法值 → Callable）生成裸成员函数引用 ⇒ 坏 C++

> **一句话摘要**：方法值作未标注 `let f = p.to_string` 可用（CallableObj 包装）；但目标类型是 `Callable` 时（`let c: Callable = p.to_string`）生成 `aura_rt::CallableErased* c_raw = p.get()->to_string;`——把成员函数指针直接初始化 `CallableErased*`，g++ 报 `cannot convert ... from type 'GcString* (Pair::)()' to type 'aura_rt::CallableErased*'`。**本地与跨模块同形**，非跨模块独有。

## 1. 现象（实测 2026-12-20，HEAD `12c1351`）

跨模块（别名；非别名同）探针（`scripts/_tmp/b11_postg/bug216_callable/f210lib.aura` + `f210m.aura`）：
```aura
// f210lib.aura
pub type Pair = { x: int }
pub fun (self Pair impl Stringer) to_string() -> string { return "Pair(" + str(self.x) + ")" }
// f210m.aura
import "f210lib.aura" as lib
fun main(io: Io) {
    let p: lib.Pair = { x = 4 }
    let c: Callable = p.to_string
    io.println("mv=" + c())
}
```
gen rc=0；build rc=1（`out/bug216_callable_run/f210m.aura.cpp:13`）：
```
error: cannot convert 'aura_mod_f210lib::Pair::to_string' from type 'aura_rt::GcString* (aura_mod_f210lib::Pair::)()' to type 'aura_rt::CallableErased*'
   13 | aura_rt::CallableErased* c_raw = p.get()->to_string;
```
本地同形（`scripts/_tmp/b11_postg/bug216_callable_local/main.aura`，单文件本地 `type Pair` + 本地 impl `Stringer`）：
```
error: cannot convert 'Pair::to_string' from type 'aura_rt::GcString* (Pair::)()' to type 'aura_rt::CallableErased*'
  110 | aura_rt::CallableErased* c_raw = p.get()->to_string;
```
对照：`let f = p.to_string; f()`（bug-216 主探针）已通过并输出 `mv=Pair(4)`（走 `PairStringer::to_stringImpl(__c->cap_recv)`）；`let c: Callable = <具名函数>` / `<返回具体签名函数值的调用>` 由 bug-130/176 已修；**record 方法值（MemberAccess）→ `Callable` 目标的包装路径缺失**。

## 2. 根因（方向，待修时调研）
- `let c: Callable = p.to_string`：Sema 侧目标 `Callable`（`CallableSemType`），CodeGen 初始化走 `genErasedInitValue`（`src/CodeGen/StmtLet.cpp`）的 Callable 分支；RHS 成员值访问落进通用 `genMemberAccess`（生成 `p.get()->to_string` 成员函数引用），没有走 `genCallableObjValueWrap`/`genFnRefCallableObjValue`/`genErasedWrap` 的「方法值 → CallableObj/erased 包装」路径。
- 待核对：`genErasedInitValue` 的 `CallableSemType` 分支为何未识别「record 方法值」形态（对比无标注 `let f = p.to_string` 推断为函数类型走包装路径、bug-130 form3「调用结果」分支、bug-176「具名函数」分支）；`ExprClosureArgs.cpp` 的 `genCallableObjValueWrap` kind3 / `genErasedWrap` 构造点；跨模块 impl 方法值在主探针已走 `PairStringer::to_stringImpl` 的正确转发（需在 Callable 目标分支同样生效）。

## 3. 影响范围
- record 方法值 / 跨模块 impl 方法值作 `Callable` 目标的所有位置（`let c: Callable = p.m`；参数位/列表位/return 位是否同路径待调研）。
- 未标注的方法值 `let f = p.m`（bug-153/bug-216 主路径）不受影响；`let c: Callable = <具名函数>` 不受影响。

## 4. 回归验证清单（待修时补）
- [ ] `scripts/_tmp/b11_postg/bug216_callable/f210m.aura`（别名）编译链接运行输出 `mv=Pair(4)`
- [ ] 非别名同形通过
- [ ] 本地同形 `scripts/_tmp/b11_postg/bug216_callable_local/main.aura` 通过
- [ ] `let f = p.to_string; f()`（bug-216 主路径）与 bug-153/171/210 既有测试不回归
- [ ] 全量 `aura_tests` + used（Lead 跑）

## 5. 附加资源
- 探针：`scripts/_tmp/b11_postg/bug216_callable/`、`scripts/_tmp/b11_postg/bug216_callable_local/`、`scripts/_tmp/b11_postg/bug216/`（主路径对照）
- 报告：`scripts/f24_b11_postg_bugs_check.md`「bug-216 附加」节
- 相关 bug 笔记：`issues/bugs/bug-216-cross-module-impl-method-value-link-error.md` §5 第 4 条、bug-130、bug-176

---
**当前状态**：`2026-12-20` 登记（pending_fix；Lead 已补充链路调研，已派 `f24-b7-impl` 与 bug-220 一起修）

## 6. 2026-12-20 链路调研补充（Lead 实测，HEAD `a1e10d4`；探针 `scripts/_tmp/lead_b219_220/b219/`）

同一根因的更多失败形态（当前均 build=1）：
- `let c: Callable = lib.inc`（别名模块函数）→ `lib->inc`；`= math.sqrt`（内置成员）→ `math->sqrt`；`= lib.Pair`（别名构造器值）→ `lib->Pair`。
- `fun make(p: Pair) -> Callable { return p.to_string }` / `return lib.inc` → 裸成员/`lib->inc`（`return inc` 正常）。
- `take(lib.inc)`（Callable 实参）→ `lib->inc`（`take(p.to_string)` 正常）；`c = lib.inc` → `lib->inc`（`c = p.to_string` 正常）。
- `[p.to_string]` / `[lib.inc]`（`[Callable]` 列表元素）→ 裸成员/`lib->inc`。
根因补充：`src/Sema/CanonicalPropagation.cpp:318-334` 目标 `CallableSemType` 时把 `MemberAccessExpr.inferredType` 覆盖成 `CallableSemType`（只豁免 Identifier/FunExpr，注释自称 MemberAccess 同族应保留）；`genErasedInitValue`（`ExprClosureArgs.cpp:912-1060`）的 `CallableSemType` 分支/`FuncSemType` 分支未覆盖别名命名空间成员/构造器/内置模块成员，fallback 到 `genExpr`；返回位（`StmtControl.cpp:252-258`）/实参位（`ExprCall.cpp:790-796`）门控在折叠后跳过包装。汇总见 `scripts/f24_b219_b220_investigation.md`。
