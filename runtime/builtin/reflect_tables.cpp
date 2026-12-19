// ============================================================
// runtime/builtin/reflect_tables.cpp —— 静态元数据表的 weak 默认定义（feature-21 Phase 5 / P5-6）
//
// 权威：change.md §8.1a（`runtime/builtin/reflect_tables.cpp`：静态表的 weak 默认定义）。
//
// **为什么需要**：`runtime/` 只有 `meta.h` 的 `extern` 声明，表的**定义由 CodeGen 生成码发射**。
//   但 `test/CMakeLists.txt` 的 `aura_test_core` 是 **OBJECT 库**，`$<TARGET_OBJECTS:…>` 把
//   runtime 全部 `.obj` 塞进**每个**测试 exe；`reflect.cpp`（P5-7）引用
//   `kTypeTable/kTypeCount/kSymbolTable/kSymbolCount/kAnnotTable/kAnnotCount` ⇒ 没有生成码的
//   测试 exe 会**全部链接失败**（先例：`test/rt/test_error_format.cpp` 自定 `kFrameTable`）。
//
// **语义**：生成程序里 CodeGen 发射**强定义**同名覆盖（零成本不变）；测试 exe 里 weak 空表兜底。
//   `__attribute__((weak))` 为 GCC/Clang 扩展，本项目两套工具链（UCRT64 g++ / CLANG64 clang++）
//   均支持；MSVC 不在支持范围。
// ⚠️ 字段数核对（change.md §8.1a + feature-21 P8）：`FrameDesc{name,file,defLine}` = 3、
//   `SymbolInfo{name,file,defLine,kind,owner,params,paramCount,returnType,flags,materialize}` = 10、
//   `ParamInfo{name,type,is_gc,has_default}` = 4、
//   `FieldInfo{name,type,offset,is_gc_pointer}` = 4、
//   `TypeInfo{name,kind,desc,fields,fieldCount,methods,methodCount,typeParams,typeParamCount,auraName,index}` = 11、
//   `AnnotEntry{indexKind,index,annotator,fieldNames,fieldValues,fieldCount}` = 6、
//   `VariantInfo{enumName,name,tag,valueKind,scalar,getter,valueTypeName}` = 7。
// ============================================================
#include "meta.h"

