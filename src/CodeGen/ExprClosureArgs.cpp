#include "CgExprEmitter.h"
#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgStmtEmitter.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"
// bug-149：别名 import 成员值的判据要读导入模块的导出函数/构造器（批 4 起从 summary/ModuleView 查询）
//（CodeGen.h 对 ModuleExports 只有前置声明 ⇒ 必须拿到完整定义，与 CodeGen.cpp 同源）。
#include <algorithm>
#include <functional>
#include <sstream>

namespace Aura {
namespace {

// 参数/返回值 C++ 类型 → CallArg 形态判定与装拆箱转换（erased 边界专用）
//
// 🔴 feature-20 批 8（bug-108）：下列每个装/拆箱函数都多了一个 `isEnum` 形参 —— 它**必须**
//   由调用点用 `isEnumValueSemType(sem)`（CodeGen.h / ExprGen.cpp 的判据同源入口）算出，
//   调用点**不得**另造判据（本 feature 已因判据分叉吃过两次亏）。
//
//   为什么不能只看 C++ 名：enum 壳（`struct Color { enum class _Tag…; _Tag _tag; … }`）是
//   **值类型**、C++ 名**无 `*`**，而下面 `erasedIsPtrCpp` 的末行是「其余一律 GC 指针」
//   ⇒ 旧判据把 `Color` 当 `GcObject*`，产出 `static_cast<Color>(__v[0].v.p)` /
//   `static_cast<aura_rt::GcObject*>(Color::Red)` —— 坏 C++，且 `aurac` 零诊断（bug-108）。
//
//   值语义表示（**零 runtime 改动**：`CallArg` 只有 I64/F64/Ptr/Nonev 四槽 ⇒ enum 值经
//   **I64 槽** 承载 `_tag`，与 int/bool 同槽）：
//     · 装箱 `(int64_t)((EXPR)._tag)`   ← `_tag` = 壳的身份字段（DeclEnum.cpp:329）
//     · 拆箱 `<Shell>{static_cast<Shell::_Tag>(slot.v.i)}`
//       聚合初始化写法与 `DeclEnum.cpp:362` 的单例定义
//       `const Color Color::Red{Color::_Tag::Red};` **逐字同款**（壳 = 单非静态成员
//       `_tag` 的聚合 ⇒ `Shell{_Tag}` 合法，两形态（形态 1/2）同款 —— 形态 2 的关联值
//       走静态访问器，不进壳实例字段）。
bool erasedIsPtrCpp(const std::string& t) {
    if (t == "int32_t" || t == "double" || t == "bool") return false;
    if (t == "void" || t == "aura_rt::NoneType") return false;
    return true;   // 其余一律 GC 指针（T*/Optional*/Variant*/CallableObj*/auto 保守为指针）
}
// ============================================================
// bug-172（2026-12-13，业主裁定「继续修」）：`Any` 是**纯值**，不能走 Ptr 槽
// ------------------------------------------------------------
// 根因：本文件 `erasedIsPtrCpp` 的末行「其余一律 GC 指针」把
//   `aura_rt::reflect::Any`（24B 值结构体，`struct Any { const TypeInfo*; union v; Kind; }`，
//   **不继承 GcObject**）判成指针 ⇒ `static_cast<GcObject*>(Any值)` 坏 C++。
//
// **方案 A（装箱保真，本实现）**：把整个 `Any` 值装进 `Optional<Any>*`
//   （GC 堆对象，`Optional<Any>::desc()` 有 kind-aware 的 `anySlotOffsets` 扫描），
//   Ptr 槽承载该容器指针 ⇒ `type_` 与 `kind` 完整往返，A2「定型后 type_ 固定」不被破坏。
//   代价：每次经 thunk 一次 alloc（值化是少数路径，可接受）。
//   ⚠️ 曾考虑 `AnyBox : GcObject`，但那要动 GC desc / GcPtrLayout 注册 ⇒ 风险远大于收益。
//
// GC 安全（务必按此顺序，否则 compact 会留旧地址）：
//   ① 取出 `Any` 值；② 只在该值的 kind 是 Ptr 时把 `v.p` 放进 `GcObject*` 局部量并**立即根化**
//   （根槽 = 那个局部量本身）；③ alloc（make_none）期间 GC 会改写该局部量；
//   ④ alloc 之后**无 GC 点**，把更新后的指针写回 `__av.v.p` 再赋值进容器。
//   —— 不能直接 `make_optional<Any>(__av)`：形参值拷贝发生在 alloc **之前**，
//      alloc 移动对象后形参里是旧地址。
// ============================================================
std::string anyBoxToCallArg(const std::string& expr) {
    std::string s;
    s += "[&]() -> aura_rt::CallArg {\n";
    s += "            aura_rt::reflect::Any __av = (" + expr + ");\n";
    s += "            aura_rt::Optional<aura_rt::reflect::Any>* __ab;\n";
    // ⚠️ **只在 Ptr 通道**碰 union 成员：`v` 是 union，对 I64/F64 写 `v.p` 会把
    //    `v.i`/`v.f` 覆盖成 0（实测：`f(5)` 的装箱因此退化成 Any{I64, 0}）。
    s += "            if (__av.kind == aura_rt::reflect::Any::Kind::Ptr) {\n";
    s += "                aura_rt::GcObject* __ap = __av.v.p;\n";
    s += "                aura_rt::GcRootHandle<aura_rt::GcObject*> __ag(__ap);\n";
    s += "                __ab = aura_rt::make_none<aura_rt::reflect::Any>();\n";
    s += "                __av.v.p = __ap;             // alloc 后的新地址（此后无 GC 点）\n";
    s += "            } else {\n";
    s += "                __ab = aura_rt::make_none<aura_rt::reflect::Any>();\n";
    s += "            }\n";
    s += "            __ab->has_value_ = true;\n";
    s += "            __ab->value_ = __av;\n";
    s += "            return aura_rt::CallArg::of(static_cast<aura_rt::GcObject*>(__ab));\n";
    s += "        }()";
    return s;
}
// `Any` 的 CallArg → `Any` 值（`Optional<Any>* → unwrap()`，unwrap 按值返回）
std::string anyUnboxFromCallArg(const std::string& slot) {
    std::string s;
    s += "[&]() -> aura_rt::reflect::Any {\n";
    s += "            auto* __bo = static_cast<aura_rt::Optional<aura_rt::reflect::Any>*>("
       + slot + ".v.p);\n";
    s += "            aura_rt::reflect::Any __rv{};\n";
    s += "            if (__bo && __bo->has_value_) __rv = __bo->unwrap();\n";
    s += "            return __rv;\n";
    s += "        }()";
    return s;
}
//   Scheme B 批 1（bug-141 遗留）：又加了一个 `isInlineU` 形参 —— 语义是「该值是
//   **纯值变体 union**（`aura_rt::ValueVariant<Ts...>`，≤16 字节、无 GC 指针）」。
//   同样必须由调用点用**同一个 SemType** 算出（`isErasedInlineU(sem)`，CodeGen 成员），
//   不得在此另造判据：本文件已有 bug-108 的判据分叉教训。
std::string erasedKindName(const std::string& t, bool isEnum, bool isInlineU) {
    // Scheme B 批 1：纯值变体 union 走 **Inline** 槽（16 字节内联，无 GC 指针）
    if (isInlineU) return "aura_rt::CallArg::Kind::Inline";
    // enum 值经 I64 槽承载（与 int/bool 同槽）——必须与下面装/拆箱表达式**同源**
    if (isEnum) return "aura_rt::CallArg::Kind::I64";
    if (t == "double") return "aura_rt::CallArg::Kind::F64";
    if (!erasedIsPtrCpp(t)) return "aura_rt::CallArg::Kind::I64";
    return "aura_rt::CallArg::Kind::Ptr";
}
// 实参表达式 → CallArg::of 参数（值提升 / GC 指针上转 GcObject* / enum 取 _tag）
// ⚠️ inlineU 分支要求 `expr` 是**左值**（取地址）：调用点必须先物化临时变量。
std::string erasedArgToCallArg(const std::string& cppTy, const std::string& expr,
                               bool isEnum, bool isInlineU,
                               const std::string& viewBoxTy) {
    // 批 10（bug-192，L1）：**接口视图是 C++ 值类型**（{ 方法Fn..., GcObject* self }，
    //   不继承 GcObject）⇒ 既不能 `static_cast<GcObject*>(视图值)`（坏 C++），也可能超
    //   `CallArg::Inline` 的 16B 槽（2 个 Fn + self = 24B）⇒ 堆装箱进 `<View>Box`、Ptr 槽承载。
    //   `viewBoxTy` 由**调用点**用 `ifaceViewBoxCppOf(cppTy)` 算出（非视图 ⇒ 空串 ⇒
    //   以下既有分支逐字不变，零漂移）；本函数保持文件内静态函数、不接触 CodeGenerator 成员。
    //   GC 顺序与 `anyBoxToCallArg` **同构**（视图的 self 是 GC 指针，alloc 期间 compact
    //   会改写根槽）：① 视图值落地到局部量；② self 取进 `GcObject*` 并立即根化；
    //   ③ gc_alloc（可能 GC）；④ 之后**无 GC 点**，把新地址写回视图再装进 box。
    if (!viewBoxTy.empty()) {
        return "[&]() -> aura_rt::CallArg { "
               "auto __iv = (" + expr + "); "
               "aura_rt::GcObject* __is = __iv.self; "
               "aura_rt::GcRootHandle<aura_rt::GcObject*> __ig(__is); "
               "auto* __ib = aura_rt::gc_alloc<" + viewBoxTy + ">(&" + viewBoxTy + "::desc()); "
               "__iv.self = __ig.get(); "
               "__ib->v = __iv; "
               "return aura_rt::CallArg::of(static_cast<aura_rt::GcObject*>(__ib)); "
               "}()";
    }
    // bug-172：`Any` 纯值 → 装箱进 Optional<Any>* 走 Ptr 槽（保 type_/kind 完整）
    if (cppTy == "aura_rt::reflect::Any") return anyBoxToCallArg(expr);
    if (isInlineU)
        return "aura_rt::CallArg::ofInline(&(" + expr + "), sizeof(" + cppTy + "))";
    if (isEnum) return "(int64_t)((" + expr + ")._tag)";
    if (!erasedIsPtrCpp(cppTy))
        return cppTy == "double" ? "(double)(" + expr + ")" : "(int64_t)(" + expr + ")";
    return "static_cast<aura_rt::GcObject*>(" + expr + ")";
}
// 适配函数内：CallArg 槽值 → 目标形参 C++ 值
std::string erasedSlotToParam(const std::string& cppTy, const std::string& slot,
                              bool isEnum, bool isInlineU,
                              const std::string& viewBoxTy) {
    // 批 10（bug-192）：CallArg 的 Ptr 槽 → `<View>Box*` → 取回视图值（与装箱侧配套）。
    //   box 由装箱侧保证非空 ⇒ 不判空（与旧 `static_cast<View>(v.p)` 同款，不新增 null 路径）。
    if (!viewBoxTy.empty())
        return "static_cast<" + viewBoxTy + "*>(" + slot + ".v.p)->v";
    // bug-172：`Any` 形参 ← Optional<Any>* 容器解箱（与 anyBoxToCallArg 配套）
    if (cppTy == "aura_rt::reflect::Any") return anyUnboxFromCallArg(slot);
    // Scheme B 批 1：内联槽按 T 尺寸 memcpy 出值（`inlineAs` 内有 static_assert ≤16）
    if (isInlineU) return "aura_rt::inlineAs<" + cppTy + ">(" + slot + ")";
    if (isEnum) return cppTy + "{static_cast<" + cppTy + "::_Tag>(" + slot + ".v.i)}";
    if (!erasedIsPtrCpp(cppTy)) {
        if (cppTy == "double") return "(" + slot + ".v.f)";
        std::string castTy = cppTy == "bool" ? "bool" : "int32_t";
        return "(" + castTy + ")(" + slot + ".v.i)";
    }
    return "static_cast<" + cppTy + ">(" + slot + ".v.p)";
}
// 适配函数内：invoke 返回值 → CallArg（void/None 先执行调用后返回 none）
std::string erasedRetToCallArg(const std::string& retCpp, const std::string& call,
                               bool isEnum, bool isInlineU,
                               const std::string& viewBoxTy) {
    if (retCpp == "void" || retCpp == "aura_rt::NoneType")
        return call + ";\n" + std::string(10, ' ') + "return aura_rt::CallArg::none();";
    // 批 10（bug-192，L1）：**接口方法返回视图值** ⇒ 堆装箱后再进 Ptr 槽。
    //   GC 顺序与 `anyBoxToCallArg` / `erasedArgToCallArg` 同构：视图值先落地，
    //   self 取进 GcObject* 并根化，gc_alloc 之后把新地址写回视图再装进 box。
    //   续行缩进 `std::string(10, ' ')` 与 isInlineU 分支同款（对齐 adapt 函数体）。
    if (!viewBoxTy.empty())
        return "auto __rv = (" + call + ");\n" + std::string(10, ' ')
             + "aura_rt::GcObject* __rs = __rv.self;\n" + std::string(10, ' ')
             + "aura_rt::GcRootHandle<aura_rt::GcObject*> __rg(__rs);\n" + std::string(10, ' ')
             + "auto* __rb = aura_rt::gc_alloc<" + viewBoxTy + ">(&" + viewBoxTy + "::desc());\n"
             + std::string(10, ' ')
             + "__rv.self = __rg.get();\n" + std::string(10, ' ')
             + "__rb->v = __rv;\n" + std::string(10, ' ')
             + "return aura_rt::CallArg::of(static_cast<aura_rt::GcObject*>(__rb));";
    // bug-172：`Any` 返回值 → 装箱进 Optional<Any>*（保真 type_/kind），Ptr 槽承载
    if (retCpp == "aura_rt::reflect::Any")
        return "return " + anyBoxToCallArg(call) + ";";
    // Scheme B 批 1：纯值变体 union ⇒ 先物化（ofInline 要取地址），再内联拷贝
    if (isInlineU)
        return "auto __rv = (" + call + ");\n" + std::string(10, ' ')
             + "return aura_rt::CallArg::ofInline(&__rv, sizeof(__rv));";
    if (isEnum) return "return aura_rt::CallArg::of((int64_t)((" + call + ")._tag));";
    std::string cast = !erasedIsPtrCpp(retCpp)
        ? (retCpp == "double" ? "(double)(" + call + ")"
                              : "(int64_t)(" + call + ")")
        : "static_cast<aura_rt::GcObject*>(" + call + ")";
    return "return aura_rt::CallArg::of(" + cast + ");";
}
// 调用端：invokeErased 返回 CallArg → 期望 C++ 返回类型
std::string erasedResultUnpack(const std::string& retCpp, const std::string& var,
                               bool isEnum, bool isInlineU,
                               const std::string& viewBoxTy) {
    // 批 10（bug-192）：期望值是视图 ⇒ 从 Ptr 槽的 `<View>Box*` 取回 `v`（与装箱侧配套）。
    if (!viewBoxTy.empty())
        return "static_cast<" + viewBoxTy + "*>(" + var + ".v.p)->v";
    // bug-172：`Any` 期望返回 ← Optional<Any>* 容器解箱（与 anyBoxToCallArg 配套）
    if (retCpp == "aura_rt::reflect::Any") return anyUnboxFromCallArg(var);
    if (isInlineU) return "aura_rt::inlineAs<" + retCpp + ">(" + var + ")";
    if (isEnum) return retCpp + "{static_cast<" + retCpp + "::_Tag>(" + var + ".v.i)}";
    if (retCpp == "int32_t") return "(int32_t)(" + var + ".v.i)";
    if (retCpp == "bool")    return "(bool)(" + var + ".v.i)";
    if (retCpp == "double")  return "(" + var + ".v.f)";
    return "static_cast<" + retCpp + ">(" + var + ".v.p)";
}
// 向量连接（小列表辅助）
std::string erasedJoin(const std::vector<std::string>& v, const std::string& sep) {
    std::string s;
    for (size_t i = 0; i < v.size(); ++i)
        s += (i ? sep : "") + v[i];
    return s;
}

} // namespace

std::string CgExprEmitter::callableObjCppOf(const FuncSemType& sig) {
    std::string s = "aura_rt::CallableObj<";
    s += sig.returnType ? C.typeSys->mapSemType(*sig.returnType) : "void";
    for (const auto & paramType : sig.paramTypes) {
        s += ", ";
        s += paramType ? C.typeSys->mapSemType(*paramType) : "auto";
    }
    return s + ">*";
}

std::string CgExprEmitter::namedFnCppName(const std::string& auraName) const {
    // 具名函数 C++ 直呼名（与 genCallExpr 直呼一致；内建关键字映射已由
    // genCallExpr 前置拦截，值包装仅剩用户函数名）
    return meta::AuraNames::safeName(auraName);
}

bool CgExprEmitter::calleeVarIsErased(const std::string& calleeName) const {
    // safeName 可能已被调用方转好；此处兼容 raw name 查询（genIdentifier 内部用 safeName）
    // feature-15 S9-C3：判据统一到 `C.syms.gcRootTypes_`（原名字集判定与下面的类型查表完全重复，已合并）
    auto isErased = [this](const std::string& n) {
        const auto it = C.syms.gcRootTypes_.find(n);
        return it != C.syms.gcRootTypes_.end() && it->second == "aura_rt::CallableErased*";
    };
    return isErased(calleeName) || isErased(meta::AuraNames::safeName(calleeName));
}

// genErasedWrap — 值包装（C4e+C4f）。spec.kind 决定目标实现形态：
//   kind0/4 目标直接是堆对象（CallableObj 值 / record functor）——无派生 struct；
//   kind1/2/3 生成 __wN（CallableObj 派生，零捕获或 cap_recv 槽）+ __erased_N adapt。
// C4f reinterpret 修正：target 槽静态类型 CallableObj<int64_t>* 与被包装派生/record
// 无继承关系——装填与还原均经 GcObject* 中转（单继承无虚 → 指针值不变；desc 只按
// 槽位偏移追踪指针，不依赖静态类型）。
std::string CgExprEmitter::genErasedWrap(const ErasedWrapSpec& spec) {
    const FuncSemType& sig = *spec.sig;
    // 签名 C++ 参数/返回
    std::string retCpp = sig.returnType ? C.typeSys->mapSemType(*sig.returnType) : "void";
    if (retCpp == "aura_rt::NoneType") retCpp = "void";   // 对齐 funSignature None→void
    // 批 10（bug-192，L1）：返回位是接口视图 ⇒ 装箱容器名（非视图 ⇒ 空串 ⇒ 零漂移）。
    const std::string retViewBox = C.typeSys->ifaceViewBoxCppOf(retCpp);
    std::vector<std::string> paramCpp;
    // 批 10：逐参的视图装箱容器名 —— 判据吃的是与 `paramCpp` **同一个** mapSemType 结果
    //   （与 paramIsEnum / paramIsInlineU 同款「判据同源」纪律）。
    std::vector<std::string> paramViewBox;
    for (auto& p : sig.paramTypes) {
        std::string pCpp = p ? C.typeSys->mapSemType(*p) : "auto";
        paramViewBox.push_back(C.typeSys->ifaceViewBoxCppOf(pCpp));
        paramCpp.push_back(std::move(pCpp));
    }
    // 🔴 feature-20 批 8（bug-108）：逐参/返回的 **enum 值语义** 标记 —— 判据同源
    //   （`isEnumValueSemType(sig.paramTypes[i])` / `(sig.returnType)`），输入就是**生成
    //   `paramCpp` / `retCpp` 用的同一个 SemType** ⇒ 判据与 C++ 类型串**不可能漂移**。
    //   ⚠️ 不得用「C++ 名是否以 `*` 结尾」替代：enum 壳名无 `*` 却是值类型（见文件头注释）。
    std::vector<bool> paramIsEnum;
    paramIsEnum.reserve(sig.paramTypes.size());
    for (auto& p : sig.paramTypes) paramIsEnum.push_back(isEnumValueSemType(p.get()));
    const bool retIsEnum = isEnumValueSemType(sig.returnType.get());
    // Scheme B 批 1（bug-141 遗留）：**纯值变体 union** 的入参/返回走 `CallArg::Inline`
    //   槽（16B 内联拷贝）。判据同源（`isErasedInlineU` 吃的是同一批 SemType），
    //   与上面 enum 的 `isEnumValueSemType` 同款 —— 不允许在 helper 里另造判据。
    std::vector<bool> paramIsInlineU;
    paramIsInlineU.reserve(sig.paramTypes.size());
    for (auto& p : sig.paramTypes) paramIsInlineU.push_back(isErasedInlineU(p.get()));
    const bool retIsInlineU = isErasedInlineU(sig.returnType.get());
    std::string base = "aura_rt::CallableObj<" + retCpp
        + (paramCpp.empty() ? "" : ", " + erasedJoin(paramCpp, ", ")) + ">";
    std::string basePtr = base + "*";   // CallableObj 值 = GC 堆指针
    const int n = static_cast<int>(C.fn.erasedCounter_++);

    std::ostringstream oss;
    oss << "[&]() -> aura_rt::CallableErased* {\n";
    C.out.indentLevel_++;

    // ---- 1. target 值保护（alloc 窗口）----
    // kind3：receiver 句柄（cap_recv 填槽源）
    std::string targetHandle;   // make_erased 的 target 表达式
    std::string recvHandle;
    if (spec.kind == 3) {
        recvHandle = "__cr_" + std::to_string(n);
        oss << C.indentStr() << "auto* __v_" << n << " = (" << spec.expr << ");\n";
        oss << C.indentStr() << "aura_rt::GcRootHandle<" << spec.recvCppType
            << "> " << recvHandle << "(__v_" << n << ");\n";
    } else if (spec.kind == 0) {
        targetHandle = "__h0_" + std::to_string(n);
        oss << C.indentStr() << "auto* __v0_" << n << " = (" << spec.expr << ");\n";
        oss << C.indentStr() << "aura_rt::GcRootHandle<" << basePtr
            << "> " << targetHandle << "(__v0_" << n << ");\n";
    } else if (spec.kind == 4) {
        targetHandle = "__hr_" + std::to_string(n);
        oss << C.indentStr() << "auto* __vr_" << n << " = (" << spec.expr << ");\n";
        oss << C.indentStr() << "aura_rt::GcRootHandle<" << spec.fnCppName
            << "*> " << targetHandle << "(__vr_" << n << ");\n";
    }

    // ---- 2. 派生 CallableObj 包装（kind1/2/3）----
    std::string wrapperCls, wrapperHandle;
    if (spec.kind >= 1 && spec.kind <= 3) {
        wrapperCls = (spec.kind == 3 ? "__mv_" : spec.kind == 2 ? "__ctorref_" : "__fnval_")
            + std::to_string(n);
        wrapperHandle = "__wo_" + std::to_string(n);
        oss << C.indentStr() << "struct " << wrapperCls << " final : " << base << " {\n";
        C.out.indentLevel_++;
        if (spec.kind == 3) {
            oss << C.indentStr() << spec.recvCppType << " cap_recv;\n";
            oss << C.indentStr() << "static " << retCpp << " __invoke(" << base
                << "* __self";
            for (size_t i = 0; i < paramCpp.size(); ++i)
                oss << ", " << paramCpp[i] << " a" << i;
            oss << ") {\n";
            C.out.indentLevel_++;
            oss << C.indentStr() << "auto* __c = static_cast<" << wrapperCls << "*>(__self);\n";
            oss << C.indentStr() << (retCpp == "void" ? "" : "return ")
                << "__c->cap_recv->" << meta::AuraNames::safeName(spec.member) << "(";
            for (size_t i = 0; i < paramCpp.size(); ++i) {
                if (i > 0) oss << ", ";
                oss << "a" << i;
            }
            oss << ");\n";
            C.out.indentLevel_--;
            oss << C.indentStr() << "}\n";
            oss << C.indentStr()
                << "static const aura_rt::TypeDescriptor& desc() {\n";
            C.out.indentLevel_++;
            oss << C.indentStr()
                << "static const size_t _ptrs[] = { offsetof(" << wrapperCls
                << ", cap_recv) };\n";
            oss << C.indentStr()
                << "static const aura_rt::TypeDescriptor d = { sizeof(" << wrapperCls
                << "), 1, _ptrs };\n";
            oss << C.indentStr() << "return d;\n";
            C.out.indentLevel_--;
            oss << C.indentStr() << "}\n";
        } else {
            // 零捕获：转发具名函数 / 构造器
            // bug-147 遗留：`fnNs` 非空（非别名 import）时拼 `ns::` + safeName(name)
            // bug-149：kind2（构造器引用）也要带 `fnNs::` —— 别名 import 的构造器值
            //   `let k = lib.Box` 的 C++ 转发名是 `lib::Box_ctor`（依赖模块为 record 生成
            //   静态工厂，与调用形态 `lib.Box(7)` → `lib::Box_ctor(7)` 同源，
            //   见 ExprMethodCall.cpp:1006-1012）。kind2 原只由本模块 record 名命中
            //   （`C.types.registeredTypes_`），`fnNs` 恒空 ⇒ 加前缀是纯扩展、零回归。
            //   （注：别名 ctor 值目前在 Sema 侧还不可达 —— 符号被抢占，见 bug-152；
            //    本处改动是让 CodeGen 面在 Sema 修好后无需二次改动。）
            // N-30（FC4-6）：转发名必须显式限定——`__fnval_N::__invoke` 是本类静态成员，
            //   裸名 `desc`/`invoke` 会命中继承自 CallableObj 的同名成员（desc()/invoke 槽）。
            //   fnNs 空（仅直调 CodeGen 的测试，用户符号在全局）⇒ 用全局限定 `::name`。
            const std::string nsFwd = spec.fnNs.empty() ? "::" : spec.fnNs + "::";
            std::string fwd = spec.kind == 2
                ? nsFwd + meta::AuraNames::safeName(spec.fnCppName) + "_ctor"
                : nsFwd + namedFnCppName(spec.fnCppName);
            oss << C.indentStr() << "static " << retCpp << " __invoke(" << base
                << "* __self";
            for (size_t i = 0; i < paramCpp.size(); ++i)
                oss << ", " << paramCpp[i] << " a" << i;
            oss << ") {\n";
            C.out.indentLevel_++;
            oss << C.indentStr() << "(void)__self;\n";
            oss << C.indentStr() << (retCpp == "void" ? "" : "return ")
                << fwd << "(";
            for (size_t i = 0; i < paramCpp.size(); ++i) {
                if (i > 0) oss << ", ";
                oss << "a" << i;
            }
            oss << ");\n";
            C.out.indentLevel_--;
            oss << C.indentStr() << "}\n";
            oss << C.indentStr()
                << "static const aura_rt::TypeDescriptor& desc() {\n";
            C.out.indentLevel_++;
            oss << C.indentStr()
                << "static const aura_rt::TypeDescriptor d = { sizeof(" << wrapperCls
                << "), 0, nullptr };\n";
            oss << C.indentStr() << "return d;\n";
            C.out.indentLevel_--;
            oss << C.indentStr() << "}\n";
        }
        C.out.indentLevel_--;
        oss << C.indentStr() << "};\n";
        // 分配 + 句柄化 + 填槽
        oss << C.indentStr() << "auto* __o_" << n << " = aura_rt::gc_alloc_callable<"
            << wrapperCls << ">();\n";
        oss << C.indentStr() << "aura_rt::GcRootHandle<" << wrapperCls
            << "*> " << wrapperHandle << "(__o_" << n << ");\n";
        if (spec.kind == 3)
            oss << C.indentStr() << wrapperHandle << ".get()->cap_recv = "
                << recvHandle << ".get();\n";
    }

    // ---- 3. adapt 载体 struct（__erased_N::__adapt）----
    std::string adaptCls = "__erased_" + std::to_string(n);
    oss << C.indentStr() << "struct " << adaptCls << " {\n";
    C.out.indentLevel_++;
    oss << C.indentStr()
        << "static aura_rt::CallArg __adapt(aura_rt::CallableErased* __e, "
           "const aura_rt::CallArg* __v, size_t __n) {\n";
    C.out.indentLevel_++;
    // 校验：argc + 逐参 kind
    oss << C.indentStr() << "if (__n != " << paramCpp.size();
    for (size_t i = 0; i < paramCpp.size(); ++i)
        oss << " || __v[" << i << "].kind != " << erasedKindName(paramCpp[i], paramIsEnum[i], paramIsInlineU[i]);
    std::string sigText = "(";
    for (size_t i = 0; i < paramCpp.size(); ++i) {
        if (i > 0) sigText += ", ";
        sigText += paramCpp[i];
    }
    sigText += ")->" + retCpp;
    oss << ")\n" << C.indentStr()
        << "  throw aura_rt::make_runtime_error(\"callable expects " << sigText
        << ", got mismatched arguments\");\n";
    // target 还原（GcObject* 中转 reinterpret，C4f 修正）
    std::string tgtTy;
    if (spec.kind >= 1 && spec.kind <= 3) tgtTy = wrapperCls + "*";
    else if (spec.kind == 0) tgtTy = basePtr;
    else tgtTy = spec.fnCppName + "*";
    oss << C.indentStr() << "auto* __t = static_cast<" << tgtTy
        << ">(static_cast<aura_rt::GcObject*>(__e->target));\n";
    // 调用 + 返回打包（kind4 = record functor：invoke 是 record 成员函数，不带 self）
    std::string call = spec.kind == 4
        ? "__t->invoke("
        : "__t->invoke(__t";
    for (size_t i = 0; i < paramCpp.size(); ++i) {
        if (spec.kind != 4 || i > 0) call += ", ";
        call += erasedSlotToParam(paramCpp[i], "__v[" + std::to_string(i) + "]", paramIsEnum[i], paramIsInlineU[i], paramViewBox[i]);
    }
    call += ')';
    oss << C.indentStr() << erasedRetToCallArg(retCpp, call, retIsEnum, retIsInlineU, retViewBox) << "\n";
    C.out.indentLevel_--;
    oss << C.indentStr() << "}\n";
    C.out.indentLevel_--;
    oss << C.indentStr() << "};\n";

    // ---- 4. make_erased ----
    std::string targetExpr;
    // A9（bugprone-branch-clone）：kind 0（Callable 值拷贝）与 kind 4（functor record）
    // 都是「直接取目标值句柄」；原来的 `else if (kind == 0) X; else X;` 两支完全等价
    // ⇒ 合并为单一 else（kind 1-3 才用 wrapperHandle 派生的包装对象）。
    if (spec.kind >= 1 && spec.kind <= 3) targetExpr = wrapperHandle + ".get()";
    else targetExpr = targetHandle + ".get()";   // kind 0 / 4
    std::string sigId = "aura_rt::callable_sig_id(\"" + sigText + "\")";
    std::string uint64_t_cast = "static_cast<aura_rt::CallableObj<int64_t>*>("
        "static_cast<aura_rt::GcObject*>(" + targetExpr + "))";
    oss << C.indentStr() << "return aura_rt::make_erased(&" << adaptCls
        << "::__adapt, " << sigId << ", " << uint64_t_cast << ");\n";
    C.out.indentLevel_--;
    oss << C.indentStr() << "}()";
    return oss.str();
}

// genCallableObjValueWrap — 函数名/方法值/构造器引用 → CallableObj<sig>* 值
//（第 2 层目标：无标注 `let f = double` / `let h = p.next` / `let k = Point`）。
// 只处理 kind1/2/3；返回 alloc 派生包装的 IIFE 文本。
std::string CgExprEmitter::genCallableObjValueWrap(const ErasedWrapSpec& spec,
                                                   FunctionGenContext* c) {
    const FuncSemType& sig = *spec.sig;
    std::string retCpp = sig.returnType ? C.typeSys->mapSemType(*sig.returnType) : "void";
    if (retCpp == "aura_rt::NoneType") retCpp = "void";
    // bug-186（批 7，bug-173 的回归）：**返回位 `Any` 被 A1 特化**的函数作为值被取用
    //   ⇒ 按**声明类型**（动态 `Any`）构造 `CallableObj<...Any...>`，thunk 内部调特化后
    //   的 `f()` 再装箱。核心洞察：**Sema 眼里 `f` 的类型始终是 `fun() -> Any`**（声明
    //   如此），特化只是 CodeGen 的内部优化，不能改变对外可见的函数类型。
    //   ⚠️ **只在 `spec.declaredAnyRet` 显式置位时生效**，不能无条件按
    //      `AnySemType{inner 非空}` 判定 —— 符号表 materialize 的 `_aura_mat_*`
    //      （`CodeGen.cpp:1131`）走同一入口，它要的是**特化后的真实类型**
    //      （`CallableObj<int32_t>` + `__adapt` 里按 int 转发）。无条件改会让
    //      `GcRootHandle<CallableObj<int32_t>*>` 收到 `CallableObj<Any>*` ⇒ 实测编译失败。
    //   ⚠️ 只覆盖「返回 `Any` 且 inner 非空」这一种；其它函数类型的值化形态不动
    //      （缺陷 X：命名函数作 `fun(...)` 实参生成裸指针 —— 批 8 的活）。
    const SemType* anyRetInner = spec.boxRetInner;   // 非空 ⇒ 返回位要装箱成 Any 值
    if (spec.declaredAnyRet) {
        retCpp = "aura_rt::reflect::Any";            // 对外可见类型 = Aura 声明类型
    }
    std::vector<std::string> paramCpp;
    for (auto& p : sig.paramTypes)
        paramCpp.push_back(p ? C.typeSys->mapSemType(*p) : "auto");
    const std::string base = "aura_rt::CallableObj<" + retCpp
        + (paramCpp.empty() ? "" : ", " + erasedJoin(paramCpp, ", ")) + ">";
    const int n = static_cast<int>(C.fn.erasedCounter_++);
    const std::string cls = (spec.kind == 3 ? "__mv_" : spec.kind == 2 ? "__ctorref_" : "__fnval_")
        + std::to_string(n);

    std::ostringstream oss;
    oss << "[&]() -> " << base << "* {\n";
    C.out.indentLevel_++;
    std::string recvHandle;
    if (spec.kind == 3) {
        recvHandle = "__cr_" + std::to_string(n);
        // receiver 句柄（cap_recv 填槽源——GC alloc 窗口与后续调用均安全）
        oss << C.indentStr() << "auto* __rv_" << n << " = (" << spec.expr << ");\n";
        oss << C.indentStr() << "aura_rt::GcRootHandle<" << spec.recvCppType
            << "> " << recvHandle << "(__rv_" << n << ");\n";
    }
    oss << C.indentStr() << "struct " << cls << " final : " << base << " {\n";
    C.out.indentLevel_++;
    if (spec.kind == 3) {
        oss << C.indentStr() << spec.recvCppType << " cap_recv;\n";
        oss << C.indentStr() << "static " << retCpp << " __invoke(" << base << "* __self";
        for (size_t i = 0; i < paramCpp.size(); ++i)
            oss << ", " << paramCpp[i] << " a" << i;
        oss << ") {\n";
        C.out.indentLevel_++;
        oss << C.indentStr() << "auto* __c = static_cast<" << cls << "*>(__self);\n";
        // ============================================================
        // bug-171（2026-12-13）：impl 方法的方法体住在 `Adapter::methodImpl` 里
        //   ⇒ 方法值转发必须走适配器，不能再发 `cap_recv->side()`（record 已无该成员）。
        // 形态选择：`__c->cap_recv` **就是 owner** ⇒ 直接 `Adapter::sideImpl(__c->cap_recv, …)`
        //   （零分配）。这与 out.md §4.3 的「装箱 + sideFn」**语义等价**
        //   （`sideFn(self)` 内部也只是 `sideImpl(self->owner)`），但省掉一次 gcConstruct。
        //   只有接口视图/接口值才真的需要适配器对象。
        // ============================================================
        std::string implTarget;
        {
            // feature-24 批 5（A2）：方法值物化走适配器 —— 判据/名字统一由 env 查询
            //   （summary MethodFact::implIface + ifaceMethodHasAdapterImpl +
            //   adapterOwner/adapterCppName；本地/导入同一出口）。
            std::string recvSpelling = spec.recvCppType;
            if (!recvSpelling.empty() && recvSpelling.back() == '*') recvSpelling.pop_back();
            const meta::MethodFact* mf = C.env->method(recvSpelling, spec.member);
            if (!mf && recvSpelling.find('<') != std::string::npos)
                mf = C.env->method(recvSpelling.substr(0, recvSpelling.find('<')), spec.member);
            if (mf && mf->implIface) {
                const std::string ifaceSpelling = !mf->implIfaceSpelling.empty()
                    ? mf->implIfaceSpelling : mf->implIface->name;
                if (C.decls->ifaceMethodHasAdapterImpl(ifaceSpelling, spec.member)) {
                    const auto aref = C.env->adapterRef(recvSpelling, ifaceSpelling, spec.member,
                                                      /*wantImpl=*/true);
                    if (aref.hasOwner && !aref.cppName.empty()) implTarget = aref.cppName;
                }
            }
        }
        oss << C.indentStr() << (retCpp == "void" ? "" : "return ")
            << (implTarget.empty()
                    ? ("__c->cap_recv->" + meta::AuraNames::safeName(spec.member) + "(")
                    : (implTarget + "(__c->cap_recv"));
        for (size_t i = 0; i < paramCpp.size(); ++i) {
            if (i > 0 || !implTarget.empty()) oss << ", ";
            oss << "a" << i;
        }
        oss << ");\n";
        C.out.indentLevel_--;
        oss << C.indentStr() << "}\n";
        oss << C.indentStr() << "static const aura_rt::TypeDescriptor& desc() {\n";
        C.out.indentLevel_++;
        oss << C.indentStr() << "static const size_t _ptrs[] = { offsetof(" << cls
            << ", cap_recv) };\n";
        oss << C.indentStr() << "static const aura_rt::TypeDescriptor d = { sizeof(" << cls
            << "), 1, _ptrs };\n";
        oss << C.indentStr() << "return d;\n";
        C.out.indentLevel_--;
        oss << C.indentStr() << "}\n";
    } else {
        // bug-149：kind2 同样带 `fnNs::`（别名 import 的构造器值 = `lib::Box_ctor`），
        //   与上方 genErasedWrap 的同一处拼接保持**逐字同构**（两处都必须改）。
        // N-30（FC4-6）：空 fnNs（直调 CodeGen 测试的全局符号）用 `::` 全局限定，
        //   避免裸名 desc/invoke 命中 CallableObj 成员。
        const std::string nsFwd = spec.fnNs.empty() ? "::" : spec.fnNs + "::";
        const std::string fwd = spec.kind == 2 ? nsFwd + meta::AuraNames::safeName(spec.fnCppName) + "_ctor"
                                         : nsFwd + namedFnCppName(spec.fnCppName);
        oss << C.indentStr() << "static " << retCpp << " __invoke(" << base << "* __self";
        for (size_t i = 0; i < paramCpp.size(); ++i)
            oss << ", " << paramCpp[i] << " a" << i;
        oss << ") {\n";
        C.out.indentLevel_++;
        oss << C.indentStr() << "(void)__self;\n";
        // bug-186：返回位 `Any` 被 A1 特化时，转发调用的结果要先**装箱**成 Any 值
        //   再返回（`fwd` 是特化后的 `int32_t f`，直接 return 会 from int 到 Any 编译失败）。
        //   复用 genAnyBoxing（唯一装箱通道），不另造发射。
        std::string callArgs;
        for (size_t i = 0; i < paramCpp.size(); ++i) {
            if (i > 0) callArgs += ", ";
            callArgs += "a" + std::to_string(i);
        }
        const std::string callExpr = fwd + "(" + callArgs + ")";
        oss << C.indentStr() << (retCpp == "void" ? "" : "return ")
            << (anyRetInner && c ? genAnyBoxing(*anyRetInner, callExpr, *c) : callExpr)
            << ";\n";
        C.out.indentLevel_--;
        oss << C.indentStr() << "}\n";
        oss << C.indentStr() << "static const aura_rt::TypeDescriptor& desc() {\n";
        C.out.indentLevel_++;
        oss << C.indentStr() << "static const aura_rt::TypeDescriptor d = { sizeof(" << cls
            << "), 0, nullptr };\n";
        oss << C.indentStr() << "return d;\n";
        C.out.indentLevel_--;
        oss << C.indentStr() << "}\n";
    }
    C.out.indentLevel_--;
    oss << C.indentStr() << "};\n";
    // 分配 + （kind3）填槽。零捕获形态分配后无二次 alloc，直接返回；
    // kind3 填槽后 cap_recv 由槽 desc 追踪，句柄在返回后析构无碍（无后续 alloc）。
    oss << C.indentStr() << "auto* __o = aura_rt::gc_alloc_callable<" << cls << ">();\n";
    if (spec.kind == 3)
        oss << C.indentStr() << "__o->cap_recv = " << recvHandle << ".get();\n";
    oss << C.indentStr() << "return static_cast<" << base << "*>(__o);\n";
    C.out.indentLevel_--;
    oss << C.indentStr() << "}()";
    // feature-07 Step 4（C6/C7 配合）：本函数产出的也是同形 [&]() -> CallableObj<…>*
    // 值（initIsNewClosure 会命中）。原「回填基类类型成员以防 stale 值」的信号族
    // 已于 feature-15 S2-3 删除：该路径写入的 cppBase 恒配 cppBaseIsCoro=false，
    // 而 StmtLet 的两个 cppBase 消费分支都以 cppBaseIsCoro==true 为前置 ⇒ 从未被消费
    //（详见 change.md §5.3）。本函数是值包装（不返回 ClosureProps），无需补填。
    return oss.str();
}

// genMonoWrap — feature-12 批次 2（__MonoWrap 桥，2026-09-15）。
// F 闭包产物（__GcUClosure_N*，多态 operator()）无法满足 CallableObj<U,T>* 形参
//（单态 invoke 槽契约）——"洞 B"。桥在【需求点】把上下文已知的 U/T 固化下来，
// 用 decltype 表达 F 闭包具体类型（零文本解析、零跨函数查表）。
//
//   aura_rt::make_mono_wrap<std::remove_pointer_t<decltype(EXPR)>, U, T>(EXPR)
//
// ⚠️ decltype 是 unevaluated context——EXPR（可能含 IIFE/函数调用）只求值一次。
// ⚠️ FCls 必须取【具体实例化类型】：GcUClosure 带捕获时为 __GcUClosure_N<Cap...>，
//    decltype(EXPR) 天然给出具体实例化形态（产物表达式返回的正是该类型指针）。
std::string CgExprEmitter::genMonoWrap(const std::string& closureExpr,
                                       const std::string& retCpp,
                                       const std::string& paramCpp) {
    if (closureExpr.empty() || retCpp.empty() || paramCpp.empty()) return {};
    // ⚠️ 必须剥【引用】再剥指针：decltype(EXPR) 对返回左值的调用表达式产 `T*&`
    //（实测 "g.get()" → "__GcUClosure_0*&"，直接 remove_pointer_t 会让模板实参
    // 变成"指向引用的指针"→ g++ error: forming pointer to reference type）。
    return "aura_rt::make_mono_wrap<std::remove_pointer_t<std::remove_reference_t<decltype("
        + closureExpr + ")>>, " + retCpp + ", " + paramCpp + ">(" + closureExpr + ")";
}

// iteratorElemCppOf — 从迭代器接收者的具体 C++ 类型串剥出元素 C++ 名。
// GenericSemType{name="Iterator", resolvedName="aura_rt::Iterator<int32_t>"} 的
// resolvedName 是 Sema 侧已物化的具体形态（探针实测：let 变量形态下亦为具体）——
// 从中剥 <...> 并经 finalizeCppElem 补内嵌 record 的 '*'。
// 取不到（resolvedName 空 / 含裸泛型名 / 非 Iterator 形态）返回空串 → 调用点不包桥。
std::string CgExprEmitter::iteratorElemCppOf(const SemType* iteratorType,
                                             FunctionGenContext& c) {
    if (!iteratorType) return {};
    const auto* g = dynamic_cast<const GenericSemType*>(iteratorType);
    if (!g || g->name != "Iterator" || g->resolvedName.empty()) return {};
    const auto lt = g->resolvedName.find('<');
    const auto rt = g->resolvedName.rfind('>');
    if (lt == std::string::npos || rt == std::string::npos || rt <= lt) return {};
    std::string elem = C.typeSys->finalizeCppElem(g->resolvedName.substr(lt + 1, rt - lt - 1));
    if (elem.empty()) return {};
    // 裸泛型名（模板参数）不得固化进桥的模板实参——该形态下行内无法表达具体类型
    //（如 Iterator<T> 出现在泛型函数体内）→ 交由旧路径/报错兜底，不产出坏 C++。
    for (const auto& tp : c.tParams)
        if (elem == tp) return {};
    if (elem.find('<') == std::string::npos) {
        // 单词形态：裸泛型名单词（T/U/...）判据——C++ 内建/已知类型放行
        static const std::set<std::string> known{
            "int32_t", "int64_t", "double", "bool", "float", "char",
            "aura_rt::GcString*", "void"};
        auto isIdentWord = [](const std::string& w) {
            if (w.empty()) return false;
            if (!(std::isalpha(static_cast<unsigned char>(w[0])) || w[0] == '_')) return false;
            return std::ranges::all_of(w, [](char c) {
                return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
            });
        };
        std::string bare = elem;
        if (!bare.empty() && bare.back() == '*') bare.pop_back();
        if (isIdentWord(bare) && !known.contains(elem)
            && !C.types.registeredTypes_.contains(bare)
            && !C.types.interfaceNames_.contains(bare))
            return {};
    }
    return elem;
}

// genErasedInvoke — erased/union 调用点（c(1)）：callee 句柄化 + 参数 CallArg 打包 +
// invokeErased + 按期望类型拆箱。args 元素 = ErasedCallArg{实参 C++ 文本, 实参 C++ 类型,
// 实参 SemType}（批 8：SemType 供判据同源的装/拆箱分流，见 CodeGen.h 的 ErasedCallArg）。
std::string CgExprEmitter::genErasedInvoke(
    const std::string& calleeText,
    const std::vector<ErasedCallArg>& args,
    const SemType* retTy,
    FunctionGenContext& c,
    const FuncSemType* calleeSig) {
    std::string retCpp;
    if (retTy && !dynamic_cast<const NoneSemType*>(retTy))
        retCpp = C.typeSys->mapSemType(*retTy);
    else
        retCpp = "void";
    if (retCpp == "aura_rt::NoneType") retCpp = "void";
    // 批 10（bug-192，L1）：期望返回类型是接口视图 ⇒ 拆箱走 `<View>Box`（非视图 ⇒ 空串）。
    const std::string retViewBox = C.typeSys->ifaceViewBoxCppOf(retCpp);

    const int n = static_cast<int>(C.fn.erasedCounter_++);
    std::ostringstream oss;
    oss << "[&]() -> " << retCpp << " {\n";
    C.out.indentLevel_++;
    oss << C.indentStr() << "aura_rt::GcRootHandle<aura_rt::CallableErased*> __ce_"
        << n << "(" << calleeText << ");\n";
    // Ptr 实参 → 句柄栈保护（调用窗口内 GC 安全）
    // 🔴 feature-20 批 8（bug-108）：enum 实参先按**值语义**分流（判据同源 =
    //   `isEnumValueSemType(args[i].sem)`）—— enum 是值类型，**不**进 Ptr 分支
    //   （`GcRootHandle<Color>` 会产坏 C++，且 `static_cast<GcObject*>(Color::Red)` 编不过）。
    std::vector<std::string> packs;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& cppTy = args[i].cppType;
        // Scheme B 批 1（bug-141 遗留）：纯值变体 union 实参 ⇒ **Inline** 槽。
        //   ① 先物化成局部变量（`ofInline` 要取地址，右值如 `match` 结果不能取址）；
        //   ② **不**包 `GcRootHandle`：ValueVariant 无 GC 指针（variant.h 的 static_assert
        //      禁止指针变体）⇒ 不会被 compact 搬移，根无意义且 `GcRootHandle<值类型>` 编不过。
        if (isErasedInlineU(args[i].sem)) {
            const std::string cv = "__cv_" + std::to_string(n) + "_" + std::to_string(i);
            oss << C.indentStr() << "auto " << cv << " = (" << args[i].text << ");\n";
            packs.push_back(erasedArgToCallArg(cppTy, cv, false, true, ""));
            continue;
        }
        // ============================================================
        // bug-172：**形参是 `Any`** 时，调用端必须先把实参装箱成 `Any` **值**，
        //   再走 `anyBoxToCallArg`（Ptr 槽承载 `Optional<Any>*` 容器）。
        //   否则实参按自身类型打包（`f(5)` ⇒ I64 槽），而 `__adapt` 按形参 Any
        //   期望 Ptr 槽 ⇒ 运行期 `callable expects (…Any…), got mismatched arguments`。
        //   ⚠️ 判据只能用**形参**类型（`calleeSig`）；`args[i].cppType` 是实参类型，
        //      两者在有装箱带时必然不同。
        // ============================================================
        if (calleeSig && i < calleeSig->paramTypes.size() && calleeSig->paramTypes[i]
            && C.typeSys->mapSemType(*calleeSig->paramTypes[i]) == "aura_rt::reflect::Any") {
            std::string anyVal;
            if (auto* as = dynamic_cast<const AnySemType*>(args[i].sem)) {
                const SemType* inner = as->inner.get();
                while (auto* a2 = dynamic_cast<const AnySemType*>(inner)) inner = a2->inner.get();
                // inner 空 = 实参本就是动态 Any 值 ⇒ 透传（防双层装箱，同 genAnyParamBoxing）
                anyVal = inner ? genAnyBoxing(*inner, args[i].text, c) : args[i].text;
            } else if (args[i].sem) {
                anyVal = genAnyBoxing(*args[i].sem, args[i].text, c);
            } else {
                anyVal = args[i].text;   // 防御：类型缺失 ⇒ 原样（Sema 应已拦住）
            }
            packs.push_back(anyBoxToCallArg(anyVal));
            continue;
        }
        // ============================================================
        // 批 10（bug-192，L1）：接口视图实参 ⇒ `<View>Box` 堆装箱后进 Ptr 槽。
        //   ⚠️ **必须挡在下面 `erasedIsPtrCpp` 分支之前**：视图是 C++ 值类型，但
        //   `erasedIsPtrCpp` 的末行「其余一律 GC 指针」对它返回 true ⇒ 若掉进去会生成
        //   `GcRootHandle<Node>`（值类型 ⇒ 坏 C++）+ `static_cast<GcObject*>(视图值)`
        //   （= 本条 bug 的原始症状）。视图也不是 inlineU / enum ⇒ 放这儿优先级正确。
        // ============================================================
        if (const std::string vBox = C.typeSys->ifaceViewBoxCppOf(cppTy); !vBox.empty()) {
            packs.push_back(erasedArgToCallArg(cppTy, args[i].text, false, false, vBox));
            continue;
        }
        if (const bool isEnum = isEnumValueSemType(args[i].sem); !isEnum && erasedIsPtrCpp(cppTy) && !cppTy.empty() && cppTy != "auto") {
            std::string hn = "__ca_" + std::to_string(n) + "_" + std::to_string(i);
            // s6-fix2：右值实参（`c("z")` 的 intern_string(...) / 调用返回的堆值）不能
            // 直接绑定 `GcRootHandle<T>::GcRootHandle(T&)`（非 const 左值引用）⇒
            // `cannot bind non-const lvalue reference ... to an rvalue` 坏 C++。
            // 先物化成局部变量再包根（变量实参多一行，语义/根窗口不变）。
            const std::string cv = "__cv_" + std::to_string(n) + "_" + std::to_string(i);
            oss << C.indentStr() << "auto " << cv << " = (" << args[i].text << ");\n";
            oss << C.indentStr() << "aura_rt::GcRootHandle<" << cppTy
                << "> " << hn << "(" << cv << ");\n";
            packs.push_back("aura_rt::CallArg::of(static_cast<aura_rt::GcObject*>("
                            + hn + ".get()))");
        } else {
            // 批 10：视图实参已被上方分支拦走 ⇒ 此处第五参恒空（判据单点，不重复求值）。
            packs.push_back("aura_rt::CallArg::of("
                            + erasedArgToCallArg(cppTy, args[i].text, isEnum, false, "") + ")");
        }
    }
    oss << C.indentStr() << "aura_rt::CallArg __av_" << n << "[] = { ";
    for (size_t i = 0; i < packs.size(); ++i) {
        if (i > 0) oss << ", ";
        oss << packs[i];
    }
    oss << " };\n";
    oss << C.indentStr() << "aura_rt::CallArg __r_" << n << " = __ce_" << n
        << ".get()->invokeErased(__ce_" << n << ".get(), __av_" << n
        << ", " << args.size() << ");\n";
    if (retCpp != "void")
        oss << C.indentStr() << "return "
            << erasedResultUnpack(retCpp, "__r_" + std::to_string(n),
                                  isEnumValueSemType(retTy), isErasedInlineU(retTy), retViewBox) << ";\n";
    else
        oss << C.indentStr() << "(void)__r_" << n << ";\n";
    C.out.indentLevel_--;
    oss << C.indentStr() << "}()";
    return oss.str();
}

