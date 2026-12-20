---
type: bug_report
module: src/CodeGen/ExprClosureArgs.cpp（genCallableObjValueWrap / genErasedWrap kind3 的方法值转发）
sub_module: 跨模块 impl 方法作**方法值**（`let f = p.to_string`）仍生成 `cap_recv->to_string()`（成员只有声明）⇒ 链接 undefined
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-15
discovered_by: 批 G bug-210 修复时探针顺带发现（s6fix3-worker）
related_issues:
  - bug-210（跨模块 impl 方法**直调**链接失败 —— 本条是方法值形态的同类面；直调已修）
  - bug-171（适配器单轨）
  - bug-153（跨模块方法值判据）
tags:
  - codegen
  - cross-module
  - impl
  - method-value
  - link-error
---

# [x] bug-216 —— 跨模块 impl 方法作方法值仍链接失败（`let f = p.to_string`）

> **一句话摘要**：bug-210 修好了 `p.to_string()` 的**直接调用**（改发依赖模块适配器的
> `aura_mod_x::PtStringer::to_stringImpl(p)`），但**方法值**形态 `let f = p.to_string` 走另一条
> 闭包包装路径（`genCallableObjValueWrap` kind3）只查本模块 `recordMethodIface_` ⇒ 查不到
> ⇒ 生成 `__c->cap_recv->to_string()` ⇒ 链接失败 `undefined reference to aura_mod_x::Pt::to_string()`。

## 1. 现象（实测，2026-12-15，bug-210 修复后）

探针：`scripts/_tmp/b27/f210/f210lib.aura` + `f210m.aura`

```aura
// f210lib.aura
pub type Pair = { x: int }
pub fun (self Pair impl Stringer) to_string() -> string { return "Pair(" + str(self.x) + ")" }

// f210m.aura
import "f210lib.aura" as lib
fun main(io: Io) {
    let p: lib.Pair = { x = 4 }
    let f = p.to_string
    io.println("mv=" + f())
}
```

