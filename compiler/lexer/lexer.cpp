#include "lexer/lexer.hpp"

#include "i18n/i18n.hpp"
#include "lexer/char_class.hpp"
#include "lexer/literal.hpp"

#include <kirx/parse_float.hpp>

#include <charconv>
#include <cstddef>
#include <format>
#include <limits>
#include <string>
#include <system_error>

namespace kirx::lexer {

using diag::Code;
using diag::Diagnostic;

namespace {

constexpr std::string_view kSuffixList = "i8 i16 i32 i64 isize u8 u16 u32 u64 usize f32 f64";

// UTF-8 の先頭バイトから、その文字のバイト数。
std::uint32_t utf8_length(char lead) {
    const auto b = static_cast<unsigned char>(lead);
    if (b < 0x80U) {
        return 1;
    }
    if ((b & 0xE0U) == 0xC0U) {
        return 2;
    }
    if ((b & 0xF0U) == 0xE0U) {
        return 3;
    }
    return 4;
}

// 正しい UTF-8 の 1 文字（bytes）のコードポイント。
char32_t decode_utf8(std::string_view bytes) {
    const auto b0 = static_cast<unsigned char>(bytes.at(0));
    if (bytes.size() == 1) {
        return b0;
    }
    // 先頭バイトのうち値に使うビット: 2 バイトなら下位 5 ビット、3 バイトなら 4、4 バイトなら 3
    const unsigned lead_bits = 7U - static_cast<unsigned>(bytes.size());
    char32_t cp = b0 & ((1U << lead_bits) - 1U);
    for (std::size_t i = 1; i < bytes.size(); ++i) {
        cp = (cp << 6U) | (static_cast<unsigned char>(bytes.at(i)) & 0x3FU);
    }
    return cp;
}

bool is_whitespace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

// 記号の先頭になりうる文字か。
bool is_punctuator_start(char c) {
    return std::string_view{"(){}[];,:.?=!<>+-*/%&|^~"}.contains(c);
}

// 字句のどれの先頭にもならない文字か（lex_unexpected_characters() でまとめて読み飛ばす）。
bool is_unexpected_start(char c) {
    return !is_whitespace(c) && !is_identifier_start(c) && !is_digit(c) && c != '"' && c != '\'' &&
           !is_punctuator_start(c);
}

// エラーメッセージに文字をそのまま書いてよいか（制御文字や書字方向の制御文字は U+XXXX で書く）。
bool is_printable(char32_t cp) {
    if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp < 0xA0)) {
        return false;
    }
    // 書字方向の制御文字、ゼロ幅の文字、BOM
    if ((cp >= 0x200B && cp <= 0x200F) || (cp >= 0x202A && cp <= 0x202E) ||
        (cp >= 0x2066 && cp <= 0x2069) || cp == 0xFEFF) {
        return false;
    }
    return true;
}

} // namespace

Lexer::Lexer(const source::SourceFile& file, diag::DiagnosticEngine& diagnostics)
    : file_(file.id()), text_(file.text()), diagnostics_(diagnostics) {}

std::uint32_t Lexer::char_length_at(std::uint32_t offset) const {
    return offset < text_.size() ? utf8_length(text_.at(offset)) : 0;
}

