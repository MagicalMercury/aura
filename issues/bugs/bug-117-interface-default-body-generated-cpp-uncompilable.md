---
type: bug_report
module: src/CodeGen（接口默认实现的 vtable/view 生成）
sub_module: `interface` 默认方法体 → `IFunc::view` 初始化
status:
  - fixed
severity:
  - high
discover_date: 2026-11-01
discovered_by: feature-21 Phase 2 S7 独立验证（无 `#const` 对照件复现）
related_issues:
  - feature-21（Phase 2 验证时发现，与本特性无关）
tags:
  - codegen
  - interface
  - default-method
  - invalid-cpp
---

# [x] bug-117 —— 接口默认实现体生成的 C++ 无法编译（`IFunc::view` 返回花括号初始化无法转 `I`）

> **一句话摘要**：`interface I { f() -> int { return 7 } }` 的产物过不了 `g++`：
> `IFunc::view` 里 `return { &IFunc::fFn, o };` 无法转换成接口类型 `I`。

## 1. 调研背景与发现

- **发现时间**：2026-11-01，feature-21 Phase 2 S7（`#N` 已正确展开为 `return 7;`，失败点在接口机制本身）。
- **对照实验**：`interface J { f() -> int { return 7 } }`（**无任何 `#const`**）同样失败 ⇒ 与 Phase 2 无关。
- **影响**：含接口默认方法体的正例不能通过 `-fsyntax-only` 两步铁律；会影响后续所有接口默认体特性的验证。

## 2. 复现

```bash
printf 'interface I { f() -> int { return 7 } }\nfun main(io: Io) { }\n' > /tmp/i1.aura
cd /d/you/Aura && ./build/aurac.exe /tmp/i1.aura -S --cpp /tmp/i1.cpp
g++ -std=gnu++20 -fsyntax-only -w -I D:/you/Aura -I D:/you/Aura/runtime /tmp/i1.cpp
# error: could not convert '{&IFunc::fFn, o}' from '<brace-enclosed initializer list>' to 'I'
```

## 3. 待定位（已由 §4 取代，保留作历史）

- `IFunc::view` 的生成点：默认实现是否应走不同的 vtable/包装类型。
- 与 `I` 的值语义（`I` 是否为可持有 view 的抽象类型）相关，需读 CodeGen 接口生成路径。

## 4. 根因（已定位，2026-12-10）

本缺陷是**两个独立缺陷**在同一 TU 内各报一个 g++ 错误（只修其一则另一半仍 COMPILE_FAIL）：

### D2：`XFunc`/`view` 对**默认方法**接口也生成（表面症状）

- `src/CodeGen/DeclGen.cpp:396`（修复前）的生成条件只有
  「`typeParams.empty() && methods.size()==1 && !ifaceMethodHasFreeGeneric`」，
  **没排除「该方法是默认方法体」**。
- 而接口视图布局（同文件 `:284-297`）里**默认方法不占 Fn 字段**（`:287-288` 的
  `continue`）⇒ 默认方法接口的成员顺序是 `{ self }`（无 Fn）⇒ `view()` 的
  `return { &IFunc::fFn, o };` 必然 `could not convert`。
- 附加因素：`CppBridge` 方法同样不生成成员函数（`:301-302`）⇒ 也不能有 `{Fn, self}` 布局。

### D1：`FrameIdGuard` 构造位置错误 ⇒ 接口视图**不可复制**（更底层）

- `src/CodeGen/DeclGen.cpp:307`（修复前）在 `if (m.defaultBody)` 分支**开头**构造
  `FrameIdGuard _fg(*this, h);`，而成员函数签名 `h << ... << ") {\n"` 在 `:317-323` **之后**才写。
- `FrameIdGuard` 构造即 `emitRootFrame` → 向 `h` 流发 `  aura_rt::RootFrame _rf_0;`
  ⇒ 该行落在 **struct 成员区**（不是方法体局部）：
  ```cpp
  struct I {
    aura_rt::GcObject* self = nullptr;
    aura_rt::RootFrame _rf_0;      // ← 错误位置：struct 成员
    int32_t f() { ... }
  };
  ```
