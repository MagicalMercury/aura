#include "CgExprEmitter.h"
#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgStmtEmitter.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"
#include <cctype>
#include <functional>
#include <ranges>
#include <sstream>

namespace Aura {

// #48：跨模块（isNs）装箱点裸词物化替换所需的本地副本（ExprCall.cpp 同名 file-static
// 工具不可跨编译单元引用；本文件仅在下方 isNs 装箱分支使用）。
// 判定 s 中是否含"裸词" token（两侧为字母/数字/_ 之外的独立标识符，如 "aura_rt::
// Optional<T>*" 的 T）。
static bool containsBareToken(const std::string& s, const std::string& token) {
    if (token.empty() || s.size() < token.size()) return false;
    auto isIdChar = [](const char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || c == '_';
    };
    for (size_t i = 0; i + token.size() <= s.size(); ++i) {
        if (s.compare(i, token.size(), token) == 0
            && (i == 0 || !isIdChar(s[i - 1]))
            && (i + token.size() >= s.size() || !isIdChar(s[i + token.size()])))
            return true;
    }
    return false;
}

// 将 s 中所有"裸词" token 整体替换为 repl（如 "aura_rt::Optional<T>*" 中 T → int32_t）。
static std::string replaceBareToken(std::string s, const std::string& token,
                                    const std::string& repl) {
    if (token.empty()) return s;
    auto isIdChar = [](const char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || c == '_';
    };
    std::string out;
    out.reserve(s.size() + repl.size() * 2);
    size_t i = 0;
    while (i < s.size()) {
        if (s.compare(i, token.size(), token) == 0
            && (i == 0 || !isIdChar(s[i - 1]))
            && (i + token.size() >= s.size() || !isIdChar(s[i + token.size()]))) {
            out += repl;
            i += token.size();
        } else {
            out += s[i++];
        }
    }
    return out;
}

// bug-22：sync.ThreadChannel 判定共享辅助（ExprMethodCall.cpp / StmtControl.cpp 共用）。
// 主判定查 inferredType 为 GenericSemType{name=="sync.Channel"}（Sema 填充，不受 IterVarGuard
// 屏蔽，覆盖 spawn 参数/字段/函数参数等未进 C.syms.gcRootTypes_ 的形态）；C.syms.gcRootTypes_ 查
// "ThreadChannel" 仅作兜底（inferredType 缺失时的兼容回退）。主判定优先、兜底让位——若
// inferredType 已推得（非 sync.Channel 具体类型）直接返回 false，不再查 C.syms.gcRootTypes_，
// 根除嵌套 spawn + 混 channel 类型 + 同名三层反向误判（协程 channel 同名参数被误判 sync →
// send 裸调用丢弃 recv_awaiter 静默不发送）。
bool CgExprEmitter::isSyncChannelType(const SemType* inferredType,
                                      const std::string& varName) const {
    if (inferredType) {
        if (auto* g = dynamic_cast<const GenericSemType*>(inferredType))
            if (g->name == "sync.Channel") return true;
        return false;  // 已推得具体类型但非 sync.Channel → 不查兜底
    }
    if (varName.empty()) return false;
    auto it = C.syms.gcRootTypes_.find(varName);
    return it != C.syms.gcRootTypes_.end()
        && it->second.find("ThreadChannel") != std::string::npos;
}

// receiver 是否为 enum（形态 1/2 均返回非空；调用方据此把 access 钉成 '.'）
// 🔴 判据真源 = **Sema 推断**的 `e.object->inferredType`（`EnumSemType`），不是名字集合（E-1）。
//   覆盖面：局部变量（`c.hex()`）、表达式、以及**变体单例**（`Color.Red.hex()` 的 object 是
//   MemberAccessExpr，其 inferredType 就是 enum 类型，由 Sema §4.4-④ 改动 8 的
//   `return sym->type->clone();` 给出）⇒ 同一分支覆盖。
//   尚未推断出的裸类型名（如 `Color.METHOD(...)` 形态）不属本 plan 语法 ⇒ 返回 nullptr。
const EnumSemType* CgExprEmitter::enumReceiverOf(const MethodCallExpr& e) const {
    if (!e.object) return nullptr;
    if (auto* en = dynamic_cast<const EnumSemType*>(e.object->inferredType))
        return en;
    return nullptr;
}

// ============================================================
// feature-21 P8 阶段 2 补批 2（T4，缺口 D）：接收者是否为**值类型** ⇒ 成员访问用 `.`
// ------------------------------------------------------------
// 缺口实测：`reflect.type("Pt").unwrap().name()` 旧产物 `_a2_0->name()`
//   ⇒ g++ `base operand of '->' has non-pointer type 'aura_rt::reflect::Type'`。
//   根因：access 判定（下方 genMethodCall 的 object 分支）只认「裸 Identifier 且
//   命中 C.types.valueTypeVarNames_」与「isIfaceView（接口视图）」，链式表达式（MethodCallExpr
//   等）的接收者一律落 `->` 兜底。
// 判据（静态类型，单一来源 BuiltinRegistry 的 isHeap/cppType 与 Sema 类型）：
//   · AnySemType        = `aura_rt::reflect::Any` 值（T2 已把它显式判为非堆）；
//   · EnumSemType       = 值语义壳（与 enum 既有窄守卫同源）；
//   · Prim int/float/bool = 值（string 是指针 ⇒ 用 `->`）；
//   · GenericSemType    = 内置非堆类型（Type/Field/Method/Entry/VariantSpec/Config：
//                         registry isHeap=false 且 cppType 不以 `*` 结尾；Iterator 视图值）。
// 其余（record / List / Optional<T> / 已物化泛型 record / string / interface 视图）
//   都不命中 ⇒ 保持既有 `->`（视图由上方 isIfaceView 分支先行处理），零回归。
// ⚠️ feature-21 P8 阶段 3：提升为 `CodeGenerator::isValueSemType`（声明见 CodeGen.h）——
//   StmtControl 的 for-in 元素登记与 1008 行的「接收者是否需要根」共用**同一判据**。
// ============================================================
bool CgExprEmitter::isValueSemType(const SemType* t) {
    if (!t) return false;
    if (dynamic_cast<const AnySemType*>(t)) return true;
    if (dynamic_cast<const EnumSemType*>(t)) return true;
    if (auto* p = dynamic_cast<const PrimSemType*>(t))
        return p->kind != PrimSemType::String;
    if (auto* g = dynamic_cast<const GenericSemType*>(t)) {
        if (g->name == "Iterator") return true;   // 内置迭代器是值视图 {fn, self}
        if (auto* ti = BuiltinRegistry::get().findType(g->name))
            return !ti->isHeap && (ti->cppType.empty() || ti->cppType.back() != '*');
    }
    return false;
}

std::string CgExprEmitter::genMethodCall(const MethodCallExpr& e, bool isCoroutine,
                                         FunctionGenContext& c) {

    // 🔴 硬约束 (c)（A-1 撤销后两形态统一）：enum 接收者恒为【值语义】⇒ 成员访问运算符必须 `.`。
    //   形态 1（壳的静态单例 `Color::Red`）与形态 2（`static const ErrorCode not_found;`）
    //   在 C++ 侧都是**值**对象 ⇒ `->` 一律坏 C++。本标志供下方 access 判定消费。
    bool enumValueReceiver = false;

    // P4：联合接收者动态分派——receiver 是 UnionSemType 时生成运行时类型判定分派
    if (e.object && e.object->inferredType) {
        if (auto* u = dynamic_cast<const UnionSemType*>(e.object->inferredType))
            return genUnionDispatch(e, *u, isCoroutine, c);
    }
    // enum 接收者（§4.4-⑪）：**不做任何调用改写**（A-1 已撤销——方法挂在壳 struct 上，走
    // 既有成员函数通路），只把 access 钉成 `.`。
    // 判据 = `enumReceiverOf(e)`（从 receiver 的 inferredType 取 `EnumSemType*`），
    // **不是名字集合** ⇒ 与 E-1 的取向一致（影子变量/普通变量不会被误判）。
    // 注：方法体内 `self.m()` 这一路的 `.` 由**既有**值类型登记自动覆盖
    //     （DeclFun.cpp 的 C.types.valueTypeVarNames_），本标志只补「object 不是裸 Identifier」的缺口。
    if (enumReceiverOf(e)) enumValueReceiver = true;

    // FC4-5（N-06）：where-bound 泛型方法调用的统一入口（公共 helper）。
    //   命中：内置 Comparable 的 `cmp`（承接 FC4-3 泛型比较分派）/ 用户泛型接口 / 跨模块接口；
    //   未命中时保留 feature-21 Phase 7（Q1-C′）的泛型 cmp/to_string 降级（compare_any /
    //   to_string_any），既有标量泛型产物不变。
    if (e.object && isUnboundGenericInScope(e.object->inferredType, c)) {
        if (std::string whereCall = genWhereBoundCall(e, isCoroutine, c); !whereCall.empty())
            return whereCall;
        if (e.method == "cmp" && e.args.size() == 1) {
            std::vector<std::pair<std::string, const SemType*>> gcArgs;
            gcArgs.emplace_back(genExpr(*e.object, isCoroutine, c), e.object->inferredType);
            gcArgs.emplace_back(genExpr(*e.args[0], isCoroutine, c), e.args[0]->inferredType);
            return genGcRootedArgs(gcArgs, "aura_rt::compare_any({0}, {1})", isCoroutine, c);
        }
        if (e.method == "to_string" && e.args.empty()) {
            std::vector<std::pair<std::string, const SemType*>> gcArgs;
            gcArgs.emplace_back(genExpr(*e.object, isCoroutine, c), e.object->inferredType);
            return genGcRootedArgs(gcArgs, "aura_rt::to_string_any({0})", isCoroutine, c);
        }
    }

    // sync.Mutex() / sync.RWMutex() / sync.Once() / sync.Channel<T>(cap) 构造特殊处理
    // 解析为 MethodCallExpr(object=Identifier("sync"), method="Mutex"/.../"Channel")
    // Aura 暴露 sync.Channel<T>，C++ Runtime 仍叫 ThreadChannel<T>（与协程 Channel<T> 区分）
    if (auto* id = dynamic_cast<const Identifier*>(e.object.get())) {
        if (id->name == "sync") {
            // 无参构造：Mutex / RWMutex / Once / Channel()
            if (e.args.empty()) {
                if (e.method == "Mutex") {
                    return "aura_rt::make_mutex()";
                }
                if (e.method == "RWMutex") {
                    return "aura_rt::make_rwmutex()";
                }
                if (e.method == "Once") {
                    return "aura_rt::make_once()";
                }
                // sync.Channel() 无参 → cap=0（运行时视为 cap=1）
                if (e.method == "Channel") {
                    std::string targ = C.fn.expectedTemplateArgs_.empty() ? "int32_t" : C.fn.expectedTemplateArgs_[0];
                    std::string result = "aura_rt::make_thread_channel<" + targ + ">(0)";
                    // 跟踪为 channel 变量（for-in 展开用）
                    if (!C.fn.currentLetName_.empty()) {
                        C.syms.channelVarNames_.insert(C.fn.currentLetName_);
                    }
                    return result;
                }
            } else {
                // sync.Channel<T>(cap) 带参构造
                if (e.method == "Channel") {
                    std::string targ = C.fn.expectedTemplateArgs_.empty() ? "int32_t" : C.fn.expectedTemplateArgs_[0];
                    std::string cap = genExpr(*e.args[0], isCoroutine, c);
                    std::string result = "aura_rt::make_thread_channel<" + targ + ">(" + cap + ")";
                    // 跟踪为 channel 变量（for-in 展开用）
                    if (!C.fn.currentLetName_.empty()) {
                        C.syms.channelVarNames_.insert(C.fn.currentLetName_);
                    }
                    return result;
                }
            }
        }
    }

    std::string obj = genExpr(*e.object, isCoroutine, c);

    // ============================================================
    // feature-21 P8 阶段 2 补批 2（T3 的 CodeGen 侧）：`Any` 接收者的方法调用
    // 是**值语义**（`aura_rt::reflect::Any` 结构体的成员函数）⇒ 访问符 `.`。
    //   · 形参 Any / 动态 Any 值：C++ 就是 `Any` 值 ⇒ 直接用；
    //   · A1 声明点替换的局部（`let a: Any = 5`）：C++ 类型是 inner（int32_t /
    //     GcString* …），没有 Any 的成员方法 ⇒ 先经 P0-8 唯一装箱通道
    //     （genAnyBoxing，含 typeInfoOf 正确通道）包成 Any 值，再调读取面。
    //     语义等同运行期 Any 的 kind 读取（as_int/as_float/as_string/type 都按
    //     kind 取值，不跨 kind 转换——reflect.h:79-83）。
    // 判据：接收者静态类型 AnySemType **且**方法名在 registry 的 "Any" 方法表里
    //   （.aurai 登记，T3 的 Sema typeKey 同键）；其他同名方法不受影响。
    // ============================================================
    bool anyValueReceiver = false;
    if (e.object->inferredType && BuiltinRegistry::get().hasMethodName("Any", e.method)) {
        if (auto* anyT = dynamic_cast<const AnySemType*>(e.object->inferredType)) {
            anyValueReceiver = true;
            const SemType* inner = anyT->inner.get();
            while (inner && dynamic_cast<const AnySemType*>(inner))
                inner = static_cast<const AnySemType*>(inner)->inner.get();
            if (inner) obj = genAnyBoxing(*inner, obj, c);
        }
    }
    std::ostringstream oss;

    // ============================================================
    // Iterator 桥接方法特判（map/filter/collect/from 直转 runtime，不走虚调用）
    // 模板参数全部由 C++ 参数推导（src: Iterator<T>*, f: lambda → invoke_result_t）
    // ============================================================
    bool objIsIterator = false;
    bool objIsRecordIteratorBridge = false;   // FC4-5（N-27）：record impl Iterator 直调桥接方法
    std::string recordIteratorElem;
    // 先按 Sema 推断类型判定（覆盖 let 变量/表达式/参数：GenericSemType Iterator 或
    // InterfaceSemType Iterator）；Identifier 的 inferredType 在 Sema 推断时已填充
    if (e.object->inferredType) {
        if (auto* g = dynamic_cast<const GenericSemType*>(e.object->inferredType))
            objIsIterator = g->name == "Iterator";
        else if (auto* is = dynamic_cast<const InterfaceSemType*>(e.object->inferredType))
            objIsIterator = is->name == "Iterator";
        else if (auto* r = dynamic_cast<const RecordSemType*>(e.object->inferredType)) {
            // FC4-5（N-27）：record 显式 impl Iterator<T> 直接调用桥接方法（collect/map/filter）
            //   → 先 record→Iterator 视图转换（genRecordToViewIIFE，与 for-in record impl 同源），
            //   再走下方 runtime 桥接入口。record 自身方法（next 等）不走此分支。
            if (C.env->implEntryExists(r->canonicalName, "Iterator")
                && (e.method == "collect" || e.method == "map" || e.method == "filter")) {
                objIsIterator = true;
                objIsRecordIteratorBridge = true;
                if (const auto args = C.env->implTypeArgsOf(r->canonicalName, "Iterator");
                    !args.empty() && !args[0].empty())
                    recordIteratorElem = args[0];
                else
                    recordIteratorElem = "int32_t";
            }
        }
    }
    // Iterator.from(...) 静态调用（Identifier "Iterator"，无 inferredType）
    if (auto* id = dynamic_cast<const Identifier*>(e.object.get()))
        if (id->name == "Iterator") objIsIterator = true;
    if (objIsRecordIteratorBridge) {
        auto* r = static_cast<const RecordSemType*>(e.object->inferredType);
        obj = C.typeSys->genRecordToViewIIFE(obj, r->canonicalName,
                                             "aura_rt::Iterator<" + recordIteratorElem + ">");
    }
    if (objIsIterator) {
        // 实参（闭包）表达式
        std::vector<std::string> iArgs;
        std::vector<const SemType*> iArgTypes;   // 包装后的实参类型标记（nullptr = 非堆）
        for (const auto & i : e.args) {
            std::string arg = genExpr(*i, isCoroutine, c);
            const SemType* argTy = i->inferredType;
            // feature-06（D1）：runtime Iterator 新路径形态（MapFnIter/FilterFnIter/
            // FuncFnIter，iterator.h）直接以 CallableObj<...>* 指针槽装载（GC 堆回调，
            // desc 追踪）——新路径闭包实参（CallableObj 派生指针 IIFE / 根化 CallableObj
            // 值 .get()）直传，不再包 Global 根转发 lambda（机制性消灭 map/filter/from 的
            // 手工包根）；旧路径 lambda 实参（泛型/协程/ViewRoot 捕获闭包）保持透传
            //（runtime F=可调用值承载，MapIter/FilterIter/FuncIter 旧类保留）。
            // 实参类型保留（FuncSemType，isHeapSemType=true）→ genGcRootedArgs 生成
            // ThreadLocal 根保护调用窗口内的回调指针，装载进 GC 槽前不悬垂。
            iArgs.push_back(arg);
            iArgTypes.push_back(argTy);
        }
        auto typedArg = [&](size_t i) { return i < iArgTypes.size() ? iArgTypes[i] : nullptr; };
        // feature-12 批次 2（__MonoWrap 桥，2026-09-15）：出口 A —— Iterator 内建特化
        // 三处（map/filter/Iterator.from）的闭包实参若为 F 产物（__GcUClosure_N*，
        // 多态 operator()），无法满足运行时 CallableObj<U,T>* 形参（洞 B）→ 包桥。
        // 判据（实测钉死，见 scripts/f12_batch2_wrap_brief.md §4.4 探针）：
        //   ① 实参 SemType 为 FuncSemType 且 funcTypeHasOwnUnboundGeneric 为真
        //      ⟺ 该闭包走 F 路径（genGcUClosure）⟹ 产物必是 __GcUClosure_N*。
        //      ⚠️ **不可用文本前缀判据**：实测 iArgs[0] 为 "g.get()"（变量形态，
        //      不含 __GcUClosure_）或 IIFE 文本（不以 __GcUClosure_ 开头）。
        //   ② T（形参）= 源迭代器元素 C++ 类型（iteratorElemCppOf 从 objTy 的
        //      已物化 resolvedName 剥出）；取不到则不包（旧路径/报错兜底）。
        //   ③ U（返回）= 闭包返回类型物化；返回类型为闭包自身泛型名（如 identity
        //      形态 fun(T)->T）时 U = T。
        auto monoWrapArg = [&](size_t i, const std::string& expr) -> std::string {
            const SemType* at = typedArg(i);
            auto* fst = at ? dynamic_cast<const FuncSemType*>(at) : nullptr;
            if (!fst || !funcTypeHasOwnUnboundGeneric(fst, &c.tParams)) return expr;
            std::string tCpp = iteratorElemCppOf(e.object->inferredType, c);
            if (tCpp.empty()) return expr;
            std::string uCpp;
            if (auto* gt = dynamic_cast<const GenericSemType*>(fst->returnType.get())) {
                // 返回类型 = 闭包自身泛型（未绑定）→ 若是"返回即形参"（identity 形态）
                // 则 U = T；否则无法静态固化，不包桥（避免产出裸泛型名的坏 C++）。
                // 形参类型是否为【同一泛型名】（identity 形态 fun(T)->T）：
                // 比较 GenericSemType::name（toString() 带尖括号 "<T>"，不可用）
                bool isOwnParam = false;
                for (auto& p : fst->paramTypes) {
                    if (!p) continue;
                    if (auto* pg = dynamic_cast<const GenericSemType*>(p.get()))
                        if (pg->name == gt->name && pg->resolvedName.empty()) { isOwnParam = true; break; }
                }
                if (isOwnParam && !gt->resolvedName.empty()) isOwnParam = false;
                if (isOwnParam && gt->resolvedName.empty()) uCpp = tCpp;
            } else if (fst->returnType) {
                uCpp = C.typeSys->mapSemType(*fst->returnType);
                for (const auto& tp : c.tParams)
                    if (uCpp == tp) { uCpp.clear(); break; }
            }
            if (uCpp.empty()) return expr;
            std::string wrapped = genMonoWrap(expr, uCpp, tCpp);
            return wrapped.empty() ? expr : wrapped;
        };
        if (e.method == "from" && iArgs.size() == 1) {
            // FuncIter 无自动推导（T 与 F 无关联）：T 从闭包返回类型 Optional<T> 显式提取。
            // A2：显式 `-> Optional<string>` 注解物化为 GenericSemType{name=="Optional"}，
            // 与 OptionalSemType 统一经 optionalElemCppName 提取；真未知（确为 Optional
            // 但元素推不出）→ 防御性报错（不静默退 int32_t）。
            // 非 Optional 返回类型（如 `fun()->int`）保持既有 int32_t 兜底（Sema 侧同样
            // 落 int32_t、不报错），避免 CodeGen 与 Sema 判定不一致。
            std::string elem;
            bool retIsOptional = false;
            if (auto* ft = dynamic_cast<const FuncSemType*>(e.args[0]->inferredType)) {
                auto* rt = ft->returnType.get();
                retIsOptional = dynamic_cast<const OptionalSemType*>(rt)
                    || (dynamic_cast<const GenericSemType*>(rt)
                        && dynamic_cast<const GenericSemType*>(rt)->name == "Optional");
                if (retIsOptional) elem = C.typeSys->optionalElemCppName(rt, c);
            }
            if (retIsOptional && elem.empty()) {
                C.error(e, "cannot infer element type of closure return for 'Iterator.from'; "
                         "annotate the return type (e.g. fun () -> Optional<string>)");
                elem = "int32_t";  // 占位；driver 检测到 codegen 错误后不会调用 g++
            } else if (elem.empty()) {
                elem = "int32_t";  // 非 Optional 返回：既有兜底（与 Sema 一致）
            }
            return "aura_rt::make_iterator_from<" + elem + ">("
                + monoWrapArg(0, iArgs[0]) + ")";
        }
        if (e.method == "map" && iArgs.size() == 1) {
            std::string call = "aura_rt::make_map(" + obj + ", "
                + monoWrapArg(0, iArgs[0]) + ")";
            std::vector<std::pair<std::string, const SemType*>> gArgs;
            gArgs.emplace_back(obj, e.object->inferredType);
            gArgs.emplace_back(iArgs[0], typedArg(0));
            return genGcRootedArgs(gArgs, call, isCoroutine, c);
        }
        if (e.method == "filter" && iArgs.size() == 1) {
            std::string call = "aura_rt::make_filter(" + obj + ", "
                + monoWrapArg(0, iArgs[0]) + ")";
            std::vector<std::pair<std::string, const SemType*>> gArgs;
            gArgs.emplace_back(obj, e.object->inferredType);
            gArgs.emplace_back(iArgs[0], typedArg(0));
            return genGcRootedArgs(gArgs, call, isCoroutine, c);
        }
        if (e.method == "collect" && iArgs.empty()) {
            std::string call = "aura_rt::collect_all(" + obj + ")";
            std::vector<std::pair<std::string, const SemType*>> gArgs;
            gArgs.emplace_back(obj, e.object->inferredType);
            return genGcRootedArgs(gArgs, call, isCoroutine, c);
        }
        if (e.method == "next" && iArgs.empty()) {
            // 视图直接调用 next()：值视图 {nextFn, self} 的运行时方法（与 for-in
            // 循环体内 _it.get().next() 同入口，iterator.h Iterator<T>::next()）。
            // 返回 Optional<T>* 为 GC 堆对象，调用点 let/match 绑定会按类型走
            // GcRootHandle 保护，此处仅按 collect 惯例保护接收者视图 self。
            std::string call = obj + ".next()";
            std::vector<std::pair<std::string, const SemType*>> gArgs;
            gArgs.emplace_back(obj, e.object->inferredType);
            return genGcRootedArgs(gArgs, call, isCoroutine, c);
        }
    }

    // 判断是否是 io 调用
    bool isIoCall = false;
    if (auto* id = dynamic_cast<const Identifier*>(e.object.get())) {
        if (id->name == "io") isIoCall = true;
    }

    // feature-06（B3a）：闭包字段调用 b.f(args)（bug-13 形态：record 字段声明为函数
    // 类型，Sema 按方法调用推断）——字段 C++ 类型 = CallableObj 指针，须 invoke 接线：
    // b->f->invoke(b->f, args)。判定：receiver 为 record、method 名非其方法集成员、
    // 命中 RecordSemType 字段且字段声明类型为 FuncSemType。
    bool closureFieldCall = false;
    if (!isIoCall && e.object && e.object->inferredType) {
        if (auto* rs = dynamic_cast<const RecordSemType*>(e.object->inferredType)) {
            std::string recKey = rs->canonicalName;
            if (size_t lt = recKey.find('<'); lt != std::string::npos) recKey = recKey.substr(0, lt);
            // feature-24 批 5：方法存在性查 ModuleView（本地/导入统一；不再只查本地 recordMethods_）。
            if (bool isRealMethod = C.env->method(recKey, e.method) != nullptr; !isRealMethod) {
                for (const auto& [name, type] : rs->fields) {
                    if (name == e.method && type
                        && dynamic_cast<const FuncSemType*>(type.get())) {
                        closureFieldCall = true;
                        break;
                    }
                }
            }
        }
    }

    // bug-38：Io 方法 Path 形参 + 字符串实参 → aura_rt::path::new_ 包装（string→Path
    // 隐式转换）。内置 Io 方法参数 Sema 不做 isAssignable 检查（仅 inferExpr），字符串
    // 直传 Path 形参会生成 GcString* → 无法转 const Path& 坏 C++。包装后为 Path 值
    // （非 GC），以 nullptr 标记非堆使 genGcRootedArgs 不生成 GcRootHandle 包裹。
    // ---- bug-156：判据从「Io 方法」扩到「**builtin 模块函数**的 Path 形参」----
    //   反例（修复前）：`path.join("x", "y")` ⇒ 产物 `path::join(GcString*, GcString*)`，
    //   而 `runtime/builtin/path.h` 的 join 重载**首参恒为 `const Path&`**
    //   （`:93-105` 的四个 + `:119-127` 两个 GcString* 尾参版）⇒ g++ 无匹配重载。
    //   `path.*` 是 builtin **模块**函数，走 `::` 通路（genMethodCall 的 isNs 分支），
    //   不经过 Io 的判据 ⇒ bug-38 的包装从未覆盖它。
    //   判据与 Io 同源：查注册表的形参类型名；只包「形参 Path + 实参 string」的组合
    //   （`join(Path, string)` 的第二参、`join(Path, Path)` 的两个 Path、`path.new(string)`
    //   的 string 形参都不受影响 ⇒ 逐字节不变）。
    auto pathArgWrap = [&](size_t i, const std::string& expr, const SemType* argTy)
        -> std::pair<std::string, const SemType*> {
        bool isPathParam = false;
        if (isIoCall) {
            if (auto* entry = BuiltinRegistry::get().findMethod("Io", e.method,
                    static_cast<int>(e.args.size())); entry && i < entry->params.size() && entry->params[i].typeName == "Path")
                isPathParam = true;
        }
        if (!isPathParam) {
            // builtin 模块名/别名 → 真实模块名（`import path as p` 的 `p.join` 同样覆盖）
            if (auto* oid = dynamic_cast<const Identifier*>(e.object.get())) {
                std::string mod;
                for (const auto& imp : C.mod.imports_)
                    if (imp.isBuiltin && (imp.modName == oid->name || imp.alias == oid->name)) {
                        mod = imp.modName;
                        break;
                    }
                if (!mod.empty()) {
                    // ⚠️ findFunction 按「名字 + 实参个数」选条目：`path.join` 有两个 2 参重载
                    //   （`(Path, string)` / `(Path, Path)`），返回注册顺序第一个。这里只用它
                    //   **判定第 i 个形参是不是 Path**；对 `(Path, Path)` 的第 2 参，
                    //   实参类型是 Path（非 String）⇒ 下面的 String 判定不成立 ⇒ 不包装。
                    if (auto* fn = BuiltinRegistry::get().findFunction(mod + "." + e.method,
                            static_cast<int>(e.args.size()));
                        fn && i < fn->params.size() && fn->params[i].typeName == "Path")
                        isPathParam = true;
                }
            }
        }
        if (isPathParam) {
            if (auto* p = dynamic_cast<const PrimSemType*>(argTy))
                if (p->kind == PrimSemType::String)
                    return {"aura_rt::path::new_(" + expr + ")", nullptr};
        }
        return {expr, argTy};
    };

    // #io.sync = true 或非协程上下文：所有 IO 方法统一加 _sync 后缀，提前返回
    // 非协程上下文（如 try/catch 协程安全模式的 IIFE）不能用 co_await，必须走同步版本
    // bug-37：仅对「有 _sync 变体」的 Io 方法加后缀——file_exists/cwd（kSyncIoMethods，
    // 无异步版本）无 _sync 变体，须落到普通路径生成 io.xxx()（需在 isIoCall 前已判）。
    if (isIoCall && (C.mod.ioSync_ || !isCoroutine)
        && BuiltinRegistry::get().methodHasAsync("Io", e.method)) {
        std::vector<std::string> syncArgExprs;
        std::vector<std::pair<std::string, const SemType*>> syncArgs;
        for (size_t i = 0; i < e.args.size(); ++i) {
            auto [wexpr, wtype] =
                pathArgWrap(i, genExpr(*e.args[i], false, c), e.args[i]->inferredType);
            syncArgExprs.push_back(wexpr);
            syncArgs.emplace_back(wexpr, wtype);
        }
        std::ostringstream rawOss;
        rawOss << obj << "." << e.method << "_sync(";
        for (size_t i = 0; i < syncArgExprs.size(); ++i) {
            if (i > 0) rawOss << ", ";
            rawOss << "{" << i << "}";
        }
        rawOss << ")";
        return genGcRootedArgs(syncArgs, rawOss.str(), false, c);
    }

    // io.* 调用需要 co_await（仅对有异步版本的方法）
    bool needAwait = isIoCall && isCoroutine
                     && BuiltinRegistry::get().methodHasAsync("Io", e.method);

    // channel.send / channel.receive 需要 co_await（协程 channel 专用）
    // sync.ThreadChannel 的 send/receive 是阻塞调用，非协程 awaitable
    if (e.method == "send" || e.method == "receive") {
        // 协程 channel 判定：变量名（C.syms.channelVarNames_，let/构造跟踪）或 receiver 推断
        // 类型（GenericSemType "channel"，覆盖方法/函数参数等未进 C.syms.channelVarNames_ 的
        // channel）。sync.Channel 的 inferredType 是 "sync.Channel"，不匹配，不受影响。
        bool isCoroChannel = false;
        if (auto* id = dynamic_cast<const Identifier*>(e.object.get()))
            if (C.syms.channelVarNames_.contains(id->name)) isCoroChannel = true;
        if (!isCoroChannel && e.object->inferredType) {
            if (auto* g = dynamic_cast<const GenericSemType*>(e.object->inferredType))
                if (g->name == "channel") isCoroChannel = true;
        }
        if (isCoroChannel) {
            // bug-22：isSyncChannel 主判定改查 receiver inferredType（GenericSemType
            // "sync.Channel"，Sema 填充不受 IterVarGuard 屏蔽，覆盖 spawn 参数/字段/函数
            // 参数形态）；C.syms.gcRootTypes_ 查 "ThreadChannel" 仅作兜底（inferredType 缺失时）。
            // 主判定优先、兜底让位——根除嵌套 spawn + 混 channel 类型 + 同名的反向误判。
            std::string varName;
            if (auto* id = dynamic_cast<const Identifier*>(e.object.get()))
                varName = id->name;
            bool isSyncChannel = isSyncChannelType(
                e.object ? e.object->inferredType : nullptr, varName);
            if (!isSyncChannel)
                needAwait = needAwait || isCoroutine;
        }
    }

    // 用户自定义协程方法调用：receiver 类型（RecordSemType.canonicalName 截取 '<' 前，
    // 与声明侧 receiverType 对齐）+ 方法名查 coroutineFunctions_（键 = "ReceiverType.
    // methodName"）→ co_await。仅在当前协程上下文加（非协程上下文不能 co_await）。
    // 方法体内调用协程方法（self.xxx()）由 decideCoro 传播标为协程，故 isCoroutine 恒真。
    if (isCoroutine) {
        std::string recvKey;
        if (e.object->inferredType) {
            if (auto* r = dynamic_cast<const RecordSemType*>(e.object->inferredType)) {
                if (!r->canonicalName.empty()) {
                    recvKey = r->canonicalName;
                    size_t lt = recvKey.find('<');
                    if (lt != std::string::npos) recvKey = recvKey.substr(0, lt);
                }
            }
            // feature-12 批次 3 · 5.1b（2026-09-16）：接口视图接收者。
            // 接口方法调用点（n.get().work()，n: Named）的 receiver inferredType
            // 就是 InterfaceSemType —— 键 = 接口名，与声明侧
            //（methodDefaultArgs_/methodParamCppTypes_ 的 "接口名.methodName"）、第二遍
            // 协程登记（C.types.allIfaces_ 同键）同源。record 分支未命中时进入；
            // record 名与接口名不会重名 → 零误伤。
            else if (auto* is = dynamic_cast<const InterfaceSemType*>(e.object->inferredType)) {
                recvKey = is->name;
            }
            // 🔴 feature-20 批 3（报红 B3-5）：enum 接收者 —— 键 = enum 类型名，与声明侧
            //   `coroutineFunctions_`（`receiverType.methodName`）同源。漏掉 ⇒ enum 协程方法的
            //   调用点不 co_await ⇒ `bool b = <task<bool>>` 坏 C++（§4.7.5 验收对象 ⑦）。
            else if (auto* en = dynamic_cast<const EnumSemType*>(e.object->inferredType)) {
                recvKey = en->name;
            }
        }
        // feature-24 批 5（A1）：协程方法事实来自 summary（ModuleView；本地/导入统一）。
        if (!recvKey.empty() && C.env->isCoroutineMethod(recvKey, e.method))
            needAwait = true;
        // feature-24 批 5（A1）：跨模块命名空间函数（`lib.f()`）的协程事实 ——
        //   ModuleView 的 resolve 支持 alias/moduleName 前缀；旧表只收本地函数 ⇒ A1 缺口。
        if (!needAwait && recvKey.empty()) {
            if (auto* nsId = dynamic_cast<const Identifier*>(e.object.get())) {
                if (C.mod.importNsNames_.contains(nsId->name)
                    && C.env->isCoroutineFn(nsId->name + "." + e.method))
                    needAwait = true;
            }
        }
    }

    // feature-14 P2（§3.5 隐式 future）：**第二套独立 needAwait**（P2 Phase 0 §5.2
    // 实测的文档遗漏改造面）——方法调用必须与函数调用同步分流，否则「同步块内
    // 函数调用并行、方法调用串行」的语义分裂。
    //
    // ⚠️ 与本文件上面三处 needAwait 判据（Io 异步方法 / 协程 channel / 用户自定义
    //    协程方法）的关系：这里只统一做一次「块内延迟」的收口，不改判据本身。
    //    Io 异步方法与 channel 的 send/receive **不延迟**——它们不是「返回值被当值消费
    //    的协程调用」，而是内建挂起点（sync 块内若延迟就成了未消费的 task，语义错）。
    bool deferredBySyncBlock = false;
    if (needAwait && isCoroutine && isDeferredCoroutineCall(c) && !C.fn.forceCoroAwaitOnErrorProp_) {
        bool isBuiltinAsync = isIoCall
            && BuiltinRegistry::get().methodHasAsync("Io", e.method);
        bool isCoroChannel = false;
        if (e.method == "send" || e.method == "receive") {
            if (auto* cid = dynamic_cast<const Identifier*>(e.object.get()))
                if (C.syms.channelVarNames_.contains(cid->name)) isCoroChannel = true;
            if (!isCoroChannel && e.object->inferredType) {
                if (auto* g = dynamic_cast<const GenericSemType*>(e.object->inferredType))
                    if (g->name == "channel") isCoroChannel = true;
            }
        }
        deferredBySyncBlock = !isBuiltinAsync && !isCoroChannel;
    }
    std::string prefix = (needAwait && !deferredBySyncBlock) ? "co_await " : "";

    // 判断是命名空间限定下的构造调用：math.Pair(...) → math::Pair_ctor(...)
    // 检查条件：对象是导入的命名空间 + (方法名是本地注册的堆类型 或 以大写开头(跨模块类型))
    bool isNsCtor = false;
    // isNs：receiver 是导入的命名空间别名（如 path、io），不应作为表达式参与 GcRootedArgs 包装
    bool isNs = false;
    if (auto* id = dynamic_cast<const Identifier*>(e.object.get())) {
        if (C.mod.importNsNames_.contains(id->name)) {
            isNs = true;
            // A9（bugprone-branch-clone）：两个判据都只做 `isNsCtor = true` ⇒ 合并为 `||`。
            //   ① 本地注册的堆类型构造；② 跨模块类型：导入命名空间下的 PascalCase 调用视为构造函数。
            if ((C.types.registeredTypes_.contains(e.method) && C.types.registeredTypes_[e.method])
                || (!e.method.empty() && std::isupper(static_cast<unsigned char>(e.method[0])))) {
                isNsCtor = true;
            }
        }
    }

    std::string access = "->";  // 默认指针访问

    if (isNsCtor) {
        oss << prefix << obj << "::" << meta::AuraNames::safeName(e.method) << "_ctor";
        if (!C.fn.expectedTemplateArgs_.empty()) {
            oss << "<";
            for (size_t i = 0; i < C.fn.expectedTemplateArgs_.size(); ++i) {
                if (i > 0) oss << ", ";
                oss << C.fn.expectedTemplateArgs_[i];
            }
            oss << ">";
        }
        oss << "(";
    } else {
        // 判断对象是值类型（用 . ）还是指针类型（用 -> ）还是命名空间（用 ::）
        // 🔴 硬约束 (c)：enum 接收者（两形态都是值对象）恒用 `.`。
        //   原判定只认「裸 `Identifier` 且命中 `C.types.valueTypeVarNames_`」⇒ ① `ErrorCode.not_found.describe()`
        //   的 object 是 `MemberAccessExpr` ⇒ 落到兜底 `access = "->"`；② `Color.Red.hex()` 同理
        //   ⇒ 生成 `…->describe()` / `Color::Red->hex()` ⇒ 坏 C++。
        //   窄守卫 = `enumValueReceiver`（由 `enumReceiverOf` 置位，**仅 enum**；不放宽到所有 object）。
        // A9（bugprone-branch-clone）**有意保留**：下面有 6 个分支都写 `access = "."`，告警点名
        //   :556 / :564 两处。不合并的理由：每个分支对应一种**独立的语言形态**，注释要逐条挂在
        //   自己的判据上（enum 值 / Any 值 / 值类型变量 / 接口默认方法 receiver 的视图值拷贝 /
        //   视图字段 / 值类型链式表达式）。合并成 `a || b || …` 后注释只能堆在一起，且
        //   `::`/`.`/`->` 三种访问符会混在一条巨型条件里 —— 为消告警牺牲可读性不值。
        //   （行为等价性：全部是「同一赋值」的并列判定，顺序无关。）
        if (enumValueReceiver) {
            access = ".";
        } else if (anyValueReceiver) {
            // T3：Any 接收者（值语义结构体；A1 局部已在上方装箱成 Any 值）⇒ `.`
            access = ".";
        } else if (auto* id = dynamic_cast<const Identifier*>(e.object.get())) {
            if (C.mod.importNsNames_.contains(id->name)) {
                access = "::";
            } else if (C.types.valueTypeVarNames_.contains(id->name)) {
                access = ".";
            } else if (id->name == c.receiverName && receiverMapsToViewValue(c)) {
                // feature-12 批次 3（5.1）：接口默认方法 receiver —— genIdentifier
                // 产出的是 `_self_root.get()`（栈上视图【值】拷贝），成员访问用 `.`
                //（视图是值类型，C++ 不允许 ->）。与 genIdentifier 同源判定
                //（receiverMapsToViewValue：闭包句柄形态恒为指针，此处已排除）。
                access = ".";
            } else {
                access = "->";
            }
        } else if (e.object->inferredType && isIfaceView(e.object->inferredType)) {
            // #3：对象是视图值（接口视图字段 r.s / Iterator 字段 / 条件表达式结果等）
            // → 用 . 访问（视图是值类型，C++ 不允许 ->；视图字段的接口方法调用）
            access = ".";
        } else if (isValueSemType(e.object->inferredType)) {
            // T4：非裸 Identifier 的**值类型**接收者（链式表达式）⇒ `.`
            // 例：`reflect.type("Pt").unwrap().name()` 的 unwrap() 返回 Type 值；
            //     `reflect.type_of(x).name()` 返回 Type 值。堆接收者（record / 列表 /
            //     Optional / 已物化泛型）不命中本判据 ⇒ 保持 `->` 零回归。
            access = ".";
        } else {
            access = "->";
        }
        std::string fieldName = meta::AuraNames::safeName(e.method);
        if (closureFieldCall) {
            // feature-06（B3a）：闭包字段调用 → obj->f->invoke(obj->f, args)
            std::string m = obj + access + fieldName;
            oss << prefix << m << "->invoke(" << m << ", ";
        } else {
            oss << prefix << obj << access << fieldName << "(";
        }
    }
    // C5.3: 方法默认参数补齐（键 = ReceiverType.methodName）
    // recvTypeKey 从 receiver 的 inferredType 推导：
    //   string → "string"、Array<T> → "[T]"、泛型 T → g->name、自定义类型 → canonicalName
    std::string recvTypeKey;
    if (e.object->inferredType) {
        if (auto* p = dynamic_cast<const PrimSemType*>(e.object->inferredType)) {
            if (p->kind == PrimSemType::String) recvTypeKey = "string";
        } else if (dynamic_cast<const ListSemType*>(e.object->inferredType)) {
            recvTypeKey = "[T]";
        } else if (auto* g = dynamic_cast<const GenericSemType*>(e.object->inferredType)) {
            recvTypeKey = g->name;
        } else if (auto* r = dynamic_cast<const RecordSemType*>(e.object->inferredType)) {
            if (!r->canonicalName.empty()) recvTypeKey = r->canonicalName;
        } else if (auto* is = dynamic_cast<const InterfaceSemType*>(e.object->inferredType)) {
            // G3：接口视图接收者（s.put(...)，s: Stringer 视图）→ 键 = 接口名，
            // 与 genInterfaceDecl 注册的 methodInterfaceParams_/"接口名.methodName"
            // 同键（methodDefaultArgs_/methodParamCppTypes_ 亦然）。此前视图接收者
            // recvTypeKey 恒空，接口方法实参转换/默认参数/装箱全部查表不命中。
            recvTypeKey = is->name;
        }
    }
    // M2：方法默认参数查询键 = 声明侧 receiver 名（与 methodDefaultArgs_ 注册键
    // decl.receiverType + "." + decl.name 一致）。泛型 record 实例化的 canonicalName
    // 含类型实参（如 "Box<int32_t>"）→ 截取 '<' 前为声明名 "Box"；非泛型 canonicalName
    // 无 '<' 原样。仅 methodDefaultArgs_（默认参数补全）使用；装箱/接口参数查表仍用
    // 原 recvTypeKey（形参 C++ 类型含未绑定泛型名 T，无法在调用点直接实例化装箱）。
    std::string methodDefKey = recvTypeKey;
    {
        size_t lt = methodDefKey.find('<');
        if (lt != std::string::npos) methodDefKey = methodDefKey.substr(0, lt);
    }
    // 先收集参数表达式（保持参数顺序：前面的实参 + 尾部的默认参数）
    std::vector<std::string> mArgExprs;
    // G1：方法/接口方法形参 Optional/Union 装箱（键 = recvTypeKey + "." + method，与
    // methodDefaultArgs_ 同机制；record 方法由 genMethodDecl 注册、接口视图方法由
    // genInterfaceDecl 注册）。b.use({..}) / s.put({..}) / Box2({..} ctor 走 genCallExpr
    // isCtor 分支，不在此）→ 裸 record/值/列表直传 Optional/Union 方法形参时装箱。
    // bug-05：泛型 record 方法（recvTypeKey 为实例化 canonicalName，含 '<'）时注册键为
    // 声明名（DeclFun.cpp methodParamCppTypes_ 注册键 = decl.receiverType + "." + decl.name，
    // receiverType 无 <>）→ 原键 "Box<int32_t>.pick" 永不命中。原键未命中且 recvTypeKey
    // 含 '<' 时 fallback methodDefKey（截 '<' 前）+ "." + method 查声明侧表（与
    // methodDefaultArgs_ 的 methodDefKey 先例同键归一化）。「原键未命中才 fallback」
    // 保留非泛型路径零改动。mpInstFallback 标记命中是否经 fallback（泛型路径），供
    // 下方装箱前对形参 C++ 类型做调用点实例化（形参含裸泛型名 T）。
    // feature-24 批 5（B8）：方法/构造器形参 C++ 类型改由 env 即时算（MethodFact 的
    //   typeAst + 既有 mapType，逐字同旧表；内置接口回退 BuiltinRegistry）。
    //   泛型 receiver（recvTypeKey 含 '<'）时形参含裸泛型名，装箱前需实例化。
    auto methodParamsCpp = C.env->methodParamCppTypes(recvTypeKey, e.method);
    bool mpInstFallback = recvTypeKey.find('<') != std::string::npos && !methodParamsCpp.empty();
    if (methodParamsCpp.empty() && recvTypeKey.find('<') != std::string::npos) {
        methodParamsCpp = C.env->methodParamCppTypes(methodDefKey, e.method);
        mpInstFallback = !methodParamsCpp.empty();
    }
    // G3：方法/接口方法接口参数（record 实参直传接口视图形参 → record→view）。
    // feature-24 批 5（A4）：改由 env 统一查询（ifaceSpelling 优先 + 内置泛型接口
    //   typeAst 回退；本地/导入方法统一）；泛型 receiver 同法 methodDefKey 归一化查询。
    auto methodIfaceParams = C.env->methodIfaceParams(recvTypeKey, e.method);
    if (methodIfaceParams.empty()
        && recvTypeKey.find('<') != std::string::npos)
        methodIfaceParams = C.env->methodIfaceParams(methodDefKey, e.method);
    // G3：被 record→view 转换的实参 idx → 视图类型标记（genGcRootedArgs 据此走
    // 视图值分支，不生成 GcRootHandle<视图> 坏根；见 makeIfaceViewMarker）。
    std::map<size_t, std::unique_ptr<SemType>> viewArgTypes;
    // bug-159（**别名形态**）：`lib.use_show(a)` 走本函数而不是 `genCallExpr`
    //   ⇒ 跨模块函数的接口形参在这里必须另行取到。feature-24 批 5：改查 ModuleView
    //   的函数事实 + 同一 ifaceParamsOf 判据（ifaceSpelling + 内置泛型接口回退）。
    std::vector<std::pair<size_t, std::string>> nsFuncIfaceParams;
    if (isNs && methodIfaceParams.empty()) {
        if (auto* nsId = dynamic_cast<const Identifier*>(e.object.get())) {
            const meta::FuncFact* ff = C.env->funcFact(nsId->name + "." + e.method);
            if (ff) nsFuncIfaceParams = C.env->ifaceParamsOf(ff->sig);
        }
    }
    // 统一消费面：方法表条目 与 跨模块函数导出条目 走**同一套**装箱逻辑
    const std::vector<std::pair<size_t, std::string>>* ifaceParams =
        !methodIfaceParams.empty()           ? &methodIfaceParams
      : (!nsFuncIfaceParams.empty()          ? &nsFuncIfaceParams
                                             : nullptr);
    // feature-21 P8 补批（s2-fix1 T1）：被 genAnyParamBoxing 装箱成 `aura_rt::reflect::Any`
    // **值**（非指针）的实参 idx —— mArgType 对这些位返回 nullptr（非堆），否则
    // genGcRootedArgs 会生成 GcRootHandle<Any>（ptr_ref_ 指向 Any::type_ ⇒ 坏根）。
    std::set<size_t> anyValueArgs;
    // #48：跨模块（isNs）调用的泛型形参物化映射（{T:"int32_t"}）——依赖模块 exports
    // 的形参 SemType 若为物化 GenericSemType{Optional, resolvedName="aura_rt::Optional<T>"}，
    // mapSemType 直接输出含裸 T 的 C++ 串 → 装箱 make_optional<T> 坏 C++（跨模块无
    // fnParamCppTypes_/targValues 值源，只能从实参剥壳物化）。惰性收集一次供全循环使用。
    std::map<std::string, std::string> cmMat;
    if (isNs) {
        if (auto* id = dynamic_cast<const Identifier*>(e.object.get())) {
            // feature-24 批 5（A4）：形参 SemType 改从 summary FuncFact 取。
            if (const meta::FuncFact* ff = C.env->funcFact(id->name + "." + e.method)) {
                std::vector<const SemType*> psts;
                psts.reserve(ff->sig.params.size());
                for (const auto& p : ff->sig.params) psts.push_back(p.type.get());
                collectDefaultArgGenericMapFromSemTypes(psts, e.args, cmMat, c);
            }
        }
    }
    // ============================================================
    // bug-165（2026-12-13，外审 BUG-M）：内置方法形参按**引用**收时的实参调适
    //
    // 现象：`runtime/builtin/string.h:54` 是 `GcString* concat(const GcString& other) const`，
    //   而 CodeGen 发 `_a0_0->concat(_a0_1)`（`_a0_1` 是 `GcString*`）
    //   ⇒ g++ `cannot convert 'aura_rt::GcString*' to 'const aura_rt::GcString&'`。
    // 根因：内置方法的实参发射约定只有「GC 指针直传」一种，没有「按 C++ 形参种类调适」。
    // 修法（Lead 裁定）：**不在 CodeGen 里按方法名打特例**，而是从声明处单源取形态——
    //   BuiltinRegistry 的 ParamInfo.cppDecl（`string.concat` 的注册行标注了
    //   `"const aura_rt::GcString&"`）⇒ 末尾是 `&` 即按引用解引用实参。
    // 为什么必须查表而不是「string 实参一律解引用」：同一份 runtime 里
    //   `GcString* append(const GcString* other)` 是**指针**形参（原样直传才对），
    //   两者只能靠声明区分。实测 `append` 在 concat 修好后照旧正常工作。
    // 影响面（已 grep 全 runtime/builtin）：语言可及的内置方法里「引用形参 + GC 指针
    //   实参」只有 concat 这一处；`Path` 系的 `const Path&` 是值类型（走既有
    //   pathArgWrap / bug-38 的 string→Path 包装，不受本规则影响）。
    // ============================================================
    const BuiltinMethod* builtinMethodEntry = nullptr;
    if (!isNs && !isNsCtor && e.object && e.object->inferredType) {
        std::string typeKey;
        if (auto* p = dynamic_cast<const PrimSemType*>(e.object->inferredType)) {
            if (p->kind == PrimSemType::String) typeKey = "string";
        } else if (dynamic_cast<const ListSemType*>(e.object->inferredType)) {
            typeKey = "[T]";
        } else if (auto* g = dynamic_cast<const GenericSemType*>(e.object->inferredType)) {
            if (BuiltinRegistry::get().findType(g->name)) typeKey = g->name;
        } else if (dynamic_cast<const AnySemType*>(e.object->inferredType)) {
            typeKey = "Any";
        }
        if (!typeKey.empty())
            builtinMethodEntry = BuiltinRegistry::get().findMethod(
                typeKey, e.method, static_cast<int>(e.args.size()));
    }
    // ============================================================
    // feature-24 批 5（A3）：默认参数统一来源 + 声明事实（方法/构造器/跨模块函数）
    //   · 方法：C.env->method（本地/导入方法同一出口；泛型 receiver 直接 resolveTypeName 剥壳）
    //   · 构造器：C.env->view()->ctor（本地/导入构造器；`lib.Pt(3)` 的 isNsCtor 也支持）
    //   · 跨模块函数（isNs 且非 ctor）：C.env->funcFact
    //   删除「跨模块 ctor v1 不支持」；`methodDefaultArgs_`/`crossDefaults_` 旧表退役。
    // ============================================================
    std::vector<const ASTNode*> defaults;
    const meta::MethodFact* methodFact = nullptr;
    const meta::FuncFact* nsFuncFact = nullptr;
    auto collectDefaults = [&](const meta::CallableFact& sig) {
        defaults.clear();
        defaults.reserve(sig.params.size());
        for (const auto& p : sig.params) defaults.push_back(p.defaultExpr);
    };
    if (isNs) {
        if (auto* nsId = dynamic_cast<const Identifier*>(e.object.get())) {
            const std::string nsKey = nsId->name + "." + e.method;
            if (isNsCtor) {
                methodFact = C.env->view() ? C.env->view()->ctor(nsKey) : nullptr;
                if (methodFact) collectDefaults(methodFact->sig);
            } else {
                nsFuncFact = C.env->funcFact(nsKey);
                if (nsFuncFact) collectDefaults(nsFuncFact->sig);
            }
        }
    } else {
        methodFact = C.env->method(recvTypeKey, e.method);
        if (!methodFact && recvTypeKey.find('<') != std::string::npos)
            methodFact = C.env->method(methodDefKey, e.method);
        if (methodFact) collectDefaults(methodFact->sig);
    }
    for (size_t i = 0; i < e.args.size(); ++i) {
        std::string marg = genExpr(*e.args[i], isCoroutine, c);
        // G3：接口参数转换——record 实参直传接口视图形参 → genRecordToViewIIFE
        // （gcConstruct 适配器 + ::view，与 genCallExpr fnInterfaceParams_ 同构）。
        // 视图变量实参（InterfaceSemType）透传不二次包装；Optional/Union 形参
        // （paramCpp 非直连接口名，未注册进 methodInterfaceParams_）不在此处理。
        if (ifaceParams) {
            for (const auto& [idx, ifaceName] : *ifaceParams) {
                if (idx == i) {
                    const SemType* argTy = e.args[i]->inferredType;
                    if (argTy && dynamic_cast<const InterfaceSemType*>(argTy)) {
                        // 视图变量透传：不包装
                    } else if (auto* rt = dynamic_cast<const RecordSemType*>(argTy)) {
                        if (!rt->canonicalName.empty()) {
                            marg = C.typeSys->genRecordToViewIIFE(marg, rt->canonicalName, ifaceName);
                            viewArgTypes[i] = makeIfaceViewMarker(ifaceName);
                        }
                    }
                    break;
                }
            }
        }
        // 批 E（E1，BUG-2，2026-12-15）：内置 `[T]` 方法的**元素形参**（append(value) /
        //   insert(idx, value) 的 T 位）—— 列表元素是接口视图时，record 实参必须
        //   record→view 物化（与 genListExpr 的 #7 分支同一个 genRecordToViewIIFE 单元）。
        //   修前直传 record 指针 ⇒ `Array<Shape>::append(Sq*)` 坏 C++：
        //   `cannot convert 'Sq*' to 'Shape'`。视图实参（InterfaceSemType）不在此分支
        //   （RecordSemType 判据不命中）⇒ 透传不二次包装。
        if (builtinMethodEntry && !isNs && !isNsCtor
            && i < builtinMethodEntry->params.size()
            && builtinMethodEntry->params[i].typeName == "T"
            && e.object && e.object->inferredType) {
            if (auto* ls = dynamic_cast<const ListSemType*>(e.object->inferredType);
                ls && ls->elementType) {
                const std::string viewCpp = C.typeSys->mapSemType(*ls->elementType);
                if (C.typeSys->isIfaceViewTypeName(viewCpp)) {
                    if (auto* rt = dynamic_cast<const RecordSemType*>(e.args[i]->inferredType);
                        rt && !rt->canonicalName.empty()) {
                        marg = C.typeSys->genRecordToViewIIFE(marg, rt->canonicalName, viewCpp);
                        viewArgTypes[i] = makeIfaceViewMarker(viewCpp);
                    }
                }
            } else if (const std::string elemCpp =
                           C.typeSys->channelElemCppName(e.object->inferredType);
                       !elemCpp.empty()) {
                // N-08（FC4-6）：`channel<接口视图>` 的 send 实参 —— 与 `[T]` 元素/接口形参
                //   同一 genRecordToViewIIFE 单元：record 实参先转接口视图再传给
                //   `Channel<View>::send(View)`；视图实参（InterfaceSemType）透传不二次包装。
                if (C.typeSys->isIfaceViewTypeName(elemCpp)) {
                    if (auto* rt = dynamic_cast<const RecordSemType*>(e.args[i]->inferredType);
                        rt && !rt->canonicalName.empty()) {
                        marg = C.typeSys->genRecordToViewIIFE(marg, rt->canonicalName, elemCpp);
                        viewArgTypes[i] = makeIfaceViewMarker(elemCpp);
                    }
                } else {
                    // N-09（FC4-6）：`channel<union>` 的 send 实参 —— 元素 C++ 类型即
                    //   `aura_rt::Variant<...>*`，复用 genParamBoxing 的既有 union boxing
                    //   （与 union 形参位同源；已 Union 值由 genUnionBoxingImpl 直通）。
                    const std::string boxed = genParamBoxing(elemCpp, *e.args[i], isCoroutine, c);
                    if (!boxed.empty()) marg = boxed;
                }
            }
        }
        // feature-06（阶段 B）：方法 FunctionType 形参回调（C.syms.methodCallbackParams_ 消费）——
        // 闭包实参已是 CallableObj 基指针（新路径产物/根化值），方法模板形参
        // CallableObj<U,U>* 由 g++ 从实参静态类型推导——旧 std::function 包装退役
        //（bug-07 双分支单路径化；表保留作函数类型形参标记）。
        auto mcbIt = C.syms.methodCallbackParams_.find(methodDefKey + "." + e.method);
        if (mcbIt != C.syms.methodCallbackParams_.end()) {
            for (auto& [idx, ftStr] : mcbIt->second) {
                if (idx == i) {
                    (void)ftStr;   // 透传（旧路径 lambda 值形态阶段 C 再评估）
                    break;
                }
            }
        }
        // feature-06（阶段 B）：跨模块函数（isNs）FunctionType 形参回调——同款单路径
        // 化：闭包实参已是 CallableObj 基指针，形参（跨模块函数 C++ 侧同为
        // CallableObj<...>*）由 g++ 推导——旧 std::function 包装删除（mapSemTypeKeepGeneric
        // 现亦输出 CallableObj 形态，保持含外层模板参数原串直传即可）。
        if (isNs) {
            // feature-24 批 5（A4）：跨模块函数形参 SemType 改从 summary FuncFact 取
            //   （不再查旧表 crossModuleParamSemTypes_；内置 .aurai 函数仍走下方注册表分支）。
            if (nsFuncFact && i < nsFuncFact->sig.params.size()) {
                        const SemType* formal = nsFuncFact->sig.params[i].type.get();
                        // A9（bugprone-branch-clone）：下面两支原本都是「只写注释、不动 marg」
                        // 的空体 ⇒ 合并为一次判定（声明侧语义仍各自保留在注释里）。
                        if (!formal || dynamic_cast<const FuncSemType*>(formal)) {
                            // 不动 marg：① 形参 SemType 缺失（防御，正常不会发生）；
                            // ② FunctionType 形参 = 直传（实参 CallableObj 基指针/旧路径
                            //   lambda——lambda 值无法向 CallableObj 形参推导，属旧路径残留，
                            //   阶段 C 评估）
                        } else if (semTypeIsConcrete(formal) || !cmMat.empty()) {
                            // bug-06 附注 3：跨模块 Optional/Union 形参装箱（mArgExprs 装箱
                            // 的 mpIt 查 methodParamCppTypes_ 对 isNs 调用不命中 → 跨模块函数
                            // Optional 形参 + 裸值实参坏 C++）。用形参 SemType（依赖模块 exports
                            // 的 SymParam.type）mapSemType 得 C++ 类型后复用 genParamBoxing。
                            // #48：物化 GenericSemType{Optional}（显式 `o: Optional<T>` 注解，
                            // resolvedName="aura_rt::Optional<T>"）被 semTypeIsConcrete 判 true
                            // → mapSemType 输出含裸 T 串 → make_optional<T> 坏 C++ → 装箱前
                            // 按 cmMat（实参剥壳物化结果）裸词替换（T→int32_t）。mapSemType
                            // 兜底 "auto" 时 containsBareToken 不命中 → genParamBoxing 返回空
                            // → marg 不变（review 预判 B 防御链闭合）。
                            std::string paramCpp = C.typeSys->mapSemType(*formal);
                            bool boxable = true;
                            if (!cmMat.empty()) {
                                for (auto& [g, cpp] : cmMat)
                                    if (containsBareToken(paramCpp, g))
                                        paramCpp = replaceBareToken(std::move(paramCpp), g, cpp);
                                // 防御：替换后仍含 cmMat 键裸词（物化不全）→ 不装箱
                                // （该路径 Sema 已报 cannot infer，driver 不调 g++）
                                for (const auto& g : cmMat | std::views::keys)
                                    if (containsBareToken(paramCpp, g)) { boxable = false; break; }
                            }
                            if (boxable) {
                                // feature-21 P8 补批（s2-fix1 T1）：跨模块（isNs）函数的标量
                                // Any 形参（`import reflect` 后 `reflect.type_of(5)`）→ 实参位
                                // 装箱（genAnyBoxing 唯一通道，change.md §2.8 ①）。
                                if (paramCpp == "aura_rt::reflect::Any") {
                                    std::string anyBoxed = genAnyParamBoxing(
                                        paramCpp, *e.args[i], marg, c);
                                    if (!anyBoxed.empty()) marg = anyBoxed;
                                    // 标量 Any 形参 ⇒ Any 值实参 ⇒ 非堆（mArgType → nullptr）
                                    if (!anyBoxed.empty()
                                        || dynamic_cast<const AnySemType*>(e.args[i]->inferredType))
                                        anyValueArgs.insert(i);
                                    boxable = false;
                                }
                                // feature-21 P8 补批（s2-fix1 T3）：跨模块 `[Any]` 形参
                                // （`reflect.invoke(e, [1, 2])`）→ 列表字面量元素逐位装箱。
                                if (boxable
                                    && paramCpp == "aura_rt::Array<aura_rt::reflect::Any>*") {
                                    if (auto* listArg = dynamic_cast<const ListExpr*>(e.args[i].get())) {
                                        std::string anyList = genAnyElemListExpr(*listArg, isCoroutine, c);
                                        if (!anyList.empty()) marg = anyList;
                                    }
                                    boxable = false;
                                }
                            }
                            if (boxable) {
                                std::string boxed = genParamBoxing(
                                    paramCpp, *e.args[i], isCoroutine, c);
                                if (!boxed.empty()) marg = boxed;
                            }
                        }
            }
            // feature-21 P8 补批（s2-fix1 T1/T3）：**内置 .aurai 桥接函数**的 Any 形参位
            // （`import reflect` 后的 `reflect.type_of(5)` / `reflect.invoke(e, [1, 2])`）。
            // 这条路径没有跨模块 SemType 表（crossModuleParamSemTypes_ 只收导入模块的
            // exports，.aurai 桥接不在其中）⇒ 唯一可用信号是 BuiltinRegistry 的声明级
            // 形参类型名（typeExprToName："Any" / "[Any]"，见 BuiltinRegistry.h:395-404）。
            if (auto* id = dynamic_cast<const Identifier*>(e.object.get())) {
                if (const auto* bfn = BuiltinRegistry::get().findFunction(
                        id->name + "." + e.method, static_cast<int>(e.args.size()));
                    bfn && i < bfn->params.size()) {
                    const std::string& ptn = bfn->params[i].typeName;
                    if (ptn == "Any") {
                        std::string anyBoxed = genAnyParamBoxing(
                            "aura_rt::reflect::Any", *e.args[i], marg, c);
                        if (!anyBoxed.empty()) marg = anyBoxed;
                        // 标量 Any 形参 ⇒ Any 值实参 ⇒ 非堆（mArgType → nullptr）
                        if (!anyBoxed.empty()
                            || dynamic_cast<const AnySemType*>(e.args[i]->inferredType))
                            anyValueArgs.insert(i);
                    } else if (ptn == "[Any]") {
                        if (auto* listArg = dynamic_cast<const ListExpr*>(e.args[i].get())) {
                            std::string anyList = genAnyElemListExpr(*listArg, isCoroutine, c);
                            if (!anyList.empty()) marg = anyList;
                        }
                    }
                }
            }
        }
        if (i < methodParamsCpp.size()) {
            // bug-05：泛型 receiver 方法 → 形参 C++ 类型含裸泛型名（Optional<T> 的 T），
            // 调用点非模板作用域须先实例化再装箱（否则 make_optional<T> 泄漏坏 C++）。
            std::string pCpp = mpInstFallback
                ? instantiateMethodParamCpp(methodDefKey, methodParamsCpp[i], recvTypeKey)
                : methodParamsCpp[i];
            // feature-21 P8 补批（s2-fix1 T1/T2）：方法形参是标量 Any → 实参位装箱
            // （`type Box { … fun put(x: Any) }` / `b.put(5)`）。方法形参 C++ 类型表
            // methodParamCppTypes_ 已存在（DeclFun.cpp:431-440 在 A 遍注册）⇒ 直接复用。
            if (pCpp == "aura_rt::reflect::Any") {
                std::string anyBoxed = genAnyParamBoxing(pCpp, *e.args[i], marg, c);
                if (!anyBoxed.empty()) marg = anyBoxed;
                // 形参是标量 Any ⇒ 实参求值结果是 Any **值**（装箱结果 / 透传的 Any 变量）
                // ⇒ 登记为非堆（mArgType 对这些位返回 nullptr，防 GcRootHandle<Any> 坏根）
                if (!anyBoxed.empty()
                    || dynamic_cast<const AnySemType*>(e.args[i]->inferredType))
                    anyValueArgs.insert(i);
            } else if (pCpp == "aura_rt::Array<aura_rt::reflect::Any>*") {
                // 方法形参 `[Any]` + 列表字面量 → 元素装箱（与 T1 同通道）
                if (auto* listArg = dynamic_cast<const ListExpr*>(e.args[i].get())) {
                    std::string anyList = genAnyElemListExpr(*listArg, isCoroutine, c);
                    if (!anyList.empty()) marg = anyList;
                }
            } else {
                std::string boxed = genParamBoxing(pCpp, *e.args[i], isCoroutine, c);
                if (!boxed.empty()) marg = boxed;
            }
        }
        // ============================================================
        // bug-174（feature-21 P8 **A4「所有能推断的类型都在使用点装箱」**）
        //   现象：`let d: [Any] = []`（元素动态 Any ⇒ C++ `Array<aura_rt::reflect::Any>`）
        //         后 `d.append(5)` 生成 `d->append(5)` ⇒ g++ `cannot convert 'const int'
        //         to 'aura_rt::reflect::Any'`。
        //   根因：A1/A3 只保证**声明点**装/替换；`append` 的元素位是**使用点**，属 A4。
        //         既有的使用点装箱通道（genAnyParamBoxing）只挂在用户方法与跨模块函数上，
        //         内置方法（.aurai 的 `[T].append(T)`）没有接入。
        //   修法：接收者静态类型是 `[Any]` 且元素是**动态 Any**（inner 空 —— inner 非空
        //         表示 A1 已把元素替换成具体类型/Variant，不能装成 Any）时，
        //         且该内置方法的这一位形参是元素占位 `"T"`（排除 `map(f)`/`sort(cmp)`
        //         等非元素位，它们由既有回调/闭包通道处理）⇒ 复用 genAnyParamBoxing。
        //   装箱发射复用唯一通道（genAnyBoxing，含 P0-8 登记），不另写一份。
        //   ⚠️ 不碰 `let a: [Any] = [21]` 的字面量特化（那是 A1 设计，见
        //      genAnyElemListExpr 头注释），本处只管**方法实参**位。
        if (builtinMethodEntry && !isNs && !isNsCtor
            && i < builtinMethodEntry->params.size()
            && builtinMethodEntry->params[i].typeName == "T") {
            if (auto* ls = dynamic_cast<const ListSemType*>(e.object->inferredType)) {
                if (auto* ea = dynamic_cast<const AnySemType*>(ls->elementType.get());
                    ea && !ea->inner) {
                    std::string anyBoxed = genAnyParamBoxing(
                        "aura_rt::reflect::Any", *e.args[i], marg, c);
                    if (!anyBoxed.empty()) {
                        marg = anyBoxed;
                        // 装箱结果是 Any **值**（非堆）⇒ mArgType 该位返回 nullptr，
                        // 否则 genGcRootedArgs 会生成 GcRootHandle<Any>（ptr_ref_ 指向
                        // Any::type_ ⇒ 坏根，与 :720 注释同一坑）。
                        anyValueArgs.insert(i);
                    }
                }
            }
        }
        mArgExprs.push_back(marg);
    }
    // ============================================================
    // feature-24 批 5（A3）：方法/构造器/跨模块函数默认参数统一补齐
    //   （`defaults` 已在参数循环前由 env 查询得到；删「跨模块 ctor v1 不支持」；
    //    `methodDefaultArgs_` / `crossDefaults_` 旧表退役）。
    // ============================================================
    if (!defaults.empty() && e.args.size() < defaults.size()) {
        // bug-06（跨模块函数默认参数闭包物化，保留）：从形参 SemType + 调用点实参推导
        //   泛型绑定，作用域化设置 C.syms.defaultArgMaterializedTypes_。
        std::map<std::string, std::string> materialized;
        std::map<std::string, std::string> savedMat;
        bool hasFunDefault = false;
        for (size_t k = e.args.size(); k < defaults.size(); ++k)
            if (defaults[k] && dynamic_cast<const FunExpr*>(defaults[k])) {
                hasFunDefault = true; break;
            }
        if (hasFunDefault && nsFuncFact) {
            std::vector<const SemType*> psts;
            psts.reserve(nsFuncFact->sig.params.size());
            for (const auto& p : nsFuncFact->sig.params) psts.push_back(p.type.get());
            collectDefaultArgGenericMapFromSemTypes(psts, e.args, materialized, c);
            if (!materialized.empty()) {
                savedMat = C.syms.defaultArgMaterializedTypes_;
                C.syms.defaultArgMaterializedTypes_ = materialized;
            }
        }
        for (size_t k = e.args.size(); k < defaults.size(); ++k) {
            if (!defaults[k]) continue;
            // feature-12 批次 2（__MonoWrap 桥，2026-09-15）：出口 B —— 方法/构造器
            // 默认参数闭包若走 F 路径（产物含 __GcUClosure_N），而形参期望类型是
            // CallableObj<U,T>*（单态槽契约）→ 无法直接装载（洞 B）→ 包桥。
            // 判据：① 产物文本含 "__GcUClosure_"；② 形参 C++ 类型（经
            // instantiateMethodParamCpp 在调用点实例化后）以 "aura_rt::CallableObj<" 开头。
            std::string de = genExpr(*defaults[k], isCoroutine, c);
            // bug-06（跨模块函数默认值）：形参 FuncSemType + 物化映射非空 ⇒ 包 CallableObj
            //   基指针转型（与批 4 前行为逐字一致；局部方法不走此分支）。
            if (!materialized.empty() && nsFuncFact && k < nsFuncFact->sig.params.size()
                && dynamic_cast<const FuncSemType*>(nsFuncFact->sig.params[k].type.get()))
                de = C.typeSys->mapSemType(*nsFuncFact->sig.params[k].type.get()) + "(" + de + ")";
            if (de.find("__GcUClosure_") != std::string::npos) {
                std::string pCpp;
                if (methodFact && k < methodFact->sig.params.size()) {
                    const auto& p = methodFact->sig.params[k];
                    if (p.typeAst) pCpp = C.typeSys->mapType(*p.typeAst);
                    if (!pCpp.empty() && !isNs && !isNsCtor
                        && recvTypeKey.find('<') != std::string::npos
                        && methodFact->sig.name == e.method)
                        pCpp = instantiateMethodParamCpp(methodDefKey, pCpp, recvTypeKey);
                }
                static const std::string kCb = "aura_rt::CallableObj<";
                if (pCpp.rfind(kCb, 0) == 0 && pCpp.size() > kCb.size() + 1
                    && pCpp.back() == '*') {
                    // 深度感知分割 "U, T"（逗号在 <...> 内时不切）
                    std::string inner = pCpp.substr(kCb.size(),
                        pCpp.size() - kCb.size() - 2);
                    std::vector<std::string> cargs;
                    {
                        std::string cur;
                        int depth = 0;
                        for (char c : inner) {
                            if (c == '<') ++depth;
                            else if (c == '>') --depth;
                            if (c == ',' && depth == 0) { cargs.push_back(cur); cur.clear(); }
                            else cur += c;
                        }
                        cargs.push_back(cur);
                        for (auto& a : cargs) {
                            while (!a.empty() && a.front() == ' ') a.erase(a.begin());
                            while (!a.empty() && a.back() == ' ') a.pop_back();
                        }
                    }
                    if (cargs.size() == 2 && !cargs[0].empty() && !cargs[1].empty()) {
                        std::string w = genMonoWrap(de, cargs[0], cargs[1]);
                        if (!w.empty()) de = w;
                    }
                }
            }
            mArgExprs.push_back(de);
        }
        if (!materialized.empty()) C.syms.defaultArgMaterializedTypes_ = savedMat;
    }
    // 第 i 个参数的 inferredType（实参 → 方法默认 → 跨模块默认），供 GC 保护判断
    // G3：record→view 转换后的实参返回视图类型标记（isIfaceView 判定用）
    auto mArgType = [&](const size_t i) -> const SemType* {
        // feature-21 P8 补批（s2-fix1 T1）：已装箱成 `Any` **值**的实参按非堆处理
        // （否则 genGcRootedArgs 生成 GcRootHandle<Any> ⇒ ptr_ref_ 指向 Any::type_ 的
        // 坏根；Any 的 v.p 由接收方形参的 _any_p_ 根接管）。
        if (anyValueArgs.contains(i)) return nullptr;
        if (const auto vit = viewArgTypes.find(i); vit != viewArgTypes.end()) return vit->second.get();
        if (i < e.args.size()) return e.args[i]->inferredType;
        // feature-24 批 5（A3）：默认实参类型统一从 env 查询得到的 defaults 取。
        if (i < defaults.size() && defaults[i]) return defaults[i]->inferredType;
        return nullptr;
    };
    for (size_t i = 0; i < mArgExprs.size(); ++i) {
        if (i > 0) oss << ", ";
        oss << "{" << (i + 1) << "}";  // {0} = obj, {1..} = args
    }
    oss << ")";
    // A3（bugprone-unused-local-non-trivial-variable）：此处原有
    //     `std::string callExpr = oss.str();`
    // 「本该被返回」判定：**否，不是漏 return**。证据（本函数四条 return 全查）：
    //   ① :1010 / :1036 两处 genGcRootedArgs 用 `buildRawCall()`——obj **文本内联**、
    //      实参占位符**从 {0} 起**（与 valArgs[0..] 同基）；
    //   ② :1060 用本地 `gcCall`——`{0}` = obj、实参 `{1..}`（与 gcArgs[0]=obj 同基）。
    //   本 oss 模板是 obj 文本内联 + 实参从 **{1}** 起（:976）——既非 ① 的 {0} 基，
    //   也非 ② 的「obj 也占位」形态，喂给任一消费方都会**整体错位一位**，且 obj
    //   永远不被根化（正是 gcArgs 加 {0}=obj 要修的那个悬垂 bug）。
    //   ⇒ 它是「obj 由内联改为 {0} 根化」那次重构前的**旧模板残留**，不可恢复使用；
    //     保留 oss 拼接链本身（`isNsCtor` 分支只有这些语句，删链需重排 ~50 行缩进，
    //     违背本批「最小化改动」），且它不在报告的任何告警类别内。

    // Io 调用、值类型对象、命名空间调用：obj 本身无需 GcRootHandle，但参数需要保护
    // （参数可能是返回 GC 指针的临时表达式，方法内部可能触发 GC 回收）
    // bug-165：实参位的**调用串占位符**（{slot}）——内置方法形参若在 C++ 侧按引用收
    // （ParamInfo::cppDecl 末尾是 '&'），调用点必须解引用。
    // ⚠️ 解引用**不能**加在 mArgExprs/marg 上：marg 会先被 genGcRootedArgs 物化成
    //   `auto _aX_Y = (<marg>);` 并登记为 GC 根 —— 若 marg 已是 `(*p)`，物化产物就是
    //   GcString **值拷贝**（栈对象），把它的地址当 GcObject** 注册（假根），且 concat
    //   收到的引用指向栈上对象、raw_data() 读出垃圾字节（实测产出 "ab" + 0x80 0xF6）。
    //   正确做法：物化保持 `GcString*`，只在调用串里写 `(*{slot})`。
    auto argPlaceholder = [&](size_t argIdx, size_t slotIdx) -> std::string {
        std::string ph = "{" + std::to_string(slotIdx) + "}";
        if (builtinMethodEntry && argIdx < builtinMethodEntry->params.size()) {
            const std::string& cppDecl = builtinMethodEntry->params[argIdx].cppDecl;
            if (!cppDecl.empty() && cppDecl.back() == '&') return "(*" + ph + ")";
        }
        return ph;
    };
    // ============================================================
    // bug-171（2026-12-13，业主定稿 out.md §4.3 调用点 1）：**impl 方法直调适配器**
    //
    // 单轨后 impl 方法**不再有** `Rec::method` 成员（方法体住在 `Adapter::methodImpl`）
    // ⇒ 直接调用 `p.side()` 必须发成 `Adapter::sideImpl(p)`。
    // 判据 = 编译期映射 `recordMethodIface_`（键与 `interfaceImplementations_` 同源）。
    // 采纳 Lead 简报 §1.2：**直调走 `methodImpl`（零分配）**，只有「真的需要接口值」
    //   （接口视图 / 方法值）才构造适配器 —— 循环里 `p.side()` 不再每次一次 gcConstruct。
    // 非空 = 命中，值为适配器 C++ 全名。
    // ============================================================
    std::string implAdapterFull;
    if (!isNs && !isNsCtor && e.object && e.object->inferredType) {
        std::string recvKey;
        if (auto* r = dynamic_cast<const RecordSemType*>(e.object->inferredType))
            recvKey = r->canonicalName;
        if (!recvKey.empty()) {
            // feature-24 批 5（A2/A5）：impl 方法直调适配器的唯一判据 = summary
            //   MethodFact::implIface + ifaceMethodHasAdapterImpl（过滤默认方法/CppBridge/
            //   自由泛型）+ adapterOwner（C.env->adapterRef）；名字由 ModuleView::adapterCppName
            //   统一给出（本模块 owner ⇒ 裸名；依赖模块 owner ⇒ ns::Adapter::methodImpl）。
            //   旧表 recordMethodIface_/adapterImplDeclared_/importedImplMethodIface_/
            //   importedImplAdapters_ 不再参与。
            const meta::MethodFact* mf = C.env->method(recvKey, e.method);
            if (!mf && recvKey.find('<') != std::string::npos)
                mf = C.env->method(recvKey.substr(0, recvKey.find('<')), e.method);
            if (mf && mf->implIface) {
                const std::string ifaceSpelling = !mf->implIfaceSpelling.empty()
                    ? mf->implIfaceSpelling : mf->implIface->name;
                if (C.decls->ifaceMethodHasAdapterImpl(ifaceSpelling, e.method)) {
                    // 注意：这里要的是适配器全名（不含 `::methodImpl`；调用串由下方
                    //   buildRawCall 统一追加 `::<method>Impl`）。
                    const auto aref = C.env->adapterRef(recvKey, ifaceSpelling, e.method,
                                                      /*wantImpl=*/false);
                    if (aref.hasOwner && !aref.cppName.empty()) implAdapterFull = aref.cppName;
                }
            }
        }
    }
    // FC4-5（G1/N-06）：原 A2「泛型 where 体内接口方法调用」内联分支已提取为公共
    //   helper `genWhereBoundCall`（ExprMethodCall.cpp 文件末；在 genMethodCall 入口处
    //   统一命中，覆盖 Comparable / 用户泛型接口 / 跨模块接口）。此处仅剩具体 record 的
    //   impl 直调适配器（implAdapterFull）。
    const std::string implAdapter = implAdapterFull;
    auto buildRawCall = [&]() {
        std::ostringstream raw;
        if (isNsCtor) {
            // ---- bug-146：跨模块构造函数 ----
            //   `lib.C(7)`（lib = import 别名）此前落到下面 else 支 ⇒ `lib->C(7)`
            //   （`access` 兜底为 `->`）⇒ g++ `expected primary-expression before '->'`。
            //   正确形态 = `lib::C_ctor(7)`：依赖模块为它的 record 生成了静态工厂
            //   `C* C_ctor(...)`（DeclFun.cpp:1037 的签名形态），命名空间限定走 `::`。
            //   ⚠️ 上方 `oss` 里的 isNsCtor 分支是**不被消费的旧模板残留**（:995-1003），
            //      真正生效的生成只在这里 —— 两处必须保持一致（含泛型实参）。
            raw << prefix << obj << "::" << meta::AuraNames::safeName(e.method) << "_ctor";
            if (!C.fn.expectedTemplateArgs_.empty()) {
                raw << "<";
                for (size_t i = 0; i < C.fn.expectedTemplateArgs_.size(); ++i) {
                    if (i > 0) raw << ", ";
                    raw << C.fn.expectedTemplateArgs_[i];
                }
                raw << ">";
            }
            raw << "(";
            for (size_t i = 0; i < mArgExprs.size(); ++i) {
                if (i > 0) raw << ", ";
                raw << argPlaceholder(i, i);
            }
            raw << ")";
            return raw.str();
        }
        if (closureFieldCall) {
            const std::string m = obj + access + meta::AuraNames::safeName(e.method);
            raw << prefix << m << "->invoke(" << m;
            for (size_t i = 0; i < mArgExprs.size(); ++i)
                raw << ", " << argPlaceholder(i, i);
            raw << ")";
        } else if (!implAdapter.empty()) {
            // bug-171 / A2：`Adapter::methodImpl(recv, args...)` —— recv 不参与实参根化，
            //   直接内联 obj 文本（`obj` 已含 `.get()` 等访问形态）。
            raw << prefix << implAdapter << "::" << meta::AuraNames::safeName(e.method) << "Impl(" << obj;
            for (size_t i = 0; i < mArgExprs.size(); ++i)
                raw << ", " << argPlaceholder(i, i);
            raw << ")";
        } else {
            raw << prefix << obj << access << meta::AuraNames::safeName(e.method) << "(";
            for (size_t i = 0; i < mArgExprs.size(); ++i) {
                if (i > 0) raw << ", ";
                raw << "{" << i << "}";  // genGcRootedArgs 从 {0} 开始替换
            }
            raw << ")";
        }
        return raw.str();
    };
    if (isIoCall || isNsCtor || isNs) {
        // 用 genGcRootedArgs 包装参数（obj 是值类型/命名空间，不参与包装）
        // isNs：path.new(...) / math.abs(...) 等，receiver 是 namespace 别名，
        // 不能作为表达式求值（不能 `const auto& x = (path);`），必须直接用 obj 名字生成 obj::method(...)
        std::vector<std::pair<std::string, const SemType*>> ioArgs;
        for (size_t i = 0; i < mArgExprs.size(); ++i) {
            auto [wexpr, wtype] = pathArgWrap(i, mArgExprs[i], mArgType(i));
            ioArgs.emplace_back(wexpr, wtype);
        }
        return genGcRootedArgs(ioArgs, buildRawCall(), isCoroutine, c);
    }
    // feature-21 P8 阶段 3：**VariantSpec** 接收者**不包 GC 根**——
    //   `aura_rt::reflect::VariantSpec` 是 8 字节 POD 句柄（{const VariantInfo*}），C++ 类型
    //   没有 `*`；包 `GcRootHandle<VariantSpec>` 会把句柄值地址当 `GcObject**` 注册（假根 ⇒
    //   GC 把 `VariantInfo*` 当对象指针 mark ⇒ 写 .rodata）。
    //   ⚠️ **窄判据**（只认本批新增的 VariantSpec + for-in 值语义元素）：既有句柄视图
    //      （Type/Field/Method/Entry/Config）的「接收者根化」产物被阶段 2 的断言锁死
    //      （test_reflect_any.cpp:357 的 `.get().name()`）⇒ 本批**不得**改动（红线：既有
    //      断言一字不改）。它们的历史假根登记为遗留（见阶段 3 回报「偏差与遗留」）。
    //   ⚠️ for-in 变量在 AST 上**没有 inferredType**（ForStmt 无 itemType 字段）⇒ 走
    //      `C.types.forElemValueVars_`（StmtControl 的数组遍历分支按元素类型登记，块作用域恢复）。
    bool recvNeedsNoRoot = false;
    if (e.object.get() && e.object->inferredType) {
        if (auto* g = dynamic_cast<const GenericSemType*>(e.object->inferredType))
            recvNeedsNoRoot = (g->name == "VariantSpec");
    } else if (auto* id2 = dynamic_cast<const Identifier*>(e.object.get())) {
        recvNeedsNoRoot = C.types.forElemValueVars_.contains(id2->name);
    }
    // 既有判据（阶段 2 之前）：静态类型非堆 ⇒ 不根（Any / enum / int/float/bool / Iterator）。
    if (recvNeedsNoRoot
        || (e.object.get() && e.object->inferredType
            && !isHeapSemType(e.object->inferredType, &c.tParams))) {
        std::vector<std::pair<std::string, const SemType*>> valArgs;
        for (size_t i = 0; i < mArgExprs.size(); ++i)
            valArgs.emplace_back(mArgExprs[i], mArgType(i));
        return genGcRootedArgs(valArgs, buildRawCall(), isCoroutine, c);
    }

    // 堆类型对象或参数 → GcRootHandle 保护
    std::vector<std::pair<std::string, const SemType*>> gcArgs;
    gcArgs.emplace_back(obj, e.object->inferredType);  // {0} = obj
    for (size_t i = 0; i < mArgExprs.size(); ++i)
        gcArgs.emplace_back(mArgExprs[i], mArgType(i));  // {i+1}
    // 构建带占位符的 callExpr
    std::ostringstream gcCall;
    if (closureFieldCall) {
        std::string m = "{0}" + access + meta::AuraNames::safeName(e.method);
        gcCall << prefix << m << "->invoke(" << m;
        for (size_t i = 0; i < mArgExprs.size(); ++i)
            gcCall << ", {" << (i + 1) << "}";
        gcCall << ")";
    } else {
        // bug-171 / A2：impl 方法 ⇒ `Adapter::methodImpl({0}, args...)`（{0} 是接收者槽）
        if (!implAdapter.empty()) {
            gcCall << prefix << implAdapter << "::" << meta::AuraNames::safeName(e.method) << "Impl({0}";
            // 🔴 接收者已占**第一个实参位** ⇒ 每个实参前都必须补逗号。
            //    bug-171 的既有缺口（A2 带参探针暴露）：原实现与下方通用分支共用
            //    `if (i > 0) gcCall << ", "` ⇒ 单实参时产出 `Impl({0}{1})`，
            //    实参名被粘在接收者后面（实测 `C1S1::scaleImpl(_a0_0_a0_1)` ⇒
            //    `'_a0_0_a0_1' was not declared`）。`side()` 无参 ⇒ 171 未暴露。
            for (size_t i = 0; i < mArgExprs.size(); ++i)
                gcCall << ", " << argPlaceholder(i, i + 1);
        } else {
            gcCall << prefix << "{0}" << access << meta::AuraNames::safeName(e.method) << "(";
            for (size_t i = 0; i < mArgExprs.size(); ++i) {
                if (i > 0) gcCall << ", ";
                gcCall << argPlaceholder(i, i + 1);
            }
        }
        gcCall << ")";
    }
    std::string callResult = genGcRootedArgs(gcArgs, gcCall.str(), isCoroutine, c);

    return callResult;
}

// ============================================================
// FC4-5（G1/N-06）：where-bound 泛型方法调用的统一派发入口。
//   接收者 = 当前模板作用域内未绑定泛型形参 T；按 `currentDeclWhere_` 中 `T impl I`
//   （含 Pack 递归）查接口身份（C.env->ifaceIdentityKey）、本 TU 已发射的 adapterRef
//   trait（C.types.adapterRefIfaceEmitted_）、接口方法适配器（ifaceMethodHasAdapterImpl）
//   与 trait 名（adapterRefTraitName）。
//   · 内置 Comparable 的 `cmp(x)`：与 FC4-3 ExprBinary 泛型 T 六种比较同源——
//     本 TU 发射过 ComparableAdapterRef trait 时按实例化类型分派（算术/string →
//     compare_any；指针 record → ComparableAdapterRef<T>::cmpImpl；其余 → compare_any），
//     未发射 trait → 纯 compare_any；
//   · 其它接口方法（用户泛型接口 Cmp<int> / 跨模块 w.Named / Stringer 等）：
//     `<Trait><T>::methodImpl(obj, args...)`（既有单轨适配器直调形态）。
//   返回空串 = 不命中，调用方继续既有路径。
// ============================================================
std::string CgExprEmitter::genWhereBoundCall(const MethodCallExpr& e, bool isCoroutine,
                                             FunctionGenContext& c) {
    if (!e.object || !e.object->inferredType || !C.fn.currentDeclWhere_) return {};
    auto* g = dynamic_cast<const GenericSemType*>(e.object->inferredType);
    if (!g || !g->resolvedName.empty()) return {};
    if (std::ranges::find(c.tParams, g->name) == c.tParams.end()) return {};

    // 找首个「接口身份已发射 trait 且接口确有该方法的适配器」的 where Impl 界。
    const Bound* hitBound = nullptr;
    std::string boundSpelling;
    std::function<bool(const Bound&)> findImpl = [&](const Bound& b) -> bool {
        if (b.kind == Bound::Kind::Impl) {
            const std::string identKey = C.env->ifaceIdentityKey(b.name);
            if (C.types.adapterRefIfaceEmitted_.contains(identKey)
                && C.decls->ifaceMethodHasAdapterImpl(b.name, e.method)) {
                hitBound = &b;
                boundSpelling = b.name;
                return true;
            }
            return false;
        }
        if (b.kind == Bound::Kind::Pack)
            for (const auto& sub : b.pack)
                if (findImpl(sub)) return true;
        return false;
    };
    for (const auto& item : C.fn.currentDeclWhere_->items) {
        if (item.target != g->name || !item.hasBound) continue;
        if (findImpl(item.bound)) break;
    }
    if (!hitBound) return {};

    const bool isComparable = C.env->ifaceIdentityKey(boundSpelling)
                           == C.env->ifaceIdentityKey("Comparable");
    if (isComparable && e.method == "cmp" && e.args.size() == 1 && e.args[0]) {
        // 承接 FC4-3（ExprBinary.cpp:179-190）：hasComparableTrait 判据 + 同一 lambda 形态。
        const bool hasComparableTrait =
            C.types.adapterRefIfaceEmitted_.contains(C.env->ifaceIdentityKey("Comparable"));
        std::vector<std::pair<std::string, const SemType*>> gcArgs;
        gcArgs.emplace_back(genExpr(*e.object, isCoroutine, c), e.object->inferredType);
        gcArgs.emplace_back(genExpr(*e.args[0], isCoroutine, c), e.args[0]->inferredType);
        if (!hasComparableTrait)
            return genGcRootedArgs(gcArgs, "aura_rt::compare_any({0}, {1})", isCoroutine, c);
        const std::string expr =
            "([]<class __T>(const __T& __a, const __T& __b) {"
            " if constexpr (std::is_arithmetic_v<__T>"
            " || std::is_convertible_v<__T, aura_rt::GcString*>)"
            " return aura_rt::compare_any(__a, __b);"
            " else if constexpr (std::is_pointer_v<__T>)"
            " return ComparableAdapterRef<__T>::cmpImpl(__a, __b);"
            " else return aura_rt::compare_any(__a, __b);"
            "})({0}, {1})";
        return genGcRootedArgs(gcArgs, expr, isCoroutine, c);
    }

    // 其它 where-bound 接口方法：`<Trait><T>::methodImpl(obj, args...)`。
    const std::string trait = C.decls->adapterRefTraitName(boundSpelling);
    const std::string adapterType = trait + "<" + g->name + ">";
    std::vector<std::pair<std::string, const SemType*>> gcArgs;
    gcArgs.emplace_back(genExpr(*e.object, isCoroutine, c), e.object->inferredType);
    for (const auto& arg : e.args) {
        if (arg)
            gcArgs.emplace_back(genExpr(*arg, isCoroutine, c), arg->inferredType);
        else
            gcArgs.emplace_back("???", nullptr);
    }
    std::string call = adapterType + "::" + meta::AuraNames::safeName(e.method) + "Impl({0}";
    for (size_t i = 1; i < gcArgs.size(); ++i)
        call += ", {" + std::to_string(i) + "}";
    call += ")";
    return genGcRootedArgs(gcArgs, call, isCoroutine, c);
}

} // namespace Aura
