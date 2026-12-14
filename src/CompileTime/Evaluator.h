// ============================================================
// feature-21 Phase 3 · S4：编译期表达式求值器 Evaluator（header）
//
// 权威：change.md §4.6（`change.md:695-805` header / `:807-834` 生命周期 /
//       `:836-890` 表达式分派 / `:892-1043` 7 个 eval* / `:1045-1148` 语句 /
//       `:1152-1340` 调用层 / `:1342-1357` #compile_error）
//       与 §4.6.1（`:1359-1446` 辅助 / `:1448-1534` 内建白名单）
// 简报：scripts/f21_p3_s4_brief.md
//
// 本批范围（S4）：以 §4.6「语句与流程」替换 S3 的 evalBlock 占位，
//   并补齐 S3 登记的缺口——泛型 Unknown 升级（四-2-5）、
//   maxMemoryBytes 计费（四-2-1）、pushFrame/popFrame 接线（四-2-2）、
//   用户方法实参单次求值（四-2-3）、运行期变量判据（四-2-4）。
// ============================================================

#pragma once
#include "DeclIndex.h"
#include "Value.h"
// bug-120 方案 B：求值协程帧上堆，消除 C++ 递归栈深。
#include "task.h"
#include "../Diag/DiagnosticEngine.h"
#include <climits>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Aura::ct {

class MetaRegistry;
class MountTable;
// feature-21 Phase 5 §7：类型索引（定义见 `CompileTime/TypeIndex.h`，此处仅前置声明）。
class TypeIndex;
// feature-21 Phase 5c（§3.1/F3）：`#reflect.Target` 视图的数据来源（定义见
// `CompileTime/MountTable.h`）。F3：前向声明必须写在本命名空间内，
// **不能**写 `struct ct::MountRecord;`（那样会声明出 `Aura::ct::ct::MountRecord`）。
struct MountRecord;

struct EvalFailure {
    const ASTNode* node = nullptr;
    std::string message;
    // S5（S4 报红 §5-2）：求值栈快照（由内向外，末项最外层）。
    // `change.md:716-719` 只有 {node, message}，此处按简报 B-2 增补。
    std::vector<std::string> stack;
};

struct EvalLimits {
    std::size_t maxSteps = 1000000;
    std::size_t maxMemoryBytes = 64ull * 1024 * 1024;
    int maxCallDepth = 256;
};

enum class Flow { Normal, Return, Break, Continue };

struct EvalResult {
    Flow flow = Flow::Normal;
    Value value;
};

using TypeEnv = std::map<std::string, std::shared_ptr<TypeInfo>>;

struct Env {
    std::unordered_map<std::string, Value> locals;
    TypeEnv typeEnv;
    Env* parent = nullptr;
    bool lookup(const std::string& name, Value& out) const;
    const std::shared_ptr<TypeInfo>* lookupType(const std::string& name) const;
    void define(const std::string& name, Value v);
    // 赋值目标解析：沿 parent 链找到可写绑定（S5：`x = ...` 需要）。
    Value* lookupMutable(const std::string& name);
};

class Evaluator {
public:
    Evaluator(DiagnosticEngine& diag, const DeclIndex& index,
              std::string modulePath, const EvalLimits& limits);
    Task<Value> evalExpr(const ASTNode& expr, Env& env);
    Task<EvalResult> evalBlock(const BlockStmt& block, Env& env);
    Task<Value> evalMetaCall(const MetaCallExpr& call, Env& env);
    void setRuntimeNames(std::set<std::string> names);

