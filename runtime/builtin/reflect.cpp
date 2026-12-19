// ============================================================
// runtime/builtin/reflect.cpp — feature-21 Phase 5（P5-7）：reflect 模块实现
//
// 权威：change.md §2.3c（逐字）。
//   · `kBuiltinTypes`：4 条内建类型静态 `TypeInfo`（K1/M11；`kTypeTable` 只收用户类型）；
//   · `kindNameOf`：bit11→"fun"、bit10→"type"（M3/Y4）；
//   · `invoke`：M6（Method 先拒）/ K6②（Any 未知类型）/ Y8（非 int 结果）；
//   · `call`：R6（`make_type_error` 只有 const char*/GcString* 重载 ⇒ 先拼 std::string）。
// ============================================================
#include "builtin/reflect.h"
#include <cassert>   // 项目**没有** AURA_ASSERT / AURA_CHECK 宏（2026-12-03 全仓 grep 实证）
#include <cstring>   // feature-21 P8 阶段 3：VariantSpec::value() 的 F64 位模式 memcpy
#include <string>
#include <string_view>
#include "gc/gc.h"   // feature-21 P8 阶段 3：GcRootHandle（VariantSpec::value() 的装箱窗口）

namespace aura_rt::reflect {

namespace {
// K1/M11：**内建类型静态表**（feature-21 P8：定义已上移到 `reflect_tables.cpp` 的导出符号，
// 本处只保留指向它们的行；生成表的 FieldInfo/ParamInfo.type 可取址 `&kBuiltinInt` 等）。
struct BuiltinTypeRow { const char* name; const meta::TypeInfo* info; };
const BuiltinTypeRow kBuiltinTypes[] = {
    { "int",    &meta::kBuiltinInt    }, { "float", &meta::kBuiltinFloat },
    { "bool",   &meta::kBuiltinBool   }, { "string", &meta::kBuiltinString },
};

// M3：**必须识别 bit10**（`#type` 合成记录），否则 `#type` 视图的 `kind()` 会误落到 "prim"；
// 位置在 bit11（Fun）之后、Record 之前。Y4：两位都走 `meta::TypeKindBits` 枚举（不再裸 `1u << N`）
const char* kindNameOf(const meta::TypeInfo* info) {
    if (!info) return "unknown";
    const uint32_t k = static_cast<uint32_t>(info->kind);
    if (k & static_cast<uint32_t>(meta::TypeKindBits::Fun))         return "fun";
    if (k & static_cast<uint32_t>(meta::TypeKindBits::CompileTime)) return "type";
    // D1：enum 身份位在 Record 之前判（enum 壳的 TypeInfo.kind 只发 bit9，见 CodeGen.cpp:795）
    if (k & static_cast<uint32_t>(meta::TypeKindBits::Enum))       return "enum";
    if (k & static_cast<uint32_t>(meta::TypeKindBits::Record))      return "record";
    if (k & static_cast<uint32_t>(meta::TypeKindBits::Interface))   return "interface";
    if (k & static_cast<uint32_t>(meta::TypeKindBits::Array))       return "array";
    if (k & static_cast<uint32_t>(meta::TypeKindBits::Optional))    return "optional";
    if (k & static_cast<uint32_t>(meta::TypeKindBits::Union))       return "union";
    return "prim";
}
const meta::TypeInfo* typeByName(std::string_view n) {
    for (const BuiltinTypeRow& r : kBuiltinTypes)          // K1：内建类型先命中
        if (n == r.name) return r.info;
    // D31：先查 bit10（#type 视图），再查运行期类型
    for (uint32_t i = 0; i < meta::kTypeCount; ++i) {
        const meta::TypeInfo* ti = meta::kTypeTable + i;
        if (ti->name && n == ti->name
            && (static_cast<uint32_t>(ti->kind) & static_cast<uint32_t>(meta::TypeKindBits::CompileTime)))
            return ti;
    }
    // feature-21 P8（P1-4）：容器/组合/泛型实例/匿名 record
    for (uint32_t i = 0; i < meta::kContainerTypeCount; ++i) {
        const meta::TypeInfo* ti = meta::kContainerTypeTable + i;
        if (ti->name && n == ti->name) return ti;
    }
    for (uint32_t i = 0; i < meta::kTypeCount; ++i) {
        const meta::TypeInfo* ti = meta::kTypeTable + i;
        if (ti->name && n == ti->name) return ti;
    }
    // ============================================================
    // feature-21 P8（D11，change.md 阶段 3 第 3.10 步）：**两级限定名循环**
    //   匹配 `TypeInfo.auraName`（Aura 限定名 = 文件 stem + "." + 类型名，如 "a.Color"）。
    //   ⚠️ 顺序：容器表先、类型表后（与上面裸名查找的既有顺序同构）；
    //      裸名三级的**相对次序完全不变**（本循环只在裸名全部落空后才跑）。
    //   ⚠️ `Type::name()` 仍是裸名（P2-3）：`auraName` **只**用于这里的匹配。
    // ============================================================
    for (uint32_t i = 0; i < meta::kContainerTypeCount; ++i) {
        const meta::TypeInfo* ti = meta::kContainerTypeTable + i;
        if (ti->auraName && n == ti->auraName) return ti;
    }
    for (uint32_t i = 0; i < meta::kTypeCount; ++i) {
        const meta::TypeInfo* ti = meta::kTypeTable + i;
        if (ti->auraName && n == ti->auraName) return ti;
    }
    return nullptr;
}

// feature-21 P8（P1-3 / design §7）：typeInfoOf 的兜底 —— **静态**、长存、name 非空。
// 语义：正常路径永不命中；命中 = 收集面遗漏 = 编译器内部 bug。
// 字段数按 §1.12 的 R-9 约定：feature-24 批 7（D5）起 TypeInfo 是 **11 字段**
// （末位 `index` = 统一 typeId；未知 = 0u）。
const meta::TypeInfo kUnknownTypeInfo = {
    "<unknown>", 0u, nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr, 0u
};

// feature-21 P8（2.3-E）：两张投影表的前缀和（规模小，线性扫）。
// 顺序必须与 renderTables 的 kAnnotTable / kSymbolTable 行序同源。
uint32_t annotFieldBase(uint32_t annotIdx) {
    uint32_t base = 0;
    for (uint32_t i = 0; i < annotIdx && i < meta::kAnnotCount; ++i) base += meta::kAnnotTable[i].fieldCount;
    return base;
}
uint32_t paramAsFieldBase(uint32_t symIdx) {
    uint32_t base = 0;
    for (uint32_t i = 0; i < symIdx && i < meta::kSymbolCount; ++i) {
        const meta::SymbolInfo* s = meta::kSymbolTable + i;
        if (s->params) base += s->paramCount;
    }
    return base;
}
// ⚠️ P5-7 实测：`meta::symbolByIndex` 只由生成码定义（`MetaEmit.cpp:295`），且**不能**在
//    `reflect_tables.cpp` 里 weak 兜底——PE/MinGW 下 weak 函数的函数体直连本 TU 的 weak 表，
//    测试文件的强定义进不去（3 个用例实测失败）。故此处用 2 行同义内联查表：
//    它 **extern 引用** `meta::kSymbolTable`/`kSymbolCount`，链接器可正确解析到测试强定义。
const meta::SymbolInfo* symbolAt(uint32_t i) {
    return i < meta::kSymbolCount ? meta::kSymbolTable + i : nullptr;
}
// feature-24 批 7（D5）：统一 typeId（AnnotEntry.index / Entry.index，indexKind==1）→ kTypeTable 行。
//   ⚠️ TypeInfo.index 是统一 typeId（1 起），**kTypeTable 行下标 ≠ typeId** ⇒ 线性按 `.index`
//   查行（0 = 未知/容器行，不匹配任何行）。与 `symbolAt` 同款：extern 引用表，链接器能解析到强定义。
const meta::TypeInfo* typeById(uint32_t id) {
    if (id == 0) return nullptr;
    for (uint32_t i = 0; i < meta::kTypeCount; ++i) {
        const meta::TypeInfo* ti = meta::kTypeTable + i;
        if (ti->index == id) return ti;
    }
    return nullptr;
}
} // namespace

GcString* Field::name() const { return GcString::make(info && info->name ? info->name : ""); }
Type      Field::type() const { return Type{info ? info->type : nullptr}; }   // K1：Type 只剩 info
bool      Field::is_pointer() const { return info && info->is_gc_pointer; }
GcString* Method::name() const { return GcString::make(name_ ? name_ : ""); }   // R4：不再经 symbolByIndex
GcString* Type::name() const { return GcString::make(info && info->name ? info->name : ""); }
GcString* Type::kind() const { return GcString::make(kindNameOf(info)); }

Array<Field>* Type::fields() const {
    auto* arr = Array<Field>::make(0);
    if (info) for (uint32_t i = 0; i < info->fieldCount; ++i) arr->append(Field{&info->fields[i]});
    return arr;
}
Array<Method>* Type::methods() const {
    auto* arr = Array<Method>::make(0);
    // R4：`Method` 直接存 `SymbolInfo.name`（静态常量、长存）——与 `symbolByIndex(index)` 无同源保证
    if (info) for (uint32_t i = 0; i < info->methodCount; ++i) arr->append(Method{info->methods[i].name});
    return arr;
}

// ============================================================
// feature-21 P8（D3 / D6 / design §5.2）：enum 变体句柄视图
//
// D6（跨模块）：行由**声明模块**产（`MetaEmit` 的 `kEnumVariantTable` 是合并单表）；
//   导入方这里按 `info_->name`（Aura 裸名）匹配 `VariantInfo.enumName` ⇒ 命中同一条，
//   **不重复产行**（收集面只遍历 `registeredTypes_`，导入 enum 不在其中）。
// ============================================================
GcString* VariantSpec::name() const { return GcString::make(info_ && info_->name ? info_->name : ""); }
int64_t VariantSpec::tag() const { return info_ ? static_cast<int64_t>(info_->tag) : 0; }

Optional<Any>* VariantSpec::value() const {
    if (!info_ || info_->valueKind == 0) return make_none<Any>();
    // v3（P0-3）：用 `typeInfoOf`（**不是** typeByName —— 必须能查容器表）
    const meta::TypeInfo* ti = typeInfoOf(info_->valueTypeName ? info_->valueTypeName : "");
    Any a;
    if (info_->valueKind == 1) {
        a.type_ = ti; a.kind = Any::Kind::I64; a.v.i = info_->scalar;
    } else if (info_->valueKind == 2) {
        a.type_ = ti; a.kind = Any::Kind::F64;
        std::memcpy(&a.v.f, &info_->scalar, sizeof(double));
    } else {
        // 指针通道（string/record）：调用运行期 getter 现取 GC 指针。
        // `GcRootHandle` 保护「取到指针 → 塞进 Optional<Any>」之间的装箱窗口
        // （design §4.1(c) 第五行：getter 后强制 GC 再读也必须仍有效）。
        GcObject* p = static_cast<GcObject*>(const_cast<void*>(info_->getter ? info_->getter() : nullptr));
        GcRootHandle<GcObject*> root(p);
        a.type_ = ti; a.kind = Any::Kind::Ptr; a.v.p = p;
    }
    return make_optional(a);
}

Array<VariantSpec>* Type::variants() const {
    auto* arr = Array<VariantSpec>::make(0);
    if (!info) return arr;
    for (uint32_t i = 0; i < meta::kEnumVariantCount; ++i) {
        const meta::VariantInfo& v = meta::kEnumVariantTable[i];
        if (v.enumName && info->name && std::string_view(v.enumName) == info->name)
            arr->append(VariantSpec{&v});
    }
    return arr;
}

GcString* Entry::name() const {
    if (indexKind == 0) { const meta::SymbolInfo* s = symbolAt(index); return GcString::make(s && s->name ? s->name : ""); }
    const meta::TypeInfo* t = typeById(index);                           // D5：按 .index 查行（非行下标）
    return GcString::make(t && t->name ? t->name : "");
}
GcString* Entry::kind() const {
    if (indexKind == 1) {
        const meta::TypeInfo* t = typeById(index);                       // D5：按 .index 查行
        return GcString::make(t ? kindNameOf(t) : "");                   // M5：复用位映射（type/interface/#type/record/enum…）
    }
    const meta::SymbolInfo* s = symbolAt(index);
    if (!s) return GcString::make("");                                   // Y7
    switch (s->kind) {                                                   // M5：按 SymbolKind 映射（不再一律 "fun"）
        case meta::SymbolKind::Fn:        return GcString::make("fun");
        case meta::SymbolKind::Method:    return GcString::make("method");
        case meta::SymbolKind::Ctor:      return GcString::make("ctor");
        case meta::SymbolKind::BuiltinFn: return GcString::make("builtin_fn");
    }
    return GcString::make("");
}
GcString* Config::get(GcString* key) const {
    if (!key) return GcString::make("");
    const std::string_view k = key->view();
    for (uint32_t i = 0; i < count; ++i)
        if (names[i] && k == names[i]) return GcString::make(values[i]);
    return GcString::make("");
}

Array<Entry>* collect(GcString* annotator) {
    auto* out = Array<Entry>::make(0);
    if (!annotator) return out;
    const std::string_view want = annotator->view();
    for (uint32_t i = 0; i < meta::kAnnotCount; ++i) {
        const meta::AnnotEntry& a = meta::kAnnotTable[i];
        if (a.annotator && want == a.annotator)
            out->append(Entry{a.indexKind, a.index});
    }
    return out;
}
Optional<Type>* type(GcString* name) {
    if (!name) return make_none<Type>();
    const meta::TypeInfo* ti = typeByName(name->view());
    if (!ti) return make_none<Type>();
    return make_optional(Type{ti});
}
bool type_equal(const Type& a, const Type& b) {
    // K1：都要有 info 且指针相等（用户/#type 条目在 kTypeTable、内建在 kBuiltinTypes —— 均为静态常量，指针稳定）。
    // 原 strcmp 分支随 nameOverride 一起删除（不可达：所有构造点都带 info）
    return a.info && b.info && a.info == b.info;
}
bool callable(const Any& x) {
    // K3/Y9：5b **没有任何 bit11（Fun）TypeInfo 生产者**，且 Aura 侧无 `Any` 构造入口 ⇒ **恒 false**，留 5c
    return x.type_ && (static_cast<uint32_t>(x.type_->kind) & static_cast<uint32_t>(meta::TypeKindBits::Fun));
}

Any invoke(const Entry& entry, const Array<Any>* args) {
    if (entry.indexKind != 0 || entry.index >= meta::kSymbolCount)
        throw make_type_error("reflect.invoke: entry is not callable");
    const meta::SymbolInfo* sym = symbolAt(entry.index);
    if (!sym || !sym->materialize)
        throw make_type_error("reflect.invoke: symbol is not materializable");
    const uint32_t argcIn = args ? static_cast<uint32_t>(args->length) : 0;
    // P2-4：方法条目 ⇒ args[0] = 接收者（与 meta.h:72-73 的 recvOrNull[0] 一致）
    // ⚠️ 文案保留 5b 的原文（既有测试 test_reflect.cpp 的
    //    `InvokeMethodEntryNeedsReceiver` 锁死了整句）；语义已改为「接收者放在 args[0]」。
    const bool isMethod = (sym->kind == meta::SymbolKind::Method);
    if (isMethod && argcIn == 0)
        throw make_type_error("reflect.invoke: method entries need a receiver (not supported in 5b)");
    constexpr size_t kMaxInvokeArgs = 16;
    const uint32_t argc = argcIn - (isMethod ? 1u : 0u);
    if (argc > kMaxInvokeArgs) throw make_type_error("reflect.invoke: too many arguments");
    CallArg argv[kMaxInvokeArgs]{};
    for (uint32_t i = 0; i < argc; ++i) {
        const Any& a = (*args)[i + (isMethod ? 1u : 0u)];
        // K6 ②：禁止「未知类型」的 Any 进 invoke
        if (!a.type_)
            throw make_type_error("reflect.invoke: Any without a known type is forbidden");
        switch (a.kind) {                              // P2-2：按 Kind 分派，不再一律 asInt
            case Any::Kind::I64:  argv[i] = CallArg::of(a.v.i); break;
            case Any::Kind::F64:  argv[i] = CallArg::of(a.v.f); break;
            case Any::Kind::Ptr:  argv[i] = CallArg::of(a.v.p); break;
            case Any::Kind::Nonev: argv[i] = CallArg::none();   break;
        }
    }
    // 接收者：materialize(recvOrNull) 的非空分支（接收者放 recvOrNull[0]）
    CallableErased* e = nullptr;
    if (isMethod) {
        const Any& r = (*args)[0];
        // 文案与上一分支同源（既有测试锁死整句；语义 = 接收者必须是 args[0] 的非空对象）
        if (r.kind != Any::Kind::Ptr || !r.v.p)
            throw make_type_error("reflect.invoke: method entries need a receiver (not supported in 5b)");
        CallArg recv[1];
        recv[0] = CallArg::of(r.v.p);
        e = sym->materialize(recv);
    } else {
        e = sym->materialize(nullptr);
    }
    if (!e) throw make_type_error("reflect.invoke: materialize returned null");
    const CallArg result = e->invokeErased(e, argv, argc);
    // P1-1/P2-2：结果按 Kind 分派（Four-way）；返回类型以 sym->returnType 为准，
    //   缺失 ⇒ 按 kind 取对应内置标量（可推断类型，K6③）。
    switch (result.kind) {
        case CallArg::Kind::I64:
            return Any::of_int(sym->returnType ? sym->returnType : &meta::kBuiltinInt, result.v.i);
        case CallArg::Kind::F64:
            return Any::of_float(sym->returnType ? sym->returnType : &meta::kBuiltinFloat, result.v.f);
        case CallArg::Kind::Ptr:
            return Any::of_ptr(sym->returnType, result.v.p);
        case CallArg::Kind::Inline:
            // Scheme B 批 1：`Inline` 槽承载**纯值变体 union**（`ValueVariant<Ts...>`）——
            //   `Any` 没有对应表示（布局/描述符都不同），不能静默当标量或指针解读。
            //   这里给明确运行期错误，而不是让 switch 落到末尾的 "unknown result kind"
            //   或被编译器当成 UB。
            throw make_type_error(
                "reflect.invoke: inline result (pure-value union) is not supported");
        case CallArg::Kind::Nonev:
            return Any::none(sym->returnType ? sym->returnType : &meta::kBuiltinInt);
    }
    throw make_type_error("reflect.invoke: unknown result kind");
}
Any call(GcString* owner, GcString* member, const Array<Any>* args) {
    if (!owner || !member) throw make_type_error("reflect.call: null owner/member");
    const std::string ownerStr(owner->view());
    const std::string memberStr(member->view());
    const std::string full = ownerStr + "." + memberStr;
    for (uint32_t i = 0; i < meta::kSymbolCount; ++i) {
        const meta::SymbolInfo* s = symbolAt(i);
        if (s && s->name && full == s->name) return invoke(Entry{0, i}, args);
    }
    // ============================================================
    // 批 F（F1 / CT_R3 §8.9）：`reflect.call` 调**顶层自由函数**。
    //   病因：自由函数在符号表的 Aura 限定名是**裸名**（SymbolInfo.name = "target"，
    //   kind = Fn、owner = nullptr；只有方法才是 "Sq.area"），而本函数此前只按
    //   `owner + "." + member` 精确匹配 ⇒
    //     reflect.call("", "target", [3,4])     ⇒ symbol not found: .target
    //     reflect.call("main", "target", [3,4]) ⇒ symbol not found: main.target
    //   修法：精确匹配未命中后，owner 为空串（或旧惯用的 "main"）时按**裸名**匹配自由函数
    //   （限定 kind == Fn + owner == nullptr，避免把方法/构造器/内置函数误当自由函数）。
    //   方法调用（"Sq","area"）走上方精确匹配、`reflect.invoke(entry, args)` 不受影响。
    // ============================================================
    if (ownerStr.empty() || ownerStr == "main") {
        for (uint32_t i = 0; i < meta::kSymbolCount; ++i) {
            const meta::SymbolInfo* s = symbolAt(i);
            if (!s || !s->name) continue;
            if (s->kind != meta::SymbolKind::Fn || s->owner != nullptr) continue;
            if (memberStr == s->name) return invoke(Entry{0, i}, args);
        }
    }
    // R6：`make_type_error` 只有 `const char*` / `GcString*` 两个重载（error.h:37-44）⇒ 先拼 std::string 再传 c_str()
    const std::string msg = std::string("reflect.call: symbol not found: ") + full;
    throw make_type_error(msg.c_str());
}

// ============================================================
// feature-21 P8（2.3-E）：Entry 的四件套（挂载字段 / 形参 / 返回 / 所属类型）
// ============================================================
Array<Field>* Entry::metadata() const {
    auto* arr = Array<Field>::make(0);
    if (indexKind != 0) return arr;                       // 类型条目无挂载字段
    for (uint32_t i = 0; i < meta::kAnnotCount; ++i) {
        const meta::AnnotEntry& a = meta::kAnnotTable[i];
        if (a.indexKind != 0 || a.index != index) continue;
        const uint32_t base = annotFieldBase(i);
        for (uint32_t k = 0; k < a.fieldCount; ++k) {
            const uint32_t at = base + k;
            if (at < meta::kAnnotFieldCount) arr->append(Field{&meta::kAnnotFieldTable[at]});
        }
    }
    return arr;
}
Array<Field>* Entry::params() const {
    auto* arr = Array<Field>::make(0);
    if (indexKind != 0 || index >= meta::kSymbolCount) return arr;
    const meta::SymbolInfo* s = symbolAt(index);
    if (!s || !s->params) return arr;
    const uint32_t base = paramAsFieldBase(index);
    for (uint32_t i = 0; i < s->paramCount; ++i) {
        const uint32_t at = base + i;
        if (at < meta::kParamAsFieldCount) arr->append(Field{&meta::kParamAsFieldTable[at]});
    }
    return arr;
}
Optional<Type>* Entry::ret() const {
    if (indexKind != 0 || index >= meta::kSymbolCount) return make_none<Type>();
    const meta::SymbolInfo* s = symbolAt(index);
    if (!s || !s->returnType) return make_none<Type>();
    return make_optional(Type{s->returnType});
}
Optional<Type>* Entry::owner() const {
    if (indexKind != 0 || index >= meta::kSymbolCount) return make_none<Type>();
    const meta::SymbolInfo* s = symbolAt(index);
    if (!s || !s->owner) return make_none<Type>();
    return make_optional(Type{s->owner});
}

// ============================================================
// feature-21 P8：Any 的读取面 / 写入校验 / type_of
//
// bug-180（2026-12-13，Lead 复核 + 业主裁定）：读取面**跨 kind 一律抛 TypeError**。
//   修前四个读取面在 kind 不匹配时静默返回默认值（0 / 0.0 / nullptr / 空串）——
//   写面 `any_store` 有校验而读面没有，读写不对称；且静默返回 = 静默数据损坏。
//   依据 plan/reflect-any-design.md:28 A3「定型后不可换类型 ⇒ 运行期 TypeError」。
//   消息与 `any_store` 同族风格，且**必须含实际持有的类型名**。
//   ⚠️ runtime 内部**零调用点**（2026-12-13 全仓 grep 实证：只有 test/ 与生成的 Aura
//      代码调用）⇒ 改为抛不会影响 runtime 自身业务逻辑。
// ============================================================
namespace {
// 读取面消息里的「实际持有的类型名」（type_ 可能为空 = 动态 Any 未定型）
std::string heldTypeName(const meta::TypeInfo* t) {
    return t && t->name ? std::string(t->name) : std::string("<unknown>");
}
// 跨 kind 读取的统一出口：拼好消息后抛（不返回默认值）
[[noreturn]] void throwReadMismatch(const meta::TypeInfo* t, const char* want) {
    const std::string msg = "'Any' holds '" + heldTypeName(t) + "', cannot read as " + want;
    throw make_type_error(msg.c_str());
}
} // namespace

int64_t Any::as_int() const {
    if (kind == Kind::I64) return v.i;
    throwReadMismatch(type_, "int");
}
double Any::as_float() const {
    if (kind == Kind::F64) return v.f;
    throwReadMismatch(type_, "float");
}
GcObject* Any::as_ptr() const {
    // ⚠️ 任何 Ptr 都合法（含 string —— string 也是 Ptr 通道）
    if (kind == Kind::Ptr) return v.p;
    throwReadMismatch(type_, "ptr");
}
GcString* Any::as_string() const {
    // 判据必须**完整**：只有「Ptr 通道 + 类型是内置 string」才返回；
    // 其余（含「Ptr 但不是 string」，如 record 指针）一律抛 —— 禁止静默按 string 转型
    if (kind == Kind::Ptr && type_ == &meta::kBuiltinString)
        return static_cast<GcString*>(v.p);
    throwReadMismatch(type_, "string");
}

// A2/A3：动态 Any 的首次定型 + 后续 kind/type 固定（design §4.1 / §7）
void any_store(Any& dst, const Any& src) {
    if (dst.type_ && (dst.type_ != src.type_ || dst.kind != src.kind)) {
        const std::string oldName  = dst.type_->name ? dst.type_->name : "";
        const std::string newName  = src.type_ && src.type_->name ? src.type_->name : "";
        const std::string msg = "'Any' already holds '" + oldName
                              + "', cannot store '" + newName + "'";
        throw make_type_error(msg.c_str());
    }
    dst = src;
}

// 运行期 type_of（规范 §10.3：由值探类型；Phase 8 的值形态 = Any）
// 未定型/未知 Any ⇒ 静态 kUnknownTypeInfo（design §7：不静默合成、不崩）
Type type_of(const Any& v) { return Type{v.type_ ? v.type_ : &kUnknownTypeInfo}; }

// feature-21 P8（P0-3 / P1-4）：公共 TypeInfo 查找入口（一个查找逻辑、两个入口）
const meta::TypeInfo* typeInfoOf(std::string_view name) {
    const meta::TypeInfo* ti = typeByName(name);
    if (ti) return ti;
    // Debug：标准 assert（<cassert>；**不依赖**项目自定义宏）；Release：返回静态未知条目（不静默合成、不崩）
#ifndef NDEBUG
    assert(false && "Any packing site not collected");
#endif
    return &kUnknownTypeInfo;
}

// K6：`Any::type()`（plan v7:190-191）。`type_` 在首次定型后恒非空 ⇒ 返回 `Type{type_}` 即句柄视图
Type Any::type() const { return Type{type_}; }

} // namespace aura_rt::reflect
