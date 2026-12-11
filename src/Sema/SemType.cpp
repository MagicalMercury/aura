#include "SemType.h"
#include <algorithm>
#include <sstream>

namespace Aura {

// ============================================================
// ErrorSemType
// ============================================================
bool ErrorSemType::equals(const SemType& other) const {
    return dynamic_cast<const ErrorSemType*>(&other) != nullptr;
}
std::unique_ptr<SemType> ErrorSemType::clone() const { return make(); }

// ============================================================
// PrimSemType
// ============================================================
bool PrimSemType::equals(const SemType& other) const {
    auto* o = dynamic_cast<const PrimSemType*>(&other);
    return o && o->kind == kind;
}
std::string PrimSemType::toString() const {
    switch (kind) {
    case Int:    return "int";
    case Float:  return "float";
    case Bool:   return "bool";
    case String: return "string";
    }
    return "???";
}
std::unique_ptr<SemType> PrimSemType::clone() const {
    return std::make_unique<PrimSemType>(kind);
}

// ============================================================
// NoneSemType
// ============================================================
bool NoneSemType::equals(const SemType& other) const {
    return dynamic_cast<const NoneSemType*>(&other) != nullptr;
}
std::unique_ptr<SemType> NoneSemType::clone() const { return make(); }

// ============================================================
// RecordSemType
// ============================================================
bool RecordSemType::equals(const SemType& other) const {
    auto* o = dynamic_cast<const RecordSemType*>(&other);
    if (!o) return false;
    if (isTuple != o->isTuple) return false;
    if (fields.size() != o->fields.size()) return false;
    // 结构等价：字段名和类型匹配，忽略顺序
    for (auto& f : fields) {
        auto it = std::find_if(o->fields.begin(), o->fields.end(),
            [&](const RecordFieldSem& of) {
                return of.name == f.name && typeEquals(f.type, of.type);
            });
        if (it == o->fields.end()) return false;
    }
    return true;
}
std::string RecordSemType::toString() const {
    std::ostringstream oss;
    if (isTuple) {
        // 元组：(t0, t1, ...)（位置字段无字段名）
        oss << "(";
        for (size_t i = 0; i < fields.size(); ++i) {
            if (i > 0) oss << ", ";
            oss << (fields[i].type ? fields[i].type->toString() : "?");
        }
        oss << ")";
        return oss.str();
    }
    oss << "{ ";
    for (size_t i = 0; i < fields.size(); ++i) {
        if (i > 0) oss << ", ";
        oss << fields[i].name << ": " << (fields[i].type ? fields[i].type->toString() : "?");
    }
    oss << " }";
    return oss.str();
}
std::unique_ptr<SemType> RecordSemType::clone() const {
    auto n = std::make_unique<RecordSemType>();
    n->canonicalName = canonicalName;
    n->isTuple = isTuple;
    for (auto& f : fields) {
        n->fields.push_back({f.name, f.type ? f.type->clone() : nullptr});
    }
    return n;
}

// ============================================================
// UnionSemType
// ============================================================
bool UnionSemType::equals(const SemType& other) const {
    auto* o = dynamic_cast<const UnionSemType*>(&other);
    if (!o) return false;
    if (variants.size() != o->variants.size()) return false;
    for (size_t i = 0; i < variants.size(); ++i) {
        if (!typeEquals(variants[i], o->variants[i])) return false;
    }
    return true;
}
std::string UnionSemType::toString() const {
    std::ostringstream oss;
    for (size_t i = 0; i < variants.size(); ++i) {
        if (i > 0) oss << " | ";
        oss << (variants[i] ? variants[i]->toString() : "?");
    }
    return oss.str();
}
std::unique_ptr<SemType> UnionSemType::clone() const {
    auto n = std::make_unique<UnionSemType>();
    for (auto& v : variants) {
        n->variants.push_back(v ? v->clone() : nullptr);
    }
    return n;
}

// ============================================================
// EnumSemType
// ============================================================
// ⚠️ 与 Record/Union 的【结构等价】不同：enum 按【类型名身份】判等。
//    理由：裁定 B 要求「同 enum 内显式值互不相同」+ 裁定 7 要求「按 variant 身份相等」，
//    若 A、B 两个 enum 因变体表结构相同而被判为同一类型，则 `A.X == B.X` 会静默通过。
// 🔴 F-1：L5 允许跨模块**类型标注** ⇒ 两个模块各自声明 `enum type Color` 后，别名导入的一方
//    若只比裸名会被判为同一类型 ⇒ `Color.Red == math.Color.Red` 静默通过。故判据 = 限定名 + 名字。
bool EnumSemType::equals(const SemType& other) const {
    auto* o = dynamic_cast<const EnumSemType*>(&other);
    if (!o) return false;
    // 模块限定名 + 名字（结构由声明期校验保证；declModule 空串 = 本模块）
    return declModule == o->declModule && name == o->name;
}
std::string EnumSemType::toString() const {
    return "enum " + name;
}
std::unique_ptr<SemType> EnumSemType::clone() const {
    auto n = std::make_unique<EnumSemType>();
    n->name = name;
    n->canonicalName = canonicalName;
    n->declModule = declModule;                        // F-1：限定名随 clone 走（跨模块导入靠它）
    n->plainInt = plainInt;
    if (bindingType) n->bindingType = bindingType->clone();
    for (auto& v : variants) {
        EnumVariantSem nv;
        nv.name = v.name;
        nv.hasExplicitValue = v.hasExplicitValue;
        nv.intValue = v.intValue;
        nv.valueExpr = v.valueExpr;                       // AST 指针，生命周期由 Program 保证
        if (v.valueType) nv.valueType = v.valueType->clone();
        n->variants.push_back(std::move(nv));
    }
    return n;
}

// ============================================================
// AnySemType（feature-21 P8，A1/A2）
// ============================================================
bool AnySemType::equals(const SemType& other) const {
    auto* o = dynamic_cast<const AnySemType*>(&other);
    if (!o) return false;
    if (!inner || !o->inner) return !inner && !o->inner;   // 都空 ⇒ 等；一空一非空 ⇒ 不等
    return inner->equals(*o->inner);
}
std::string AnySemType::toString() const { return inner ? ("Any<" + inner->toString() + ">") : "Any"; }
std::unique_ptr<SemType> AnySemType::clone() const {
    auto n = std::make_unique<AnySemType>();
    if (inner) n->inner = inner->clone();
    return n;
}

// ============================================================
// ListSemType
// ============================================================
bool ListSemType::equals(const SemType& other) const {
    auto* o = dynamic_cast<const ListSemType*>(&other);
    return o && typeEquals(elementType, o->elementType);
}
std::string ListSemType::toString() const {
    return "[" + (elementType ? elementType->toString() : "?") + "]";
}
std::unique_ptr<SemType> ListSemType::clone() const {
    auto n = std::make_unique<ListSemType>();
    n->elementType = elementType ? elementType->clone() : nullptr;
    return n;
}

// ============================================================
// FuncSemType
// ============================================================
bool FuncSemType::equals(const SemType& other) const {
    auto* o = dynamic_cast<const FuncSemType*>(&other);
    if (!o) return false;
    if (throws != o->throws) return false;
    if (paramTypes.size() != o->paramTypes.size()) return false;
    for (size_t i = 0; i < paramTypes.size(); ++i) {
        if (!typeEquals(paramTypes[i], o->paramTypes[i])) return false;
    }
    return typeEquals(returnType, o->returnType);
}
std::string FuncSemType::toString() const {
    std::ostringstream oss;
    oss << "(";
    for (size_t i = 0; i < paramTypes.size(); ++i) {
        if (i > 0) oss << ", ";
        oss << (paramTypes[i] ? paramTypes[i]->toString() : "?");
    }
    oss << ") -> " << (returnType ? returnType->toString() : "?");
    if (throws) oss << " throws";
    return oss.str();
}
std::unique_ptr<SemType> FuncSemType::clone() const {
    auto n = std::make_unique<FuncSemType>();
    for (auto& p : paramTypes) {
        n->paramTypes.push_back(p ? p->clone() : nullptr);
    }
    n->returnType = returnType ? returnType->clone() : nullptr;
    n->throws = throws;
    // feature-21 Phase 7（S4）：where 必须随 clone 带走（返回边界挂接 → 调用点检查链）
    n->where = where;
    return n;
}

// ============================================================
// InterfaceSemType
// ============================================================
bool InterfaceSemType::equals(const SemType& other) const {
    auto* o = dynamic_cast<const InterfaceSemType*>(&other);
    if (!o) return false;
    if (methods.size() != o->methods.size()) return false;
    // 结构等价：方法名和签名匹配
    for (auto& m : methods) {
        auto it = std::find_if(o->methods.begin(), o->methods.end(),
            [&](const MethodSig& om) {
                if (om.name != m.name) return false;
                if (om.throws != m.throws) return false;
                if (om.paramTypes.size() != m.paramTypes.size()) return false;
                for (size_t i = 0; i < m.paramTypes.size(); ++i) {
                    if (!typeEquals(m.paramTypes[i], om.paramTypes[i])) return false;
                }
                return typeEquals(m.returnType, om.returnType);
            });
        if (it == o->methods.end()) return false;
    }
    return true;
}
std::string InterfaceSemType::toString() const {
    std::string s = "interface " + name;
    if (!typeArgs.empty()) {
        s += "<";
        for (size_t i = 0; i < typeArgs.size(); ++i) {
            if (i > 0) s += ", ";
            s += typeArgs[i] ? typeArgs[i]->toString() : "?";
        }
        s += ">";
    }
    return s;
}
std::unique_ptr<SemType> InterfaceSemType::clone() const {
    auto n = std::make_unique<InterfaceSemType>();
    n->name = name;
    for (auto& a : typeArgs)
        n->typeArgs.push_back(a ? a->clone() : nullptr);
    for (auto& m : methods) {
        MethodSig ms;
        ms.name = m.name;
        for (auto& p : m.paramTypes) {
            ms.paramTypes.push_back(p ? p->clone() : nullptr);
        }
        ms.returnType = m.returnType ? m.returnType->clone() : nullptr;
        ms.throws = m.throws;
        n->methods.push_back(std::move(ms));
    }
    return n;
}

// ============================================================
// GenericSemType
// ============================================================
bool GenericSemType::equals(const SemType& other) const {
    auto* o = dynamic_cast<const GenericSemType*>(&other);
    if (!o || o->name != name) return false;
    // P0.5 精确化：两者均解析出具体 C++ 名时（Iterator<int32_t> vs Iterator<std::string>）
    // 必须比较 resolvedName，防止同名不同实参的类型混淆；
    // 任一未解析（泛型形参 T）时退化为只比 name（泛型函数体内行为不变）
    if (!resolvedName.empty() && !o->resolvedName.empty())
        return resolvedName == o->resolvedName;
    return true;
}
std::string GenericSemType::toString() const {
    if (!resolvedName.empty()) return resolvedName;
    return "<" + name + ">";
}
std::unique_ptr<SemType> GenericSemType::clone() const {
    auto n = std::make_unique<GenericSemType>();
    n->name = name;
    n->resolvedName = resolvedName;
    n->isBuiltinConcrete = isBuiltinConcrete;   // bug-136 根治：派生事实必须随 clone 走
    return n;
}

// ============================================================
// IterSemType
// ============================================================
bool IterSemType::equals(const SemType& other) const {
    auto* o = dynamic_cast<const IterSemType*>(&other);
    return o && typeEquals(elementType, o->elementType);
}
std::unique_ptr<SemType> IterSemType::clone() const {
    return make(elementType ? elementType->clone() : nullptr);
}

// ============================================================
// OptionalSemType
// ============================================================
bool OptionalSemType::equals(const SemType& other) const {
    auto* o = dynamic_cast<const OptionalSemType*>(&other);
    return o && typeEquals(elementType, o->elementType);
}
std::unique_ptr<SemType> OptionalSemType::clone() const {
    return make(elementType ? elementType->clone() : nullptr);
}

} // namespace Aura
