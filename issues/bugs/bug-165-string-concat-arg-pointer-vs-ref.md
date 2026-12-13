---
type: bug_report
module: src/CodeGen（内置 string 方法的实参发射）
sub_module: `GcString::concat` 的实参传递约定
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-13
discovered_by: 外审报告 BUG-M（Lead 复核确认）
tags:
  - codegen
  - string
  - builtin
---

# [x] bug-165 —— `s.concat(t)` 把 `GcString*` 传给 `const GcString&` 形参

> **一句话摘要**：`runtime/builtin/string.h:54` 的签名是
> `GcString* concat(const GcString& other) const;`，但 CodeGen 发的是 `_a0_0->concat(_a0_1)`
> ——`_a0_1` 是 `GcString*` ⇒ g++ `cannot convert 'aura_rt::GcString*' to 'const aura_rt::GcString&'`。

## 1. 现象（Lead 实测，当前 HEAD）

```aura
let s = "ab"; let t = "cd"
io.println(s.concat(t))     // g++: cannot convert 'GcString*' to 'const GcString&'
```

## 2. 对照

- `+` 拼接正常（走 `aura_rt::concat(a, b)` 函数族）。
- `.slice()` 正常。
- 同类 string 参数在其它内置方法里都按引用解引用发射。

## 3. 根因

内置方法的**实参发射约定**对 `const T&` 形参没有解引用：实参是 GC 指针（`GcString*`），
而 C++ 形参要引用 ⇒ 类型不匹配。属于发射层的一处约定缺失（与 bug-162 的「不校验类型」是**不同问题**：
这里类型对，只是传递方式错）。

## 4. 修复方向

内置方法调用发射实参时，按 C++ 形参种类决定是否解引用（`T*` → `*p` / `.get()`），
与既有「`const GcString&` 其它调用点」保持一致。**优先复用既有的形参映射**，不要给 `concat` 打特例。

## 5. 复现件

`scripts/_ct2_probe/ct_m_concat.aura`。

## 6. 回归清单

- [x] `s.concat(t)` 编译并输出 `abcd`
- [x] `+` / `.slice()` / `.len()` 不受影响
- [x] 其它带 `const T&` 形参的内置方法行为不变
- [x] `aura_tests` 基线不降、md5 22/22、`used/1..6` 6/6

## 8. 修复记录（2026-12-13）

### 8.1 根因确认

`genMethodCall` 发射内置方法实参时只有「GC 指针直传」一种约定，没有「按 C++ 形参种类
调适」。而同一份 `runtime/builtin/string.h` 里两种形参并存：

- `GcString* concat(const GcString& other) const;` — **引用**（`:54`）
- `GcString* append(const GcString* other);` — **指针**（`:55`）

⇒ 只有 `concat` 坏：`_a0_0->concat(_a0_1)`（`_a0_1` 是 `GcString*`）
⇒ `cannot convert 'GcString*' to 'const GcString&'`。`append` 因为是指针形参一直正常。
**这就是「不能按方法名打特例、也不能按实参类型一律解引用」的原因。**

### 8.2 修法（判据在声明处单源，通用规则在 CodeGen）

1. **`src/Sema/BuiltinRegistry.h`** `ParamInfo` 增加可选字段 `cppDecl`（C++ 侧形参声明形态），
   并在 `string.concat` 的注册行标注：

   ```cpp
   {"string", "concat", {{"other", "string", "const aura_rt::GcString&"}}, ...},
   ```

   ⚠️ 加字段会让既有 `{"name","type"}` 两元聚合初始化触发
   `-Wmissing-field-initializers`（实测全仓 TU 刷出数百条）⇒ 显式提供
   `ParamInfo(n,t)` / `ParamInfo(n,t,cpp)` 两个构造函数，两元写法不再告警。

2. **`src/CodeGen/ExprMethodCall.cpp`** `genMethodCall`：
   - 循环前按 `objType` 算内置 `typeKey`（`string` / `[T]` / 内置泛型 / `Any`）并
     `findMethod` 取候选；
   - 实参位的**调用串占位符**经 `argPlaceholder(i, slot)` 输出——若该形参 `cppDecl`
     末尾是 `&`，输出 `(*{slot})`，否则原样 `{slot}`；
   - 覆盖两条路径：`buildRawCall()`（值接收者 / isNs / Io）与 `gcCall`（堆接收者）。

   ❌ **未**按方法名特例、❌ **未**在 CodeGen 新增第二份类型判据——只按「末尾是 `&`」
   这条通用规则处理；将来新增同形态方法只需在声明处标注一行。

### 8.3 ⚠️ 踩坑记录：解引用必须加在**调用串**，不能加在 marg 上

第一版把 `(*...)` 加在 `mArgExprs`（marg）上，探针编译通过但**运行输出 `ab` + `0x80 0xF6`
（垃圾字节）**。原因：

```cpp
auto _a0_1 = ((*t.get()));                    // ← marg 被物化成 GcString **值拷贝**（栈对象）
_rf_0.add((aura_rt::GcObject**)&_a0_1);       // 把栈对象地址当 GcObject** 注册（假根！）
return _a0_0->concat(_a0_1);                  // concat 收到的引用指向栈上对象
```

`genGcRootedArgs` 会先把每个实参物化成 `auto _aX_Y = (<marg>);` 并登记为 GC 根。
marg 若已是 `(*p)`，物化产物就是值拷贝 ⇒ 假根 + 读到栈上对象之后的内存。

正确产物（修复后）：

```cpp
auto _a0_1 = (t.get());                       // 物化保持 GcString*
_rf_0.add((aura_rt::GcObject**)&_a0_1);       // 正确根化
return _a0_0->concat((*_a0_1));               // 只在调用串里解引用
```

### 8.4 探针实测

| 探针 | 修复前 | 修复后 |
| :-- | :-- | :-- |
| `scripts/_ct2_probe/ct_m_concat.aura` | g++ `cannot convert 'GcString*' to 'const GcString&'` | 编过，运行输出 **`abcd`** |

正控（`scripts/_tmp/t7/ok_string_methods.aura`）：`s + t`→`abcd`、`s.concat(t)`→`abcd`、
`s.slice(0,1)`→`a`、`s.len()`→2、`s.append("!")`→`ab!`、`s.append(7)`→`ab7`
（`append` 指针形参 + 4 个重载均未被误伤）。

### 8.5 单测

`test/codegen/test_codegen_string.cpp` +2：
`StringConcatArgDereferenced`（断言 `->concat((*` 与物化行 `t.get());`）/
`StringPointerParamMethodsNotDereferenced`（`EXPECT_NOT_CONTAINS "->append((*"`）。

### 8.6 回归

`aura_tests` **2086/2086/0**；产物 md5 **22/22**；`used/1..6` **6/6**；
`example/test.aura` md5 不变且 aurac=0。

### 8.7 影响面（实测 grep 全 `runtime/builtin`）

语言可及的内置方法里「引用形参 + GC 指针实参」**只有 `concat` 一处**。`Path` 系的
`const Path&` 是**值类型**（走既有 `pathArgWrap` / bug-38 的 string→Path 包装），
不受本规则影响；`reflect` 的 `const Type&` / `const Any&` 同样是值类型。

### 8.8 遗留

CodeGen 侧取候选用 `findMethod`（返回注册顺序第一个）。当前只有 `concat` 带 `cppDecl`
且其无重载 ⇒ 正确。若将来「带 `cppDecl` 的方法出现重载」，需按实参类型选候选。

---
**当前状态**：2026-12-13 已修复并验证