Token Lexer::next() {
    skip_whitespace_and_comments();
    if (at_end()) {
        if (!interpolations_.empty()) {
            const std::uint32_t begin = interpolations_.front().string_begin;
            interpolations_.clear();
            diagnostics_.report(
                Diagnostic::error(Code::UnterminatedString,
                                  i18n::tr("文字列リテラルが閉じていない"))
                    .primary(span(begin, pos_), i18n::tr("補間の `{` が `}` で閉じていない")));
        }
        return make(TokenKind::Eof, pos_);
    }

    const char c = peek();
    if (!interpolations_.empty() && interpolations_.back().depth == 0) {
        if (c == '}') {
            const Interpolation top = interpolations_.back();
            interpolations_.pop_back();
            return lex_string_rest(pos_, top.string_begin, top.multiline, false, false);
        }
        // 補間式の二重コロンは修飾名の一部。単独のコロンだけが書式指定を始める。
        if (c == ':' && peek(1) != ':') {
            return lex_format_spec();
        }
    }
    if (c == 'r' && peek(1) == '"') {
        return lex_string();
    }
    if (is_identifier_start(c)) {
        return lex_identifier_or_keyword();
    }
    if (is_digit(c)) {
        return lex_number();
    }
    if (c == '"') {
        return lex_string();
    }
    if (c == '\'') {
        return lex_char_literal();
    }
    if (is_punctuator_start(c)) {
        const Token token = lex_punctuator();
        if (!interpolations_.empty()) {
            // 補間の中の括弧の対応を数える（`{a[i]}` の `]`、`{Vec2{}.x}` の `}`）
            std::uint32_t& depth = interpolations_.back().depth;
            if (token.is(TokenKind::LParen) || token.is(TokenKind::LBracket) ||
                token.is(TokenKind::LBrace)) {
                ++depth;
            } else if ((token.is(TokenKind::RParen) || token.is(TokenKind::RBracket) ||
                        token.is(TokenKind::RBrace)) &&
                       depth > 0) {
                --depth;
            }
        }
        return token;
    }
    return lex_unexpected_characters();
}

// ---------------------------------------------------------------------------
// 空白とコメント
// ---------------------------------------------------------------------------

void Lexer::skip_whitespace_and_comments() {
    while (!at_end()) {
        const char c = peek();
        if (is_whitespace(c)) {
            ++pos_;
        } else if (c == '/' && peek(1) == '/') {
            // 行コメント（`///` のドキュメントコメントを含む）。改行は次の周回で読み飛ばす。
            const std::size_t newline = text_.find('\n', pos_);
            pos_ = newline == std::string_view::npos ? static_cast<std::uint32_t>(text_.size())
                                                     : static_cast<std::uint32_t>(newline);
        } else if (c == '/' && peek(1) == '*') {
            skip_block_comment();
        } else {
            return;
        }
    }
}

void Lexer::skip_block_comment() {
    const std::uint32_t begin = pos_;
    pos_ += 2;
    std::uint32_t depth = 1;
    bool nested = false;
    while (!at_end()) {
        if (peek() == '/' && peek(1) == '*') {
            ++depth;
            nested = true;
            pos_ += 2;
        } else if (peek() == '*' && peek(1) == '/') {
            pos_ += 2;
            if (--depth == 0) {
                return;
            }
        } else {
            ++pos_;
        }
    }

    auto d = Diagnostic::error(Code::UnterminatedBlockComment,
                               i18n::tr("ブロックコメントが閉じていない"))
                 .primary(span(begin, begin + 2), i18n::tr("ここで始まったコメントに `*/` がない"));
    if (nested) {
        // C++ のつもりで `/* /* */` と書くと、ここに来る
        d.note(i18n::tr("ブロックコメントは入れ子にできる。内側の `/*` にもそれぞれ `*/` が必要"));
    }
    diagnostics_.report(std::move(d));
}

// ---------------------------------------------------------------------------
// 識別子・予約語
// ---------------------------------------------------------------------------

Token Lexer::lex_identifier_or_keyword() {
    const std::uint32_t begin = pos_;
    while (is_identifier_continue(peek())) {
        ++pos_;
    }
    const auto kind = keyword_kind(text_.substr(begin, pos_ - begin));
    return make(kind.value_or(TokenKind::Identifier), begin);
}

// ---------------------------------------------------------------------------
// 数値リテラル
// ---------------------------------------------------------------------------

