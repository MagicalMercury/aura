---
type: bug_report
module: src/Sema（接口身份比较）+ src/CodeGen（接口视图物化）
sub_module: 别名 `import "x.aura" as lib` 时 `lib.Shape` 与 `ImplRec::iface`（裸名 `Shape`）限定不对称 ⇒ 跨模块接口赋值永远 type mismatch；伴生 CodeGen 把接口当指针 + 适配器名缺命名空间
status:
  - fixed
severity:
  - high
discover_date: 2026-12-12
related_issues:
  - bug-147（同一缺陷族：跨模块符号的归属信息在生成阶段丢失/不对称）
  - bug-149（同族遗留：别名 import 的**函数值**在 Sema 推断失败 —— 未修）
tags:
  - sema
  - codegen
  - cross-module
  - interface
  - import
  - type-identity
---

# [x] bug-148 —— 跨模块接口的**身份**未按模块别名限定，别名形态从未工作过

> **一句话摘要**：`import "lib.aura" as lib` 之后写 `let s: lib.Shape = p`（p 是 `lib.Pt`，且 lib 里有
> `pub fun (self Pt impl Shape) area()`），Sema 报
> `type mismatch: cannot assign '{ x: int }' to 'interface lib.Shape'` ——
> 但同一份代码在 lib **自己**模块内是合法的。根因是接口身份比较的两边限定不对称：
> 一边 `lib.Shape`（限定），一边 `Shape`（`ImplRec::iface` 恒为声明侧裸名）。

## 1. 调研背景与发现

- **发现时间**：2026-12-12（跨模块缺陷族 145/146/147 收尾批次，批 Y）
- **触发场景**：别名 import + 接口类型标注 + record 赋给接口（`let s: lib.Shape = p`）
- **关键对照**：同一逻辑写在 lib 模块**内部**（`fun mk_shape(p: Pt) -> Shape { return p }`）完全正常；
  一旦跨模块（哪怕只是 `lib.` 前缀）就在 Sema 被拒 ⇒ **别名形态的跨模块接口从未工作过**。

## 2. 根因分析

### 2.1 三层结构（实测分层，Lead 裁定「三层全做」）

| 层 | 根因 | 症状 |
| :--- | :--- | :--- |
| **L1 名字不可见** | `SemAnalyzer::extractExports` 的 switch 只有 `TypeAlias` / `Function` + `default: break` ⇒ `SymKind::Interface` 从不进 `ModuleExports::types`；`importExports` 也只按 `TypeAlias + sym.type` 导入 | 非别名：`error: undefined type 'Shape'`；别名：`undefined type` / 符号种类不对 |
| **L2 接口身份限定不对称（本条的主角）** | 别名 import 的接口在 Sema 里是 `alias.Name`（`importExports` 注册 `sym.name`，`resolveNamedType` 的 Interface 分支把它原样写进 `InterfaceSemType::name`）；而 `ImplRec::iface` 恒为**声明侧裸名**（`ImplRec.h:15` 契约：「裸名，如 Iterator」，`DeclChecker.cpp` 收集 impl 时直接取 `m->implInterface` 原文）。`Assignability.cpp:327` 的 `hasIface(rec->canonicalName, iface->name)` 于是拿 `lib.Shape` 比 `Shape` ⇒ **永远不等** | 别名形态 `type mismatch: cannot assign '{ x: int }' to 'interface lib.Shape'` |
| **L3 record→接口视图物化缺失** | 即便 Sema 放行，CodeGen 也不知道跨模块接口是**值视图**（`mapType` 给所有跨模块类型补 `*`），更不知道 record→view 适配器（`struct PtShape final : GcObject`）住在依赖模块命名空间里 | g++ `cannot convert 'aura_mod_lib::Pt*' to 'aura_mod_lib::Shape*'`（进而 `Shape s = p.get(); s->area()` 坏 C++） |

### 2.2 为什么「限定」必须**精确**而不是「剥前缀比裸名」

最省事的修法是「把两边名字都剥掉 `.` 前缀再比」，但那会让**本地 `Shape`** 与 **`lib.Shape`** 被视为同一接口
⇒ 本地视图赋给 `lib.Shape` 形参在 Sema 放行、由 g++ 报坏 C++（**从明确诊断退化为坏 C++**，比原缺陷更糟）。
本批因此采取「**在信息源处对齐限定**」：

