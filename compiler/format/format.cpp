#include "format/format.hpp"

#include "ast/ast.hpp"
#include "diag/render.hpp"
#include "i18n/i18n.hpp"
#include "lexer/lexer.hpp"
#include "lexer/token.hpp"
#include "parser/parser.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace kirx::format {
namespace {

using lexer::TokenKind;

struct Piece {
    enum class Kind : std::uint8_t { Token, LineComment, BlockComment };
    Kind kind = Kind::Token;
    TokenKind token = TokenKind::Eof;
    std::string_view text;
    std::uint32_t newlines = 0;
    std::uint32_t spaces = 0;
    std::uint32_t byte_column = 0;
    std::uint32_t column = 0;

    [[nodiscard]] bool is(TokenKind k) const { return kind == Kind::Token && token == k; }
    [[nodiscard]] bool is_comment() const { return kind != Kind::Token; }
};

bool is_opener(TokenKind k) {
    return k == TokenKind::LBrace || k == TokenKind::LParen || k == TokenKind::LBracket;
}

bool is_closer(TokenKind k) {
    return k == TokenKind::RBrace || k == TokenKind::RParen || k == TokenKind::RBracket;
}

struct Gap {
    std::uint32_t newlines = 0;
    std::uint32_t spaces = 0;
};

Gap read_gap(std::string_view text, std::vector<Piece>& pieces) {
    Gap gap;
    std::size_t i = 0;
    while (i < text.size()) {
        const char c = text.at(i);
        if (c == '\n') {
            ++gap.newlines;
            gap.spaces = 0;
            ++i;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r') {
            ++gap.spaces;
            ++i;
            continue;
        }
        Piece piece{
            .kind = Piece::Kind::LineComment,
            .token = TokenKind::Eof,
            .text = {},
            .newlines = gap.newlines,
            .spaces = gap.spaces,
            .byte_column = 0,
            .column = 0,
        };
        if (text.substr(i).starts_with("//")) {
            std::size_t end = text.find('\n', i);
            if (end == std::string_view::npos) {
                end = text.size();
            }
            std::string_view comment = text.substr(i, end - i);
            while (comment.ends_with(' ') || comment.ends_with('\t') || comment.ends_with('\r')) {
                comment.remove_suffix(1);
            }
            piece.text = comment;
            i = end;
        } else {
            piece.kind = Piece::Kind::BlockComment;
            std::size_t depth = 0;
            std::size_t j = i;
            while (j < text.size()) {
                if (text.substr(j).starts_with("/*")) {
                    ++depth;
                    j += 2;
                } else if (text.substr(j).starts_with("*/")) {
                    --depth;
                    j += 2;
                    if (depth == 0) {
                        break;
                    }
                } else {
                    ++j;
                }
            }
            piece.text = text.substr(i, j - i);
            i = j;
        }
        pieces.push_back(piece);
        gap = {};
    }
    return gap;
}

std::optional<std::vector<Piece>> split(const source::SourceFile& file,
                                        diag::DiagnosticEngine& diagnostics) {
    const std::vector<lexer::Token> tokens = lexer::tokenize(file, diagnostics);
    if (diagnostics.has_errors()) {
        return std::nullopt;
    }
    const std::string_view text = file.text();
    std::vector<Piece> pieces;
    std::uint32_t pos = 0;
    for (const lexer::Token& token : tokens) {
        const Gap gap = read_gap(text.substr(pos, token.span.begin - pos), pieces);
        if (token.is(TokenKind::Eof)) {
            break;
        }
        pieces.push_back({
            .kind = Piece::Kind::Token,
            .token = token.kind,
            .text = text.substr(token.span.begin, token.span.end - token.span.begin),
            .newlines = gap.newlines,
            .spaces = gap.spaces,
            .byte_column = 0,
            .column = 0,
        });
        pos = token.span.end;
    }
    const char* base = text.data();
    for (Piece& piece : pieces) {
        const auto offset = static_cast<std::size_t>(piece.text.data() - base);
        const std::size_t newline = text.rfind('\n', offset == 0 ? 0 : offset - 1);
        const std::size_t line_start =
            newline == std::string_view::npos || offset == 0 ? 0 : newline + 1;
        const std::string_view prefix = text.substr(line_start, offset - line_start);
        piece.byte_column = static_cast<std::uint32_t>(prefix.size());
        piece.column = diag::display_width(prefix);
    }
    return pieces;
}

bool is_one_of(TokenKind k, std::initializer_list<TokenKind> kinds) {
    return std::ranges::find(kinds, k) != kinds.end();
}

bool is_spaced_operator(TokenKind k) {
    using enum TokenKind;
    return is_one_of(k, {Equal, EqualEqual, BangEqual, LessEqual, GreaterEqual, AmpAmp,
                         PipePipe, QuestionQuestion, FatArrow, Arrow, PlusEqual, MinusEqual,
                         StarEqual, SlashEqual, PercentEqual, AmpEqual, PipeEqual, CaretEqual,
                         LessLessEqual, GreaterGreaterEqual, Slash, Percent});
}

std::string_view spacing(TokenKind a, TokenKind b, bool written) {
    using enum TokenKind;
    const std::string_view as_written = written ? " " : "";
    if (is_one_of(a, {StringHead, StringMiddle, FormatSpec}) ||
        is_one_of(b, {StringMiddle, StringTail, FormatSpec})) {
        return "";
    }
    if (is_one_of(a, {LParen, LBracket}) || is_one_of(b, {RParen, RBracket, Comma, Semicolon})) {
        return "";
    }
    // 型引数の終端と比較・シフト演算子は同じ記号を使う。
    // Box<T>.item と value > .limit の両方の空白を維持する。
    if (b == Dot && is_one_of(a, {Less, Greater, GreaterGreater})) {
        return as_written;
    }
    // 先頭のドットは式の一部。直前のキーワードや演算子と区切る。
    if (b == Dot && (is_one_of(a, {KwReturn, KwIf, KwWhile, KwMatch, KwIn, KwRef,
                                   KwDefer, Comma, Semicolon, Colon}) || is_spaced_operator(a))) {
        return " ";
    }
    if (is_one_of(a, {Dot, QuestionDot, ColonColon}) ||
        is_one_of(b, {Dot, QuestionDot, ColonColon})) {
        return "";
    }
    if (is_one_of(a, {Comma, Semicolon})) {
        return " ";
    }
    if (is_spaced_operator(a) || is_spaced_operator(b)) {
        return " ";
    }
    if (b == LParen) {
        if (is_one_of(a, {KwIf, KwWhile, KwFor, KwMatch})) {
            return " ";
        }
        if (is_one_of(a, {Identifier, RParen, RBracket, KwThis, KwSuper, KwSelf})) {
            return "";
        }
        return as_written;
    }
    if (b == LBracket && is_one_of(a, {Identifier, RParen, RBracket})) {
        return "";
    }
    if (a == RBrace) {
        return " ";
    }
    return as_written;
}

bool ends_statement(TokenKind k) {
    using enum TokenKind;
    return is_one_of(k, {Semicolon, LBrace, RBrace, Comma});
}

bool ends_value(TokenKind k) {
    using enum TokenKind;
    return is_one_of(k, {Identifier, IntegerLiteral, FloatLiteral, StringLiteral, StringTail,
                         CharLiteral, RParen, RBracket, KwTrue, KwFalse, KwNull, KwThis,
                         KwSelf, KwSuper});
}

bool maybe_binary(TokenKind k) {
    using enum TokenKind;
    return is_one_of(k, {Plus, Minus, Star, Amp, Pipe, Caret, LessLess});
}

struct Context {
    bool binary;
    bool prev_binary;
    bool after_operator;
    bool ends_line;
    bool padded;
};

bool space_between(const Piece& prev, const Piece& piece, const Context& context) {
    const bool written = piece.spaces > 0;
    if (prev.is_comment()) {
        return written;
    }
    if (prev.text == "operator" || context.after_operator) {
        return false;
    }
    if (context.binary || context.prev_binary) {
        return true;
    }
    if (piece.is(TokenKind::LBrace)) {
        const bool after_name = is_one_of(
            prev.token, {TokenKind::Identifier, TokenKind::Greater, TokenKind::GreaterGreater});
        return !after_name || context.ends_line || written;
    }
    if (prev.is(TokenKind::LBrace) || piece.is(TokenKind::RBrace)) {
        if (prev.is(TokenKind::LBrace) && piece.is(TokenKind::RBrace)) {
            return false;
        }
        return context.padded || written;
    }
    return spacing(prev.token, piece.token, written) == " ";
}

struct Open {
    TokenKind kind;
    std::uint32_t inner;
    std::uint32_t outer;
    std::uint32_t line;
    bool padded = false;
};

std::string render(const std::vector<Piece>& pieces) {
    std::string out;
    std::vector<Open> opens;
    std::uint32_t line = 0;
    std::uint32_t level = 0;
    std::optional<TokenKind> last_token;
    const Piece* prev = nullptr;
    std::size_t line_start = 0;
    struct Aligned {
        std::uint32_t column;
        std::uint32_t out_column;
    };
    std::optional<Aligned> aligned;
    bool after_operator = false;
    bool prev_binary = false;
    for (std::size_t index = 0; index < pieces.size(); ++index) {
        const Piece& piece = pieces.at(index);
        const bool binary = piece.kind == Piece::Kind::Token && maybe_binary(piece.token) &&
                            last_token && ends_value(*last_token);
        if (prev != nullptr && piece.newlines > 0) {
            const bool after_opener = prev->kind == Piece::Kind::Token && is_opener(prev->token);
            const bool before_closer = piece.kind == Piece::Kind::Token && is_closer(piece.token);
            const bool blank = piece.newlines >= 2 && !after_opener && !before_closer;
            out += blank ? "\n\n" : "\n";
            line_start = out.size();
            ++line;
            if (piece.is_comment() && piece.newlines == 1 && aligned &&
                piece.column == aligned->column) {
                out.append(aligned->out_column, ' ');
                out += piece.text;
                line += static_cast<std::uint32_t>(std::ranges::count(piece.text, '\n'));
                prev = &piece;
                continue;
            }
            if (piece.kind == Piece::Kind::Token && is_closer(piece.token) && !opens.empty()) {
                level = opens.back().outer;
            } else {
                level = opens.empty() ? 0 : opens.back().inner;
                const bool in_block = opens.empty() || opens.back().kind == TokenKind::LBrace;
                if (in_block && last_token && !piece.is(TokenKind::LBrace) &&
                    !ends_statement(*last_token)) {
                    ++level;
                }
            }
            out.append(std::size_t{level} * 4, ' ');
        } else if (prev != nullptr) {
            if (piece.is_comment()) {
                out.append(std::max<std::size_t>(piece.spaces, 1), ' ');
                const auto out_bytes = static_cast<std::int64_t>(out.size() - line_start);
                const std::int64_t shifted =
                    std::int64_t{piece.column} + out_bytes - std::int64_t{piece.byte_column};
                aligned = Aligned{
                    .column = piece.column,
                    .out_column = static_cast<std::uint32_t>(std::max<std::int64_t>(shifted, 0)),
                };
            } else {
                const Context context{
                    .binary = binary,
                    .prev_binary = prev_binary,
                    .after_operator = after_operator,
                    .ends_line = index + 1 == pieces.size() || pieces.at(index + 1).newlines > 0 ||
                                 pieces.at(index + 1).kind == Piece::Kind::LineComment,
                    .padded = !opens.empty() && opens.back().padded,
                };
                if (space_between(*prev, piece, context)) {
                    out += ' ';
                }
            }
        }
        out += piece.text;
        line += static_cast<std::uint32_t>(std::ranges::count(piece.text, '\n'));
        if (piece.kind == Piece::Kind::Token) {
            if (is_opener(piece.token)) {
                const bool same_line = !opens.empty() && opens.back().line == line;
                const bool padded =
                    piece.is(TokenKind::LBrace) && out.size() >= 2 && out.at(out.size() - 2) == ' ';
                opens.push_back({.kind = piece.token,
                                 .inner = same_line ? opens.back().inner : level + 1,
                                 .outer = level,
                                 .line = line,
                                 .padded = padded});
            } else if (is_closer(piece.token) && !opens.empty()) {
                level = opens.back().outer;
                opens.pop_back();
            }
            after_operator = prev != nullptr && prev->text == "operator" &&
                             piece.kind == Piece::Kind::Token && !piece.is(TokenKind::LParen);
            last_token = piece.token;
            prev_binary = binary;
            aligned.reset();
        }
        prev = &piece;
    }
    if (!out.empty()) {
        out += '\n';
    }
    return out;
}

bool same_pieces(const std::vector<Piece>& a, const std::vector<Piece>& b) {
    return std::ranges::equal(a, b, [](const Piece& x, const Piece& y) {
        return x.kind == y.kind && x.token == y.token && x.text == y.text;
    });
}

} // namespace

std::optional<std::string> format_source(const source::SourceFile& file,
                                         diag::DiagnosticEngine& diagnostics) {
    {
        ast::Arena arena;
        // 構成ファイル単体では所有型が別ファイルにある。
        arena.syntax.formatting = true;
        static_cast<void>(parser::parse_file(file, arena, diagnostics));
        if (diagnostics.has_errors()) {
            return std::nullopt;
        }
    }
    const auto pieces = split(file, diagnostics);
    if (!pieces) {
        return std::nullopt;
    }
    std::string result = render(*pieces);
    source::SourceManager check_sources;
    diag::DiagnosticEngine check_diagnostics;
    const auto id = check_sources.add_file(file.path(), result);
    const std::optional<std::vector<Piece>> after =
        id ? split(check_sources.file(*id), check_diagnostics) : std::nullopt;
    if (!after || !same_pieces(*pieces, *after)) {
        diagnostics.report(
            diag::Diagnostic::error(
                diag::Code::FormatFailed,
                i18n::format("{} を整形できない（整形するとトークンが変わる）", file.path()))
                .note(i18n::tr("kirx のバグ。ファイルは書き換えていない")));
        return std::nullopt;
    }
    return result;
}

} // namespace kirx::format
