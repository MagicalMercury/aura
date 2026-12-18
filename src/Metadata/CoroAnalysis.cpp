#include "CoroAnalysis.h"
#include "CrossModuleContext.h"

#include "../AST/Stmt.h"
#include "../AST/Expr.h"
#include "../AST/AstWalk.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"

#include <utility>
#include <vector>

namespace Aura::meta {

// ============================================================
// CoroScanner — 协程挂起点扫描器（实现从 CodeGen/CoroDecide.cpp 上移）
//   visit 分支 / io.async / channel / 闭包穿透规则逐字保留；
//   唯一变化：具名函数/方法判定改为 CoroLookup 回调。
// ============================================================
struct CoroScanner::Impl {
    explicit Impl(CoroLookup lookup, bool ioSync = false, bool skipClosureBody = false,
                  const std::set<std::string>* closureTaskVars = nullptr,
                  const std::set<std::string>* coroClosureNames = nullptr)
        : lookup_(std::move(lookup)), ioSync_(ioSync), skipClosureBody_(skipClosureBody),
          closureTaskVars_(closureTaskVars), coroClosureNames_(coroClosureNames) {}

    // 统一入口：自动区分 Stmt/Expr
    bool scan(const ASTNode& node) {
        if (auto* s = dynamic_cast<const Stmt*>(&node))
            return StmtWalker<Impl>::walk(*s, *this);
        return ExprWalker<Impl>::walk(node, *this);
    }

    // --- Stmt visit ---
    static bool visit(const BlockStmt& n, Impl& self) {
        for (auto& s : n.stmts)
            if (s && self.scanStmt(*s)) return true;
        return false;
    }
    static bool visit(const IfStmt& n, Impl& self) {
        if (n.condition && self.scanExpr(*n.condition)) return true;
        if (n.thenBranch && self.scanStmt(*n.thenBranch)) return true;
        for (const auto& [condition, body] : n.elseIfs) {
            if (condition && self.scanExpr(*condition)) return true;
            if (body && self.scanStmt(*body)) return true;
        }
        if (n.elseBranch && self.scanStmt(*n.elseBranch)) return true;
        return false;
    }
    static bool visit(const WhileStmt& n, Impl& self) {
        if (n.condition && self.scanExpr(*n.condition)) return true;
        if (n.body && self.scanStmt(*n.body)) return true;
        return false;
    }
    static bool visit(const ForStmt& n, Impl& self) {
        if (n.iterable && self.scanExpr(*n.iterable)) return true;
        // bug-11 方向②：for-in 协程 channel（iterable 推断类型 GenericSemType{name=="channel"}）
        // 循环体内 co_await ch->receive() → 函数须标协程，否则 co_await 落非协程函数坏 C++
        // （repro_pure_forin_plain_fn：纯 for-in channel 的普通函数被判 Plain）。仿 isSuspending
        // （L183-188）同构判定；sync.Channel 的 inferredType 为 "sync.Channel"，不匹配不误判
        // （其 receive 阻塞、不需 co_await）。
        if (n.iterable && n.iterable->inferredType) {
            if (auto* g = dynamic_cast<const GenericSemType*>(n.iterable->inferredType))
                if (g->name == "channel") return true;
        }
        if (n.body && self.scanStmt(*n.body)) return true;
        return false;
    }
    static bool visit(const LoopStmt& n, Impl& self) {
        return n.body && self.scanStmt(*n.body);
    }
    static bool visit(const ReturnStmt& n, Impl& self) {
        return n.expr && self.scanExpr(*n.expr);
    }
    static bool visit(const ThrowStmt& n, Impl& self) {
        return n.expr && self.scanExpr(*n.expr);
    }
    static bool visit(const TryCatchStmt& n, Impl& self) {
        if (n.tryBody && self.scanStmt(*n.tryBody)) return true;
        if (n.catchBody && self.scanStmt(*n.catchBody)) return true;
        return false;
    }
    static bool visit(const SyncStmt&, Impl&) {
        // sync 块要求协程上下文
        return true;
    }
    static bool visit(const SyncForStmt&, Impl&) {
        // sync for 展开为 sync + spawn → 协程
        return true;
    }
    static bool visit(const SpawnStmt&, Impl&) {
        // spawn 块要求协程上下文
        return true;
    }
    static bool visit(const MatchStmt& n, Impl& self) {
        if (n.expr && self.scanExpr(*n.expr)) return true;
        for (auto& c : n.cases)
            if (c.body && self.scan(*c.body)) return true;
        return false;
    }
    static bool visit(const ExprStmt& n, Impl& self) {
        return n.expr && self.scanExpr(*n.expr);
    }
    static bool visit(const LetDecl& n, Impl& self) {
        return n.initializer && self.scanExpr(*n.initializer);
    }
    static bool visit(const ConstDecl& n, Impl& self) {
        return n.initializer && self.scanExpr(*n.initializer);
    }
    static bool visit(const BreakStmt&,    Impl&) { return false; }
    static bool visit(const ContinueStmt&, Impl&) { return false; }