- `qualifyRecordTypes` 给导入符号里的 `InterfaceSemType::name` 加模块限定（`Shape` → `lib.Shape`），
  于是合法路径两边都是 `lib.Shape`（相等 ✅），而本地/导入同名接口正确不等（拒绝 ✅）。
- `hasIface` 只做「**跨模块借来的 impl**」方向的归一化（`ImplRec::iface` 裸名 vs 查询名带 `.`），
  不把两个模块的同名接口混为一谈（单测 `LocalIfaceNotConfusedWithImportedIface` 锁住这一点）。

## 3. 影响范围

- **受影响**：
  - 别名 import 的**接口类型标注**（`let s: lib.Shape = …`）—— Sema 就失败，从未可用；
  - 别名 import 的**接口视图物化**（record → 接口）—— L3；
  - **跨模块函数返回接口视图**再赋给标注（`let s: lib.Shape = lib.mk_shape(p)`）—— L2 的另一面
    （返回类型里的接口名也是裸名）。
- **不受影响**：本模块内接口（`example/used/6.aura` 等）；非别名 import（由 L1+L3 一并修通，见 §6）；
  内置接口（Stringer / Comparable / Iterator，走 `aura_rt::` 形态）。

## 4. 实测复现矩阵（修复前的形态）

| 探针 | 形态 | 修复前 | 修复后 |
| :--- | :--- | :--- | :--- |
| `mlegacy_lib.aura` + `mlegacy_main.aura` | 非别名 + `let s: Shape = p` | `error: undefined type 'Shape'`（L1） | `iface=7` ✅ |
| `mlegacy_b_main.aura` | 别名 + `let s: lib.Shape = p` | `type mismatch: cannot assign '{ x: int }' to 'interface lib.Shape'`（L2） | `iface=7` ✅ |
| `mlegacy_inlib_lib.aura` + `mlegacy_inlib_main.aura` | 别名 + 跨模块返回接口（`lib.mk_shape(p)`） | `cannot assign 'interface Shape' to 'interface lib.Shape'` | `inlib=5` ✅ |
| （L3 单独暴露态）| 只做 L1、未做 L3 | g++ `cannot convert 'Pt*' to 'Shape*'` | — |

> ⚠️ **L1 与 L3 强耦合**：一旦 L1 让名字可见，Sema 就放行，CodeGen 立即坏 C++。
> 因此本批的实际推进顺序是 **L1 → L3 → L2**（而不是 L1 → L2 → L3）：
> L1+L3 后非别名先通、别名仍报明确 `type mismatch`；L2 后再把别名形态打通。
> 每一步都实测了「没有场景从明确诊断退化为 g++ 坏 C++」。

## 5. 修复方案（已实施）

| 文件 | 改动 |
| :--- | :--- |
| `src/Sema/SemAnalyzer.cpp` | ① `extractExports` 加 `case SymKind::Interface`（接口符号 `type` 恒空 ⇒ 现造 `InterfaceSemType`，方法签名 `cloneMethodSig` 深拷贝，避免与符号表共享 `unique_ptr` 成员 ⇒ double free）；② `importExports` 按 `kind = Interface` + `interfaceMethods` 导入（**不是** `TypeAlias`，否则 Sema 里大量 `sym->kind == SymKind::Interface` 判据静默 miss）；③ `qualifyRecordTypes` 给导入的 `InterfaceSemType::name` 加模块限定（递归 typeArgs / methods）；④ impl 段登记 `importedImplKeys_` |
| `src/Sema/SemAnalyzer.h` | `hasIface` **模块段对齐**（先比 record 与接口的模块段，一致才比裸名；内置接口豁免 —— 见 §9 补丁）+ `importedImplKeys_` 成员 |
| `src/Sema/Checker/DeclChecker.cpp` | `verifyImplCompleteness` 的「键含 `::`」启发式替换成查 `importedImplKeys_`（对非别名 import 的裸 qkey 也生效） |
| `src/CodeGen/CodeGen.cpp` | `importedTypeCppName`：接口与 enum 同款 **value-like，不补 `*`**；新增 `importedRecordNs`（Sema 限定名 → 依赖模块 C++ 命名空间）；新增 `isImportedIfaceViewTypeName`（`aura_mod_x::Iface` 与 `alias::Iface` 两种形态）；新增 `isImportedIfaceTypeName`（查导出表种类） |
| `src/CodeGen/TypeMap.cpp` | `isIfaceViewTypeName` 接跨模块接口视图判定；`mapType` 的 namespacePrefix 分支对导入接口不补 `*`；`mapSemType` 把 `lib.Shape` 映射成 `lib::Shape`（产物顶部已有 `namespace lib = aura_mod_x;`） |
| `src/CodeGen/UnionBoxing.cpp` | `genRecordToViewIIFE`：record 与适配器名都带依赖模块命名空间前缀（`gcConstruct<aura_mod_x::PtShape>` + `::view`），接口基名剥 `::` 前缀 |