    // feature-21 Phase 4a §4.1：元数据注入与阶段（A = Meta，C = Expr）。
    enum class EvalPhase { Meta, Expr };
    void setMetaRegistry(const MetaRegistry* r) { metaRegistry_ = r; }
    void setMountTable(const MountTable* m) { mountTable_ = m; }
    void setEvalPhase(EvalPhase p) { phase_ = p; }
    // feature-21 Phase 5 §7（R8）：类型索引注入（条目 id 来源）。
    void setTypeIndex(const TypeIndex* t) { typeIndex_ = t; }
    // feature-21 Phase 5c（§3.2/N7）：`#reflect.Target` 视图构造器——`EvalPass` 的
    // 谓词求值阶段要调它，故必须 public（N7）。
    Value makeTargetView(const ct::MountRecord& rec);
    // feature-21 Phase 7：构造 `#reflect.Type` 视图（Sema 侧 `by #f` 用）
    // 审查 1.14：id 用 **uint32_t**（与匿名 namespace 的 makeTypeView(name, kind, uint32_t id) 一致）
    static Value makeReflectTypeView(const std::string& name, const std::string& kind, std::uint32_t id);
    // feature-21 Phase 5c（§3.1/N1）：bool 返回的挂载谓词调用包装——`EvalPass::evalOneBy`
    // 直接调用，故必须 public。唯一的 bool 返回值校验点（M2/F5）。
    bool callMountPredicate(const FunDecl& f, const std::vector<std::string>& typeParams,
                            const Value& target, const ASTNode& at);
    // feature-21 Phase 6（N2）：注解器调用 + 返回 Code 校验（D7）——`AnnotatePass` 直接调用，
    // 故必须 public（与 `callMountPredicate` 同口径：无自由变量的全新 Env）。
    Value callAnnotator(const FunDecl& f, const std::vector<std::string>& typeParams,
                        std::vector<Value> args, const std::string& targetParam,
                        const ASTNode& at);

    // feature-21 Phase 5c（§3.2/F9）：仅挂载谓词求值期间非空的「当前挂载记录」，
    // 是 `#reflect.target()` / `#reflect.metadata()` 的数据来源。
private:
    const ct::MountRecord* currentMount_ = nullptr;        // 仅挂载谓词求值期间非空

public:
    void setCurrentMount(const ct::MountRecord* r) { currentMount_ = r; }

    // F9：嵌套类（可访问外围 private）；RAII 保证异常路径复位（B7）
    struct CurrentMountGuard {
        Evaluator& ev;
        const ct::MountRecord* saved;
        CurrentMountGuard(Evaluator& e, const ct::MountRecord* r)
            : ev(e), saved(e.currentMount_) { ev.currentMount_ = r; }
        ~CurrentMountGuard() { ev.currentMount_ = saved; }
        CurrentMountGuard(const CurrentMountGuard&) = delete;
        CurrentMountGuard& operator=(const CurrentMountGuard&) = delete;
    };

private:
    // ---- feature-21 Phase 6 ----
    // F1：evalBlock 每层新建 Env（Evaluator.cpp:713-716），形参在 callFun 的 local 里。
    //     evalQuote 沿 parent 上溯到本帧为止：可见形参/外层 let，不吃调用者局部变量。
    const Env* functionFrame_ = nullptr;
    std::string frameTargetParam_;            // M2：当前帧的 target 形参名（普通 #fun = 空串）

    // A 部分：引述求值。`targetParam` = target 形参名（可为空）。
    Task<Value> evalQuote(const QuoteExpr& q, Env& env, const std::string& targetParam);

public:
    // ---- feature-21 Phase 6（F1 + M2）：函数调用帧守卫 ----
    // 同时携带本帧的 target 形参名：普通 callFun 传空串 ⇒ 内层 `Aura{}` 不会误用外层注解器的 target。
    struct FunctionFrameGuard {
        Evaluator& ev;
        const Env* savedFrame;
        std::string savedTarget;
        FunctionFrameGuard(Evaluator& e, const Env* f, std::string targetParam)
            : ev(e), savedFrame(e.functionFrame_),
              savedTarget(std::move(e.frameTargetParam_)) {
            ev.functionFrame_ = f;
            ev.frameTargetParam_ = std::move(targetParam);
        }
        ~FunctionFrameGuard() {
            ev.functionFrame_ = savedFrame;
            ev.frameTargetParam_ = std::move(savedTarget);
        }
        FunctionFrameGuard(const FunctionFrameGuard&) = delete;
        FunctionFrameGuard& operator=(const FunctionFrameGuard&) = delete;
    };

private:
    // feature-21 Phase 5c（§3.3）：`#reflect.metadata()` 的视图构造（Config 摊平）。
    Value makeMetadata(const ct::MountRecord& rec);           // Metadata{annotator,config}
    Value makeConfig(const ct::MountRecord& rec);             // 摊平 Config（names/elems）