    // --- Expr visit ---
    bool visit(const CallExpr& n, Impl& self) {
        if (isSuspending(n)) return true;
        if (n.callee && self.scanExpr(*n.callee)) return true;
        for (auto& a : n.args)
            if (a && self.scanExpr(*a)) return true;
        return false;
    }
    bool visit(const MethodCallExpr& n, Impl& self) {
        if (isSuspending(n)) return true;
        if (n.object && self.scanExpr(*n.object)) return true;
        for (auto& a : n.args)
            if (a && self.scanExpr(*a)) return true;
        return false;
    }
    static bool visit(const BinaryExpr& n, Impl& self) {
        return (n.left  && self.scanExpr(*n.left)) ||
               (n.right && self.scanExpr(*n.right));
    }
    static bool visit(const UnaryExpr& n, Impl& self) {
        return n.operand && self.scanExpr(*n.operand);
    }
    static bool visit(const AssignExpr& n, Impl& self) {
        return (n.target && self.scanExpr(*n.target)) ||
               (n.value  && self.scanExpr(*n.value));
    }
    static bool visit(const ErrorPropagationExpr& n, Impl& self) {
        return n.expr && self.scanExpr(*n.expr);
    }
    static bool visit(const PipeExpr& n, Impl& self) {
        return (n.left  && self.scanExpr(*n.left)) ||
               (n.right && self.scanExpr(*n.right));
    }
    static bool visit(const ConditionalExpr& n, Impl& self) {
        if (n.cond       && self.scanExpr(*n.cond)) return true;
        if (n.thenBranch && self.scanExpr(*n.thenBranch)) return true;
        return n.elseBranch && self.scanExpr(*n.elseBranch);
    }
    static bool visit(const ListExpr& n, Impl& self) {
        for (auto& el : n.elements)
            if (el && self.scanExpr(*el)) return true;
        return false;
    }
    static bool visit(const RecordExpr& n, Impl& self) {
        for (auto& f : n.fields)
            if (f.value && self.scanExpr(*f.value)) return true;
        return false;
    }
    static bool visit(const IndexExpr& n, Impl& self) {
        return (n.object && self.scanExpr(*n.object)) ||
               (n.index  && self.scanExpr(*n.index));
    }
    static bool visit(const MemberAccessExpr& n, Impl& self) {
        return n.object && self.scanExpr(*n.object);
    }
    // 字面量/标识符 — 不产生挂起点
    static bool visit(const IntLiteral&,       Impl&) { return false; }
    static bool visit(const FloatLiteral&,     Impl&) { return false; }
    static bool visit(const StringLiteral&,    Impl&) { return false; }
    static bool visit(const BoolLiteral&,      Impl&) { return false; }
    static bool visit(const NoneLiteral&,      Impl&) { return false; }
    static bool visit(const Identifier&,       Impl&) { return false; }

    // 闭包 — 穿透扫描闭包体：闭包内的 io.xxx / 协程函数调用会传播到外层函数
    // Bug 2-A: 外层函数返回函数类型（fun -> T）时，闭包作为返回值不执行，
    // 闭包体生成普通 lambda（io 走 _sync 路径），其体内挂起点不传播到外层
    static bool visit(const FunExpr& n, Impl& self) {
        if (!self.skipClosureBody_ && n.body)
            for (auto& s : n.body->stmts)
                if (s && self.scanStmt(*s)) return true;
        return false;
    }

private:
    bool scanStmt(const Stmt& s)  { return StmtWalker<Impl>::walk(s, *this); }
    bool scanExpr(const ASTNode& e) { return ExprWalker<Impl>::walk(e, *this); }

