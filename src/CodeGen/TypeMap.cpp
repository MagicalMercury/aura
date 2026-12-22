#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgStmtEmitter.h"
#include "CgExprEmitter.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"   // feature-20 批 3：mapSemType 的 EnumSemType 防御分支（完整类型）
#include <algorithm>           // bug-150：unionVariantCppType 的 tParams 作用域查找

namespace Aura {

// ============================================================
// 类型名注册
// ============================================================

void CgTypeSystem::registerTypeName(const std::string& auraName, bool isHeap) {
    C.types.registeredTypes_[auraName] = isHeap;
}

bool CgTypeSystem::isValueType(const std::string& auraName) const {
    // 先查 BuiltinRegistry
    if (auto* ti = Aura::BuiltinRegistry::get().findType(auraName))
        return !ti->isHeap;
    const auto it = C.types.registeredTypes_.find(auraName);
    if (it == C.types.registeredTypes_.end()) return false;
    return !it->second;
}

bool CgTypeSystem::isHeapType(const std::string& auraName) const {
    // 先查 BuiltinRegistry
    if (auto* ti = Aura::BuiltinRegistry::get().findType(auraName))
        return ti->isHeap;
    auto it = C.types.registeredTypes_.find(auraName);
    if (it == C.types.registeredTypes_.end()) return false;
    return it->second;
}

// ============================================================
// 批 10（bug-192，L1）：接口视图的 GC 装箱容器名 —— 从视图 C++ 名**机械推导**。
//
// 形如 `<View>Box`（无泛型实参）/ `<View>Box<Args...>`（泛型接口）：
//   `Node`               → `NodeBox`
//   `aura_mod_x::Shape`  → `aura_mod_x::ShapeBox`     （跨模块：box 生成在依赖模块 header）
//   `Comparable<Point*>` → `ComparableBox<Point*>`
//   `lib::Shape<Pt*>`    → `lib::ShapeBox<Pt*>`       （别名 import）
//
// ⚠️ 推导规则必须与**生成侧**（DeclGen.cpp 的 `genInterfaceDecl`：`name + "Box"`，
//    其中 `name` 恒为裸视图名 / 模板名，不带实参）严格互逆 —— 任一方改规则都要同步。
// ⚠️ 为什么不能简单 `cppTy + "Box"`：泛型接口的视图名带实参（`Comparable<Point*>`），
//    直接拼会产出 `Comparable<Point*>Box` —— 坏 C++。
// ============================================================
std::string CgTypeSystem::ifaceViewBoxName(const std::string& viewCpp) {
    if (viewCpp.empty()) return "";
    const auto lt = viewCpp.find('<');
    if (lt == std::string::npos) return viewCpp + "Box";
    return viewCpp.substr(0, lt) + "Box" + viewCpp.substr(lt);
}

// 视图判据 + 容器名：**非视图 ⇒ ""**（消费点据此走既有分支 ⇒ 非视图形态零漂移）。
//
// ⚠️ 这里**不能**直接用 `isIfaceViewTypeName` —— 它对**内置接口**也返回 true
//   （`aura_rt::Stringer` / `aura_rt::Comparable<T>` / `aura_rt::Iterator<T>`，
//    见本文件的 17/19 前缀判定 + auraiInterfaces 循环）。内置接口的视图 struct 是
//    runtime **手写**的，**不经 `genInterfaceDecl`** ⇒ 它们的 box 也只能手写在 runtime。
//
//   · 批 10（bug-192）当时**整段排除** `aura_rt::` 前缀（那时确实没有 box，放行会产出
//     不存在的类型 —— 比原 bug 更难懂）；
//   · **批 11（bug-193）已给这三个内置视图手写 box**：
//       `runtime/builtin/interfaces.h` 的 `StringerBox` / `ComparableBox<T>`、
//       `runtime/builtin/iterator.h` 的 `IteratorBox<T>`
//     ⇒ 现在**精确放行这三个名**；其它 `aura_rt::` 前缀（若将来新增内置视图）仍返回 ""。
namespace {
// 三个内置接口视图的 C++ 名判定（**白名单，只有这三个有 box**）。
//   `Stringer` 精确等；`Comparable<` / `Iterator<` 前缀匹配（模板实例形如
//   `aura_rt::Comparable<Point*>`）。
// ⚠️ 不许放宽成「任意 aura_rt:: 前缀」—— 新增内置视图必须先手写对应 `<View>Box`
//    才能加进这个白名单（否则会产出不存在的类型）。
bool isBuiltinIfaceViewCpp(const std::string& t) {
    if (t.rfind("aura_rt::", 0) != 0) return false;
    const std::string rest = t.substr(9);   // 9 = strlen("aura_rt::")
    return rest == "Stringer"
        || rest.rfind("Comparable<", 0) == 0
        || rest.rfind("Iterator<", 0) == 0;
}
} // namespace

std::string CgTypeSystem::ifaceViewBoxCppOf(const std::string& cppType) const {
    if (cppType.empty()) return "";
    // 批 11（bug-193）：内置接口视图现在有手写 box（见上）⇒ 精确放行白名单；
    //   其余 `aura_rt::` 前缀仍返回 ""（对**未知**内置名的保守排除继续有效）。
    if (cppType.rfind("aura_rt::", 0) == 0)
        return isBuiltinIfaceViewCpp(cppType) ? ifaceViewBoxName(cppType) : "";
    // ① 本模块接口：视图由 genInterfaceDecl 生成 ⇒ box 紧随其后生成。
    for (auto& in : C.types.interfaceNames_) {
        if (cppType == in || cppType.rfind(in + "<", 0) == 0)
            return ifaceViewBoxName(cppType);
    }
    // ② 跨模块导入接口：视图生成在依赖模块的 header 里 ⇒ box 也在那儿（名字同推导）。
    if (isImportedIfaceViewTypeName(cppType)) return ifaceViewBoxName(cppType);
    return "";
}

bool CgTypeSystem::isGcPointerType(const std::string& cppType) {
    if (cppType.empty() || cppType.back() != '*') return false;
    if (cppType == "int32_t*" || cppType == "double*" || cppType == "bool*")
        return false;
    if (cppType == "const char*") return false;
    if (cppType == "auto") return false;
    return true;
}

// P1：判定 C++ 类型名是否为接口视图类型
//   - 内置 Iterator<T>（aura_rt::Iterator<...>）
//   - 用户接口名 / 内置接口名（Stringer / Comparable<...> / Greetable 等）
// 视图是值类型（{ 方法Fn, self }），非 GC 指针；record 字段含视图时注册 self 子偏移
bool CgTypeSystem::isIfaceViewTypeName(const std::string& cppType) const {
    // 内置接口的 C++ 形态带 aura_rt:: 命名空间（定义在 runtime 公共头）：
    //   - Iterator<T>   → aura_rt::Iterator<T>（builtin/iterator.h）
    //   - Stringer      → aura_rt::Stringer（builtin/interfaces.h）
    //   - Comparable<T> → aura_rt::Comparable<T>（builtin/interfaces.h）
    // bug-85（方案 B3）：三者统一，均以 aura_rt:: 前缀 + 可选 "<" 判定。
    if (cppType.rfind("aura_rt::Iterator<", 0) == 0) return true;
    // ⚠️ 长度常量必须 = 前缀串的【实际字符数】（否则越界/误判）：
    //   "aura_rt::Stringer"   = 17（aura_rt:: 9 + Stringer 8）
    //   "aura_rt::Comparable" = 19（aura_rt:: 9 + Comparable 10）
    //   裸名（size == 前缀长）→ 命中；带实参（如 aura_rt::Comparable<Point>）
    //   → 下一字符必为 '<' → 命中；否则（如 aura_rt::StringerXxx）→ 不命中。
    // bug-85 修复（2026-09-18）：原写 18/20（各多 1），使裸名走 `cppType[N]` 越界
    // → libstdc++ _GLIBCXX_ASSERTIONS 下 basic_string::operator[] 断言 abort
    //（现象：单测在 InterfaceDefaultMethod* 处进程崩溃，非普通失败）。
    if (cppType.rfind("aura_rt::Stringer", 0) == 0
        && (cppType.size() == 17 || cppType[17] == '<'))
        return true;
    if (cppType.rfind("aura_rt::Comparable", 0) == 0
        && (cppType.size() == 19 || cppType[19] == '<'))
        return true;
    for (auto& in : C.types.interfaceNames_) {
        if (cppType == in || cppType.rfind(in + "<", 0) == 0) return true;
    }
    // 内置接口（interfaces.aurai：Stringer/Comparable）不在 C.types.interfaceNames_（仅 program.decls 收集）
    for (auto& i : BuiltinRegistry::get().auraiInterfaces()) {
        const std::string& in = i->name;
        if (in == "Iterator" || in == "Stringer" || in == "Comparable") continue;  // 已在上方处理
        if (cppType == in || cppType.rfind(in + "<", 0) == 0) return true;
    }
    // bug-147 遗留（接口类型名·L3）：**跨模块接口**的值视图名 `aura_mod_<mod>::<Iface>`。
    //   实现放 CodeGen.cpp —— 那里**且仅那里**持有 `ModuleExports` 完整定义（只在本文件
    //   查导出表会因前向声明而编译失败，与 `importedTypeCppName` 同一理由）。
    if (isImportedIfaceViewTypeName(cppType)) return true;
    return false;
}

// bug-147 遗留（接口类型名·L3）：带命名空间前缀的**接口**标注判定 —— 实现放 CodeGen.cpp
//   （那里**且仅那里**持有 `ModuleExports` 完整定义，与 `importedTypeCppName` 同一理由）。

// ============================================================
// 类型映射（plan §4.1）
// ============================================================

// bug-173（feature-21 P8 A1 返回位特化）：返回类型的**唯一**映射入口。
//   依据 plan/reflect-any-design.md §2.1：
//     「genLet / 形参绑定 / **返回位**：若 SemType 是 AnySemType 且 inner 非空
//       ⇒ 直接用 mapSemType(*inner) 的类型渲染，**不生成 Any 包装**」
//   ⇒ `fun f() -> Any { return 5 }` 生成 `int32_t f()`；`let r = f()` 的 r 静态类型
//   是 `Any{int}`（Sema 未改签名），CodeGen 读取面走 genAnyBoxing 重新装箱后调
//   `as_int()`（ExprMethodCall.cpp:204-220 的既有 A1 局部通道），语义不变、零运行期 Any。
//   inner 空（推断不出 / 多 return 类型不一致 / 含未绑定泛型）⇒ 动态 Any（A2），
//   保持 `mapType` 的 `aura_rt::reflect::Any`，与改造前逐字一致。
//   ⚠️ **不要**把这个判据推广到 mapType 本体：形参 / let / 字段各有既定 A1 路径
//      （StmtLet.cpp:223-235 等），在这里一把梭会同时改掉它们的边界行为。
std::string CgTypeSystem::mapReturnTypeCpp(const TypeExpr* type) {
    if (!type) return "void";
    if (type->inferredType) {
        if (auto* a = dynamic_cast<const AnySemType*>(type->inferredType))
            if (a->inner) return mapSemType(*a->inner);
    }
    return mapType(*type);
}

std::string CgTypeSystem::mapType(const TypeExpr& type) {
    if (auto* n = dynamic_cast<const NamedType*>(&type)) {
        // 泛型接口适配器上下文（C.types.ifaceTypeMap_ 非空）：裸泛型形参名（如 Optional<T> 的 T，
        // TypeParser 将其解析为 NamedType）→ 替换为具体实参类型（tmap 值为完整 C++ 类型，
        // 如 "Point*"）。仅裸名（无 typeArgs）短路；Name<T> 走下方实例化路径，内部实参经
        // mapType 递归时同样查 C.types.ifaceTypeMap_ → 容器/复合类型内嵌 T 被递归代换
        if (n->typeArgs.empty()) {
            if (auto it = C.types.ifaceTypeMap_.find(n->name); it != C.types.ifaceTypeMap_.end()) return it->second;
            // M3：默认参数闭包物化——调用点补默认实参时裸泛型名（如闭包参数 x: T
            // 的 T，TypeParser 解析为 NamedType）已物化为具体类型 → 直接返回
            if (auto mit = C.syms.defaultArgMaterializedTypes_.find(n->name); mit != C.syms.defaultArgMaterializedTypes_.end()) return mit->second;
        }
        // 有命名空间前缀时，先查全限定名（如 "sync.Channel"）是否在 BuiltinRegistry
        // 命中则直接取 cppType 并注入模板参数，避免后续 mapNamedType 只解析短名 "Channel"
        if (!n->namespacePrefix.empty()) {
            std::string fullName;
            for (auto& ns : n->namespacePrefix) fullName += ns + ".";
            fullName += n->name;
            if (auto* ti = BuiltinRegistry::get().findType(fullName)) {
                std::string cpp = ti->cppType;  // e.g. "aura_rt::ThreadChannel*"
                if (!n->typeArgs.empty()) {
                    bool hasStar = !cpp.empty() && cpp.back() == '*';
                    if (hasStar) cpp.pop_back();
                    cpp += '<';
                    for (size_t i = 0; i < n->typeArgs.size(); ++i) {
                        if (i > 0) cpp += ", ";
                        cpp += n->typeArgs[i] ? mapType(*n->typeArgs[i]) : "???";
                    }
                    cpp += '>';
                    if (hasStar) cpp += '*';
                }
                return cpp;
            }
        }

        // 🔴 批 6（B2）：导入 enum 标注的**惰性装填**（change.md §4.9.4-L18）。
        //   本函数是「Aura 标注 → C++ 类型名」的唯一出口，也是下列 `*` 判定的消费点；
        //   函数体内的 `let x: a.Color = …` 标注不在 `generate()` 第一遍的可达范围内
        //   （体在生成期才遍历）⇒ 就地装填（幂等、窄守卫：仅带命名空间前缀的 enum 标注生效）。
        //   本地 enum 走 `C.types.registeredTypes_`（第一遍 `TypeDecl`，非堆）⇒ 行为逐字不变。
        if (auto* en = dynamic_cast<const EnumSemType*>(n->inferredType))
            C.decls->registerImportedEnumAnnotation(*n, *en);

        // bug-215 ①（同裸名不同模块接口 · 非别名+别名同存）：限定拼写 `alias.Name` 的
        //   目标模块由前缀唯一确定，基名**不得**再经 mapNamedType 的「非别名 import 裸名
        //   归属」被翻译成另一个模块的同名类型（实测 `import "a.aura"` 与
        //   `import "b.aura" as b` 同有 Shape 时，`let s: b.Shape` 会拼出
        //   `b::aura_mod_a::Shape` 坏 C++）。前缀直接命中某 import 且该模块导出同名类型时，
        //   基名用本地名，后续 `*` / 前缀判据逐字不变（无同名冲突的既有产物零漂移）。
        bool qualifiedImported = false;
        if (!n->namespacePrefix.empty()) {
            std::string auraFull, cppFull;
            for (auto& ns : n->namespacePrefix) {
                auraFull += ns + ".";
                cppFull += ns + "::";
            }
            auraFull += n->name;
            cppFull += n->name;
            for (const auto& imp : C.mod.imports_) {
                if (imp.isBuiltin) continue;
                const bool hit = (!imp.alias.empty() && auraFull == imp.alias + "." + n->name)
                    || (!imp.nsName.empty() && cppFull == imp.nsName + "::" + n->name)
                    || (!imp.modName.empty() && auraFull == imp.modName + "." + n->name);
                if (!hit) continue;
                if (C.env->exportedTypeFromPath(imp.path, n->name)) qualifiedImported = true;
                break;
            }
        }
        std::string base = qualifiedImported ? n->name : mapNamedType(n->name);
        if (!n->typeArgs.empty()) {
            bool hadStar = base.size() > 1 && base.back() == '*';
            if (hadStar) base.pop_back();
            base += '<';
            for (size_t i = 0; i < n->typeArgs.size(); ++i) {
                if (i > 0) base += ", ";
                base += n->typeArgs[i] ? mapType(*n->typeArgs[i]) : "???";
            }
            base += '>';
            if (hadStar) base += '*';
        }
        // 命名空间前缀：math.Pair → math::Pair
        // 注意：sync 是伪模块名（sync.Mutex/RWMutex/Once），
        // BuiltinRegistry 已注册为 aura_rt::Mutex* 等，无需加 sync:: 前缀
        if (!n->namespacePrefix.empty()) {
            // sync 伪命名空间：跳过，不加前缀
            bool isSyncBuiltin = (n->namespacePrefix.size() == 1
                                  && n->namespacePrefix[0] == "sync"
                                  && base.find("aura_rt::") == 0);
            if (!isSyncBuiltin) {
                std::string prefix;
                for (auto& ns : n->namespacePrefix)
                    prefix += ns + "::";
                // 跨模块类型都是堆指针，若 base 不是以 * 结尾则追加
                // 🔴 批 6（B2）**例外**：跨模块（导入）**enum** 是**值类型**（§4.4-⑪：
                //   壳 struct 非 GcObject、零分配）⇒ 与本地 enum 同路径：**不补 `*`**。
                //   判据 = `importedEnumNames_`（源码限定名，如 `a.Color`；由 Sema 回填在
                //   本标注节点上的 `EnumSemType` 装填）。放行补 `*` 的后果实测 = 值被当指针：
                //   `a::Color* c_raw = a::get_red();`（`g++` 报 cannot convert 'Color' to 'Color*'）。
                // bug-147 遗留（接口类型名·L3）**同款例外**：跨模块**接口**也是值视图
                //   （`ns::Shape` = { 方法Fn..., GcObject* self }），补 `*` 会生成
                //   `Shape* s_raw = p.get();`（g++ `cannot convert 'Pt*' to 'Shape*'`）。
                // feature-24 批 5（B7）：非 record 导入类型（enum/interface/类型别名：
                //   `using` 已含完整类型或值视图）不补 `*`；record 仍为堆指针。
                if (!base.empty() && base.back() != '*' && !C.decls->isImportedEnumTypeName(*n)
                    && !isImportedIfaceTypeName(*n) && !isImportedValueLikeTypeName(*n))
                    base += '*';
                if (base.find("aura_rt::") == 0) {
                    base.insert(std::string("aura_rt::").size(), prefix);
                } else {
                    base = prefix + base;
                }
            }
        }
        return base;
    }
    if (auto* tp = dynamic_cast<const TupleTypeExpr*>(&type)) {
        // 元组类型注解：现场合成 TupleN<elem...>*
        std::string cn = "aura_rt::Tuple" + std::to_string(tp->elementTypes.size()) + "<";
        for (size_t i = 0; i < tp->elementTypes.size(); ++i) {
            if (i > 0) cn += ", ";
            cn += tp->elementTypes[i] ? mapType(*tp->elementTypes[i]) : "void";
        }
        return cn + ">*";
    }
    if (auto* g = dynamic_cast<const GenericTypeRef*>(&type))
        return mapGenericRef(*g);
    if (auto* l = dynamic_cast<const ListType*>(&type)) {
        auto elem = l->elementType ? mapType(*l->elementType) : "???";
        return "aura_rt::Array<" + elem + ">*";
    }
    if (dynamic_cast<const RecordType*>(&type)) {
        return "/* inline record */ aura_rt::GcObject*";
    }
    if (auto* u = dynamic_cast<const UnionType*>(&type)) {
        // 批 C（C3，2026-12-14）：**先去重**（按 mapType 输出串，与声明真实 C++ 类型同口径）
        //   —— Sema 的 resolveType 已归一化（TypeResolver.cpp 的 union 分支），但 mapType 是
        //   AST 驱动、仍按 u->types 原样展开 ⇒ `let u: int | int = 1` 生成
        //   `aura_rt::ValueVariant<int, int>`（g++ 坏 C++：`conversion from 'int' to
        //   non-scalar type 'ValueVariant<int, int>' required`）。
        //   去重后：单成员 ⇒ 直接返回该 C++ 类型（等价单类型，非 Variant/非 Optional）；
        //   多成员 ⇒ 以去重后的列表继续既有流程（T|None 折叠 / 堆判定 / Variant 构造）。
        //   `variantAst` 与 `variantCpp` 平行（保留 AST 节点供下面既有的堆/内置泛型判定）。
        std::vector<std::string> variantCpp;
        std::vector<const TypeExpr*> variantAst;
        for (auto& v : u->types) {
            std::string c = v ? mapType(*v) : "???";
            bool dup = false;
            for (auto& e : variantCpp) if (e == c) { dup = true; break; }
            if (dup) continue;
            variantCpp.push_back(std::move(c));
            variantAst.push_back(v.get());
        }
        if (variantCpp.size() == 1) return variantCpp[0];
        // P3a：`T | None`（恰 2 变体、另一为堆类型）→ aura_rt::Optional<elem>*（与 Sema 折叠一致）
        // None 判定改用去重后的 C++ 串（`aura_rt::NoneType`）——与 Sema 去重后的
        //   `NoneSemType` 判定等价，且 `string | string | None` 这类重复形态也能折叠。
        if (variantCpp.size() == 2) {
            bool aIsNone = variantCpp[0] == "aura_rt::NoneType";
            bool bIsNone = variantCpp[1] == "aura_rt::NoneType";
            if (aIsNone != bIsNone) {
                const size_t otherIdx = aIsNone ? 1 : 0;
                const TypeExpr* other = variantAst[otherIdx];
                // 堆判定与 Sema unionVariantGcUnsafe 对齐：类型标注处无 SemType
                // （如 [int] | None 的 [int] 是 ListType），按 C++ 名回退（指针 = 堆）
                bool otherHeap = false;
                // 内置泛型模板（Optional/Iterator/channel 等，BuiltinPrim::Other）：
                // Sema 将它们物化为 GenericSemType，unionVariantGcUnsafe 恒 false →
                // resolveType 不折叠，保持 UnionSemType（Variant 路径）。CodeGen mapType
                // 必须一致，否则声明类型与 genUnionBoxing 初始化类型不匹配（u5/u12/u62）
                auto isBuiltinGenericNamed = [](const TypeExpr* t) {
                    if (auto* n = dynamic_cast<const NamedType*>(t)) {
                        auto* ti = BuiltinRegistry::get().findType(n->name);
                        return ti && ti->primKind == BuiltinPrim::Other;
                    }
                    return false;
                };
                if (other && other->inferredType) {
                    otherHeap = !dynamic_cast<const GenericSemType*>(other->inferredType)
                             && C.exprs->isHeapSemType(other->inferredType);
                } else if (other && isBuiltinGenericNamed(other)) {
                    otherHeap = false;   // 内置泛型变体不折叠
                } else if (other) {
                    std::string cpp = mapType(*other);
                    otherHeap = !cpp.empty() && cpp.back() == '*';
                }
                if (otherHeap)
                    return "aura_rt::Optional<" + variantCpp[otherIdx] + ">*";
            }
        }
        // P3b：含堆变体 → aura_rt::Variant<...>*（GC 堆封装）；全值 → aura_rt::ValueVariant<...>
        // （feature-05：全值联合弃用 std::variant → ValueVariant 值语义，static_assert
        //  编译期拒绝指针/接口视图变体误入值语义路径）
        // #42（bug-60 修正）：保守判堆的"未注册裸泛型名"检测——判据对象是 TypeExpr
        // 的 Aura 名而非 mapType 的 C++ 产物（"int32_t" 等内置 C++ 名不在以 Aura 名
        // 为 key 的 BuiltinRegistry 中：int→"int32_t" 查 findType("int32_t") 落空 →
        // 误判未注册 → 全值 Union（int|None）被误判堆 Variant → 声明/装箱形态分裂
        // 坏 C++）。Aura 名已注册（BuiltinRegistry / C.types.registeredTypes_ / C.types.interfaceNames_
        // / aurai 接口）即具体类型不判裸；错误类型名同样保守判堆（无害）。
        auto isBareAuraName = [this](const std::string& nm) -> bool {
            if (nm.empty()) return false;
            if (C.types.registeredTypes_.contains(nm)) return false;
            if (C.types.interfaceNames_.contains(nm)) return false;
            if (BuiltinRegistry::get().findType(nm)) return false;
            for (auto& ai : BuiltinRegistry::get().auraiInterfaces())
                if (ai->name == nm) return false;
            return true;
        };
        bool hasHeap = false;
        // C3：堆判定遍历去重后的 AST 节点（variantAst，与 variantCpp 平行）
        for (auto* v : variantAst) {
            if (!v) continue;
            bool heap = false;
            if (v->inferredType) {
                // 视图变体（Iterator/接口）也需堆 Variant 封装（self 子偏移扫描）
                heap = C.exprs->isUnionHeapVariant(v->inferredType);
            } else {
                // 无 SemType（如类型声明处）：按 C++ 名回退判断（指针类型 = 堆）
                std::string cpp = mapType(*v);
                heap = !cpp.empty() && cpp.back() == '*';
                // #42（bug-60 修正）：未绑定泛型变体（mapType 对未注册 Aura 名原样返回
                // 裸标识符的 <T>/T）→ 保守判堆（与 mapSemType 的 isHeapSemType
                // (GenericSemType)=true 对齐，split-brain 消除）。否则生成 by-value
                // std::variant<int32_t,T> → genParamBoxing 不命中（不认 std::variant）→
                // 调用点不装箱坏 C++；且 T 实例化为堆类型时 std::variant 内指针不可被
                // GC 追踪。判据用 TypeExpr 的 Aura 名（NamedType.name / GenericTypeRef），
                // 不用 mapType 的 C++ 产物——具体值类型变体（int→"int32_t"）Aura 名已
                // 注册不判裸（bug-60：此前 C++ 名查 Aura 注册表落空误伤全值 Union）。
                if (!heap) {
                    bool bareGeneric = false;
                    if (dynamic_cast<const GenericTypeRef*>(v)) {
                        bareGeneric = true;   // <T> 泛型引用即未绑定形态
                    } else if (auto* n = dynamic_cast<const NamedType*>(v)) {
                        bareGeneric = n->typeArgs.empty()
                                     && n->namespacePrefix.empty()
                                     && isBareAuraName(n->name);
                    }
                    if (bareGeneric) heap = true;
                }
                // 接口视图变体（值视图含 GC 指针 self，C++ 名非 * 结尾）→ 需
                // Variant 堆封装供 descForI 扫描（与 isUnionHeapVariant 对齐）。
                // 含内置 Iterator：其值视图含 self，B+W 后由 descForI is_iface_view_v
                // 子偏移 + ViewRoot 保护（2026-08-10 评估放开，见 plan）
                if (!heap) {
                    if (auto* n = dynamic_cast<const NamedType*>(v)) {
                        if (n->namespacePrefix.empty()) {
                            // 用户接口（C.types.interfaceNames_）+ 内置接口（auraiInterfaces，
                            // 如 Stringer/Comparable，与 isIfaceViewTypeName 判定一致）
                            bool isIface = C.types.interfaceNames_.contains(n->name);
                            if (!isIface)
                                for (auto& ai : BuiltinRegistry::get().auraiInterfaces())
                                    if (ai->name == n->name) { isIface = true; break; }
                            // 内置 Iterator：NamedType{name="Iterator"}（含 Iterator<int> 带 typeArgs）
                            if (isIface || n->name == "Iterator") heap = true;
                        }
                    }
                }
                // feature-21 P8 s2-fix2（T2 连带）：`Any` 变体 —— mapType 产物是
                // **值结构体**（`aura_rt::reflect::Any`，不以 '*' 结尾），但 v.p 是
                // GC 指针（GcPtrLayout<Any>），与 isUnionHeapVariant 的显式 Any 分支、
                // Sema unionVariantGcUnsafe（Any 落末尾 `return true` ⇒ 不进
                // std::variant、保持 UnionSemType 不折叠）三重对齐 ⇒ 必须进 Variant
                // 堆封装。否则声明侧 ValueVariant 与表达式侧 Variant* 形态分裂（坏 C++）。
                if (!heap) {
                    if (auto* n = dynamic_cast<const NamedType*>(v))
                        if (n->namespacePrefix.empty() && n->name == "Any") heap = true;
                }
            }
            if (heap) { hasHeap = true; break; }
        }
        std::string result = hasHeap ? "aura_rt::Variant<" : "aura_rt::ValueVariant<";
        // C3：变体列表用去重后的 variantCpp（与上面 None 折叠判定同一列表）
        for (size_t i = 0; i < variantCpp.size(); ++i) {
            if (i > 0) result += ", ";
            result += variantCpp[i];
        }
        result += hasHeap ? ">*" : ">";
        return result;
    }
    if (auto* f = dynamic_cast<const FunctionType*>(&type)) {
        // feature-06（阶段 B）：fun(A)->R → aura_rt::CallableObj<R, A...>*（GC 堆
        // 对象，捕获槽 desc 追踪）。返回类型 None 保持 aura_rt::NoneType（与旧
        // std::function<aura_rt::NoneType()> 时代 lambda 返回约定一致，闭包体生成
        // 复用无分裂）。无参形态无尾缀参数；有参逐参 mapType。
        std::string sig = "aura_rt::CallableObj<";
        sig += f->returnType ? mapType(*f->returnType) : "void";
        for (const auto & paramType : f->paramTypes) {
            sig += ", ";
            sig += paramType ? mapType(*paramType) : "/*?*/";
        }
        sig += ">*";
        return sig;
    }
    return "/* unknown_type */";
}

std::string CgTypeSystem::optionalElemOf(const TypeExpr* retType) {
    // 从返回类型提取 Optional<T> 的 T（C++ 名）；非 Optional 返回空（C3.2）
    auto* nt = retType ? dynamic_cast<const NamedType*>(retType) : nullptr;
    if (nt && nt->name == "Optional" && !nt->typeArgs.empty())
        return mapType(*nt->typeArgs[0]);
    return "";
}

std::string CgTypeSystem::optionalElemCppName(const SemType* optType,
                                               FunctionGenContext& c) {
    // P1-1/A1/A2：从"Optional 语义类型"提取元素 C++ 名。
    // 显式 `Optional<T>` 注解经 DeclChecker 物化为 GenericSemType{name=="Optional",
    // resolvedName="aura_rt::Optional<T>"}（非 OptionalSemType）；mapSemType 对
    // GenericSemType 会追加 * 尾缀（Iterator 特判外），故 Generic 形态从 resolvedName
    // 直接取 <...> 内元素 C++ 名（含嵌套尖括号用末个 '>' 定位）。
    //
    // 元素 C++ 名可能缺失堆 record 的 *（Sema 的 resolvedName/cppNameOfTypeExpr 对
    // record 不加 *，而声明侧 mapType 对 record 追加 *）→ 统一补 * 与声明侧一致，
    // 否则 `let x: Optional<Point> = none()` 生成 Optional<Point>*（元素无 *）与
    // 声明 Optional<Point*>* 不匹配。嵌套容器（list/Iterator/嵌套 Optional）经
    // finalizeCppElem 递归补全（如 Optional<[Point]> 元素 Array<Point>* → Array<Point*>*）。

    if (auto* os = dynamic_cast<const OptionalSemType*>(optType)) {
        if (os->elementType
            && !dynamic_cast<const ErrorSemType*>(os->elementType.get())) {
            // 元素 GenericSemType（Sema elemTypeOf 经 semTypeFromCppName 还原）：
            //   resolvedName 即元素 C++ 名（可能缺 record 的 *）；其余走 mapSemType
            if (auto* ge = dynamic_cast<const GenericSemType*>(os->elementType.get())) {
                if (!ge->resolvedName.empty()) return finalizeCppElem(ge->resolvedName);
                // bug-64 配套：模板期裸泛型元素（OptionalSemType{GenericSemType{T}}，
                // T 为当前 C++ 模板参数）→ 返回模板参数名；不在 ctx().tParams 中则
                // 维持空（防御报错，不伪装具体类型）
                for (const auto& tp : c.tParams)
                    if (tp == ge->name) return ge->name;
                return "";
            }
            return mapSemType(*os->elementType);
        }
        return "";
    }
    if (auto* gs = dynamic_cast<const GenericSemType*>(optType)) {
        if (gs->name == "Optional" && !gs->resolvedName.empty()) {
            auto lt = gs->resolvedName.find('<');
            auto rt = gs->resolvedName.rfind('>');
            if (lt != std::string::npos && rt != std::string::npos && rt > lt)
                return finalizeCppElem(gs->resolvedName.substr(lt + 1, rt - lt - 1));
        }
    }
    return "";
}

std::string CgTypeSystem::channelElemCppName(const SemType* chanType) {
    // N-08/N-09（FC4-6）：channel<T> 语义类型为 GenericSemType{name="channel"|"sync.Channel",
    //   resolvedName="aura_rt::Channel<X>"|"aura_rt::ThreadChannel<X>"}（materializeCanonicalName
    //   物化，元素 C++ 名与 mapType 声明侧同源）。返回 `<...>` 内元素 C++ 名（堆 record 补 '*'）。
    auto* g = chanType ? dynamic_cast<const GenericSemType*>(chanType) : nullptr;
    if (!g || (g->name != "channel" && g->name != "sync.Channel")) return "";
    if (g->resolvedName.empty()) return "";
    const auto lt = g->resolvedName.find('<');
    const auto rt = g->resolvedName.rfind('>');
    if (lt == std::string::npos || rt == std::string::npos || rt <= lt) return "";
    return finalizeCppElem(g->resolvedName.substr(lt + 1, rt - lt - 1));
}

std::string CgTypeSystem::finalizeCppElem(const std::string& elem) {
    // #2：Optional 元素 C++ 名递归补齐堆 record 的 '*'。
    // 从 resolvedName 提取的元素名可能缺失内嵌堆 record 的 '*'（Sema 的
    // cppNameOfTypeExpr 对 record 裸名不加 '*'、对 ListType/Iterator 内嵌 record
    // 也不加）→ 递归处理容器，叶子按既有 finalizeElem 判定：
    //   - 已带 '*' 指针（GcString* / 值类型指针）不动
    //   - 接口/Iterator 值视图不加 '*'
    //   - C.types.registeredTypes_ 命中的堆 record 补 '*'
    // 与 mapSemType 的容器语义一致（Optional<[Point]> / Optional<Iterator<Point>>
    // / Optional<Optional<Point>> 内嵌 record 都要补 '*'）。
    if (elem.empty()) return elem;
    static constexpr std::string kArray = "aura_rt::Array<";
    static const std::string kIter  = "aura_rt::Iterator<";
    static const std::string kOpt   = "aura_rt::Optional<";
    static const std::string kChn   = "aura_rt::Channel<";
    static const std::string kTChn  = "aura_rt::ThreadChannel<";
    // 提取 "Prefix<Inner>" 的内层（末个 '>' 定位，兼容嵌套尖括号与尾缀 '*'
    // 如 "aura_rt::Array<Point>*" → "Point"）
    auto templateInner = [](const std::string& s, const std::string& prefix) -> std::string {
        auto rt = s.rfind('>');
        if (rt == std::string::npos || rt <= prefix.size()) return "";
        return s.substr(prefix.size(), rt - prefix.size());
    };
    // 容器：Array<X>*（list，堆指针）→ Array<finalize(X)>*
    if (elem.rfind(kArray, 0) == 0 && elem.back() == '*') {
        std::string inner = templateInner(elem, kArray);
        if (!inner.empty()) return kArray + finalizeCppElem(inner) + ">*";
        return elem;
    }
    // 容器：Iterator<X>（值视图，无尾 *；内嵌 record 元素仍要补 *，如 Iterator<Point>）
    if (elem.rfind(kIter, 0) == 0 && elem.back() == '>') {
        std::string inner = templateInner(elem, kIter);
        if (!inner.empty()) return kIter + finalizeCppElem(inner) + ">";
        return elem;
    }
    // 容器：Optional<X>[*]（嵌套 Optional 堆指针，内层补 * 后追加尾 *）
    if (elem.rfind(kOpt, 0) == 0) {
        std::string inner = templateInner(elem, kOpt);
        if (!inner.empty()) return kOpt + finalizeCppElem(inner) + ">*";
        return elem;
    }
    // 容器：Channel<X> / ThreadChannel<X>（channel<T> / sync.Channel<T> 堆指针，
    // 内嵌 record 元素同样补 *，如 Channel<Point> → Channel<Point*>*，与 mapType
    // 声明侧一致；修复 [channel<Point>] 列表元素缺 *）
    if (elem.rfind(kChn, 0) == 0) {
        std::string inner = templateInner(elem, kChn);
        if (!inner.empty()) return kChn + finalizeCppElem(inner) + ">*";
        return elem;
    }
    if (elem.rfind(kTChn, 0) == 0) {
        std::string inner = templateInner(elem, kTChn);
        if (!inner.empty()) return kTChn + finalizeCppElem(inner) + ">*";
        return elem;
    }
    // 叶子
    if (elem.back() == '*') return elem;           // 已是指针（GcString*/值类型指针）不动
    if (isIfaceViewTypeName(elem)) return elem;    // 接口/Iterator 值视图不加 *
    auto it = C.types.registeredTypes_.find(elem);
    if (it != C.types.registeredTypes_.end() && it->second) return elem + "*";  // 堆 record → 补 *
    return elem;
}

std::string CgTypeSystem::mapNamedType(const std::string& name) {
    // 内置接口：C++ 形态为 16B 值视图（无 *），定义在 runtime 公共头。
    // 必须在 BuiltinRegistry 命中前特判（registry 存的是旧指针形态，如
    // "aura_rt::Iterator*"）。
    //   - Iterator   → builtin/iterator.h  （aura_rt::Iterator<T>）
    //   - Stringer   → builtin/interfaces.h（aura_rt::Stringer）
    //   - Comparable → builtin/interfaces.h（aura_rt::Comparable<T>）
    // bug-85（方案 B3）：Stringer/Comparable 与 Iterator 同源，不再是产物内裸名，
    // 故所有引用点统一带 aura_rt:: 命名空间。
    if (name == "Iterator") return "aura_rt::Iterator";
    if (name == "Stringer") return "aura_rt::Stringer";
    if (name == "Comparable") return "aura_rt::Comparable";

    // 先查 BuiltinRegistry（内置类型）
    if (auto* ti = Aura::BuiltinRegistry::get().findType(name)) {
        return ti->cppType;
    }

    // 用户定义类型
    auto it = C.types.registeredTypes_.find(name);
    if (it != C.types.registeredTypes_.end()) {
        // 堆对象 → 返回指针类型
        if (it->second) {
            return name + "*";
        }
        return name;
    }

    // 接口类型 → 保留原名（函数参数生成处做 const& 处理）
    if (C.types.interfaceNames_.contains(name)) {
        return name;
    }

    // ---- bug-147（类型名）：非别名 import 的**裸类型名**归属 ----
    //   `import "lib.aura"`（无 `as`）后 Aura 允许裸名引用类型（`let c: C = …`），
    //   但 C++ 侧该类型住在 `aura_mod_lib` 里 ⇒ 不加前缀即 `'C' was not declared`。
    //   ⚠️ 只在「本模块未声明」时到达此处（上面的 C.types.registeredTypes_ / C.types.interfaceNames_
    //      已先查）⇒ 本模块同名类型优先，符合简报 §2.1 的优先级。
    //   ⚠️ 别名 import 不参与（`alias.Type` 带 namespacePrefix，走 mapType 既有分支）。
    //   堆/值口径（record 补 `*`、enum 不补）与 mapType 的「跨模块类型都是堆指针」一致，
    //   判定实现在 CodeGen.cpp（唯一持有 ModuleExports 完整定义处）。
    if (std::string importedCpp = C.env->bareTypeCppName(name); !importedCpp.empty())
        return importedCpp;

    // 未知类型 → 保守返回
    return name;
}

std::string CgTypeSystem::mapGenericRef(const GenericTypeRef& genericRef) {
    // 泛型接口适配器上下文（C.types.ifaceTypeMap_ 非空）：<T> 泛型引用 → 具体实参类型
    // （与 mapType NamedType 分支短路一致，覆盖 <T> 解析为 GenericTypeRef 的形态）
    auto it = C.types.ifaceTypeMap_.find(genericRef.name);
    if (it != C.types.ifaceTypeMap_.end()) return it->second;
    // M3：默认参数闭包物化——调用点补默认实参时 <T> 泛型引用（GenericTypeRef 形态）
    // 已物化为具体类型（如 useT(inc:<T>,...) 调用 useT(5,10) → T → int32_t）
    auto mit = C.syms.defaultArgMaterializedTypes_.find(genericRef.name);
    if (mit != C.syms.defaultArgMaterializedTypes_.end()) return mit->second;
    // <A>, <T> → 直接映射为 C++ 模板参数名（A, T）
    return genericRef.name;
}

std::string CgTypeSystem::mapValueType(const TypeExpr& type) {
    // 值上下文：指针类型去掉 *
    std::string result = mapType(type);
    if (result.size() > 1 && result.back() == '*') {
        result.pop_back();
    }
    return result;
}

std::string CgTypeSystem::mapParamType(const TypeExpr& type) {
    // P1：接口参数按值传视图（视图 { 方法Fn, self } 是值类型，可拷贝；
    //     self 指向的堆适配器由保守栈扫描保护，无需 const& 引用形态）
    //
    // 🔴 反向红线（bug-102(A)，2026-10-04）：本函数**从不生成 `const&` 形参**（恒按值 /
    //    值视图）——这是 bug-102 方案 A「把惰性协程调用的 deferred 实参物化提升到 IIFE
    //    外」的安全前提 P2。**若将来为「大对象 const& 优化」引入按引用传参**，则
    //    ExprClosure.cpp 的 `deferred` 分支提升覆盖条件（`!awaitPrefix.empty() ||
    //    argIsAwait`）须先同步修复：否则新引入的 `const&` 形参在惰性协程
    //    （initial_suspend=suspend_always）下会即刻复现实参悬垂（bug-102 形态）。
    return mapType(type);
}

// ============================================================
// SemType → C++ 类型映射
// ============================================================

// bug-150：`UnionSemType` 的变体 SemType → C++ 模板实参名。
//   为什么需要它：`make_variant<T1, T2, …>` 的模板实参来自变体类型串，而 `mapSemType`
//   对**未绑定泛型**统一回退字面 `"auto"`（本文件 GenericSemType 分支末行）⇒
//   泛型函数返回 `T | None` 时生成 `make_variant<auto, aura_rt::NoneType>(…)`
//   ⇒ `auto` 不能作模板实参，g++ `parse error in template argument list`。
//   修法：未绑定泛型且名字**确实在 `tParams`**里 ⇒ 用泛型名本身（`T`）。
//   安全依据：同一 `tParams` 作用域下声明侧已成功产出 `aura_rt::Variant<T, aura_rt::NoneType>*`
//   （同一套 `mapType`/`mapSemType`）⇒ `T` 在该作用域是合法标识符，`make_variant<T, …>` 同理。
//   ⚠️ 只在 `tParams` 含该名时回退：作用域外（如外层已实例化的泛型）保持 `mapSemType`
//      原行为，避免把已确定的具体类型又写回形参名。
std::string CgTypeSystem::unionVariantCppType(const SemType& v,
                                               const std::vector<std::string>* tParams) {
    if (auto* gs = dynamic_cast<const GenericSemType*>(&v)) {
        if (gs->resolvedName.empty() && !gs->name.empty() && tParams
            && std::ranges::find(*tParams, gs->name) != tParams->end())
            return gs->name;
    }
    return mapSemType(v);
}

std::string CgTypeSystem::mapSemType(const SemType& semType) {
    // feature-21 P8（2.8 A1/A2）：Any 的声明点替换
    //   A1：能推断 ⇒ **不生成 Any**，直接用 inner 的 C++ 类型（零成本）
    //   A2：推断不出 ⇒ 运行期 Any 值
    if (auto* a = dynamic_cast<const AnySemType*>(&semType)) {
        return a->inner ? mapSemType(*a->inner) : std::string("aura_rt::reflect::Any");
    }
    if (auto* p = dynamic_cast<const PrimSemType*>(&semType)) {
        switch (p->kind) {
            case PrimSemType::Int:    return "int32_t";
            case PrimSemType::Float:  return "double";
            case PrimSemType::Bool:   return "bool";
            case PrimSemType::String: return "aura_rt::GcString*";
        }
    }
    if (dynamic_cast<const NoneSemType*>(&semType))
        return "aura_rt::NoneType";
    if (dynamic_cast<const ErrorSemType*>(&semType)) {
        // 兜底：error_type 泄漏到 CodeGen 会生成无效模板参数（如 Array</* error_type */>）→ C++ 错误。
        // 正常应被 Sema 的 containsErrorElement 拦截；此处报一次干净错误并返回安全占位，
        // 使 CodeGen 自身不崩溃、且 driver 检测到错误后不会调用 g++。
        if (!C.fn.reportedErrorType_) {
            C.fn.reportedErrorType_ = true;
            C.diag.error(0, 0, "codegen: unresolved 'error_type' reached code generation (missing Sema check); add an explicit type annotation");
        }
        return "int32_t";
    }
    if (auto* l = dynamic_cast<const ListSemType*>(&semType)) {
        return "aura_rt::Array<" + mapSemType(*l->elementType) + ">*";
    }
    if (auto* o = dynamic_cast<const OptionalSemType*>(&semType)) {
        // Optional<T> → aura_rt::Optional<T>*（堆对象指针）
        std::string elem = o->elementType ? mapSemType(*o->elementType) : "void";
        return "aura_rt::Optional<" + elem + ">*";
    }
    if (auto* u = dynamic_cast<const UnionSemType*>(&semType)) {
        // P3a：`T | None`（含堆）折叠 → Optional（与 resolveType 一致，顺序无关）
        if (u->variants.size() == 2) {
            const SemType* noneV = nullptr;
            const SemType* otherV = nullptr;
            for (auto& v : u->variants) {
                if (!v) continue;
                if (dynamic_cast<const NoneSemType*>(v.get())) noneV = v.get();
                else otherV = v.get();
            }
            // 与 resolveType 的 unionVariantGcUnsafe 对齐：GenericSemType（内置泛型
            // 物化）与 InterfaceSemType（接口视图，P1-2 Option B）不折叠——Sema 对
            // `Optional<int>|None` / `Stringer|None` 保持 UnionSemType，mapSemType 须
            // 一致（Variant 路径），否则与 mapType 声明类型不匹配
            bool otherFold = otherV
                && !dynamic_cast<const GenericSemType*>(otherV)
                && !dynamic_cast<const InterfaceSemType*>(otherV)
                && C.exprs->isHeapSemType(otherV);
            if (noneV && otherFold)
                return "aura_rt::Optional<" + mapSemType(*otherV) + ">*";
        }
        // P3b：含堆 → Variant 指针；全值 → ValueVariant 值语义（feature-05，
        // 与上方 mapType UnionType 分支同步切换，防声明/表达式形态分裂）
        bool hasHeap = false;
        for (auto& v : u->variants)
            if (v && C.exprs->isUnionHeapVariant(v.get())) { hasHeap = true; break; }
        std::string result = hasHeap ? "aura_rt::Variant<" : "aura_rt::ValueVariant<";
        for (size_t i = 0; i < u->variants.size(); ++i) {
            if (i > 0) result += ", ";
            result += u->variants[i] ? mapSemType(*u->variants[i]) : "void";
        }
        result += hasHeap ? ">*" : ">";
        return result;
    }
    if (auto* r = dynamic_cast<const RecordSemType*>(&semType)) {
        if (r->isTuple) {
            // 元组：现场合成 TupleN<elem...>*（canonicalName 留空，递归映射元素）
            std::string cn = "aura_rt::Tuple" + std::to_string(r->fields.size()) + "<";
            for (size_t i = 0; i < r->fields.size(); ++i) {
                if (i > 0) cn += ", ";
                cn += r->fields[i].type ? mapSemType(*r->fields[i].type) : "void";
            }
            return cn + ">*";
        }
        if (!r->canonicalName.empty()) {
            // ---- bug-155：非别名 import 的 record 在导入侧 canonicalName 是**裸名** ----
            //   为什么裸：`SemAnalyzer::qualifyRecordTypes` 只在 **alias 非空** 时加前缀
            //   （SemAnalyzer.cpp:80-86），非别名 import 走 alias="" ⇒ record 的
            //   canonicalName 保持 `Box`；而「跨模块补齐 C++ 命名空间」的逻辑原本只住在
            //   `mapType`/`mapNamedType`（AST 侧，走 `importedTypeCppName`）——
            //   `mapSemType`（SemType 侧，本函数）从不经过它 ⇒ 任何把导入 record **SemType**
            //   喂进模板实参的形态都会泄漏裸名（实测：`let k = Box` 的
            //   `CallableObj<Box*, int32_t>*`，g++ 报 `'Box' was not declared`）。
            //   ⇒ 用既有 `importedRecordNs`（输入 canonicalName、只认 RecordSemType 导出条目、
            //   本模块声明优先）补 `ns::` —— 加工集中在 `recordCppName`（唯一出口，
            //   `genLetStmt` 的无标注声明也走它）。
            //   🔴 **只在裸名时补**：别名形态的 canonicalName 已是 `lib::Box`（`lib` 是
            //   CodeGen 为 .cpp 生成的 `namespace lib = aura_mod_x;`，**header 里没有**）
            //   ⇒ 再补一次会得到 `aura_mod_x::lib::Box` 坏 C++；而裸名补成
            //   `aura_mod_x::Box` 在 header/impl 两侧都合法。本模块 record ⇒
            //   `importedRecordNs` 返回空串 ⇒ 产物逐字节不变。
            return C.env->recordClassName(r->canonicalName) + "*";
        }
        return "aura_rt::GcObject*";
    }
    if (auto* f = dynamic_cast<const FuncSemType*>(&semType)) {
        // feature-06（阶段 B）：FuncSemType → aura_rt::CallableObj<R, A...>*（与
        // mapType FunctionType 分支同构；None 保持 aura_rt::NoneType 防闭包体分裂）。
        std::string sig = "aura_rt::CallableObj<";
        sig += f->returnType ? mapSemType(*f->returnType) : "void";
        for (const auto & paramType : f->paramTypes) {
            sig += ", ";
            sig += paramType ? mapSemType(*paramType) : "auto";
        }
        sig += ">*";
        return sig;
    }
    if (dynamic_cast<const CallableSemType*>(&semType)) {
        // feature-06（阶段 C）：裸 Callable → aura_rt::CallableErased*（GC 堆包装，
        // desc 追踪 target 槽；与 BuiltinRegistry "Callable" 条目 cppType 一致）
        return "aura_rt::CallableErased*";
    }
    if (auto* is = dynamic_cast<const InterfaceSemType*>(&semType)) {
        // P1：接口 → 值视图类型名。泛型接口实例化（Comparable<Point>）时用 typeArgs
        // 生成完整 C++ 名 Comparable<Point*>（实参经 mapSemType：record → 指针）。
        // 内置接口（Stringer / Comparable / Iterator）的 C++ 形态定义在 runtime 公共头
        // → 带 aura_rt:: 命名空间（bug-85 方案 B3；与 mapNamedType 同一映射）。
        std::string baseName = is->name;
        if (baseName == "Iterator" || baseName == "Stringer" || baseName == "Comparable")
            baseName = "aura_rt::" + baseName;
        // bug-147 遗留（接口类型名·L2/L3）：跨模块接口名是 Aura 限定名 `lib.Shape`
        //   （Sema 的 `qualifyRecordTypes` 产物）⇒ C++ 形态 `lib::Shape`。
        //   产物顶部生成了 `namespace lib = aura_mod_x;`（见 mapType 的 namespacePrefix
        //   分支），所以直接用别名段作命名空间前缀，与声明侧 `mapType` 逐字一致。
        else if (const auto dot = baseName.find('.'); dot != std::string::npos)
            baseName = baseName.substr(0, dot) + "::" + baseName.substr(dot + 1);
        // bug-170（2026-12-13，外审 BUG-P）：**非别名** import 的接口。
        //   上面两条只管「别名形态」（`lib.Shape` 带点 / 内置 `aura_rt::`）；非别名
        //   import 的接口在 Sema 侧名字仍是裸 `Shape`（`qualifyRecordTypes` 在
        //   alias 为空时整体提前返回）⇒ 这里必须像 record/enum 一样反查导出表。
        //   同一张表、同一判据：`importedTypeCppName` 对接口是**值视图**、不补 `*`
        //   （TypeMap.cpp:197-204 的既有口径）。本模块接口由 `C.types.interfaceNames_` 命中 ⇒
        //   返回空串 ⇒ 产物逐字节不变。
        else if (const std::string full = C.env->bareTypeCppName(baseName); !full.empty())
            baseName = full;
        if (is->typeArgs.empty()) return baseName;
        std::string result = baseName + "<";
        for (size_t i = 0; i < is->typeArgs.size(); ++i) {
            if (i > 0) result += ", ";
            result += is->typeArgs[i] ? mapSemType(*is->typeArgs[i]) : "void";
        }
        return result + ">";
    }
    if (auto* gs = dynamic_cast<const GenericSemType*>(&semType)) {
        if (!gs->resolvedName.empty()) {
            const std::string& rn = gs->resolvedName;
            // 内置 Iterator：resolvedName 即值视图类型（aura_rt::Iterator<T>，无 *）；
            // 内嵌 record 元素经 finalizeCppElem 补 *（Iterator<Point> → Iterator<Point*>
            // 与声明侧 mapType 一致，修复 [Iterator<Point>] 列表元素缺 *）
            if (gs->name == "Iterator") return finalizeCppElem(rn);
            // unwrap 兜底（2026-08-26）：resolvedName 已含 '*' 或为接口/Iterator 值视图
            // 时不再追加 '*'，避免双重指针 / 视图值被当指针（与 optionalElemCppName
            // finalizeElem TypeMap.cpp:256-262 的判定一致）。一律经 finalizeCppElem 递归
            // 补内嵌堆 record 的 '*'（Optional<Point> → Optional<Point*>*、channel<Point>
            // → Channel<Point*>*，与 optionalElemCppName / genLetStmt 一致，修复
            // [[Optional<Point>]] 嵌套列表声明侧元素物化缺 *）
            std::string fin = finalizeCppElem(rn);
            // 需堆指针的容器/裸名若未被 finalizeCppElem 补尾 '*'（如自引用泛型
            // Tree<int32_t>、未知类型名），追加外层 '*' 以保持既有 rn+"*" 语义
            if (!fin.empty() && fin.back() != '*' && !isIfaceViewTypeName(fin))
                fin += '*';
            return fin;
        }
        // 未实例化的泛型：先查调用点默认参数闭包物化映射（bug-06，跨模块默认参数
        // 闭包引用函数模板 T 时按调用点实参物化；与 mapType NamedType L74-75 /
        // mapGenericRef L390-391 行为统一。作用域由 genMethodCall isNs 默认参数补全
        // save-restore 限定，避免同名外层模板参数被误物化）
        auto mit = C.syms.defaultArgMaterializedTypes_.find(gs->name);
        if (mit != C.syms.defaultArgMaterializedTypes_.end()) return mit->second;
        // 未实例化的泛型：查 BuiltinRegistry 回退（如 sync.Channel → aura_rt::ThreadChannel*）
        if (auto* ti = BuiltinRegistry::get().findType(gs->name))
            return ti->cppType;
        return "auto";
    }
    // ============================================================
    // enum（§4.9.5-16 / RS12 的防御分支，feature-20 批 3 补）
    // ============================================================
    // 为什么要有它：enum 的 C++ 名走【AST 侧】`mapType` → `mapNamedType`（非堆 ⇒ 裸名），
    //   正常路径**不经过** `mapSemType`；但 `mapSemType` 是会收到 SemType 的公共出口
    //   （List / Optional / Union / Func 的元素都是递归 `mapSemType`）⇒ 一旦某条路径把
    //   `EnumSemType` 直接喂进来，旧代码会落到末行 `return "/* unknown_semtype */";`
    //   ⇒ 产出**注释形态的坏 C++**（如 `aura_rt::Array</* unknown_semtype */>*`），
    //   且这类错**只有 `g++ -fsyntax-only` 能抓**（两步铁律兜底）。
    // 口径（与 `mapNamedType` 的非堆口径一致）：enum 壳是**值类型**（isHeap=false、非 GcObject、
    //   零分配）⇒ 返回【裸壳名】（无 `*`）；名字加工 = `safeName`（与壳生成 / 变体访问 /
    //   `emitPendingMethodDecls` 三处同源，防 C++ 保留字）。
    // 空名兜底（按 `mapNamedType` 的「保守返回」口径）：enum 侧 `canonicalName` 恒 = `name`，
    //   跨模块限定名只落 `declModule`、**不进** C++ 名（F-1）⇒ 两字段都空时给出可读占位
    //   （不静默产空名）。
    if (auto* en = dynamic_cast<const EnumSemType*>(&semType)) {
        // bug-168（2026-12-13）：壳名改走 `enumCppName` **单源**（与 `StmtMatch` 的 tag
        //   比较共用）。历史：批 6（B2）让本分支按 `declModule` 拼 `alias::Color`，但
        //   `declModule` 只在**别名** import 时被 `qualifyRecordTypes` 填
        //   （SemAnalyzer.cpp:92；非别名 import 在 :81 整体提前返回）⇒ 非别名 import 的
        //   枚举仍退化成裸 `Color`（F-1 的口径本身没错：限定名只落 declModule、不进
        //   canonicalName）。本单元声明的 enum 仍产出裸名 ⇒ 既有产物逐字节不变。
        std::string name = C.env->enumShellName(*en);
        if (name.empty()) return {"/* unknown_enum */"};
        return name;
    }
    return "/* unknown_semtype */";
}

// ============================================================
// 类型描述符生成（plan §4.2, §4.10）
// ============================================================

void CgTypeSystem::genTypeDescriptor(std::ostream& cpp,
                                       const std::string& structName,
                                       const std::vector<std::string>& templateParams,
                                       const std::vector<std::string>& ptrFieldNames,
                                       const std::vector<std::string>& deferredPtrFieldNames,
                                       const std::vector<std::string>& anyFieldNames) {
    // 构建 C++ 模板前缀: template<typename A, typename B>
    std::string tprefix, tparamsStr;
    if (!templateParams.empty()) {
        tprefix = "template<";
        for (size_t i = 0; i < templateParams.size(); ++i) {
            if (i > 0) { tprefix += ", "; tparamsStr += ", "; }
            tprefix += "typename " + templateParams[i];
            tparamsStr += templateParams[i];
        }
        tprefix += ">\n";
        tparamsStr = "<" + tparamsStr + ">";
    }

    std::string fullName = structName + tparamsStr;

    // 非模板类型不需要 prefix
    bool isTemplate = !templateParams.empty();

    if (!isTemplate) {
        // 非模板类型：cpp 中直接定义（现状不变）
        if (ptrFieldNames.empty() && anyFieldNames.empty()) {
            cpp << "const aura_rt::TypeDescriptor " << fullName
                << "::_desc = { sizeof(" << fullName << "), 0, nullptr };\n";
            return;
        }
        if (!ptrFieldNames.empty()) {
            cpp << "static const size_t _" << structName << "_ptrs[] = {";
            for (size_t i = 0; i < ptrFieldNames.size(); ++i) {
                if (i > 0) cpp << ", ";
                auto& pf = ptrFieldNames[i];
                // 视图字段条目格式 "field+ViewType" → offsetof(Self, field) + offsetof(ViewType, self)
                // feature-21 P8：任意成员路径 "field+<CppType>#<memberPath>"（保留给非 Any 场景）
                //   → offsetof(Self, field) + offsetof(<CppType>, <memberPath>)
                auto plus = pf.find('+');
                if (plus != std::string::npos) {
                    const std::string tail = pf.substr(plus + 1);
                    const auto hash = tail.find('#');
                    if (hash == std::string::npos) {
                        // 既有语义：视图 self 子偏移
                        cpp << "offsetof(" << fullName << ", " << pf.substr(0, plus)
                            << ") + offsetof(" << tail << ", self)";
                    } else {
                        // 任意成员路径（非 Any 场景；Any 字段已走 _anys 表）
                        cpp << "offsetof(" << fullName << ", " << pf.substr(0, plus)
                            << ") + offsetof(" << tail.substr(0, hash) << ", "
                            << tail.substr(hash + 1) << ")";
                    }
                } else {
                    cpp << "offsetof(" << fullName << ", " << pf << ")";
                }
            }
            cpp << "};\n";
        }
        // feature-21 P8（D13）：Any 槽表（**字段起始**偏移，kind-aware 扫描）
        if (!anyFieldNames.empty()) {
            cpp << "static const size_t _" << structName << "_anys[] = {";
            for (size_t i = 0; i < anyFieldNames.size(); ++i) {
                if (i > 0) cpp << ", ";
                cpp << "offsetof(" << fullName << ", " << anyFieldNames[i] << ")";
            }
            cpp << "};\n";
        }
        cpp << "const aura_rt::TypeDescriptor " << fullName
            << "::_desc = { sizeof(" << fullName << "), "
            << ptrFieldNames.size() << ", "
            << (ptrFieldNames.empty() ? "nullptr" : "_" + structName + "_ptrs");
        if (!anyFieldNames.empty()) {
            cpp << ", " << anyFieldNames.size() << ", _" << structName << "_anys";
        }
        cpp << " };\n";
        return;
    }

    // 模板类型：若既无确定指针字段、无延迟字段、也无 Any 字段 → 原快速路径（现状不变）
    if (ptrFieldNames.empty() && deferredPtrFieldNames.empty() && anyFieldNames.empty()) {
        cpp << tprefix << "const aura_rt::TypeDescriptor " << fullName
            << "::_desc = { sizeof(" << fullName << "), 0, nullptr };\n";
        return;
    }

    // #54：per-instantiation desc——全量数组 + constexpr 计数变量模板，_desc 保持常量初始化。
    // 数组布局「确定字段在前、延迟候选在后」；_cnt<T> = N确定 + Σ(延迟字段
    // viewSlotCoreCond(裸名) ? 1 : 0)（feature-07 Step 2：判据含视图 traits 侧，
    // 与 _ptrs 单点同源），GC 只消费前 _cnt 项。
    // 变量模板每实例化独立（现状 _X_ptrs<T> 同机制）；_desc 仍为聚合常量初始化
    // （无动态初始化时序风险，区别于 make_desc 函数方案）；消费点 &X::_desc 零改动。
    // T=值类型 → is_convertible false → 不计数不消费（desc 层不误追踪假根）；
    // T=堆（string/record/列表等 GcObject 派生指针）→ 计数消费（不漏追踪）。
    // 审查后修正（问题 C）：延迟候选数组项不能按声明顺序全量排列 + 前缀计数——
    // Pair2<A,B>{a:A,b:B} 在 A=int、B=Point* 时 _cnt=1 却消费 offsetof(a)
    // （int 值 1 被 mark 当指针读 → 0xC0000005，gdb 实证 parallel_mark.cpp:33）。
    // 每项改为「第 i+1 个有效延迟字段（is_convertible 为 true）的偏移」的嵌套
    // 条件表达式：有效字段稳定排前（前 _cnt 项恰好是有效偏移），无效字段落在
    // cnt 之后不被消费；数组仍为裸数组常量初始化。不足 i+1 个有效字段时项值
    // 0（仅占位，不被消费）。
    cpp << tprefix << "static const size_t _" << structName << "_ptrs[] = {\n";
    for (const auto & pf : ptrFieldNames) {
        const auto plus = pf.find('+');
        // 审查后修正（问题 A）：模板分支用 __builtin_offsetof（非宏，模板实参列表
        // 逗号不被分裂；offsetof 是宏，多模板参数 Pair2<A, B> 时 g++ 报
        // "macro 'offsetof' passed 3 arguments"）。视图子偏移同样替换。
        cpp << "    __builtin_offsetof(" << fullName << ", " << pf.substr(0, plus) << ")";
        if (plus != std::string::npos) {
            const std::string tail = pf.substr(plus + 1);
            const auto hash = tail.find('#');
            if (hash == std::string::npos)
                cpp << " + __builtin_offsetof(" << tail << ", self)";
            else   // feature-21 P8：任意成员路径（Any 的 v.p）
                cpp << " + __builtin_offsetof(" << tail.substr(0, hash) << ", "
                    << tail.substr(hash + 1) << ")";
        }
        cpp << ",\n";
    }
    for (size_t i = 0; i < deferredPtrFieldNames.size(); ++i) {
        cpp << "    " << genDeferredSelectExpr(fullName, deferredPtrFieldNames, 0, i + 1) << ",\n";
    }
    cpp << "};\n";
    // feature-21 P8（D13）：Any 槽表（字段起始偏移；kind-aware 扫描）
    if (!anyFieldNames.empty()) {
        cpp << tprefix << "static const size_t _" << structName << "_anys[] = {\n";
        for (const auto& af : anyFieldNames)
            cpp << "    __builtin_offsetof(" << fullName << ", " << af << "),\n";
        cpp << "};\n";
    }
    cpp << tprefix << "constexpr size_t _" << structName << "_cnt = " << ptrFieldNames.size();
    for (auto& df : deferredPtrFieldNames) {
        auto bar = df.find('|');
        // feature-07 Step 2（G1）：判据与 _ptrs 内 genDeferredSelectExpr 单点同源——
        // 旧串仅 is_convertible（视图值字段不计入）会与已 traits 化的 _ptrs 分叉：
        // _ptrs 项为视图复合偏移、_cnt 不计 → 视图 self 漏标（静默内存错误）
        cpp << "\n    + ((" << viewSlotCoreCond(df.substr(bar + 1)) << ") ? 1 : 0)";
    }
    cpp << ";\n";
    // ============================================================
    // bug-127（B4）：泛型 record 的**延迟候选**字段在实例化为 `reflect::Any` 时，
    // D13 要求走 anySlotOffsets（kind-aware：kind==Ptr 才取 v.p），**不得**进
    // ptrFieldOffsets（那是无条件解引用 ⇒ I64/F64 位模式被当指针 ⇒ 0xC0000005）。
    // 生成期不知道 T 的实例化 ⇒ 条件表放到实例化期，用
    // `std::is_same_v<T, aura_rt::reflect::Any>` 判定（与闭包捕获路径的 `_anys`/
    // `_anyCnt` 同型，ExprClosureCallableObj.cpp:387-448）：
    //   `_anys<T>`   = 声明侧 Any 字段（恒有效，K 项）在前 + 「第 i 个确为 Any 的
    //                  延迟候选字段偏移」（不足 i 个时占位 0，不被消费）在后；
    //   `_anyCnt<T>` = K + Σ(候选实例化为 Any ? 1 : 0)；
    // → 前 `_anyCnt` 项恰好是真 Any 槽（嵌套条件式保证有效项稳定排前）。
    // ⚠️ 与 ptr 表不重叠：`GcViewSlot<Any>` 特化已撤（runtime/builtin/reflect.h），
    //    Any 实例的 `viewSlotCoreCond` 为 false ⇒ 不进 `_cnt`/`_ptrs`（D13 硬契约）。
    // ⚠️ desc 聚合初始化按**位置**：第 4 字段是 `uint32_t anySlotCount`、第 5 是
    //    `const size_t* anySlotOffsets` ⇒ 只能是 `{ ..., _anyCnt<T>, _anys<T> }`
    //    五元素形态（4 元素会把指针塞进 uint32 字段）。
    // ============================================================
    const size_t kDeclAnyFields = anyFieldNames.size();
    const bool hasDeferredCandidates = !deferredPtrFieldNames.empty();
    auto anyOffsetSelect = [&](auto&& self, size_t idx, size_t k) -> std::string {
        if (idx >= deferredPtrFieldNames.size()) return "0";
        const auto bar = deferredPtrFieldNames[idx].find('|');
        const std::string nm = deferredPtrFieldNames[idx].substr(0, bar);
        const std::string ty = deferredPtrFieldNames[idx].substr(bar + 1);
        const std::string cond = "(std::is_same_v<" + ty + ", aura_rt::reflect::Any>)";
        const std::string off = "__builtin_offsetof(" + fullName + ", " + nm + ")";
        if (k == 1)
            return "(" + cond + " ? " + off + " : " + self(self, idx + 1, 1) + ")";
        return "(" + cond + " ? " + self(self, idx + 1, k - 1) + " : "
            + self(self, idx + 1, k) + ")";
    };
    if (hasDeferredCandidates) {
        cpp << tprefix << "static const size_t _" << structName << "_anys[] = {\n";
        for (const auto& af : anyFieldNames)
            cpp << "    __builtin_offsetof(" << fullName << ", " << af << "),\n";
        for (size_t k = 1; k <= deferredPtrFieldNames.size(); ++k)
            cpp << "    " << anyOffsetSelect(anyOffsetSelect, 0, k) << ",\n";
        cpp << "};\n";
        cpp << tprefix << "constexpr size_t _" << structName << "_anyCnt = "
            << kDeclAnyFields;
        for (const auto& df : deferredPtrFieldNames)
            cpp << "\n    + ((std::is_same_v<" << df.substr(df.find('|') + 1)
                << ", aura_rt::reflect::Any>) ? 1 : 0)";
        cpp << ";\n";
    }
    cpp << tprefix << "const aura_rt::TypeDescriptor " << fullName
        << "::_desc = { sizeof(" << fullName << "), _" << structName << "_cnt<";
    for (size_t i = 0; i < templateParams.size(); ++i) {
        if (i > 0) cpp << ", ";
        cpp << templateParams[i];
    }
    cpp << ">, _" << structName << "_ptrs<";
    for (size_t i = 0; i < templateParams.size(); ++i) {
        if (i > 0) cpp << ", ";
        cpp << templateParams[i];
    }
    cpp << ">";
    // feature-21 P8（D13）：anySlotCount / anySlotOffsets
    //   · 有延迟候选（泛型字段可能实例化为 Any）⇒ 计数走 `_anyCnt<T>`（含条件项）；
    //   · 只有声明侧 Any 字段 ⇒ 保持既有字面量计数形态（T28 锁死的文本不变）。
    if (hasDeferredCandidates || !anyFieldNames.empty()) {
        cpp << ", ";
        if (hasDeferredCandidates)
            cpp << "_" << structName << "_anyCnt<";
        else
            cpp << anyFieldNames.size();
        if (hasDeferredCandidates) {
            for (size_t i = 0; i < templateParams.size(); ++i) {
                if (i > 0) cpp << ", ";
                cpp << templateParams[i];
            }
            cpp << ">";
        }
        cpp << ", _" << structName << "_anys<";
        for (size_t i = 0; i < templateParams.size(); ++i) {
            if (i > 0) cpp << ", ";
            cpp << templateParams[i];
        }
        cpp << ">";
    }
    cpp << " };\n";
}

// #54（审查后修正，问题 C）：递归生成「第 k 个有效延迟字段偏移」嵌套条件表达式。
// deferred 条目格式 "name|cppType"；有效 = std::is_convertible_v<cppType, GcObject*>
//        || (!is_convertible_v && aura_rt::GcViewSlot<cppType>::value)（feature-07 Step 2）。
// 语义：从 idx 起扫描，第 k 个有效字段（1-based）的 __builtin_offsetof；不足返回 "0"。
// 生成示例（Pair2 a:A,b:B，位置 1 = 第 2 个有效字段）：
//   (A可转 ? (B可转 ? off(b) : 0) : 0)
// 递归终止：idx 越界 → "0"（每次递归 idx+1，字段数有限，无死循环）。
// feature-07 Step 2（G1）：有效槽判据串唯一生成点（与 runtime/types.h GcViewSlot 配套，
// P1 traits 修订 + G2 类型可转换性双判据）。同一字符串同时用于 _ptrs 条件分支与 _cnt
// 计数项——两处均由本函数单点产出，构造性保证「逐字同源」（G1：判据错位 = GC 消费端
// 读越界偏移、或视图 self 漏标）。
std::string CgTypeSystem::viewSlotCoreCond(const std::string& cppType) {
    std::string ptrConv = "std::is_convertible_v<" + cppType + ", aura_rt::GcObject*>";
    // feature-21 P8（P0-2 第五路径 / 闭包捕获 Any）：不在此加 GcPtrLayout 分支——Any 由
    //   `GcViewSlot<reflect::Any>` 特化计入（偏移 = 槽 + sizeof(void*)，与 Any 的 v 布局恒等），
    //   ⇒ 本判据串与既有 CodeGen 测试锁死的形态逐字一致（_ptrs/_cnt 构造性同源，G1）。
    return ptrConv + " || (!" + ptrConv + " && aura_rt::GcViewSlot<" + cppType + ">::value)";
}

std::string CgTypeSystem::genDeferredSelectExpr(
    const std::string& fullName,
    const std::vector<std::string>& deferredPtrFieldNames,
    size_t idx, size_t k,
    const std::set<std::string>& viewSlots) {
    // feature-07 Step 2：viewSlots 为字符串层面登记的视图槽名集合（契约/诊断用）。
    // 有效槽判据与偏移分支恒由**类型层面**判据驱动（下方 ptrConv/cond），与生成代码
    // 内 _cnt 判据逐字同源——若改用字符串集合做第二判据，一旦分叉即 _cnt 计入而 _ptrs
    // 偏移错位（GC 把非 GC 数据当 GcObject* 解引用，崩溃级，审查 G1）。
    (void)viewSlots;
    if (idx >= deferredPtrFieldNames.size()) return "0";
    auto bar = deferredPtrFieldNames[idx].find('|');
    std::string name = deferredPtrFieldNames[idx].substr(0, bar);
    std::string cppType = deferredPtrFieldNames[idx].substr(bar + 1);
    // GC 指针槽判据（视图槽判据为其补集侧：视图值类型不可转换为 GcObject*）
    std::string ptrConv = "std::is_convertible_v<" + cppType + ", aura_rt::GcObject*>";
    // 有效槽判据（P1 traits 修订 + G2 类型可转换性双判据）——单点取自 viewSlotCoreCond，
    // 与代码内 _cnt 判据串**构造性逐字同源**（G1）
    std::string cond = "(" + viewSlotCoreCond(cppType) + ")";
    // 偏移（G5：弃 offsetof(VT, self) 依赖表达式）：GC 指针槽取槽偏移；视图槽取
    // 槽偏移 + sizeof(void*)——接口/迭代器视图布局恒为 {fnPtr, self}，self 偏移恒
    // sizeof(void*)（与 iterator.h MapFnIter desc 的 offsetof(Iterator<T>, self) 语义
    // 等价，规避泛型上下文非标准布局 UB 面）。分支判据 = ptrConv（与 cond 同源）
    // feature-21 P8：Any 的 v.p 也恒在 sizeof(void*)（布局见 reflect.h）⇒ 同一公式
    std::string off = "(" + ptrConv + " ? __builtin_offsetof(" + fullName + ", " + name + ")"
        + " : __builtin_offsetof(" + fullName + ", " + name + ") + sizeof(void*))";
    if (k == 1) {
        // 本字段有效 → 本字段偏移；否则递归下一个字段
        return "(" + cond + " ? " + off + " : "
            + genDeferredSelectExpr(fullName, deferredPtrFieldNames, idx + 1, k) + ")";
    }
    // 本字段有效 → 从下一个起选第 k-1 个；否则从下一个起选第 k 个
    return "(" + cond + " ? "
        + genDeferredSelectExpr(fullName, deferredPtrFieldNames, idx + 1, k - 1) + " : "
        + genDeferredSelectExpr(fullName, deferredPtrFieldNames, idx + 1, k) + ")";
}

// ============================================================
// feature-24 批 6：旧跨模块辅助已迁入 CgModuleEnv（单源查询，见 CgModuleEnv.h）。
// ============================================================

// bug-153：record 的成员是否**方法**（而非字段）—— 方法值物化的唯一判据（见 CodeGen.h）。
//   为什么需要统一：`recordMethods_` 只登记**本模块**声明的方法（`CodeGen.cpp` 第一遍，
//   键 = `MethodDecl::receiverType`），跨模块 record 的方法名根本不在表里 ⇒ 三个消费点
//   （`genMemberAccess` / `genFnRefCallableObjValue` / `genErasedInitValue`）各自查表
//   会全 miss ⇒ 回退通用成员访问，生成 `p.get()->get`（g++：方法引用无法转 CallableObj）。
bool CgTypeSystem::isRecordMethodValue(const RecordSemType& rec,
                                        const std::string& member) const {
    std::string recKey = rec.canonicalName;
    if (const size_t lt = recKey.find('<'); lt != std::string::npos) recKey = recKey.substr(0, lt);
    // ① 方法存在性（feature-24 批 5：本地/导入统一查 ModuleView，替代只收本地方法的
    //   recordMethods_；字段与方法同名时仍按方法处理，与改动前一致）
    if (C.env->method(recKey, member)) return true;
    // ② 字段优先（镜像 Sema `inferMemberAccess` 的 record 分支：先查字段再查方法表）——
    //    函数类型的**字段**（闭包槽）绝不能按方法包装，否则生成 `cap_recv->f(...)` 坏 C++。
    for (const auto& f : rec.fields)
        if (f.name == member) return false;
    // ③ 既非本模块方法、又非字段 ⇒ 跨模块方法（Sema 侧由 `findRecordMethod` 经
    //    `importedMethods_` 命中才可能返回 FuncSemType）。
    return true;
}

// bug-147 遗留（接口类型名·L3）：`cppType` 是否为某个 import 导出的**接口值视图**。
//   跨模块接口在 C++ 侧住在依赖模块命名空间里（lib 的 header 生成
//   `namespace aura_mod_x { struct Shape { 方法Fn..., GcObject* self }; }`），
//   `importedTypeCppName` 对接口不补 `*` ⇒ 形态正是 `ns::Iface`。
bool CgTypeSystem::isImportedIfaceViewTypeName(const std::string& cppType) const {
    if (cppType.empty()) return false;
    for (const auto& imp : C.mod.imports_) {
        if (imp.isBuiltin) continue;
        // 前缀有两种形态，必须都认：
        //   ① 非别名 import（以及 genRecordToViewIIFE 拼出的适配器名）走 `aura_mod_x::`；
        //   ② **别名** import 的 mapType 走 `alias::` —— 产物顶部生成了
        //      `namespace alias = aura_mod_x;`（见 mapType 的 namespacePrefix 分支），
        //      实测 `let s: lib.Shape` 的类型正是 `lib::Shape`。
        const std::string nsPrefix = imp.nsName + "::";
        const std::string aliasPrefix = imp.alias.empty() ? std::string() : (imp.alias + "::");
        std::string rest;
        if (cppType.rfind(nsPrefix, 0) == 0) rest = cppType.substr(nsPrefix.size());
        else if (!aliasPrefix.empty() && cppType.rfind(aliasPrefix, 0) == 0)
            rest = cppType.substr(aliasPrefix.size());
        else continue;
        if (const auto lt = rest.find('<'); lt != std::string::npos) rest = rest.substr(0, lt);
        if (C.env->isExportedIfaceFromPath(imp.path, rest)) return true;
    }
    return false;
}

// bug-147 遗留（接口类型名·L3）：带命名空间前缀的**接口**标注（别名 import 的 `lib.Shape`）。
//   跨模块接口在 C++ 侧是**值视图** `ns::Shape`（= { 方法Fn..., GcObject* self }），
//   与本地接口同一形态 ⇒ `mapType` 的命名空间前缀分支**不得补 `*`**
//   （补了会生成 `Shape* s_raw = p.get();`，g++ `cannot convert 'Pt*' to 'Shape*'`）。
//   判据 = 该标注所属 import 的**导出表种类**（`exports->types[name]` 是 InterfaceSemType）。
//   ⚠️ 为什么不用 `n.inferredType`：类型标注节点的回填只保证在**类型解析过**的路径上，
//      而 `mapType` 还有「函数签名/字段声明」等不经 resolveType 的调用点 ⇒ 单靠它会漏
//      （实测别名 let 形态就是漏的）。导出表判据与查询点无关，恒可用。
bool CgTypeSystem::isImportedIfaceTypeName(const NamedType& n) const {
    if (n.namespacePrefix.empty()) return false;
    if (n.inferredType && dynamic_cast<const InterfaceSemType*>(n.inferredType) != nullptr)
        return true;
    std::string auraFull;    // `lib.Shape`（源码形态）
    std::string cppFull;     // `aura_mod_x::Shape`（C++ 形态）
    for (auto& ns : n.namespacePrefix) { auraFull += ns + "."; cppFull += ns + "::"; }
    auraFull += n.name;
    cppFull += n.name;
    for (const auto& imp : C.mod.imports_) {
        if (imp.isBuiltin || imp.alias.empty()) continue;
        if (auraFull != (imp.alias + "." + n.name) && cppFull != (imp.nsName + "::" + n.name))
            continue;
        return C.env->isExportedIfaceFromPath(imp.path, n.name);
    }
    return false;
}

// feature-24 批 5（B7）：带命名空间前缀的**非 record** 导入类型（enum / interface /
//   类型别名 —— `using` 已含完整类型或值视图）标注：`mapType` 的命名空间前缀分支
//   不补 `*`（别名 import 的函数别名曾生成 `lib::Mapper*` → g++ cannot convert）。
//   record（含别名到 record，TypeFact::kind==Record 或底层 RecordSemType）仍是堆指针。
bool CgTypeSystem::isImportedValueLikeTypeName(const NamedType& n) const {
    if (n.namespacePrefix.empty()) return false;
    std::string auraFull, cppFull;
    for (const auto& ns : n.namespacePrefix) {
        auraFull += ns + ".";
        cppFull += ns + "::";
    }
    auraFull += n.name;
    cppFull += n.name;
    for (const auto& imp : C.mod.imports_) {
        if (imp.isBuiltin) continue;
        if (auraFull != (imp.alias + "." + n.name)
            && cppFull != (imp.nsName + "::" + n.name))
            continue;
        const meta::TypeFact* tf = C.env->exportedTypeFromPath(imp.path, n.name);
        if (!tf) continue;
        const bool isRecord = tf->kind == meta::TypeFact::Kind::Record
            || (tf->type && dynamic_cast<const RecordSemType*>(tf->type.get()) != nullptr);
        return !isRecord;
    }
    return false;
}

} // namespace Aura
