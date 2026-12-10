# plan（草案）：bug-136 根治 —— `GenericSemType` 增加「内置具体类型」标记

> 状态：**草案，等待审查**（未实施、未改任何代码）
> 关联：bug-136（已修，提交 `92e2935`）；本 plan 是它的**根治**方案
> 前置：bug-117 修复（`UNRESOLVED 4→0`）先落地，避免验收基线受干扰

---

## 1. 背景

`bug-136` 的现象：

```aura
type Boxed = { p: Path }
fun mkBoxed(p: Path) -> Boxed { return { p = p } }
fun main(io: Io) { let bx = mkBoxed(path.new(".")) }   // ← 调用点误报
```
```
error: cannot infer type parameter(s) in call to 'mkBoxed'
```

根因：`Io` / `Path` / `Mutex` / `VariantSpec` 等**内置具体类型**在 Sema 里的类型对象是
`GenericSemType{ name="Path", resolvedName="" }` —— 与「真·未绑定泛型参数」**形态完全相同**。
`containsUnresolvedGeneric` 无法从数据结构上区分，只能靠「名字查表」。

### 1.1 已完成的部分（提交 `92e2935`）

- 新增单点谓词 `isBuiltinConcreteTypeName(name)`
  （`src/Sema/BuiltinRegistry.h:456`）：
  ```cpp
  inline bool isBuiltinConcreteTypeName(const std::string& name) {
      const BuiltinTypeInfo* ti = BuiltinRegistry::get().findType(name);
      return ti != nullptr && ti->primKind == BuiltinPrim::Other;
  }
  ```
- 3 个 Sema 消费点收口到它（`src/Sema/Checker/ExprInfer.cpp`）：
  - `containsUnresolvedGeneric`（:707-724）
  - `containsUnboundGenericParam`（:756-773）
  - `collectGenericNames`（:836-850）
- 同时消灭了 `TypeResolver.cpp:41` 与 `ExprGen.cpp:155` 两处手写名单。
- 回归：`aura_tests` 1987 全绿；harness 两轨 15 个 cpp hash **逐字不变**（纯诊断修复、零 codegen 影响）。

### 1.2 不足

判据仍是**「字符串 + 查 registry」**：

- 类型的性质由外部表推断，而不是类型自描述；
- 每一处消费都要带 `name`，无法在没有名字的上下文（未来可能的类型缓存/序列化）判断；
- 与 `AnySemType` / `CallableSemType` 的「专属载体」思路不一致 —— 调研已证明
  `Any` 天然不触发该缺陷（v13 探针 rc=0），正是因为它有专属类型。

本 plan 的目标：把该事实**固化到类型对象上**，使判据变成「读字段」。

---

## 2. 目标与非目标

### 目标
1. `GenericSemType` 能自描述「我是内置具体类型」还是「我是未绑定泛型参数」。
2. 3 个消费点的**主判据**改为读字段；名字查表降级为**兜底**。
3. 行为零变化（本 plan 不改变任何语义，只改判据来源）。

### 非目标
1. **不删兜底谓词**（删除是后续独立 feature，需诊断零触发 + 单独评审）。
2. 不改 `SemType` 的继承体系（不加新子类；那需要审 78 个 `dynamic_cast<GenericSemType>` 分派点）。
3. 不动 `resolvedName` 的语义或赋值点（它有 155 处读写，方案 E 已被否决）。
4. 不处理 `bug-137`（用户 `type Path` 被静默忽略、无同名诊断）—— 独立缺陷。

---

## 3. 已确认的代码事实（调研结论，实施前无需重新验证）

### 3.1 `GenericSemType` 定义（`src/Sema/SemType.h:191-197`）

```cpp
struct GenericSemType : SemType {
    std::string name;           // "Path" / "T"
    std::string resolvedName;   // 非空 = 已实例化 / 自引用 C++ 名
    [[nodiscard]] bool equals(const SemType& other) const override;
    [[nodiscard]] std::string toString() const override;
    [[nodiscard]] std::unique_ptr<SemType> clone() const override;
};
```

### 3.2 16 个创建点，只有 1 个造内置具体类型