    [[nodiscard]] bool isSuspending(const ASTNode& expr) const {
        if (auto* mc = dynamic_cast<const MethodCallExpr*>(&expr)) {
            if (mc->object) {
                if (auto* id = dynamic_cast<const Identifier*>(mc->object.get())) {
                    if (id->name == "io") {
                        // Phase 4: 用 BuiltinRegistry 精确判定是否需要挂起
                        if (BuiltinRegistry::get().methodHasAsync("Io", mc->method))
                            return !ioSync_;
                        return false;  // file_exists / cwd 等无异步版本
                    }
                }
                // 协程 channel send/receive：receiver 推断类型为 GenericSemType "channel"
                // → 需挂起（同步 ThreadChannel 的 inferredType 是 "sync.Channel"，不匹配，
                // 且其 send/receive 是阻塞调用，不在协程判定内）。
                if (mc->object->inferredType) {
                    if (auto* g = dynamic_cast<const GenericSemType*>(mc->object->inferredType)) {
                        if (g->name == "channel"
                            && (mc->method == "send" || mc->method == "receive"))
                            return true;
                    }
                }
                // 用户自定义协程方法调用传播（self.foo() / p.foo()）：receiver 类型
                // （RecordSemType.canonicalName 截取 '<' 前，对齐声明侧 receiverType）+
                // 方法名查 coroFns_（键 = "ReceiverType.methodName"）。与函数侧 CallExpr
                // 传播对称：调用协程方法的方法也被标为协程（否则方法内 co_await 落普通
                // 方法 → 坏 C++）。ioSync_ 不豁免（与 CallExpr 分支一致）。
                // 🔴 feature-20 批 3（报红 B3-5）：**enum 接收者同款传播** —— enum 方法是挂在
                //   壳 struct 上的普通成员函数（§4.4-⑪），声明侧键 = `Color.slow_is_red`（`coroutineFunctions_`
                //   的 `receiverType.methodName`）。漏掉这条 ⇒ 调用 enum 协程方法的函数/方法**不被标协程**
                //   ⇒ 调用点无 co_await、产物 `bool b = <task<bool>>` ⇒ 坏 C++（只有 `g++` 能抓；§4.7.5 验收对象 ⑦）。
                // （CoroLookup 版：Record/Enum 接收者统一交给回调；回调内按类型取键/查 summary）
                if (mc->object->inferredType) {
                    if (lookup_.methodIsCoro
                        && lookup_.methodIsCoro(mc->object->inferredType, mc->method))
                        return true;
                }
                // 额外（plan §3.6）：import 别名/命名空间对象（如 lib.slow()，无 inferredType）
                // → 源码名 "obj.method" 交 fnIsCoro 回调。
                if (auto* id = dynamic_cast<const Identifier*>(mc->object.get())) {
                    if (id->name != "io"
                        && lookup_.fnIsCoro
                        && lookup_.fnIsCoro(id->name + "." + mc->method))
                        return true;
                }
            }
        }
        if (auto* call = dynamic_cast<const CallExpr*>(&expr)) {
            if (auto* id = dynamic_cast<const Identifier*>(call->callee.get())) {
                if (lookup_.fnIsCoro && lookup_.fnIsCoro(id->name)) return true;
                // bug-78：调用协程闭包变量（task 形态 closureTaskVars_ / 旧路径
                // coroClosureNames_）同样是挂起点——闭包体内 d(...) 会生成 co_await
                // invoke，外层闭包须判为协程，否则 co_await 落非协程 __invoke → 坏 C++。
                if (closureTaskVars_ && closureTaskVars_->count(id->name)) return true;
                if (coroClosureNames_ && coroClosureNames_->count(id->name)) return true;
            }
        }
        return false;
    }