bool Lexer::check_digits(std::uint32_t begin, std::uint32_t end, std::string_view base_name) {
    const std::string_view digits = text_.substr(begin, end - begin);
    if (digits.find_first_not_of('_') == std::string_view::npos) {
        diagnostics_.report(
            Diagnostic::error(Code::InvalidNumber, i18n::format("{}の数字がない", base_name))
                .primary(span(begin == end ? begin - 2 : begin, end)));
        return false;
    }
    for (std::uint32_t i = 0; i < digits.size(); ++i) {
        if (digits.at(i) != '_') {
            continue;
        }
        const bool between_digits =
            i > 0 && i + 1 < digits.size() && digits.at(i - 1) != '_' && digits.at(i + 1) != '_';
        if (!between_digits) {
            diagnostics_.report(
                Diagnostic::error(Code::InvalidNumber, i18n::tr("区切りの `_` の位置が正しくない"))
                    .primary(span(begin + i, begin + i + 1))
                    .help(i18n::tr("`_` は数字と数字の間に 1 つずつだけ書ける（例: 1_000_000）")));
            return false;
        }
    }
    return true;
}

Token Lexer::lex_number() {
    const std::uint32_t begin = pos_;
    const auto error_token = [&] {
        // 数値リテラルの続きに見える文字は読み飛ばし、エラーを 1 つにまとめる
        while (is_identifier_continue(peek()) || (peek() == '.' && is_digit(peek(1)))) {
            ++pos_;
        }
        return make(TokenKind::Error, begin);
    };

    // 16 進・2 進
    if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X' || peek(1) == 'b' || peek(1) == 'B')) {
        const bool hex = peek(1) == 'x' || peek(1) == 'X';
        const std::string_view base_name = hex ? i18n::tr("16進数") : i18n::tr("2進数");
        pos_ += 2;
        const std::uint32_t digits_begin = pos_;
        // 2 進数でも 0〜9 を数字として読み、2〜9 は後でエラーにする
        while (hex ? (is_hex_digit(peek()) || peek() == '_')
                   : (is_digit(peek()) || peek() == '_')) {
            ++pos_;
        }
        const std::uint32_t digits_end = pos_;
        if (!check_digits(digits_begin, digits_end, base_name)) {
            return error_token();
        }

        const unsigned base = hex ? 16 : 2;
        std::uint64_t value = 0;
        bool overflow = false;
        for (std::uint32_t i = digits_begin; i < digits_end; ++i) {
            const char c = text_.at(i);
            if (c == '_') {
                continue;
            }
            if (digit_value(c) >= base) {
                diagnostics_.report(
                    Diagnostic::error(Code::InvalidNumber,
                                      i18n::format("2進数に使えない数字 `{}` がある", c))
                        .primary(span(i, i + 1))
                        .help(i18n::tr("2進数に使える数字は 0 と 1 だけ")));
                return error_token();
            }
            if (value > (std::numeric_limits<std::uint64_t>::max() - digit_value(c)) / base) {
                overflow = true;
            }
            value = (value * base) + digit_value(c);
        }

        const std::uint32_t suffix_begin = pos_;
        while (is_identifier_continue(peek())) {
            ++pos_;
        }
        const std::string_view suffix_text = text_.substr(suffix_begin, pos_ - suffix_begin);
        const auto suffix = parse_numeric_suffix(suffix_text);
        if (!suffix) {
            diagnostics_.report(
                Diagnostic::error(Code::InvalidNumericSuffix,
                                  i18n::format("`{}` は型サフィックスとして使えない", suffix_text))
                    .primary(span(suffix_begin, pos_))
                    .help(i18n::format("{}のリテラルに付けられる型: i8 i16 i32 i64 isize u8 u16 "
                                       "u32 u64 usize",
                                       base_name)));
            return error_token();
        }
        if (is_float_suffix(*suffix)) {
            diagnostics_.report(
                Diagnostic::error(Code::InvalidNumericSuffix,
                                  i18n::format("{}のリテラルに浮動小数の型 `{}` は付けられない",
                                               base_name, suffix_text))
                    .primary(span(suffix_begin, pos_)));
            return error_token();
        }
        if (overflow) {
            diagnostics_.report(
                Diagnostic::error(Code::NumberTooLarge, i18n::tr("整数リテラルの値が大きすぎる"))
                    .primary(span(begin, pos_),
                             i18n::tr("u64 の最大値 18446744073709551615 を超えている")));
            return make(TokenKind::Error, begin);
        }
        return make(TokenKind::IntegerLiteral, begin);
    }

    // 10 進: 整数部 [. 小数部] [e [+-] 指数部] [サフィックス]
    const std::uint32_t int_begin = pos_;
    while (is_digit(peek()) || peek() == '_') {
        ++pos_;
    }
    const std::uint32_t int_end = pos_;
    if (!check_digits(int_begin, int_end, i18n::tr("10進数"))) {
        return error_token();
    }

    bool is_float = false;
    if (peek() == '.' && is_digit(peek(1))) {
        // `0..10` の `..` や `x.method()` の `.` は小数点ではない
        is_float = true;
        ++pos_;
        const std::uint32_t frac_begin = pos_;
        while (is_digit(peek()) || peek() == '_') {
            ++pos_;
        }
        if (!check_digits(frac_begin, pos_, i18n::tr("小数部"))) {
            return error_token();
        }
    }
    if ((peek() == 'e' || peek() == 'E') &&
        (is_digit(peek(1)) || ((peek(1) == '+' || peek(1) == '-') && is_digit(peek(2))))) {
        is_float = true;
        pos_ += (peek(1) == '+' || peek(1) == '-') ? 2U : 1U;
        const std::uint32_t exp_begin = pos_;
        while (is_digit(peek()) || peek() == '_') {
            ++pos_;
        }
        if (!check_digits(exp_begin, pos_, i18n::tr("指数部"))) {
            return error_token();
        }
    }

    // 先頭の 0 は C++ では 8 進数を表すので、紛らわしい書き方を禁止する
    if (text_.at(int_begin) == '0' && int_end - int_begin > 1) {
        diagnostics_.report(
            Diagnostic::error(Code::InvalidNumber, i18n::tr("10進数の先頭に 0 は書けない"))
                .primary(span(int_begin, int_end))
                .note(i18n::tr("C++ と違い、先頭の 0 で 8 進数を表すことはできない"))
                .help(i18n::tr("10進数なら先頭の 0 を取る")));
        return error_token();
    }

    const std::uint32_t digits_end = pos_;
    const std::uint32_t suffix_begin = pos_;
    while (is_identifier_continue(peek())) {
        ++pos_;
    }
    const std::string_view suffix_text = text_.substr(suffix_begin, pos_ - suffix_begin);
    const auto suffix = parse_numeric_suffix(suffix_text);
    if (!suffix) {
        if (suffix_text.starts_with('e') || suffix_text.starts_with('E')) {
            diagnostics_.report(
                Diagnostic::error(Code::InvalidNumber, i18n::tr("指数 `e` の後に数字がない"))
                    .primary(span(suffix_begin, pos_))
                    .help(i18n::tr("指数は 1e9, 2.5e-3 のように書く")));
        } else {
            diagnostics_.report(
                Diagnostic::error(Code::InvalidNumericSuffix,
                                  i18n::format("`{}` は型サフィックスとして使えない", suffix_text))
                    .primary(span(suffix_begin, pos_))
                    .help(i18n::format("数値リテラルに付けられる型: {}", kSuffixList)));
        }
        return error_token();
    }
    if (is_float && *suffix != NumericSuffix::None && !is_float_suffix(*suffix)) {
        diagnostics_.report(
            Diagnostic::error(
                Code::InvalidNumericSuffix,
                i18n::format("浮動小数のリテラルに整数の型 `{}` は付けられない", suffix_text))
                .primary(span(suffix_begin, pos_))
                .help(i18n::tr("付けられる型は f32 と f64")));
        return error_token();
    }

    if (is_float) {
        std::string cleaned;
        for (std::uint32_t i = int_begin; i < digits_end; ++i) {
            if (text_.at(i) != '_') {
                cleaned.push_back(text_.at(i));
            }
        }
        double value = 0.0;
        const auto result = kirx::rt::detail::from_chars_double(
            cleaned.data(), cleaned.data() + cleaned.size(), value);
        if (result.ec != std::errc{}) {
            diagnostics_.report(
                Diagnostic::error(Code::NumberTooLarge,
                                  i18n::tr("浮動小数リテラルが表せる範囲を超えている"))
                    .primary(span(begin, pos_), i18n::tr("f64 で表せない")));
            return make(TokenKind::Error, begin);
        }
        return make(TokenKind::FloatLiteral, begin);
    }

    std::uint64_t value = 0;
    for (std::uint32_t i = int_begin; i < int_end; ++i) {
        const char c = text_.at(i);
        if (c == '_') {
            continue;
        }
        const unsigned d = digit_value(c);
        if (value > (std::numeric_limits<std::uint64_t>::max() - d) / 10) {
            diagnostics_.report(
                Diagnostic::error(Code::NumberTooLarge, i18n::tr("整数リテラルの値が大きすぎる"))
                    .primary(span(begin, pos_),
                             i18n::tr("u64 の最大値 18446744073709551615 を超えている")));
            return make(TokenKind::Error, begin);
        }
        value = (value * 10) + d;
    }
    return make(TokenKind::IntegerLiteral, begin);
}

