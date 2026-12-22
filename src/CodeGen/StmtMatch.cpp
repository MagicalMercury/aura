#include "CgStmtEmitter.h"
#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgExprEmitter.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"
#include "../Metadata/TypeIdentity.h"
#include <sstream>

namespace Aura {

// ============================================================
// match（plan §4.7）
// ============================================================

void CgStmtEmitter::genMatchStmt(std::ostream& cpp, const MatchStmt& stmt,
                                  bool isCoroutine, FunctionGenContext& c) {
    std::string expr = C.exprs->genExpr(*stmt.expr, isCoroutine, c);

    // 匹配值类别（依据 Sema inferredType）：
    //   - UnionSemType 含堆变体 → aura_rt::Variant<T...>*（->is<I>() / ->get<I>()）
    //   - OptionalSemType → aura_rt::Optional<T>*（is_none() / unwrap()，P3a 折叠的 T | None）
    //   - 其他（含全值 ValueVariant，feature-05 前为 std::variant）→ is<I>() / get<I>() 路径
    const SemType* mt = stmt.expr ? stmt.expr->inferredType : nullptr;
    bool isVariantPtr = false;   // aura_rt::Variant<T...>*
    bool isOptional   = false;   // aura_rt::Optional<T>*
    std::string elemCppType;                 // Optional 元素 C++ 类型（步骤 5 用）
    bool elemIsHeap = false;                 // Optional 元素是否为堆类型（步骤 5 用）
    std::vector<std::string> gcTmpVars;      // 本分支临时注册的 GC 根变量名（步骤 4/5 注册、步骤 6 清理）
    std::vector<std::string> variantCppTypes;  // 各变体 C++ 类型（索引对应；ValueVariant 与 Variant 路径共用）
    // G3（FC4-4，N-33）：各变体唯一身份（与 variantCppTypes 平行；SymbolKey 由统一入口解析）
    std::vector<std::optional<meta::SymbolKey>> variantIdentities;
    // enum scrutinee（§4.4-⑧⑪）：**A-1 撤销后形态 1/2 表示统一**（壳 struct + `_Tag` + `_tag`）
    //   ⇒ 变体模式一律生成 **tag 比较**：`_match_val._tag == <Enum>::_Tag::<Variant>`；
    //   类型模式（`Color c`）生成恒真兜底 + 绑定（与下方普通类型分支同款）。
    //   注意 enum 是**值类型**（isHeap=false）⇒ 不走 isVariantPtr / isOptional 两分支，
    //   `_match_val` 由 `auto&& _match_val = <expr>;` 绑定（值/引用，不是指针）。
    bool isEnum = false;
    std::string enumCppName;                 // safeName(枚举【原始名】)，**只用于 C++ 产出侧**（R-4）
    const EnumSemType* enumSemType = nullptr;  // bug-107：变体表（裸名定向解析的唯一真源输入）
    if (auto* en = dynamic_cast<const EnumSemType*>(mt)) {
        isEnum = true;
        enumSemType = en;                    // bug-107：留指针供下方 resolveBareEnumPattern
        // 🔴 批 6（B2）：导入 enum 的 C++ 壳名必须带**模块别名前缀**（`a::Color`）——
        //   与 `mapSemType` 的 enum 分支同源判据（`declModule` 非空 = 跨模块导入副本；
        //   F-1 让模块限定名只落 `declModule`、不进 `canonicalName`）。漏掉 ⇒ 产物写裸
        //   `Color::_Tag::Red`（本命名空间内不可见 ⇒ 坏 C++，只有 `g++` 能抓：实测
        //   导入 enum 的 match 产物 `error: 'Color' has not been declared`）。
        //   R-4 不受影响：**判据**仍用原始名 `enumRawName` / `tp->typeName`，前缀只加在
        //   C++ 产出侧；本单元声明的 enum `declModule` 为空 ⇒ 产出串逐字不变。
        // bug-168（2026-12-13，外审 BUG-J）：壳名改走 `enumCppName` **单源**。
        //   历史：批 6（B2）在此按 `declModule` 拼 `alias::Color`，但 `declModule` 只在
        //   **别名** import 时被填（`qualifyRecordTypes`，非别名 import 整体提前返回）
        //   ⇒ 非别名 import 的枚举写裸 `Color::_Tag::Red`（本模块命名空间内不可见 ⇒
        //   g++ `'Color' has not been declared`）。`enumCppName` 对非别名 import 会查
        //   导出表补 `aura_mod_x::`。
        //   R-4 不受影响：**判据**仍用原始名 `enumRawName` / `tp->typeName`，前缀只加在
        //   C++ 产出侧；本单元声明的 enum 仍产出裸名 ⇒ 产物逐字不变。
        enumCppName = C.env->enumShellName(*en);
    } else if (auto* u = dynamic_cast<const UnionSemType*>(mt)) {

        for (auto& v : u->variants) {
            if (v && C.exprs->isUnionHeapVariant(v.get(), &c.tParams)) isVariantPtr = true;
            variantCppTypes.push_back(v ? C.typeSys->mapSemType(*v) : "void");
            variantIdentities.push_back(v
                ? meta::typeIdentityOfSemType(*v, [&](const std::string& sp) {
                      return C.env->resolveTypeIdentity(sp);
                  })
                : std::nullopt);
        }
    } else if (auto* os = dynamic_cast<const OptionalSemType*>(mt)) {
        isOptional = true;
        // 步骤 5：提取 Optional 元素堆判定（binding 保护用）
        // isHeapSemType 为成员函数：定义于 ExprGen.cpp L12，声明于 CodeGen.h L257（跨文件调用无障碍）
        elemCppType = C.typeSys->mapSemType(*os->elementType);
        elemIsHeap = C.exprs->isHeapSemType(os->elementType.get(), &c.tParams);
        if (!elemIsHeap && !elemCppType.empty() && elemCppType.back() == '*')
            elemIsHeap = true;  // C++ 名以 * 结尾回退判定
    } else if (auto* gs = dynamic_cast<const GenericSemType*>(mt)) {
        // 显式 `Optional<T>` 注解（GenericSemType{name=="Optional"}）按 Optional 处理：
        // 与 OptionalSemType 对称——None 常量 → is_none()、类型模式绑定到元素值（unwrap）。
        // 若只修 Sema 不修此处，Generic 形态走普通路径会生成恒 true 条件
        // （None/类型模式分支恒命中）→ 运行期语义错，必须两端同修。
        if (gs->name == "Optional") {
            isOptional = true;
            // 元素 C++ 名经 optionalElemCppName 提取（TypeMap.cpp:245-284）：对堆 record
            // 自动补 *、对接口/Iterator 值视图不加 *；元素堆判定走 * 后缀回退（与
            // OptionalSemType 分支的指针后缀回退一致；接口视图值拷贝不包裹）
            elemCppType = C.typeSys->optionalElemCppName(mt, c);
            if (!elemCppType.empty() && elemCppType.back() == '*')
                elemIsHeap = true;
        }
    }

    // 使用 if/else 链代替 std::visit，以正确支持 co_await
    // plan2 §4.7: match → std::visit，但 co_await 无法在 visitor 泛型 lambda 中使用
    // 改用按变体下标 is<I>() / get<I>() 的替代方案（feature-05 前全值路径为
    // std::holds_alternative + std::get，现已统一到与堆 Variant 同款 API）
    cpp << C.indentStr() << "{\n";
    C.out.indentLevel_++;
    if (isVariantPtr || isOptional) {
        // 与 genLetStmt L428-432 / genUnionBoxingImpl L189-190 对齐：Ref 模式（T& 构造）
        // GC compact 经 ptr_ref_ 直接更新 _match_val 变量本身，后续 _match_val->... 拼接零改动
        C.writeLine(cpp, "auto _match_val = " + expr + ";");
        // feature-15 S7-B2（G2 B 类点 #26）：`_match_val` 直接登记帧槽。
        //   该句柄是纯 RAII 根（0 处 `.get()` 消费，分支体全部走 `_match_val`）
        //   ⇒ 只 add、不声明 `_match_rh`。S9-C7：旧轨分支已删除。
        C.writeLine(cpp, "_rf_" + std::to_string(C.fn.currentFrameId_)
                  + ".add((aura_rt::GcObject**)&_match_val);");
    } else {
        // 全值 ValueVariant / 普通类型：无 GC 指针跨栈窗口，保持现状 auto&&（避免拷贝）
        C.writeLine(cpp, "auto&& _match_val = " + expr + ";");
    }

    // P5：常量匹配条件生成（联合/含堆 Variant/Optional 路径先判定变体再比值；非联合直接比较）
    auto genConstCond = [&](const ASTNode* lit) -> std::string {
        // A1（clang-analyzer-core.NonNullParamChecker，:124 `genExpr(*lit, ...)`）：下方解引用 lit。
        // 空可达性：**上游已保证非空**。唯一调用点 :349 的入参 lits[k] 由 :338-345 逐个
        //   `if (cp->value)` / `if (ap->value)` 过滤后才 push，空指针进不了这个 lambda；
        //   ConstantPattern::value 由 Parser 解析字面量填充，Sema 侧无清空动作。
        // fallback 语义：assert 守不变式（NDEBUG 下消失）+ release 兜底 "false"——
        //   常量模式没有值 ⇒ 不可能命中任何值 ⇒ 条件恒假是本场景唯一自洽语义，
        //   与 :351「空分组 ⇒ cond = "false"」同一口径；不崩、也不会误命中。
        assert(lit && "genConstCond: ConstantPattern 必带 value（见 lits 过滤 :338-345）");
        if (!lit) return "false";
        // None 常量：匹配 None 变体（Variant/ValueVariant is<I> / Optional is_none）
        if (dynamic_cast<const NoneLiteral*>(lit)) {
            if (isVariantPtr) {
                for (size_t k = 0; k < variantCppTypes.size(); ++k)
                    if (variantCppTypes[k] == "aura_rt::NoneType")
                        return "_match_val->is<" + std::to_string(k) + ">()";
                return "false";
            }
            if (isOptional) return "_match_val->is_none()";
            if (mt && dynamic_cast<const UnionSemType*>(mt)) {
                // 全值联合（ValueVariant，feature-05）：按 None 变体下标 is<k>()
                for (size_t k = 0; k < variantCppTypes.size(); ++k)
                    if (variantCppTypes[k] == "aura_rt::NoneType")
                        return "_match_val.is<" + std::to_string(k) + ">()";
            }
            return "true";  // 非联合 None：值恒为 None，直接命中
        }

        const std::string litExpr = C.exprs->genExpr(*lit, isCoroutine, c);
        // 定位字面量对应的变体 C++ 类型（联合 / Variant 路径）
        auto findVariantIdx = [&]() -> int {
            std::string want;
            if (dynamic_cast<const IntLiteral*>(lit)) want = "int32_t";
            else if (dynamic_cast<const FloatLiteral*>(lit)) want = "double";
            else if (dynamic_cast<const BoolLiteral*>(lit)) want = "bool";
            else if (dynamic_cast<const StringLiteral*>(lit)) want = "aura_rt::GcString*";
            if (want.empty()) return -1;
            for (size_t k = 0; k < variantCppTypes.size(); ++k)
                if (variantCppTypes[k] == want) return static_cast<int>(k);
            return -1;
        };

        if (isVariantPtr) {
            const int idx = findVariantIdx();
            if (idx < 0) return "false";
            const std::string prefix = "_match_val->is<" + std::to_string(idx) + ">() && ";
            const std::string cmp = "_match_val->get<" + std::to_string(idx) + ">()";
            if (dynamic_cast<const StringLiteral*>(lit))
                return prefix + "aura_rt::string_eq(" + cmp + ", " + litExpr + ")";
            return prefix + cmp + " == " + litExpr;
        }
        if (isOptional) {
            if (dynamic_cast<const StringLiteral*>(lit))
                return "!_match_val->is_none() && aura_rt::string_eq(_match_val->unwrap(), " + litExpr + ")";
            return "!_match_val->is_none() && _match_val->unwrap() == " + litExpr;
        }
        if (mt && dynamic_cast<const UnionSemType*>(mt)) {
            // 全值联合（ValueVariant，feature-05）：is<idx>() / get<idx>()，
            // 与上方 isVariantPtr 分支同款形态（双路径统一）
            const int idx = findVariantIdx();
            if (idx < 0) return "false";
            const std::string prefix = "_match_val.is<" + std::to_string(idx) + ">() && ";
            const std::string cmp = "_match_val.get<" + std::to_string(idx) + ">()";
            if (dynamic_cast<const StringLiteral*>(lit))
                return prefix + "aura_rt::string_eq(" + cmp + ", " + litExpr + ")";
            return prefix + cmp + " == " + litExpr;
        }
        // 非联合：直接比较
        // 🔴 enum（§4.4-⑪，定死唯一写法）：限定名变体模式（`Color.Red`）一律生成【tag 比较】
        //    `_match_val._tag == Color::_Tag::Red` —— **不**写成 `_match_val == Color::Red`：
        //    ①不必依赖访问侧产出的静态单例（跨编译单元定义可见性/链接期面更小）；
        //    ②与形态 1/2 的 `_Tag` 表示逐字一致；③与类型模式分支同源，避免两套 enum 判定写法。
        //    注：`litExpr` 仍会算出（`genExpr` 有副作用面），但 enum 分支不使用它。
        if (isEnum) {
            // G3（FC4-4，N-34）：枚举变体访问归一（`lib.Color.Red` / `Color.Red` / `Red`）统一走
            //   meta::enumVariantNameOfAccess（与 Sema enumVariantNameOfAccess/穷尽性同一 helper）：
            //   访问链前缀的 enum 身份按 SymbolKey 与当前 matched enum 比对（CgModuleEnv::
            //   resolveTypeIdentity 同源落 CrossModuleContext），变体名从变体表取。
            //   C++ 侧仍生成 tag 比较（`_match_val._tag == lib::Color::_Tag::Red`），不依赖 litExpr。
            std::string vn;
            if (enumSemType) {
                vn = meta::enumVariantNameOfAccess(*enumSemType, lit,
                    [&](const std::string& sp) { return C.env->resolveTypeIdentity(sp); });
            }
            if (vn.empty()) return "_match_val == " + litExpr;        // 兜底（Sema 已拦「不可定向」形态）
            return "_match_val._tag == " + enumCppName + "::_Tag::" + meta::AuraNames::safeName(vn);
        }
        if (dynamic_cast<const StringLiteral*>(lit))
            return "aura_rt::string_eq(_match_val, " + litExpr + ")";
        return "_match_val == " + litExpr;
    };

    // G3（FC4-4，N-33）：TypePattern 类型拼写 → union 变体下标。
    //   主判据 = SymbolKey：模式拼写（alias.Name / alias::Name / ns::Name / 裸名）经统一入口
    //   CgModuleEnv::resolveTypeIdentity 解析，与各变体 SemType 的身份（meta::typeIdentityOfSemType）
    //   按 SymbolKey 判等；跨模块 lib.U 的 A/B 模式由此命中。
    //   仅当任一侧无法解析为符号身份（匿名 record / 未绑定泛型等非符号类型）时才用既有
    //   C++ 拼写回退（mapNamedType 仅作 C++ 拼写输出，不参与跨模块身份判定）。
    auto findVariantIndexForTypePattern = [&](const std::string& typeName,
                                             const std::string& cppType) -> int {
        const auto pKey = C.env->resolveTypeIdentity(typeName);
        if (pKey) {
            bool anyUnresolved = false;
            for (size_t k = 0; k < variantIdentities.size(); ++k) {
                const auto& vk = variantIdentities[k];
                if (!vk) { anyUnresolved = true; continue; }
                if (*vk == *pKey) return static_cast<int>(k);
            }
            if (!anyUnresolved) return -1;
        }
        for (size_t k = 0; k < variantCppTypes.size(); ++k) {
            if (variantCppTypes[k] == cppType ||
                (!cppType.empty() && variantCppTypes[k].rfind(cppType + "<", 0) == 0)) {
                return static_cast<int>(k);
            }
        }
        return -1;
    };

    for (size_t i = 0; i < stmt.cases.size(); ++i) {
        const auto& [pattern, body] = stmt.cases[i];
        std::string branchIntro = (i > 0) ? "} else " : "";
        // P2b：本 case 临时注册的视图分支变量名（接口视图分支 ViewRoot 绑定，
        // 分支体生成完毕后 C.syms.viewRootVarNames_.erase 移除，见循环末尾）
        std::string viewTmpVar;

        if (auto* tp = dynamic_cast<const TypePattern*>(pattern.get())) {
            // N-29（FC4-6）：泛型类型模式（`Optional<int> p`）按完整类型 AST 取得带实参的
            //   C++ 类型名；非泛型保持基名映射。identity 键剥离实参（stripTypeArgsAndPtr），
            //   泛型模式不能只按身份判（否则 Box<string> 会错配 Box<int> 变体）⇒ 命中判据
            //   走完整 C++ 拼写精确比较。
            std::string cppType = tp->typeExpr ? C.typeSys->mapType(*tp->typeExpr)
                                               : C.typeSys->mapNamedType(tp->typeName);
            std::string cond;
            std::string binding;
            if (isVariantPtr) {
                // G3（FC4-4，N-33）：定位变体索引——主判据 SymbolKey（跨模块 lib.U 的 A/B 模式
                //   经 resolveTypeIdentity 命中）；无法解析身份的形态（如 Iterator<T> 前缀形态 /
                //   未绑定泛型）才回退 C++ 拼写。
                int idx = -1;
                if (tp->typeExpr) {
                    for (size_t k = 0; k < variantCppTypes.size(); ++k)
                        if (variantCppTypes[k] == cppType) { idx = static_cast<int>(k); break; }
                } else {
                    idx = findVariantIndexForTypePattern(tp->typeName, cppType);
                }
                if (idx >= 0) {
                    // 命中后 cppType 用变体真实 C++ 类型名：
                    // 视图判定（isIfaceViewTypeName）与 ViewRoot 模板参数依赖完整类型名
                    cppType = variantCppTypes[idx];
                    cond = "_match_val->is<" + std::to_string(idx) + ">()";
                    if (!tp->varName.empty()) {
                        std::string varName = meta::AuraNames::safeName(tp->varName);
                        if (C.typeSys->isIfaceViewTypeName(cppType)) {
                            // 缺口 3 修复：接口视图变体分支用 ViewRoot 包裹绑定值
                            // ViewRoot 持 self（适配器指针），分支体内 alloc 触发 GC 时
                            // self 由 GcRootHandle 更新（compact 后 .get() 取最新地址）
                            binding = "auto " + varName + "_raw = _match_val->get<"
                                    + std::to_string(idx) + ">();"
                                    + " aura_rt::ViewRoot<" + cppType + "> " + varName + "("
                                    + varName + "_raw, aura_rt::GcRootScope::ThreadLocal);";
                            // 分支体内访问 varName 走 .get()：临时注册，分支体结束后移除
                            C.syms.viewRootVarNames_.insert(varName);
                            // 视图是值类型（成员访问用 "."，genMethodCall 靠此判定）
                            C.types.valueTypeVarNames_.insert(varName);
                            viewTmpVar = varName;
                        } else {
                            // 步骤 4：值拷贝到独立栈变量 +（堆指针变体）GcRootHandle Ref 模式包裹
                            // 原 auto& 为 Variant storage 槽位引用，分支体内 alloc 后悬垂；
                            // varName_raw 为独立栈变量（get 返回 T&，auto 拷贝为 T 值），
                            // varName 句柄经 ptr_ref_ 引用之 → compact 更新 varName_raw 本体，
                            // genIdentifier 对 varName 生成 .get()（与函数参数 _raw 模式一致）
                            std::string rawName = varName + "_raw";
                            binding = "auto " + rawName + " = _match_val->get<"
                                      + std::to_string(idx) + ">();";
                            if (CgTypeSystem::isGcPointerType(cppType)) {
                                // feature-15 S7-B5（方案 E，G2 点 #28）：变体分支绑定的
                                //   源码名变量 → 帧槽薄句柄。旧轨 GcRootHandle 逐字保留；
                                //   模板实参仍是 `decltype(<rawName>)`（rawName 声明照旧）。
                                binding += " " + rootHandleDeclText("decltype(" + rawName + ")",
                                                                    varName, rawName) + ";";
                                C.syms.gcRootTypes_[varName] = "decltype(" + rawName + ")";
                                gcTmpVars.push_back(varName);
                            } else {
                                // 值类型变体：仅拷贝（无 GC 指针，无需包裹）
                                binding = "auto " + varName + " = _match_val->get<"
                                          + std::to_string(idx) + ">();";
                            }
                        }
                    }
                } else {
                    cond = "false";  // 类型模式与任何变体不匹配（Sema 应已拦截）
                }
            } else if (isOptional) {
                cond = "!_match_val->is_none()";
                if (!tp->varName.empty()) {
                    // 步骤 5：值拷贝到独立栈变量 +（堆元素）GcRootHandle Ref 模式包裹
                    // 原裸指针拷贝在分支体内 alloc 后悬垂；值元素仅拷贝不包裹
                    std::string varName = meta::AuraNames::safeName(tp->varName);
                    if (C.typeSys->isIfaceViewTypeName(elemCppType)) {
                        // 接口/Iterator 视图元素（Optional<Greetable> / Optional<Iterator<int>>）：
                        // 与 variant 接口视图分支（L2083-2095）一致用 ViewRoot 包裹——
                        // 视图是值类型（成员访问用 "."，genMethodCall 靠 C.types.valueTypeVarNames_ 判定），
                        // 分支体内 alloc 后 .get() 重建视图取最新 self（GcRootHandle 不能包裹视图值）
                        binding = "auto " + varName + "_raw = _match_val->unwrap();"
                                + " aura_rt::ViewRoot<" + elemCppType + "> " + varName + "("
                                + varName + "_raw, aura_rt::GcRootScope::ThreadLocal);";
                        C.syms.viewRootVarNames_.insert(varName);
                        C.types.valueTypeVarNames_.insert(varName);
                        viewTmpVar = varName;
                    } else if (elemIsHeap) {
                        std::string rawName = varName + "_raw";
                        // feature-15 S7-B5（方案 E，G2 点 #30）：Optional 堆元素绑定的
                        //   源码名变量 → 帧槽薄句柄（同 #28 口径；模板实参仍用 rawName）。
                        binding = "auto " + rawName + " = _match_val->unwrap();"
                                + " " + rootHandleDeclText("decltype(" + rawName + ")",
                                                           varName, rawName) + ";";
                        C.syms.gcRootTypes_[varName] = "decltype(" + rawName + ")";
                        gcTmpVars.push_back(varName);
                    } else {
                        // 值元素：仅拷贝（无 GC 指针，无需包裹）
                        binding = "auto " + varName + " = _match_val->unwrap();";
                    }
                }
            } else if (mt && dynamic_cast<const UnionSemType*>(mt)) {
                // 全值联合（ValueVariant，feature-05）：与 isVariantPtr 同源的身份定位
                //   （SymbolKey 主判据 + 无法解析身份时的 C++ 拼写回退；N-29 泛型模式按完整拼写）
                int idx = -1;
                if (tp->typeExpr) {
                    for (size_t k = 0; k < variantCppTypes.size(); ++k)
                        if (variantCppTypes[k] == cppType) { idx = static_cast<int>(k); break; }
                } else {
                    idx = findVariantIndexForTypePattern(tp->typeName, cppType);
                }
                if (idx >= 0) {
                    cond = "_match_val.is<" + std::to_string(idx) + ">()";
                    if (!tp->varName.empty())
                        binding = "auto& " + meta::AuraNames::safeName(tp->varName) +
                                  " = _match_val.get<" + std::to_string(idx) + ">();";
                } else {
                    cond = "false";  // 类型模式与任何变体不匹配（Sema 应已拦截）
                }
            } else if (isEnum) {
                // enum（§4.4-⑪，定死唯一写法）：`Color c` ⇒ 恒真兜底 + 绑定；`Red`（裸名变体）
                //   ⇒ **tag 比较** `_match_val._tag == Color::_Tag::Red`（不依赖生成的 operator==，
                //   也不依赖变体单例的定义可见性；两形态表示一致）。
                // 🔴 R-4：判据是**原始名 vs 原始名**（`tp->typeName` 来自 Parser，是 Aura 原始名）
                //   ⇒ 必须比 `enumRawName`；`enumCppName`（= safeName(名)）只用于 C++ 产出侧。
                // 🔴 bug-107（三处同源之③）：判定顺序 = resolveBareEnumPattern（SemType.h 唯一真源），
                //   与 StmtFlow.cpp / ExprInferMisc.cpp **逐字一致**——纯裸名**先查变体表**：
                //   同名变体（`enum type Foo = { Foo, Bar }` 的裸名臂 `Foo`）必须走 tag 比较，
                //   **不得**因 `tp->typeName == enumRawName` 落成 `if (true)`（⇒ `Bar` 臂死代码）。
                //   `Color v`（varName 非空）与裸枚举名 → TypeAll ⇒ 恒真兜底（既有语义不变）。
                const BareEnumPatternKind kind = enumSemType
                    ? resolveBareEnumPattern(*enumSemType, tp->typeName, !tp->varName.empty())
                    : BareEnumPatternKind::Other;
                if (kind == BareEnumPatternKind::TypeAll) {
                    cond = "true";
                    if (!tp->varName.empty())
                        binding = "auto&& " + meta::AuraNames::safeName(tp->varName) + " = _match_val;";
                } else {
                    // Variant（含同名变体）与 Other（Sema 已拦形态的兜底）均按 tag 比较
                    cond = "_match_val._tag == " + enumCppName + "::_Tag::" + meta::AuraNames::safeName(tp->typeName);
                }
            } else {
                // 普通类型：类型静态已知，条件恒真，直接绑定
                cond = "true";
                if (!tp->varName.empty())
                    binding = "auto&& " + meta::AuraNames::safeName(tp->varName) + " = _match_val;";
            }
            cpp << C.indentStr() << branchIntro << "if (" << cond << ") {\n";
            C.out.indentLevel_++;
            if (!binding.empty()) C.writeLine(cpp, binding);
        } else if (dynamic_cast<const ConstantPattern*>(pattern.get())
                   || dynamic_cast<const GroupPattern*>(pattern.get())) {
            // P5：常量 / `|` 分组匹配（if/else if 链，语义等价 C++ switch 多 case 合并）
            std::vector<const ASTNode*> lits;
            if (auto* cp = dynamic_cast<const ConstantPattern*>(pattern.get())) {
                if (cp->value) lits.push_back(cp->value.get());
            } else if (auto* gp = dynamic_cast<const GroupPattern*>(pattern.get())) {
                for (auto& a : gp->alts)
                    if (auto* ap = dynamic_cast<const ConstantPattern*>(a.get()))
                        if (ap->value) lits.push_back(ap->value.get());
            }
            std::string cond;
            for (size_t k = 0; k < lits.size(); ++k) {
                if (k > 0) cond += " || ";
                cond += genConstCond(lits[k]);
            }
            if (cond.empty()) cond = "false";  // 防御：空分组
            cpp << C.indentStr() << branchIntro << "if (" << cond << ") {\n";
            C.out.indentLevel_++;
        } else {
            // wildcard 落在 else 分支
            cpp << C.indentStr() << branchIntro << "{\n";
            C.out.indentLevel_++;
        }

        if (body) {
            if (auto* b = dynamic_cast<const BlockStmt*>(body.get())) {
                // feature-14 U5：match 分支体生成了自己的 `{}`（上方 branchIntro `{`）
                // → opensScope=true，块内声明的 future 在该分支块尾驱动。
                genBlock(cpp, *b, isCoroutine, c, /*opensScope=*/true);
            } else {
                std::string bodyExpr = C.exprs->genExpr(*body, isCoroutine, c);
                C.writeLine(cpp, bodyExpr + ";");
            }
        }

        // P2b：接口视图分支的临时 C.syms.viewRootVarNames_ 注册，分支体生成完毕后移除
        // （嵌套闭包捕获 varName 的分支体内仍能查到，走 genFunExpr 的 Global 转换）
        if (!viewTmpVar.empty()) {
            C.syms.viewRootVarNames_.erase(viewTmpVar);
            C.types.valueTypeVarNames_.erase(viewTmpVar);
        }
        // 步骤 4/5：清理本分支临时注册的 GC 根类型（S9-C3 起只持类型表）
        for (auto& v : gcTmpVars) {
            C.syms.gcRootTypes_.erase(v);
        }
        gcTmpVars.clear();

        C.out.indentLevel_--;
    }

    // 关闭最后一个 if/else 分支
    cpp << C.indentStr() << "}\n";
    C.out.indentLevel_--;
    cpp << C.indentStr() << "}\n";
}

// ============================================================
// 表达式语句
// ============================================================

void CgStmtEmitter::genExprStmt(std::ostream& cpp, const ExprStmt& stmt,
                                 const bool isCoroutine, FunctionGenContext& c) {
    if (stmt.expr)
        C.writeLine(cpp, C.exprs->genExpr(*stmt.expr, isCoroutine, c) + ";");
}

} // namespace Aura
