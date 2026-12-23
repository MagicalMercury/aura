#include <algorithm>

#include "CgExprEmitter.h"
#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgStmtEmitter.h"
#include "../Metadata/AuraNames.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <sstream>
#include <system_error>

namespace Aura {

namespace {

// 批 F（F3 / bug-214）：double 的最短可往返文本。
// ⚠️ 与 runtime/builtin/string.cpp 的 formatDoubleShortest **判据/回退逐字同源**
//   （`std::to_chars` 无格式参数 = 最短表示 + 保证 `float(str(x)) == x`；失败回退 `%.17g`）。
//   旧实现 `std::to_string(double)` 是固定 6 位小数：`1.23456789012345` 截成 `1.234568`、
//   `1e-7` 直接变成 `0.000000`（值变 0）。
//   （FC4-7a/N-28：`str(float)` 的 NaN → `"nan"` 归一在 runtime/builtin/string.cpp 侧做；
//    NaN 不会作为源码浮点字面量进入本 CodeGen 字面量发射路径。）
// ⚠️ CodeGen 额外要求：生成的 token 必须是 C++ **浮点**字面量 —— 裸 `1` 会在
//   `1.0 / 3.0` 里退化成整数除法（实测 ⇒ 0）。故最短文本不含 `.`/`e`/`E` 时补 `.0`
//   （`1` ⇒ `1.0`；`12345678901234567168` ⇒ `… .0`）；`1e-07` / `0.3000…` 已含 `.`/e 不动。
//   `str(float)` 仍输出纯最短文本（`1`），不补 `.0`。
std::string formatDoubleShortest(double val) {
    char buf[64];
    std::string s;
    auto res = std::to_chars(buf, buf + sizeof(buf), val);
    if (res.ec == std::errc()) {
        s.assign(buf, static_cast<size_t>(res.ptr - buf));
    } else {
        int len = std::snprintf(buf, sizeof(buf), "%.17g", val);
        s.assign(buf, static_cast<size_t>(len > 0 ? len : 0));
    }
    if (std::isfinite(val) && s.find_first_of(".eE") == std::string::npos) {
        s += ".0";
    }
    return s;
}

} // namespace

// ============================================================
// isHeapSemType — 成员方法实现（原 file-static，提升为成员供 StmtGen 使用）
// ============================================================
bool CgExprEmitter::isHeapSemType(const SemType* type,
                                  const std::vector<std::string>* tParams) const {
    if (!type) return false;
    if (auto* p = dynamic_cast<const PrimSemType*>(type))
        return p->kind == PrimSemType::String;
    if (dynamic_cast<const NoneSemType*>(type)) return false;
    if (dynamic_cast<const ErrorSemType*>(type)) return false;
    // ============================================================
    // feature-21 P8 阶段 2 补批 2（T2，缺口 B）：`Any` 是**值类型**（非堆）。
    //   `aura_rt::reflect::Any` = {const TypeInfo*, union{v.p}, Kind} 的 POD 结构体
    //   （reflect.h:69-97），随栈/record 内存活，本身不是 GcObject 派生对象。
    //   必须**显式**返回 false——不能靠本函数末尾的 `return true;` 默认（未知一律判堆）：
    //     · Any 字段赋值否则会生成 `static_cast<GcObject*>(Any)` / GcRootHandle<Any>
    //       ⇒ 坏 C++（缺口 B 实测）；GC 面由 record desc 的 `Any#v.p` 子偏移 +
    //       GcPtrLayout<Any> 承担（红线 3：不改 desc 编码）；
    //     · Any 接收者的方法调用（T3/T4）据此走值路径（`.` 而非 `->`，obj 不根化）。
    //   与下方 enum 分支（值语义壳 ⇒ 显式 false）同款纪律。
    // ============================================================
    if (dynamic_cast<const AnySemType*>(type)) return false;
    // P1：接口语义类型按堆处理——接口值是"值视图 + 堆适配器"复合形态，视图含
    // GC 指针 self。接收者保护/字段赋值等场景需要 GC 参与决策；
    // 具体传参包装由 genGcRootedArgs 的视图排他判定（isIfaceView）另行排除。
    // std::function 是 C++ RT 值，不在 GC 堆中，恒非堆。
    if (dynamic_cast<const InterfaceSemType*>(type)) return true;
    // feature-06（阶段 B）：fun(A)->R 值 = GC 堆 CallableObj（捕获槽 desc 追踪，
    // 存储/传参按堆保护——机制性消灭闭包 GcRootHandle 手工包根缺陷族 #14/#24/
    // #32/#52/#55）。例外（旧 lambda 路径值非堆）：闭包自身泛型形态——未绑定泛型
    // 且非外层模板参数（ctx().tParams 提供）时值是模板 lambda/auto，非 GC 指针，
    // 生成 GcRootHandle<lambda> 会编译失败（change.md §5 风险首行的未绑定判定）。
    if (auto* f = dynamic_cast<const FuncSemType*>(type)) return !funcTypeHasOwnUnboundGeneric(f, tParams);
    // feature-06（阶段 C）：裸 Callable 值 = GC 堆 CallableErased（desc 追踪 target
    // 槽）——存储/传参按堆保护（GcRootHandle），与第 2 层 CallableObj 同机制。
    if (dynamic_cast<const CallableSemType*>(type)) return true;
    // 内置 Iterator：值视图（{nextFn, self}，16B），非 GC 堆对象。
    // 视图不能被 GcRootHandle<View> 包裹（视图非指针，模板参数不成立），
    // self 由保守栈扫描 / 视图字段 desc 子偏移（genTypeDescriptor）保护。
    // 误判为 heap 会在 record 字段赋值/传参处生成 GcRootHandle<Iterator<T>> → 编译失败
    if (auto* g = dynamic_cast<const GenericSemType*>(type))
        if (g->name == "Iterator") return false;
    // enum（§4.9.5-16 的相邻项）：enum 壳是**值类型**（非 GcObject、零 GC 面、零分配）
    //   ⇒ 必须**显式**返回 false。不能靠默认——本函数末行是 `return true;`（未知类型
    //   一律判堆）⇒ 漏掉这条会把 enum 值当 GC 指针包 `GcRootHandle<Color>`（假根 /
    //   编译失败），且与 CodeGen 第一遍的 `isHeap=false` 口径分叉。
    if (dynamic_cast<const EnumSemType*>(type)) return false;
    if (auto* u = dynamic_cast<const UnionSemType*>(type)) {
        return std::ranges::any_of(u->variants, [this, tParams](const auto& v) {
            return isHeapSemType(v.get(), tParams);
        });
    }
    return true;
}

// ============================================================
// feature-20 批 8（bug-108）isEnumValueSemType — enum（值语义壳）判定
// ------------------------------------------------------------
// 判据同源（**唯一**入口；调用点不得另造判据）：
//   · 认的就是 `C.types.enumTypes_` 装填的那个对象类型 `EnumSemType`（CodeGen.cpp 第一遍
//     `C.types.enumTypes_[t->name] = enumTypeOf(*t)`；批 6 的导入 enum 同款装填）⇒ 与批 3
//     落地的值语义链**同一 hop**，非新判据；
//   · 结论与 `isHeapSemType`（上方 L64）的**显式 enum 分支**（`EnumSemType ⇒ false`
//     = 非堆 = 值类型）逐字一致；
//   · 词法与仓内既有 8 处 `dynamic_cast<const EnumSemType*>` 同款（enumTypeOf /
//     enumReceiverOf / StmtMatch / StmtLet / CoroDecide / DeclTParams /
//     registerImportedEnumAnnotation / mapSemType 的 enum 防御分支）。
// ⚠️ **窄守卫**（只认 enum）：与 DeclFun.cpp:635（值接收者）/ DeclGen.cpp:146 /
//   CodeGen.cpp:620（方法物化 thunk 跳过）的既有纪律一致 —— 不得放宽成
//   `isValueType`（对函数名等非堆登记项亦 true，歧义）；也不得用
//   `!isHeapSemType`（对 Iterator 值视图亦 false ⇒ 会把值视图误判为标量值类型）。
// ============================================================
bool CgExprEmitter::isEnumValueSemType(const SemType* type) {
    return type && dynamic_cast<const EnumSemType*>(type) != nullptr;
}

// 未绑定泛型判定：GenericSemType 且 resolvedName 空（未实例化的模板参数，如泛型
// 方法/函数体内的 T）。此类类型实例化前无法静态判断是否为 GC 指针——T 可实例化
// 为 int/float 等值类型，也可实例化为 record/GcString*/Optional*/Variant* 等继承
// GcObject 的堆类型。若按 isHeapSemType 默认堆直接包装，会生成 GcRootHandle<int>
// 假根（GC mark 扫描读 int 当根指针 → 0xC0000005），故必须延迟到 C++ 编译期判定
// （方案 A：if constexpr，仿 runtime\gc\gc.h:716-725 gc_write_barrier_generic 与
// src\CodeGen\ExprAccess.cpp 字段赋值写屏障未绑定泛型分支的既有先例）。
bool CgExprEmitter::isUnboundGenericSemType(const SemType* type) {
    if (auto* g = dynamic_cast<const GenericSemType*>(type))
        return g->resolvedName.empty() && g->name != "Iterator";
    return false;
}

bool CgExprEmitter::isDeferredGcRoot(const SemType* t,
                                     const std::vector<std::string>* tParams) const {
    return isHeapSemType(t, tParams) && !isIfaceView(t) && isUnboundGenericSemType(t);
}

// feature-06：FuncSemType 是否含"非外层模板提供的未绑定泛型"（闭包自身泛型形态，
// 如 fun([T], fun(T)->U)->[U] 中 T/U 为闭包自身泛型——C++ 值为模板 lambda / auto，
// 非 GC 堆对象）。递归容器（ListSemType/FuncSemType 参数返回/Optional）——
// compose/retry/mapper 形态的泛型函数别名实例（Mapper<T,U> 展开）参数/返回内嵌
// 自身泛型，须与直接参数/返回同等判定（否则误判为 CallableObj 堆值）。
bool CgExprEmitter::funcTypeHasOwnUnboundGeneric(const FuncSemType* f,
                                                 const std::vector<std::string>* tParams) const {
    if (!f) return false;
    std::function<bool(const SemType*)> scan = [&](const SemType* t) -> bool {
        if (!t) return false;
        if (dynamic_cast<const ErrorSemType*>(t)) return false;
        if (auto* g = dynamic_cast<const GenericSemType*>(t)) {
            // 未实例化泛型（模板参数形态）。外层 C++ 模板参数（ctx().tParams）
            // 由声明提供——实例化后恒为 CallableObj<具体>*（堆）；闭包自身泛型
            // （不在 ctx().tParams）→ 旧 lambda 路径值（非堆）。
            if (g->resolvedName.empty() && g->name != "Iterator") {
                // bug-125（B4）：内置**具体**类型（`Io` / `Path` 等，`BuiltinRegistry.h:272-273`
                // 登记、cppType 为确定的 `aura_rt::Io` / `aura_rt::Path`）不是「未绑定泛型」：
                // 它们在 Sema 里就是 `GenericSemType{name, resolvedName=""}`（registry 提供
                // C++ 名，没有模板形参语义），却被本判据当成闭包自身泛型 ⇒
                // `fun (io2: Io)` 被推出 CallableObj 新路径、F 域也不收 ⇒ 落到永久防御断言
                // 「removed old-path generator」内部错误（bug-125）。
                // 判据：registry 命中即具体内置类型（模板形参名不可能与内置类型名同名）。
                // bug-136 收口：改为调用**单点谓词**（BuiltinRegistry.h）。判据仍是
                // 「registry 注册的具体具名类型」，与门内的 `resolvedName.empty()` 合取后
                // 等价于原来的 `findType(...)`——能落到这里的 GenericSemType 名字必然属于
                // `BuiltinPrim::Other`（基础类型走 PrimSemType、Any/Callable 有专属载体）。
                if (isBuiltinConcreteTypeName(g->name)) return false;
                if (tParams) {
                    for (auto& tp : *tParams)
                        if (tp == g->name) return false;
                }
                // feature-06：M3 调用点已物化的默认参数闭包泛型名（C.syms.defaultArgMaterializedTypes_）
                // ——调用点补默认闭包实参时 T 已按实参推导为具体类型（mapType 直出
                // int32_t），闭包按具体签名走 CallableObj 新路径（IIFE），不算"自有未
                // 绑定泛型"（否则走旧路径裸 lambda → 无法向 CallableObj 形参推导，坏 C++）
                if (C.syms.defaultArgMaterializedTypes_.contains(g->name)) return false;
                return true;
            }
            return false;   // 已物化（resolvedName 非空）——内部泛型词属 C++ 文本
        }
        if (auto* l = dynamic_cast<const ListSemType*>(t))
            return scan(l->elementType.get());
        if (auto* o = dynamic_cast<const OptionalSemType*>(t))
            return scan(o->elementType.get());
        if (auto* f2 = dynamic_cast<const FuncSemType*>(t)) {
            if (scan(f2->returnType.get())) return true;
            return std::ranges::any_of(f2->paramTypes, [&](const auto& p) {
                return scan(p.get());
            });
        }
        return false;
    };
    if (scan(f->returnType.get())) return true;
    return std::ranges::any_of(f->paramTypes, [&](const auto& p) {
        return scan(p.get());
    });
}

bool CgExprEmitter::listContainsUnboundGeneric(const ListSemType* ls) {
    if (!ls || !ls->elementType) return false;
    if (auto* g = dynamic_cast<const GenericSemType*>(ls->elementType.get()))
        return g->resolvedName.empty() && g->name != "Iterator";
    if (auto* inner = dynamic_cast<const ListSemType*>(ls->elementType.get()))
        return listContainsUnboundGeneric(inner);
    return false;
}

// P1：视图类型判定（值视图 { 函数指针, self }，非 GC 堆对象）
//   - 内置 Iterator<T>（GenericSemType "Iterator"）
//   - 接口视图（InterfaceSemType：Stringer/Comparable/用户接口）
// 视图不能被 GcRootHandle<View> 包裹（视图非指针，模板参数不成立），
// 传参/包装时按非堆值处理，self 由保守栈扫描 / 视图字段 desc 子偏移保护。
bool CgExprEmitter::isIfaceView(const SemType* t) {
    if (!t) return false;
    if (auto* g = dynamic_cast<const GenericSemType*>(t))
        return g->name == "Iterator";
    if (dynamic_cast<const InterfaceSemType*>(t))
        return true;
    return false;
}

// 联合变体堆封装判定：isHeapSemType（堆对象）|| isIfaceView（视图含 self GC 指针）。
// 视图变体必须进 aura_rt::Variant<T...>*（descForI 子偏移扫描），
// 否则错误生成 std::variant → self 对 GC 不可见 → 悬垂崩溃。
// feature-21 P8 s2-fix2（T2 连带）：`Any` 是**值类型**（isHeapSemType 已显式 false），
//   但 Any 的 GC 引用在 `v.p` 子槽（GcPtrLayout<Any>）——与接口视图同族：值语义
//   但内部含 GC 指针。这里必须**显式**保留堆 Variant 封装，不能靠 isHeapSemType
//   的默认值：否则 Any 变体会落 ValueVariant（全值语义、无 desc），与改动前行为
//   分叉，也与 Sema 的判定对齐关系破裂（unionVariantGcUnsafe 对 Any 落末尾
//   `return true` = 不允许进 std::variant ⇒ Sema 保持 UnionSemType 不折叠）。
// ⚠️ 遗留（本批未修，不属四缺口）：Variant::descForI 目前只认指针变体与
//   is_iface_view_v 子偏移，Any 变体的 v.p 仍不被扫描（改动前同样如此，
//   非本批引入；已如实列在回报的遗留项）。
bool CgExprEmitter::isUnionHeapVariant(const SemType* t,
                                       const std::vector<std::string>* tParams) const {
    if (dynamic_cast<const AnySemType*>(t)) return true;
    return isHeapSemType(t, tParams) || isIfaceView(t);
}

// ============================================================
// bug-141 遗留（Scheme B 批 1）：纯值变体 union 的**可内联性**判据
// ============================================================
// ① 纯值变体 union（bug-141 gate 原判定的**唯一抽取**，含 mapSemType 兜底）：
//    `UnionSemType` 且**所有**变体都 `!isUnionHeapVariant`（非堆 / 非接口视图 / 非 Any）；
//    语义类型缺失时退化为 `mapSemType` 结果串前缀 —— 与 mapSemType 的
//    「值 union → ValueVariant / 含堆 → Variant*」分流**同源**，不引入第二套判据。
bool CgExprEmitter::isPureValueUnionType(const SemType* t) {
    if (!t) return false;
    if (auto* us = dynamic_cast<const UnionSemType*>(t)) {
        if (us->variants.empty()) return false;
        for (const auto& v : us->variants)
            if (!v || isUnionHeapVariant(v.get(), nullptr)) return false;
        return true;
    }
    return C.typeSys->mapSemType(*t).rfind("aura_rt::ValueVariant<", 0) == 0;
}

// ② 可内联（"纯值 union **且**每个变体都是已知的 ≤8 字节值类型"）：
//    只有它成立，`ValueVariant` 才必然 ≤ 16B（`8(index_) + max(sizeof(Ts))`），
//    `CallArg::buf[16]` 才装得下（实测 4 种组合均为 16，见
//    `scripts/_tmp/scheme_b_sizeof.cpp` 的 static_assert）。
//    变体白名单 = Prim / Enum / None：
//      · int/float/bool → 4 / 8 / 1 字节（string 是 PrimSemType 但走 GcString*，
//        已被 ① 的 isUnionHeapVariant 排除，到不了这里）；
//      · enum 壳 → 4 字节（单 `_Tag` 成员）；
//      · None → 1 字节。
//    其它（未绑定 `GenericSemType`、`CallableSemType` 等）尺寸不可静态判定 ⇒ **拒绝**，
//    该类型仍走旧门（不发 thunk ⇒ pruneUnmaterialized 渲染 nullptr）。
//    ⇒ 渐进放开：宁可少放一个类型，也绝不生成装不下 / 坏类型的 C++。
bool CgExprEmitter::isErasedInlineU(const SemType* t) {
    if (!isPureValueUnionType(t)) return false;
    auto* us = dynamic_cast<const UnionSemType*>(t);
    if (!us) return true;   // mapSemType 兜底命中：C++ 形态已是 ValueVariant，按名信任
    for (const auto& v : us->variants) {
        if (!v) return false;
        if (dynamic_cast<const PrimSemType*>(v.get())) continue;
        if (dynamic_cast<const EnumSemType*>(v.get())) continue;
        if (dynamic_cast<const NoneSemType*>(v.get())) continue;
        return false;
    }
    return true;
}

// ============================================================
// 表达式总调度
// ============================================================

std::string CgExprEmitter::genExpr(const ASTNode& expr, bool isCoroutine,
                                   FunctionGenContext& c, ClosureProps* outClosure) {
    // feature-14 P2（§3.5 隐式 future）——**消费点收口**。
    //
    // 为什么收口在 genExpr 入口而不是散落各生成分支：future 变量「被当值消费」
    // 的形态极多（实参传递、str()、字段访问基址、二元运算、索引、返回……），
    // 逐分支插 co_await 必漏（Phase 0 §5.1 实测 ExprCall 的 prefix 被 8 个分支
    // 复用；ExprMethodCall 另有一套）。在总调度处统一处理 = 「消费即兑现」。
    //
    // ⚠️ 唯一例外：作为赋值/管道/条件/错误传播的**左值或惰性承载者**时不得兑现——
    //    那是「转运 future」而不是「消费 future」，见下方 skipAsNonValue 判定。
    // ⚠️ 只在协程上下文兑现（isCoroutine）：非协程上下文根本没有 co_await 可用，
    //    且 future 变量只在协程函数体内生成（sync 块体 isCoroutine=true）。
    // ⚠️ 还原：本函数返回后 ctx().insideSyncBlock 不变（消费点不改变域归属）。
    if (isCoroutine) {
        if (auto* id = dynamic_cast<const Identifier*>(&expr)) {
            std::string src = C.stmts->resolveFutureVar(meta::AuraNames::safeName(id->name), c);
            if (!src.empty()) {
                // 兑现：先把 co_await 提到**当前语句外层**（hoist），再在表达式位置
                // 返回这个临时变量的裸名。
                //
                // ⚠️ 为什么必须 hoist（实测 p3 报错，这是本改造最关键的一处）：
                //    调用点大量被包进 `[&]() -> auto { ... }()` IIFE（genGcRootedArgs
                //    的实参保护路径）。IIFE 的返回类型是 **deduced return type**，
                //    C++ 标准明令禁止在「返回类型推导」的函数体内出现 co_await
                //    （g++: "co_await cannot be used in a function with a deduced
                //    return type"）。消费点直接返回 "co_await a" 会落进那个 IIFE。
                //    → 用项目既有的 hoist 机制（genGcRootedArgs 的 outer 前缀同款，
                //      CodeGen.h 的 C.out.hoistPrefixPending_ / flushHoistPrefix）把
                //      `auto _awN = (co_await t);` 提升为语句，表达式位置只留变量名。
                //
                // ⚠️ 命名解析走 resolveFutureVar（源头变量名）而非原始名——别名形态
                //    `let t2 = t` 里 t2 只是拷贝名，承载 task 的是 t。
                // ⚠️ task<T> 是**值**（非 GC 指针）→ 不加 .get()。
                C.stmts->clearFutureVar(meta::AuraNames::safeName(id->name), c);
                // 批 F（bug-203）：消费即注销块尾驱动（源头名）——否则「使用点 catch 住、
                //   块尾再 co_await」会把同一次失败再抛一次，且第二次绕过使用点 try。
                C.stmts->unregisterFutureForDrive(src);
                std::string avName = "_aw" + std::to_string(C.fn.awaitHoistCounter_++) + "_"
                                   + meta::AuraNames::safeName(src);
                C.out.hoistPrefixPending_ += "auto " + avName + " = (co_await "
                                     + meta::AuraNames::safeName(src) + ");\n";
                return avName;
            }
        }
    }
    if (auto* e = dynamic_cast<const IntLiteral*>(&expr))
        return genIntLiteral(*e);
    if (auto* e = dynamic_cast<const FloatLiteral*>(&expr))
        return genFloatLiteral(*e);
    if (auto* e = dynamic_cast<const StringLiteral*>(&expr))
        return genStringLiteral(*e);
    if (auto* e = dynamic_cast<const BoolLiteral*>(&expr))
        return genBoolLiteral(*e);
    if (dynamic_cast<const NoneLiteral*>(&expr))
        return genNoneLiteral();
    if (auto* e = dynamic_cast<const Identifier*>(&expr))
        return genIdentifier(*e, c);
    if (auto* e = dynamic_cast<const ListExpr*>(&expr))
        return genListExpr(*e, isCoroutine, c);
    if (auto* e = dynamic_cast<const RecordExpr*>(&expr))
        return genRecordExpr(*e, isCoroutine, c);
    if (auto* e = dynamic_cast<const BinaryExpr*>(&expr))
        return genBinaryExpr(*e, isCoroutine, c);
    if (auto* e = dynamic_cast<const UnaryExpr*>(&expr))
        return genUnaryExpr(*e, isCoroutine, c);
    if (auto* e = dynamic_cast<const CallExpr*>(&expr))
        return genCallExpr(*e, isCoroutine, c);
    if (auto* e = dynamic_cast<const MethodCallExpr*>(&expr))
        return genMethodCall(*e, isCoroutine, c);
    if (auto* e = dynamic_cast<const MemberAccessExpr*>(&expr))
        return genMemberAccess(*e, c);
    if (auto* e = dynamic_cast<const IndexExpr*>(&expr))
        return genIndexExpr(*e, isCoroutine, c);
    if (auto* e = dynamic_cast<const AssignExpr*>(&expr))
        return genAssignExpr(*e, isCoroutine, c);
    if (auto* e = dynamic_cast<const ErrorPropagationExpr*>(&expr))
        return genErrorPropagation(*e, isCoroutine, c);
    if (auto* e = dynamic_cast<const PipeExpr*>(&expr))
        return genPipeExpr(*e, isCoroutine);
    if (auto* e = dynamic_cast<const ConditionalExpr*>(&expr))
        return genConditionalExpr(*e, isCoroutine, c);
    if (auto* e = dynamic_cast<const FunExpr*>(&expr)) {
        ClosureExprResult r = genFunExpr(*e, isCoroutine, c);
        if (outClosure) *outClosure = r.props;
        return r.code;
    }
    if (dynamic_cast<const QuoteExpr*>(&expr) ||
        dynamic_cast<const MetaConstructExpr*>(&expr) ||
        dynamic_cast<const EvalExpr*>(&expr) ||
        dynamic_cast<const EvalBlockExpr*>(&expr) ||
        dynamic_cast<const MetaValueRefExpr*>(&expr) ||
        dynamic_cast<const MetaCallExpr*>(&expr) ||
        dynamic_cast<const MetaMemberExpr*>(&expr))
        { C.error(expr, "compile-time expression reached code generation (internal error)"); return "/*error*/"; }
    return "/* ??? */";
}

// ============================================================
// 字面量
// ============================================================

std::string CgExprEmitter::genIntLiteral(const IntLiteral& e) {
    return std::to_string(e.value);
}

std::string CgExprEmitter::genFloatLiteral(const FloatLiteral& e) {
    // 批 F（F3 / bug-214）：最短可往返表示（见 formatDoubleShortest）
    return formatDoubleShortest(e.value);
}

std::string CgExprEmitter::genStringLiteral(const StringLiteral& e) {
    return "aura_rt::intern_string(\"" + meta::AuraNames::escapeStringLiteral(e.value) + "\")";
}

std::string CgExprEmitter::genBoolLiteral(const BoolLiteral& e) {
    return e.value ? "true" : "false";
}

std::string CgExprEmitter::genNoneLiteral() {
    return "aura_rt::None";
}

// feature-12 批次 3（5.1）：receiver 映射的【值/指针】形态判定。
// 接口默认方法 receiver 是栈上视图【值】（DeclGen.cpp 生成 ViewRoot 包裹 + 句柄
// `_self_root`），`_self_root.get()` 产出的是视图值拷贝 —— 成员访问必须用 `.`；
// record 等方法 receiver 是 GC 指针，入口句柄 `.get()` 产出指针 —— 用 `->`。
// genIdentifier 的 receiver 分支只负责产出取值表达式，成员访问运算符由调用方
// （genMethodCall / genFieldAccess）按本判定选择。
bool CgExprEmitter::receiverMapsToViewValue(const FunctionGenContext& c) const {
    if (!C.syms.currentClosureThisHandle_.empty()) return false;   // 闭包句柄 → 指针形态
    if (c.receiverName.empty()) return false;
    return C.typeSys->isIfaceViewTypeName(c.receiverCppType);
}

std::string CgExprEmitter::genIdentifier(const Identifier& e, FunctionGenContext& c) {
    // 方法/构造函数体内的接收者名（如 self, p）映射为 C++ 的 this
    if (!c.receiverName.empty() && e.name == c.receiverName) {
        // feature-06（阶段 B）：CallableObj 闭包体内 receiver 映射——先查捕获槽
        // 映射（cap_recv 槽承载句柄，取槽值即最新地址），再落入旧句柄机制。
        if (!C.syms.currentClosureCaptures_.empty()) {
            auto ccit = C.syms.currentClosureCaptures_.find(meta::AuraNames::safeName(e.name));
            if (ccit != C.syms.currentClosureCaptures_.end()) return ccit->second;
        }
        // bug-24：闭包体引用 receiver → 经闭包句柄 "_this_root.get()" 解引用
        //（#56 统一后协程/非协程闭包均句柄捕获，此分支恒先于方法体分支）
        if (!C.syms.currentClosureThisHandle_.empty())
            return C.syms.currentClosureThisHandle_ + ".get()";
        // #56：方法体直引 self → 入口句柄 "_this.get()"（GC 后取最新地址）。
        // feature-12 批次 3（5.1）：接口默认方法现也设 ctx().methodThisHandle
        //（"_self_root"），取值为视图值（视图恒定 {fnPtr, self}；self 由 ViewRoot
        // 内部 GcRootHandle 保活/重定位）。
        if (!c.methodThisHandle.empty()) {
            // feature-15 S9-C2（形态统一）：`_this` 已改为 FrameSlot 薄句柄 ⇒ 一律 `.get()`
            //   （`_self_root` 是接口默认方法的 ViewRoot，本就走 `.get()`）。
            return c.methodThisHandle + ".get()";
        }
        return "this";
    }

    std::string name = meta::AuraNames::safeName(e.name);
    // bug-184：C++ 侧名字（从当前块层向外解析声明点的分配结果）。
    //   无外层同名时恒等于 `name` ⇒ 产物逐字不变；只有内层遮蔽才得到 `<名>_1`。
    //   ⚠️ `name`（Aura 原名）仍用于 **闭包捕获槽查找**（该映射按 `auraKey` 登记，
    //      见 ExprClosureCallableObj.cpp:258 / ExprClosureOldPath.cpp:305），
    //      以及定义域相关的辅助查询；C++ 文本与按 C++ 名索引的**类型表**用 cppName。
    const std::string cppName = C.nameScopes->resolveCgName(e.name);

    // feature-06（阶段 B）：CallableObj 闭包体内捕获名映射——body 内经
    // C.syms.currentClosureCaptures_ 将捕获变量引用改为槽位访问（"__c->cap_x"）。
    // 在 receiver/句柄映射之后、gcRoot/ViewRoot 之前判定：新路径闭包体内捕获
    // 变量一律由槽承载（槽即 GC 追踪对象，无需再经 .get() 解引用）。
    if (!C.syms.currentClosureCaptures_.empty()) {
        auto ccit = C.syms.currentClosureCaptures_.find(name);
        if (ccit != C.syms.currentClosureCaptures_.end()) return ccit->second;
    }

    // 已注册为 GC 根（类型表命中）的变量 → 生成 .get() 解引用
    // feature-15 S9-C3：判据统一到 `C.syms.gcRootTypes_`（原独立名字集已删，登记范围逐点一致）
    if (C.syms.gcRootTypes_.count(cppName) > 0) {
        return cppName + ".get()";
    }

    // ViewRoot 包裹的视图变量（接口视图/迭代器视图）→ .get() 重建视图
    // （GC compact 后 self 由 ViewRoot 内 GcRootHandle 更新为新地址）
    if (C.syms.viewRootVarNames_.contains(cppName)) {
        return cppName + ".get()";
    }

    // ---- bug-147 遗留（函数值取值）：非别名 import 的函数名作为**值**被取用 ----
    //   bug-147 首版只在 `genCallExpr` 的 callee 位置做了归属判定（ExprCall.cpp），
    //   而 `let f = double` / `let g: fun(int)->int = double` 是**取值表达式** ⇒ 走这里
    //   ⇒ 原先生成裸 `double_`（g++ `'double_' was not declared`）。
    //   ⚠️ 判据必须**二重**（否则会误伤同名的普通局部变量）：
    //     ① 该标识符的静态类型是**函数类型** —— `let double = 1` 是 PrimSemType，不命中；
    //     ② `importedSymbolNs` 认定它属于某个**非别名** import —— 本模块声明、别名 import
    //        （`lib.double` 走既有 `::`）、本模块 let 绑定的可调用值都已在那里排除。
    if (e.inferredType && dynamic_cast<const FuncSemType*>(e.inferredType)) {
        if (std::string impNs = C.env->bareSymbolNs(e.name); !impNs.empty())
            return impNs + "::" + cppName;
    }

    return cppName;
}

std::string CgExprEmitter::receiverThisSourceExpr(const FunctionGenContext& c) const {
    // 闭包体/spawn 体上下文：裸 this 不可见（lambda 只 init-capture 句柄），
    // 取外层闭包/物化句柄的最新地址作为内层句柄的源值
    if (!C.syms.currentClosureThisHandle_.empty())
        return C.syms.currentClosureThisHandle_ + ".get()";
    // 方法体直引：裸 this 可能已因方法体内前置 GC compact 悬垂（#56 主修复动机），
    // 取方法入口句柄（GC 会更新其内部值）为源——顺带消除「spawn/闭包定义前已 GC」
    // 的捕获悬垂隐患
    if (!c.methodThisHandle.empty()) {
        // feature-15 S9-C2（形态统一）：同 genIdentifier —— `_this` 已是 FrameSlot，一律 `.get()`
        return c.methodThisHandle + ".get()";
    }
    // 无句柄上下文（接口默认方法 / 视图 this）：C++ 成员函数内 this 直接可见
    return "this";
}

// ============================================================
// 列表 & 记录
// ============================================================

std::string CgExprEmitter::genListExpr(const ListExpr& e, bool isCoroutine, FunctionGenContext& c) {
    // ============================================================
    // bug-183（批 6）：**字面量被推断为「元素是动态 Any 的列表」** ⇒ 目标 C++ 类型
    //   就是 `aura_rt::Array<aura_rt::reflect::Any>*`，而本函数的通用路径
    //   （`Array<T>::make(n)` + `append(元素原样)`）**不装箱** ⇒
    //   g++ `cannot convert 'int' to 'aura_rt::reflect::Any'`。
    //   命中范围（原先一个都没接）：**返回位**（`fun f() -> [Any] { return [21] }`）、
    //   **record 字段位**（`{ xs = [21] }`）、**嵌套内层**（`[[21]]` 的内层）、
    //   **`Optional<[Any]>` 的值**（`some([21])`）—— 这些位置的元素类型都由上下文
    //   写死为 `[Any]`，**没有 A1 可依赖**，必然需要装箱却无人做。
    //   ⚠️ **不命中** `let a: [Any] = [21]`：A1 声明点特化把 `[21]` 的 inferredType
    //      推成 `[int]` ⇒ 仍走通用路径（零成本契约，#9 的「通过」是对的，不许改）。
    //   ⚠️ 实参位的 4 个调用点已在 ExprCall/ExprMethodCall 里**直接**调
    //      genAnyElemListExpr，根本进不到本函数 ⇒ 不受影响。
    //   装箱单元复用 `genAnyElemListExpr`（逐元素 genAnyBoxing + 帧槽根化），
    //   **不另造装箱发射**（与 bug-181 / bug-174 同一套单元）。
    // ============================================================
    if (e.inferredType) {
        if (const auto* lt = dynamic_cast<const ListSemType*>(e.inferredType)) {
            if (const auto* anyElem = dynamic_cast<const AnySemType*>(lt->elementType.get());
                anyElem && !anyElem->inner) {
                if (std::string boxedList = genAnyElemListExpr(e, isCoroutine, c);
                    !boxedList.empty())
                    return boxedList;
            }
        }
    }

    // #13：识别 Optional 元素列表（折叠 union `T|None` → OptionalSemType / 显式
    // `Optional<T>` 注解 → GenericSemType{name=="Optional"}）。元素 C++ 名经
    // optionalElemCppName 提取（record 元素统一补 *），列表元素类型为
    // aura_rt::Optional<elemCpp>*；listElemCpp 为空 = 非 Optional 元素（维持原逻辑）。
    std::string listElemCpp;
    if (e.inferredType) {
        if (auto* lt = dynamic_cast<const ListSemType*>(e.inferredType)) {
            if (lt->elementType) {
                const SemType* et = lt->elementType.get();
                bool isOpt = dynamic_cast<const OptionalSemType*>(et)
                    || (dynamic_cast<const GenericSemType*>(et)
                        && dynamic_cast<const GenericSemType*>(et)->name == "Optional");
                if (isOpt) listElemCpp = C.typeSys->optionalElemCppName(et, c);
            }
        }
    }

    // #7：接口视图元素列表（[Stringer]/[Comparable<Point>]/[Iterator<int>]）——
    // 元素是值视图 { 方法Fn..., GcObject* self }（非 GC 指针）：① 元素为 record 时
    // 需 record→view 转换（genRecordToViewIIFE），否则 Array<Stringer>::append 直传
    // record 指针类型不匹配；② append 的是视图值，不能 GcRootHandle（视图非指针）。
    // runtime 侧 ArrayChunk<Stringer>::desc() 已注册 self 子偏移（#7 方案 A）支撑 GC 追踪。
    bool elemIsIfaceView = false;
    std::string elemViewCpp;
    if (listElemCpp.empty() && e.inferredType) {
        if (auto* lt = dynamic_cast<const ListSemType*>(e.inferredType)) {
            if (lt->elementType) {
                if (std::string etCpp = C.typeSys->mapSemType(*lt->elementType); C.typeSys->isIfaceViewTypeName(etCpp)) {
                    elemIsIfaceView = true;
                    elemViewCpp = etCpp;
                }
            }
        }
    }

    if (e.elements.empty()) {
        // 优先用 inferredType 推断空列表元素类型
        if (e.inferredType) {
            if (auto* listTy = dynamic_cast<const ListSemType*>(e.inferredType); listTy && listTy->elementType) {
                // #13：Optional 元素列表 → aura_rt::Optional<elemCpp>*（optionalElemCppName
                // 已补 record 元素 *，顺带修 B/L 显式 Optional 元素缺 *）
                std::string semElem = !listElemCpp.empty()
                    ? "aura_rt::Optional<" + listElemCpp + ">*"
                    : C.typeSys->mapSemType(*listTy->elementType);
                if (semElem.find("GcObject") == std::string::npos
                    && semElem != "auto"
                    && semElem.find("auto") == std::string::npos)   // G4：拦截 std::function<auto(...)>
                    return "aura_rt::Array<" + semElem + ">::make(0)";
            }
        }
        // bug-03/bug-04：return 语句上下文的空列表兜底——用当前函数/闭包的 C++ 返回类型
        // 提取列表元素类型（ctx().ret.cppType 形如 "aura_rt::Array<X>*" → X），生成
        // aura_rt::Array<X>::make(0)。修复泛型方法体 `return []` 被 ctx().tParams[0]
        // 兜底生成 Array<T>::make(0)（与返回类型 Array<Transform<T>>* 不匹配）的坏 C++。
        // 仅 return 上下文生效（C.fn.inReturnValueCtx_，genReturnStmt RAII 置位）：非 return 场景
        // （无标注 let/实参/字段初始化）不得用返回类型替换现状 ctx().tParams 兜底，
        // 否则破坏 A==U 取巧通过的现状用例（repro_aeqU 守回归）。X 非空且不含 "auto" 才用
        // （auto 返回/协程 task 兜底/多态闭包签名被守卫拒绝，回退 ctx().tParams[0]）。
        // 提取 = 首 '<' 后 / 末 '>' 前（仿 StmtLet.cpp 空列表修复，任意嵌套深度成立）。
        if (C.fn.inReturnValueCtx_ && c.ret.cppType.find("aura_rt::Array<") == 0) {
            const std::string& retCpp = c.ret.cppType;
            size_t rs = retCpp.find('<');
            if (size_t re = retCpp.rfind('>'); rs != std::string::npos && re != std::string::npos && re > rs) {
                if (std::string retElem = retCpp.substr(rs + 1, re - rs - 1); !retElem.empty()
                    && retElem != "auto"
                    && retElem.find("auto") == std::string::npos)
                    return "aura_rt::Array<" + retElem + ">::make(0)";
            }
        }
        // 泛型上下文中的空列表：用第一个模板参数
        if (!c.tParams.empty()) {
            return "aura_rt::Array<" + c.tParams[0] + ">::make(0)";
        }
        return "/* empty list - element type unknown */ nullptr";
    }

    // feature-21 P8（A3）：`[Any]` 的元素位是联合（inner = int | string）⇒ 元素按变体装箱
    // 批 C（C1，2026-12-14）：**目标元素类型本身就是 union**（`let xs: [int | string] = [...]`）
    //   同款根因：列表字面量按元素自身类型特化、忽略声明标注的 union ⇒
    //   `Array<aura_rt::Variant<int, GcString*>*>::append(int)` 坏 C++
    //   （`invalid conversion from 'int' to 'Variant<...>*'`）。判据扩为：
    //   List 元素 = `AnySemType(inner = Union)`（A3 原有）**或** `UnionSemType`。
    //   ⚠️ 接口视图元素另走上方的 `elemIsIfaceView` 分支（BUG-2 属上游，不并入本判据）。
    const UnionSemType* anyElemUnion = nullptr;
    if (e.inferredType) {
        if (auto* lt0 = dynamic_cast<const ListSemType*>(e.inferredType)) {
            if (auto* ae = dynamic_cast<const AnySemType*>(lt0->elementType.get()))
                anyElemUnion = dynamic_cast<const UnionSemType*>(ae->inner.get());
            else if (auto* ue = dynamic_cast<const UnionSemType*>(lt0->elementType.get()))
                anyElemUnion = ue;
        }
    }
    // 元素**实际表达式**是否为堆值（Any 元素位：装箱成功才是指针，回退为裸值则不根化）
    std::vector<int> elemNeedsRoot;   // 0=原判定；1=强制根；-1=强制不根

    // 生成所有元素表达式
    std::vector<std::string> elemExprs;
    // feature-06（阶段 C）：元素类型为裸 Callable（CallableSemType → Array<CallableErased*>）
    // → 元素逐一包装为 CallableErased 值（函数形态 → genErasedWrap；值拷贝透传）
    bool elemIsCallableErased = false;
    if (e.inferredType) {
        if (auto* lt0 = dynamic_cast<const ListSemType*>(e.inferredType))
            if (lt0->elementType)
                elemIsCallableErased =
                    dynamic_cast<const CallableSemType*>(lt0->elementType.get()) != nullptr;
    }
    for (auto& elem : e.elements) {
        // #13：Optional 元素列表——元素值经 genOptionalTargetInit 按目标元素 C++ 类型
        // 装箱：some(arg)/none()/已 Optional 值（Optional 变量、返回 Optional 的调用）直通，
        // 裸值（record 字面量等）make_optional<elemCpp> 装箱；非 Optional 元素保持 genExpr。
        // #7：接口视图元素且值为 record → record→view 转换（否则 Array<视图>::append
        // 直传 record 指针类型不匹配）；元素已是视图值（range 产 Iterator 等）直用。
        if (elem) {
            if (elemIsCallableErased) {
                elemExprs.push_back(genErasedInitValue(*elem, nullptr, c));
            } else if (!listElemCpp.empty()) {
                elemExprs.push_back(C.typeSys->genOptionalTargetInit(*elem, listElemCpp, isCoroutine, c));
            } else if (elemIsIfaceView
                       && dynamic_cast<const RecordSemType*>(elem->inferredType)
                       && !dynamic_cast<const RecordSemType*>(elem->inferredType)->canonicalName.empty()) {
                auto* rt = dynamic_cast<const RecordSemType*>(elem->inferredType);
                elemExprs.push_back(C.typeSys->genRecordToViewIIFE(genExpr(*elem, isCoroutine, c),
                                                        rt->canonicalName, elemViewCpp));
            } else if (anyElemUnion) {
                // feature-21 P8（A3）：元素值 → 联合变体（make_variant<I>，Variant 派生 GcObject）
                std::string boxed = C.typeSys->genUnionBoxing(*anyElemUnion, *elem, isCoroutine, c);
                elemNeedsRoot.push_back(boxed.empty() ? -1 : 1);   // 1=强制根；-1=强制不根
                elemExprs.push_back(boxed.empty() ? genExpr(*elem, isCoroutine, c) : boxed);
            } else {
                elemExprs.push_back(genExpr(*elem, isCoroutine, c));
            }
        } else {
            elemExprs.emplace_back("???");
        }
        if (elemNeedsRoot.size() < elemExprs.size()) elemNeedsRoot.push_back(0);   // 0 = 原判定
    }

    // #55/#29：递归计算列表元素 C++ 类型串（未绑定泛型 → 裸名，模板上下文合法），
    // 供嵌套泛型列表（[[T]]）的元素类型推导使用
    std::function<std::string(const SemType*)> listElemCppOf;
    listElemCppOf = [&](const SemType* t) -> std::string {
        // A1（clang-analyzer-core.NonNullParamChecker，:574 `mapSemType(*t)`）：下方解引用 t。
        // 空可达性：**理论可达**。入参只来自 `elementType.get()`（:571 递归、:602 外层），
        //   而类型系统承认「列表元素类型未知」这一状态——SemType.cpp:183 ListSemType::clone()
        //   在源 elementType 为空时**保留 nullptr**，ListSemType::toString() 也用
        //   `elementType ? ... : "?"` 兜底。故不假设 t 非空（Sema 错误恢复路径本就容忍它）。
        // fallback 语义：与同函数下方 `std::string elemType = "int32_t";  // 默认 int`
        //   的既有退化口径一致——元素类型未知 ⇒ 按 int 处理，产出 Array<int32_t>*
        //   （可编译的降级产物，与「从第一个元素推断失败」同一退路），不崩、不 UB。
        //   正常路径（elementType 非空）逐字不变 ⇒ 产物零变化。
        if (!t) return "int32_t";
        if (auto* ls = dynamic_cast<const ListSemType*>(t))
            return "aura_rt::Array<" + listElemCppOf(ls->elementType.get()) + ">*";
        if (auto* g = dynamic_cast<const GenericSemType*>(t))
            return g->name;
        return C.typeSys->mapSemType(*t);
    };

    // 从第一个元素推断列表元素类型
    std::string elemType = "int32_t";  // 默认 int

    // 优先用 SemAnalyzer 推断的类型
    if (e.inferredType) {
        if (auto* listTy = dynamic_cast<const ListSemType*>(e.inferredType); listTy && listTy->elementType) {
            // #13：Optional 元素列表 → aura_rt::Optional<elemCpp>*（optionalElemCppName
            // 已补 record 元素 *，顺带修 B/L 显式 Optional 元素缺 *）；非 Optional 走 mapSemType
            std::string semElemType = !listElemCpp.empty()
                ? "aura_rt::Optional<" + listElemCpp + ">*"
                : C.typeSys->mapSemType(*listTy->elementType);
            // #55/#29：元素为未绑定泛型（T）或嵌套泛型列表（[[T]]）→ mapSemType 产
            // "auto"/"Array<auto>*" 不可用。改用泛型名（模板上下文合法）：IIFE 返回
            // Array<T>*，append(T 值)，T=string 实例化即 Array<GcString*>*（不再默认
            // int32_t 兜底坏 C++）；与 #29 元素 if constexpr 保护兼容。
            // 审查后修正（问题 B）：嵌套 [[T]] 时 mapSemType 产 "Array<auto>*"
            // （含 auto 但不等于 "auto"）→ 精确匹配漏判 → IIFE 返回 Array<int32_t>*
            // 坏 C++。改为包含判定；内部回退逻辑不变。G4 拦截（下方 find("auto")
            // 报错分支）仍会拦截残留 "Array<auto>*"。
            if (semElemType.find("auto") != std::string::npos) {
                if (auto* g = dynamic_cast<const GenericSemType*>(listTy->elementType.get())) {
                    if (g->name != "Iterator") semElemType = g->name;
                } else if (auto* ls2 = dynamic_cast<const ListSemType*>(listTy->elementType.get())) {
                    if (listContainsUnboundGeneric(ls2))
                        semElemType = "aura_rt::Array<"
                            + listElemCppOf(ls2->elementType.get()) + ">*";
                }
            }
            // 无效时回退到第一个元素的 inferredType（现状保留）
            if (semElemType == "auto" && !e.elements.empty() && e.elements[0]) {
                if (auto* rs = dynamic_cast<const RecordSemType*>(e.elements[0]->inferredType)) {
                    if (!rs->canonicalName.empty())
                        semElemType = rs->canonicalName + "*";
                }
            }
            if (semElemType.find("GcObject") == std::string::npos
                && semElemType.find("/*") == std::string::npos
                && semElemType != "auto"
                && semElemType.find("auto") == std::string::npos) {   // G4：拦截 std::function<auto(...)>
                elemType = semElemType;
            } else if (!e.elements.empty() && e.elements[0]
                       && dynamic_cast<const RecordExpr*>(e.elements[0].get())) {
                // A3：record 元素类型不可知（Sema 未解析出 record 类型名，即列表元素
                // 是匿名 record 且无匹配声明）→ 报干净错误而非静默退化为 int32_t/GcObject
                // （否则在 C++ 侧产生 Array<int32_t> 与 record 构造之间的模板类型错误）
                C.error(e, "cannot infer element type of list literal; add an explicit type annotation (e.g. let e: [Point] = [...])");
            }
        }
    }

    // 文本启发式（SemType 未得到有意义类型时）
    if (elemType == "int32_t") {
        const auto& first = elemExprs[0];

        // 检测 FunExpr（闭包）→ 转为 CallableObj 元素类型（feature-06：闭包值 =
        // GC 堆 CallableObj 指针）
        if (e.elements[0] && dynamic_cast<const FunExpr*>(e.elements[0].get())) {
            auto* fe = dynamic_cast<const FunExpr*>(e.elements[0].get());
            std::string retType = fe->returnType ? C.typeSys->mapType(*fe->returnType) : "void";
            std::string params;
            for (size_t j = 0; j < fe->params.size(); ++j) {
                if (j > 0) params += ", ";
                params += fe->params[j].type ? C.typeSys->mapType(*fe->params[j].type) : "auto";
            }
            elemType = "aura_rt::CallableObj<" + retType + (params.empty() ? "" : ", " + params) + ">*";
        }
        // 检测 RecordExpr → 用对应的注册堆类型名
        else if (auto* rec = dynamic_cast<const RecordExpr*>(e.elements[0].get())) {
            if (!rec->fields.empty()) {
                std::string firstFieldType = rec->fields[0].value
                    ? genExpr(*rec->fields[0].value, false, c) : "";
                if (firstFieldType.find("aura_rt::make_string") != std::string::npos)
                    elemType = "aura_rt::GcString*";
                else if (firstFieldType == "true" || firstFieldType == "false")
                    elemType = "bool";
            }
        } else if (first.find("aura_rt::make_string") != std::string::npos
            || first.find("aura_rt::concat") != std::string::npos)
            elemType = "aura_rt::GcString*";
        else if (first == "aura_rt::None")
            elemType = "aura_rt::NoneType";
        else if (first == "true" || first == "false")
            elemType = "bool";
        else if (first.find('.') != std::string::npos
                 && first.find("aura_rt::") == std::string::npos)
            elemType = "double";
    }

    // 生成唯一的列表临时变量名
    int idx = C.fn.listCounter_++;
    std::string var = "_list_" + std::to_string(idx);

    // IIFE：将多行语句包装为单个表达式
    std::ostringstream oss;
    oss << "[&]() -> aura_rt::Array<" << elemType << ">* {\n";
    // S7-B0：IIFE 体不经 genBlock ⇒ 无块级 Scope，显式注入（旧轨返回空串 ⇒ 产物逐字不变）
    oss << iifeScopeGuardStmt("    ");
    oss << "    auto* _raw = aura_rt::Array<" << elemType
        << ">::make(" << e.elements.size() << ");\n";
    // feature-15 S7-B4（G2 点 #9）：列表本体的根化改走帧槽。
    //   IIFE 自带 `RootFrame::Scope`（同函数上方注入）⇒ 退出即清槽；产物是**直线代码**
    //   （元素循环是生成期展开，运行期只执行一次）⇒ 槽位不会随元素数在运行期累积。
    //   旧轨 g2=false ⇒ 原句柄声明逐字保留，消费点 `listHandle` 仍解析成 `${var}.get()`。
    const bool g2 = true;   // S9-C7: 旧轨已删，G2 恒生效
    const std::string listHandle = g2 ? std::string("_raw") : (var + ".get()");
    if (g2)
        oss << "    _rf_" << C.fn.currentFrameId_ << ".add((aura_rt::GcObject**)&_raw);\n";
    else
        oss << "    aura_rt::GcRootHandle<decltype(_raw)> " << var << "(_raw, aura_rt::GcRootScope::ThreadLocal);\n";
    // 每个元素：预求值并用 GcRootHandle 保护（防止 append 内部 alloc 触发 GC 回收临时值）
    // append 内部 ArrayChunk::make 会触发 GC，未保护的临时 GcString* 会被 mark-sweep 回收
    for (size_t i = 0; i < elemExprs.size(); ++i) {
        // #13：Optional 元素列表的元素均为堆指针（aura_rt::Optional<elemCpp>*，含
        // make_optional 装箱结果 / some/none 直通值）→ 一律 GcRootHandle 保护，
        // 防 append 内部 alloc 触发 GC 回收未保护临时值
        // #7：接口视图元素是值类型（含 GcObject* self，非指针）→ 跳过 GcRootHandle
        //（GcRootHandle<视图> 模板参数不成立会编译失败）；self 由 ArrayChunk desc
        // 子偏移（mark+compact）与保守栈扫描保护
        bool isHeap = e.elements[i] && (!listElemCpp.empty()
            || anyElemUnion != nullptr
            || (!elemIsIfaceView && isHeapSemType(e.elements[i]->inferredType, &c.tParams)));
        if (i < elemNeedsRoot.size()) {
            if (elemNeedsRoot[i] == 1) isHeap = true;
            else if (elemNeedsRoot[i] == -1) isHeap = false;
        }
        // #29：元素为未绑定泛型（isHeap 判 true 但类型是裸 T）→ if constexpr 延迟判定：
        // T=值类型 → is_convertible false → 不包装（消除 GcRootHandle<int> 假根）；
        // T=堆（record/GcString*/Optional*/Variant* 继承 GcObject）→ 仍保护（不漏保护）。
        bool deferred = isHeap && e.elements[i]
            && isDeferredGcRoot(e.elements[i]->inferredType, &c.tParams);
        std::string vi = "_e" + std::to_string(idx) + "_" + std::to_string(i);
        oss << "    auto " << vi << " = (" << elemExprs[i] << ");\n";
        if (isHeap && !deferred) {
            // feature-15 S7-B4（G2 点 #10）：元素值的根化改走帧槽（IIFE 自带 Scope；
            //   生成期展开 ⇒ 直线代码，运行期每元素只 add 一次）。旧轨逐字保留句柄。
            const std::string eh = "_eh" + std::to_string(idx) + "_" + std::to_string(i);
            (void)eh;   // S9-C7: 旧轨分支已删，名字保留以维持既有编号
            oss << "    _rf_" << C.fn.currentFrameId_ << ".add((aura_rt::GcObject**)&" << vi << ");\n";
            oss << "    " << listHandle << "->append(" << vi << ");\n";
        } else if (deferred) {
            std::string hi = "_eh" + std::to_string(idx) + "_" + std::to_string(i);
            (void)hi;   // S9-C7: 旧轨分支已删
            oss << "    if constexpr (std::is_convertible_v<decltype(" << vi << "), aura_rt::GcObject*>) {\n";
            // feature-15 S7-B4（G2 点 #11）：保护分支内的根化改走帧槽；`else` 分支不登记
            //   （与旧轨一致，消除 GcRootHandle<int> 假根）。S9-C7：旧轨分支已删除。
            oss << "        _rf_" << C.fn.currentFrameId_ << ".add((aura_rt::GcObject**)&" << vi << ");\n";
            oss << "        " << listHandle << "->append(" << vi << ");\n";
            oss << "    } else {\n";
            oss << "        " << listHandle << "->append(" << vi << ");\n";
            oss << "    }\n";
        } else {
            oss << "    " << listHandle << "->append(" << vi << ");\n";
        }
    }
    oss << "    return " << listHandle << ";\n";
    oss << "  }()";
    return oss.str();
}

std::string CgExprEmitter::genRecordExpr(const RecordExpr& e, bool isCoroutine, FunctionGenContext& c) {
    // 堆记录类型：用 gc_alloc + IIFE 生成完整堆对象（替代 designated initializer）
    auto getCanonical = [&]() -> std::string {
        if (auto* rs = dynamic_cast<const RecordSemType*>(e.inferredType)) {
            if (!rs->canonicalName.empty()) return rs->canonicalName;
        }
        if (auto* gs = dynamic_cast<const GenericSemType*>(e.inferredType)) {
            if (!gs->resolvedName.empty()) {
                // #2：显式 Optional<X> 上下文（GenericSemType{name=="Optional"}）下
                // 的 record 字面量：propagateCanonicalName 的 GenericSemType 分支把
                // inferredType 物化为 Optional 包裹，需从 resolvedName 提取元素
                // C++ 名作为记录类型（如 "aura_rt::Optional<Point>" → "Point"）
                if (gs->name == "Optional") {
                    const size_t lt = gs->resolvedName.find('<');
                    if (const size_t rt = gs->resolvedName.rfind('>'); lt != std::string::npos && rt != std::string::npos && rt > lt) {
                        std::string elem = gs->resolvedName.substr(lt + 1, rt - lt - 1);
                        if (elem.size() > 1 && elem.back() == '*') elem.pop_back();
                        return elem;
                    }
                }
                return gs->resolvedName;
            }
        }
        return "";
    };
    // ============================================================
    // bug-167（2026-12-13，外审 BUG-I）：聚合字面量内联构造**导入类型**时发射裸名。
    //
    // 现象：`type Box = { p: Pt }` + `let b: Box = { p = { x = 3 } }`（Pt 来自 import）
    //   ⇒ 内层 record 字面量的 IIFE 发 `([&]() -> Pt* { … gc_alloc<Pt>(&Pt::_desc) … })`
    //   ⇒ g++ `'Pt' does not name a type`。
    // 对照（同一文件、同样导入类型，却是对的）：局部变量声明走 `recordCppName` ⇒
    //   `aura_mod_ct_lib::Pt* p_raw = gc_alloc<aura_mod_ct_lib::Pt>(…)`（bug-158 修过）。
    // 修法：本函数的类型名同样过 `recordCppName`（**单源**，不另写未限定路径）。
    //   `recordCppName` 对「canonicalName 已含 `::`」（别名 import 的 `lib::Pt`）原样返回，
    //   对本模块 record（`C.types.registeredTypes_` 命中）也原样返回 ⇒ 既有产物逐字节不变。
    // ============================================================
    if (std::string recType = C.env->recordClassName(getCanonical()); !recType.empty()) {
        int idx = C.fn.recordAllocCounter_++;
        std::string var = "_rec_" + std::to_string(idx);
        std::ostringstream oss;
        oss << "[&]() -> " << recType << "* {\n";
        // S7-B0：record 字面量 IIFE 的清理守卫（旧轨返回空串 ⇒ 产物逐字不变）
        oss << iifeScopeGuardStmt("    ");
        oss << "    auto* _raw = aura_rt::gc_alloc<" << recType
            << ">(&" << recType << "::_desc);\n";
        // feature-15 S7-B4（G2 点 #12）：record 本体的根化改走帧槽（IIFE 自带 Scope）。
        //   旧轨 g2=false ⇒ 原句柄声明逐字保留，消费点 `recHandle` 仍解析成 `${var}.get()`。
        const bool g2 = true;   // S9-C7: 旧轨已删，G2 恒生效
        const std::string recHandle = g2 ? std::string("_raw") : (var + ".get()");
        if (g2)
            oss << "    _rf_" << C.fn.currentFrameId_ << ".add((aura_rt::GcObject**)&_raw);\n";
        else
            oss << "    aura_rt::GcRootHandle<decltype(_raw)> " << var << "(_raw, aura_rt::GcRootScope::ThreadLocal);\n";
        for (auto& f : e.fields) {
            // 堆类型字段值：预求值并用 GcRootHandle 保护
            // #10：按字段声明类型（e.inferredType->fields）装箱（Optional/Variant 字段）
            // #3：接口视图字段（值类型）→ outViewValue 置 true，跳过 GcRootHandle
            bool isViewField = false;
            std::string fval = f.value
                ? C.typeSys->genRecordFieldValue(e.inferredType, *f.value, f.name, isCoroutine, c, &isViewField) : "???";
            bool isHeapF = f.value && isHeapSemType(f.value->inferredType, &c.tParams) && !isViewField;
            bool deferredF = isHeapF && f.value && isDeferredGcRoot(f.value->inferredType, &c.tParams);
            if (isHeapF && !deferredF) {
                oss << "    auto _fv_" << meta::AuraNames::safeName(f.name) << " = (" << fval << ");\n";
                // feature-15 S7-B4（G2 点 #13）：字段值改走帧槽（生成期展开 ⇒ 直线代码，
                //   运行期每字段只 add 一次；IIFE 退出统一 truncate）。旧轨逐字保留句柄。
                const std::string fvN = "_fv_" + meta::AuraNames::safeName(f.name);
                if (g2) {
                    oss << "    _rf_" << C.fn.currentFrameId_ << ".add((aura_rt::GcObject**)&" << fvN << ");\n";
                    oss << "    " << recHandle << "->" << meta::AuraNames::safeName(f.name) << " = " << fvN << ";\n";
                } else {
                    oss << "    aura_rt::GcRootHandle<decltype(_fv_" << meta::AuraNames::safeName(f.name)
                        << ")> _fh_" << meta::AuraNames::safeName(f.name) << "(_fv_" << meta::AuraNames::safeName(f.name) << ");\n";
                    oss << "    " << recHandle << "->" << meta::AuraNames::safeName(f.name)
                        << " = _fh_" << meta::AuraNames::safeName(f.name) << ".get();\n";
                }
            } else if (deferredF) {
                std::string fv = "_fv_" + meta::AuraNames::safeName(f.name);
                std::string fh = "_fh_" + meta::AuraNames::safeName(f.name);
                oss << "    auto " << fv << " = (" << fval << ");\n";
                oss << "    if constexpr (std::is_convertible_v<decltype(" << fv
                    << "), aura_rt::GcObject*>) {\n";
                // feature-15 S7-B4（G2 点 #14）：保护分支内改走帧槽；`else` 分支不登记
                //   （与旧轨一致，消除 GcRootHandle<int> 假根）。旧轨逐字保留句柄。
                if (g2) {
                    oss << "        _rf_" << C.fn.currentFrameId_ << ".add((aura_rt::GcObject**)&" << fv << ");\n";
                    oss << "        " << recHandle << "->" << meta::AuraNames::safeName(f.name) << " = " << fv << ";\n";
                } else {
                    oss << "        aura_rt::GcRootHandle<decltype(" << fv << ")> " << fh
                        << "(" << fv << ");\n";
                    oss << "        " << recHandle << "->" << meta::AuraNames::safeName(f.name)
                        << " = " << fh << ".get();\n";
                }
                oss << "    } else {\n";
                oss << "        " << recHandle << "->" << meta::AuraNames::safeName(f.name)
                    << " = " << fv << ";\n";
                oss << "    }\n";
            } else {
                oss << "    " << recHandle << "->" << meta::AuraNames::safeName(f.name)
                    << " = " << fval << ";\n";
            }
        }
        oss << "    return " << recHandle << ";\n";
        oss << "  }()";
        return oss.str();
    }

    // 匿名记录：保持 designated initializer
    std::ostringstream oss;
    oss << "{";
    for (size_t i = 0; i < e.fields.size(); ++i) {
        if (i > 0) oss << ", ";
        oss << "." << e.fields[i].name << " = "
            << (e.fields[i].value ? genExpr(*e.fields[i].value, isCoroutine, c) : "???");
    }
    oss << "}";
    return oss.str();
}

// feature-21 P8（2.8 / 2.9）：Any 装箱面 + 容器类型表的生产者
// ============================================================

namespace {

// C++ 类型名 → Aura 类型名（canonicalName / 装箱点实参的逆映射；只覆盖装箱点会出现的形态）。
// T15b 的容器名断言与 typeInfoOf 的键都要求 Aura 名（"Pair<int, string>"）。
bool cppIsContainerHead(const std::string& base, const char* head) {
    const std::string h(head);
    return base == h || (base.rfind(h + "<", 0) == 0 && base.back() == '>');
}

std::vector<std::string> splitTemplateArgs(const std::string& s) {
    std::vector<std::string> out;
    int depth = 0;
    std::string cur;
    for (char c : s) {
        if (c == '<') ++depth;
        else if (c == '>') --depth;
        if (c == ',' && depth == 0) { out.push_back(cur); cur.clear(); }
        else cur += c;
    }
    if (!cur.empty()) out.push_back(cur);
    for (auto& a : out) {
        const auto b = a.find_first_not_of(" ");
        const auto e = a.find_last_not_of(" ");
        a = (b == std::string::npos) ? "" : a.substr(b, e - b + 1);
    }
    return out;
}

std::string cppToAuraTypeName(const std::string& cpp);

std::string templateInnerOf(const std::string& base, const char* head) {
    const std::string h(head);
    if (base.rfind(h + "<", 0) != 0 || base.back() != '>') return {};
    return base.substr(h.size() + 1, base.size() - h.size() - 2);
}

std::string cppToAuraTypeName(const std::string& cpp) {
    if (cpp.empty()) return "?";
    // 标量（先于去 * / 去命名空间）
    if (cpp == "int32_t" || cpp == "int64_t" || cpp == "int16_t" || cpp == "int8_t" || cpp == "int")
        return "int";
    if (cpp == "double" || cpp == "float") return "float";
    if (cpp == "bool") return "bool";
    if (cpp == "aura_rt::GcString*" || cpp == "aura_rt::GcString") return "string";
    if (cpp == "aura_rt::NoneType") return "None";
    std::string base = cpp;
    while (!base.empty() && base.back() == '*') base.pop_back();
    // 容器（Array / Optional / Variant）
    if (cppIsContainerHead(base, "aura_rt::Array")) {
        auto args = splitTemplateArgs(templateInnerOf(base, "aura_rt::Array"));
        return "Array<" + cppToAuraTypeName(args.empty() ? "" : args[0]) + ">";
    }
    if (cppIsContainerHead(base, "aura_rt::Optional")) {
        auto args = splitTemplateArgs(templateInnerOf(base, "aura_rt::Optional"));
        return "Optional<" + cppToAuraTypeName(args.empty() ? "" : args[0]) + ">";
    }
    if (cppIsContainerHead(base, "aura_rt::Variant") || cppIsContainerHead(base, "aura_rt::ValueVariant")) {
        const bool heap = cppIsContainerHead(base, "aura_rt::Variant");
        auto args = splitTemplateArgs(templateInnerOf(base, heap ? "aura_rt::Variant" : "aura_rt::ValueVariant"));
        std::string out;
        for (size_t i = 0; i < args.size(); ++i) {
            if (i) out += " | ";
            out += cppToAuraTypeName(args[i]);
        }
        return out;
    }
    // 用户 record / enum：去 C++ 命名空间前缀（阶段 2 的 typeInfoOf 只按裸名查）
    const auto pos = base.rfind("::");
    if (pos != std::string::npos) base = base.substr(pos + 2);
    return base;
}

// 泛型实例的 Aura 名："aura_mod::Pair<int32_t, aura_rt::GcString*>" → "Pair<int, string>"；
// 非泛型 record 直接走 cppToAuraTypeName（去命名空间）。
std::string recordAuraNameOf(const RecordSemType& r) {
    const std::string& cn = r.canonicalName;
    if (cn.empty()) return r.toString();                     // 匿名 record
    const auto lt = cn.find('<');
    if (lt == std::string::npos) return cppToAuraTypeName(cn);
    std::string base = cn.substr(0, lt);
    const auto ns = base.rfind("::");
    if (ns != std::string::npos) base = base.substr(ns + 2);
    const auto gt = cn.rfind('>');
    if (gt == std::string::npos || gt <= lt) return cppToAuraTypeName(cn);
    auto args = splitTemplateArgs(cn.substr(lt + 1, gt - lt - 1));
    std::string out = base + "<";
    for (size_t i = 0; i < args.size(); ++i) {
        if (i) out += ", ";
        out += cppToAuraTypeName(args[i]);
    }
    return out + ">";
}

// 是否含「未绑定泛型」（CodeGen 侧与 Sema::containsUnboundGenericParam 同判据；
// 后者是 SemaAnalyzer 成员，CodeGen 够不着 ⇒ 本 TU 单点）。
bool hasUnboundGeneric(const SemType& t) {
    if (auto* g = dynamic_cast<const GenericSemType*>(&t)) return g->resolvedName.empty();
    if (auto* a = dynamic_cast<const AnySemType*>(&t)) return a->inner && hasUnboundGeneric(*a->inner);
    if (auto* l = dynamic_cast<const ListSemType*>(&t)) return l->elementType && hasUnboundGeneric(*l->elementType);
    if (auto* o = dynamic_cast<const OptionalSemType*>(&t)) return o->elementType && hasUnboundGeneric(*o->elementType);
    if (auto* u = dynamic_cast<const UnionSemType*>(&t)) {
        for (auto& v : u->variants) if (v && hasUnboundGeneric(*v)) return true;
        return false;
    }
    if (auto* f = dynamic_cast<const FuncSemType*>(&t)) {
        for (auto& p : f->paramTypes) if (p && hasUnboundGeneric(*p)) return true;
        return f->returnType && hasUnboundGeneric(*f->returnType);
    }
    if (auto* r = dynamic_cast<const RecordSemType*>(&t)) {
        for (auto& fld : r->fields) if (fld.type && hasUnboundGeneric(*fld.type)) return true;
        return false;
    }
    return false;
}

// 该类型是否需要 kContainerTypeTable 行（标量/普通 record/enum 已在既有表）
bool needsContainerRow(const SemType& t) {
    if (dynamic_cast<const ListSemType*>(&t)) return true;
    if (dynamic_cast<const OptionalSemType*>(&t)) return true;
    if (dynamic_cast<const UnionSemType*>(&t)) return true;
    if (dynamic_cast<const FuncSemType*>(&t)) return true;
    if (auto* r = dynamic_cast<const RecordSemType*>(&t))
        return r->isTuple || r->canonicalName.empty() || r->canonicalName.find('<') != std::string::npos;
    return false;
}

} // namespace

std::string CgExprEmitter::anyTypeNameOf(const SemType& t) {
    if (auto* r = dynamic_cast<const RecordSemType*>(&t)) return recordAuraNameOf(*r);
    if (auto* e = dynamic_cast<const EnumSemType*>(&t))
        return e->canonicalName.empty() ? e->name : e->canonicalName;
    if (auto* p = dynamic_cast<const PrimSemType*>(&t)) {
        switch (p->kind) {
            case PrimSemType::Int:    return "int";
            case PrimSemType::Float:  return "float";
            case PrimSemType::Bool:   return "bool";
            case PrimSemType::String: return "string";
        }
    }
    if (auto* l = dynamic_cast<const ListSemType*>(&t))
        return "Array<" + (l->elementType ? anyTypeNameOf(*l->elementType) : std::string("?")) + ">";
    if (auto* o = dynamic_cast<const OptionalSemType*>(&t))
        return "Optional<" + (o->elementType ? anyTypeNameOf(*o->elementType) : std::string("?")) + ">";
    if (auto* a = dynamic_cast<const AnySemType*>(&t))
        return a->inner ? anyTypeNameOf(*a->inner) : "Any";
    if (auto* g = dynamic_cast<const GenericSemType*>(&t))
        return g->resolvedName.empty() ? g->name : cppToAuraTypeName(g->resolvedName);
    return t.toString();          // 联合/泛型实例：toString 与 kContainerTypeTable 的去重键同源
}

std::string CgExprEmitter::genAnyBoxing(const SemType& inner, const std::string& v,
                                        FunctionGenContext& c) {
    registerAnyPackingSite(inner);            // ← P0-8 的唯一登记点
    const std::string name = anyTypeNameOf(inner);
    const std::string ti =
        "aura_rt::reflect::typeInfoOf(\"" + meta::AuraNames::escapeStringLiteral(name) + "\")";
    if (auto* p = dynamic_cast<const PrimSemType*>(&inner)) {
        if (p->kind == PrimSemType::Int || p->kind == PrimSemType::Bool)
            return "aura_rt::reflect::Any::of_int(" + ti + ", " + v + ")";
        if (p->kind == PrimSemType::Float)
            return "aura_rt::reflect::Any::of_float(" + ti + ", " + v + ")";
        return "aura_rt::reflect::Any::of_ptr(" + ti + ", static_cast<aura_rt::GcObject*>(" + v + "))";
    }
    if (isHeapSemType(&inner, &c.tParams) || isIfaceView(&inner))
        return "aura_rt::reflect::Any::of_ptr(" + ti + ", static_cast<aura_rt::GcObject*>(" + v + "))";
    // 含堆联合（Variant*）也落 Ptr 通道（Variant 派生 GcObject）
    if (dynamic_cast<const UnionSemType*>(&inner))
        return "aura_rt::reflect::Any::of_ptr(" + ti + ", static_cast<aura_rt::GcObject*>(" + v + "))";
    // 值语义 enum：`_Tag` 是不可直接转 int 的壳 struct（`struct Color { _Tag _tag; }`）
    //   ⇒ 必须取 `_tag` 成员再转（直接 static_cast<int64_t>(v) 编不过，终审 P1-2）。
    if (dynamic_cast<const EnumSemType*>(&inner))
        return "aura_rt::reflect::Any::of_int(" + ti + ", static_cast<int64_t>((" + v + ")._tag))";
    // 其余（None 等）：Any 只有三条通道 ⇒ 走 Ptr 的 nullptr（`typeInfoOf` 仍带类型名）
    return "aura_rt::reflect::Any::of_ptr(" + ti + ", nullptr)";
}

// ============================================================
// feature-21 P8 阶段 2 补批（s2-fix1）：`Any` 形参的**实参位装箱**（change.md §2.8 ①）
// ------------------------------------------------------------
// 缺口实测：`fun take(x: Any)` 的形参 C++ 类型是 `aura_rt::reflect::Any`（fnParamCppTypes_
// 已注册，DeclFun.cpp:97-103），但既有 genParamBoxing 只认 Optional/Variant ⇒ 调用点
// `take(5)` 直传 `5` ⇒ 坏 C++（could not convert 'int' to 'Any'）。
// 本函数把「形参是标量 Any」的实参位接上 genAnyBoxing（**唯一**装箱通道，含 P0-8 登记）。
// 语义按 A1/A2/A3（change.md §2.8 A2 表格）：
//   · 实参 AnySemType 且 inner 空 ⇒ 已是运行期 Any 值 ⇒ 原样透传（防双层装箱）
//   · 实参 AnySemType 且 inner 非空 ⇒ A1 已把声明点替换成 inner 的 C++ 类型 ⇒ 按 inner 装
//   · 其余非空类型 ⇒ 按实参自身类型装
//   · inferredType 缺失 ⇒ 透传（防御，不臆测）
// ============================================================
std::string CgExprEmitter::genAnyParamBoxing(const std::string& paramCpp,
                                             const ASTNode& arg,
                                             const std::string& argCpp,
                                             FunctionGenContext& c) {
    if (paramCpp != "aura_rt::reflect::Any") return "";   // 只管标量 Any 形参位
    const SemType* ty = arg.inferredType;
    if (!ty) return "";                                   // 类型缺失 → 透传（防御）
    const SemType* inner = ty;
    if (dynamic_cast<const AnySemType*>(ty)) {
        // inner 可能嵌套 AnySemType（`let a: Any = b`，b 也是 Any）⇒ 剥到具体类型
        inner = static_cast<const AnySemType*>(ty)->inner.get();
        while (auto* ai = dynamic_cast<const AnySemType*>(inner)) inner = ai->inner.get();
        if (!inner) return "";                            // 动态 Any 值 → 透传
    }
    return genAnyBoxing(*inner, argCpp, c);
}

// ============================================================
// feature-21 P8 阶段 2 补批（s2-fix1 T3）：`[Any]` 形参位的列表字面量元素装箱
// ------------------------------------------------------------
// A3 让 `[Any]` 字面量的元素位按自身类型推断（`[1, 2]` ⇒ 元素 Any<int>，
// `[1, "s"]` ⇒ 元素 Any<int|string>）；而形参侧 `args: [Any]` 的 C++ 类型是
// `aura_rt::Array<aura_rt::reflect::Any>*`（Any 的 inner 为空 = 动态）⇒ 直接复用
// genListExpr 会产出 `Array<int32_t>*` / `Array<Variant<...>*>*`，与形参类型不匹配（坏 C++）。
// 本函数只在「目标元素类型 = 动态 Any」的实参位生成 `Array<Any>`：逐元素按**元素自身**
// 静态类型走 genAnyBoxing（与 T1 同一通道），不做联合变体折叠（形参要的是 Any 元素）。
// ⚠️ 只用于字面量实参位；`let a: [Any] = [1,2]` 仍走 A1（声明点替换成 Array<int>，零成本），
//    既有 T11 产物断言（Variant 元素）不受影响。
// ============================================================
std::string CgExprEmitter::genAnyElemListExpr(const ListExpr& e, bool isCoroutine, FunctionGenContext& c) {
    if (e.elements.empty()) return "";   // 空列表：genListExpr 已产出 Array<Any>::make(0)
    std::vector<std::string> boxes;
    boxes.reserve(e.elements.size());
    for (const auto& el : e.elements) {
        if (!el || !el->inferredType) return "";   // 元素类型缺失 → 交回 genListExpr（防御）
        std::string v = genExpr(*el, isCoroutine, c);
        const SemType* ty = el->inferredType;
        const SemType* inner = ty;
        if (dynamic_cast<const AnySemType*>(ty)) {
            inner = static_cast<const AnySemType*>(ty)->inner.get();
            while (auto* ai = dynamic_cast<const AnySemType*>(inner)) inner = ai->inner.get();
            if (!inner) { boxes.push_back(v); continue; }   // 已是 Any 值 → 透传
        }
        boxes.push_back(genAnyBoxing(*inner, v, c));
    }
    const int idx = C.fn.listCounter_++;
    const std::string var = "_alist_" + std::to_string(idx);
    std::ostringstream oss;
    oss << "[&]() -> aura_rt::Array<aura_rt::reflect::Any>* {\n";
    // S7-B0：Any 列表 IIFE 的清理守卫（旧轨返回空串 ⇒ 产物逐字不变）
    oss << iifeScopeGuardStmt("    ");
    oss << "    auto* _raw = aura_rt::Array<aura_rt::reflect::Any>::make("
        << e.elements.size() << ");\n";
    // feature-15 S7-B4（G2 点 #15）：Any 列表本体的根化改走帧槽（IIFE 自带 Scope）。
    const bool g2 = true;   // S9-C7: 旧轨已删，G2 恒生效
    const std::string anyListHandle = g2 ? std::string("_raw") : (var + ".get()");
    if (g2)
        oss << "    _rf_" << C.fn.currentFrameId_ << ".add((aura_rt::GcObject**)&_raw);\n";
    else
        oss << "    aura_rt::GcRootHandle<decltype(_raw)> " << var
            << "(_raw, aura_rt::GcRootScope::ThreadLocal);\n";
    for (size_t i = 0; i < boxes.size(); ++i) {
        const std::string vi = "_ae" + std::to_string(idx) + "_" + std::to_string(i);
        oss << "    aura_rt::reflect::Any " << vi << " = (" << boxes[i] << ");\n";
        // Any 的 v.p 是 GC 指针：append 内部 ArrayChunk::make 会 alloc（可触发 compact）
        // ⇒ 元素值落地后立刻发根，append 期间由 GC 重写。
        // feature-15 S7-B4（G2 点 #16）：根化改走帧槽（槽指向 `vi.v.p`；无独立消费点，
        //   与 S7-B2 #20 同款纯 RAII 根）。旧轨逐字保留句柄。
        if (g2)
            oss << "    _rf_" << C.fn.currentFrameId_ << ".add((aura_rt::GcObject**)&" << vi << ".v.p);\n";
        else
            oss << "    aura_rt::GcRootHandle<aura_rt::GcObject*> _aer" << idx << "_" << i
                << "(" << vi << ".v.p);\n";
        oss << "    " << anyListHandle << "->append(" << vi << ");\n";
    }
    oss << "    return " << anyListHandle << ";\n";
    oss << "  }()";
    return oss.str();
}

// ============================================================
// bug-181（G(b)，2026-12-13，业主已定方向）：`[Any]` 形参的**容器级逐元素装箱**。
// ------------------------------------------------------------
// 缺口实测（u_any4_both.cpp:123 / 探针 first(a)）：
//     `fun first(xs: [Any]) -> Any { return xs[0] }`
//     `let a: [Any] = [21]`            // A1 ⇒ C++ `Array<int32_t>*`（这是对的，不许改）
//     `first(a)`                       ⇒ g++ `cannot convert 'aura_rt::Array<int32_t>*'
//                                          to 'aura_rt::Array<aura_rt::reflect::Any>*'`
// 定性：**A4「所有能推断的类型都在使用点装箱」在容器级缺失**，不是 A1 违背 ——
//   形参位的 `[Any]` inner 恒空（动态 Any、C++ 侧就是 `Array<Any>*`），从不走 A1。
//   单值 `Any` 形参早就是调用点装箱（`show(Any::of_int(...))` 实测），本函数只是把
//   同一能力补到容器级（**复用** genAnyBoxing，不另造装箱发射）。
// 语义：新建 `Array<Any>::make(n)`，逐元素 `append(<genAnyBoxing(元素类型, 源元素)>)`。
// GC：源数组与目标数组都是 GC 堆值 ⇒ 各自 GcRootHandle 根化；每轮 append 可能 alloc
//   （含 compact）⇒ 两者都在根上，装箱出的 Any 值先落地再 append（append 期间由
//   `Array<Any>::desc()` 的 kind-aware 扫描追踪，与 genAnyElemListExpr 同款契约）。
// ⚠️ 元素类型已是动态 Any（inner 空）⇒ C++ 两侧同型 ⇒ 调用方直接跳过（零开销）。
// ============================================================
std::string CgExprEmitter::genAnyListConvertExpr(const SemType* srcElem,
                                                 const std::string& srcExpr,
                                                 FunctionGenContext& c) {
    if (!srcElem || srcExpr.empty()) return "";
    const int idx = C.fn.listCounter_++;
    const std::string src = "_asrc_" + std::to_string(idx);
    const std::string dst = "_adst_" + std::to_string(idx);
    const std::string iv  = "_ai" + std::to_string(idx);
    // 元素表达式：`(*src)[i]`（Array<T>::operator[] 返回元素引用）
    const std::string ev = "(*" + src + ")[" + iv + "]";
    std::string boxed = genAnyBoxing(*srcElem, ev, c);   // ← 唯一装箱通道（含 P0-8 登记）
    std::ostringstream oss;
    oss << "[&]() -> aura_rt::Array<aura_rt::reflect::Any>* {\n";
    oss << "    auto* " << src << " = (" << srcExpr << ");\n";
    oss << "    aura_rt::GcRootHandle<decltype(" << src << ")> _asr" << idx
        << "(" << src << ");\n";
    oss << "    auto* " << dst << " = aura_rt::Array<aura_rt::reflect::Any>::make("
        << src << "->length);\n";
    oss << "    aura_rt::GcRootHandle<decltype(" << dst << ")> _adr" << idx
        << "(" << dst << ");\n";
    oss << "    for (size_t " << iv << " = 0; " << iv << " < " << src << "->length; ++"
        << iv << ")\n";
    oss << "        " << dst << "->append(" << boxed << ");\n";
    oss << "    return " << dst << ";\n";
    oss << "  }()";
    return oss.str();
}

bool CgExprEmitter::containsAnySemType(const SemType* t) {
    if (!t) return false;
    if (dynamic_cast<const AnySemType*>(t)) return true;
    if (auto* l = dynamic_cast<const ListSemType*>(t)) return containsAnySemType(l->elementType.get());
    if (auto* o = dynamic_cast<const OptionalSemType*>(t)) return containsAnySemType(o->elementType.get());
    if (auto* u = dynamic_cast<const UnionSemType*>(t)) {
        for (auto& v : u->variants) if (containsAnySemType(v.get())) return true;
        return false;
    }
    if (auto* f = dynamic_cast<const FuncSemType*>(t)) {
        for (auto& p : f->paramTypes) if (containsAnySemType(p.get())) return true;
        return containsAnySemType(f->returnType.get());
    }
    if (auto* r = dynamic_cast<const RecordSemType*>(t)) {
        for (auto& fld : r->fields) if (containsAnySemType(fld.type.get())) return true;
        return false;
    }
    return false;
}

void CgExprEmitter::registerAnyPackingSite(const SemType& t) {
    // AnySemType 自身不是可装箱类型：登记它的 inner（动态 Any 无 inner ⇒ 无登记）
    if (auto* a = dynamic_cast<const AnySemType*>(&t)) {
        if (a->inner) registerAnyPackingSite(*a->inner);
        return;
    }
    if (hasUnboundGeneric(t)) return;         // 未绑定泛型不产生行（P1-3）；**不登记**（悬垂安全）
    const std::string n = anyTypeNameOf(t);
    if (n.empty() || n == "Any" || n == "void") return;
    if (needsContainerRow(t)) {
        bool dup = false;
        for (const SemType* s : C.mod.anyPackingSites_)
            if (s && anyTypeNameOf(*s) == n) { dup = true; break; }
        if (!dup) C.mod.anyPackingSites_.push_back(&t);   // 生命周期：AST / AnySemType::inner 持有，长存
    }
    if (auto* l = dynamic_cast<const ListSemType*>(&t)) {
        if (l->elementType) registerAnyPackingSite(*l->elementType);
    } else if (auto* o = dynamic_cast<const OptionalSemType*>(&t)) {
        if (o->elementType) registerAnyPackingSite(*o->elementType);
    } else if (auto* u = dynamic_cast<const UnionSemType*>(&t)) {
        for (const auto& v2 : u->variants) if (v2) registerAnyPackingSite(*v2);
    } else if (auto* f = dynamic_cast<const FuncSemType*>(&t)) {
        for (const auto& p : f->paramTypes) if (p) registerAnyPackingSite(*p);
        if (f->returnType) registerAnyPackingSite(*f->returnType);
    }
    // GenericSemType（泛型实参）：单个形参无 TypeInfo，登记其 resolvedName 的实例即可，
    // 不递归到 "T" 本身（hasUnboundGeneric 已在入口拦截未绑定者）。
}

uint32_t CgExprEmitter::containerKindOf(const SemType& t) {
    if (dynamic_cast<const ListSemType*>(&t))      return 1u << 3;   // TypeKindBits::Array
    if (dynamic_cast<const OptionalSemType*>(&t))  return 1u << 4;   // Optional
    if (dynamic_cast<const UnionSemType*>(&t))     return 1u << 5;   // Union
    if (dynamic_cast<const FuncSemType*>(&t))      return 1u << 11;  // Fun
    if (auto* r = dynamic_cast<const RecordSemType*>(&t)) {
        if (!r->isTuple && r->canonicalName.find('<') != std::string::npos)
            return (1u << 0) | (1u << 7);                            // Record | GenericInst
        return 1u << 0;                                              // Record（匿名/元组）
    }
    return 1u << 0;
}

std::string CgExprEmitter::qualAuraNameOf(const std::string& name) const {
    if (C.mod.sourceFile_.empty()) return name;
    std::error_code ec;
    const auto stem = std::filesystem::path(C.mod.sourceFile_).stem().string();
    (void)ec;
    return stem.empty() ? name : (stem + "." + name);
}

void CgExprEmitter::collectTypeParamNames(const SemType& t, std::vector<std::string>& out) {
    if (auto* l = dynamic_cast<const ListSemType*>(&t)) {
        if (l->elementType) out.push_back(anyTypeNameOf(*l->elementType));
        return;
    }
    if (auto* o = dynamic_cast<const OptionalSemType*>(&t)) {
        if (o->elementType) out.push_back(anyTypeNameOf(*o->elementType));
        return;
    }
    if (auto* u = dynamic_cast<const UnionSemType*>(&t)) {
        for (const auto& v : u->variants) if (v) out.push_back(anyTypeNameOf(*v));
        return;
    }
    if (auto* f = dynamic_cast<const FuncSemType*>(&t)) {
        for (const auto& p : f->paramTypes) if (p) out.push_back(anyTypeNameOf(*p));
        if (f->returnType && !dynamic_cast<const NoneSemType*>(f->returnType.get()))
            out.push_back(anyTypeNameOf(*f->returnType));
        return;
    }
    // 泛型实例：类型实参只能从 canonicalName 的 <...> 还原（RecordSemType 不存 typeArgs）
    if (auto* r = dynamic_cast<const RecordSemType*>(&t)) {
        const std::string& cn = r->canonicalName;
        const auto lt = cn.find('<');
        const auto gt = cn.rfind('>');
        if (lt == std::string::npos || gt == std::string::npos || gt <= lt) return;
        for (const auto& a : splitTemplateArgs(cn.substr(lt + 1, gt - lt - 1)))
            out.push_back(cppToAuraTypeName(a));
    }
}

void CgExprEmitter::fillInstanceFields(const SemType& t, MetaTypeRec& rec) {
    auto* r = dynamic_cast<const RecordSemType*>(&t);
    if (!r) return;
    rec.fields.clear();
    for (const auto& f : r->fields) {
        if (!f.type) continue;
        FieldRec fr;
        fr.name = f.name;
        fr.typeName = anyTypeNameOf(*f.type);
        const std::string ct = C.typeSys->mapSemType(*f.type);
        fr.isGcPointer = !ct.empty() && ct.back() == '*';
        rec.fields.push_back(std::move(fr));
    }
}

void CgExprEmitter::collectContainerTypes_() {
    if (!C.mod.metaCollector_) return;
    for (const SemType* s : C.mod.anyPackingSites_) {
        if (!s) continue;
        const std::string name = anyTypeNameOf(*s);
        if (name.empty() || name == "void" || name == "T") continue;   // 未绑定泛型不产生行（P1-3）
        MetaTypeRec rec;
        rec.name     = name;
        std::string cppName = C.typeSys->mapSemType(*s);                 // 已代换的 C++ 名（offsetof 用）
        while (!cppName.empty() && cppName.back() == '*') cppName.pop_back();
        rec.cppName  = cppName;
        rec.kind     = containerKindOf(*s);
        rec.isGeneric = false;
        rec.auraQualifiedName = qualAuraNameOf(name);
        collectTypeParamNames(*s, rec.typeParams);
        if (auto* rs = dynamic_cast<const RecordSemType*>(s)) {
            // 匿名 record（canonicalName 空）没有可写的 offsetof 载体 ⇒ fields 恒 0（design §3.2）
            if (!rs->isTuple && rs->canonicalName.find('<') != std::string::npos)
                fillInstanceFields(*s, rec);
        }
        C.mod.metaCollector_->collectContainerType(std::move(rec));
    }
}

// ============================================================
// feature-15 S7-B0：IIFE 清理守卫
//   IIFE 的 lambda 体是独立 C++ 作用域，但生成时**完全不经 `genBlock`**（各生成点是手拼
//   `"[&]() -> X* {"`），因此没有块级 `RootFrame::Scope`。若在里面 `_rf_.add(...)`，槽在 IIFE
//   返回后仍留在外层帧 ⇒ 表达式位于循环中时每次求值累积一个槽 + 保住一个死对象。
//   · 注入条件与 genBlock 守卫同款：本帧已发 `_rf_<id>`（C.fn.frameEmitted_）；
//     否则返回空串 ⇒ 无帧上下文时不生成裸 `_rf_` 引用。
//   · 帧归属：挂 `C.fn.currentFrameId_`。IIFE 在闭包/spawn 体内时该值已由 FrameIdGuard 切到
//     它自己的帧；在外层函数体内时就是外层帧 —— 两种情形都正确。
//   · 语义等价性：IIFE 返回时 Scope 析构清槽 ⇒ `return _raw;` 返回的指针「返回后无根」。
//     旧路径（`GcRootHandle` 在 IIFE 体内析构）同样如此 ⇒ 不是本批引入的新风险。
// ============================================================
std::string CgExprEmitter::iifeScopeGuardStmt(const std::string& indent) {
    // S9-C7: unconditional (the old G2 gate is gone; C.fn.frameEmitted_ still decides).
    if (!C.fn.frameEmitted_) return "";
    return indent + "aura_rt::RootFrame::Scope _rfScope_iife_"
         + std::to_string(C.fn.nextBlockId_++) + "(_rf_"
         + std::to_string(C.fn.currentFrameId_) + ");\n";
}

} // namespace Aura