// ---------------------------------------------------------------------------
// 文字列・文字リテラル
// ---------------------------------------------------------------------------

bool Lexer::lex_escape() {
    const std::uint32_t begin = pos_;
    ++pos_; // `\`
    const char c = peek();
    if (at_end() || c == '\n' || (c == '\r' && peek(1) == '\n')) {
        // 文字列が閉じていないエラーとして lex_string() が報告する
        return true;
    }

    if (c == 'u') {
        ++pos_;
        const auto bad = [&](std::string_view label) {
            diagnostics_.report(
                Diagnostic::error(Code::InvalidEscape, i18n::tr("`\\u` のエスケープが正しくない"))
                    .primary(span(begin, pos_), std::string{label})
                    .help(i18n::tr(
                        "\\u{41} や \\u{1F600} のように、{} の中に 1〜6 桁の 16 進数で書く")));
            return false;
        };
        if (peek() != '{') {
            return bad(i18n::tr("`\\u` の後に `{` がない"));
        }
        ++pos_;
        const std::uint32_t digits_begin = pos_;
        while (is_hex_digit(peek())) {
            ++pos_;
        }
        const std::uint32_t digit_count = pos_ - digits_begin;
        if (peek() != '}') {
            return bad(i18n::tr("`}` で閉じていない"));
        }
        ++pos_;
        if (digit_count == 0 || digit_count > 6) {
            return bad(i18n::tr("16 進数は 1〜6 桁で書く"));
        }
        std::uint32_t cp = 0;
        for (std::uint32_t i = digits_begin; i < digits_begin + digit_count; ++i) {
            cp = (cp * 16) + digit_value(text_.at(i));
        }
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            diagnostics_.report(
                Diagnostic::error(Code::InvalidEscape,
                                  i18n::format("U+{:04X} は Unicode のスカラ値ではない", cp))
                    .primary(span(begin, pos_))
                    .note(i18n::tr("使えるのは U+0000〜U+D7FF と U+E000〜U+10FFFF")));
            return false;
        }
        return true;
    }

    pos_ += char_length_at(pos_);
    if (!simple_escape_value(c)) {
        const std::string_view escape = text_.substr(begin, pos_ - begin);
        const bool printable = is_printable(decode_utf8(escape.substr(1)));
        diagnostics_.report(
            Diagnostic::error(Code::InvalidEscape,
                              printable ? i18n::format("`{}` は使えないエスケープ", escape)
                                        : std::string{i18n::tr("使えないエスケープがある")})
                .primary(span(begin, pos_))
                .help(i18n::tr(R"(使えるエスケープ: \n \r \t \0 \\ \" \' \{ \} \u{XXXX})")));
        return false;
    }
    return true;
}