## 6. 回归验证清单

- [x] `mlegacy_main`（非别名）⇒ `fnvalue=6` / **`iface=7`**
- [x] `mlegacy_b_main`（别名）⇒ **`iface=7`**
- [x] `mlegacy_inlib_main`（跨模块返回接口）⇒ **`inlib=5`**
- [x] **145 适配器窄门未破**：`m3` ⇒ `str(p)=Pt(7)` / `direct=Pt(7)` / `iface=Pt(7)`；`m4e`/`m4f` ⇒ `v=7`；`m5`/`m5c`；`m6b` ⇒ `a<b=true` / `b>a=true` / `a==a=true`
- [x] 已绿对照不变：`mgen_main`（泛型 `field=7`/`unbox=7`）、`mconst_main`（`K=42`/`twice=6`）、`m5b`/`m5c`
- [x] 批 X 函数值：`mfnv_main` ⇒ `fnvalue=6`/`typed=8`；`mfnv_d_local` ⇒ `local=101`/`local_typed=102`；`mfnv_c_shadow` ⇒ `shadow=5`/`shadow2=6`
- [x] 四格矩阵（§9.4 逐格实测）：本模块 rec→本模块 iface 通过 / 本模块 rec→导入 iface 拒绝 /
      导入 rec→本模块 iface 拒绝 / 导入 rec→导入 iface 通过
- [x] 单测：`aura_tests` **2037/2037/0**（新增 `NonAliasedImportInterfaceView` / `AliasedImportInterfaceView` /
      `LocalIfaceNotConfusedWithImportedIface` / `LocalRecordNotConfusedWithImportedInterface` /
      `ImportedRecordNotConfusedWithLocalInterface` / `LocalRecordToLocalInterfaceUnaffected`）
- [x] 产物 md5 基线 **22/22**；`used/1..6` **6/6**；`example/test.aura` md5 不变

## 7. 附加资源与产物

- **复现/对照探针**：`scripts/_bug14x_probe/`
  （`mlegacy_lib.aura` / `mlegacy_main.aura` / `mlegacy_b_main.aura` / `mlegacy_inlib_lib.aura` / `mlegacy_inlib_main.aura`）
- **产物证据（修复后）**：
  - 非别名：`aura_mod_mlegacy_lib::Shape s_raw = [&]() -> auto { … gcConstruct<aura_mod_mlegacy_lib::PtShape>(…) … return aura_mod_mlegacy_lib::PtShape::view(_ad); }()` + `ViewRoot<aura_mod_mlegacy_lib::Shape>`
  - 别名：`lib::Shape s_raw = …`（适配器仍在 `aura_mod_mlegacy_lib::`，二者经 `namespace lib = …` 同一类型）
- **上一轮回滚的尝试存档**：`scripts/_bug14x_probe/legacy_attempt/legacy_fix_attempt.diff`（只有 L1 + 连带修，缺 L2/L3 —— 本批在其基础上补齐）

## 8. 修复记录（2026-12-12，批 Y）

- 修复层次：**L1 + L2 + L3 三层全做**（Lead 裁定：L2 不做则别名形态永远不可用，这项不算做完）。
- 推进顺序调整为 **L1 → L3 → L2**（原因见 §4 末尾的强耦合说明），每层后实测诊断形态：
  1. L1 后：非别名从 `undefined type 'Shape'` → **Sema 通过 + CodeGen 坏 C++**（过渡态，已如实上报）；
     别名仍报明确 `type mismatch`。
  2. L3 后：非别名 **`iface=7`**；别名仍明确 `type mismatch`。
  3. L2 后：别名 **`iface=7`**；本地/导入同名接口仍正确拒绝（负例单测）。
