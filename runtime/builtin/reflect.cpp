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
#include <string>
#include <string_view>

namespace aura_rt::reflect {

namespace {
// K1/M11：**内建类型静态表**。`kTypeTable` 只收用户声明类型（`CodeGen.cpp:798-799` 明示
// 「内建/容器类型不收集」）⇒ v4 的 `Type{nullptr,"int"}` 永远构造不出、`type_equal` 的 strcmp 分支是死代码。
// 此处 4 条 `meta::TypeInfo`（kind：int/float/bool = `Prim`，string = `Str`），其余字段 nullptr/0；
// `reflect.type("int")` 先查这张表。
const meta::TypeInfo kBuiltinInt    = { "int",    static_cast<uint32_t>(meta::TypeKindBits::Prim),
                                        nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u };
const meta::TypeInfo kBuiltinFloat  = { "float",  static_cast<uint32_t>(meta::TypeKindBits::Prim),
                                        nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u };
const meta::TypeInfo kBuiltinBool   = { "bool",   static_cast<uint32_t>(meta::TypeKindBits::Prim),
                                        nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u };
const meta::TypeInfo kBuiltinString = { "string", static_cast<uint32_t>(meta::TypeKindBits::Str),
                                        nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u };
struct BuiltinTypeRow { const char* name; const meta::TypeInfo* info; };
const BuiltinTypeRow kBuiltinTypes[] = {
    { "int", &kBuiltinInt }, { "float", &kBuiltinFloat },
    { "bool", &kBuiltinBool }, { "string", &kBuiltinString },
};

// M3：**必须识别 bit10**（`#type` 合成记录），否则 `#type` 视图的 `kind()` 会误落到 "prim"；
// 位置在 bit11（Fun）之后、Record 之前。Y4：两位都走 `meta::TypeKindBits` 枚举（不再裸 `1u << N`）
const char* kindNameOf(const meta::TypeInfo* info) {
    if (!info) return "unknown";
    const uint32_t k = static_cast<uint32_t>(info->kind);
    if (k & static_cast<uint32_t>(meta::TypeKindBits::Fun))         return "fun";
    if (k & static_cast<uint32_t>(meta::TypeKindBits::CompileTime)) return "type";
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
    for (uint32_t i = 0; i < meta::kTypeCount; ++i) {
        const meta::TypeInfo* ti = meta::kTypeTable + i;
        if (ti->name && n == ti->name) return ti;
    }
    return nullptr;
}
// ⚠️ P5-7 实测：`meta::symbolByIndex` 只由生成码定义（`MetaEmit.cpp:295`），且**不能**在
//    `reflect_tables.cpp` 里 weak 兜底——PE/MinGW 下 weak 函数的函数体直连本 TU 的 weak 表，
//    测试文件的强定义进不去（3 个用例实测失败）。故此处用 2 行同义内联查表：
//    它 **extern 引用** `meta::kSymbolTable`/`kSymbolCount`，链接器可正确解析到测试强定义。
const meta::SymbolInfo* symbolAt(uint32_t i) {
    return i < meta::kSymbolCount ? meta::kSymbolTable + i : nullptr;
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

GcString* Entry::name() const {
    if (indexKind == 0) { const meta::SymbolInfo* s = symbolAt(index); return GcString::make(s && s->name ? s->name : ""); }
    if (index >= meta::kTypeCount) return GcString::make("");            // Y7：越界保护（与 invoke 对称）
    const meta::TypeInfo* t = meta::kTypeTable + index;
    return GcString::make(t->name ? t->name : "");
}
GcString* Entry::kind() const {
    if (indexKind == 1) {
        if (index >= meta::kTypeCount) return GcString::make("");        // Y7
        return GcString::make(kindNameOf(&meta::kTypeTable[index]));     // M5：复用位映射（type/interface/#type/record/enum…）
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
    // M6：method 条目需要接收者（`materialize(recvOrNull)` 的非空分支）——5b 不支持，
    //     显式报 Error，而不是让它落进「物化失败」的笼统分支
    if (sym->kind == meta::SymbolKind::Method)
        throw make_type_error("reflect.invoke: method entries need a receiver (not supported in 5b)");
    const uint32_t argc = args ? static_cast<uint32_t>(args->length) : 0;
    constexpr size_t kMaxInvokeArgs = 16;              // 5b 实参上限（无现成常量）
    if (argc > kMaxInvokeArgs) throw make_type_error("reflect.invoke: too many arguments");
    CallArg argv[kMaxInvokeArgs]{};
    for (uint32_t i = 0; i < argc; ++i) {
        // K6 ②：禁止「未知类型」的 Any 进 invoke（原稿 §10.2）
        if (!(*args)[i].type_)
            throw make_type_error("reflect.invoke: Any without a known type is forbidden");
        argv[i] = CallArg::of((*args)[i].asInt);   // R3：`Array<T>` 只有 operator[]（array.h:172-173），无 data()
    }
    CallableErased* e = sym->materialize(nullptr);
    if (!e) throw make_type_error("reflect.invoke: materialize returned null");
    const CallArg result = e->invokeErased(e, argv, argc);   // CallArg(CallableErased*, const CallArg*, size_t)（callable.h:136）
    if (result.kind != CallArg::Kind::I64)             // Y8：5b 结果仅 int（CallArg::Kind 见 callable.h:114）
        throw make_type_error("reflect.invoke: non-int result is not supported in 5b");
    Any r;
    r.type_ = &kBuiltinInt;                            // K6 ③：结果也是可推断类型（int）
    r.asInt = result.v.i;
    return r;
}
Any call(GcString* owner, GcString* member, const Array<Any>* args) {
    if (!owner || !member) throw make_type_error("reflect.call: null owner/member");
    const std::string full = std::string(owner->view()) + "." + std::string(member->view());
    for (uint32_t i = 0; i < meta::kSymbolCount; ++i) {
        const meta::SymbolInfo* s = symbolAt(i);
        if (s && s->name && full == s->name) return invoke(Entry{0, i}, args);
    }
    // R6：`make_type_error` 只有 `const char*` / `GcString*` 两个重载（error.h:37-44）⇒ 先拼 std::string 再传 c_str()
    const std::string msg = std::string("reflect.call: symbol not found: ") + full;
    throw make_type_error(msg.c_str());
}

// K6：`Any::type()`（plan v7:190-191）。5b 的 `type_` 恒非空（约束②）⇒ 返回 `Type{type_}` 即句柄视图
Type Any::type() const { return Type{type_}; }

} // namespace aura_rt::reflect