Token Lexer::lex_string() {
    const std::uint32_t begin = pos_;
    const bool raw = peek() == 'r';
    if (raw) {
        ++pos_;
    }
    const bool multiline = peek() == '"' && peek(1) == '"' && peek(2) == '"';
    pos_ += multiline ? 3 : 1; // 開きの引用符
    return lex_string_rest(begin, begin, multiline, raw, true);
}

Token Lexer::lex_string_rest(std::uint32_t token_begin, std::uint32_t string_begin, bool multiline,
                             bool raw, bool first) {
    if (!first) {
        ++pos_; // 補間の閉じの `}`
    }
    bool ok = true;
    while (true) {
        const char c = peek();
        const bool newline = c == '\n' || (c == '\r' && peek(1) == '\n');
        if (at_end() || (newline && !multiline)) {
            diagnostics_.report(Diagnostic::error(Code::UnterminatedString,
                                                  i18n::tr("文字列リテラルが閉じていない"))
                                    .primary(span(string_begin, pos_),
                                             multiline ? i18n::tr(R"(閉じる `"""` がない)")
                                                       : i18n::tr("閉じる `\"` がない")));
            return make(TokenKind::Error, token_begin);
        }
        if (c == '"') {
            if (!multiline) {
                ++pos_;
                break;
            }
            if (peek(1) == '"' && peek(2) == '"' && peek(3) != '"') {
                pos_ += 3;
                break;
            }
            // 閉じの `"""` の前の `"` は中身
            ++pos_;
            continue;
        }
        if (c == '\\' && !raw) {
            ok = lex_escape() && ok;
            continue;
        }
        if (c == '{' && !raw) {
            ++pos_;
            interpolations_.push_back({.string_begin = string_begin, .multiline = multiline});
            return make(first ? TokenKind::StringHead : TokenKind::StringMiddle, token_begin);
        }
        if (c == '}' && !raw) {
            diagnostics_.report(
                Diagnostic::error(Code::UnsupportedLiteral,
                                  i18n::tr("文字列の中の `}` は対応する `{` がない"))
                    .primary(span(pos_, pos_ + 1))
                    .help(i18n::tr("`}` そのものを書くなら `\\}` と書く")));
            ++pos_;
            ok = false;
            continue;
        }
        pos_ += char_length_at(pos_);
    }
    if (!first) {
        return make(TokenKind::StringTail, token_begin);
    }
    return make(ok ? TokenKind::StringLiteral : TokenKind::Error, token_begin);
}

