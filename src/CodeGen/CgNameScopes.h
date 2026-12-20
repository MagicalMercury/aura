#pragma once
// ============================================================
// CgNameScopes.h — feature-24 批 10-A（P5-2）：CodeGen 子系统 CgNameScopes
//   C++ 名作用域（原 CgNameScope.cpp）
//   方法声明自 CodeGen.h 原 CodeGenerator 私有段逐条搬入（签名/static/const/注释不改）。
// ============================================================
#include "CgContext.h"
#include "CgGuards.h"
#include "CgTypes.h"
#include "CgModuleEnv.h"
#include "../AST/ASTNode.h"
#include "../AST/Expr.h"
#include "../AST/Stmt.h"
#include "../AST/Type.h"
#include "../AST/AstWalk.h"
#include "../Diag/DiagnosticEngine.h"
#include "../Metadata/AuraNames.h"
#include <cstdint>
#include <map>
#include <memory>
#include <ostream>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aura {

class CgNameScopes {
public:
    explicit CgNameScopes(CgContext& c) : C(c) {}


    // ---- bug-184：C++ 名作用域栈（详见 C.names.cgNameScopes_ 成员注释）----
    //   push/pop 必须成对；函数入口与 genBlock 用 RAII（CgNameScopeGuard）。
    //   铁律：**只有「存在外层同名」的内层声明才改名**（`<base>_<n>`），其余 cppName
    //   恒等于 `safeName(auraName)` ⇒ 无冲突代码的产物逐字不变（md5 零漂移）。
    //   ⚠️ feature-24 批 9（S2）：CgNameScopeGuard 迁入 CgGuards.h 并持 `CgContext&`
    //      （直接操作 `C.names.C.names.cgNameScopes_` / 共享 helper），不再需要 friend。
    void pushCgNameScope();

    void popCgNameScope();

    // 占据当前层但**不需要改名**的名字（形参 / for 迭代变量 / 接收者）：
    //   它们在自己那层必然首次出现 ⇒ 只登记，C++ 名保持 `safeName`。
    void registerCgName(const std::string& auraName);

    // 声明点：分配 C++ 名。从内向外查同名 ⇒ 有冲突才 `<safeName>_<n>`，否则原样返回。
    std::string declareCgName(const std::string& auraName);

    // 引用点：从当前层向外查找登记；未登记 ⇒ `safeName(auraName)`（全局名 / 内置名回落）。
    [[nodiscard]] std::string resolveCgName(const std::string& auraName) const;
private:
    CgContext& C;
};

} // namespace Aura