| 文件:行 | 造什么 | 需置位 |
|---|---|:-:|
| **`SemTypeUtils.cpp:115`** | **内置具体类型**（`BuiltinPrim::Other` 分支） | ✅ **唯一置位处** |
| `SemTypeUtils.cpp:440` | 自引用占位 | ❌ |
| `SemTypeUtils.cpp:468` | 真泛型参数 | ❌ |
| `SemTypeUtils.cpp:146/154/248/506/524` | Iterator / Optional / 自引用等 | ❌ |
| `CallInfer.cpp:657/666/1023/1041` | 泛型推断 / 替换 | ❌ |
| `TypeResolver.cpp:224/610` | 解析占位 | ❌ |
| `GenericSubstitution.cpp:80` | 泛型替换 | ❌ |
| `SemType.cpp:294` | `clone()` | ⚠️ **需复制字段** |

> 其余 15 处保持默认 `false` 即可 —— 这是本 plan 改动量小的根本原因。

### 3.3 三处实现细节（`src/Sema/SemType.cpp`）

```cpp
bool GenericSemType::equals(const SemType& other) const {      // :279-288
    auto* o = dynamic_cast<const GenericSemType*>(&other);
    if (!o || o->name != name) return false;
    if (!resolvedName.empty() && !o->resolvedName.empty())
        return resolvedName == o->resolvedName;
    return true;
}
std::string GenericSemType::toString() const {                 // :289-292
    if (!resolvedName.empty()) return resolvedName;
    return "<" + name + ">";
}
std::unique_ptr<SemType> GenericSemType::clone() const {       // :293-298
    auto n = std::make_unique<GenericSemType>();
    n->name = name;
    n->resolvedName = resolvedName;
    return n;
}
```

### 3.4 为什么新字段**不能**参与 `equals` / `toString`

- 若参与 `equals`：漏置位会让**同名类型互不相等** ⇒ 类型缓存分裂、赋值兼容判定失败。
  这种错误的排查成本远高于 bug-136（后者只是误报，前者是静默错误语义）。
- 不参与则最坏情况 = 退回 bug-136 的行为（可接受，且有兜底兜住）。
- 安全性依据：`resolveNamedType` 是 **registry 优先**（`SemTypeUtils.cpp:429-435`）⇒
  同名只可能是内置那一种形态（用户写 `type Path = {...}` 被忽略、无诊断，即 bug-137）。
  所以「同名必然同形态」成立，字段不参与相等性是安全的。
- 不参与 `toString`：它是调试/诊断用的名字表示，加标记会污染既有输出。

---

## 4. 设计方案：三层判据

```
① 字段（自描述，O(1) 读）
② 兜底（名字查 registry，保留）
③ 诊断（debug 构建抓漏置位）
```

### 4.1 第 1 层：数据结构（`src/Sema/SemType.h`）

```cpp
struct GenericSemType : SemType {
    std::string name;
    std::string resolvedName;
    // feature-15 §9 / bug-136 根治：该名字是 BuiltinRegistry 注册的**内置具体类型**
    //   （`BuiltinPrim::Other`：Path / Io / Mutex / VariantSpec …），不是「未绑定的泛型参数」。
    //   两者形态相同（name 非空 + resolvedName 空），此前只能靠名字查表区分。
    //
    // ⚠️ 唯一置 true 处：`SemTypeUtils.cpp` 的 `BuiltinPrim::Other` 分支。
    //   其余 15 个创建点（真泛型 / 自引用 / Iterator / Optional / 泛型替换）保持默认 false。
    // ⚠️ 不参与 equals / toString：它是派生事实，同名必然同形态（见 plan §3.4）。
    bool isBuiltinConcrete = false;
    ...
};
```

### 4.2 第 2 层：置位 + clone

**置位**（`src/Sema/SemTypeUtils.cpp:115` 附近）：

```cpp
case BuiltinPrim::Other: {
    auto t = std::make_unique<GenericSemType>();
    t->name = ...;
    t->isBuiltinConcrete = true;   // ← 唯一打勾处
    return t;
}
```

⚠️ 实施前必须确认：该分支**只**处理「registry 命中的内置具体类型」。
若它同时处理其它情形（例如未命中的 fallback），需拆开 —— **这一点是本 plan 的第一个待确认项**（见 §9）。

**clone**（`src/Sema/SemType.cpp:293-298`）：

```cpp
auto n = std::make_unique<GenericSemType>();
n->name = name;
n->resolvedName = resolvedName;
n->isBuiltinConcrete = isBuiltinConcrete;   // ← 新增
return n;
```

### 4.3 第 3 层：消费点（`src/Sema/Checker/ExprInfer.cpp` 3 处）