Token Lexer::lex_format_spec() {
    const std::uint32_t begin = pos_;
    ++pos_; // `:`
    while (!at_end() && peek() != '}' && peek() != '"' && peek() != '\n' && peek() != '{') {
        pos_ += char_length_at(pos_);
    }
    if (peek() != '}') {
        const Interpolation top = interpolations_.back();
        interpolations_.pop_back();
        // 閉じの引用符まで含めて 1 つのエラーにする（後ろで新しい文字列が始まったとみなさない）
        if (!top.multiline && peek() == '"') {
            ++pos_;
        } else if (top.multiline && peek() == '"' && peek(1) == '"' && peek(2) == '"') {
            pos_ += 3;
        }
        diagnostics_.report(
            Diagnostic::error(Code::InvalidFormatSpec, i18n::tr("書式指定が `}` で閉じていない"))
                .primary(span(begin, pos_))
                .secondary(span(top.string_begin, top.string_begin + 1),
                           i18n::tr("この文字列の補間")));
        return make(TokenKind::Error, begin);
    }
    return make(TokenKind::FormatSpec, begin);
}

Token Lexer::lex_char_literal() {
    const std::uint32_t begin = pos_;
    ++pos_; // 開きの `'`
    bool ok = true;
    std::uint32_t count = 0;
    while (true) {
        const char c = peek();
        if (at_end() || c == '\n' || (c == '\r' && peek(1) == '\n')) {
            diagnostics_.report(
                Diagnostic::error(Code::UnterminatedString, i18n::tr("文字リテラルが閉じていない"))
                    .primary(span(begin, pos_), i18n::tr("閉じる `'` がない")));
            return make(TokenKind::Error, begin);
        }
        if (c == '\'') {
            ++pos_;
            break;
        }
        ++count;
        if (c == '\\') {
            ok = lex_escape() && ok;
            continue;
        }
        pos_ += char_length_at(pos_);
    }
    if (ok && count != 1) {
        diagnostics_.report(
            Diagnostic::error(Code::InvalidCharLiteral,
                              count == 0 ? i18n::tr("文字リテラルが空")
                                         : i18n::tr("文字リテラルに 2 文字以上ある"))
                .primary(span(begin, pos_))
                .help(i18n::tr("文字リテラルには 1 文字だけ書く。文字列なら `\"...\"` と書く")));
        ok = false;
    }
    return make(ok ? TokenKind::CharLiteral : TokenKind::Error, begin);
}

