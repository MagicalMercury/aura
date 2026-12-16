#include "DiagnosticEngine.h"
#include "../AST/ASTNode.h"
#include <sstream>
#include <string_view>

namespace Aura {

namespace {
// 从给定源码文本提取第 N 行（1-based；去尾 \r）。sourceText 为空/越界返回空串。
// 与 getSourceLine 同口径，但不依赖引擎自身的 source_（D1：reportAt 用）。
std::string lineAtText(const std::string& text, int line) {
    if (text.empty() || line < 1) return {};
    std::size_t start = 0;
    int cur = 1;
    while (cur < line) {
        const std::size_t nl = text.find('\n', start);
        if (nl == std::string::npos) return {};
        start = nl + 1;
        ++cur;
    }
    std::size_t end = text.find('\n', start);
    if (end == std::string::npos) end = text.size();
    std::string s = text.substr(start, end - start);
    if (!s.empty() && s.back() == '\r') s.pop_back();
    return s;
}
} // namespace

// ============================================================
// report — 核心入口
// ============================================================
void DiagnosticEngine::report(const Diagnostic& diag) {
    // bug-118 §1.3：**同位置 + 同消息**的重复诊断只保留第一条（去重，不是丢弃诊断）。
    // 实测来源（gdb 抓的两条栈，位置/消息逐字相同）：
    //   #1 parseLetOrConstDeclBody → parseExpr（`let x = = 5` 的 initializer 解析失败）
    //   #2 parseExprStmt           → parseExpr（残片 `= 5` 被语句层当成新语句再解析一次）
    // 原因是 initializer 解析失败时**不消费**冲突 token，语句层继续把残片当新语句 ⇒ 同一
    // token 位置报两条完全相同的错。两条都是真诊断，故去重而非删除某一方。
    for (const auto& d : diags_) {
        if (d.range.line == diag.range.line && d.range.colStart == diag.range.colStart
            && d.severity == diag.severity && d.code == diag.code
            && d.message == diag.message && d.file == fileName_) {
            return;
        }
    }
    if (diag.severity == DiagSeverity::Error) {
        if (errorCount_ >= maxErrors_) return;
        errorCount_++;
    } else if (diag.severity == DiagSeverity::Warning) {
        warningCount_++;
    }
    diags_.push_back(diag);
    diags_.back().file = fileName_;   // 快照所属文件（并行任务 merge 后能定位模块）
    // bug-118 §1.3：同时快照**该行源码**——打印时 source_ 可能已被还原成别的文件
    diags_.back().sourceLine = getSourceLine(diag.range.line);

    // 维护兼容旧 API 的纯文本消息列表
    std::ostringstream oss;
    oss << "[line " << diag.range.line << ":" << diag.range.colStart << "] ";
    if (diag.code != DiagCode::None) oss << diagCodeStr(diag.code) << " ";
    if (diag.severity == DiagSeverity::Warning) oss << "warning: ";
    oss << diag.message;
    errorMessages_.push_back(oss.str());
}

// ============================================================
// reportAt — 直接指定 file + sourceText 的诊断入口（feature-24 批 3，D1）
//   ⚠️ 不调用 report()（它会覆盖 file/sourceLine）；去重/计数/截断/errorMessages_
//   的规则与 report() 保持一致（report() 既有语义不动）。
// ============================================================
void DiagnosticEngine::reportAt(const DiagSeverity sev, const DiagCode code,
                                const std::string& file, const std::string& sourceText,
                                const int line, const int col, const std::string& msg,
                                const std::string& hint) {
    for (const auto& d : diags_) {
        if (d.range.line == line && d.range.colStart == col
            && d.severity == sev && d.code == code
            && d.message == msg && d.file == file) {
            return;
        }
    }
    if (sev == DiagSeverity::Error) {
        if (errorCount_ >= maxErrors_) return;
        errorCount_++;
    } else if (sev == DiagSeverity::Warning) {
        warningCount_++;
    }
    Diagnostic d;
    d.severity = sev;
    d.code = code;
    d.range = SourceRange{.line = line, .colStart = col, .colEnd = col};
    d.message = msg;
    d.fixHint = hint;
    d.file = file;
    if (!sourceText.empty()) d.sourceLine = lineAtText(sourceText, line);
    diags_.push_back(std::move(d));

    std::ostringstream oss;
    oss << "[line " << line << ":" << col << "] ";
    if (code != DiagCode::None) oss << diagCodeStr(code) << " ";
    if (sev == DiagSeverity::Warning) oss << "warning: ";
    oss << msg;
    errorMessages_.push_back(oss.str());
}

// ============================================================
// 便捷方法（带错误码）
// ============================================================
void DiagnosticEngine::error(const int line, const int col, const DiagCode code,
                                const std::string& msg, const std::string& hint) {
    report(Diagnostic{.severity = DiagSeverity::Error, .code = code,
        .range = SourceRange{.line = line, .colStart = col, .colEnd = col},
        .message = msg, .fixHint = hint, .notes = {}});
}

void DiagnosticEngine::error(const ASTNode& node, const DiagCode code,
                                const std::string& msg, const std::string& hint) {
    error(node.line, node.col, code, msg, hint);
}

// ============================================================
// 兼容旧 API（无错误码，默认 None）
// ============================================================
void DiagnosticEngine::error(const int line, const int col, const std::string& msg, const std::string& hint) {
    report(Diagnostic{.severity = DiagSeverity::Error, .code = DiagCode::None,
        .range = SourceRange{.line = line, .colStart = col, .colEnd = col},
        .message = msg, .fixHint = hint, .notes = {}});
}

void DiagnosticEngine::error(const ASTNode& node, const std::string& msg, const std::string& hint) {
    error(node.line, node.col, msg, hint);
}

void DiagnosticEngine::warn(const int line, const int col, const std::string& msg) {
    report(Diagnostic{.severity = DiagSeverity::Warning, .code = DiagCode::None,
        .range = SourceRange{.line = line, .colStart = col, .colEnd = col},
        .message = msg, .fixHint = {}, .notes = {}});
}

void DiagnosticEngine::note(const int line, const int col, const std::string& msg) {
    report(Diagnostic{.severity = DiagSeverity::Note, .code = DiagCode::None,
        .range = SourceRange{.line = line, .colStart = col, .colEnd = col},
        .message = msg, .fixHint = {}, .notes = {}});
}

// ============================================================
// buildLineOffsets — 构建每行起始偏移缓存（惰性、只构建一次）
// lineOffsets_[k] = 第 k+1 行（1-based）在 source_ 中的起始下标
// ============================================================
void DiagnosticEngine::buildLineOffsets() const {
    if (lineOffsetsBuilt_) return;
    lineOffsets_.clear();
    lineOffsets_.push_back(0);
    for (size_t i = 0; i < source_.size(); ++i) {
        if (source_[i] == '\n' && i + 1 < source_.size()) {
            lineOffsets_.push_back(i + 1);
        }
    }
    lineOffsetsBuilt_ = true;
}

// ============================================================
// getSourceLine — 从 source_ 视图提取第 N 行
// 利用行偏移缓存 O(1) 定位，避免每次线性扫描源码
// ============================================================
std::string DiagnosticEngine::getSourceLine(const int line) const {
    if (source_.empty() || line < 1) return {};
    buildLineOffsets();
    if (line >= 1 && line <= static_cast<int>(lineOffsets_.size())) {
        const size_t start = lineOffsets_[line - 1];
        const size_t end = (line < static_cast<int>(lineOffsets_.size())) ? lineOffsets_[line] - 1
                                                        : source_.size();
        auto sv = std::string_view(source_).substr(start, end - start);
        // 去尾 \r
        if (!sv.empty() && sv.back() == '\r') sv.remove_suffix(1);
        return std::string(sv);
    }
    return {};
}

// ============================================================
// print — 格式化输出（含源码上下文 + fix-hint）
// ============================================================
void DiagnosticEngine::print(std::ostream& os) const {
    for (auto& diag : diags_) {
        // --- 错误码 + 消息 ---
        if (diag.severity == DiagSeverity::Warning) os << "warning";
        else os << "error";
        if (diag.code != DiagCode::None) os << "[" << diagCodeStr(diag.code) << "]";
        os << ": " << diag.message << "\n";

        // --- 文件位置 ---
        if (const std::string& f = !diag.file.empty() ? diag.file : fileName_; !f.empty())
            os << "  --> " << f << ":" << diag.range.line << ":" << diag.range.colStart << "\n";
        else
            os << "  --> line " << diag.range.line << ":" << diag.range.colStart << "\n";

        // --- 源码行 ---
        // bug-118 §1.3：优先用 report 时快照的行（多模块编译时 source_ 已还原成入口文件，
        // 此处若现取必然串行到别的文件的第 N 行）；未快照的旧诊断回落到当前视图。
        if (const std::string srcLine = !diag.sourceLine.empty() ? diag.sourceLine
                                                                 : getSourceLine(diag.range.line);
            !srcLine.empty()) {
            os << "   |\n";
            os << diag.range.line << " | " << srcLine << "\n";
            os << "   | ";
            // caret 指向错误位置
            for (int i = 1; i < diag.range.colStart; ++i) {
                if (i <= static_cast<int>(srcLine.size()) && srcLine[i - 1] == '\t')
                    os << '\t';
                else
                    os << ' ';
            }
            os << "^\n";
        }

        // --- fix-hint ---
        if (!diag.fixHint.empty()) {
            // 批 F（F5）：支持多行 help —— 首行带 "   = help: "，续行缩进对齐到正文列
            //   （否则续行贴左边界）。单行 hint 输出与旧实现逐字一致。
            static constexpr std::string_view kHelpPrefix = "   = help: ";
            const std::string& hint = diag.fixHint;
            size_t start = 0;
            bool first = true;
            while (true) {
                const size_t nl = hint.find('\n', start);
                const std::string line = hint.substr(
                    start, nl == std::string::npos ? std::string::npos : nl - start);
                if (first) {
                    os << kHelpPrefix << line << "\n";
                    first = false;
                } else {
                    os << std::string(kHelpPrefix.size(), ' ') << line << "\n";
                }
                if (nl == std::string::npos) break;
                start = nl + 1;
            }
        }

        os << "\n";
    }
}

// ============================================================
// mergeFrom — 合并另一引擎的诊断（多线程任务结果汇总）
// 不检查 maxErrors_：每模块 diag 上限仅防单模块级联刷屏，汇总时全部保留
// ============================================================
void DiagnosticEngine::mergeFrom(const DiagnosticEngine& other) {
    diags_.insert(diags_.end(), other.diags_.begin(), other.diags_.end());
    errorMessages_.insert(errorMessages_.end(),
                          other.errorMessages_.begin(), other.errorMessages_.end());
    errorCount_   += other.errorCount_;
    warningCount_ += other.warningCount_;
}

// ============================================================
// reset — 清除所有诊断
// ============================================================
void DiagnosticEngine::reset() {
    diags_.clear();
    errorMessages_.clear();
    errorCount_ = 0;
    warningCount_ = 0;
}

} // namespace Aura