// bug-219（2026-12-20）：**函数形态参考的形态识别单一来源**（fillFnRefSpec）——
//   具名函数名 / record 方法值 / 构造器名 / 别名命名空间成员 / 内置模块成员 → 填
//   ErasedWrapSpec 的形态字段（kind1/2/3）；非引用形态返回 false。
//   `genFnRefCallableObjValue`（无标注 / 具体函数类型目标的 CallableObj 值包装）与
//   `genErasedInitValue`（CallableErased 目标：let/const/return/实参/赋值/列表全位置）
//   共用这一份归属判定；不再各写一套（bug-219 的根因之一就是后者漏了别名模块成员 /
//   构造器 / 内置模块成员，回退回 genExpr 生成 `lib->inc` 裸引用）。
bool CgExprEmitter::fillFnRefSpec(const ASTNode& init, ErasedWrapSpec& sp,
                                  FunctionGenContext& c) {
    if (auto* id = dynamic_cast<const Identifier*>(&init)) {
        if (C.mod.declaredFunNames_.contains(id->name)) {
            // N-30（FC4-6）：本模块具名函数转发同样显式带命名空间（单文件 N-15 后恒非空；
            //   空 nsName 的直调 CodeGen 测试由拼接端用 `::` 全局限定，共同避免
            //   `__fnval_N::__invoke` 内裸名 `desc`/`invoke` 命中 CallableObj 成员）。
            sp.kind = 1;
            sp.fnNs = C.mod.nsName_;
            sp.fnCppName = id->name;
            return true;
        }
        if (C.types.registeredTypes_.contains(id->name)) {
            sp.kind = 2;
            sp.fnNs = C.mod.nsName_;
            sp.fnCppName = id->name;
            return true;
        }
        if (std::string ctorNs = C.env->bareCtorNs(id->name); !ctorNs.empty()) {
            // ---- bug-155：**非别名 import 的构造器作为值**必须走 kind2（`_ctor` 工厂）----
            //   必须排在 `importedSymbolNs` **之前**：构造器的名字同时出现在
            //   `exports->ctors` 与 `exports->types`（`importExports` 对非别名把 ctor 信息
            //   合并进同名 TypeAlias 符号，同时也导出 `types` 条目）⇒ `importedSymbolNs`
            //   会命中并走 kind1，生成转发 `ns::Box(a0)`（C++ 里构造只能用 `Box_ctor`/`new`）
            //   ⇒ g++ `cannot convert 'a0' from 'int32_t' to 'aura_rt::GcObject'`。
            //   判据用既有的 `importedCtorNs`（只认 `exports->ctors`，与调用形态
            //   `genCallExpr` 的 `ns::C_ctor(...)` 同源）。
            sp.kind = 2;
            sp.fnNs = ctorNs;
            sp.fnCppName = id->name;
            return true;
        }
        if (std::string impNs = C.env->bareSymbolNs(id->name); !impNs.empty()) {
            // bug-147 遗留（函数值取值的第 2 层）：**非别名 import** 导出的具名函数
            //   作为值被取用（`let g: fun(int)->int = double`）—— 上面的两个分支只认
            //   本模块声明（`C.mod.declaredFunNames_` / `C.types.registeredTypes_`），跨模块函数名落到
            //   末尾 `return ""` ⇒ 调用方回退 `genExpr` ⇒ 得到**裸函数指针**
            //   `ns::double_`，而目标类型是 `CallableObj<sig>*` ⇒ g++ 报
            //   `cannot convert 'int32_t (*)(int32_t)' to 'CallableObj<int,int>*'`。
            //   ⇒ 按 kind1（具名函数转发）包装，命名空间**单独**存放在 `fnNs`
            //   （拼接端用 `namedFnCppName` 做 safeName，不能把 `ns::` 混进名字）。
            sp.kind = 1;
            sp.fnCppName = id->name;
            sp.fnNs = impNs;
            return true;
        }
        return false;
    }
    if (auto* ma = dynamic_cast<const MemberAccessExpr*>(&init)) {
        // ---- bug-149：别名 import 的**命名空间成员作为值**（`let f = lib.double` /
        //   `let k = lib.Box`）----
        //   调用形态 `lib.double(3)` / `lib.Box(7)` 是 MethodCallExpr，走 genMethodCall 的
        //   `::` 通路（ExprMethodCall.cpp:519-570 / 1006-1012），从不经过这里；而本函数
        //   此前只认「record 方法值」（下面那个 RecordSemType 分支）⇒ 别名成员落到末尾
        //   `return ""`，调用方回退 genExpr ⇒ genMemberAccess 生成 `lib->double_`
        //   （Sema 修好类型后即可暴露的坏 C++，与 bug-147 §9.2 修的非别名形态同源）。
        //   判据：object 是**生成期命名空间集合**里的名字（`C.mod.importNsNames_`：别名或非别名
        //   模块名，CodeGen.cpp:428-434）+ 该成员在该 import 的 exports 里确有函数/构造
        //   ⇒ 与 Sema（inferMemberAccess 的别名分支，产出 FuncSemType）合起来是双通道；
        //   `init.inferredType` 已在函数入口断言为 FuncSemType，影子变量不会进来。
        //   C++ 形态：`namespace lib = aura_mod_<mod>;` 已由 CodeGen.cpp:430-435 生成，
        //   所以 `lib::double_` / `lib::Box_ctor` 直接可用。
        if (auto* mid = dynamic_cast<const Identifier*>(ma->object.get())) {
            // ---- bug-154：**内置模块**的成员作为值（`let f = math.sqrt` / `m.sqrt`）----
            //   与用户模块别名成员同构：CodeGen 在 .cpp 顶部为 builtin 生成
            //   `namespace math = aura_rt::math;`（无别名）或 `namespace m = aura_rt::math;`
            //   （有别名，CodeGen.cpp:419-435）⇒ 转发名就是 `math::sqrt` / `m::sqrt`，
            //   与调用形态 `math.sqrt(9.0)` 生成的 C++ 名**逐字相同**（同一条 `::` 通路）。
            //   ⚠️ 必须先于下面「用户模块别名」的循环：那里以 `imp.exports` 非空为前提，
            //   builtin 的 exports 恒为 nullptr（`importExports` 不处理 builtin）。
            for (const auto& imp : C.mod.imports_) {
                if (!imp.isBuiltin) continue;
                if (mid->name != imp.modName && mid->name != imp.alias) continue;
                sp.kind = 1;
                sp.fnNs = mid->name;
                sp.fnCppName = ma->member;
                return true;
            }
            if (C.mod.importNsNames_.contains(mid->name)) {
                for (const auto& imp : C.mod.imports_) {
                    if (imp.isBuiltin || imp.alias != mid->name) continue;
                    // feature-24 批 4：查导入 summary 的导出函数/构造器（旧 exports->funcs/ctors）
                    if (C.env->exportedFuncFromPath(imp.path, ma->member)) {
                        sp.kind = 1;
                        sp.fnNs = mid->name;
                        sp.fnCppName = ma->member;
                    } else if (C.env->hasExportedCtorFromPath(imp.path, ma->member)) {
                        sp.kind = 2;              // `_ctor` 静态工厂转发
                        sp.fnNs = mid->name;      // kind2 的拼接处已带 fnNs（见 :392 一带）
                        sp.fnCppName = ma->member;
                    } else {
                        continue;
                    }
                    return true;
                }
                // 别名命名空间但该成员不是导出函数/构造（类型名 / 拼错）→ 保持原样：
                // 交给下游（genMemberAccess / Sema）的既有报错面，不在本函数造二次语义。
                return false;
            }
        }
        auto* ro = ma->object && ma->object->inferredType
            ? dynamic_cast<const RecordSemType*>(ma->object->inferredType) : nullptr;
        if (!ro) return false;
        // bug-153：判据统一走 isRecordMethodValue（含**跨模块**方法；`recordMethods_`
        //   只登记本模块 ⇒ 原判据对 `p.get`（p 来自依赖模块）恒 miss，回退 genExpr 后
        //   生成 `p.get()->get`）。`recvCppType` 走 recordCppName：非别名 import 的
        //   canonicalName 是裸名（bug-155 同源），裸 `Box*` 在 C++ 里不可见。
        if (!C.typeSys->isRecordMethodValue(*ro, ma->member)) return false;
        sp.kind = 3;
        sp.expr = genExpr(*ma->object, false, c);
        sp.recvCppType = C.env->recordClassName(ro->canonicalName) + "*";
        sp.member = ma->member;
        return true;
    }
    return false;
}