// ---------------------------------------------------------------------------
// 記号
// ---------------------------------------------------------------------------

Token Lexer::lex_punctuator() {
    const std::uint32_t begin = pos_;
    const char c0 = peek();
    const char c1 = peek(1);
    const char c2 = peek(2);

    TokenKind kind{};
    std::uint32_t length = 1;
    // c0 に続く文字が next なら長さ 2 の two、そうでなければ長さ 1 の one
    const auto one_or_two = [&](TokenKind one, char next, TokenKind two) {
        if (c1 == next) {
            length = 2;
            return two;
        }
        return one;
    };

    switch (c0) {
        case '(':
            kind = TokenKind::LParen;
            break;
        case ')':
            kind = TokenKind::RParen;
            break;
        case '{':
            kind = TokenKind::LBrace;
            break;
        case '}':
            kind = TokenKind::RBrace;
            break;
        case '[':
            kind = TokenKind::LBracket;
            break;
        case ']':
            kind = TokenKind::RBracket;
            break;
        case ';':
            kind = TokenKind::Semicolon;
            break;
        case ',':
            kind = TokenKind::Comma;
            break;
        case '~':
            kind = TokenKind::Tilde;
            break;
        case ':':
            kind = one_or_two(TokenKind::Colon, ':', TokenKind::ColonColon);
            break;
        case '.':
            kind = one_or_two(TokenKind::Dot, '.', TokenKind::DotDot);
            break;
        case '?':
            if (c1 == '.') {
                kind = TokenKind::QuestionDot;
                length = 2;
            } else {
                kind = one_or_two(TokenKind::Question, '?', TokenKind::QuestionQuestion);
            }
            break;
        case '=':
            if (c1 == '>') {
                kind = TokenKind::FatArrow;
                length = 2;
            } else {
                kind = one_or_two(TokenKind::Equal, '=', TokenKind::EqualEqual);
            }
            break;
        case '!':
            kind = one_or_two(TokenKind::Bang, '=', TokenKind::BangEqual);
            break;
        case '<':
            if (c1 == '<') {
                kind = c2 == '=' ? TokenKind::LessLessEqual : TokenKind::LessLess;
                length = c2 == '=' ? 3 : 2;
            } else {
                kind = one_or_two(TokenKind::Less, '=', TokenKind::LessEqual);
            }
            break;
        case '>':
            if (c1 == '>') {
                kind = c2 == '=' ? TokenKind::GreaterGreaterEqual : TokenKind::GreaterGreater;
                length = c2 == '=' ? 3 : 2;
            } else {
                kind = one_or_two(TokenKind::Greater, '=', TokenKind::GreaterEqual);
            }
            break;
        case '+':
            if (c1 == '+') {
                kind = TokenKind::PlusPlus;
                length = 2;
            } else {
                kind = one_or_two(TokenKind::Plus, '=', TokenKind::PlusEqual);
            }
            break;
        case '-':
            if (c1 == '-') {
                kind = TokenKind::MinusMinus;
                length = 2;
            } else if (c1 == '>') {
                kind = TokenKind::Arrow;
                length = 2;
            } else {
                kind = one_or_two(TokenKind::Minus, '=', TokenKind::MinusEqual);
            }
            break;
        case '*':
            kind = one_or_two(TokenKind::Star, '=', TokenKind::StarEqual);
            break;
        case '/':
            // `//` と `/*` は skip_whitespace_and_comments() で読み飛ばし済み
            kind = one_or_two(TokenKind::Slash, '=', TokenKind::SlashEqual);
            break;
        case '%':
            kind = one_or_two(TokenKind::Percent, '=', TokenKind::PercentEqual);
            break;
        case '&':
            if (c1 == '&') {
                kind = TokenKind::AmpAmp;
                length = 2;
            } else {
                kind = one_or_two(TokenKind::Amp, '=', TokenKind::AmpEqual);
            }
            break;
        case '|':
            if (c1 == '|') {
                kind = TokenKind::PipePipe;
                length = 2;
            } else {
                kind = one_or_two(TokenKind::Pipe, '=', TokenKind::PipeEqual);
            }
            break;
        case '^':
            kind = one_or_two(TokenKind::Caret, '=', TokenKind::CaretEqual);
            break;
        default:
            // is_punctuator_start() と食い違っている
            std::unreachable();
    }
    pos_ += length;
    return make(kind, begin);
}

