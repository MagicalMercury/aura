#pragma once
// ============================================================
// TypeFacts — 类型/默认值事实（P2-1 影子；Sema 检查在批 3）
//
// 本文件只放「纯判定」：
//   · isPortableDefault          P0-2 导出默认值可移植性谓词（plan §4.4.1）
//   · classifyClosureReturn      B6 F 家族返回分类（复刻 DeclFun.cpp:415-455）
//   · isFuncAliasType / aliasTemplateParamsOf  B7 别名分类辅助
//   · collectTParamsForClassify / collectFunTParamsForClassify
//     与 CodeGen::collectTParams / collectFunTParams 同判据的分类版
// ============================================================
#include "ModuleSummary.h"   // ClosureReturnKind
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aura {
struct ASTNode;
struct FunDecl;
struct TypeDecl;
struct TypeExpr;
struct SemType;
}

namespace Aura::meta {

// ------------------------------------------------------------
// P0-2：默认值可移植性谓词（纯语法/作用域判定；不含语义上下文）
//   可移植类别（plan §4.4.1）：
//     1. 字面量 int/float/string/bool/none
//     2. Unary/Binary/Conditional 递归全可移植
//     3. 自包含闭包字面量（FunExpr）：体内自由标识符只允许闭包自身形参/局部声明
//        （含嵌套闭包形参/声明）∪ enclosingTypeParams；类型标注只允许类型形参 /
//        内置基础类型名。record/list 字面量、成员访问、调用（闭包体对自身形参的
//        调用除外）一律不可移植。
//     4. 其它一律禁止（顶层 Identifier / 成员访问 / 调用 / record/list 字面量 /
//        index / assign / pipe / error-propagation ...）。
// enclosingTypeParams：外层可调用对象的类型参数名（含 receiver 泛型参数）。
// ------------------------------------------------------------
bool isPortableDefault(const ASTNode& expr,
                       const std::set<std::string>& enclosingTypeParams);

// ------------------------------------------------------------
// B6：F 家族返回分类（逐字复刻 CodeGenerator::funSignature 的 isGenClosureRet 分支）
//   tparams：调用方按 collectFunTParams 规则传入（见下）
//   aliasTemplateParams / registeredTypes：CodeGen 旧表（typeAliasTemplateParams_ /
//     registeredTypes_）；registeredTypes 的 value = 是否堆类型。注意 builder 把
//     用户接口名也以 false 放进 registeredTypes（等价于旧 interfaceNames_ 排除）。
// ------------------------------------------------------------
ClosureReturnKind classifyClosureReturn(
    const FunDecl& decl,
    const std::vector<std::string>& tparams,
    const std::unordered_map<std::string, std::vector<std::string>>& aliasTemplateParams,
    const std::unordered_map<std::string, bool>& registeredTypes);

// ------------------------------------------------------------
// B7：别名分类辅助
// ------------------------------------------------------------
// TypeFact::aliasIsFunc：别名指向的语义类型是函数类型（FuncSemType）。
bool isFuncAliasType(const SemType* type);

// TypeFact::aliasTemplateParams：与 CodeGen genTypeDecl 填 typeAliasTemplateParams_ 同口径：
//   记录类型：decl.typeParams，否则扫字段里的直接 GenericTypeRef；
//   枚举：从不登记（空）；
//   其它类型：decl.typeParams，否则按类型表达式收集泛型名；
//   仅当非空时进入旧表（返回空 = 不进入）。
std::vector<std::string> aliasTemplateParamsOf(
    const TypeDecl& decl,
    const std::unordered_map<std::string, std::vector<std::string>>& aliasTemplateParams,
    const std::unordered_map<std::string, bool>& registeredTypes);

// ------------------------------------------------------------
// CodeGen::collectTParams / collectFunTParams 的分类版（DeclTParams.cpp:12-151）
//   只用于分类，不参与生成；判据逐条与 CodeGen 版一致（内置接口名排除合并进
//   registeredTypes 的 contains 判定：builder 会把用户接口名以 false 放进去）。
// ------------------------------------------------------------
void collectTParamsForClassify(
    const TypeExpr& type,
    std::set<std::string>& out,
    const std::unordered_map<std::string, std::vector<std::string>>& aliasTemplateParams,
    const std::unordered_map<std::string, bool>& registeredTypes);

std::vector<std::string> collectFunTParamsForClassify(
    const FunDecl& decl,
    const std::unordered_map<std::string, std::vector<std::string>>& aliasTemplateParams,
    const std::unordered_map<std::string, bool>& registeredTypes);

} // namespace Aura::meta