namespace aura_rt::meta {

// ============================================================
// feature-21 P8（P0-1 终审）：内置 4 标量 TypeInfo 的**定义**
//
// 为什么在这里：`reflect.cpp:16-33` 原把它们放在匿名 namespace 内（internal linkage），
// 生成的 `aura.meta.cpp`（namespace aura_rt::meta）**取不到地址** ⇒ FieldInfo.type /
// ParamInfo.type 只能填 nullptr（违反「禁止降级」）。搬到本 TU 并声明在 meta.h ⇒ 可被
// 生成表裸名引用（`&kBuiltinInt`），且与 kTypeTable 等表同一 TU，无 ordering 问题。
//
// 字段序 = TypeInfo 的 11 字段（meta.h:77-92）；auraName（D11）= nullptr，
// index（feature-24 批 7 / D5 末位追加）= 0u（内置标量无统一 typeId：id 空间只覆盖声明级类型）。
// —— 裸名匹配对内置标量足够（P2-6 裁定）。
// ============================================================
const TypeInfo kBuiltinInt = { "int", static_cast<uint32_t>(TypeKindBits::Prim),
                               nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr, 0u };
const TypeInfo kBuiltinFloat = { "float", static_cast<uint32_t>(TypeKindBits::Prim),
                                 nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr, 0u };
const TypeInfo kBuiltinBool = { "bool", static_cast<uint32_t>(TypeKindBits::Prim),
                                nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr, 0u };
const TypeInfo kBuiltinString = { "string", static_cast<uint32_t>(TypeKindBits::Str),
                                  nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr, 0u };

// 生成程序：CodeGen 的强定义同名覆盖（零成本不变）；测试 exe：weak 空表兜底。
// ⚠️ 每行都写 `extern`：GCC 对 **C++ 命名空间作用域 `const` 变量**按「无 extern ⇒ internal
//    linkage」处理，而 `declare_weak` 要求目标 public（external linkage）——
//    缺 `extern` 会报 "weak declaration of '…' must be public"（本批实测）。
//    `extern` + 初始化 = **定义**（external linkage），与 meta.h 的 `extern const` 声明一致。
#define AURA_META_WEAK extern __attribute__((weak))

AURA_META_WEAK const FrameDesc kFrameTable[] = { { nullptr, nullptr, 0u } };
AURA_META_WEAK const SymbolInfo kSymbolTable[] = {
    { nullptr, nullptr, 0u, SymbolKind::Fn, nullptr, nullptr, 0u, nullptr, 0u, nullptr }
};
AURA_META_WEAK const uint32_t   kSymbolCount = 0;
AURA_META_WEAK const TypeInfo   kTypeTable[] = {
    { nullptr, 0u, nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr, 0u }
};
AURA_META_WEAK const uint32_t   kTypeCount = 0;
AURA_META_WEAK const AnnotEntry kAnnotTable[] = { { 0u, 0u, nullptr, nullptr, nullptr, 0u } };
AURA_META_WEAK const uint32_t   kAnnotCount = 0;

// ---- feature-21 Phase 8（B1）：符号子表 / 容器表的 weak 兜底 ----
// 生成程序里 CodeGen 发强定义覆盖；测试 exe 没有生成码 ⇒ 空表 + Count = 0。
// ⚠️ 零长度数组非法 ⇒ 每条空表发**占位单条**（既有 kAnnotTable 先例）。
AURA_META_WEAK const ParamInfo  kParamTable[] = { { nullptr, nullptr, false, false } };
AURA_META_WEAK const uint32_t   kParamCount = 0;
AURA_META_WEAK const FieldInfo  kFieldTable[] = { { nullptr, nullptr, 0u, false } };
AURA_META_WEAK const uint32_t   kFieldCount = 0;
AURA_META_WEAK const SymbolInfo kMethodTable[] = {
    { nullptr, nullptr, 0u, SymbolKind::Fn, nullptr, nullptr, 0u, nullptr, 0u, nullptr }
};
AURA_META_WEAK const uint32_t   kMethodCount = 0;
AURA_META_WEAK const TypeInfo   kContainerTypeTable[] = {
    { nullptr, 0u, nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr, 0u }
};
AURA_META_WEAK const uint32_t   kContainerTypeCount = 0;
// feature-21 P8 阶段 3（D3/D5）：enum 变体表的 weak 兜底 —— 生成程序由 CodeGen 发强定义覆盖
// （且只在 `reflectUsed` 时发射，D5 零成本）；测试 exe 没有生成码 ⇒ 占位单条 + Count = 0。
AURA_META_WEAK const VariantInfo kEnumVariantTable[] = {
    { nullptr, nullptr, 0u, 0u, 0, nullptr, nullptr }
};
AURA_META_WEAK const uint32_t   kEnumVariantCount = 0;
// 阶段 2 引入的两张投影表（`Entry::metadata()/params()` 消费；阶段 1 提交时先放着无妨，未被引用）
AURA_META_WEAK const FieldInfo  kAnnotFieldTable[] = { { nullptr, &kBuiltinString, 0u, false } };
AURA_META_WEAK const uint32_t   kAnnotFieldCount = 0;
AURA_META_WEAK const FieldInfo  kParamAsFieldTable[] = { { nullptr, nullptr, 0u, false } };
AURA_META_WEAK const uint32_t   kParamAsFieldCount = 0;

// ⚠️ **查表函数不能在此 weak 兜底**（P5-7 实测，3 个用例失败）：PE/MinGW 的 ld 对 weak **函数**
//    的覆盖语义不可靠——`symbolByIndex` 的函数体在本 TU 直接引用本 TU 的 weak 表
//    （`kSymbolCount=0`），测试文件的强定义**不会**被重定向进 weak 函数体 ⇒ 测试 exe 读到空表。
//    ⇒ `reflect.cpp` 改用私有 2 行 helper `symbolAt`（它 **extern 引用** `kSymbolTable`/`kSymbolCount`，
//    链接器能正确解析到测试的强定义）。`frameByIndex` 同理不兜底（`runtime/` 零使用）。

} // namespace aura_rt::meta