- 连带修 `importedImplKeys_` **保留**（Lead 明确要求）：接口可见后若不标记「借来的 impl」，
  非别名 import 的裸 qkey 会在导入方被重验并误报「未实现 required method」。
- **未修同族缺陷**：别名 import 的**函数值**在 Sema 推断失败（`cannot infer element type from initializer`）
  ⇒ 单独立 **bug-149**（与 147 命名空间问题、148 接口身份问题都不同族，是 `let` 推断走了 list 兜底）。

---
**当前状态**：`2026-12-12` 已修复（三层全做，含连带修 `importedImplKeys_` 与「键含 `::`」启发式替换；
L2 另经 Lead 复审追加一轮放行漏洞补丁，见 §9）

## 9. 复审打回补丁：`hasIface` 无条件剥前缀的**放行漏洞**（2026-12-12）

### 9.1 漏洞（Lead 独立验证抓到，已复现）

Lead 新写探针 `scripts/_bug14x_probe/mconfuse_lib.aura` + `mconfuse_main.aura`：

```aura
// mconfuse_main.aura：本地 record 只实现【本地】同名接口，却赋给【导入】的 a.Shape
import "mconfuse_lib.aura" as a
interface Shape { area() -> int }
type LPt = { x: int }
fun (self LPt impl Shape) area() -> int { return self.x }
fun main(io: Io) {
    let q: LPt = { x = 7 }
    let s: a.Shape = q            // ← 只实现了本地 Shape
    io.println(str(s.area()))
}
```

**修复前（本批 L2 第一版）实测**：

```
Sema: 放行（无 type mismatch）
CodeGen: a::Shape s_raw = [&]() -> auto { … 包的是本地 Shape 视图 … }
g++: error: conversion from 'aura_mod_mconfuse_main::Shape' to non-scalar type
             'aura_mod_mconfuse_lib::Shape' requested
```

⇒ **从明确诊断退化成 g++ 坏 C++**，正好踩在本批自己定的红线上（修 L2 之前这里报的是明确 `type mismatch`）。

### 9.2 根因（我第一版的论证确实错了）

第一版 `hasIface` 的实现是「**无条件**剥掉 `iface` 的 `.` 前缀再比裸名」：

```cpp
std::string_view bare = iface;
if (const auto dot = bare.rfind('.'); dot != std::string_view::npos) bare = bare.substr(dot + 1);
for (const ImplRec& r : it->second) if (r.iface == bare) return true;
```

于是 `hasIface("LPt", "a.Shape")` 剥成 `Shape`，与本模块 `LPt` 的 `ImplRec.iface == "Shape"` **撞车**
⇒ 误判「LPt 已实现 a.Shape」⇒ 放行。
我在回报里写的「归一化只作用于导入 impl 的裸 `ImplRec::iface` 这一个方向」**与代码不符** —— 代码两个方向都剥了。

**为什么第一版负例单测没抓到**：`LocalIfaceNotConfusedWithImportedIface` 走的是
`let s: a.Shape = mk()`，那是 **接口视图 → 接口**（`Assignability.cpp:313`，比两个 `InterfaceSemType::name`），
而本漏洞走 **record → 接口**（`Assignability.cpp:327` 的 `hasIface`）—— **两条不同路径**。

### 9.3 修复：模块段对齐 + 内置接口豁免

```cpp
std::string_view recMod;                       // recKey "a::Pt" → "a"；"LPt" → 空
if (const auto p = recKey.find("::"); p != std::string::npos)
    recMod = std::string_view(recKey).substr(0, p);
std::string_view ifaceMod;                     // iface "a.Shape" → "a"；"Shape" → 空
if (const auto d = iface.rfind('.'); d != std::string_view::npos)
    ifaceMod = iface.substr(0, d);
bool moduleScoped = !ifaceMod.empty();
if (ifaceMod.empty()) {                        // 裸名两类必须区别对待
    bool builtinIface = false;                 // ① 内置接口（Stringer/Comparable/Iterator…）
    for (const auto& bi : BuiltinRegistry::get().auraiInterfaces())
        if (bi->name == iface) { builtinIface = true; break; }
    const Symbol* s = builtinIface ? nullptr : symtab_.lookupGlobal(std::string(iface));
    moduleScoped = s && s->kind == SymKind::Interface && !s->isImported;   // ② 本模块接口
}
if (moduleScoped && recMod != ifaceMod) return false;
const std::string_view bare = ifaceMod.empty() ? iface : iface.substr(ifaceMod.size() + 1);
for (const ImplRec& r : it->second) if (r.iface == bare) return true;
```

