#include "CgStmtEmitter.h"
#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgExprEmitter.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"
#include <sstream>

namespace Aura {

// ============================================================
// try / catch（feature-18 P2：IIFE 退役，统一原地路径）
//
// 为什么不再用 IIFE（原 `std::variant<Result, Error>` 技法）：
//   ① bug-87：sync 块生成 `co_await _ctx.wait_all()`，落进**非协程 lambda** ⇒
//      g++ `unable to find the promise type for this coroutine`；
//   ② bug-90：try 体内调用协程函数时 initExpr 是 `aura_rt::task<int>`，
//      与 SemType 推出的 `int` 不匹配 ⇒ `could not convert 'task<int>' to
//      'std::variant<int, Error>'`。
//   根因单一：**try 体被塞进非协程 lambda** ⇒ 去掉 IIFE 即可（plan §2.5 翻案结论）。
//
// 为什么 catch 只赋值、catchBody 要挪到正常流程：
//   C++ 标准**禁止 catch handler 内出现 co_await**（GCC 实测
//   `error: await expressions are not permitted in handlers`）⇒ trick：
//   handler 内只做值拷贝 + 置标志，catchBody 在 `if (_tk_err) { ... }`
//   分支里生成 —— 那里已是正常流程，`co_await` 合法。
//
// 为什么 try 体可以直接原地生成（含 co_await）：
//   值化后「同步 throw」与「协程 await_resume 抛」走**同一条 C++ 异常路径**
//   ⇒ 就地捕获即可，不需要「逐语句显式检查」（plan §4.5 末条）。
// ============================================================

void CgStmtEmitter::genTryCatchStmt(std::ostream& cpp,
                                     const TryCatchStmt& stmt,
                                     const bool isCoroutine, FunctionGenContext& c) {
    // P2：isCoroutine 只用于透传给 try 体/ catchBody（co_await 由下游判定）
    const std::string cv = meta::AuraNames::safeName(stmt.catchVar);

    cpp << C.indentStr() << "{\n";
    C.out.indentLevel_++;

    // ① 承装槽 + 6 个 Ref 模式根化句柄
    //    Ref 模式绑定 `_tk_hold` 的**成员地址**：compact 时 GC 原位改写这些字段，
    //    保证 catchBody（可能含 co_await ⇒ 触发 GC）中读取的 kind/message/file/stack 有效。
    //    `_tk_hold` 是非 optional 的值对象 ⇒ 成员地址始终有效 ⇒ 可安全用 Ref 模式。
    //    ⚠️ kind/file 通常为 intern_string（全局根常驻），此处一并根化 = 防将来来源变化
    //       （与既有 StmtTry/CodeGen 的注释同理由）。
    //    ⚠️ **bug-189（批 9）教训 —— 这是一份手工字段清单**：给 `Error` 加任何新的
    //       GC 指针成员，都必须在这里（根化）和 ③ 的逐字段拷贝里**同时**补上，
    //       否则字段能抛能构造、却在 catch 侧静默变 nullptr（本批实测：只改了
    //       `types.h`/`types.cpp` 时 `u_k1_path` 编译通过但 `e.path` 打不出东西）。
    //       三处同步清单：本文件 ①根化 + ③拷贝、`runtime/types.cpp` 的 `_errorPtrFields`。
    C.writeLine(cpp, "bool _tk_err = false;");
    C.writeLine(cpp, "aura_rt::Error _tk_hold{};");
    // feature-15 S9-A（方案 C 的 5 槽帧根化）：帧根表路径 —— 6 个成员地址直接登记进当前帧
    //（裸名 + `_rf_N.add((aura_rt::GcObject**)&…)`，与 StmtSync 的 emitU5ErrDecls 同款）。
    // `_rf_N` 取自当前块帧上下文（FrameIdGuard 维护的 C.fn.currentFrameId_）；本函数把声明
    // 直接写进调用方流（不另开缓冲），故帧声明必在同一流且在前 ⇒ 判据只需 `C.fn.frameEmitted_`
    //（S9-C7 起旧轨已删）；不成立则退回旧式句柄，绝不生成裸 `_rf_` 引用。
    // ⚠️ 同样必须带 `RootFrame::Scope`：`_tk_hold` 是块作用域变量，块退出后帧槽里会留
    //    悬垂栈地址；Scope 析构 truncate 回块首 mark，与旧轨 6 个 GcRootHandle 的
    //    析构注销语义对齐。
    if (C.fn.frameEmitted_) {
        const std::string rf = "_rf_" + std::to_string(C.fn.currentFrameId_);
        C.writeLine(cpp, "aura_rt::RootFrame::Scope _rfScope_tk(" + rf + ");");
        C.writeLine(cpp, rf + ".add((aura_rt::GcObject**)&_tk_hold.kind);");
        C.writeLine(cpp, rf + ".add((aura_rt::GcObject**)&_tk_hold.message);");
        C.writeLine(cpp, rf + ".add((aura_rt::GcObject**)&_tk_hold.extra);");
        C.writeLine(cpp, rf + ".add((aura_rt::GcObject**)&_tk_hold.file);");
        C.writeLine(cpp, rf + ".add((aura_rt::GcObject**)&_tk_hold.stack);");
        C.writeLine(cpp, rf + ".add((aura_rt::GcObject**)&_tk_hold.path);");   // bug-189
    } else {
        C.writeLine(cpp, "aura_rt::GcRootHandle<decltype(_tk_hold.kind)> _tk_kind_h(_tk_hold.kind);");
        C.writeLine(cpp, "aura_rt::GcRootHandle<decltype(_tk_hold.message)> _tk_msg_h(_tk_hold.message);");
        C.writeLine(cpp, "aura_rt::GcRootHandle<decltype(_tk_hold.extra)> _tk_extra_h(_tk_hold.extra);");
        C.writeLine(cpp, "aura_rt::GcRootHandle<decltype(_tk_hold.file)> _tk_file_h(_tk_hold.file);");
        C.writeLine(cpp, "aura_rt::GcRootHandle<decltype(_tk_hold.stack)> _tk_stack_h(_tk_hold.stack);");
        C.writeLine(cpp, "aura_rt::GcRootHandle<decltype(_tk_hold.path)> _tk_path_h(_tk_hold.path);");   // bug-189
    }

    // ② try 体：**原地**生成（isCoroutine 原样透传 ⇒ try 内 co_await / sync 块合法）
    C.writeLine(cpp, "try {");
    C.out.indentLevel_++;
    // feature-14 U5：try 体在 `try {` 之内 → opensScope=true。
    if (stmt.tryBody) genBlock(cpp, *stmt.tryBody, isCoroutine, c, /*opensScope=*/true);
    C.out.indentLevel_--;

    // ③ catch handler：只做值拷贝 + 置标志（**禁止**在此生成 co_await）
    C.writeLine(cpp, "} catch (const aura_rt::Error& _e) {");
    C.out.indentLevel_++;
    C.writeLine(cpp, "_tk_hold.kind = _e.kind; _tk_hold.message = _e.message; _tk_hold.extra = _e.extra;");
    C.writeLine(cpp, "_tk_hold.file = _e.file; _tk_hold.line = _e.line; _tk_hold.stack = _e.stack;");
    // bug-189：path 是 Error 的 GC 指针成员 ⇒ **必须**与上面 6 个字段同步搬运。
    //   漏了不会报错：`_tk_hold{}` 值初始化让 path 为 nullptr，catch 侧读 `e.path`
    //   得到的永远是空 ⇒ 静默丢值（本批实测症状：编译通过、println 无输出）。
    //   ⚠️ 这是「手工字段清单」的第三处同步点（另两处：本函数 ① 根化、types.cpp 的
    //      `_errorPtrFields`）——将来给 Error 加字段时三处一起改。
    C.writeLine(cpp, "_tk_hold.path = _e.path;");
    C.writeLine(cpp, "_tk_err = true;");
    C.out.indentLevel_--;
    C.writeLine(cpp, "}");

    // ④ catchBody：在正常流程分支中生成（可含 co_await）
    cpp << C.indentStr() << "if (_tk_err) {\n";
    C.out.indentLevel_++;
    C.writeLine(cpp, "auto& " + cv + " = _tk_hold;");
    C.types.valueTypeVarNames_.insert(cv);
    if (stmt.catchBody) genBlock(cpp, *stmt.catchBody, isCoroutine, c, /*opensScope=*/true);
    C.types.valueTypeVarNames_.erase(cv);
    C.out.indentLevel_--;
    cpp << C.indentStr() << "}\n";

    C.out.indentLevel_--;
    cpp << C.indentStr() << "}\n";
}

// (IdRefCollector / DeclaredCollector 定义已移至 CodeGen.h)

} // namespace Aura