    // feature-21 Phase 4a §4.3：编译期构造（`#X{...}`）
    Task<Value> evalMetaConstruct(const MetaConstructExpr& e, Env& env);
    // 值层粗匹配（TypeExpr → 名字；复杂类型放行，交给 Sema 精确校验）
    bool valueMatchesTypeExpr(const Value& v, const TypeExpr& t) const;
    // feature-21 Phase 4b §4.5：`#reflect.type_of` / `#reflect.type_equal` 最小实现。
    // `type_of` 产 `\x1freflect.Type` 记录；`type_equal` 4b 按 name 字段近似比较。
    Task<Value> evalReflectTypeOf(const Value& v, const ASTNode& at);
    bool evalReflectTypeEqual(const Value& a, const Value& b, const ASTNode& at);
    // feature-21 P8（2.11 / F32）：`#reflect.Type` 的 fields()/methods()/params()。
    //   数据源 = TypeIndex 的声明骨架（**不是**运行期 kTypeTable）。
    Task<Value> typeViewMembers(const Value& obj, const std::string& name, const ASTNode& at);

    Task<Value> evalCall(const CallExpr& call, Env& env, bool comptime);
    Task<Value> evalMethod(const MethodCallExpr& call, Env& env);
    Task<Value> evalBinary(const BinaryExpr& e, Env& env);
    Task<Value> evalUnary(const UnaryExpr& e, Env& env);
    Task<Value> evalIndex(const IndexExpr& e, Env& env);
    Task<Value> evalAssign(const AssignExpr& e, Env& env);
    Task<Value> evalMember(const MemberAccessExpr& e, Env& env);
    Task<Value> evalMetaMember(const MetaMemberExpr& e, Env& env);
    Task<Value> evalRecord(const RecordExpr& e, Env& env);
    Task<Value> evalList(const ListExpr& e, Env& env);
    Task<Value> callFun(const FunDecl& f, const std::vector<std::string>& typeParams,
                        std::vector<Value> args,
                        const std::vector<std::string>& explicitTypes, Env& callerEnv,
                        const std::string& targetParam = {});
    Task<Value> callMethod(const MethodDecl& m, const std::vector<std::string>& typeParams,
                           Value self, std::vector<Value> args,
                           const std::vector<std::string>& explicitTypes, Env& callerEnv);
    // bug-122：方法分派（内建白名单 → record 用户方法 → 明确失败）从 `evalMethod`
    // 抽出，供 `evalMetaCall` 处理 `#f(...).m(...)` 的 `MetaMemberExpr` callee 复用。
    Task<Value> callMethodOn(Value obj, const std::string& name,
                             const std::vector<std::unique_ptr<ASTNode>>& args,
                             Env& env, const ASTNode& at);
    Task<Value> callBuiltin(const std::string& name, const CallExpr& call, Env& env);
    Task<std::optional<Value>> callBuiltinMethod(
        const std::string& name, const Value& obj,
        const std::vector<std::unique_ptr<ASTNode>>& args,
        Env& env, const ASTNode& at);
    Task<Value> evalCompileError(const MetaCallExpr& call, Env& env);