统一形态（各自按现有 return 形态落地）：

```cpp
if (auto* g = dynamic_cast<const GenericSemType*>(t)) {
    if (!g->resolvedName.empty()) return false;
    for (auto& layer : fnGenericStack_) ...       // 保持现有顺序：先查可引用泛型
    // ① 字段（自描述）
    if (g->isBuiltinConcrete) return false;
    // ② 兜底（防漏置位；本 plan 保留，后续 feature 删除）
    if (isBuiltinConcreteTypeName(g->name)) {
        checkBuiltinConcreteMarked(g);            // ③ 诊断
        return false;
    }
    return true;
}
```

⚠️ **顺序必须保持**：`fnGenericStack_` 检查在字段/兜底**之前**
（用户显式泛型参数与内置类型同名时，按「可引用泛型」优先 —— 既有语义）。

诊断 helper（同文件内静态函数，单点）：

```cpp
// ③ debug 诊断：名字命中 registry 但字段没打勾 ⇒ 说明某创建点漏置位。
//    只会在 NDEBUG 关闭（Debug 构建）时生效。
static void checkBuiltinConcreteMarked(const GenericSemType& g) {
#ifndef NDEBUG
    if (!g.isBuiltinConcrete) {
        std::fprintf(stderr,
            "[BUG] GenericSemType{%s} 漏置 isBuiltinConcrete "
            "（SemTypeUtils.cpp 的 BuiltinPrim::Other 分支应打勾）\n",
            g.name.c_str());
    }
#endif
}
```

（3 处都调用该 helper，避免诊断逻辑复制三份。）

---

## 5. 影响分析

| 维度 | 影响 |
|---|---|
| **行为** | **零变化**（判据结论不变：字段 true ⇒ 兜底也必然 true；字段 false ⇒ 走兜底，结果同现状） |
| **产物 / cpp hash** | **零变化**（纯 Sema 判据来源变更，不影响 CodeGen 输入） |
| **性能** | 热路径上少一次 `map::find`（字段先命中）；无额外分配 |
| **内存** | `GenericSemType` 每个实例 +1 字节（可能被对齐填充吸收，实际可能为 0） |
| **ABI** | 仅编译器内部类型，不涉及 runtime/生成代码 |
| **既有测试** | 预期全绿不改；若有用例断言 `sizeof(GenericSemType)` 之类需检查（会 grep 确认） |
| **诊断输出** | Debug 构建下可能向 stderr 打印 `[BUG]` 行（**期望零触发**） |

---

## 6. 边界条件

1. **`resolvedName` 非空**：走既有早返回，字段无关（Iterator / 自引用等）。
2. **真泛型参数**：`isBuiltinConcrete == false` ⇒ 与现状一致。
3. **同名字遮蔽**：registry 优先 ⇒ 用户同名类型被忽略（bug-137）；字段与兜底结论一致。
4. **跨模块深拷贝**：只要 `clone()` 复制字段即可（已覆盖）；需 grep 确认没有其它「手工逐字段复制 `GenericSemType`」的路径（**待确认项 2**）。
5. **`type CacheKey`**：若存在按 `toString()` 或 `equals` 归一的类型缓存，字段不参与 ⇒ 缓存命中与否不变（符合设计）。
6. **常量/单例**：若有静态 `GenericSemType` 实例，字段默认 false（安全）。

---

## 7. 测试方案

### 7.1 单元测试（`test/sema/test_sema_builtin_concrete_type.cpp` 追加）

| 用例 | 断言 |
|---|---|
| `GenericSemTypeFieldDefaultsFalse` | 直接构造 ⇒ `isBuiltinConcrete == false` |
| `ClonePreservesBuiltinConcreteMark` | 构造 true 的对象 + `clone()` ⇒ 字段仍 true |
| `GenericParamNotMarkedBuiltin` | 真泛型 `T` 的对象 ⇒ false |
| （若可达）`PathTypeObjectIsMarked` | 经源码分析拿到 `Path` 的 SemType ⇒ true |

> 若某条在现有框架下拿不到 SemType 对象，如实说明并改用可观测的间接断言，**不写假测试**。

### 7.2 回归