// genFnRefCallableObjValue — 无标注 let/const 绑定"函数形态引用"（具名函数名 /
// 方法值 / 构造器名）→ CallableObj<sig>* 值（第 2 层，let f = double 等）。
// 非引用形态（闭包 IIFE / 函数工厂调用 / 值变量拷贝——init 自身已是 CallableObj 值
// 或走其它路径）返回空串。
std::string CgExprEmitter::genFnRefCallableObjValue(const ASTNode& init, FunctionGenContext& c,
                                                    bool declaredAnyRet) {
    const SemType* it = init.inferredType;
    if (!it || !dynamic_cast<const FuncSemType*>(it)) return "";
    const auto* f = dynamic_cast<const FuncSemType*>(it);
    if (!semTypeIsConcrete(f)) return "";   // 泛型上下文签名无法静态生成包装
    ErasedWrapSpec sp;
    sp.sig = f;
    // bug-186：用户值化点要求「按声明类型 Any 构造」时，从 A1 特化的 inner 取出装箱源类型。
    //   返回位不是 Any、或没有 inner（未经 bug-173 特化）⇒ 不置位（回退既有行为）。
    if (declaredAnyRet && f->returnType) {
        if (const auto* any = dynamic_cast<const AnySemType*>(f->returnType.get());
            any && any->inner) {
            sp.declaredAnyRet = true;
            sp.boxRetInner = any->inner.get();
        }
    }
    // bug-219：形态识别统一走 fillFnRefSpec（单一来源；与 genErasedInitValue 共用）。
    if (!fillFnRefSpec(init, sp, c)) return "";
    return genCallableObjValueWrap(sp, &c);
}