    CoroLookup lookup_;
    bool ioSync_ = false;
    bool skipClosureBody_ = false;
    const std::set<std::string>* closureTaskVars_ = nullptr;   // bug-78（可空）
    const std::set<std::string>* coroClosureNames_ = nullptr;  // bug-78（可空）
};

// ============================================================
// CoroScanner pimpl 转发
// ============================================================

CoroScanner::CoroScanner(CoroLookup lookup, bool ioSync, bool skipClosureBody,
                         const std::set<std::string>* closureTaskVars,
                         const std::set<std::string>* coroClosureNames)
    : impl_(std::make_unique<Impl>(std::move(lookup), ioSync, skipClosureBody,
                                   closureTaskVars, coroClosureNames)) {}

CoroScanner::~CoroScanner() = default;

CoroScanner::CoroScanner(CoroScanner&&) noexcept = default;

CoroScanner& CoroScanner::operator=(CoroScanner&&) noexcept = default;

bool CoroScanner::scan(const ASTNode& node) {
    return impl_ && impl_->scan(node);
}

// ============================================================
// CoroAnalysis::run — 模块内固定点
// ============================================================

namespace {

struct PendingFact {
    CallableFact* fact = nullptr;
    const BlockStmt* body = nullptr;
    bool skipClosureBody = false;
    bool ioSync = false;   // 批 5：每函数取 fact->ioSync（#Io{ sync = true }）
};

} // namespace

void CoroAnalysis::run(ModuleSummary& self, const Program& program,
                       const CrossModuleContext& ctx) {
    const std::string selfPath = self.id.path;

    // 类型拼写 → SymbolKey：本模块 summary 尚未 publish，本地类型优先用 self.types
    // 直接构造本模块键；否则走 ctx.resolveTypeName（依赖模块已发布）。
    auto resolveTypeKey = [&](const std::string& spelling) -> std::optional<SymbolKey> {
        const std::string base(stripTypeArgsAndPtr(spelling));
        if (!base.empty() && self.types.contains(base)) return SymbolKey{selfPath, base};
        return ctx.resolveTypeName(selfPath, spelling);
    };

    std::vector<PendingFact> pending;
    for (const auto& d : program.decls) {
        if (!d) continue;
        if (isComptimeDecl(*d)) continue;
        if (auto* f = dynamic_cast<const FunDecl*>(d.get())) {
            auto it = self.funcs.find(f->name);
            if (it == self.funcs.end()) continue;
            if (!f->body) continue;
            PendingFact p;
            p.fact = &it->second.sig;
            p.body = f->body.get();
            p.skipClosureBody = f->returnType
                && dynamic_cast<const FunctionType*>(f->returnType.get()) != nullptr;
            p.ioSync = p.fact->ioSync;
            pending.push_back(p);
            continue;
        }
        if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
            if (!m->body) continue;
            auto key = resolveTypeKey(m->receiverType);
            if (!key) continue;
            const MethodFact* mf = nullptr;
            const auto idxIt = self.methodsByReceiver.find(*key);
            if (idxIt != self.methodsByReceiver.end()) {
                for (const MethodFact* cand : idxIt->second) {
                    if (!cand) continue;
                    if (cand->sig.name != m->name) continue;
                    if (cand->isConstructor != m->isConstructor) continue;
                    mf = cand;
                    break;
                }
            }
            if (!mf) continue;
            PendingFact p;
            p.fact = const_cast<CallableFact*>(&mf->sig);
            p.body = m->body.get();
            p.skipClosureBody = m->returnType
                && dynamic_cast<const FunctionType*>(m->returnType.get()) != nullptr;
            p.ioSync = p.fact->ioSync;
            pending.push_back(p);
            continue;
        }
        if (auto* iface = dynamic_cast<const InterfaceDecl*>(d.get())) {
            const SymbolKey ifaceKey{selfPath, iface->name};
            const auto idxIt = self.methodsByReceiver.find(ifaceKey);
            if (idxIt == self.methodsByReceiver.end()) continue;
            for (auto& im : iface->methods) {
                if (!im.defaultBody) continue;
                const MethodFact* mf = nullptr;
                for (const MethodFact* cand : idxIt->second) {
                    if (cand && cand->ifaceDefaultDecl == &im) { mf = cand; break; }
                }
                if (!mf) continue;
                PendingFact p;
                p.fact = const_cast<CallableFact*>(&mf->sig);
                p.body = im.defaultBody.get();
                p.skipClosureBody = im.returnType
                    && dynamic_cast<const FunctionType*>(im.returnType.get()) != nullptr;
                p.ioSync = p.fact->ioSync;   // 接口默认方法恒 false（builder 不填）
                pending.push_back(p);
            }
            continue;
        }
    }

    // 固定点：只增不减，直到一轮无新增（上限同旧 decideCoro 固定点的 16 轮）
    constexpr int kMaxCoroPasses = 16;
    bool changed = true;
    for (int pass = 0; pass < kMaxCoroPasses && changed; ++pass) {
        changed = false;
        CoroLookup lookup;
        lookup.fnIsCoro = [&self, &ctx, &selfPath](const std::string& name) -> bool {
            if (const FuncFact* f = self.func(name)) return f->sig.isCoroutine;
            if (auto r = ctx.resolve(selfPath, name, CrossModuleContext::Space::Value)) {
                if (r->module) {
                    if (const FuncFact* f2 = r->module->func(r->key.name))
                        return f2->sig.isCoroutine;
                }
            }
            return false;
        };
        lookup.methodIsCoro = [&self, &ctx, &selfPath, &resolveTypeKey](
                                  const SemType* rt, const std::string& method) -> bool {
            if (!rt) return false;
            std::string typeName;
            if (auto* r = dynamic_cast<const RecordSemType*>(rt)) {
                typeName = r->canonicalName;
            } else if (auto* e = dynamic_cast<const EnumSemType*>(rt)) {
                typeName = !e->canonicalName.empty() ? e->canonicalName : e->name;
            } else {
                return false;
            }
            if (typeName.empty()) return false;
            auto key = resolveTypeKey(typeName);
            if (!key) return false;
            if (key->modulePath == selfPath) {
                const MethodFact* mf = self.method(*key, method);
                return mf && mf->sig.isCoroutine;
            }
            const ModuleSummary* m = ctx.summary(key->modulePath);
            if (!m) return false;
            const MethodFact* mf = m->method(*key, method);
            return mf && mf->sig.isCoroutine;
        };
        for (auto& p : pending) {
            if (!p.fact || p.fact->isCoroutine) continue;
            CoroScanner scanner(lookup, p.ioSync, p.skipClosureBody);
            if (scanner.scan(*p.body)) {
                p.fact->isCoroutine = true;
                changed = true;
            }
        }
    }
}

} // namespace Aura::meta