    void unify(const TypeExpr& pattern, const std::shared_ptr<TypeInfo>& actual,
               std::map<std::string, std::shared_ptr<TypeInfo>>& typeEnv,
               const ASTNode& at);
    std::shared_ptr<TypeInfo> typeOf(const Value& v);
    std::shared_ptr<TypeInfo> parseTypeInfo(const std::string& name);
    static std::string typeNameOf(const TypeExpr& t);
    static std::string typeNameOfInfo(const TypeInfo& t);
    // feature-21 Phase 5c（§3.1）：`#reflect.Target` / `#reflect.ParamSpec` 视图的组成部分。
    // 三者只服务 `makeTargetView`，保持在 private。
    static std::string targetNameOf(const Decl& d);                  // B5/N11
    static std::string kindNameOfInfo(const TypeInfo& t);            // Y4/N14
    Value makeParamSpec(const Param& p);                      // 每参数视图
    // feature-21 Phase 5 §7.4（R8/R7）：必须成员化——前者读私有 `typeIndex_`，
    // 后者调成员 `typeNameOfInfo`（`ct::TypeInfo` 没有 toString）。
    uint32_t typeIndexIdOf(const std::string& name, const std::string& modulePath) const;
    static std::string elemTypeName(const Value& v);
    static bool sameType(const std::shared_ptr<TypeInfo>& a,
                         const std::shared_ptr<TypeInfo>& b);
    [[nodiscard]] static bool isForbiddenRoot(const std::string& name);

    void step(const ASTNode& node);
    [[noreturn]] void fail(const ASTNode& node, const std::string& msg) const {
        // S5：抛出时快照求值栈（`EvalFailure` 已有 stack 字段）。
        throw EvalFailure{.node = &node, .message = msg, .stack = stack_};
    }
    void pushFrame(const std::string& fn, int line, int col);
    void popFrame();

    // S4：求值栈 / 调用深度的 RAII 守卫——`evalBlock` 里的 `fail` 以异常
    // 方式展开，成对调用会在异常路径漏 `popFrame`/`--depth_`，故交给析构。
    struct CallGuard {
        Evaluator& ev;
        CallGuard(Evaluator& e, const std::string& fn, int line, int col) : ev(e) {
            e.pushFrame(fn, line, col);
            ++e.depth_;
        }
        ~CallGuard() {
            --ev.depth_;
            ev.popFrame();
        }
        CallGuard(const CallGuard&) = delete;
        CallGuard& operator=(const CallGuard&) = delete;
    };

    // S4：`EvalLimits::maxMemoryBytes` 计费（change.md 只声明字段、无计费点）。
    // 计费口径：每次**新建** list/record/string 按其 payload 递归计一次；
    // `memory_` 单调递增、不回收，作为「累计分配量」上界的近似。
    void chargeMemory(std::size_t bytes, const ASTNode& node);
    static std::size_t valueBytes(const Value& v);
    [[nodiscard]] static bool isBuiltinMethod(const std::string& name);
    [[nodiscard]] static bool isUnresolvedType(const std::shared_ptr<TypeInfo>& t);

    // ==== bug-121：编译期容器身份 ====
    // 每次**新建** list / Optional 值分配一个单调递增的非 0 身份；`==` / `!=` 对
    // 这两类值走身份比较（同一绑定/别名相等，两个独立构造不相等）。
    // record / Enum 不赋身份（走内容/变体比较，主人裁定）。
    std::uint64_t newIdentity() { return nextIdentity_++; }
    std::uint64_t nextIdentity_ = 1;

    DiagnosticEngine& diag_;
    const DeclIndex& index_;
    std::string modulePath_;
    EvalLimits limits_;
    std::size_t steps_ = 0;
    std::size_t memory_ = 0;
    int depth_ = 0;
    std::set<std::string> runtimeNames_;
    std::vector<std::string> stack_;

    // feature-21 Phase 5 §5.1（建模甲）：预定义绑定表——`#reflect` 等内建名字
    // 由构造时注入，`evalExpr` 的 `MetaValueRefExpr` 分支查表取代 4b 的名字特判。
    // 值为 `Kind::Record` + `s == "\x1freflect"` 标记（`callMethodOn` 仍按标记分派）。
    std::unordered_map<std::string, Value> builtinBindings_;

    // feature-21 Phase 4a §4.1：元数据依赖与当前求值阶段。
    const MetaRegistry* metaRegistry_ = nullptr;
    const MountTable* mountTable_ = nullptr;
    EvalPhase phase_ = EvalPhase::Expr;
    // feature-21 Phase 5 §7（审查 🔴-4）：类型索引（`EvalPass` 注入；空 ⇒ id 取 0）。
    const TypeIndex* typeIndex_ = nullptr;
};

} // namespace Aura::ct