// bug-219（2026-12-20）：CallableSemType 折叠路径的签名兜底——从 init 形态的环境事实重建
//   FuncSemType。正常路径（Sema 豁免后 init 保持 FuncSemType）不走到；仅当目标 sig 与
//   CallableSemType::origins 都不可得时按事实补全（record 方法值的方法事实 / 别名命名空间
//   函数、构造器的导入事实），避免「折叠后缺签名 ⇒ 裸引用」的降级形态。
//   返回空 = 无法取证（调用方保持原回退）。
std::unique_ptr<FuncSemType> CgExprEmitter::fnRefSigFromFacts(const ASTNode& init) const {
    auto fromCallable = [](const meta::CallableFact& cf) {
        auto ft = std::make_unique<FuncSemType>();
        for (const auto& p : cf.params)
            ft->paramTypes.push_back(p.type ? p.type->clone() : ErrorSemType::make());
        ft->returnType = cf.returnType ? cf.returnType->clone() : NoneSemType::make();
        ft->throws = cf.throws;
        return ft;
    };
    auto* ma = dynamic_cast<const MemberAccessExpr*>(&init);
    if (!ma) return nullptr;
    // ① record 方法值（本地 / 跨模块 impl 方法事实表）
    if (ma->object && ma->object->inferredType) {
        if (auto* ro = dynamic_cast<const RecordSemType*>(ma->object->inferredType)) {
            if (C.typeSys->isRecordMethodValue(*ro, ma->member)) {
                if (const meta::MethodFact* mf = C.env->method(ro->canonicalName, ma->member))
                    return fromCallable(mf->sig);
            }
        }
    }
    // ② 别名命名空间的导入函数 / 构造器（与 fillFnRefSpec 的别名分支同判据）
    auto* mid = dynamic_cast<const Identifier*>(ma->object.get());
    if (!mid || !C.mod.importNsNames_.contains(mid->name)) return nullptr;
    for (const auto& imp : C.mod.imports_) {
        if (imp.isBuiltin || imp.alias != mid->name) continue;
        if (const meta::FuncFact* ff = C.env->exportedFuncFromPath(imp.path, ma->member))
            return fromCallable(ff->sig);
        if (C.env->hasExportedCtorFromPath(imp.path, ma->member)) {
            if (const meta::MethodFact* mf =
                    C.env->method(mid->name + "." + ma->member, ma->member))
                return fromCallable(mf->sig);
        }
    }
    return nullptr;
}

