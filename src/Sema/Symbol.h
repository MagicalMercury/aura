#pragma once

#include "SemType.h"
#include "../AST/ASTNode.h"
#include <memory>
#include <string>
#include <vector>

namespace Aura {

// ============================================================
// Symbol ─ 符号表中一个条目
// ============================================================

enum class SymKind {
    Variable,    // let / const
    Parameter,   // 函数/方法参数
    Function,    // fun (顶层函数)
    Method,      // fun (recv Type) name
    TypeAlias,   // type Name = ...
    Interface,   // interface Name { ... }
    GenericParam,// 泛型类型参数 <T>
};

struct SymParam {
    std::string name;
    std::unique_ptr<SemType> type;
    std::unique_ptr<ASTNode> defaultExpr;  // 默认值表达式（跨模块导出 + Sema 调用检查）
    bool hasDefault = false;
};

struct Symbol {
    SymKind  kind;
    std::string name;
    std::unique_ptr<SemType> type; // 符号的类型
    // feature-21 Phase 7：泛型约束（指向 Decl 持有的 WhereClause；Program 全程存活）
    // 用 WhereClause* 而非 Decl* —— 只承载「约束」，避免跨模块携带整棵 AST 的耦合。
    const struct WhereClause* where = nullptr;
    bool isConst = false;  // const 绑定不可重新赋值
    // enum 深只读（change.md §4.4-⑥）：绑定来源是 enum 变体值 ⇒ 其【可达对象图】不可写。
    // ⚠️ 与 isConst 是【两套规则】：本标记只拦「写进值图」，不拦重新绑定（let 语义不变）
    bool readOnly = false;

    // ——— 仅函数/方法 ———
    std::vector<SymParam> params;
    bool throws = false;

    // ——— 仅 TypeAlias ———
    // type 字段存储展开后的类型
    std::vector<std::string> typeParams; // 泛型参数名列表（如 type Stack<T> 的 {"T"}）
    // FC4-7b（N-36）：两遍类型收集的前向占位标记 —— 真（占位尚未解析）时
    //   resolveNamedType 返回 GenericSemType{name} 占位（不报 undefined type、不 clone
    //   占位 ErrorSemType）；TypeDecl 开始解析字段时清除。复用符号表本身，不另造身份表。
    bool forwardPending = false;

    // 构造函数信息（当 fun (self T) T(...) 与 type T = ... 同名时填充）
    std::vector<SymParam> ctorParams;
    std::unique_ptr<SemType> ctorReturnType;
    // feature-24 批 3（B13）：构造器自己的 where（与类型自身的 where 分开存；
    //   导入投影时由 CallableFact::where 填入；调用点优先用它，缺省回退类型 where）。
    const WhereClause* ctorWhere = nullptr;
    // 已声明构造函数（与 ctorParams 非空解耦：无参构造函数的 params 为空，
    // 不能依赖 ctorParams 非空判断"是否有构造函数"）
    bool ctorDeclared = false;

    // ——— 仅 Interface ———
    std::vector<InterfaceSemType::MethodSig> interfaceMethods;

    // ——— 导入符号 ———
    std::string belongsToModule;  // 非空 = 来自此模块的导入
    bool isImported = false;      // 来自 import 注入（永远不透传 re-export）
    bool isPublic = true;  // Phase B: 默认公开（向后兼容：无 pub 时暂不破坏现有行为）
    // feature-24 批 8（D1 残余）：导入符号来源模块 sourcePath（空 = 本地/未知）。
    //   用于跨模块 where 约束 AST 的诊断归属（reportOrigin）。
    std::string originModule;
};

} // namespace Aura
