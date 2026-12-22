#include <algorithm>

#include "CgExprEmitter.h"
#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgStmtEmitter.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"
#include <sstream>

namespace Aura {

namespace {
// bug-100（B7）：`+` 字符串链的**纯结构**链长（不调 genExpr、无副作用）。
//   `collectStringChain` 会对每个叶子调 genExpr（协程调用实参会生成 co_await
//   物化并递增 C.fn.argHandleCounter_）；链长 < 3 时其产物被丢弃 ⇒ 同一协程调用被
//   求值两次（副作用重复）。故先用本函数量长度，>=3 才真正收集。
int stringChainLen(const BinaryExpr& e) {
    int leftLen = 1;
    if (auto* lb = dynamic_cast<const BinaryExpr*>(e.left.get()); lb && lb->op == "+")
        leftLen = stringChainLen(*lb);
    return leftLen + 1;   // 右子恒为叶子（与 collectStringChain 的收集规则一致）
}
} // namespace

// ============================================================
// feature-21 Phase 7（S2b）：未绑定泛型参数判定
// 原为 genBinaryExpr `+` 分支的局部 lambda（行为逐字等价）；提为成员供
// genMethodCall 的泛型 cmp/to_string 分发共用。
// ============================================================
bool CgExprEmitter::isUnboundGenericInScope(const SemType* type, FunctionGenContext& c) const {
    if (!type) return false;
    auto* g = dynamic_cast<const GenericSemType*>(type);
    if (!g || !g->resolvedName.empty()) return false;
    return std::ranges::any_of(c.tParams, [&](const auto& tp) { return tp == g->name; });
}

// ============================================================
// 链式 + 收集 → concat_multi 脱糖
// ============================================================

std::vector<std::string> CgExprEmitter::collectStringChain(const BinaryExpr& e,
                                                           const bool isCoroutine, FunctionGenContext& c) {
    std::vector<std::string> parts;

    // 递归左子树：仅当左子是 BinaryExpr(+) 时继续收集
    if (auto* leftBin = dynamic_cast<const BinaryExpr*>(e.left.get())) {
        if (leftBin->op == "+") {
            auto sub = collectStringChain(*leftBin, isCoroutine, c);
            if (sub.empty()) return {};
            parts.insert(parts.end(), sub.begin(), sub.end());
        } else {
            return {};
        }
    } else {
        // 叶子节点：直接收集（不验证类型）
        parts.push_back(genExpr(*e.left, isCoroutine, c));
    }

    // 右子节点：直接收集（不验证类型）
    // 类型判定延迟到 genBinaryExpr 生成 concat_multi 时处理
    parts.push_back(genExpr(*e.right, isCoroutine, c));
    return parts;
}

bool CgExprEmitter::isStringExprInChain(const std::string& s) const {
    if (s.find("aura_rt::make_string") != std::string::npos
        || s.find("aura_rt::intern_string") != std::string::npos
        || s.find("->to_string") != std::string::npos
        || s.find(".to_string") != std::string::npos
        || s.find("aura_rt::concat") != std::string::npos
        || s.find("aura_rt::string_concat") != std::string::npos
        || s.find("aura_rt::concat_multi") != std::string::npos
        || s.find("aura_rt::string_of") != std::string::npos) {
        return true;
    }
    auto stripGet = [](const std::string& in) -> std::string {
        if (in.size() > 6 && in.substr(in.size() - 6) == ".get()")
            return in.substr(0, in.size() - 6);
        return in;
    };
    return C.syms.stringVarNames_.contains(stripGet(s));
}

// ============================================================
// 二元 / 一元
// ============================================================

std::string CgExprEmitter::genBinaryExpr(const BinaryExpr& e, bool isCoroutine,
                                         FunctionGenContext& c) {
    // bug-121 双保险：`===` 是编译期专用运算符（主闸门在 Sema::inferBinaryExpr）。
    // 若 Sema 报错后调用方仍继续生成，这里报同义诊断并返回安全占位，
    // **绝不生成 `a === b`**（C++ 无该运算符）。
    if (e.op == "===") {
        C.error(e, "'===' is compile-time only");
        return "false";
    }

    // bug-64：比较（==/!=）一侧为裸 none()，另一侧为 Optional<T>（元素可为模板期
    // 未绑定泛型名）时，把对端元素 C++ 名临时注入 ctx().ret.elem，使 genCallExpr
    // none() 分支生成 make_none<elem>()（elem 为模板参数名时由 g++ 实例化推导）。
    // 仿 genConditionalExpr save/restore；注入须在 genExpr(left/right) 之前完成。
    std::string savedElem = c.ret.elem;
    if (e.op == "==" || e.op == "!=") {
        std::string injectElem;
        if (CgStmtEmitter::isNoneCallExpr(*e.left) && e.right->inferredType)
            injectElem = C.typeSys->optionalElemCppName(e.right->inferredType, c);
        else if (CgStmtEmitter::isNoneCallExpr(*e.right) && e.left->inferredType)
            injectElem = C.typeSys->optionalElemCppName(e.left->inferredType, c);
        if (!injectElem.empty()) c.ret.elem = injectElem;
    }
    std::string left  = genExpr(*e.left, isCoroutine, c);
    std::string right = genExpr(*e.right, isCoroutine, c);
    c.ret.elem = savedElem;   // 恢复（left/right 已生成）

    // C5b: 比较符号 → Comparable 接口分发
    // 判定"record 实现 Comparable"查组合收集 interfaceImplementations_（含 "Comparable"），
    // 不用 inferredType 标记（比较推断为 boolType，无法携带）
    // 生成 <recName>Comparable({0}).less(<recName>Comparable({1}))（虚调用，尊重 override）
    if (e.op == "<" || e.op == "<=" || e.op == ">" || e.op == ">="
        || e.op == "==" || e.op == "!=") {
        auto* lt = dynamic_cast<const RecordSemType*>(e.left->inferredType);
        auto* rt = dynamic_cast<const RecordSemType*>(e.right->inferredType);
        if (lt && rt && !lt->canonicalName.empty()
            && lt->canonicalName == rt->canonicalName) {
            // feature-24 批 5（A5）：record 实现 Comparable 的判据 + 适配器名统一走
            //   `C.env->adapterRef`（adapterOwner 唯一模块 + ModuleView::adapterCppName）。
            const auto aref = C.env->adapterRef(lt->canonicalName, "Comparable", "",
                                              /*wantImpl=*/false);
            if (aref.hasOwner && !aref.cppName.empty()) {
                static const std::map<std::string, std::string> kOpToMethod = {
                    {"<",  "less"}, {"<=", "le"}, {">", "greater"}, {">=", "ge"},
                    {"==", "equal"}, {"!=", "ne"},
                };
                // 名字口径与既有产物一致：`safeName(canonicalName) + "Comparable"`。
                // bug-215 ①：仅冲突时追加消歧段（与 genIfaceAdapter 定义同源；无冲突为空串）。
                std::string adapter = meta::AuraNames::safeName(lt->canonicalName) + "Comparable"
                    + C.env->adapterDisambigSuffix(lt->canonicalName, "Comparable");
                const std::string& method = kOpToMethod.at(e.op);
                std::vector<std::pair<std::string, const SemType*>> cmpArgs;
                cmpArgs.emplace_back(left, e.left->inferredType);
                cmpArgs.emplace_back(right, e.right->inferredType);
                // P1 视图分派：gcConstruct 分配堆适配器（record 指针 {0} 已由
                // genGcRootedArgs 保护，gcConstruct 内 alloc 触发 GC 安全），
                // view() 构造视图，第二个操作数直接传 record 指针（视图方法参数 T=record*）
                std::string callExpr = adapter + "::view(aura_rt::gcConstruct<"
                    + adapter + ">(&" + adapter + "::desc(), {0}))." + method + "({1})";
                return genGcRootedArgs(cmpArgs, callExpr, isCoroutine, c);
            }
        }
    }

    // FC4-3（N-31，G4）：未绑定泛型参数 T 的六种比较走 Comparable 语义。
    //   Sema 已要求两侧同为带 Comparable 约束的当前类型参数（无约束在 Sema 报错）；
    //   这里与 `a.cmp(b) < 0`（genMethodCall 的 compare_any 降级）同源：发
    //   `aura_rt::compare_any(left, right) <op> 0`（runtime/builtin/interfaces.h:181）：
    //   string→string_view 字典序、算术→</>、指针（record）→a->cmp(b)、值（enum）→a.cmp(b)。
    //   旧的裸 `(a == b)` 在 T=record* 时是指针身份比较（N-31 g1 静默错值）。
    if (e.op == "<" || e.op == "<=" || e.op == ">" || e.op == ">="
        || e.op == "==" || e.op == "!=") {
        auto* lg = dynamic_cast<const GenericSemType*>(e.left->inferredType);
        auto* rg = dynamic_cast<const GenericSemType*>(e.right->inferredType);
        if (lg && rg && lg->name == rg->name
            && isUnboundGenericInScope(lg, c) && isUnboundGenericInScope(rg, c)) {
            static const std::map<std::string, std::string> kOpToCmp = {
                {"<",  "< 0"},  {"<=", "<= 0"}, {">",  "> 0"},
                {">=", ">= 0"}, {"==", "== 0"}, {"!=", "!= 0"},
            };
            const std::string cmpOp = kOpToCmp.at(e.op);
            // 注意：compare_any 的指针分支（interfaces.h:188）调 `a->cmp(b)`，但 Aura 对
            //   `impl Comparable` 的 record 目前只生成适配器 `VComparable::cmpImpl`（struct V
            //   内的 cmp 只有声明、无定义）⇒ 直接用 compare_any 会链接失败
            //   `undefined reference to V::cmp(V*)`（31_g1 实测）。本 TU 若发射过
            //   ComparableAdapterRef trait（`adapterRefIfaceEmitted_` 判据同 genMethodCall:1228），
            //   则在模板实例化点按类型分派：算术/string → compare_any；指针（record）→
            //   ComparableAdapterRef<T>::cmpImpl；其余（值 enum 等）→ compare_any。未发射
            //   trait（仅标量实例化的既有泛型）时保持纯 compare_any，产物不引入未声明名字。
            const bool hasComparableTrait =
                C.types.adapterRefIfaceEmitted_.contains(C.env->ifaceIdentityKey("Comparable"));
            if (!hasComparableTrait)
                return "aura_rt::compare_any(" + left + ", " + right + ") " + cmpOp;
            return "([]<class __T>(const __T& __a, const __T& __b) {"
                   " if constexpr (std::is_arithmetic_v<__T>"
                   " || std::is_convertible_v<__T, aura_rt::GcString*>)"
                   " return aura_rt::compare_any(__a, __b) " + cmpOp + ";"
                   " else if constexpr (std::is_pointer_v<__T>)"
                   " return ComparableAdapterRef<__T>::cmpImpl(__a, __b) " + cmpOp + ";"
                   " else return aura_rt::compare_any(__a, __b) " + cmpOp + ";"
                   "})(" + left + ", " + right + ")";
        }
    }

    // 字符串拼接：检测左操作数是否为 GcString*/make_string
    // 使用 aura_rt::concat 代替 string_concat，利用 C++ 重载决议自动处理
    // string + int / int + string / float + string 等组合
    if (e.op == "+") {
        // 泛型模板参数短路（bug-15/bug-23 统一修复点）：left/right 任一操作数 inferredType
        // 为裸 GenericSemType（resolvedName 空 = 未实例化模板参数）且 name 属于当前模板
        // 上下文 ctx().tParams（泛型函数 DeclFun.cpp:66-67 / 泛型方法 :411-412 / 泛型闭包
        // ExprClosure.cpp:576-577 均压栈）→ 模板实例化前无法静态区分 T=string（GcString*）
        // 还是数值 → 生成 aura_rt::plus_generic，由 runtime if constexpr 延迟判定
        // （任一侧 string → concat，否则原生 +），经 genGcRootedArgs 包装（未绑定泛型实参
        // 依赖 bug-14 的 if constexpr 延迟判定：T=值类型不生成 GcRootHandle 假根）。
        // 必须置于 substring 判定之前：否则 `x + "!"` 仍被右侧 intern_string 子串抢先判
        // rightIsStr（bug-23 过度判定残留）。
        // （S2b：原局部 lambda 已提为成员 CodeGenerator::isUnboundGenericInScope，本文件顶部）
        if (isUnboundGenericInScope(e.left->inferredType, c)
            || isUnboundGenericInScope(e.right->inferredType, c)) {
            std::vector<std::pair<std::string, const SemType*>> gcArgs;
            gcArgs.emplace_back(left, e.left->inferredType);
            gcArgs.emplace_back(right, e.right->inferredType);
            return genGcRootedArgs(gcArgs, "aura_rt::plus_generic({0}, {1})", isCoroutine, c);
        }

        bool leftIsStr  = left.find("aura_rt::make_string") != std::string::npos
                       || left.find("aura_rt::intern_string") != std::string::npos
                       || left.find("->to_string") != std::string::npos
                       || left.find(".to_string") != std::string::npos
                       || left.find("aura_rt::concat") != std::string::npos
                       || left.find("aura_rt::string_concat") != std::string::npos
                       || left.find("aura_rt::string_of") != std::string::npos;
        bool rightIsStr = right.find("aura_rt::make_string") != std::string::npos
                       || right.find("aura_rt::intern_string") != std::string::npos
                       || right.find("->to_string") != std::string::npos
                       || right.find(".to_string") != std::string::npos
                       || right.find("aura_rt::concat") != std::string::npos
                       || right.find("aura_rt::string_concat") != std::string::npos
                       || right.find("aura_rt::string_of") != std::string::npos;

        // 也检测已知字符串类型变量（含 GcRootHandle 包装后的 name.get()）
        auto stripGet = [](const std::string& s) -> std::string {
            if (s.size() > 6 && s.substr(s.size() - 6) == ".get()")
                return s.substr(0, s.size() - 6);
            return s;
        };
        if (!leftIsStr && C.syms.stringVarNames_.contains(stripGet(left))) leftIsStr = true;
        if (!rightIsStr && C.syms.stringVarNames_.contains(stripGet(right))) rightIsStr = true;

        // 兜底：基于 Sema 推断类型识别 string（最可靠）
        // 覆盖从函数参数、字段赋值等路径流入的 string 变量，
        // 这类变量 init 不含 make_string/concat 子串，substring 匹配会漏判。
        auto isStringSemType = [](const SemType* type) -> bool {
            if (!type) return false;
            if (auto* p = dynamic_cast<const PrimSemType*>(type))
                return p->kind == PrimSemType::String;
            return false;
        };
        if (!leftIsStr && isStringSemType(e.left->inferredType)) leftIsStr = true;
        if (!rightIsStr && isStringSemType(e.right->inferredType)) rightIsStr = true;

        // 链式 + 脱糖为 concat_multi（链长 ≥ 3 且链根为 string 时）
        // 放宽触发条件：leftIsStr || rightIsStr（链中可含 int/bool/double）
        // 非 string 节点用 GcString::from 包装
        // 🔴 bug-100（B7）：**只有确实要脱糖时才收集链** —— collectStringChain 会对每个
        //    叶子调 genExpr（协程调用实参 ⇒ 生成 co_await 物化 / C.fn.argHandleCounter_ 递增），
        //    链长 < 3 时这些产物被丢弃 ⇒ 同一协程调用被求值两次（副作用重复执行；实测
        //    `str(bump(a))` 生成两份 co_await，第二份是死值）。故先纯结构量链长。
        if ((leftIsStr || rightIsStr) && stringChainLen(e) >= 3) {
            auto chain = collectStringChain(e, isCoroutine, c);
            if (chain.size() >= 3 && isStringExprInChain(chain[0])) {
                // 用 IIFE + GcRootHandle 包裹每个参数，compact 移动对象后自动更新指针
                int hid = C.fn.argHandleCounter_++;
                // feature-15 S7-B4（G2 点 #5）：concat 多参实参的根化改走帧槽
                //   （IIFE 自带 Scope；`chain` 长度是生成期展开 ⇒ 产物直线代码，
                //   运行期每个实参只 add 一次）。消费点 `_h{hid}_{i}.get()` ↔ 裸名同源收口。
                //   旧轨 g2=false ⇒ 原句柄与 `.get()` 逐字保留。
                const bool g2 = true;   // S9-C7: 旧轨已删，G2 恒生效
                std::string result = "[&](){";
                // S7-B0：concat 多参 IIFE 的清理守卫（紧凑单行 lambda；旧轨空串 ⇒ 产物逐字不变）
                result += iifeScopeGuardStmt("");
                for (size_t i = 0; i < chain.size(); ++i) {
                    std::string expr = isStringExprInChain(chain[i])
                                       ? chain[i]
                                       : "aura_rt::GcString::from(" + chain[i] + ")";
                    result += "auto _a" + std::to_string(hid) + "_" + std::to_string(i)
                            + " = " + expr + ";";
                    if (g2)
                        result += "_rf_" + std::to_string(C.fn.currentFrameId_)
                                + ".add((aura_rt::GcObject**)&_a" + std::to_string(hid)
                                + "_" + std::to_string(i) + ");";
                    else
                        result += "aura_rt::GcRootHandle<aura_rt::GcString*> _h"
                                + std::to_string(hid) + "_" + std::to_string(i)
                                + "(_a" + std::to_string(hid) + "_" + std::to_string(i) + ");";
                }
                result += "return aura_rt::concat_multi({";
                for (size_t i = 0; i < chain.size(); ++i) {
                    if (i) result += ", ";
                    result += g2
                        ? ("_a" + std::to_string(hid) + "_" + std::to_string(i))
                        : ("_h" + std::to_string(hid) + "_" + std::to_string(i) + ".get()");
                }
                result += "}); }()";
                return result;
            }
        }

        if (leftIsStr || rightIsStr) {
            // 链长=2 也用 GcRootHandle 保护
            std::vector<std::pair<std::string, const SemType*>> gcArgs2;
            gcArgs2.emplace_back(left, e.left->inferredType);
            gcArgs2.emplace_back(right, e.right->inferredType);
            return genGcRootedArgs(gcArgs2, "aura_rt::concat({0}, {1})", isCoroutine, c);
        }
    }

    // 字符串值比较：== / != 用于 GcString* 时需要用 string_eq 而不是指针比较
    if (e.op == "==" || e.op == "!=") {
        bool leftIsStr  = left.find("aura_rt::make_string") != std::string::npos
                       || left.find("aura_rt::intern_string") != std::string::npos
                       || left.find("aura_rt::concat") != std::string::npos
                       || left.find("aura_rt::string_concat") != std::string::npos
                       || left.find("aura_rt::string_of") != std::string::npos;
        bool rightIsStr = right.find("aura_rt::make_string") != std::string::npos
                       || right.find("aura_rt::intern_string") != std::string::npos
                       || right.find("aura_rt::concat") != std::string::npos
                       || right.find("aura_rt::string_concat") != std::string::npos
                       || right.find("aura_rt::string_of") != std::string::npos;

        // bug-70：与 `+` 分支对齐的两层兜底——仅靠生成文本子串会漏判「双字符串变量」
        // 形态（genExpr(Identifier) 只产 `v.get()`，不含 make_string/concat/... 子串），
        // 落到 L239 裸指针比较 → 内容相等的动态字符串判 false（静默错误结果）。
        // 第一层：C.syms.stringVarNames_ 查表（strip `.get()` 后）；第二层：Sema 推断 string 兜底。
        auto stripGet70 = [](const std::string& s) -> std::string {
            if (s.size() > 6 && s.substr(s.size() - 6) == ".get()")
                return s.substr(0, s.size() - 6);
            return s;
        };
        if (!leftIsStr && C.syms.stringVarNames_.contains(stripGet70(left))) leftIsStr = true;
        if (!rightIsStr && C.syms.stringVarNames_.contains(stripGet70(right))) rightIsStr = true;

        auto isStringSemType70 = [](const SemType* type) -> bool {
            if (!type) return false;
            if (auto* p = dynamic_cast<const PrimSemType*>(type))
                return p->kind == PrimSemType::String;
            return false;
        };
        if (!leftIsStr && isStringSemType70(e.left->inferredType)) leftIsStr = true;
        if (!rightIsStr && isStringSemType70(e.right->inferredType)) rightIsStr = true;

        if (leftIsStr || rightIsStr) {
            std::vector<std::pair<std::string, const SemType*>> gcArgs;
            gcArgs.emplace_back(left, e.left->inferredType);
            gcArgs.emplace_back(right, e.right->inferredType);
            std::string eq = genGcRootedArgs(gcArgs, "aura_rt::string_eq({0}, {1})", isCoroutine, c);
            return e.op == "!=" ? ("!" + eq) : eq;
        }
    }

    // FC4-1b（N-25 / legacy 90）：整数 `/` `%` 发 runtime 安全 helper ——
    //   除零 / INT_MIN÷-1 抛可捕获 RuntimeError（原裸 C++ 运算符是 0xC0000094/0xC0000095
    //   原生异常）；int_mod 的 INT_MIN % -1 返回 0。仅两侧 inferredType 都是 int 时生效；
    //   float 除法 / 泛型 T / 其它保持原样。
    if (e.op == "/" || e.op == "%") {
        auto isIntTy = [](const SemType* t) {
            const auto* p = dynamic_cast<const PrimSemType*>(t);
            return p && p->kind == PrimSemType::Int;
        };
        if (isIntTy(e.left->inferredType) && isIntTy(e.right->inferredType)) {
            return std::string(e.op == "/" ? "aura_rt::int_div(" : "aura_rt::int_mod(")
                 + left + ", " + right + ")";
        }
    }

    // 逻辑运算符映射
    std::string op = e.op;
    if (op == "and") op = "&&";
    if (op == "or")  op = "||";
    if (op == "not") op = "!";

    return "(" + left + " " + op + " " + right + ")";
}

std::string CgExprEmitter::genUnaryExpr(const UnaryExpr& e, bool isCoroutine, FunctionGenContext& c) {
    const std::string operand = genExpr(*e.operand, isCoroutine, c);
    if (e.op == "not") return "!(" + operand + ")";
    return "(" + e.op + operand + ")";
}

} // namespace Aura
