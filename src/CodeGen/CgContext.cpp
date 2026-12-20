// ============================================================
// CgContext.cpp — feature-24 批 10-A（P5-2）：生成上下文输出/诊断辅助 + FrameIdGuard
//   输出辅助/error 与 FrameIdGuard 定义从 CodeGen.cpp 原样搬入；语义逐字不变。
// ============================================================
#include "CgContext.h"
#include "CgGuards.h"
#include "../Diag/DiagnosticEngine.h"
#include "../Sema/SemType.h"
#include <sstream>

namespace Aura {

// ============================================================
// 输出辅助
// ============================================================

void CgContext::newline(std::ostream& os) { os << '\n'; }

void CgContext::indent(std::ostream& os) const {
    for (int i = 0; i < out.indentLevel_; ++i) os << "    ";
}

void CgContext::dedent(std::ostream&) { /* no-op */ }

void CgContext::writeLine(std::ostream& os, const std::string& line) {
    // #31：语句写出前先落盘待写 outer 前缀（保证 auto _aX_Y 声明先于引用它的语句）。
    // C++ 参数求值先序于函数体：调用 writeLine(genExpr(...)) 时实参 genExpr 先执行
    //（outer 进缓冲）→ 进入函数体 flush 先落盘 → 语句后输出——机制性保证顺序。
    flushHoistPrefix(os);
    indent(os);
    os << line << '\n';
}

void CgContext::flushHoistPrefix(std::ostream& os) {
    if (out.hoistPrefixPending_.empty()) return;
    // 逐行补缩进落盘（outer 语句生成时未带 indent，保持与函数体缩进风格一致）
    std::istringstream iss(out.hoistPrefixPending_);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty()) indent(os);
        os << line << '\n';
    }
    out.hoistPrefixPending_.clear();
}

// feature-12 批次 1（方案 F）：把闭包 struct 定义写入 header（文件作用域）。
// 调用时机：unit.header = header.str() 之前、命名空间已打开、B 遍已跑完。
// 拼接顺序：out.closureHeaderStack_ 里每层是「该层收集到的定义（子先父后已就序）」，
//           按栈序（外层在前）拼接即可——因为每层内部已保证子定义在其之前。
void CgContext::flushClosureHeader(std::ostream& header) {
        if (out.closureHeaderStream_.empty()) return;
    header << "\n    // ==== feature-12：泛型闭包（多态值形态）文件作用域定义 ====\n";
    header << out.closureHeaderStream_;
    if (out.closureHeaderStream_.back() != '\n') header << '\n';
    out.closureHeaderStream_.clear();
    out.closureHeaderStack_.clear();
}

std::string CgContext::indentStr() const {
    return std::string(static_cast<size_t>(out.indentLevel_) * 4, ' ');
}

// ============================================================
// 错误
// ============================================================

void CgContext::error(const ASTNode& node, const std::string& msg) const {
    diag.error(node, "codegen: " + msg);
}

// ============================================================
// FrameIdGuard（feature-15 S6；批 9 迁入 CgGuards.h；批 10-A 实现搬到本文件）
// ============================================================

FrameIdGuard::FrameIdGuard(CgContext& C, std::ostream& out) : C(C) {
    // ① 保存外层帧上下文
    C.fn.frameIdStack_.push_back(C.fn.currentFrameId_);
    C.fn.frameEmittedStack_.push_back(C.fn.frameEmitted_ ? 1u : 0u);
    // ② 进入本帧：分配新 id 并发射声明（开关关闭 / 未选组时 emitRootFrame 置 frameEmitted_=false）
    cgEmitRootFrame(C, out);
}

FrameIdGuard::~FrameIdGuard() {
    // ③ 恢复外层帧上下文（**必须**；否则外层后续 genBlock 会引用闭包内的 _rf_）
    C.fn.currentFrameId_ = C.fn.frameIdStack_.back();           C.fn.frameIdStack_.pop_back();
    C.fn.frameEmitted_   = C.fn.frameEmittedStack_.back() != 0; C.fn.frameEmittedStack_.pop_back();
    // ⚠️ nextBlockId_ 与 nextFrameSeq_ **不复原**：全局唯一，便于读产物（P2-1）
}

} // namespace Aura
