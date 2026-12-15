#include "../Parser.h"
#include <algorithm>
#include <cassert>
#include <array>
#include <sstream>

namespace Aura {

Parser::Parser(std::vector<Token> tokens, DiagnosticEngine& diag)
    : tokens_(std::move(tokens)), diag_(diag) {}

// ============================================================
// 辅助函数
// ============================================================

Token& Parser::advance() {
    return tokens_[currentIdx_++];
}

Token& Parser::peek() {
    return tokens_[currentIdx_];
}

Token& Parser::peekNext() {
    if (currentIdx_ + 1 >= tokens_.size()) return tokens_.back();
    return tokens_[currentIdx_ + 1];
}

// feature-21 Phase 1：任意前瞻（不消费）。越界一律回落到末位（Eof），
// 与 peekNext 的越界兜底同一假设。
Token& Parser::peekAt(size_t k) {
    // 不变量：tokens_ 至少含 Eof（与 peek/peekNext 同一假设；Parser 构造保证）
    assert(!tokens_.empty() && "Parser invariant: tokens_ must contain Eof");
    size_t i = currentIdx_ + k;
    return tokens_[i < tokens_.size() ? i : tokens_.size() - 1];
}

bool Parser::check(TokType type) {
    if (atEnd()) return false;
    return peek().type == type;
}

bool Parser::match(TokType type) {
    if (check(type)) {
        advance();
        return true;
    }
    return false;
}

Token& Parser::consume(TokType type, const std::string& msg) {
    if (check(type)) return advance();
    error(msg);
    return tokens_[currentIdx_];
}

bool Parser::atEnd() const {
    return currentIdx_ >= tokens_.size() || tokens_[currentIdx_].type == TokType::Eof;
}

void Parser::error(const std::string& msg) {
    if (suppressFollowupErrors_) return;   // 批 F（F4）：词法错已到 EOF，抑制级联
    auto& tok = peek();
    std::ostringstream oss;
    oss << msg;
    if (!tok.lexeme.empty()) oss << " (got \"" << tok.lexeme << "\")";
    diag_.error(tok.line, tok.col, oss.str());
}

void Parser::errorAt(const Token& tok, const std::string& msg) const {
    if (suppressFollowupErrors_) return;   // 批 F（F4）：同上
    std::ostringstream oss;
    oss << msg;
    if (!tok.lexeme.empty()) oss << " (got \"" << tok.lexeme << "\")";
    diag_.error(tok.line, tok.col, oss.str());
}

void Parser::setNodePos(ASTNode* node, const Token& tok) {
    node->line = tok.line;
    node->col = tok.col;
}

// ============================================================
// 错误恢复
// ============================================================

void Parser::synchronize() {
    // 批 F（F4）：已在 Eof 时不得再 advance —— 旧实现会让 currentIdx_ 越到 tokens_.size()，
    //   随后 parseBlock 收尾的 consume(RBrace) → error() → peek() 越界崩溃
    //   （实测：`io.println("bad\qescape")` 最后一条 Error token 触发）。
    if (atEnd()) return;
    advance();  // 先跳过当前有问题的 token

    while (!atEnd()) {
        // 如果下一个 token 是语句/声明起始关键字，停止
        static constexpr std::array<TokType, 20> recoveryTokens = {
            TokType::Fun, TokType::Let, TokType::Const, TokType::Type,
            TokType::Interface, TokType::Import, TokType::If, TokType::While,
            TokType::For, TokType::Loop, TokType::Return, TokType::Throw,
            TokType::Match, TokType::Try, TokType::Sync, TokType::Spawn,
            TokType::Break, TokType::Continue, TokType::LBrace, TokType::RBrace
        };
        if (TokType cur = peek().type; std::ranges::find(recoveryTokens, cur) != recoveryTokens.end())
            return;

        // 如果在分号处，跳过并停止
        if (check(TokType::Semicolon)) {
            advance();
            return;
        }

        advance();
    }
}

void Parser::synchronizeTo(const TokType type) {
    while (!atEnd() && !check(type)) {
        advance();
    }
}

// ============================================================
// 解析入口
// ============================================================

std::unique_ptr<Program> Parser::parse() {
    suppressFollowupErrors_ = false;
    auto prog = std::make_unique<Program>();
    while (!atEnd()) {
        if (auto decl = parseDecl()) {
            prog->decls.push_back(std::move(decl));
        } else {
            // 错误恢复：跳到下一个声明
            while (!atEnd() &&
                   !check(TokType::Fun) && !check(TokType::Let) &&
                   !check(TokType::Const) && !check(TokType::Type) &&
                   !check(TokType::Interface) && !check(TokType::Import)) {
                advance();
            }
        }
    }
    if (!diag_.hasErrors()) {
        setNodePos(prog.get(), tokens_.front());
    }
    return prog;
}

std::unique_ptr<Program> Parser::parseAurai() {
    suppressFollowupErrors_ = false;
    noBody_ = true;
    auto prog = std::make_unique<Program>();
    while (!atEnd()) {
        if (auto decl = parseDecl()) {
            prog->decls.push_back(std::move(decl));
        }
    }
    noBody_ = false;
    return prog;
}

// ============================================================
// feature-13 C2（2026-09-17）：声明级扫描
// ============================================================

// 跳过一对配对花括号（不建任何 AST 节点）。
// 参照 parseBlock（StmtParser.cpp）的循环形状，但不调用 parseStmt：
// 只数 LBrace/RBrace 深度。字符串（scanString）与注释（skipWhitespaceAndComments）
// 在词法阶段已被吞掉、不产出花括号 token → 数配对安全（探针 3 + 补测实测）。
// 当前 token 不是 { 时原样返回（例：.aurai 的 ... 桥接形态已由调用方消费）。
void Parser::skipBlockTokens() {
    if (!check(TokType::LBrace)) return;

    int depth = 0;
    do {
        if (check(TokType::LBrace))      ++depth;
        else if (check(TokType::RBrace)) --depth;
        advance();
    } while (!atEnd() && depth > 0);
}

// 声明级扫描入口。
// 与 parse() 逐行同构，唯一差异：置 scanOnly_ → parseFunDecl / parseMethodDecl
// 遇到 body 改为「跳配对」（skipBlockTokens），而不建 BlockStmt。
// 既有路径（parse / parseAurai）不读本标志 → 行为逐字不变（C2 零回归前提）。
std::unique_ptr<Program> Parser::parseDeclarationsOnly() {
    suppressFollowupErrors_ = false;
    scanOnly_ = true;
    auto prog = std::make_unique<Program>();
    while (!atEnd()) {
        if (auto decl = parseDecl()) {
            prog->decls.push_back(std::move(decl));
        } else {
            // 错误恢复：跳到下一个声明（与 parse() 同款）
            while (!atEnd() &&
                   !check(TokType::Fun) && !check(TokType::Let) &&
                   !check(TokType::Const) && !check(TokType::Type) &&
                   !check(TokType::Interface) && !check(TokType::Import)) {
                advance();
            }
        }
    }
    scanOnly_ = false;
    if (!diag_.hasErrors()) {
        setNodePos(prog.get(), tokens_.front());
    }
    return prog;
}

} // namespace Aura