// genErasedInitValue — CallableErased* 目标（let c: Callable = ... / c = ... / 实参/列表
// 元素）的统一初始化值生成：函数形态/方法值/ctor 引用 → genErasedWrap（kind0-3）；
// functor record → kind4（sig 由调用方提供——origins 通道）；Callable 值拷贝透传。
// sig 可空：仅 functor record 需要（其余从 init.inferredType FuncSemType 自取）。
std::string CgExprEmitter::genErasedInitValue(const ASTNode& init,
                                              const FuncSemType* sig, FunctionGenContext& c) {
    const SemType* it = init.inferredType;
    if (!it) return genExpr(init, false, c);
    // feature-21 P8 收口（s6-fix3，方案 B）：签名含**自由泛型**（rank-2 多态，
    // 如 `fun([T], fun(T)->U) -> [U]` 的 T/U 不属于任何模板上下文）的函数值
    // 无法擦除进 `Callable` ⇒ 由 **Sema 编译期拒绝**（StmtChecker 的
    // checkLetDecl/checkConstDecl + ExprInferMisc 的 inferAssign，同一文案）。
    // 此处不再需要 s6-fix2 的「运行时抛 runtime_error」占位——那是静默降级，
    // 已由主人裁定撤掉；Sema 报错后主流程阻断 CodeGen，该形态不可达。
    //（保留本注释指明落点：CodeGen 侧不再有 rank-2 → Callable 的兜底。）
    // Callable 值拷贝（已是 CallableErased*）→ 透传。
    // 特例：functor record 构造调用（Adder(10)）在目标带 origins（sig）时 Sema 的
    // initializer 推断可能已折叠为 CallableSemType（origins 写回路径），但 C++ 值是
    // record 指针 → 须按 functor（kind4）包装，不能按 Erased 值透传。
    // A2（unused-but-set-variable）：`ct` 仅作类型判定，if 体内从不使用其指向对象
    // ⇒ 去掉变量名（语义逐字等价：dynamic_cast 到指针只为真值判定）。
    if (dynamic_cast<const CallableSemType*>(it)) {
        if (sig) {
            if (auto* ce = dynamic_cast<const CallExpr*>(&init)) {
                if (auto* cid = dynamic_cast<const Identifier*>(ce->callee.get())) {
                    // s6-fix2：`C.types.registeredTypes_` 的键同时包含**函数名**（CodeGen.cpp 对每个
                    // FunDecl 调 `registerTypeName(f->name, false)`）⇒ 裸 `contains` 会把
                    // `make_mapper()`（普通函数调用）误判成 functor record 构造，生成
                    // kind4 包装（`auto* __vr_N = (make_mapper())` + `make_mapper*` 类型 ⇒
                    // 坏 C++）。functor record 必须是**堆 record 名**（isHeap=true）；
                    // 函数/enum 登记为 false ⇒ 用它精确区分。
                    auto rtIt = C.types.registeredTypes_.find(cid->name);
                    if (rtIt != C.types.registeredTypes_.end() && rtIt->second) {
                        ErasedWrapSpec sp;
                        sp.kind = 4;
                        sp.expr = genExpr(init, false, c);
                        sp.fnCppName = cid->name;
                        sp.sig = sig;
                        return genErasedWrap(sp);
                    }
                }
            }
        }
        // bug-130 形态 3（B3）：init 是「返回具体签名函数值」的**调用**（CallExpr），
        // 但其 inferredType 已被 propagateCanonicalName 改写为 CallableSemType（目标
        // Callable 的签名）⇒ 不能按「值已是 CallableErased*」透传，否则产物
        // `CallableErased* c = make_single();`（CallableObj 对象指针 → erased 指针）坏 C++。
        // 判据：sig 非空（origins 来自初始化器签名，Sema 传播点 1）+ init 是 CallExpr
        // ⇒ 按 sig 补 kind0 erased 包装（expr 求值为 CallableObj<sig>*，与 let/return 位同源）。
        // 排除：`let c2: Callable = c1` 是 Identifier（拷贝语义 → 透传）；返回 Callable 的
        // 调用其 CallableSemType 不带 origins（sig 为空）⇒ 不命中，同样透传。
        // ⚠️ 必须放在上方 functor（kind4）判定之后：`Adder(10)` 也是 CallExpr，但
        //    C.types.registeredTypes_ 命中堆 record ⇒ 已提前返回。
        if (sig && dynamic_cast<const CallExpr*>(&init)) {
            ErasedWrapSpec sp;
            sp.kind = 0;
            sp.sig = sig;
            sp.expr = genExpr(init, false, c);
            return genErasedWrap(sp);
        }
        // bug-219（2026-12-20）：**MemberAccess 形态的「函数形态引用」**（方法值 /
        //   别名命名空间函数值 / 构造器值 / 内置模块成员值）被折叠为 CallableSemType 时
        //   的防御兜底。Sema 传播豁免（CanonicalPropagation 的 MemberAccess 豁免）后
        //   正常路径保留 FuncSemType、走下方 FuncSemType 分支；此处仅当仍进入折叠路径时
        //   按「目标 sig → CallableSemType::origins → 环境事实」取签名，复用同一形态识别
        //   （fillFnRefSpec）与 genFnRefCallableObjValue 的包装，避免 fallback 裸引用。
        //   Callable 值拷贝（Identifier）/ 返回 Callable 的调用（CallExpr）不在此列。
        if (dynamic_cast<const MemberAccessExpr*>(&init)) {
            const FuncSemType* fnSig = sig;
            std::unique_ptr<FuncSemType> ownedSig;
            if (!fnSig) {
                if (const auto* cs = dynamic_cast<const CallableSemType*>(it);
                    cs && cs->origins.size() == 1)
                    fnSig = cs->origins[0].get();
            }
            if (!fnSig) {
                ownedSig = fnRefSigFromFacts(init);
                fnSig = ownedSig.get();
            }
            if (fnSig && semTypeIsConcrete(fnSig)) {
                ErasedWrapSpec sp;
                sp.sig = fnSig;
                if (fillFnRefSpec(init, sp, c)) {
                    sp.expr = genCallableObjValueWrap(sp, &c);
                    sp.kind = 0;
                    return genErasedWrap(sp);
                }
            }
        }
        return genExpr(init, false, c);
    }
    // functor record → kind4（target = record 指针；adapt 转发 rec->invoke）
    if (auto* rs = dynamic_cast<const RecordSemType*>(it)) {
        ErasedWrapSpec sp;
        sp.kind = 4;
        sp.expr = genExpr(init, false, c);
        sp.fnCppName = rs->canonicalName;
        sp.sig = sig;
        if (!sp.sig) {
            C.error(init, "codegen: functor record has no callable signature; bind it to a 'fun(A)->R' variable first");
            return "nullptr";
        }
        return genErasedWrap(sp);
    }
    if (auto* f = dynamic_cast<const FuncSemType*>(it)) {
        const FuncSemType* useSig = sig ? sig : f;
        ErasedWrapSpec sp;
        sp.sig = useSig;
        // 具名函数名 / record 构造器名 / 方法值 → 派生 CallableObj 包装后直包（kind0）
        if (auto* id = dynamic_cast<const Identifier*>(&init)) {
            if (C.mod.declaredFunNames_.contains(id->name)) {
                // N-30（FC4-6）：本地具名函数转发显式带模块命名空间（与 fillFnRefSpec 同口径）
                sp.kind = 1; sp.fnNs = C.mod.nsName_; sp.fnCppName = id->name;
                sp.expr = genCallableObjValueWrap(sp, &c);
                sp.kind = 0;
                return genErasedWrap(sp);
            }
            if (C.types.registeredTypes_.contains(id->name)) {
                sp.kind = 2; sp.fnNs = C.mod.nsName_; sp.fnCppName = id->name;
                sp.expr = genCallableObjValueWrap(sp, &c);
                sp.kind = 0;
                return genErasedWrap(sp);
            }
        }
        // ============================================================
        // bug-176（2026-12-13，外审 BUG-R）：**跨模块**具名函数作值。
        //   现象：`// lib.aura: pub fun inc(x: int) -> int` +
        //         `// main.aura: import "lib.aura"` + `let c: Callable = inc`
        //   ⇒ 产物 `auto* __v0_0 = (aura_mod_lib::inc);` 紧跟
        //     `GcRootHandle<CallableObj<int32_t,int32_t>*> __h0_0(__v0_0);`
        //   ⇒ g++ `no matching function for call to
        //     'GcRootHandle<CallableObj<int,int>*>::GcRootHandle(int (*&)(int))'`
        //     （裸函数指针塞进「已是 CallableObj 值」的直包通道）。
        //   根因：上面两个分支只认**本模块**声明（C.mod.declaredFunNames_ / C.types.registeredTypes_），
        //   跨模块导出函数落到本函数末尾的「其余函数值 → 直包」⇒ genExpr 给出裸名。
        //   修法（READMEs/05-functions.md:168「Callable 可容纳任何可调用值」）：
        //   在**现场**构造 CallableObj 实例（`__fnval_N::__invoke` 转发到
        //   `aura_mod_lib::inc`），与本模块函数值的 `__fnval_` 包装同构。
        //   ⚠️ 命名空间归属/别名/内置模块/ctor 优先序全部复用
        //   `genFnRefCallableObjValue`（bug-147 遗留已为它实现跨模块 kind1 转发 +
        //   `namedFnCppName` safeName + `fnNs` 单存），**不在这里重写第二份归属判定**。
        //   ⚠️ 不退化成「要求定义模块导出 thunk」——那会把跨模块依赖反过来
        //   （被导入方要感知所有调用方的签名），语义与依赖方向都是错的。
        //
        // bug-219（2026-12-20）：形态识别统一走 `fillFnRefSpec`（与 genFnRefCallableObjValue
        //   同一份单一来源）——覆盖 record 方法值（kind3，本地/跨模块 impl）、别名命名空间
        //   函数（kind1）、别名构造器（kind2）、内置模块成员（kind1）、非别名导入具名函数
        //   （kind1）。旧实现只在此处理 record 方法值，其余函数形态落「其余函数值 → 直包
        //   genExpr」⇒ `lib->inc` / `math->sqrt` / `lib->Pair` 裸引用坏 C++。
        //   本地具名函数 / record 构造器已在上面两个分支处理；跨模块具名函数由
        //   fillFnRefSpec 的 bareSymbolNs 分支包装（与 bug-176 修法同源）。
        // ============================================================
        if (fillFnRefSpec(init, sp, c)) {
            // record 方法值（kind3）沿用既有行为（不做 concrete 门槛）；其余函数引用
            //   需 init 签名可静态生成包装（泛型上下文签名无法静态生成包装 → 保持原回退）。
            if (sp.kind == 3 || semTypeIsConcrete(f)) {
                sp.expr = genCallableObjValueWrap(sp, &c);
                sp.kind = 0;
                return genErasedWrap(sp);
            }
        }
        // 其余函数值（闭包 IIFE / 函数值变量 / 返回函数值的调用）→ 直包其 CallableObj 值
        sp.kind = 0;
        sp.expr = genExpr(init, false, c);
        return genErasedWrap(sp);
    }
    return genExpr(init, false, c);   // 非函数形态（Sema 已拦截）
}

} // namespace Aura
