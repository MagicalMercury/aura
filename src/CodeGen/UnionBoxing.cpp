#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgStmtEmitter.h"
#include "CgExprEmitter.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"
#include <cassert>
#include <sstream>

namespace Aura {

// 从 "aura_rt::Optional<X>*" 提取 X（X 可能含嵌套尖括号，如 Optional<Optional<int>*>*）；
// 供 genUnionBoxingImpl 对 Optional 变体的 none() 生成 make_none<X>()
std::string CgTypeSystem::optionalElemCpp(const std::string& cppType) {
    static const std::string prefix = "aura_rt::Optional<";
    const size_t p = cppType.find(prefix);
    if (p == std::string::npos || cppType.size() < prefix.size() + 2) return "";
    // 尾部固定为 ">*"，去掉后剩余 "aura_rt::Optional<X"
    return cppType.substr(p + prefix.size(), cppType.size() - (p + prefix.size()) - 2);
}

// ============================================================
// Phase 2-③：Optional 元素容器判定（嵌套 Optional / 联合 Variant）
// ============================================================

// 判定元素 C++ 名是否为"嵌套 Optional 元素"（元素本身是 aura_rt::Optional<inner>*，
// 如 Optional<Optional<Point>> 的元素），输出内层元素 C++ 名。
static bool isNestedOptionalElemCpp(const std::string& elemCpp, std::string& inner) {
    static const std::string prefix = "aura_rt::Optional<";
    if (elemCpp.rfind(prefix, 0) != 0 || elemCpp.size() < prefix.size() + 3) return false;
    if (elemCpp.back() != '*') return false;
    const size_t rt = elemCpp.rfind('>');
    if (rt == std::string::npos || rt + 1 != elemCpp.size() - 1) return false;
    inner = elemCpp.substr(prefix.size(), rt - prefix.size());
    return !inner.empty();
}

// 按顶层逗号分割 C++ 模板参数列表（"aura_rt::Variant<A, B>*" → {A, B}，含嵌套尖括号）
static std::vector<std::string> splitCppTemplateArgs(const std::string& s) {
    std::vector<std::string> parts;
    std::string cur;
    int depth = 0;
    for (const char c : s) {
        if (c == '<' || c == '(') ++depth;
        else if (c == '>' || c == ')') --depth;
        else if (c == ',' && depth == 0) { parts.push_back(cur); cur.clear(); continue; }
        cur += c;
    }
    if (!cur.empty()) parts.push_back(cur);
    for (auto& p : parts) {
        const auto b = p.find_first_not_of(" \t");
        const auto e = p.find_last_not_of(" \t");
        p = (b == std::string::npos) ? "" : p.substr(b, e - b + 1);
    }
    return parts;
}

// 判定元素 C++ 名是否为"联合元素"（元素本身是 aura_rt::Variant<...>*，如
// Optional<Iterator<int>|None> 的元素），输出变体 C++ 类型列表（供 genUnionBoxingImpl
// 做 make_variant 装箱）。
static bool isVariantElemCpp(const std::string& elemCpp,
                             std::vector<std::string>& varTypes) {
    static const std::string prefix = "aura_rt::Variant<";
    if (elemCpp.rfind(prefix, 0) != 0 || elemCpp.size() < prefix.size() + 3) return false;
    if (elemCpp.back() != '*') return false;
    const size_t rt = elemCpp.rfind('>');
    if (rt == std::string::npos || rt + 1 != elemCpp.size() - 1) return false;
    varTypes = splitCppTemplateArgs(elemCpp.substr(prefix.size(), rt - prefix.size()));
    return !varTypes.empty() && !varTypes[0].empty();
}

// 提取 "some(arg)" 调用的实参（callee 为 some、恰 1 实参），非 some 调用返回 nullptr。
// 嵌套 Optional 元素时：值本身是内层 some(...)（嵌套 some(some(record))）→ 对其实参
// 按内层元素递归装箱（接口视图内层需 record→view，不能走 CTAD 单层）。
static const ASTNode* innerSomeCallArg(const ASTNode& init) {
    if (auto* call = dynamic_cast<const CallExpr*>(&init)) {
        if (auto* id = dynamic_cast<const Identifier*>(call->callee.get());
            id && id->name == "some" && call->args.size() == 1)
            return call->args[0].get();
    }
    return nullptr;
}

// #1：判定初始化器是否"已是 Optional 值"（防二次装箱）：
// Identifier（Optional 变量）/ CallExpr（函数调用返回 Optional）/ MethodCallExpr
// （如 channel.receive()）/ ConditionalExpr / IndexExpr（Optional 元素列表下标
// a[i]，inferredType=元素类型）/ MemberAccessExpr（Optional 字段读取 h.opt，
// inferredType=字段声明类型），且其 inferredType 为 Optional
// （OptionalSemType 或 GenericSemType{name=="Optional"}）。与 genLetStmt OptionalSemType
// 分支的 initIsOptionalValue 判定（L465-475）保持一致；some()/none() 由
// genOptionalTargetInit 在调用前单独处理（不落入本判定）。
// 防误伤：仅按 inferredType 判定直通——非 Optional 元素列表 [Point] 下标 a[0]
// （inferredType=Point）、record 字面量 {..}（不在白名单）不会被误判为"已是 Optional"。
static bool isAlreadyOptionalValue(const ASTNode& init) {
    const bool structural = dynamic_cast<const Identifier*>(&init)
        || dynamic_cast<const CallExpr*>(&init)
        || dynamic_cast<const MethodCallExpr*>(&init)
        || dynamic_cast<const ConditionalExpr*>(&init)
        || dynamic_cast<const IndexExpr*>(&init)
        || dynamic_cast<const MemberAccessExpr*>(&init);
    if (!structural || !init.inferredType) return false;
    if (dynamic_cast<const OptionalSemType*>(init.inferredType)) return true;
    if (auto* gs = dynamic_cast<const GenericSemType*>(init.inferredType))
        return gs->name == "Optional";
    return false;
}

// ============================================================
// P3b 隐式装箱（genUnionBoxing）
// 目标为含堆联合（aura_rt::Variant<T...>*）且初始值为非联合值时，
// 按初始值 SemType 定位变体索引 I，生成：
//   [&]() -> auto {
//     auto _bxN = (expr);
//     aura_rt::GcRootHandle<decltype(_bxN)> _bhxN(_bxN);   // 仅堆值
//     return aura_rt::make_variant<T1, T2, ...>(I, &_bhxN.get());
//   }()
// GcRootHandle 保护：make_variant 内部 alloc 触发 GC 时，堆临时值不被回收。
// ============================================================
std::string CgTypeSystem::genUnionBoxing(const UnionSemType& u,
                                          const ASTNode& init,
                                          bool isCoroutine,
                                          FunctionGenContext& c) {
    // 变体 C++ 类型列表 + 含堆判定
    std::vector<std::string> cppTypes;
    bool hasHeap = false;
    for (auto& v : u.variants) {
        // bug-150：同 fillReturnCtx —— 未绑定泛型变体用泛型名（`T`）作模板实参
        cppTypes.push_back(v ? unionVariantCppType(*v, &c.tParams) : "void");
        if (v && C.exprs->isUnionHeapVariant(v.get(), &c.tParams)) hasHeap = true;
    }
    if (!hasHeap) return "";  // 全值联合（std::variant 路径）不走装箱
    return genUnionBoxingImpl(cppTypes, init, isCoroutine, c);
}

// record → 接口视图适配器 view() 预转换 IIFE（提取自 genLetStmt §3.10，供其与 genUnionBoxingImpl 共用）
// 生成：
//   [&]() -> auto {
//     RecName* _ar = (expr);
//     aura_rt::GcRootHandle<RecName*> _ah(_ar);
//     auto* _ad = aura_rt::gcConstruct<RecNameIface>(&RecNameIface::desc(), _ah.get());
//     return RecNameIface::view(_ad);
//   }()
std::string CgTypeSystem::genRecordToViewIIFE(const std::string& expr,
                                               const std::string& recName,
                                               const std::string& viewCppType) {
    // bug-147 遗留（接口类型名·L3）：**跨模块** record → 接口视图物化。
    //   跨模块时 recName 是 Sema 侧限定名（别名 import = `alias::Rec`，非别名 = 裸 `Rec`），
    //   而 C++ 侧 record 与适配器都住在依赖模块命名空间里：
    //     lib 的 header 生成 `namespace aura_mod_x { struct Pt {...}; struct PtShape final : GcObject {…}; }`
    //   ⇒ 必须用 `importedRecordNs` 把 recName 翻成 `aura_mod_x::Rec`，适配器名也带同一前缀。
    //   本模块 record ⇒ recNs 为空，下面三条表达式逐字回到原形态（产物零漂移）。
    const std::string recNs = C.env->recordNsOf(recName);
    std::string recBare = recName;
    if (!recNs.empty()) {
        if (const auto sc = recName.find("::"); sc != std::string::npos)
            recBare = recName.substr(sc + 2);
    }
    const std::string recCpp = recNs.empty() ? recName : (recNs + "::" + recBare);
    // viewCppType → 接口声明名（供拼适配器名 safeName(recName) + 声明名，
    // 与 genIfaceAdapter 的 adapterName 一致）：先去模板参数（如
    // "Comparable<Point*>" → "Comparable"）。C++ 形态可能带命名空间前缀
    // （内置 `aura_rt::Iterator<T>`、跨模块 `aura_mod_x::Shape`）⇒ 剥到最后一段，
    // 否则会拼出 "Pointaura_rt::Iterator" / "Ptaura_mod_x::Shape" 错误适配器名。
    std::string ifaceBaseName = viewCppType;
    if (const size_t lt = ifaceBaseName.find('<'); lt != std::string::npos) ifaceBaseName = ifaceBaseName.substr(0, lt);
    if (const size_t sc = ifaceBaseName.rfind("::"); sc != std::string::npos)
        ifaceBaseName = ifaceBaseName.substr(sc + 2);
    // bug-171（2026-12-13，Lead 简报 §1.1）：**适配器的归属模块 = impl 声明所在模块**，
    //   不是 record 的模块。改前这里一律用 `importedRecordNs(recName)`（record 的模块）拼
    //   适配器前缀 ⇒ 171 场景（导入 record `Pt`、impl 声明在**本模块**）会把本模块生成的
    //   适配器写成 `aura_mod_ct_lib::PtLocalShape` ⇒ g++ 未声明（171 的 ③ 号损坏）。
    //   现在分两步：
    //     · 归属：本模块有该 record 的 impl 方法体（`recordMethodIface_` 命中）⇒ 裸名（本模块）；
    //             否则维持 `importedRecordNs(recName)`（跨模块 impl，既有形态，零漂移）
    //     · 名字：`safeName(recBare) + ifaceBaseName`（沿用剥前缀后的裸名拼接）
    //   ⚠️ 归属查询必须用**两种键形态**都试：`recordMethodIface_` 的键是 AST 的
    //      `m->receiverType`（可能是 `Pt` 或 `alias.Pt`），而这里的 `recName` 是 Sema
    //      canonicalName（别名 import 形如 `alias::Pt`）⇒ 只查一种会漏（实测：漏了会让
    //      `aura_mod_modA::AShow` 丢掉前缀，3 条既有 CodeGen 测试红）。
    // feature-24 批 5（A5）：适配器归属/命名统一走 C.env->adapterRef（adapterOwner 唯一
    //   模块 + ModuleView::adapterCppName）；解析失败时回退旧判据/旧拼法。
    std::string adName;
    if (const auto aref = C.env->adapterRef(recName, viewCppType, "", false);
        aref.hasOwner && !aref.cppName.empty()) {
        adName = aref.cppName;
    } else {
        const bool localImpl = C.env->localRecordHasImpl(recBare)
                            || C.env->localRecordHasImpl(recName);
        const std::string adNs = localImpl ? std::string() : C.env->recordNsOf(recName);
        adName = (adNs.empty() ? std::string() : (adNs + "::"))
               + meta::AuraNames::safeName(recBare) + ifaceBaseName
               // bug-215 ①：仅冲突时追加消歧段（与 genIfaceAdapter 定义同源；无冲突为空串）
               + C.env->adapterDisambigSuffix(recName, viewCppType);
    }
    // feature-15 S7-B4（G2 点 #42）：`_ah` 的根化改走帧槽（IIFE 自带 Scope，退出即清槽；
    //   产物直线代码，运行期只 add 一次）。旧轨 g2=false ⇒ 原句柄 + `.get()` 逐字保留。
    const bool g2 = true;   // S9-C7: 旧轨已删，G2 恒生效
    const std::string ahUse = g2 ? std::string("_ar") : std::string("_ah.get()");
    return "[&]() -> auto {\n" + C.exprs->iifeScopeGuardStmt("    ")
           + "    " + recCpp + "* _ar = (" + expr + ");\n"
           + (g2 ? ("    _rf_" + std::to_string(C.fn.currentFrameId_)
                    + ".add((aura_rt::GcObject**)&_ar);\n")
                 : ("    aura_rt::GcRootHandle<" + recName + "*> _ah(_ar);\n"))
           + "    auto* _ad = aura_rt::gcConstruct<" + adName
           + ">(&" + adName + "::desc(), " + ahUse + ");\n"
           "    return " + adName + "::view(_ad);\n"
           "  }()";
}

std::string CgTypeSystem::genOptionalBoxIIFE(const std::string& elemCpp,
                                               const ASTNode& initExpr,
                                               const bool isCoroutine, FunctionGenContext& c) {
    if (elemCpp.empty()) return "";
    // Phase 2-③：元素 C++ 名本身是容器（嵌套 Optional<inner>* / 联合 Variant<...>*）
    // 时，值非内层元素须先内层装箱（make_optional<inner> / make_variant），否则生成
    // make_optional<Optional<inner>*>(裸值) 坏 C++；值已是内层元素（some(Optional 变量)
    // / none() / 内层 some 调用）保持单层（对照 p12b）。
    std::string nestedInner;               // 嵌套 Optional 的内层元素 C++ 名
    std::vector<std::string> variantTypes; // 联合元素变体 C++ 类型列表
    const bool nestedOpt = isNestedOptionalElemCpp(elemCpp, nestedInner);
    const bool variantElem = !nestedOpt && isVariantElemCpp(elemCpp, variantTypes);

    std::string valueExpr;
    const bool isContainer = nestedOpt || variantElem;
    if (nestedOpt) {
        // 嵌套 Optional 元素的值形态分发：
        //   1) 值是内层 some(arg) 调用（嵌套 some(some(record))）→ 对 arg 按内层元素
        //      递归装箱（天然支持任意深度；内层为接口视图时 record→view，不能走 CTAD）
        //   2) 值已是 Optional（some(Optional 变量) / none()）→ 单层直用（值已是
        //      内层元素，防二次装箱，对照 p12b）
        //   3) 其余裸值（record 字面量 / 标量 / record 变量）→ 按内层元素装箱
        if (const ASTNode* innerSomeArg = innerSomeCallArg(initExpr))
            valueExpr = genOptionalBoxByElem(nestedInner, *innerSomeArg, isCoroutine, c);
        else if (isAlreadyOptionalValue(initExpr))
            valueExpr = C.exprs->genExpr(initExpr, isCoroutine, c);
        else
            valueExpr = genOptionalBoxByElem(nestedInner, initExpr, isCoroutine, c);
    } else if (variantElem) {
        // 联合元素：值非 union（genUnionBoxingImpl idx 匹配失败返回空）时先
        // make_variant 装箱；值已是 union（如 some(u)，u: Iterator<int>|None）保持单层
        std::string ubox = genUnionBoxingImpl(variantTypes, initExpr, isCoroutine, c);
        valueExpr = ubox.empty() ? C.exprs->genExpr(initExpr, isCoroutine, c) : ubox;
    } else if (elemCpp == "aura_rt::reflect::Any") {
        // ============================================================
        // bug-183（批 6）：元素是**动态 Any**（`Optional<Any>` / `[Optional<Any>]` 的元素位）
        //   ⇒ `make_optional<aura_rt::reflect::Any>(裸值)` 坏 C++：
        //   g++ `could not convert '_ox0' from 'int' to 'aura_rt::reflect::Any'`。
        //   目标元素类型由上下文写死为 `Any` ⇒ **没有 A1 特化可依赖**，必须在使用点装箱。
        //   复用 `genAnyParamBoxing` 的「剥嵌套 Any / 动态 Any 透传」判据（同一装箱通道，
        //   最终落到 genAnyBoxing），本处只补「目标元素位 = 动态 Any」这一缺失入口。
        //   ⚠️ 值本身已是动态 Any（`some(<Any 变量>)`）⇒ boxed 为空 ⇒ 原样透传（防双层装箱）。
        // ============================================================
        const std::string raw = C.exprs->genExpr(initExpr, isCoroutine, c);
        std::string boxed = C.exprs->genAnyParamBoxing(elemCpp, initExpr, raw, c);
        valueExpr = boxed.empty() ? raw : boxed;
    } else if (elemCpp == "aura_rt::CallableErased*") {
        // ============================================================
        // bug-219 追加（2026-12-20）：Optional<Callable> 元素位——`some(p.to_string)` /
        //   隐式装箱 `let o: Optional<Callable> = p.to_string` / 返回·实参位的 some 都经这里。
        //   元素是裸 Callable（C++ CallableErased*）⇒ 函数形态值必须包装为 erased 值
        //   （与 let/return/实参位同源 genErasedInitValue：MemberAccess 方法值/别名函数/
        //   构造器/内置成员 → kind0 erased 包装；Callable 值拷贝透传、不二次包装）。
        //   旧实现走 genExpr ⇒ 产出 CallableObj* 塞进 make_optional<CallableErased*> 坏 C++。
        // ============================================================
        valueExpr = C.exprs->genErasedInitValue(initExpr, nullptr, c);
    } else {
        valueExpr = C.exprs->genExpr(initExpr, isCoroutine, c);
    }

    const int oid = C.fn.unionBoxingCounter_++;
    const std::string ov = "_ox" + std::to_string(oid);
    const std::string oh = "_ohx" + std::to_string(oid);
    // 容器元素：内层装箱结果必为 GC 堆指针（make_optional/make_variant 返回），外层
    // make_optional 内 alloc 可能触发 GC → 恒需 GcRootHandle；非容器沿用原
    // isHeapSemType(initExpr.inferredType) 判定
    const bool heap = isContainer || C.exprs->isHeapSemType(initExpr.inferredType, &c.tParams);
    std::ostringstream oss;
    oss << "[&]() -> auto {\n";
    // S7-B0：Optional 装箱 IIFE 的清理守卫（旧轨返回空串 ⇒ 产物逐字不变）
    oss << C.exprs->iifeScopeGuardStmt("    ");
    oss << "    auto " << ov << " = (" << valueExpr << ");\n";
    // feature-15 S7-B4（G2 点 #43）：Optional 装箱值的根化改走帧槽（IIFE 自带 Scope）。
    const bool g2 = true;   // S9-C7: 旧轨已删，G2 恒生效
    const std::string ohUse = g2 ? ov : (oh + ".get()");
    if (heap) {
        // bug-183：元素是动态 **Any 值**（不是指针）时，真正的 GC 指针只活在 `v.p` 里
        //   ⇒ 根化必须指向 `&_ox.v.p`；指向整个 Any 的地址 GC 读不到（与
        //   genAnyElemListExpr 的元素根化同款契约）。旧轨已删（g2 恒真），不额外加分支。
        const bool anyVal = (elemCpp == "aura_rt::reflect::Any");
        if (g2)
            oss << "    _rf_" << C.fn.currentFrameId_ << ".add((aura_rt::GcObject**)&" << ov
                << (anyVal ? ".v.p" : "") << ");\n";
        else
            oss << "    aura_rt::GcRootHandle<decltype(" << ov << ")> " << oh
                << "(" << ov << ");\n";
    }
    oss << "    return aura_rt::make_optional<" << elemCpp << ">("
        << (heap ? ohUse : ov) << ");\n";
    oss << "  }()";
    return oss.str();
}

// #1：接口视图元素装箱 IIFE——ViewRoot 保护视图 self 后 make_optional<elemCpp>(视图值)。
// 与 genUnionBoxingImpl 的视图变体 ViewRoot 模式一致（viewExpr 已含 self 的 GcObject*，
// compact 会重写 GcRootHandle 取最新地址，get() 重建视图）。不能复用 genOptionalBoxIIFE：
// isHeapSemType(InterfaceSemType)=true 会生成 GcRootHandle<视图>（视图非指针）→ 编译失败。
std::string CgTypeSystem::genOptionalViewValueBox(const std::string& elemCpp,
                                                    const std::string& viewExpr) {
    const int oid = C.fn.unionBoxingCounter_++;
    const std::string vv = "_ov" + std::to_string(oid);
    const std::string vr = "_ovr" + std::to_string(oid);
    std::ostringstream oss;
    oss << "[&]() -> auto {\n";
    oss << "    auto " << vv << " = (" << viewExpr << ");\n";
    oss << "    aura_rt::ViewRoot<decltype(" << vv << ")> " << vr << "(" << vv << ");\n";
    oss << "    return aura_rt::make_optional<" << elemCpp << ">(" << vr << ".get());\n";
    oss << "  }()";
    return oss.str();
}

// bug-175（外审 BUG-N）：record **字段**声明类型的按位实例化。
//
// 现象：`type Node<T> = { val: T, next: Optional<Node<T>> }` +
//   `let n2: Node<int> = { val = 2, next = none() }`
//   ⇒ `aura_rt::make_none<Node<T>*>()` / `make_optional<Node<T>*>(…)`
//   ⇒ g++ `'T' was not declared in this scope`（T 早已在实例化点被 int32_t 取代）。
//
// 根因：`RecordSemType::fields` 存的是**声明态**字段类型（含裸泛型名 T），而字面量
//   的目标 record 已经实例化（`canonicalName` / `resolvedName` = "Node<int32_t>"）。
//   `genRecordFieldValue` 直接 `mapSemType(fldTy)` ⇒ 裸 T 泄漏到 C++ 模板实参。
//   声明位（`let n2: Node<int> = …` 的变量类型）走 recordCppName 是对的，所以只有
//   字段**值**这一侧露馅。
//
// 修法：复用既有的调用点实例化通道 `instantiateMethodParamCpp`（bug-05/bug-18 先例：
//   从 recvTypeKey 的 `<…>` 取实参，按 `C.types.typeAliasTemplateParams_[declName]` 的泛型
//   形参名做**裸词**替换，replaceBareToken 防嵌套子串误替换）—— 不另写代入逻辑。
//   取不到实例化键（匿名 record / 无 `<…>`）或字段不含泛型名 ⇒ 原样返回（零影响）。
std::string CgTypeSystem::instantiateRecordFieldElem(const SemType* recType,
                                                      const std::string& elemCpp) {
    if (elemCpp.empty()) return elemCpp;
    std::string key;
    if (auto* r = dynamic_cast<const RecordSemType*>(recType)) key = r->canonicalName;
    else if (auto* g = dynamic_cast<const GenericSemType*>(recType)) key = g->resolvedName;
    const size_t lt = key.find('<');
    if (lt == std::string::npos || lt == 0) return elemCpp;
    return C.exprs->instantiateMethodParamCpp(key.substr(0, lt), elemCpp, key);
}

// record 字段值装箱——按字段声明类型（RecordSemType.fields 中与 fieldName
// 同名字段的声明类型）生成字段值表达式：
//   - 字段声明为 Optional（OptionalSemType / GenericSemType{name=="Optional"}）：
//     复用 genOptionalTargetInit 装箱（some(arg)/none()/已是 Optional 值防二次装箱，
//     裸值/record 字面量 → make_optional<elem>）
//   - 字段声明为 UnionSemType：genUnionBoxing 装箱（含堆联合 Variant 路径；
//     全值联合 std::variant 返回空 → 直赋靠隐式构造）
//   - 字段声明为接口视图（InterfaceSemType，含泛型接口 Comparable<Point>）且字段值
//     为 record → genRecordToViewIIFE 做 record→view 转换（与 genLetStmt 接口视图
//     let 同构）；字段值已是视图 → 直赋不转换。outViewValue 置 true（视图是值类型，
//     调用方必须跳过 GcRootHandle，否则 GcRootHandle<视图> 编译失败）。
//   - 其余字段类型（纯 record/list/Iterator）或 recType 非 RecordSemType
//     （无法查字段声明类型）→ 直接 genExpr，不装箱（保 t06/t12/t14 不误伤）。
std::string CgTypeSystem::genRecordFieldValue(const SemType* recType,
                                               const ASTNode& fieldValue,
                                               const std::string& fieldName,
                                               bool isCoroutine,
                                               FunctionGenContext& c,
                                               bool* outViewValue) {
    if (outViewValue) *outViewValue = false;
    const auto* rs = dynamic_cast<const RecordSemType*>(recType);
    if (!rs) return C.exprs->genExpr(fieldValue, isCoroutine, c);
    const SemType* fldTy = nullptr;
    for (const auto& [name, type] : rs->fields) {
        if (name == fieldName) { fldTy = type.get(); break; }
    }
    if (!fldTy) return C.exprs->genExpr(fieldValue, isCoroutine, c);

    // ============================================================
    // feature-21 P8 阶段 2 补批 2（T1，缺口 A）：记录字面量的 `Any` 字段值装箱。
    // 缺口实测：`type ABox = { a: Any }` + `{ a = 5 }` ⇒ g++
    //   `no match for 'operator=' (operand types are 'aura_rt::reflect::Any' and 'int')`
    //   （旧产物 `ab.get()->a = _fh_0_a.get();`，_fh 是 GcRootHandle<int>）。
    // 语义（与补批 1 的 genAnyParamBoxing 同构，装箱通道仍只有 genAnyBoxing）：
    //   · 字段声明 Any{inner 非空}（理论形态）：mapSemType 会让 C++ 字段就是 inner
    //     类型（A1 零成本），值已是该类型 ⇒ 直赋不装箱；
    //   · 字段声明 Any{空}（`a: Any` 的真实形态）：C++ 字段是 `aura_rt::reflect::Any`
    //     值语义结构体 ⇒ 值必须走 of_int/of_float/of_ptr：
    //       - 值静态类型 Any{inner 非空}（`let a: Any = 5` 的 A1 替换变量）⇒ 按 inner 装；
    //       - 值静态类型 Any{空}（动态 Any 值）⇒ 透传（防双层装箱）；
    //       - 其余非空类型 ⇒ 按值自身类型装；
    //       - inferredType 缺失 ⇒ 透传（防御，不臆测）。
    // outViewValue 置 true：装箱结果是**值**（不在 GC 堆中直接持有指针），调用方必须
    //   跳过 GcRootHandle——否则对 Any 值 / int 值包根即坏 C++（GcRootHandle<int>）。
    //   与接口视图字段（值类型）走同一旁路标志（既有语义即「值类型字段」）。
    // ============================================================
    if (auto* anyFld = dynamic_cast<const AnySemType*>(fldTy)) {
        if (anyFld->inner) return C.exprs->genExpr(fieldValue, isCoroutine, c);
        const SemType* valueTy = fieldValue.inferredType;
        if (!valueTy) return C.exprs->genExpr(fieldValue, isCoroutine, c);
        const SemType* inner = valueTy;
        if (dynamic_cast<const AnySemType*>(valueTy)) {
            inner = static_cast<const AnySemType*>(valueTy)->inner.get();
            while (auto* ai = dynamic_cast<const AnySemType*>(inner)) inner = ai->inner.get();
            if (!inner) return C.exprs->genExpr(fieldValue, isCoroutine, c);
        }
        if (outViewValue) *outViewValue = true;
        return C.exprs->genAnyBoxing(*inner, C.exprs->genExpr(fieldValue, isCoroutine, c), c);
    }

    // ============================================================
    // bug-219 追加（2026-12-20）：**Callable 字段目标**（record 字面量字段 `{ cb = p.to_string }`、
    //   泛型字段 `Hold<Callable> { cb = p.to_string }`、多值返回元组 `return a, b` 的字段位，
    //   三者共用本函数）。
    //   字段目标 C++ 类型 = 实例化后的字段类型串：显式类型走 mapSemType；声明态裸泛型形参
    //   （RecordSemType::fields 存声明态 T）直接取形参名交给 instantiateRecordFieldElem
    //   （mapSemType(未实例化 T) 会回退 "auto"，不能替换）。等于 `aura_rt::CallableErased*`
    //   时字段值走 genErasedInitValue（函数形态引用包装；Callable 值拷贝透传），与 let/return
    //   位同源；outViewValue 不置位（CallableErased* 是 GC 指针，调用方正常 GcRootHandle）。
    // ============================================================
    {
        std::string fldCpp;
        if (auto* gs = dynamic_cast<const GenericSemType*>(fldTy);
            gs && gs->resolvedName.empty())
            fldCpp = gs->name;
        else
            fldCpp = mapSemType(*fldTy);
        fldCpp = instantiateRecordFieldElem(recType, fldCpp);
        if (fldCpp == "aura_rt::CallableErased*") {
            const FuncSemType* sig = nullptr;
            if (auto* cs = dynamic_cast<const CallableSemType*>(fldTy);
                cs && cs->origins.size() == 1)
                sig = cs->origins[0].get();
            return C.exprs->genErasedInitValue(fieldValue, sig, c);
        }
    }

    if (auto* os = dynamic_cast<const OptionalSemType*>(fldTy)) {
        if (std::string elem = os->elementType ? mapSemType(*os->elementType) : ""; !elem.empty())
            return genOptionalTargetInit(fieldValue, instantiateRecordFieldElem(recType, elem),
                                        isCoroutine, c);
    } else if (auto* gs = dynamic_cast<const GenericSemType*>(fldTy)) {
        if (gs->name == "Optional") {
            if (const std::string elem = optionalElemCppName(fldTy, c); !elem.empty())
                return genOptionalTargetInit(fieldValue, instantiateRecordFieldElem(recType, elem),
                                            isCoroutine, c);
        } else if (gs->name == "Iterator") {
            // #5：字段声明为 Iterator 视图 + 字段值为 record → record→view 转换
            //（与下方 InterfaceSemType 字段分支同族；视图是值类型，
            //  outViewValue 置 true 让调用方跳过 GcRootHandle）
            if (outViewValue) *outViewValue = true;
            if (auto* rt = dynamic_cast<const RecordSemType*>(fieldValue.inferredType);
                rt && !rt->canonicalName.empty()) {
                std::string viewCppType = mapSemType(*fldTy);
                if (isIfaceViewTypeName(viewCppType))
                    return genRecordToViewIIFE(C.exprs->genExpr(fieldValue, isCoroutine, c),
                                               rt->canonicalName, viewCppType);
            }
            return C.exprs->genExpr(fieldValue, isCoroutine, c);
        }
    } else if (auto* u = dynamic_cast<const UnionSemType*>(fldTy)) {
        if (std::string boxed = genUnionBoxing(*u, fieldValue, isCoroutine, c); !boxed.empty()) return boxed;
    } else if (dynamic_cast<const InterfaceSemType*>(fldTy)) {
        // #3：接口视图字段（值类型）→ 调用方跳过 GcRootHandle
        if (outViewValue) *outViewValue = true;
        if (auto* rt = dynamic_cast<const RecordSemType*>(fieldValue.inferredType);
            rt && !rt->canonicalName.empty()) {
            if (const std::string viewCppType = mapSemType(*fldTy); isIfaceViewTypeName(viewCppType))
                return genRecordToViewIIFE(C.exprs->genExpr(fieldValue, isCoroutine, c),
                                           rt->canonicalName, viewCppType);
        }
        return C.exprs->genExpr(fieldValue, isCoroutine, c);
    }
    return C.exprs->genExpr(fieldValue, isCoroutine, c);
}

// #1：按元素 C++ 类型与值形态生成 make_optional<elemCpp>(值)：
//   - 元素为接口视图（Stringer/Comparable<...>/Iterator<...>）且值为 record →
//     record→view 预转换（genRecordToViewIIFE）后装箱
//   - 元素为接口视图且值已是视图 → ViewRoot 保护后装箱
//   - 其余（普通堆 record / 值类型 / std::function / list 等）→ 显式模板参数
//     make_optional<elemCpp>(值)，堆值经 GcRootHandle 保护
std::string CgTypeSystem::genOptionalBoxByElem(const std::string& elemCpp,
                                                 const ASTNode& val,
                                                 bool isCoroutine, FunctionGenContext& c) {
    if (elemCpp.empty()) return "";
    if (isIfaceViewTypeName(elemCpp)) {
        if (auto* rt = dynamic_cast<const RecordSemType*>(val.inferredType);
            rt && !rt->canonicalName.empty()) {
            return genOptionalViewValueBox(
                elemCpp,
                genRecordToViewIIFE(C.exprs->genExpr(val, isCoroutine, c), rt->canonicalName, elemCpp));
        }
        if (val.inferredType && CgExprEmitter::isIfaceView(val.inferredType))
            return genOptionalViewValueBox(elemCpp, C.exprs->genExpr(val, isCoroutine, c));
    }
    return genOptionalBoxIIFE(elemCpp, val, isCoroutine, c);
}

// #1：显式 Optional<X> 目标的初始化器装箱（genLetStmt else 兜底 / genReturnStmt 共用）。
// 按初始化器形态分发：
//   - some(arg)：对 arg 装箱（元素为接口视图 → record→view；元素为 std::function →
//     显式模板参数；record 字面量 → make_optional<elem>(record)；普通值 → 显式模板参数）
//   - none()：make_none<elem>（P1-1 已修路径，保持）
//   - 已是 Optional 值（Optional 变量 / 调用返回 Optional / 条件表达式）：不装箱
//     （防二次装箱），返回其裸表达式；复合表达式（条件等）内的 some() 经
//     C.fn.optionalTargetElem_ 感知目标元素（genCallExpr some() 分支消费）
//   - 其余（裸值 / record 字面量）：genOptionalBoxByElem 装箱
std::string CgTypeSystem::genOptionalTargetInit(const ASTNode& init,
                                                  const std::string& elemCpp,
                                                  bool isCoroutine, FunctionGenContext& c) {
    if (elemCpp.empty()) return "";
    const std::string savedElem = C.fn.optionalTargetElem_;
    C.fn.optionalTargetElem_ = elemCpp;   // 复合初始化器内嵌 some() 感知目标元素

    // G1 条件分支死角：ConditionalExpr 逐分支按目标元素装箱——Sema propagateCanonicalName
    // 会把顶层 inferredType 改写为 Optional（`let o: Optional<Point> = flag ? {..} : {..}`），
    // 若按 isAlreadyOptionalValue 判定会误判"已是 Optional"直赋裸 Point* 三元。逐分支
    // genOptionalTargetInit 使 `flag ? {..} : {..}` / `flag ? {..} : none()` 生成
    // `flag ? make_optional<Point*>(rec) : make_none<Point*>()`（三元分支类型一致）。
    // 分支为 Optional 变量/函数返回时 isAlreadyOptionalValue 命中 → 直通不二次装箱。
    if (auto* cond = dynamic_cast<const ConditionalExpr*>(&init)) {
        const std::string t = cond->thenBranch
            ? genOptionalTargetInit(*cond->thenBranch, elemCpp, isCoroutine, c) : "";
        const std::string el = cond->elseBranch
            ? genOptionalTargetInit(*cond->elseBranch, elemCpp, isCoroutine, c) : "";
        std::string result = "(" + C.exprs->genExpr(*cond->cond, isCoroutine, c) + " ? " + t + " : " + el + ")";
        C.fn.optionalTargetElem_ = savedElem;
        return result;
    }

    std::string result;
    // some(arg)：提取实参装箱（arg 内嵌套 some() 需 CTAD → 临时清空目标元素）
    const ASTNode* someArg = nullptr;
    if (auto* call = dynamic_cast<const CallExpr*>(&init)) {
        if (auto* id = dynamic_cast<const Identifier*>(call->callee.get());
            id && id->name == "some" && call->args.size() == 1)
            someArg = call->args[0].get();
    }
    if (someArg) {
        C.fn.optionalTargetElem_.clear();
        result = genOptionalBoxByElem(elemCpp, *someArg, isCoroutine, c);
    } else if (CgStmtEmitter::isNoneCallExpr(init)) {
        result = "aura_rt::make_none<" + elemCpp + ">()";
    } else if (isAlreadyOptionalValue(init)) {
        // 已是 Optional 值 → 直接裸引用（不装箱）
        result = C.exprs->genExpr(init, isCoroutine, c);
    } else {
        result = genOptionalBoxByElem(elemCpp, init, isCoroutine, c);
    }

    C.fn.optionalTargetElem_ = savedElem;
    return result;
}

std::string CgTypeSystem::genUnionBoxingImpl(
    const std::vector<std::string>& cppTypes,
    const ASTNode& init, const bool isCoroutine, FunctionGenContext& c) {
    // 定位变体索引 I：初始值 C++ 类型 == 某变体 C++ 类型
    // （record 需 canonicalName 已传播，如 let 场景 checkLetDecl 的 propagateCanonicalName）
    int idx = -1;
    if (init.inferredType) {
        // feature-21 P8（A3）：`[Any]` 元素位的 inferredType 已被写成**元素位类型**（Any<联合>），
        // 值的具体类型只能按语法形态取；其余路径照旧用 inferredType 的映射。
        std::string initCpp;
        if (dynamic_cast<const AnySemType*>(init.inferredType)) {
            if (dynamic_cast<const IntLiteral*>(&init))            initCpp = "int32_t";
            else if (dynamic_cast<const FloatLiteral*>(&init))     initCpp = "double";
            else if (dynamic_cast<const StringLiteral*>(&init))    initCpp = "aura_rt::GcString*";
            else if (dynamic_cast<const BoolLiteral*>(&init))      initCpp = "bool";
            else initCpp = mapSemType(*init.inferredType);
        } else {
            // 批 C（C2 的 CodeGen 半，2026-12-14）：未绑定泛型形参作为装箱初值
            //   （`fun g<T>(x: T) -> T | string { return x }`）：`mapSemType` 对未绑定泛型
            //   返回 "auto"（TypeMap.cpp 的 GenericSemType 未实例化兜底）⇒ 匹配不到
            //   cppTypes 里的泛型名 `T`（fillReturnCtx 经 unionVariantCppType 产出）
            //   ⇒ idx<0 返回空 ⇒ genReturnStmt 回退裸 `return x;` ⇒ g++ 坏 C++
            //   （`invalid conversion from 'int' to 'Variant<int, GcString*>*'`）。
            //   改用泛型形参名本身匹配（模板实参上下文合法）。
            auto* gsInit = dynamic_cast<const GenericSemType*>(init.inferredType);
            initCpp = (gsInit && gsInit->resolvedName.empty()) ? gsInit->name
                                                               : mapSemType(*init.inferredType);
        }
        for (size_t k = 0; k < cppTypes.size(); ++k) {
            if (cppTypes[k] == initCpp) { idx = static_cast<int>(k); break; }
        }
    }
    // none() 赋给含 None 变体的联合（如 Iterator<int> | None）：初始值推断为
    // NoneSemType，直接定位 NoneType 变体（expr 下方特判为 aura_rt::None）
    if (idx < 0 && CgStmtEmitter::isNoneCallExpr(init)) {
        for (size_t k = 0; k < cppTypes.size(); ++k)
            if (cppTypes[k] == "aura_rt::NoneType") { idx = static_cast<int>(k); break; }
        // none() → 联合含 Optional<X> 变体（如 u63: int | Optional<string>）：
        // Optional 变体的 None 值 = make_none<X>()（Optional<X>* 堆指针），
        // 与 NoneType 变体（aura_rt::None 值）区分开
        if (idx < 0) {
            for (size_t k = 0; k < cppTypes.size(); ++k)
                if (cppTypes[k].rfind("aura_rt::Optional<", 0) == 0) {
                    idx = static_cast<int>(k); break;
                }
        }
    }
    // 缺口 2 修复：idx 匹配失败但 init 是 record 且某变体是接口视图
    // → record→适配器 view() 预转换后装箱（复用 genRecordToViewIIFE）
    std::string viewCppType;
    if (idx < 0 && init.inferredType
        && dynamic_cast<const RecordSemType*>(init.inferredType)) {
        for (size_t k = 0; k < cppTypes.size(); ++k) {
            if (isIfaceViewTypeName(cppTypes[k])) {
                viewCppType = cppTypes[k];
                idx = static_cast<int>(k);
                break;
            }
        }
    }
    if (idx < 0) return "";  // 未匹配（联合值直接赋值 / Sema 应已报错）

    std::string expr;
    const bool isIfaceViewVariant = isIfaceViewTypeName(cppTypes[idx]);
    if (CgStmtEmitter::isNoneCallExpr(init)) {
        if (cppTypes[idx] == "aura_rt::NoneType") {
            expr = "aura_rt::None";   // NoneType 变体：none() → NoneType 值
        } else {
            // Optional<X>* 变体（u63: int | Optional<string>）：none() → make_none<X>()
            expr = "aura_rt::make_none<" + optionalElemCpp(cppTypes[idx]) + ">()";
        }
    } else if (!viewCppType.empty()) {
        // 缺口 2：record→适配器 view() 预转换（先生成 record 指针表达式，再包 IIFE）
        // A1（clang-analyzer-core.NonNullParamChecker，:492 `rt->canonicalName`）：下方解引用 rt。
        // 空可达性：**不可达**。viewCppType 只在 :468-477 的
        //   `idx<0 && init.inferredType && dynamic_cast<const RecordSemType*> 非空` 分支内被赋值，
        //   而进入本分支的条件正是 viewCppType 非空 ⇒ 该谓词当时为真；同一函数内
        //   init.inferredType 在两步之间无任何写入（唯一别名是 init 本身，未被改）。
        // fallback 语义：assert 守该不变式（NDEBUG 下消失）+ release 兜底返回 ""——
        //   与 :478「未匹配 ⇒ 返回空串（联合值直接赋值）」同一退路，最坏只是产物缺一次
        //   view() 预转换（C++ 编译期可见错误），不会崩、不会 UB、不会静默生成错值。
        auto* rt = dynamic_cast<const RecordSemType*>(init.inferredType);
        assert(rt && "viewCppType 非空 ⇒ init.inferredType 必为 RecordSemType（见上不变式）");
        if (!rt) return "";
        expr = genRecordToViewIIFE(C.exprs->genExpr(init, isCoroutine, c), rt->canonicalName, viewCppType);
    } else {
        expr = C.exprs->genExpr(init, isCoroutine, c);
    }

    const int bid = C.fn.unionBoxingCounter_++;
    // none() 的推断类型（NoneSemType）会误判堆；NoneType 是 POD 值，无需 GcRootHandle
    bool initIsHeap = C.exprs->isHeapSemType(init.inferredType, &c.tParams) && !CgStmtEmitter::isNoneCallExpr(init);
    // make_none<X>() 返回 Optional<X>* 堆指针（make_variant 内 alloc 可能触发 GC），需保护
    if (CgStmtEmitter::isNoneCallExpr(init) && idx >= 0 && cppTypes[idx] != "aura_rt::NoneType")
        initIsHeap = true;
    std::ostringstream oss;
    oss << "[&]() -> auto {\n";
    // S7-B0：Variant/接口视图装箱 IIFE 的清理守卫（旧轨返回空串 ⇒ 产物逐字不变）
    oss << C.exprs->iifeScopeGuardStmt("    ");
    oss << "    auto _bx" << bid << " = (" << expr << ");\n";
    if (isIfaceViewVariant) {
        // 缺口 1 修复：接口视图变体用 ViewRoot 包裹（保护 self，不破坏视图）
        // ViewRoot 内部 GcRootHandle<GcObject*> 持 _bx.self（正确的 GC 指针）；
        // 不能用 GcRootHandle<视图值>——compact 会把视图值前 8 字节（函数指针）当指针覆写
        oss << "    aura_rt::ViewRoot<decltype(_bx" << bid << ")> _vr" << bid
            << "(_bx" << bid << ", aura_rt::GcRootScope::ThreadLocal);\n";
        oss << "    auto* _mv" << bid << " = aura_rt::make_variant<";
        for (size_t k = 0; k < cppTypes.size(); ++k) {
            if (k > 0) oss << ", ";
            oss << cppTypes[k];
        }
        // 先 memcpy 视图值（fn 字段不受 GC 影响），再覆写 self：
        // make_variant 内部 alloc 窗口若触发 compact，_bx.self（栈上裸指针）
        // 已悬垂，用 _vr.h.get()（GcRootHandle 由 GC 更新）取最新适配器地址
        oss << ">(" << idx << ", &_bx" << bid << ");\n";
        oss << "    _mv" << bid << "->get<" << idx << ">().self = _vr" << bid << ".h.get();\n";
        oss << "    return _mv" << bid << ";\n";
    } else if (initIsHeap) {
        // 原路径：普通堆值用 GcRootHandle<T> 包裹
        // feature-15 S7-B4（G2 点 #46）：根化改走帧槽（IIFE 自带 Scope）。
        //   `make_variant` 收的是「指针变量的地址」：旧 = `&_bhx{bid}.get()`（Ref 模式 ⇒
        //   即 `_bx{bid}` 本体），新 = `&_bx{bid}` —— 同一地址，语义等价。
        const bool g2v = true;   // S9-C7: 旧轨已删，G2 恒生效
        const std::string bhxUse = g2v ? ("_bx" + std::to_string(bid))
                                       : ("_bhx" + std::to_string(bid) + ".get()");
        if (g2v)
            oss << "    _rf_" << C.fn.currentFrameId_ << ".add((aura_rt::GcObject**)&_bx" << bid << ");\n";
        else
            oss << "    aura_rt::GcRootHandle<decltype(_bx" << bid << ")> _bhx"
                << bid << "(_bx" << bid << ");\n";
        oss << "    return aura_rt::make_variant<";
        for (size_t k = 0; k < cppTypes.size(); ++k) {
            if (k > 0) oss << ", ";
            oss << cppTypes[k];
        }
        oss << ">(" << idx << ", &" << bhxUse << ");\n";
    } else {
        // 值/指针裸值：直接取地址
        oss << "    return aura_rt::make_variant<";
        for (size_t k = 0; k < cppTypes.size(); ++k) {
            if (k > 0) oss << ", ";
            oss << cppTypes[k];
        }
        oss << ">(" << idx << ", &_bx" << bid << ");\n";
    }
    oss << "  }()";
    return oss.str();
}

} // namespace Aura