修后实测（aurac 编译链接）：
```
ld.exe: f210m.aura.cpp:20: undefined reference to `aura_mod_f210lib::Pair::to_string()'
```
生成码（`out_f210m/f210m.aura.cpp`）：
```cpp
struct __mv_1 final : aura_rt::CallableObj<aura_rt::GcString*> {
    lib::Pair* cap_recv;
    static aura_rt::GcString* __invoke(aura_rt::CallableObj<aura_rt::GcString*>* __self) {
        auto* __c = static_cast<__mv_1*>(__self);
        return __c->cap_recv->to_string();     // ← ← 成员只有声明（方法体在适配器）
    }
    ...
};
```

## 2. 根因

- `genCallableObjValueWrap`（`src/CodeGen/ExprClosureArgs.cpp:520-536`）kind3 的分派只查
  `recordMethodIface_`（**本模块** AST 收集的 impl 方法表）+ `adapterImplDeclared_`；
  bug-210 新增的跨模块表 `importedImplMethodIface_` / `importedImplAdapters_` 只在
  `ExprMethodCall.cpp` 的直调点被消费 ⇒ 方法值不命中 ⇒ 回退 `__c->cap_recv->member(...)`。
- `ErasedWrapSpec`（`src/CodeGen/CodeGen.h:1739`）只存 `recvCppType`（C++ 名，如 `lib::Pair*` /
  `aura_mod_x::Pair*`），**没存 Sema canonical key**（`lib::Pair` / `Pair`），而 `importedImplMethodIface_`
  的键就是 canonical key ⇒ 即便在 `genCallableObjValueWrap` 里补查也拿不到键。
- 同一条 kind3 还有第二个消费点 `genErasedWrap`（`ExprClosureArgs.cpp:317-332`，`Callable` 目标形态）：
  它连本模块 impl 的 `recordMethodIface_` 都没查、直接 `__c->cap_recv->member(...)`
  ⇒ 跨模块（乃至本地？待测）impl 方法作 `Callable` 值同样是同类面。

## 3. 影响范围

- 跨模块（别名 / 非别名 import）record 的 **impl 方法作方法值**（`let f = p.method`、
  `Callable` 目标等）；直调 `p.method()` 已由 bug-210 修复，`str(p)` 走另一路径不受影响。
- 方法值是普通方法值时（非 impl）走的是 record 成员调用，不受影响。

## 4. 修法方向（待裁 / 待排批）

- 给 `ErasedWrapSpec` 增补 `recvKey`（Sema canonicalName，如 `lib::Pair` / `Pair`），
  在构造 kind3 的两处（`ExprClosureArgs.cpp:897`、`:1032`）写入 `ro->canonicalName`；
  `CodeGen.cpp:1232` 的 materialize thunk 为本地方法（可留空）。
- `genCallableObjValueWrap` 的 kind3：本地查表 miss 后补查 `importedImplMethodIface_[recvKey][member]`
  （并过 `importedImplAdapters_` 门槛），`implTarget = importedImplAdapterCppName(recvKey, iface)
  + "::" + safeName(member) + "Impl"`（复用 bug-210 的 helper）。
- `genErasedWrap` 的 kind3：补与 `genCallableObjValueWrap` 同源的 adapter 分派（本地 + 跨模块），
  否则 `Callable` 目标形态仍错。
- 代价：中（改 `ErasedWrapSpec` + 三处构造点 + 两个 wrapper 发射点）；需补探针与 `CodeGen` 方法值既有测试不回归。

## 5. 回归验证清单（待修时补）

- [x] 主探针编译链接通过，输出 `mv=Pair(4)`（原 `b27` 探针已不存在，按 §1 重建于 `scripts/_tmp/b11_postg/bug216/`；2026-12-20 HEAD `12c1351` 复验）
- [x] 非别名形态（`import "f210lib.aura"` + `let f = p.to_string`）同样通过（`bug216_plain`，`mv=Pair(4)`）
- [x] 本地 impl 方法值（bug-171 既有路径）不回归（全量 `aura_tests` 2317/2317/0 + example 23 产物零漂移）
- [ ] `Callable` 目标形态（`let c: Callable = p.to_string`）仍失败（本地同形也失败）→ 独立登记 **bug-219**
- [x] `CodeGen` / `CodeGenCrossModule` 相关族不回归；全量 `aura_tests` 2317/2317/0（Lead 独立复跑）

## 6. 附加资源

- 探针：`scripts/_tmp/b27/f210/f210lib.aura`、`f210m.aura`（+ `out_f210m/f210m.aura.cpp:20` 生成码）
- 相关代码：`src/CodeGen/ExprClosureArgs.cpp`（`genCallableObjValueWrap:520-536`、`genErasedWrap:317-332`）、
  `src/CodeGen/CodeGen.h:1739`（`ErasedWrapSpec`）、`src/CodeGen/CodeGen.cpp`（`importedImplAdapterCppName`）
- bug-210 笔记：`issues/bugs/bug-210-cross-module-impl-method-direct-call-undefined.md` §8

---
**当前状态**：`2026-12-20` 已修（`fixed`；主现象随 feature-24 修复，见 §8 修复记录；`Callable` 目标形态残余另立 bug-219）

## 8. 修复记录（feature-24，复验 2026-12-20）

- **修复归属**：feature-24 跨模块 impl 方法值路径落地（批 5 `0ab5763`，plan §10.3 探针 2 / A2；`b5probe/p2` 当时已运行输出 `Pt(7)`）。之后 `CgModuleEnv`/`adapterRef` 等重构未破坏。
- **复验（HEAD `12c1351`，2026-12-20；`f24-b6-scout` 执行、Lead 独立重跑）**：
  - 别名：`scripts/_tmp/b11_postg/bug216/f210m.aura`（按 §1 原文重建）gen/build/run=0，输出 **`mv=Pair(4)`**；生成码 `aura_mod_f210lib::PairStringer::to_stringImpl(__c->cap_recv)`，无 `->to_string()`。
  - 非别名：`bug216_plain` 同样 `mv=Pair(4)`。
  - 本地 impl 方法值既有路径：全量 `aura_tests` 2317/2317/0（Lead 复跑）、example 23 产物零漂移。
- **残余**：§5 第 4 条 `let c: Callable = p.to_string` 仍生成坏 C++（本地同形也失败，属通用 `Callable` 目标方法值包装路径，非跨模块独有）→ 新登记 **bug-219**（`issues/bugs/bug-219-method-value-to-callable-bad-cpp.md`）。
- 证据：`scripts/f24_b11_postg_bugs_check.md`；探针 `scripts/_tmp/b11_postg/`；Lead 复跑 `scripts/_tmp/postg_lead/`。