// ---------------------------------------------------------------------------
// 使えない文字
// ---------------------------------------------------------------------------

Token Lexer::lex_unexpected_characters() {
    const std::uint32_t begin = pos_;
    const std::uint32_t first_length = char_length_at(pos_);
    const char32_t first = decode_utf8(text_.substr(pos_, first_length));
    // 続けて現れた使えない文字はまとめて 1 つのエラーにする
    while (!at_end() && is_unexpected_start(peek())) {
        pos_ += char_length_at(pos_);
    }

    std::string message;
    if (pos_ - begin == first_length) {
        message =
            is_printable(first)
                ? i18n::format("使えない文字 `{}` (U+{:04X}) がある",
                               text_.substr(begin, first_length), static_cast<std::uint32_t>(first))
                : i18n::format("使えない文字 U+{:04X} がある", static_cast<std::uint32_t>(first));
    } else {
        message = i18n::tr("使えない文字がある");
    }
    auto d =
        Diagnostic::error(Code::UnexpectedCharacter, std::move(message)).primary(span(begin, pos_));
    if (first == U'　') {
        d.help(i18n::tr("全角スペースが入っている。半角スペースにする"));
    } else if (first >= 0x80) {
        d.note(i18n::tr("識別子に使えるのは ASCII の英字・数字・`_` だけ。"
                        "それ以外の文字は文字列リテラルかコメントの中にだけ書ける"));
    }
    diagnostics_.report(std::move(d));
    return make(TokenKind::Error, begin);
}

// ---------------------------------------------------------------------------

std::vector<Token> tokenize(const source::SourceFile& file, diag::DiagnosticEngine& diagnostics) {
    Lexer lexer{file, diagnostics};
    std::vector<Token> tokens;
    while (true) {
        tokens.push_back(lexer.next());
        if (tokens.back().is(TokenKind::Eof)) {
            return tokens;
        }
    }
}

} // namespace kirx::lexer