- `RootFrame` **不可复制**（`RootFrame(const RootFrame&) = delete`，`root_frame.h:34`）
  ⇒ 接口视图结构体整体不可复制 ⇒ 默认方法体的
  `I self_view_f = *this;`（`DeclGen.cpp:336`）报
  `use of deleted function 'I::I(const I&)'`，`ViewRoot<I>` 构造同样报错。
- 契约对照：`DeclFun.cpp:217-220` 的正确形态是**先写签名 + `{`，再构造 FrameIdGuard**。
- D1 对 old 轨（`--no-frame-roots`）无影响（`emitRootFrame` 提前 return，不发射 `_rf_N`），
  但对 **new 轨（G1\|G2）必然触发** ⇒ 这也是 H4–H7 在 new 轨额外多两个错误的原因。

## 5. 修复（2026-12-10）

### D2 修复：抽单点谓词，生成侧收口

- 新增 `CodeGenerator::ifaceHasClosureAdapter(const InterfaceDecl&)`（`DeclGen.cpp:208-229` 附近声明于 `CodeGen.h`）：
  ```cpp
  if (!decl.typeParams.empty()) return false;
  if (decl.methods.size() != 1) return false;
  const InterfaceMethodSig& m = decl.methods[0];
  if (m.defaultBody) return false;                                          // 默认方法：无 Fn 字段
  if (m.bodyKind == InterfaceMethodSig::BodyKind::CppBridge) return false;  // 桥接：不生成成员
  if (ifaceMethodHasFreeGeneric(decl, m)) return false;                     // 自由裸泛型：无法表达
  return true;
  ```
- `DeclGen.cpp` 的 `if (decl.typeParams.empty() && ...)` 改为 `if (ifaceHasClosureAdapter(decl))`。
  条件收紧后 `XFunc` 与 `view()` 一起不生成（同一 `if` 块）——已确认 `XFunc::fFn` **只被 `view` 引用**
  （`src/CodeGen` 里 `Func::` 出现点仅 `DeclGen.cpp:423` 生成 + `ExprCall.cpp:570` 消费）⇒ 安全。

### D1 修复：帧守卫移到方法体 `{` 之后

- `FrameIdGuard _fg(*this, h);` 从 `if (m.defaultBody)` 分支**开头**移到
  `h << ") {\n";` 之后、`genBlock(h, *m.defaultBody, ...)` 之前 ⇒ `_rf_<id>` 成为方法体局部变量，
  接口视图 struct 不再含 `RootFrame` 成员（恢复可复制 + 布局回到 `{Fn..., self}`）。

### 消费侧核对（简报要求逐个给结论）

| 调用点 | `adName` 实际类型 | 是否受 D2 影响 |
|---|---|---|
| `ExprCall.cpp:392` | `<rec>Stringer`（record→接口适配器） | 否 |
| `ExprCall.cpp:560` | `<rec><iface>`（record→接口） | 否 |
| **`ExprCall.cpp:570`** | **`<iface>Func::view(...)`**（闭包实参 → 接口形参） | **是**：该形态（默认方法接口 + 闭包实参）修复后变成「`<iface>Func` 未声明」—— 属**独立缺功能**，见 bug-139 |
| `ExprBinary.cpp:138` | `<rec>Comparable`（record→接口） | 否 |
| `UnionBoxing.cpp:151-163` | `<rec><ifaceBase>`（record→接口） | 否 |
| `StmtControl.cpp:499` | `<rec>Iterator`（record→接口） | 否 |

⇒ 真正的 XFunc 消费点只有 `ExprCall.cpp:570`；本次**不改它**（保留发 `view`，错误变为更清晰的
「`<iface>Func` 未声明」，指向缺功能本身），由 bug-139 跟踪。

### 产物对比（最小复现）