```
cmake --build build
cmake --build test/build
$env:TEMP=$env:TMP='D:\you\Aura\scripts\_tmp'
.\test\build\aura_tests.exe                                   → 基线不变，全绿
powershell -ExecutionPolicy Bypass -File .\scripts\f15_diff_baseline.ps1 -Group G1,G2
powershell -ExecutionPolicy Bypass -File .\scripts\f15_diff_baseline.ps1 -Group G4
powershell -ExecutionPolicy Bypass -File .\scripts\f15_used_regression.ps1
```
- harness 两组 `DIFF=0`、`TIMEOUT=0`
- `used/1..6` 6/6
- **old 轨 15 个 hash 与基线逐个相同**（基线取 bug-117 修完后的那次）

### 7.3 诊断零触发（本 plan 的核心验证）

跑完 7.2 全部命令后，检查 stderr **没有** `[BUG] GenericSemType{...} 漏置`：
- 零触发 ⇒ 16 个创建点都不漏 ⇒ 满足「后续可删兜底」的前置条件
- 有触发 ⇒ **停下回报**（附触发场景与 `name`），不得为消诊断乱改创建点

### 7.4 bug-136 回归

`scripts/bug136_repro/` 的 10 个探针逐个编译，rc 与 bug-136 修复后一致
（v1/v12 为 0；v8 仍为 1，属 bug-137）；`SemaBuiltinConcreteType.*` 5 条单测全绿。

---

## 8. 风险与回退

| 风险 | 等级 | 缓解 | 回退 |
|---|---|---|---|
| 某创建点漏置位 | 中 | 兜底谓词 + debug 诊断（③） | 兜底已保证行为正确；删字段即可 |
| 某处手工逐字段复制类型（非 clone）丢字段 | 中 | 实施前 grep（§9 待确认 2） | 同上 |
| `BuiltinPrim::Other` 分支不只处理内置具体类型 | 中 | 实施前确认（§9 待确认 1） | 只在该分支精确位置置位 |
| Debug 诊断噪音 | 低 | 仅 `#ifndef NDEBUG` | 删诊断块 |
| 既有测试断言 `sizeof` / 布局 | 低 | grep 确认 | 无需回退（字段在末尾） |

**整体回退成本**：删掉字段 + 3 处读字段 + 诊断 ≈ 15 行，行为立即回到当前（纯谓词）版本。

---

## 9. 待审查 / 待确认项（实施前必须先答）

1. **`SemTypeUtils.cpp:115` 的 `BuiltinPrim::Other` 分支是否只产出「registry 命中的内置具体类型」？**
   若混有 fallback（未命中 registry 也走这里），则不能无条件置 true —— 需在该分支内按是否命中再判。
2. **除 `clone()` 外，是否还有「手工逐字段复制 `GenericSemType`」的代码？**
   （grep `->name = ` / `\.name = ` 附近伴随 `resolvedName` 赋值的位置）
3. **是否接受「本 plan 保留兜底谓词，删兜底另立 feature」？**
   Lead 建议接受：解耦是目的，不是口号；每一步都要能退回来。
4. **诊断输出形式**：`stderr` 一行 `[BUG] ...`（本草案方案）vs 编译期 `DiagnosticEngine` warning。
   建议前者 —— 它是「编译器自身的不变量违例」，不是用户代码问题，不应出现在用户诊断里。
5. **是否需要同步更新 `change.md`？**
   按项目约定（§六 第 4 步），实施前需把具体方案覆盖写入 `change.md` 并等待审查。
   本 plan 若获批，下一步即生成 `change.md` 相应章节。

---

## 10. 实施步骤（获批后）

1. 回答 §9 的 1、2（只读调研，产出证据）
2. `SemType.h` 加字段 → `SemTypeUtils.cpp:115` 置位 → `SemType.cpp:296` clone 复制
3. `ExprInfer.cpp` 3 处消费点改「字段 → 兜底 → 诊断」
4. 编译 + `aura_tests`（期望数字不变）
5. 跑 §7.2 全量回归 + §7.3 诊断零触发检查
6. 补 §7.1 单测
7. 更新 `change.md` 并提交审查

---

## 11. 预期改动量

| 文件 | 行数（估） |
|---|---:|
| `src/Sema/SemType.h` | +8（含注释） |
| `src/Sema/SemTypeUtils.cpp` | +1 |
| `src/Sema/SemType.cpp` | +1 |
| `src/Sema/Checker/ExprInfer.cpp` | +10（3 处各 1-2 行 + 诊断 helper 8 行） |
| `test/sema/test_sema_builtin_concrete_type.cpp` | +30 |
| **合计（实现）** | **≈ 20 行** |