> ⚠️ **内置接口豁免不是可选优化，是必须的**：第一版对齐（只按 `lookupGlobal` 判 moduleScoped）
> 上线后 **`m3`（跨模块 `impl Stringer`）与 `m6b`（跨模块 `impl Comparable`）立刻 COMPILE-FAIL**
> —— `error: 'str' expects a scalar, 'string', or a type implementing 'Stringer' (got '{ x: int }')`。
> 原因：Stringer/Comparable 的 aurai 声明**也在符号表里**（是 Interface 符号），单按符号表判会让
> 「导入 record 的 `a::Pt` vs 裸名 `Stringer`」因模块段不等被拒 ⇒ 打破 bug-145。
> 内置接口**永远无模块归属**，必须先按 `BuiltinRegistry` 排除。

### 9.4 四格矩阵（逐格实测）

| record \ 接口 | 本模块 `Shape` | 导入 `a.Shape` |
| :--- | :--- | :--- |
| **本模块 `LPt`** | ✅ 通过 —— `mlocalview_main` ⇒ `local=7` | ❌ 拒绝 —— `mconfuse_main` ⇒ `type mismatch: cannot assign '{ x: int }' to 'interface a.Shape'` |
| **导入 `a::Pt`** | ❌ 拒绝 —— `mconfuse3_main` ⇒ `type mismatch: cannot assign '{ x: int }' to 'interface Shape'` | ✅ 通过 —— `mlegacy_b_main` ⇒ `iface=7` |

### 9.5 单测（`test/codegen/test_codegen_cross_module_family.cpp`）

| 编号 | 用例 | 覆盖 |
| :--- | :--- | :--- |
| ⑪（既有） | `LocalIfaceNotConfusedWithImportedIface` | **接口视图 → 接口**路径（保留） |
| ⑫（新） | `LocalRecordNotConfusedWithImportedInterface` | **record → 接口**：本地 rec 赋导入 iface ⇒ `hasErrors()` + 消息含 `type mismatch` |
| ⑬（新） | `ImportedRecordNotConfusedWithLocalInterface` | 反向：导入 rec 赋本模块 iface ⇒ 同样拒绝 |
| ⑭（新） | `LocalRecordToLocalInterfaceUnaffected` | 矩阵第 1 格正例（主路径不许动）：产物仍是 `LPtShape::view(` |

### 9.6 回归（补丁后全量）

- `aura_tests` **2037 / 2037 / 0**（2034 + 3 新用例）
- `used/1..6` **6/6**；产物 md5 基线 **22/22**
- 145 全套（内置接口豁免的直接受害者，逐字复核）：
  `m3` ⇒ `str(p)=Pt(7)` / `direct=Pt(7)` / `iface=Pt(7)`；`m4e`/`m4f` ⇒ `v=7`；`m5` ⇒ `x=6`；
  `m5b` ⇒ `x=6`；`m5c` ⇒ `v=7`；`m6b` ⇒ `a<b=true` / `b>a=true` / `a==a=true`
- 已绿对照：`mgen_main` ⇒ `field=7`/`unbox=7`；`mconst_main` ⇒ `K=42`/`twice=6`
- 三正例：`mlegacy_main` ⇒ `iface=7`；`mlegacy_b_main` ⇒ `iface=7`；`mlegacy_inlib_main` ⇒ `inlib=5`
- ⚠️ 差分 harness（`scripts/f15_diff_baseline.ps1`）**已按主人裁定删除**（`-Group` 退化为纯标签、
  cpp 比较恒 `identical=0`、行为网已由 `aura_tests` + md5 22/22 + `used/1-6` 覆盖）⇒ 本条回归判据不再包含它。