```cpp
// 修复前（new 轨，两个错误）
struct I {
  aura_rt::GcObject* self = nullptr;
  aura_rt::RootFrame _rf_0;              // ← D1：struct 成员
  int32_t f() { I self_view_f = *this; } // ← use of deleted function 'I::I(const I&)'
};
struct IFunc final : ... { static I view(...) { return { &IFunc::fFn, o }; } };  // ← D2

// 修复后
struct I {
  aura_rt::GcObject* self = nullptr;     // 唯一成员（可复制）
  int32_t f() {
    aura_rt::RootFrame _rf_0;            // ← 方法体局部
    I self_view_f = *this;
    ...
  }
};                                        // 无 IFunc
```

## 6. 回归验证（2026-12-10）

### 缺陷本身（`g++ -fsyntax-only` 全通过）

| 形态 | 新轨 | 旧轨 |
|---|---|---|
| 单默认方法（最小复现） | ✅ | ✅ |
| 默认方法带形参 / 返回 GC 堆对象（`string`） | ✅ | ✅ |
| 两个默认方法 / 默认方法体内调 `self.xxx()` | ✅ | ✅ |
| 默认方法 + 纯虚混合 | ✅ | ✅ |
| 泛型接口（默认方法） | ✅ | ✅ |
| 默认方法体内 `sync`（协程化，= H4） | ✅ | ✅ |
| **H4 / H5 / H6 / H7**（四个 hazard 样本，两轨） | ✅ ×4 | ✅ ×4 |

### 单测（4 条新增，`test/codegen/test_codegen_iface_view.cpp`）

- `IfaceDefaultBodySingleMethodCompiles`：产物**不含** `IFunc` / `return { &`（D2 锁）
- `IfacePureVirtualStillHasClosureAdapter`：纯虚单方法接口**仍含** `JFunc` + `view`（防过度收紧）
- `IfaceDefaultPlusPureVirtualMixed`：混合接口只有纯虚占 Fn 字段、无 `MFunc`
- `IfaceViewRootFrameIsMethodLocal`：接口视图 struct 成员区**不含** `RootFrame`，帧在方法体内（D1 锁）

全量：**2008 / 2008 passed, 0 failed**。

### harness（**UNRESOLVED 4 → 0**）

| 组 | 结果 |
|---|---|
| `-Group G1,G2` | **PASS=19 DIFF=0 COMPILE_FAIL=0 UNRESOLVED=0 TIMEOUT=0**（77.5s） |
| `-Group G4` | **PASS=19 DIFF=0 COMPILE_FAIL=0 UNRESOLVED=0 TIMEOUT=0**（79.0s） |

H4–H7 全部 `PASS (behavior-equal, cpp-diff)`。`used/1..6` **ok=6 bad=0**。

### old / new hash 判据

- **11 个 non-H old hash 逐个不变** ✓（`b2_io_closure` `60C86D4D…`、`p7_q3_implicit` `2CE85A11…`、
  `p7_s4_w16` `6816C500…`、`p6_b2_multi` `D13971FE…`、`H1` `14A06148…`、`H2` `0F1FD5D4…`、
  `H3` `DAC83348…`、`H10` `2799140A…`、`g2_record_and_tuple` `E7982F59…`、`g2_any_var` `72DFBD39…`、
  `g2_match_channel` `BDAC1473…`）
- **H4–H7 old hash 变化（允许）**：`H4` `C425D337…`、`H5` `8988B03C…`、`H6` `A3D9B6DA…`、`H7` `AA1B116B…`
  （不再生成 `<iface>Func` ⇒ 产物变；从「编不过」→「PASS」）
- **new hash 变化组 = 含默认方法接口的 4 个样本**（H4–H7）；其余 15 个（含纯虚接口的
  `g2b4_boxing_union`）生成路径未变（`ifaceHasClosureAdapter` 对纯虚求值仍为真、D1 只对
  `defaultBody` 生效）⇒ new 不变。**无样本从 PASS 变 DIFF**（两轮 DIFF=0）。

