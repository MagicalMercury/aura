#pragma once
// ============================================================
// CgGuards.h — feature-24 批 9（S1/D2，plan §6.1/§6.4）：CodeGen RAII 守卫
//
// 五个守卫全部持 `CgContext&`（不再持 `CodeGenerator&`）：
//   IterVarGuard / CgNameScopeGuard / DeclWhereScope / IoSyncScope / FrameIdGuard。
//   · 原嵌套类 DeclWhereScope / IoSyncScope / FrameIdGuard 与文件尾的
//     IterVarGuard / CgNameScopeGuard 统一迁入本头（CodeGen.h 不再定义）；
//   · 名字作用域 push/pop 与根帧发射抽为内联共享 helper（单一实现）；
//   · FrameIdGuard 的构造/析构实现见 CgContext.cpp（`FrameIdGuard::` 限定名；批 10-A 从 CodeGen.cpp 搬入）。
// ============================================================
#include "CgContext.h"

#include <ostream>
#include <string>
#include <unordered_map>

namespace Aura {

// ---- bug-184：C++ 名作用域的共享 push/pop（单一实现）----
//   ⚠️ 首次 push 前必须**先垫上全局层 L0**：否则本次 emplace 出来的层在栈里是唯一
//   一层（size==1），pop 的栈底守卫（size>1 才弹）会把它当成 L0 永不弹出 ⇒ 该函数的
//   形参名泄漏到全局层，后续同名 `let` 被误判冲突而改名。
//   （实战：H5/G4 spawn 用例里 `bump` 的形参 `b` 泄漏，导致 `main` 的 `let b` 变 `b_1`。）
inline void cgPushNameScope(CgContext& C) {
    auto& scopes = C.names.cgNameScopes_;
    if (scopes.empty()) scopes.emplace_back();
    scopes.emplace_back();
}

inline void cgPopNameScope(CgContext& C) {
    // 栈底（全局层）永不出栈，见 bug-184 设计铁律 2。
    auto& scopes = C.names.cgNameScopes_;
    if (scopes.size() > 1) scopes.pop_back();
}

// ---- feature-15 S6：帧声明发射（S9-C7 起无条件发射）----
// 原 `CodeGenerator::emitRootFrame` 的三行体；`FrameIdGuard` 与成员函数共用本 helper。
inline void cgEmitRootFrame(CgContext& C, std::ostream& out) {
    C.fn.currentFrameId_ = C.fn.nextFrameSeq_++;     // 分配新 id（由 FrameIdGuard 的析构负责恢复外层）
    C.fn.frameEmitted_   = true;
    out << "  aura_rt::RootFrame _rf_" << C.fn.currentFrameId_ << ";\n";
}

// 作用域屏蔽 guard：临时移出 GC 根**类型表**，析构时恢复
// （修复：类型表无作用域清理，与其他作用域同名 GC 根变量状态残留会导致同名标识符
//   被误判生成 .get()；用于 for 迭代变量、spawn 闭包参数等）
// feature-15 S9-C3：判据统一到 `gcRootTypes_` 后，本 guard 只持类型表（原名字集已删）。
struct IterVarGuard {
    CgContext& C;
    std::string name;
    bool hadType;
    std::string savedType;
    IterVarGuard(CgContext& c, const std::string& n)
        : C(c), name(n), hadType(false) {
        auto& types = C.syms.gcRootTypes_;
        auto it = types.find(n);
        if (it != types.end()) { savedType = it->second; types.erase(it); hadType = true; }
    }
    ~IterVarGuard() {
        if (hadType) C.syms.gcRootTypes_[name] = savedType;
    }
};

// ---- bug-184：C++ 名作用域的 RAII 守卫 ----
//   用于「函数层」（形参层）与其它需要独立命名层、但出口有多处 return 的场合。
//   与 genBlock 内的块层 push/pop 配对规则一致：C++ 真开了 `{}` 才可有新层。
struct CgNameScopeGuard {
    CgContext& C;
    explicit CgNameScopeGuard(CgContext& c) : C(c) { cgPushNameScope(C); }
    ~CgNameScopeGuard() { cgPopNameScope(C); }
    CgNameScopeGuard(const CgNameScopeGuard&) = delete;
    CgNameScopeGuard& operator=(const CgNameScopeGuard&) = delete;
};

// A2：`currentDeclWhere_` 的 RAII 进出（`genFunDecl` / `genMethodDecl` 函数体入口）。
//   用 RAII 而**不是**手动 save/restore：两个入口都有多条早退路径（declarationsOnly /
//   构造器分支 / enum 硬失败），漏恢复会让下一个函数的 where 约束串味。
struct DeclWhereScope {
    CgContext& C;
    const WhereClause* saved_;
    DeclWhereScope(CgContext& c, const WhereClause* w)
        : C(c), saved_(c.fn.currentDeclWhere_) { C.fn.currentDeclWhere_ = w; }
    ~DeclWhereScope() { C.fn.currentDeclWhere_ = saved_; }
    DeclWhereScope(const DeclWhereScope&) = delete;
    DeclWhereScope& operator=(const DeclWhereScope&) = delete;
};

// feature-24 批 5：`#Io{ sync = true }` 函数级 io 同步的 RAII 进出
//   （genFunDecl / genMethodDecl 入口按声明 Fact 设置；所有早退路径自动恢复）。
//   generate 入口基础值 false；spawn/sync thread 的临时 true 语义不变。
struct IoSyncScope {
    CgContext& C;
    bool saved_;
    IoSyncScope(CgContext& c, bool v) : C(c), saved_(c.mod.ioSync_) { C.mod.ioSync_ = v; }
    ~IoSyncScope() { C.mod.ioSync_ = saved_; }
    IoSyncScope(const IoSyncScope&) = delete;
    IoSyncScope& operator=(const IoSyncScope&) = delete;
};

// P0-2：帧上下文 RAII 守卫（构造 push + 发帧声明，析构 pop 恢复外层帧上下文）。
//   构造/析构实现见 CgContext.cpp（`FrameIdGuard::FrameIdGuard` / `~FrameIdGuard`）。
struct FrameIdGuard {
    CgContext& C;
    FrameIdGuard(CgContext& c, std::ostream& out);
    ~FrameIdGuard();
    FrameIdGuard(const FrameIdGuard&)            = delete;
    FrameIdGuard& operator=(const FrameIdGuard&) = delete;
};

} // namespace Aura
