// ============================================================
// feature-21 Phase 3 · S2：编译期可见声明索引 DeclIndex
//
// 权威：change.md §4.5（`change.md:525-691`）
// 简报：scripts/f21_p3_s2_brief.md
//
// 登记口径（P3C-13，feature-21 P8 阶段 4 修订）：
//   - 顶层 `FunDecl`（普通 `fun` 与 `#fun` 都登记，`isComptime` 只做标记）。
//   - 顶层 `MethodDecl`：构造器**不**登记；`#X` 接收者的编译期方法**登记**并置
//     `isComptime`（P8 阶段 4：形态 5/6 的 `#Command{...}.describe()` 需要它可被调用）。
//   - `#type` / `#const` 等非函数声明不进索引。
//
// 可见性（feature-24 批 7 / D2 起）：**唯一实现** = CrossModuleContext::visibleDecls /
// resolveAll（本模块全部 ∪ 直接 import 的 public DeclSymbol；builtin 按 D4）。本索引只
// 做「可见声明 → FunInfo/MethodInfo」的投影：同模块优先（含私有）；跨模块多个同名候选
// ⇒ ambiguous。**无 context（未 setContext）时一律返回 nullptr，不退回旧扫描**。
// ============================================================

#pragma once
#include "../AST/Stmt.h"
#include "../Metadata/DeclSymbols.h"
#include "../Metadata/SymbolKey.h"
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aura::meta { class CrossModuleContext; }

namespace Aura::ct {

struct FunInfo {
    const FunDecl* decl = nullptr;
    std::vector<std::string> typeParams;   // 显式 <...> 或签名中的 <T> 顺序
    bool isComptime = false;
    std::string modulePath;
    bool isPublic = false;
};

struct MethodInfo {
    const MethodDecl* decl = nullptr;
    std::vector<std::string> typeParams;
    std::string modulePath;
    bool isPublic = false;
    bool isComptime = false;   // feature-21 P8：`#X` 接收者的编译期方法（形态 5/6）
};

class DeclIndex {
public:
    // 多文件：对每个模块调用一次；单文件：只调一次。仅登记声明（可配 setContext 使用）。
    void addModule(const std::string& modulePath, const Program& program);

    // feature-24 批 7（D3）：统一可见性/身份上下文（必须接线；未接时 find 一律 nullptr）。
    //   setContext 会同步 xmod 全部 entries 的 decls（含 builtin 伪模块）。
    void setContext(const meta::CrossModuleContext* ctx);
    // feature-24 批 8（A11，D2）：Evaluator/EvalPass 经此读取统一 context（importsOf 等），
    //   不复制 import 表；未接线时为 nullptr。
    const meta::CrossModuleContext* context() const { return ctx_; }

    // 可见性：同模块优先；跨模块按统一可见性（直接 import 的 public / builtin）唯一；多候选 ⇒ ambiguous。
    const FunInfo* fun(const std::string& name, const std::string& currentModule,
                       bool* ambiguous = nullptr) const;
    const MethodInfo* method(const std::string& receiverType, const std::string& name,
                             const std::string& currentModule,
                             bool* ambiguous = nullptr) const;
    // feature-21 P8（2.11）：某接收者类型的全部可见方法（声明序、按方法名去重）。
    //   供编译期 `#reflect.Type.methods()` 的声明骨架视图。
    std::vector<const MethodInfo*> methodsOf(const std::string& receiverType,
                                             const std::string& currentModule) const;

    // feature-24 批 7（D2）：按 key（modulePath + name）精确查找，**不经过可见性**。
    const FunInfo* findByKey(const meta::SymbolKey& key) const;
    const MethodInfo* findMethodByKey(const meta::SymbolKey& key) const;

private:
    void registerFun(const std::string& modulePath, const FunDecl* f);
    void registerMethod(const std::string& modulePath, const MethodDecl* m);

    const meta::CrossModuleContext* ctx_ = nullptr;
    std::vector<std::unique_ptr<FunInfo>> funs_;
    std::vector<std::unique_ptr<MethodInfo>> methods_;
    std::unordered_map<const Decl*, const FunInfo*> funByDecl_;
    std::unordered_map<const Decl*, const MethodInfo*> methodByDecl_;
};

} // namespace Aura::ct
