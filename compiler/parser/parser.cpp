#include "parser/parser.hpp"

#include "diag/code.hpp"
#include "i18n/i18n.hpp"
#include "lexer/lexer.hpp"
#include "lexer/literal.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace kirx::parser {

namespace {

using diag::Code;
using diag::Diagnostic;
using lexer::Token;
using lexer::TokenKind;
using source::Span;

// ---------------------------------------------------------------------------
// 演算子の表
// ---------------------------------------------------------------------------

// 二項演算子・代入演算子の結合の強さ（Pratt パーサの binding power）。
// 左結合は right = left + 1、右結合は right = left にする。
struct InfixOp {
    bool is_assign = false;
    ast::BinaryOp binary{};
    ast::AssignOp assign{};
    int left = 0;
    int right = 0;
};

// 優先順位の段（parser.hpp の表の下から順に 1, 2, ...）。
enum class Prec : std::uint8_t {
    Assign = 1,
    Coalesce,
    LogicalOr,
    LogicalAnd,
    BitOr,
    BitXor,
    BitAnd,
    Equality,
    Relational,
    Shift,
    Additive,
    Multiplicative,
    Prefix,
};

// 段の左側の結合の強さ。段の間に右結合用の隙間を空けるため 2 倍する。
constexpr int left_power(Prec prec) {
    return static_cast<int>(prec) * 2;
}

constexpr InfixOp binary(ast::BinaryOp op, Prec prec) {
    return {
        .is_assign = false,
        .binary = op,
        .assign = {},
        .left = left_power(prec),
        .right = left_power(prec) + 1,
    };
}

constexpr InfixOp assign(ast::AssignOp op) {
    return {
        .is_assign = true,
        .binary = {},
        .assign = op,
        .left = left_power(Prec::Assign),
        .right = left_power(Prec::Assign),
    };
}

// 前置演算子の後ろの式は、これより弱い二項演算子の手前で止める。
constexpr int kPrefixBindingPower = left_power(Prec::Prefix);

std::optional<InfixOp> infix_op(TokenKind kind) {
    using ast::AssignOp;
    using ast::BinaryOp;
    switch (kind) {
        case TokenKind::Star:
            return binary(BinaryOp::Mul, Prec::Multiplicative);
        case TokenKind::Slash:
            return binary(BinaryOp::Div, Prec::Multiplicative);
        case TokenKind::Percent:
            return binary(BinaryOp::Rem, Prec::Multiplicative);
        case TokenKind::Plus:
            return binary(BinaryOp::Add, Prec::Additive);
        case TokenKind::Minus:
            return binary(BinaryOp::Sub, Prec::Additive);
        case TokenKind::LessLess:
            return binary(BinaryOp::Shl, Prec::Shift);
        case TokenKind::GreaterGreater:
            return binary(BinaryOp::Shr, Prec::Shift);
        case TokenKind::Less:
            return binary(BinaryOp::Lt, Prec::Relational);
        case TokenKind::LessEqual:
            return binary(BinaryOp::Le, Prec::Relational);
        case TokenKind::Greater:
            return binary(BinaryOp::Gt, Prec::Relational);
        case TokenKind::GreaterEqual:
            return binary(BinaryOp::Ge, Prec::Relational);
        case TokenKind::EqualEqual:
            return binary(BinaryOp::Eq, Prec::Equality);
        case TokenKind::BangEqual:
            return binary(BinaryOp::Ne, Prec::Equality);
        case TokenKind::Amp:
            return binary(BinaryOp::BitAnd, Prec::BitAnd);
        case TokenKind::Caret:
            return binary(BinaryOp::BitXor, Prec::BitXor);
        case TokenKind::Pipe:
            return binary(BinaryOp::BitOr, Prec::BitOr);
        case TokenKind::AmpAmp:
            return binary(BinaryOp::LogicalAnd, Prec::LogicalAnd);
        case TokenKind::PipePipe:
            return binary(BinaryOp::LogicalOr, Prec::LogicalOr);
        case TokenKind::QuestionQuestion: {
            // 右結合（`a ?? b ?? c` は `a ?? (b ?? c)`）
            InfixOp op = binary(BinaryOp::Coalesce, Prec::Coalesce);
            op.right = op.left;
            return op;
        }
        case TokenKind::Equal:
            return assign(AssignOp::Assign);
        case TokenKind::PlusEqual:
            return assign(AssignOp::AddAssign);
        case TokenKind::MinusEqual:
            return assign(AssignOp::SubAssign);
        case TokenKind::StarEqual:
            return assign(AssignOp::MulAssign);
        case TokenKind::SlashEqual:
            return assign(AssignOp::DivAssign);
        case TokenKind::PercentEqual:
            return assign(AssignOp::RemAssign);
        case TokenKind::LessLessEqual:
            return assign(AssignOp::ShlAssign);
        case TokenKind::GreaterGreaterEqual:
            return assign(AssignOp::ShrAssign);
        case TokenKind::AmpEqual:
            return assign(AssignOp::AndAssign);
        case TokenKind::PipeEqual:
            return assign(AssignOp::OrAssign);
        case TokenKind::CaretEqual:
            return assign(AssignOp::XorAssign);
        default:
            return std::nullopt;
    }
}

std::optional<ast::UnaryOp> prefix_op(TokenKind kind) {
    switch (kind) {
        case TokenKind::Minus:
            return ast::UnaryOp::Neg;
        case TokenKind::Bang:
            return ast::UnaryOp::Not;
        case TokenKind::Tilde:
            return ast::UnaryOp::BitNot;
        case TokenKind::PlusPlus:
            return ast::UnaryOp::PreInc;
        case TokenKind::MinusMinus:
            return ast::UnaryOp::PreDec;
        case TokenKind::Amp:
            return ast::UnaryOp::AddrOf;
        case TokenKind::Star:
            return ast::UnaryOp::Deref;
        default:
            return std::nullopt;
    }
}

// `operator` の後ろに書ける演算子。
std::optional<ast::OverloadableOp> overloadable_op(TokenKind kind) {
    using ast::OverloadableOp;
    switch (kind) {
        case TokenKind::Plus:
            return OverloadableOp::Add;
        case TokenKind::Minus:
            return OverloadableOp::Sub;
        case TokenKind::Star:
            return OverloadableOp::Mul;
        case TokenKind::Slash:
            return OverloadableOp::Div;
        case TokenKind::Percent:
            return OverloadableOp::Rem;
        case TokenKind::EqualEqual:
            return OverloadableOp::Eq;
        case TokenKind::BangEqual:
            return OverloadableOp::Ne;
        case TokenKind::Less:
            return OverloadableOp::Lt;
        case TokenKind::LessEqual:
            return OverloadableOp::Le;
        case TokenKind::Greater:
            return OverloadableOp::Gt;
        case TokenKind::GreaterEqual:
            return OverloadableOp::Ge;
        default:
            return std::nullopt;
    }
}

// 仕様（docs/spec.md）にはあるが、まだ構文解析が対応していない予約語。
// これが出てきたら「書き方が違う」ではなく「まだ使えない」と報告する。
bool is_unsupported_keyword(TokenKind kind) {
    switch (kind) {
        case TokenKind::KwPanic:
        case TokenKind::KwRef:
        case TokenKind::KwSelf:
        case TokenKind::KwShared:
        case TokenKind::KwVirtual: // メンバの先頭だけで読む（parse_member）
        case TokenKind::KwOverride:
        case TokenKind::KwWeak: // フィールドの先頭だけで読む（parse_member）
            return true;
        default:
            return false;
    }
}

// エラーメッセージの文の中に置く、トークンの種類の説明。
// "`;`" のようにバッククォートで囲んだものは、前後の日本語との間に空白を入れる。
std::string describe_subject(std::string_view description) {
    std::string s{description};
    // 日本語の文に埋め込むときだけ、` の前後に空白を入れる（英語の文は書式の側で空白を入れる）
    if (i18n::language() == i18n::Language::English) {
        return s;
    }
    if (s.ends_with('`')) {
        s += ' ';
    }
    return s;
}

std::string describe_object(std::string_view description) {
    std::string s = describe_subject(description);
    if (i18n::language() != i18n::Language::English && s.starts_with('`')) {
        s.insert(0, 1, ' ');
    }
    return s;
}

// ---------------------------------------------------------------------------
// Parser
// ---------------------------------------------------------------------------

class Parser {
public:
    Parser(const source::SourceFile& file, std::span<const Token> tokens, ast::Arena& arena,
           diag::DiagnosticEngine& diagnostics)
        : file_(file), tokens_(tokens), arena_(arena), diagnostics_(diagnostics) {
        // 最後は必ず Eof（tokenize() の約束）。peek() はこれを頼りに範囲外を読まない
        if (tokens_.empty() || !tokens_.back().is(TokenKind::Eof)) {
            std::abort(); // 前提条件の違反
        }
    }

#include "parser/modern.inc"

    ast::File parse_declarations(const std::vector<ast::ImportDecl>& imports,
                                 const std::vector<ast::CppInclude>& cpp_includes) {
        std::vector<ast::Decl*> decls;
        while (!at(TokenKind::Eof)) {
            if (at(TokenKind::KwImport)) {
                if (can_report()) {
                    report(
                        Diagnostic::error(Code::ExpectedDeclaration,
                                          i18n::tr("import はファイルの先頭（宣言より前）に書く"))
                            .primary(peek().span));
                }
                if (at_cpp_import()) {
                    parse_cpp_import();
                } else {
                    parse_import();
                }
                continue;
            }
            std::optional<Span> public_at;
            if (at(TokenKind::KwPublic)) {
                public_at = advance().span;
            }
            if (at(TokenKind::KwExtern)) {
                if (public_at && can_report()) {
                    report(
                        Diagnostic::error(Code::ExpectedDeclaration,
                                          i18n::tr("`public` は `extern cpp` の中の宣言に付ける"))
                            .primary(*public_at)
                            .help(i18n::tr("`extern cpp { public void f(); }` のように書く")));
                }
                parse_extern_block(decls);
                continue;
            }
            ast::Decl* decl = nullptr;
            if (at(TokenKind::KwUnsafe) && looks_like_function_start(1)) {
                // `unsafe` 関数（docs/spec.md §5.8）
                const std::uint32_t begin = advance().span.begin;
                decl = parse_function(begin, true);
            } else if (at(TokenKind::KwStruct) || at(TokenKind::KwClass) ||
                       at(TokenKind::KwInterface) || at(TokenKind::KwUnique) ||
                       (at(TokenKind::KwShared) && peek(1).is(TokenKind::KwClass))) {
                decl = parse_struct();
            } else if (at(TokenKind::KwEnum)) {
                decl = parse_enum();
            } else if (looks_like_function_start()) {
                decl = parse_function();
            }
            if (decl != nullptr) {
                if (public_at) {
                    decl->set_public();
                }
                decls.push_back(decl);
                continue;
            }
            if (public_at) {
                if (can_report()) {
                    report(Diagnostic::error(Code::ExpectedDeclaration,
                                             expected_message(i18n::tr("`public` の後に宣言")))
                               .primary(peek().span)
                               .secondary(*public_at, i18n::tr("ここで `public` を付けている")));
                }
                skip_to_decl_boundary();
                continue;
            }
            if (can_report()) {
                if (is_unsupported_keyword(peek().kind)) {
                    report_unsupported_keyword();
                } else {
                    report(
                        Diagnostic::error(Code::ExpectedDeclaration,
                                          expected_message(i18n::tr("宣言")))
                            .primary(peek().span)
                            .note(i18n::tr("ファイルのトップレベルに書けるのは関数・struct・class・"
                                           "enum の宣言だけ")));
                }
            }
            advance();
            skip_to_decl_boundary();
        }
        return {
            .file = file_.id(),
            .imports = arena_.copy(imports),
            .cpp_includes = arena_.copy(cpp_includes),
            .decls = arena_.copy(decls),
        };
    }

private:
    // 今のトークンから `import cpp "..."` が始まっていれば true。
    [[nodiscard]] bool at_cpp_import() const {
        return at(TokenKind::KwImport) && peek(1).is(TokenKind::Identifier) &&
               text(peek(1)) == "cpp" && peek(2).is(TokenKind::StringLiteral);
    }

    // `import cpp "<vector>";` / `import cpp "mylib.hpp";`。今のトークンは `import`。
    // ヘッダの名前が正しくなければ報告して nullopt。
    std::optional<ast::CppInclude> parse_cpp_import() {
        const std::uint32_t begin = advance().span.begin; // `import`
        advance();                                        // `cpp`
        const Token& name = advance();
        const std::string header = decode_simple_string(text(name));
        if (!eat(TokenKind::Semicolon) && can_report()) {
            report(Diagnostic::error(Code::ExpectedToken, expected_message("`;`"))
                       .primary(peek().span));
        }
        const bool system = header.starts_with('<');
        const bool valid = !header.empty() && system == header.ends_with('>') &&
                           (!system || header.size() > 2) &&
                           header.find_first_of("\"\n<>", system ? 1 : 0) ==
                               (system ? header.size() - 1 : std::string::npos);
        if (!valid) {
            report(
                Diagnostic::error(Code::ExpectedToken, i18n::tr("C++ のヘッダの名前が正しくない"))
                    .primary(name.span)
                    .help(i18n::tr(
                        "`import cpp \"<vector>\";` か `import cpp \"mylib.hpp\";` と書く")));
            return std::nullopt;
        }
        return ast::CppInclude{.header = arena_.copy(header), .span = span_from(begin)};
    }

    // Accept named template specializations, never arbitrary C++ expressions.
    static bool valid_specialization(std::string_view name) {
        const auto letter = [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        };
        const auto digit = [](char c) { return c >= '0' && c <= '9'; };
        std::size_t depth = 0;
        bool need_name = true;
        bool identifier = false;
        while (!name.empty()) {
            const char c = name.front();
            name.remove_prefix(1);
            if (c == ' ') {
                continue;
            }
            if (need_name) {
                identifier = letter(c);
                if (!identifier && !(depth && digit(c))) {
                    return false;
                }
                while (!name.empty() &&
                       (digit(name.front()) || (identifier && letter(name.front())))) {
                    name.remove_prefix(1);
                }
                need_name = false;
            } else if (identifier && c == ':' && name.starts_with(':')) {
                name.remove_prefix(1);
                need_name = true;
            } else if (identifier && c == '<') {
                ++depth;
                need_name = true;
            } else if (depth && c == ',') {
                need_name = true;
            } else if (depth && c == '>') {
                identifier = false;
                if (--depth == 0) {
                    return name.empty();
                }
            } else {
                return false;
            }
        }
        return false;
    }

    // `extern cpp ["名前空間"] { 宣言... }`（docs/spec.md §9.1 の Phase 1）。今のトークンは
    // `extern`。中に書ける宣言は、本体のない関数と、C++ の型を表す struct。中の宣言は decls に
    // 加える（`extern cpp` の情報を付けて）。
    void parse_extern_block(std::vector<ast::Decl*>& decls) {
        const std::uint32_t begin = advance().span.begin; // `extern`
        if (!at(TokenKind::Identifier) || text(peek()) != "cpp") {
            if (can_report()) {
                report(Diagnostic::error(Code::ExpectedToken, expected_message("`cpp`"))
                           .primary(peek().span)
                           .help(i18n::tr("C++ の宣言は `extern cpp { ... }` の中に書く")));
            }
            skip_to_decl_boundary();
            return;
        }
        advance(); // `cpp`
        std::string_view ns;
        if (at(TokenKind::StringLiteral)) {
            const Token& t = advance();
            const std::string name = decode_simple_string(text(t));
            const bool valid = !name.empty() && name.front() != ':' && name.back() != ':' &&
                               std::ranges::all_of(name, [](char c) {
                                   return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                          (c >= '0' && c <= '9') || c == '_' || c == ':';
                               });
            if (!valid) {
                report(Diagnostic::error(Code::ExpectedToken,
                                         i18n::tr("C++ の名前空間の名前が正しくない"))
                           .primary(t.span)
                           .help(i18n::tr("`extern cpp \"fmt\" { ... }` のように書く（入れ子は "
                                          "`\"a::b\"`）")));
            } else {
                ns = arena_.copy(name);
            }
        }
        const auto* info = arena_.make<ast::ExternCpp>(ast::ExternCpp{
            .ns = ns,
            .span = span_from(begin),
        });
        const Span open = peek().span;
        if (!eat(TokenKind::LBrace)) {
            if (can_report()) {
                report(Diagnostic::error(Code::ExpectedToken, expected_message("`{`"))
                           .primary(peek().span, i18n::tr("ここに `{ C++ の宣言... }` が必要")));
            }
            skip_to_decl_boundary();
            return;
        }
        in_extern_ = true;
        while (!at(TokenKind::RBrace) && !at(TokenKind::Eof)) {
            const std::size_t start = pos_;
            const auto* binding = info;
            if (at(TokenKind::StringLiteral)) {
                const Token& symbol = advance();
                const auto native = decode_simple_string(text(symbol));
                if (!valid_specialization(native)) {
                    report(Diagnostic::error(Code::ExpectedToken, expected_message("`vector<int>`"))
                               .primary(symbol.span));
                } else {
                    auto* specialized = arena_.make<ast::ExternCpp>(*info);
                    specialized->specialization = arena_.copy(native);
                    binding = specialized;
                }
            }
            const bool is_public = eat(TokenKind::KwPublic);
            ast::Decl* decl = nullptr;
            if (at(TokenKind::KwUnsafe) && looks_like_function_start(1)) {
                const std::uint32_t fn_begin = advance().span.begin;
                decl = parse_function(fn_begin, true);
            } else if (at(TokenKind::KwConst)) {
                decl = parse_extern_constant();
            } else if (at(TokenKind::KwStruct) ||
                       (at(TokenKind::KwUnique) && peek(1).is(TokenKind::KwStruct))) {
                decl = parse_struct();
            } else if (looks_like_function_start()) {
                decl = parse_function();
            } else {
                if (can_report()) {
                    report(
                        Diagnostic::error(Code::ExpectedDeclaration,
                                          i18n::tr("`extern cpp` の中に書けるのは、関数と struct の"
                                                   "宣言だけ"))
                            .primary(peek().span)
                            .help(i18n::tr("C++ の関数は `f64 sqrt(f64 x);`、C++ の型は "
                                           "`struct Engine { ... }` と書く")));
                }
                advance();
                skip_to_member_boundary();
                continue;
            }
            decl->set_extern_cpp(binding);
            if (const auto* st = ast::dyn_cast<ast::StructDecl>(decl)) {
                for (ast::FunctionDecl* method : st->methods()) {
                    method->set_extern_cpp(info);
                }
            }
            if (is_public) {
                decl->set_public();
            }
            decls.push_back(decl);
            if (pos_ == start) {
                advance();
            }
        }
        in_extern_ = false;
        expect_closing(TokenKind::RBrace, open);
        eat(TokenKind::Semicolon);
    }

    // `extern cpp` の中の定数 `const 型 名前;`（C のマクロ・変数・enum の値）。今のトークンは
    // `const`。引数のない関数（FunctionModifiers::is_constant）として表す。
    ast::Decl* parse_extern_constant() {
        const std::uint32_t begin = advance().span.begin; // `const`
        ast::TypeExpr* type = parse_type();
        ast::Identifier name{.name = {}, .span = after_prev()};
        if (at(TokenKind::Identifier)) {
            name = identifier(advance());
        } else if (can_report()) {
            report(Diagnostic::error(Code::ExpectedToken, expected_message(i18n::tr("定数の名前")))
                       .primary(peek().span));
        }
        if (!expect_semicolon()) {
            skip_to_member_boundary();
        }
        ast::FunctionModifiers modifiers;
        modifiers.is_constant = true;
        return arena_.make<ast::FunctionDecl>(span_from(begin), type, name, std::span<ast::Param>{},
                                              nullptr, modifiers);
    }

    // `import a.b;` / `import a.b { X, Y };`。今のトークンは `import`。
    ast::ImportDecl parse_import() {
        const std::uint32_t begin = advance().span.begin; // `import`
        std::vector<ast::Identifier> path;
        std::vector<ast::Identifier> names;
        bool has_names = false;
        const auto fail = [&] {
            // 文の終わり（`;`）か、次の宣言まで読み飛ばす
            while (!at(TokenKind::Eof) && !at(TokenKind::Semicolon) && !at(TokenKind::KwImport) &&
                   !looks_like_function_start() && !at(TokenKind::KwStruct) &&
                   !at(TokenKind::KwClass) && !at(TokenKind::KwEnum) && !at(TokenKind::KwPublic)) {
                advance();
            }
            eat(TokenKind::Semicolon);
        };
        if (!at(TokenKind::Identifier)) {
            if (can_report()) {
                report(Diagnostic::error(Code::ExpectedToken,
                                         expected_message(i18n::tr("モジュールのパス")))
                           .primary(peek().span)
                           .help(i18n::tr("`import geometry.vec;` のように書く")));
            }
            fail();
            return {
                .path = {},
                .names = {},
                .has_names = false,
                .span = span_from(begin),
                .path_span = span_from(begin),
            };
        }
        const std::uint32_t path_begin = peek().span.begin;
        path.push_back(identifier(advance()));
        while (eat(TokenKind::Dot)) {
            if (!at(TokenKind::Identifier)) {
                if (can_report()) {
                    report(Diagnostic::error(Code::ExpectedToken,
                                             expected_message(i18n::tr("モジュールの名前")))
                               .primary(peek().span));
                }
                fail();
                return {
                    .path = {},
                    .names = {},
                    .has_names = false,
                    .span = span_from(begin),
                    .path_span = span_from(path_begin),
                };
            }
            path.push_back(identifier(advance()));
        }
        const Span path_span = span_from(path_begin);
        if (at(TokenKind::LBrace)) {
            const Span open = advance().span;
            has_names = true;
            while (at(TokenKind::Identifier)) {
                names.push_back(identifier(advance()));
                if (!eat(TokenKind::Comma)) {
                    break;
                }
            }
            expect_closing(TokenKind::RBrace, open);
        }
        if (!eat(TokenKind::Semicolon) && can_report()) {
            report(Diagnostic::error(Code::ExpectedToken, expected_message("`;`"))
                       .primary(peek().span));
            fail();
        }
        return {
            .path = arena_.copy(path),
            .names = arena_.copy(names),
            .has_names = has_names,
            .span = span_from(begin),
            .path_span = path_span,
        };
    }

    // `{ ... }` のない import のパスの最後の名前（`vec`）に続く `vec . Name` を、1 つの名前
    // `vec.Name` のトークンにまとめる（今の位置から後ろだけ）。`a.vec.x` のように `.` の後ろに
    // ある `vec` はまとめない。
    void merge_qualified_names(const std::vector<ast::ImportDecl>& imports) {
        std::vector<std::string_view> aliases;
        for (const ast::ImportDecl& import : imports) {
            if (!import.has_names && !import.path.empty()) {
                aliases.push_back(import.path.back().name);
            }
        }
        if (aliases.empty()) {
            return;
        }
        merged_.assign(tokens_.begin(), tokens_.end());
        std::vector<Token> out(merged_.begin(),
                               merged_.begin() + static_cast<std::ptrdiff_t>(pos_));
        for (std::size_t i = pos_; i < merged_.size(); ++i) {
            const Token& t = merged_.at(i);
            const bool after_dot = i > 0 && merged_.at(i - 1).is(TokenKind::Dot);
            if (t.is(TokenKind::Identifier) && !after_dot && i + 2 < merged_.size() &&
                merged_.at(i + 1).is(TokenKind::Dot) &&
                merged_.at(i + 2).is(TokenKind::Identifier) &&
                std::ranges::find(aliases, text(t)) != aliases.end()) {
                const Token& member = merged_.at(i + 2);
                Token joined = t;
                joined.span.end = member.span.end;
                qualified_.emplace(joined.span.begin,
                                   arena_.copy(std::format("{}.{}", text(t), text(member))));
                out.push_back(joined);
                i += 2;
                continue;
            }
            out.push_back(t);
        }
        merged_ = std::move(out);
        tokens_ = merged_;
    }

    // -----------------------------------------------------------------------
    // トークンの読み出し
    // -----------------------------------------------------------------------

    [[nodiscard]] const Token& peek(std::size_t n = 0) const {
        return tokens_.subspan(std::min(pos_ + n, tokens_.size() - 1)).front();
    }

    [[nodiscard]] bool at(TokenKind kind) const { return peek().is(kind); }

    // 直前に読んだトークン。pos_ が 0 より大きいときだけ呼ぶ。
    [[nodiscard]] const Token& prev() const { return tokens_.subspan(pos_ - 1).front(); }

    // 今のトークンを返して次に進む。Eof の上では進まない。
    const Token& advance() {
        const Token& t = peek();
        if (pos_ + 1 < tokens_.size()) {
            ++pos_;
        }
        return t;
    }

    bool eat(TokenKind kind) {
        if (at(kind)) {
            advance();
            return true;
        }
        return false;
    }

    // 直前に読んだトークンの終わり。まだ何も読んでいなければファイルの先頭。
    [[nodiscard]] std::uint32_t prev_end() const { return pos_ == 0 ? 0 : prev().span.end; }

    [[nodiscard]] Span span(std::uint32_t begin, std::uint32_t end) const {
        return {.file = file_.id(), .begin = begin, .end = std::max(begin, end)};
    }

    // begin から直前に読んだトークンの終わりまで。
    [[nodiscard]] Span span_from(std::uint32_t begin) const { return span(begin, prev_end()); }

    // 直前に読んだトークンの直後の、幅 0 の位置（「ここに `;` が必要」を指すのに使う）。
    [[nodiscard]] Span after_prev() const { return span(prev_end(), prev_end()); }

    [[nodiscard]] std::string_view text(const Token& t) const {
        if (!qualified_.empty() && t.is(TokenKind::Identifier)) {
            if (const auto it = qualified_.find(t.span.begin); it != qualified_.end()) {
                return it->second; // `vec.Name`（merge_qualified_names）
            }
        }
        return file_.text().substr(t.span.begin, t.span.size());
    }

    [[nodiscard]] ast::Identifier identifier(const Token& t) const {
        return {.name = text(t), .span = t.span};
    }

    // `型 名前 (` の並び。M1 のトップレベルに書けるのは関数の宣言だけなので、
    // エラーから回復するときの目印にもする。
    // offset 番目のトークンから型（`int`、`List<List<int>>`）が書かれているように見えれば、
    // そのトークンの数。
    [[nodiscard]] std::optional<std::size_t> type_length_at(std::size_t offset) const {
        if (peek(offset).is(TokenKind::Star)) {
            // 生ポインタ `*T` / `*const T`
            const std::size_t prefix = peek(offset + 1).is(TokenKind::KwConst) ? 2 : 1;
            const std::optional<std::size_t> n = type_length_at(offset + prefix);
            return n ? std::optional<std::size_t>{*n + prefix} : std::nullopt;
        }
        std::optional<std::size_t> n = base_type_length_at(offset);
        // 固定長の配列 `T[N]`
        while (n && peek(offset + *n).is(TokenKind::LBracket) &&
               peek(offset + *n + 1).is(TokenKind::IntegerLiteral) &&
               peek(offset + *n + 2).is(TokenKind::RBracket)) {
            *n += 3;
        }
        if (n && peek(offset + *n).is(TokenKind::Question)) {
            return *n + 1;
        }
        return n;
    }

    // `?` を除いた型のトークンの数。
    [[nodiscard]] std::optional<std::size_t> base_type_length_at(std::size_t offset) const {
        if (peek(offset).is(TokenKind::KwFn)) {
            return function_type_length_at(offset);
        }
        if (peek(offset).is(TokenKind::KwExtern) && peek(offset + 1).is(TokenKind::KwFn)) {
            // C の関数ポインタの型 `extern fn(...)`
            const std::optional<std::size_t> n = function_type_length_at(offset + 1);
            return n ? std::optional<std::size_t>{*n + 1} : std::nullopt;
        }
        if (peek(offset).is(TokenKind::LParen)) {
            return tuple_type_length_at(offset);
        }
        if (!peek(offset).is(TokenKind::Identifier)) {
            return std::nullopt;
        }
        if (!peek(offset + 1).is(TokenKind::Less)) {
            return 1;
        }
        int depth = 0;
        for (std::size_t i = offset + 1;; ++i) {
            const TokenKind kind = peek(i).kind;
            if (kind == TokenKind::KwFn || kind == TokenKind::LParen) {
                // 型引数の中の関数型（`List<fn(int) -> int>`）・タプル型（`List<(int, int)>`）
                const std::optional<std::size_t> n =
                    kind == TokenKind::KwFn ? function_type_length_at(i) : tuple_type_length_at(i);
                if (!n) {
                    return std::nullopt;
                }
                i += *n - 1;
                continue;
            }
            if (kind == TokenKind::Less) {
                ++depth;
            } else if (kind == TokenKind::Greater) {
                --depth;
            } else if (kind == TokenKind::GreaterGreater) {
                depth -= 2;
            } else if (kind != TokenKind::Identifier && kind != TokenKind::Comma &&
                       kind != TokenKind::Question && kind != TokenKind::Star &&
                       kind != TokenKind::KwConst && kind != TokenKind::LBracket &&
                       kind != TokenKind::RBracket && kind != TokenKind::IntegerLiteral) {
                return std::nullopt;
            }
            if (depth < 0) {
                return std::nullopt;
            }
            if (depth == 0) {
                return i + 1 - offset;
            }
        }
    }

    // offset 番目のトークンからタプル型（`(int, string)`。要素は 2 個以上）が書かれているように
    // 見えれば、そのトークンの数。
    [[nodiscard]] std::optional<std::size_t> tuple_type_length_at(std::size_t offset) const {
        if (!peek(offset).is(TokenKind::LParen)) {
            return std::nullopt;
        }
        std::size_t i = offset + 1;
        std::size_t count = 0;
        while (true) {
            const std::optional<std::size_t> n = type_length_at(i);
            if (!n) {
                return std::nullopt;
            }
            i += *n;
            ++count;
            if (peek(i).is(TokenKind::RParen)) {
                break;
            }
            if (!peek(i).is(TokenKind::Comma)) {
                return std::nullopt;
            }
            ++i;
        }
        if (count < 2) {
            return std::nullopt;
        }
        return i + 1 - offset;
    }

    // offset 番目のトークンから関数型（`fn(int, string) -> bool`）が書かれているように見えれば、
    // そのトークンの数。
    [[nodiscard]] std::optional<std::size_t> function_type_length_at(std::size_t offset) const {
        if (!peek(offset).is(TokenKind::KwFn) || !peek(offset + 1).is(TokenKind::LParen)) {
            return std::nullopt;
        }
        std::size_t i = offset + 2;
        if (!peek(i).is(TokenKind::RParen)) {
            while (true) {
                const std::optional<std::size_t> n = type_length_at(i);
                if (!n) {
                    return std::nullopt;
                }
                i += *n;
                if (peek(i).is(TokenKind::RParen)) {
                    break;
                }
                if (!peek(i).is(TokenKind::Comma)) {
                    return std::nullopt;
                }
                ++i;
            }
        }
        ++i; // `)`
        if (peek(i).is(TokenKind::Arrow)) {
            const std::optional<std::size_t> n = type_length_at(i + 1);
            if (!n) {
                return std::nullopt;
            }
            i += 1 + *n;
        }
        return i - offset;
    }

    // `(` から始まるラムダ（`(int x) => ...`, `(x, y) => ...`, `(string msg) { ... }`）に
    // 見えれば true。引数の並びの `)` の後ろが `=>` か、（struct のリテラルを書ける所なら）`{`。
    // offset は `(` の位置。
    [[nodiscard]] bool looks_like_lambda(std::size_t offset = 0) const {
        if (!peek(offset).is(TokenKind::LParen)) {
            return false;
        }
        std::size_t i = offset + 1;
        if (!peek(i).is(TokenKind::RParen)) {
            while (true) {
                if (peek(i).is(TokenKind::Identifier) &&
                    (peek(i + 1).is(TokenKind::Comma) || peek(i + 1).is(TokenKind::RParen))) {
                    ++i; // 型を省略した引数
                } else {
                    const std::optional<std::size_t> n = type_length_at(i);
                    if (!n || !peek(i + *n).is(TokenKind::Identifier)) {
                        return false;
                    }
                    i += *n + 1;
                }
                if (peek(i).is(TokenKind::RParen)) {
                    break;
                }
                if (!peek(i).is(TokenKind::Comma)) {
                    return false;
                }
                ++i;
            }
        }
        const Token& next = peek(i + 1);
        return next.is(TokenKind::FatArrow) ||
               (allow_struct_literal_ && next.is(TokenKind::LBrace));
    }

    // offset 番目のトークンからラムダのキャプチャ `[ref x, ref y]` が書かれているように見えれば、
    // そのトークンの数。
    [[nodiscard]] std::optional<std::size_t> captures_length_at(std::size_t offset) const {
        if (!peek(offset).is(TokenKind::LBracket)) {
            return std::nullopt;
        }
        std::size_t i = offset + 1;
        while (true) {
            if (!peek(i).is(TokenKind::KwRef) || !peek(i + 1).is(TokenKind::Identifier)) {
                return std::nullopt;
            }
            i += 2;
            if (peek(i).is(TokenKind::RBracket)) {
                return i + 1 - offset;
            }
            if (!peek(i).is(TokenKind::Comma)) {
                return std::nullopt;
            }
            ++i;
        }
    }

    // offset 番目のトークンから型引数の宣言（`<T>`, `<K, V: Comparable + Hashable>`）が
    // 書かれているように見えれば、そのトークンの数。
    [[nodiscard]] std::optional<std::size_t> type_params_length_at(std::size_t offset) const {
        if (!peek(offset).is(TokenKind::Less)) {
            return std::nullopt;
        }
        std::size_t i = offset + 1;
        while (true) {
            if (!peek(i).is(TokenKind::Identifier)) {
                return std::nullopt;
            }
            ++i;
            if (peek(i).is(TokenKind::Colon)) {
                do {
                    ++i;
                    if (!peek(i).is(TokenKind::Identifier)) {
                        return std::nullopt;
                    }
                    ++i;
                } while (peek(i).is(TokenKind::Plus));
            }
            if (peek(i).is(TokenKind::Greater)) {
                return i + 1 - offset;
            }
            if (!peek(i).is(TokenKind::Comma)) {
                return std::nullopt;
            }
            ++i;
        }
    }

    // `fn 名前` は関数宣言。`fn(` は従来の関数型として読む。
    [[nodiscard]] bool starts_fn_declaration(std::size_t offset = 0) const {
        return peek(offset).is(TokenKind::KwFn) && peek(offset + 1).is(TokenKind::Identifier);
    }

    // `fn 名前<T>(` と、従来の `型 名前<T>(` を認識する。
    [[nodiscard]] bool looks_like_function_start(std::size_t offset = 0) const {
        const std::optional<std::size_t> n = starts_fn_declaration(offset)
                                                 ? std::optional<std::size_t>{1}
                                                 : type_length_at(offset);
        if (!n || !peek(offset + *n).is(TokenKind::Identifier)) {
            return false;
        }
        const std::size_t params = type_params_length_at(offset + *n + 1).value_or(0);
        return peek(offset + *n + 1 + params).is(TokenKind::LParen);
    }

    // 式の中の `名前<型, ...>` の後ろに `(`・`.`・（許される所で）`{` が続けば、
    // 型引数の付いた名前（`max<int>(...)`, `Stack<int>()`, `Pair<int, string>{...}`）とみなして、
    // `名前<...>` のトークンの数を返す。`a < b > (c)` という式もこの形になるが、型引数とみなす。
    [[nodiscard]] std::optional<std::size_t> generic_name_length() const {
        if (!peek(1).is(TokenKind::Less)) {
            return std::nullopt;
        }
        const std::optional<std::size_t> n = base_type_length_at(0);
        if (!n || *n < 3) {
            return std::nullopt;
        }
        const Token& next = peek(*n);
        if (next.is(TokenKind::LParen) || next.is(TokenKind::Dot) ||
            (allow_struct_literal_ && next.is(TokenKind::LBrace))) {
            return n;
        }
        return std::nullopt;
    }

    // `型 名前` の並び（変数の宣言の始まり）。`a < b > c` のような式も宣言とみなす。
    [[nodiscard]] bool scoped_async() const {
        return at(TokenKind::Identifier) && text(peek()) == "async" &&
               peek(1).is(TokenKind::Identifier) && peek(2).is(TokenKind::LBrace);
    }

    [[nodiscard]] bool prefix_await() const {
        return at(TokenKind::Identifier) && text(peek()) == "await" &&
               peek(1).is(TokenKind::Identifier) && !peek(2).is(TokenKind::Equal);
    }

    [[nodiscard]] bool looks_like_var_decl() const {
        if (scoped_async() || prefix_await()) {
            return false;
        }
        if (at(TokenKind::KwConst) || at(TokenKind::KwAuto)) {
            return true;
        }
        const std::optional<std::size_t> n = type_length_at(0);
        if (!n || !peek(*n).is(TokenKind::Identifier)) {
            return false;
        }
        // `a ? b : c` のような式と区別するため、`T? x` の後ろは `=` か `;` に限る
        return !peek(*n - 1).is(TokenKind::Question) || peek(*n + 1).is(TokenKind::Equal) ||
               peek(*n + 1).is(TokenKind::Semicolon);
    }

    // -----------------------------------------------------------------------
    // エラーの報告
    // -----------------------------------------------------------------------

    // 今のトークンについて構文のエラーを報告してよいか。
    // 字句のエラーのトークンとその直後は、字句解析が報告済みなので報告しない。
    // 同じトークンについては 1 回だけ報告する。
    [[nodiscard]] bool can_report() const {
        if (at(TokenKind::Error) || pos_ == last_error_pos_) {
            return false;
        }
        return pos_ == 0 || !prev().is(TokenKind::Error);
    }

    void report(Diagnostic diagnostic) {
        last_error_pos_ = pos_;
        diagnostics_.report(std::move(diagnostic));
    }

    // "式が必要なところに `;` がある" のような文。expected は "式" や "`)`" のような説明。
    [[nodiscard]] std::string expected_message(std::string_view expected) const {
        return i18n::format("{}が必要なところに{}がある", describe_subject(expected),
                            describe_object(lexer::token_kind_description(peek().kind)));
    }

    void report_expected_token(TokenKind expected) {
        if (can_report()) {
            report(Diagnostic::error(Code::ExpectedToken,
                                     expected_message(lexer::token_kind_description(expected)))
                       .primary(peek().span));
        }
    }

    void report_unsupported_keyword() {
        report(Diagnostic::error(Code::UnsupportedSyntax,
                                 i18n::format("`{}` にはまだ対応していない",
                                              lexer::token_kind_spelling(peek().kind)))
                   .primary(peek().span));
    }

    bool expect(TokenKind kind) {
        if (eat(kind)) {
            return true;
        }
        report_expected_token(kind);
        return false;
    }

    // 文の終わりの `;`。なければ、直前のトークンの直後を指して報告する。
    //
    // 戻り値は、呼び出し側がそのまま次を読み進めてよいか。次のトークンが改行の後にあるときは
    // 行末の `;` を書き忘れただけとみなし、報告したうえで true を返す（次の行の文を
    // 読み飛ばさないように）。
    bool expect_semicolon() {
        if (eat(TokenKind::Semicolon)) {
            return true;
        }
        if (can_report()) {
            auto d = Diagnostic::error(Code::ExpectedToken, expected_message("`;`"))
                         .primary(after_prev(), i18n::tr("ここに `;` が必要"));
            if (!at(TokenKind::Eof)) {
                d.secondary(peek().span);
            }
            report(std::move(d));
        }
        return starts_new_line();
    }

    // 今のトークンが、直前のトークンより後の行にあるか。
    [[nodiscard]] bool starts_new_line() const {
        if (pos_ == 0 || at(TokenKind::Eof)) {
            return false;
        }
        return file_.line_column(peek().span.begin).line > file_.line_column(prev_end()).line;
    }

    // open に対応する閉じ括弧 close（`)` か `}`）。なければ報告し、`)` なら対応する `)` まで
    // 読み飛ばす（stop_at_semicolon なら `;` の手前でもやめる）。
    void expect_closing(TokenKind close, Span open, bool stop_at_semicolon = true) {
        if (eat(close)) {
            return;
        }
        if (can_report()) {
            const std::string_view open_spelling = text_of(open);
            report(
                Diagnostic::error(Code::ExpectedToken,
                                  expected_message(lexer::token_kind_description(close)))
                    .primary(peek().span)
                    .secondary(open, i18n::format("この `{}` に対応する `{}` がない", open_spelling,
                                                  lexer::token_kind_spelling(close))));
        }
        if (close == TokenKind::RParen) {
            skip_to_closing_paren(stop_at_semicolon);
        }
    }

    [[nodiscard]] std::string_view text_of(Span s) const {
        return file_.text().substr(s.begin, s.size());
    }

    // -----------------------------------------------------------------------
    // エラーからの回復（読み飛ばし）
    // -----------------------------------------------------------------------

    // 文の区切りまで読み飛ばす。`;` は読んでやめる。`}`、次の文の始まり（`if` などの予約語、
    // 変数の宣言らしい `型 名前`）、ファイルの終わりは読まずにやめる。
    // 途中の `{ ... }` は中身ごと読み飛ばす。
    void skip_to_stmt_boundary() {
        std::size_t depth = 0;
        while (!at(TokenKind::Eof)) {
            if (depth == 0) {
                switch (peek().kind) {
                    case TokenKind::RBrace:
                    case TokenKind::KwIf:
                    case TokenKind::KwWhile:
                    case TokenKind::KwFor:
                    case TokenKind::KwDefer:
                    case TokenKind::KwReturn:
                    case TokenKind::KwBreak:
                    case TokenKind::KwContinue:
                        return;
                    case TokenKind::Semicolon:
                        advance();
                        return;
                    default:
                        if (looks_like_var_decl()) {
                            return;
                        }
                        break;
                }
            }
            if (at(TokenKind::LBrace)) {
                ++depth;
            } else if (at(TokenKind::RBrace)) {
                --depth;
            }
            advance();
        }
    }

    // 対応する `)` まで読み飛ばし、`)` を読む。途中の `(` `)` の組は数える。
    // `{`、`}`、ファイルの終わり（stop_at_semicolon なら `;` も）に来たら、読まずにやめる。
    void skip_to_closing_paren(bool stop_at_semicolon) {
        std::size_t depth = 0;
        while (true) {
            switch (peek().kind) {
                case TokenKind::Eof:
                case TokenKind::LBrace:
                case TokenKind::RBrace:
                    return;
                case TokenKind::Semicolon:
                    if (stop_at_semicolon) {
                        return;
                    }
                    break;
                case TokenKind::LParen:
                    ++depth;
                    break;
                case TokenKind::RParen:
                    if (depth == 0) {
                        advance();
                        return;
                    }
                    --depth;
                    break;
                default:
                    break;
            }
            advance();
        }
    }

    // 次の関数宣言や型宣言の始まりまで読み飛ばす。
    void skip_to_decl_boundary() {
        std::size_t depth = 0;
        while (!at(TokenKind::Eof)) {
            if (depth == 0 &&
                (looks_like_function_start() || at(TokenKind::KwStruct) || at(TokenKind::KwClass) ||
                 at(TokenKind::KwInterface) || at(TokenKind::KwEnum) || at(TokenKind::KwUnique) ||
                 at(TokenKind::KwPublic) || at(TokenKind::KwImport))) {
                return;
            }
            if (at(TokenKind::LBrace)) {
                ++depth;
            } else if (at(TokenKind::RBrace) && depth > 0) {
                --depth;
            }
            advance();
        }
    }

    // 引数 1 つ分の区切り（`,` `)`）まで読み飛ばす。区切りは読まない。
    void skip_to_param_boundary() {
        while (true) {
            switch (peek().kind) {
                case TokenKind::Comma:
                case TokenKind::RParen:
                case TokenKind::LBrace:
                case TokenKind::RBrace:
                case TokenKind::Semicolon:
                case TokenKind::Eof:
                    return;
                default:
                    advance();
                    break;
            }
        }
    }

    // -----------------------------------------------------------------------
    // 宣言
    // -----------------------------------------------------------------------

    // `fn 名前(引数) -> 型` と `型 名前(引数)` を同じ関数宣言に変換する。
    // `unsafe` を読んだ後なら begin はその位置で、is_unsafe は true。
    ast::FunctionDecl* parse_function(std::optional<std::uint32_t> begin = std::nullopt,
                                      bool is_unsafe = false) {
        const std::uint32_t start = begin.value_or(peek().span.begin);
        ast::TypeExpr* return_type = nullptr;
        if (starts_fn_declaration()) {
            advance(); // `fn`。戻り値の型は引数の後ろで読む。
        } else {
            return_type = parse_type();
        }
        const ast::Identifier name = identifier(advance());
        const std::span<ast::TypeParam> type_params = parse_type_params();
        ast::FunctionModifiers modifiers;
        modifiers.is_unsafe = is_unsafe;
        return parse_function_rest(start, return_type, name, modifiers, type_params);
    }

    // 型引数の宣言 `<T, U: Comparable + Drawable>`。`<` がなければ空。
    std::span<ast::TypeParam> parse_type_params() {
        if (!at(TokenKind::Less)) {
            return {};
        }
        const Span open = advance().span;
        std::vector<ast::TypeParam> params;
        do {
            if (!at(TokenKind::Identifier)) {
                if (can_report()) {
                    report(Diagnostic::error(Code::ExpectedToken,
                                             expected_message(i18n::tr("型引数の名前")))
                               .primary(peek().span));
                }
                break;
            }
            const ast::Identifier name = identifier(advance());
            std::vector<ast::Identifier> constraints;
            if (eat(TokenKind::Colon)) {
                do {
                    if (!at(TokenKind::Identifier)) {
                        if (can_report()) {
                            report(Diagnostic::error(
                                       Code::ExpectedToken,
                                       expected_message(i18n::tr("制約の interface の名前")))
                                       .primary(peek().span));
                        }
                        break;
                    }
                    constraints.push_back(identifier(advance()));
                } while (eat(TokenKind::Plus));
            }
            params.push_back({.name = name, .constraints = arena_.copy(constraints)});
        } while (eat(TokenKind::Comma));
        if (!eat(TokenKind::Greater) && can_report()) {
            report(Diagnostic::error(Code::ExpectedToken, expected_message("`>`"))
                       .primary(peek().span)
                       .secondary(open, i18n::tr("この `<` を閉じる")));
        }
        return arena_.copy(params);
    }

    // `fn` 宣言の値引数 `名前: 型`。参照や従来の型前置引数は parse_param に任せる。
    ast::Param parse_fn_param() {
        if (!at(TokenKind::Identifier) || !peek(1).is(TokenKind::Colon)) {
            return parse_param();
        }
        const ast::Identifier name = identifier(advance());
        const std::uint32_t begin = name.span.begin;
        advance(); // `:`
        ast::TypeExpr* type = parse_type();
        ast::Expr* default_value = nullptr;
        if (ast::isa<ast::ErrorTypeExpr>(*type)) {
            skip_to_param_boundary();
        } else if (eat(TokenKind::Equal)) {
            default_value = parse_expr();
        }
        return {
            .type = type,
            .name = name,
            .default_value = default_value,
            .is_ref = false,
            .is_const_ref = false,
            .is_escaping = false,
            .span = span_from(begin),
        };
    }

    // 関数の名前の後ろ（`(` から本体の終わりまで）。今のトークンは `(`。
    // `fn` 宣言では return_type が nullptr で、引数の後ろに戻り値の型を書く。
    ast::FunctionDecl* parse_function_rest(std::uint32_t begin, ast::TypeExpr* return_type,
                                           ast::Identifier name, ast::FunctionModifiers modifiers,
                                           std::span<ast::TypeParam> type_params = {}) {
        const bool fn_declaration = return_type == nullptr;
        const Span open = peek().span;
        advance(); // `(`（呼び出し側で確認済み）

        std::vector<ast::Param> params;
        if (!at(TokenKind::RParen)) {
            do {
                params.push_back(fn_declaration ? parse_fn_param() : parse_param());
            } while (eat(TokenKind::Comma) && !(fn_declaration && at(TokenKind::RParen)));
        }
        expect_closing(TokenKind::RParen, open);
        if (fn_declaration) {
            return_type = eat(TokenKind::Arrow) ? parse_type() : void_type_at(after_prev());
        }
        if (eat(TokenKind::KwConst)) {
            modifiers.is_const = true;
        }
        if (at(TokenKind::Identifier) && text(peek()) == "noalloc") {
            modifiers.noalloc = true;
            advance();
        }

        ast::BlockStmt* body = nullptr;
        if (at(TokenKind::LBrace)) {
            body = parse_block();
        } else if (at(TokenKind::FatArrow)) {
            body = parse_expression_body(return_type);
        } else if ((in_interface_ || in_extern_) && eat(TokenKind::Semicolon)) {
            // interface のメソッドの宣言、C++ の関数の宣言（本体なし）
        } else {
            if (can_report()) {
                report(Diagnostic::error(Code::ExpectedToken, expected_message("`{`"))
                           .primary(peek().span, i18n::tr("ここに関数の本体 `{ ... }` が必要")));
            }
            // 本体は空とみなし、次の宣言まで読み飛ばす
            body = arena_.make<ast::BlockStmt>(after_prev(), std::span<ast::Stmt*>{});
            if (in_struct_) {
                skip_to_member_boundary();
            } else {
                skip_to_decl_boundary();
            }
        }
        return arena_.make<ast::FunctionDecl>(span_from(begin), return_type, name,
                                              arena_.copy(params), body, modifiers, type_params);
    }

    // 型引数を閉じる `>` を読む。`List<List<int>>` の `>>` は 2 回に分けて読む。
    bool eat_closing_angle() {
        if (eat(TokenKind::Greater)) {
            return true;
        }
        if (at(TokenKind::GreaterGreater)) {
            if (half_shift_consumed_) {
                half_shift_consumed_ = false;
                advance();
            } else {
                half_shift_consumed_ = true;
            }
            return true;
        }
        return false;
    }

    // `=> 式;` の本体。`{ return 式; }`（戻り値の型が void なら `{ 式; }`）として表す。
    ast::BlockStmt* parse_expression_body(const ast::TypeExpr* return_type) {
        const std::uint32_t begin = advance().span.begin; // `=>`
        const std::uint32_t expr_begin = peek().span.begin;
        ast::Expr* e = parse_expr();
        expect_semicolon();
        const auto* named = ast::dyn_cast<ast::NamedTypeExpr>(return_type);
        const bool is_void = named != nullptr && named->name().name == "void";
        ast::Stmt* stmt = nullptr;
        if (is_void) {
            stmt = arena_.make<ast::ExprStmt>(span_from(expr_begin), e);
        } else {
            stmt = arena_.make<ast::ReturnStmt>(span_from(expr_begin), e);
        }
        const std::vector<ast::Stmt*> stmts{stmt};
        return arena_.make<ast::BlockStmt>(span_from(begin), arena_.copy(stmts));
    }

    // `struct 名前 { メンバ... }` / `class 名前 { メンバ... }`。最後の `;` は省略できる。
    ast::Decl* parse_struct() {
        ast::RecordKind kind = ast::RecordKind::Struct;
        std::string_view keyword = "struct";
        // `shared class`（`shared` を付けられるのは class だけ。呼び出し側で確かめてある）
        std::optional<std::uint32_t> shared_begin;
        if (at(TokenKind::KwShared)) {
            shared_begin = advance().span.begin;
        }
        const bool is_shared = shared_begin.has_value();
        // `unique struct`（`unique` を付けられるのは struct だけ）
        bool is_unique = false;
        std::optional<std::uint32_t> unique_begin;
        if (at(TokenKind::KwUnique)) {
            unique_begin = advance().span.begin;
            is_unique = at(TokenKind::KwStruct);
            if (!is_unique && can_report()) {
                report(Diagnostic::error(Code::ExpectedToken,
                                         i18n::tr("`unique` を付けられるのは struct だけ"))
                           .primary(peek().span)
                           .help(i18n::tr("`unique struct 名前 { ... }` と書く")));
            }
            if (!at(TokenKind::KwStruct) && !at(TokenKind::KwClass) &&
                !at(TokenKind::KwInterface)) {
                skip_to_decl_boundary();
                return arena_.make<ast::StructDecl>(
                    span_from(*unique_begin), ast::Identifier{.name = {}, .span = after_prev()},
                    std::span<ast::FieldDecl>{}, std::span<ast::FunctionDecl*>{});
            }
        }
        if (at(TokenKind::KwClass)) {
            kind = ast::RecordKind::Class;
            keyword = "class";
        } else if (at(TokenKind::KwInterface)) {
            kind = ast::RecordKind::Interface;
            keyword = "interface";
        }
        const std::uint32_t keyword_begin = advance().span.begin; // `struct` / `class`
        const std::uint32_t begin = shared_begin.value_or(unique_begin.value_or(keyword_begin));
        ast::Identifier name{.name = {}, .span = after_prev()};
        if (at(TokenKind::Identifier)) {
            name = identifier(advance());
        } else if (can_report()) {
            report(Diagnostic::error(Code::ExpectedToken,
                                     expected_message(i18n::format("{} の名前", keyword)))
                       .primary(peek().span));
        }
        const std::span<ast::TypeParam> type_params = parse_type_params();

        std::vector<ast::Identifier> bases;
        if (eat(TokenKind::Colon)) {
            do {
                if (!at(TokenKind::Identifier)) {
                    if (can_report()) {
                        report(Diagnostic::error(Code::ExpectedToken,
                                                 expected_message(i18n::tr("基底の型の名前")))
                                   .primary(peek().span));
                    }
                    break;
                }
                bases.push_back(identifier(advance()));
            } while (eat(TokenKind::Comma));
        }

        std::vector<ast::FieldDecl> fields;
        std::vector<ast::FunctionDecl*> methods;
        const Span open = peek().span;
        if (!eat(TokenKind::LBrace)) {
            if (can_report()) {
                report(Diagnostic::error(Code::ExpectedToken, expected_message("`{`"))
                           .primary(peek().span,
                                    i18n::format("ここに {} の本体 `{{ ... }}` が必要", keyword)));
            }
            skip_to_decl_boundary();
            return arena_.make<ast::StructDecl>(span_from(begin), name, arena_.copy(fields),
                                                arena_.copy(methods), kind, arena_.copy(bases),
                                                type_params, is_unique, is_shared);
        }

        in_struct_ = true;
        in_interface_ = kind == ast::RecordKind::Interface;
        record_name_ = name.name;
        while (!at(TokenKind::RBrace) && !at(TokenKind::Eof)) {
            const std::size_t start = pos_;
            parse_member(fields, methods);
            if (pos_ == start) {
                advance(); // 必ず先に進む
            }
        }
        in_struct_ = false;
        in_interface_ = false;
        record_name_ = {};
        expect_closing(TokenKind::RBrace, open);
        eat(TokenKind::Semicolon);
        return arena_.make<ast::StructDecl>(span_from(begin), name, arena_.copy(fields),
                                            arena_.copy(methods), kind, arena_.copy(bases),
                                            type_params, is_unique, is_shared);
    }

    // `enum 名前 { ケース, ... }`。ケースは `名前` か `名前(型 [名前], ...)`。最後の `,` と、
    // 閉じ括弧の後ろの `;` は書いても書かなくてもよい。
    ast::Decl* parse_enum() {
        const std::uint32_t begin = advance().span.begin; // `enum`
        ast::Identifier name{.name = {}, .span = after_prev()};
        if (at(TokenKind::Identifier)) {
            name = identifier(advance());
        } else if (can_report()) {
            report(Diagnostic::error(Code::ExpectedToken, expected_message(i18n::tr("enum の名前")))
                       .primary(peek().span));
        }
        std::vector<ast::EnumCaseDecl> cases;
        const Span open = peek().span;
        if (!eat(TokenKind::LBrace)) {
            if (can_report()) {
                report(Diagnostic::error(Code::ExpectedToken, expected_message("`{`"))
                           .primary(peek().span, i18n::tr("ここに enum の本体 `{ ... }` が必要")));
            }
            skip_to_decl_boundary();
            return arena_.make<ast::EnumDecl>(span_from(begin), name, arena_.copy(cases));
        }
        while (!at(TokenKind::RBrace) && !at(TokenKind::Eof)) {
            if (!at(TokenKind::Identifier)) {
                if (can_report()) {
                    report(Diagnostic::error(Code::ExpectedToken,
                                             expected_message(i18n::tr("ケースの名前")))
                               .primary(peek().span)
                               .note(i18n::tr(
                                   "enum の本体にはケース（`Red` や `Circle(float r)`）だけを"
                                   "書ける")));
                }
                skip_to_enum_case_boundary();
                if (eat(TokenKind::Comma)) {
                    continue;
                }
                break;
            }
            const ast::Identifier case_name = identifier(advance());
            std::vector<ast::EnumFieldDecl> fields;
            if (at(TokenKind::LParen)) {
                const Span paren = advance().span;
                if (!at(TokenKind::RParen)) {
                    do {
                        ast::TypeExpr* type = parse_type();
                        ast::Identifier field_name{.name = {}, .span = after_prev()};
                        if (at(TokenKind::Identifier)) {
                            field_name = identifier(advance());
                        }
                        fields.push_back({.type = type, .name = field_name});
                        if (!at(TokenKind::Comma) && !at(TokenKind::RParen)) {
                            if (can_report()) {
                                report(Diagnostic::error(Code::ExpectedToken,
                                                         expected_message(i18n::tr("`,` か `)`")))
                                           .primary(peek().span));
                            }
                            skip_to_param_boundary();
                        }
                    } while (eat(TokenKind::Comma));
                }
                expect_closing(TokenKind::RParen, paren);
            }
            cases.push_back({
                .name = case_name,
                .fields = arena_.copy(fields),
                .span = span_from(case_name.span.begin),
            });
            if (!eat(TokenKind::Comma)) {
                break;
            }
        }
        expect_closing(TokenKind::RBrace, open);
        eat(TokenKind::Semicolon);
        return arena_.make<ast::EnumDecl>(span_from(begin), name, arena_.copy(cases));
    }

    // enum のケース 1 つ分の区切り（`,` `}`）まで読み飛ばす。区切りは読まない。
    void skip_to_enum_case_boundary() {
        std::size_t depth = 0;
        while (!at(TokenKind::Eof)) {
            if (depth == 0 && (at(TokenKind::Comma) || at(TokenKind::RBrace))) {
                return;
            }
            if (at(TokenKind::LParen) || at(TokenKind::LBrace)) {
                ++depth;
            } else if ((at(TokenKind::RParen) || at(TokenKind::RBrace)) && depth > 0) {
                --depth;
            }
            advance();
        }
    }

    // メンバの先頭のアクセス修飾子。なければ Default。
    ast::Access parse_access() {
        if (eat(TokenKind::KwPublic)) {
            return ast::Access::Public;
        }
        if (eat(TokenKind::KwPrivate)) {
            return ast::Access::Private;
        }
        if (eat(TokenKind::KwProtected)) {
            return ast::Access::Protected;
        }
        return ast::Access::Default;
    }

    // コンストラクタ・デストラクタの戻り値の型として置く `void`。
    ast::TypeExpr* void_type_at(Span at) {
        return arena_.make<ast::NamedTypeExpr>(ast::Identifier{.name = "void", .span = at});
    }

    // struct / class のメンバを 1 つ読む。どれも先頭にアクセス修飾子を書ける。
    //   フィールド      `[static] 型 名前 [= 式];`
    //   メソッド        `[static] 型 名前(引数...) [const] { ... }`
    //   演算子          `型 operator+(引数...) [const] { ... }`
    //   コンストラクタ  `名前(引数...) { ... }`（名前は struct / class の名前）
    //   デストラクタ    `~名前() { ... }`
    // struct にコンストラクタ・デストラクタを書いたときのエラーは意味解析で報告する。
    void parse_member(std::vector<ast::FieldDecl>& fields,
                      std::vector<ast::FunctionDecl*>& methods) {
        const std::uint32_t begin = peek().span.begin;
        const ast::Access access = parse_access();
        if (at(TokenKind::KwVirtual) && peek(1).is(TokenKind::Tilde)) {
            advance(); // デストラクタはいつも virtual なので、`virtual ~T()` の virtual
                       // は読み飛ばす
        }
        if (at(TokenKind::Tilde) && peek(1).is(TokenKind::Identifier) &&
            peek(2).is(TokenKind::LParen)) {
            const Token& tilde = advance();
            const Token& id = advance();
            const ast::Identifier name{
                .name = text(id),
                .span = span(tilde.span.begin, id.span.end),
            };
            if (name.name != record_name_ && can_report()) {
                report(
                    Diagnostic::error(
                        Code::ExpectedToken,
                        i18n::format("デストラクタの名前は `~{}` でなければならない", record_name_))
                        .primary(name.span));
            }
            methods.push_back(parse_function_rest(begin, void_type_at(name.span), name,
                                                  {
                                                      .kind = ast::FunctionKind::Destructor,
                                                      .access = access,
                                                      .is_static = false,
                                                      .is_const = false,
                                                      .is_virtual = false,
                                                      .is_override = false,
                                                      .op = std::nullopt,
                                                  }));
            return;
        }
        if (at(TokenKind::Identifier) && !record_name_.empty() && text(peek()) == record_name_ &&
            peek(1).is(TokenKind::LParen)) {
            const ast::Identifier name = identifier(advance());
            methods.push_back(parse_function_rest(begin, void_type_at(name.span), name,
                                                  {
                                                      .kind = ast::FunctionKind::Constructor,
                                                      .access = access,
                                                      .is_static = false,
                                                      .is_const = false,
                                                      .is_virtual = false,
                                                      .is_override = false,
                                                      .op = std::nullopt,
                                                  }));
            return;
        }
        const bool is_virtual = eat(TokenKind::KwVirtual);
        const bool is_override = !is_virtual && eat(TokenKind::KwOverride);
        const bool is_static = eat(TokenKind::KwStatic);
        const Token& const_token = peek();
        const bool is_const_field = !is_static && eat(TokenKind::KwConst);
        const bool is_unsafe = eat(TokenKind::KwUnsafe);
        const Token& weak = peek();
        const bool is_weak = eat(TokenKind::KwWeak);
        ast::TypeExpr* type = parse_type();
        if (ast::isa<ast::ErrorTypeExpr>(*type)) {
            skip_to_member_boundary();
            return;
        }

        if (at(TokenKind::Identifier) && text(peek()) == "operator") {
            if (const std::optional<ast::OverloadableOp> op = overloadable_op(peek(1).kind);
                op && peek(2).is(TokenKind::LParen)) {
                const Token& kw = advance();
                const Token& op_token = advance();
                const ast::Identifier name{
                    .name = text_of(span(kw.span.begin, op_token.span.end)),
                    .span = span(kw.span.begin, op_token.span.end),
                };
                methods.push_back(parse_function_rest(begin, type, name,
                                                      {
                                                          .access = access,
                                                          .is_static = is_static,
                                                          .is_const = false,
                                                          .is_virtual = is_virtual,
                                                          .is_override = is_override,
                                                          .op = op,
                                                          .is_unsafe = is_unsafe,
                                                      }));
                return;
            }
        }
        if (!at(TokenKind::Identifier)) {
            if (can_report()) {
                report(Diagnostic::error(Code::ExpectedToken,
                                         expected_message(i18n::tr("フィールドかメソッドの名前")))
                           .primary(peek().span));
            }
            skip_to_member_boundary();
            return;
        }
        const ast::Identifier name = identifier(advance());
        if (at(TokenKind::LParen) && is_const_field && can_report()) {
            report(
                Diagnostic::error(Code::UnsupportedSyntax,
                                  i18n::tr("メソッドの前に `const` は付けられない"))
                    .primary(const_token.span)
                    .help(i18n::tr("自身を書き換えないメソッドは、引数の後ろに `const` を書く")));
        }
        if (at(TokenKind::LParen) && is_weak && can_report()) {
            report(Diagnostic::error(Code::UnsupportedSyntax,
                                     i18n::tr("`weak` はフィールドにだけ付けられる"))
                       .primary(weak.span));
        }
        const std::optional<std::size_t> type_params_length = type_params_length_at(0);
        if (at(TokenKind::LParen) ||
            (type_params_length && peek(*type_params_length).is(TokenKind::LParen))) {
            const std::span<ast::TypeParam> type_params = parse_type_params();
            methods.push_back(parse_function_rest(begin, type, name,
                                                  {
                                                      .access = access,
                                                      .is_static = is_static,
                                                      .is_const = false,
                                                      .is_virtual = is_virtual,
                                                      .is_override = is_override,
                                                      .op = std::nullopt,
                                                      .is_unsafe = is_unsafe,
                                                  },
                                                  type_params));
            return;
        }
        ast::Expr* default_value = nullptr;
        if (eat(TokenKind::Equal)) {
            default_value = parse_expr();
        }
        if (!expect_semicolon()) {
            skip_to_member_boundary();
        }
        fields.push_back({
            .access = access,
            .is_static = is_static,
            .is_weak = is_weak,
            .is_const = is_const_field,
            .type = type,
            .name = name,
            .default_value = default_value,
            .span = span_from(begin),
        });
    }

    // struct のメンバの区切りまで読み飛ばす。`;` は読んでやめ、`}` は読まずにやめる。
    // 途中の `{ ... }` は中身ごと読み飛ばす。
    void skip_to_member_boundary() {
        std::size_t depth = 0;
        while (!at(TokenKind::Eof)) {
            if (depth == 0) {
                if (at(TokenKind::RBrace)) {
                    return;
                }
                if (at(TokenKind::Semicolon)) {
                    advance();
                    return;
                }
            }
            if (at(TokenKind::LBrace)) {
                ++depth;
            } else if (at(TokenKind::RBrace)) {
                --depth;
                if (depth == 0) {
                    advance();
                    return;
                }
            }
            advance();
        }
    }

    // 関数の引数 `型 名前`。名前を読めなければ name.name は空にする（エラーは報告済み）。
    ast::Param parse_param() {
        const std::uint32_t begin = peek().span.begin;
        const bool is_const_ref = at(TokenKind::KwConst) && peek(1).kind == TokenKind::KwRef;
        if (is_const_ref) {
            advance();
            advance();
        }
        const bool is_ref = !is_const_ref && eat(TokenKind::KwRef);
        const bool is_escaping = !is_ref && !is_const_ref && eat(TokenKind::KwEscaping);
        ast::TypeExpr* type = parse_type();
        if (ast::isa<ast::ErrorTypeExpr>(*type)) {
            skip_to_param_boundary();
            return {
                .type = type,
                .name = {.name = {}, .span = after_prev()},
                .span = span_from(begin),
            };
        }
        if (at(TokenKind::Identifier)) {
            const ast::Identifier name = identifier(advance());
            ast::Expr* default_value = nullptr;
            if (eat(TokenKind::Equal)) {
                default_value = parse_expr();
            }
            return {
                .type = type,
                .name = name,
                .default_value = default_value,
                .is_ref = is_ref,
                .is_const_ref = is_const_ref,
                .is_escaping = is_escaping,
                .span = span_from(begin),
            };
        }
        if (can_report()) {
            report(Diagnostic::error(Code::ExpectedToken, expected_message(i18n::tr("引数の名前")))
                       .primary(peek().span)
                       .help(i18n::tr("引数は `int a` のように型と名前の順に書く")));
        }
        const Span missing = after_prev();
        skip_to_param_boundary();
        return {.type = type, .name = {.name = {}, .span = missing}, .span = span_from(begin)};
    }

    // -----------------------------------------------------------------------
    // 型
    // -----------------------------------------------------------------------

    ast::TypeExpr* parse_type() {
        if (at(TokenKind::KwAuto)) {
            return arena_.make<ast::AutoTypeExpr>(advance().span);
        }
        if (at(TokenKind::Star)) {
            // 生ポインタ `*T` / `*const T`（docs/spec.md §5.8）
            const std::uint32_t begin = advance().span.begin;
            const bool is_const = eat(TokenKind::KwConst);
            ast::TypeExpr* pointee = parse_type();
            if (ast::isa<ast::ErrorTypeExpr>(*pointee)) {
                return pointee;
            }
            return arena_.make<ast::PointerTypeExpr>(span_from(begin), pointee, is_const);
        }
        if (at(TokenKind::KwFn)) {
            return parse_function_type();
        }
        if (at(TokenKind::KwExtern) && peek(1).is(TokenKind::KwFn)) {
            // C の関数ポインタの型 `extern fn(...) -> R`
            const std::uint32_t begin = advance().span.begin; // `extern`
            return parse_function_type(begin);
        }
        if (at(TokenKind::Identifier) || at(TokenKind::LParen)) {
            const std::uint32_t begin = peek().span.begin;
            ast::TypeExpr* type = at(TokenKind::LParen) ? parse_tuple_type() : parse_base_type();
            // 固定長の配列 `T[N]`（`T[N][M]` は「T[N] の M 個の配列」）
            while (at(TokenKind::LBracket) && peek(1).is(TokenKind::IntegerLiteral) &&
                   peek(2).is(TokenKind::RBracket)) {
                advance(); // `[`
                const lexer::IntegerLiteralValue size =
                    lexer::decode_integer_literal(text(advance()));
                advance(); // `]`
                type = arena_.make<ast::ArrayTypeExpr>(span_from(begin), type, size.value);
            }
            if (at(TokenKind::Question)) {
                advance();
                return arena_.make<ast::OptionalTypeExpr>(span_from(begin), type);
            }
            if (at(TokenKind::QuestionQuestion) && can_report()) {
                report(Diagnostic::error(Code::ExpectedToken,
                                         i18n::tr("`T??` のように `?` を重ねて書けない"))
                           .primary(peek().span));
                advance();
            }
            return type;
        }
        if (at(TokenKind::Error)) {
            return arena_.make<ast::ErrorTypeExpr>(advance().span);
        }
        if (can_report()) {
            if (is_unsupported_keyword(peek().kind)) {
                report_unsupported_keyword();
            } else {
                report(Diagnostic::error(Code::ExpectedType, expected_message(i18n::tr("型")))
                           .primary(peek().span));
            }
        }
        return arena_.make<ast::ErrorTypeExpr>(after_prev());
    }

    // 関数型 `fn(int, string) -> bool`。今のトークンは `fn`。`-> 型` を省略すると戻り値は void。
    // 引数がなければ `fn()` か `fn(void)`。
    // extern_begin があれば C の関数ポインタの型 `extern fn(...)`（`extern` の位置）。
    ast::TypeExpr* parse_function_type(std::optional<std::uint32_t> extern_begin = std::nullopt) {
        const std::uint32_t fn_begin = advance().span.begin; // `fn`
        const std::uint32_t begin = extern_begin.value_or(fn_begin);
        const Span open = peek().span;
        if (!eat(TokenKind::LParen)) {
            report_expected_token(TokenKind::LParen);
            return arena_.make<ast::ErrorTypeExpr>(span_from(begin));
        }
        std::vector<ast::TypeExpr*> params;
        if (at(TokenKind::Identifier) && text(peek()) == "void" && peek(1).is(TokenKind::RParen)) {
            advance(); // `fn(void)`
        } else if (!at(TokenKind::RParen)) {
            do {
                params.push_back(parse_type());
            } while (eat(TokenKind::Comma));
        }
        expect_closing(TokenKind::RParen, open, false);
        ast::TypeExpr* return_type = nullptr;
        if (eat(TokenKind::Arrow)) {
            return_type = parse_type();
        }
        return arena_.make<ast::FunctionTypeExpr>(span_from(begin), arena_.copy(params),
                                                  return_type, extern_begin.has_value());
    }

    // タプル型 `(int, string)`。今のトークンは `(`。要素は 2 個以上。
    ast::TypeExpr* parse_tuple_type() {
        const Span open = advance().span; // `(`
        std::vector<ast::TypeExpr*> elements;
        do {
            if (at(TokenKind::RParen)) {
                break;
            }
            elements.push_back(parse_type());
        } while (eat(TokenKind::Comma));
        expect_closing(TokenKind::RParen, open, false);
        const Span whole = span_from(open.begin);
        if (elements.size() < 2) {
            report(Diagnostic::error(Code::ExpectedType, i18n::tr("タプル型の要素は 2 個以上書く"))
                       .primary(whole));
            return arena_.make<ast::ErrorTypeExpr>(whole);
        }
        return arena_.make<ast::TupleTypeExpr>(whole, arena_.copy(elements));
    }

    // `int` / `List<int>`（`?` の付かない型。名前のトークンにいるときだけ呼ぶ）。
    ast::TypeExpr* parse_base_type() {
        const ast::Identifier name = identifier(advance());
        if (!at(TokenKind::Less)) {
            return arena_.make<ast::NamedTypeExpr>(name);
        }
        const Span open = advance().span; // `<`
        std::vector<ast::TypeExpr*> args;
        do {
            args.push_back(parse_type());
        } while (eat(TokenKind::Comma));
        if (!eat_closing_angle() && can_report()) {
            report(Diagnostic::error(Code::ExpectedToken, expected_message("`>`"))
                       .primary(peek().span)
                       .secondary(open, i18n::tr("この `<` を閉じる")));
        }
        return arena_.make<ast::GenericTypeExpr>(span_from(name.span.begin), name,
                                                 arena_.copy(args));
    }

    // -----------------------------------------------------------------------
    // 文
    // -----------------------------------------------------------------------

    // 文を 1 つ読む。読めなかったときも nullptr は返さず、`(expr <error>)` の文を返す。
    ast::Stmt* parse_stmt() {
        switch (peek().kind) {
            case TokenKind::LBrace:
                return parse_block();
            case TokenKind::KwIf:
                return parse_if();
            case TokenKind::KwWhile:
                return parse_while();
            case TokenKind::KwFor:
                return parse_for();
            case TokenKind::KwReturn:
                return parse_return();
            case TokenKind::KwDefer: {
                const Token& kw = advance();
                ast::Stmt* body = parse_stmt();
                return arena_.make<ast::DeferStmt>(span_from(kw.span.begin), body);
            }
            case TokenKind::KwBreak:
            case TokenKind::KwContinue:
                return parse_jump();
            case TokenKind::KwUnsafe:
                if (peek(1).is(TokenKind::LBrace)) {
                    const std::uint32_t begin = advance().span.begin; // `unsafe`
                    ast::BlockStmt* body = parse_block();
                    return arena_.make<ast::UnsafeStmt>(span_from(begin), body);
                }
                break;
            case TokenKind::Semicolon:
                return parse_empty_stmt();
            case TokenKind::KwMatch: {
                // 文として書いた match は、`}` の後ろの `;` を省略できる
                const std::uint32_t begin = peek().span.begin;
                ast::Expr* e = parse_expr();
                const bool omitted = ast::isa<ast::MatchExpr>(*e) && !at(TokenKind::Semicolon);
                if (!omitted && !expect_semicolon()) {
                    skip_to_stmt_boundary();
                }
                return arena_.make<ast::ExprStmt>(span_from(begin), e);
            }
            default:
                break;
        }
        const std::uint32_t begin = peek().span.begin;
        ast::Stmt* s = looks_like_var_decl() ? parse_var_decl() : parse_expr_stmt();
        if (!expect_semicolon()) {
            skip_to_stmt_boundary();
        }
        return finish_simple_stmt(s, begin);
    }

    // `;` だけの文は書けない。C++ の `if (x);` のような書き間違いを防ぐため。
    ast::Stmt* parse_empty_stmt() {
        const Token& semi = peek();
        if (can_report()) {
            report(Diagnostic::error(Code::ExpectedExpression, expected_message(i18n::tr("文")))
                       .primary(semi.span)
                       .help(i18n::tr("空の文は書けない。何もしないなら `{}` と書く")));
        }
        advance();
        return arena_.make<ast::ExprStmt>(semi.span, arena_.make<ast::ErrorExpr>(semi.span));
    }

    // 変数の宣言（`;` の手前まで）。span は呼び出し側で finish_simple_stmt() が付け直す。
    ast::Stmt* parse_var_decl() {
        const std::uint32_t begin = peek().span.begin;
        const bool is_const = eat(TokenKind::KwConst);
        ast::TypeExpr* type = parse_type();
        ast::Identifier name{.name = {}, .span = after_prev()};
        if (at(TokenKind::Identifier)) {
            name = identifier(advance());
        } else if (!ast::isa<ast::ErrorTypeExpr>(*type) && can_report()) {
            report(Diagnostic::error(Code::ExpectedToken, expected_message(i18n::tr("変数の名前")))
                       .primary(peek().span));
        }
        ast::Expr* init = nullptr;
        if (eat(TokenKind::Equal)) {
            init = parse_expr();
        }
        return arena_.make<ast::VarDeclStmt>(span_from(begin), is_const, type, name, init);
    }

    // 式文（`;` の手前まで）。span は呼び出し側で finish_simple_stmt() が付け直す。
    ast::Stmt* parse_expr_stmt() {
        const std::uint32_t begin = peek().span.begin;
        ast::Expr* e = parse_expr();
        return arena_.make<ast::ExprStmt>(span_from(begin), e);
    }

    // 変数の宣言・式文の範囲を、後ろの `;` まで含むように作り直す。
    ast::Stmt* finish_simple_stmt(ast::Stmt* s, std::uint32_t begin) {
        const Span full = span_from(begin);
        if (const auto* v = ast::dyn_cast<ast::VarDeclStmt>(s)) {
            return arena_.make<ast::VarDeclStmt>(full, v->is_const(), v->type(), v->name(),
                                                 v->init());
        }
        return arena_.make<ast::ExprStmt>(full, ast::cast<ast::ExprStmt>(s)->expr());
    }

    ast::BlockStmt* parse_block() {
        const Span open = advance().span; // `{`
        std::vector<ast::Stmt*> stmts;
        while (!at(TokenKind::RBrace) && !at(TokenKind::Eof)) {
            // 関数の中に関数は書けないので、`}` を書き忘れて次の関数に入ったとみなす
            if (looks_like_function_start()) {
                break;
            }
            const std::size_t start = pos_;
            stmts.push_back(parse_stmt());
            if (pos_ == start) {
                advance(); // 必ず先に進む（同じところで止まり続けないように）
            }
        }
        expect_closing(TokenKind::RBrace, open);
        return arena_.make<ast::BlockStmt>(span_from(open.begin), arena_.copy(stmts));
    }

    // `if (cond) then [else else_branch]`
    ast::Stmt* parse_if() {
        const Token& kw = advance();
        if (peek().is(TokenKind::LParen) && looks_like_if_binding()) {
            return parse_if_binding(kw);
        }
        ast::Expr* cond = parse_condition(kw);
        ast::Stmt* then_branch = parse_stmt();
        ast::Stmt* else_branch = nullptr;
        if (eat(TokenKind::KwElse)) {
            else_branch = parse_stmt();
        }
        return arena_.make<ast::IfStmt>(span_from(kw.span.begin), cond, then_branch, else_branch);
    }

    // `(型 名前 =` の並び（`if (T x = opt)` の始まり。`(` の上で呼ぶ）。
    [[nodiscard]] bool looks_like_if_binding() const {
        const std::optional<std::size_t> n =
            peek(1).is(TokenKind::KwAuto) ? std::optional<std::size_t>{1} : type_length_at(1);
        return n && peek(1 + *n).is(TokenKind::Identifier) && peek(2 + *n).is(TokenKind::Equal);
    }

    // `if (型 名前 = 式) then [else else_branch]`（`if` は読んだ後）。
    ast::Stmt* parse_if_binding(const Token& kw) {
        const Span open = advance().span; // `(`
        const std::uint32_t begin = peek().span.begin;
        ast::TypeExpr* type = parse_type();
        const ast::Identifier name = identifier(advance());
        advance(); // `=`
        ast::Expr* value = parse_expr();
        auto* binding = arena_.make<ast::VarDeclStmt>(span_from(begin), false, type, name, nullptr);
        expect_closing(TokenKind::RParen, open);
        ast::Stmt* then_branch = parse_stmt();
        ast::Stmt* else_branch = nullptr;
        if (eat(TokenKind::KwElse)) {
            else_branch = parse_stmt();
        }
        return arena_.make<ast::IfStmt>(span_from(kw.span.begin), value, then_branch, else_branch,
                                        binding);
    }

    // `while (cond) body`
    ast::Stmt* parse_while() {
        const Token& kw = advance();
        ast::Expr* cond = parse_condition(kw);
        ast::Stmt* body = parse_stmt();
        return arena_.make<ast::WhileStmt>(span_from(kw.span.begin), cond, body);
    }

    // `if` / `while` の `(cond)`。`(` を書き忘れたときは 1 回だけ報告し、式を読み続ける
    // （Rust や Go の書き方 `if x > 0 { ... }` を想定）。
    ast::Expr* parse_condition(const Token& kw) {
        const Span open = peek().span;
        const bool has_paren = eat(TokenKind::LParen);
        if (!has_paren && can_report()) {
            report(Diagnostic::error(Code::ExpectedToken, expected_message("`(`"))
                       .primary(peek().span)
                       .help(i18n::format("`{}` の条件は `(` と `)` で囲む", text(kw))));
        }
        const bool saved = std::exchange(allow_struct_literal_, has_paren);
        ast::Expr* cond = parse_expr();
        allow_struct_literal_ = saved;
        if (has_paren) {
            expect_closing(TokenKind::RParen, open);
        }
        return cond;
    }

    // `for (init; cond; step) body`。init / cond / step はそれぞれ省略できる。
    ast::Stmt* parse_for() {
        const Token& kw = advance();
        const Span open = peek().span;
        const bool has_paren = eat(TokenKind::LParen);
        if (!has_paren && can_report()) {
            report(Diagnostic::error(Code::ExpectedToken, expected_message("`(`"))
                       .primary(peek().span)
                       .help(i18n::tr("`for` の後ろは `(初期化; 条件; 更新)` と書く")));
        }

        if (looks_like_for_in()) {
            return parse_for_in(kw, open, has_paren);
        }

        // 途中でエラーになったら ok を false にし、残りは `)` まで読み飛ばす
        bool ok = true;
        ast::Stmt* init = nullptr;
        if (!eat(TokenKind::Semicolon)) {
            const std::uint32_t begin = peek().span.begin;
            ast::Stmt* s = looks_like_var_decl() ? parse_var_decl() : parse_expr_stmt();
            ok = expect_semicolon();
            init = finish_simple_stmt(s, begin);
        }
        ast::Expr* cond = nullptr;
        if (ok && !at(TokenKind::Semicolon)) {
            cond = parse_expr();
        }
        if (ok) {
            ok = expect_semicolon();
        }
        ast::Expr* step = nullptr;
        if (ok && !at(TokenKind::RParen)) {
            step = parse_expr();
        }

        if (!ok) {
            skip_to_closing_paren(/*stop_at_semicolon=*/false);
        } else if (has_paren) {
            expect_closing(TokenKind::RParen, open, /*stop_at_semicolon=*/false);
        }

        ast::Stmt* body = parse_stmt();
        return arena_.make<ast::ForStmt>(span_from(kw.span.begin), init, cond, step, body);
    }

    // `型 名前 in` / `auto 名前 in` / `auto (名前, 名前) in` の並び（範囲 for の始まり）。
    [[nodiscard]] bool looks_like_for_in() const {
        if (at(TokenKind::KwAuto) && peek(1).is(TokenKind::LParen)) {
            return peek(2).is(TokenKind::Identifier) && peek(3).is(TokenKind::Comma) &&
                   peek(4).is(TokenKind::Identifier) && peek(5).is(TokenKind::RParen) &&
                   peek(6).is(TokenKind::KwIn);
        }
        std::optional<std::size_t> n =
            at(TokenKind::KwAuto) ? std::optional<std::size_t>{1} : type_length_at(0);
        return n && peek(*n).is(TokenKind::Identifier) && peek(*n + 1).is(TokenKind::KwIn);
    }

    // `for (型 名前 in 式) 文` / `for (型 名前 in 始まり..終わり) 文`（`for (` は読んだ後）。
    ast::Stmt* parse_for_in(const Token& kw, Span open, bool has_paren) {
        ast::TypeExpr* type = parse_type();
        std::optional<ast::Identifier> value_name;
        ast::Identifier name;
        if (eat(TokenKind::LParen)) {
            // `auto (k, v)`（並びは looks_like_for_in で確かめてある）
            name = identifier(advance());
            advance(); // `,`
            value_name = identifier(advance());
            advance(); // `)`
        } else {
            name = identifier(advance());
        }
        advance(); // `in`
        ast::Expr* iterable = parse_expr();
        ast::Expr* range_end = nullptr;
        if (eat(TokenKind::DotDot)) {
            range_end = parse_expr();
        }
        if (has_paren) {
            expect_closing(TokenKind::RParen, open, /*stop_at_semicolon=*/false);
        }
        ast::Stmt* body = parse_stmt();
        return arena_.make<ast::ForInStmt>(span_from(kw.span.begin), type, name, value_name,
                                           iterable, range_end, body);
    }

    // `return;` / `return value;`
    ast::Stmt* parse_return() {
        const Token& kw = advance();
        ast::Expr* value = nullptr;
        if (!at(TokenKind::Semicolon) && !at(TokenKind::RBrace)) {
            value = parse_expr();
        }
        if (!expect_semicolon()) {
            skip_to_stmt_boundary();
        }
        return arena_.make<ast::ReturnStmt>(span_from(kw.span.begin), value);
    }

    // `break;` / `continue;`
    ast::Stmt* parse_jump() {
        const Token& kw = advance();
        if (!expect_semicolon()) {
            skip_to_stmt_boundary();
        }
        const Span s = span_from(kw.span.begin);
        if (kw.is(TokenKind::KwBreak)) {
            return arena_.make<ast::BreakStmt>(s);
        }
        return arena_.make<ast::ContinueStmt>(s);
    }

    // -----------------------------------------------------------------------
    // 式（Pratt パーサ）
    // -----------------------------------------------------------------------

    // min_bp より強く結び付く演算子だけを読む。
    ast::Expr* parse_expr(int min_bp = 0) {
        ast::Expr* lhs = parse_prefix();
        while (true) {
            const Token& t = peek();

            // 後置の演算子はどの二項演算子よりも強いので、min_bp に関係なく読む
            if (t.is(TokenKind::LParen)) {
                lhs = parse_call(lhs);
                continue;
            }
            if (t.is(TokenKind::LBracket)) {
                const Span open = advance().span;
                const bool saved = std::exchange(allow_struct_literal_, true);
                ast::Expr* index = parse_expr();
                allow_struct_literal_ = saved;
                expect_closing(TokenKind::RBracket, open);
                lhs = arena_.make<ast::IndexExpr>(span_from(lhs->span().begin), lhs, index);
                continue;
            }
            if (t.is(TokenKind::Dot) || t.is(TokenKind::QuestionDot)) {
                const bool is_optional = t.is(TokenKind::QuestionDot);
                advance();
                ast::Identifier member{.name = {}, .span = after_prev()};
                if (at(TokenKind::Identifier)) {
                    member = identifier(advance());
                } else if (!is_optional &&
                           (at(TokenKind::IntegerLiteral) || at(TokenKind::FloatLiteral))) {
                    lhs = parse_tuple_member(lhs);
                    continue;
                } else if (can_report()) {
                    report(Diagnostic::error(Code::ExpectedToken,
                                             expected_message(i18n::tr("メンバの名前")))
                               .primary(peek().span));
                }
                lhs = arena_.make<ast::MemberExpr>(span_from(lhs->span().begin), lhs, member,
                                                   is_optional);
                continue;
            }
            if (t.is(TokenKind::Question)) {
                advance();
                lhs = arena_.make<ast::TryExpr>(span(lhs->span().begin, t.span.end), lhs);
                continue;
            }
            if (t.is(TokenKind::PlusPlus) || t.is(TokenKind::MinusMinus)) {
                advance();
                const auto op =
                    t.is(TokenKind::PlusPlus) ? ast::UnaryOp::PostInc : ast::UnaryOp::PostDec;
                lhs = arena_.make<ast::UnaryExpr>(span(lhs->span().begin, t.span.end), op, lhs);
                continue;
            }

            const std::optional<InfixOp> op = infix_op(t.kind);
            if (!op || op->left < min_bp) {
                break;
            }
            advance();
            ast::Expr* rhs = parse_expr(op->right);
            const Span s = span(lhs->span().begin, rhs->span().end);
            if (op->is_assign) {
                lhs = arena_.make<ast::AssignExpr>(s, op->assign, lhs, rhs);
            } else {
                lhs = arena_.make<ast::BinaryExpr>(s, op->binary, lhs, rhs);
            }
        }
        return lhs;
    }

    // タプルの要素 `t.0`（`.` は読んだ後で、今のトークンは数値リテラル）。`t.0.1` の `0.1` は
    // 字句解析で 1 つの浮動小数リテラルになるので、`.` で分けて 2 段のメンバにする。
    ast::Expr* parse_tuple_member(ast::Expr* object) {
        const Token& t = advance();
        const std::string_view spelling = text(t);
        std::uint32_t offset = 0;
        while (true) {
            const std::size_t dot = spelling.find('.', offset);
            const std::string_view part = spelling.substr(
                offset, dot == std::string_view::npos ? std::string_view::npos : dot - offset);
            const Span part_span =
                span(t.span.begin + offset,
                     t.span.begin + offset + static_cast<std::uint32_t>(part.size()));
            if (part.empty() ||
                !std::ranges::all_of(part, [](char c) { return c >= '0' && c <= '9'; }) ||
                (part.size() > 1 && part.front() == '0')) {
                if (can_report()) {
                    report(
                        Diagnostic::error(Code::ExpectedToken,
                                          i18n::tr("タプルの要素は `.0` `.1` のように番号で書く"))
                            .primary(part_span));
                }
                object =
                    arena_.make<ast::MemberExpr>(span(object->span().begin, part_span.end), object,
                                                 ast::Identifier{.name = {}, .span = part_span});
            } else {
                object =
                    arena_.make<ast::MemberExpr>(span(object->span().begin, part_span.end), object,
                                                 ast::Identifier{.name = part, .span = part_span});
            }
            if (dot == std::string_view::npos) {
                return object;
            }
            offset = static_cast<std::uint32_t>(dot) + 1;
        }
    }

    ast::Expr* parse_prefix() {
        const Token& t = peek();
        // Desugar to the existing scope and handle methods so capture and result
        // checks stay identical for both spellings. Keep ordinary calls named
        // async(...) and await(...) available to existing programs.
        if (scoped_async()) {
            advance();
            auto* scope = arena_.make<ast::NameExpr>(identifier(advance()));
            auto* member = arena_.make<ast::MemberExpr>(span_from(t.span.begin), scope, identifier(t));
            const auto begin = peek().span.begin;
            auto* body = parse_block();
            auto* fn = arena_.make<ast::LambdaExpr>(span_from(begin), std::span<ast::LambdaCapture>{},
                                                    std::span<ast::LambdaParam>{}, nullptr, body);
            return arena_.make<ast::CallExpr>(span_from(t.span.begin), member,
                                              arena_.copy(std::vector<ast::Expr*>{fn}));
        }
        if (prefix_await()) {
            advance();
            auto* task = parse_expr(kPrefixBindingPower);
            const auto full = span_from(t.span.begin);
            auto* member = arena_.make<ast::MemberExpr>(full, task, identifier(t));
            return arena_.make<ast::CallExpr>(full, member, std::span<ast::Expr*>{});
        }
        if (const std::optional<ast::UnaryOp> op = prefix_op(t.kind)) {
            advance();
            ast::Expr* operand = parse_expr(kPrefixBindingPower);
            return arena_.make<ast::UnaryExpr>(span(t.span.begin, operand->span().end), *op,
                                               operand);
        }
        switch (t.kind) {
            case TokenKind::IntegerLiteral: {
                advance();
                const lexer::IntegerLiteralValue v = lexer::decode_integer_literal(text(t));
                return arena_.make<ast::IntegerLiteralExpr>(t.span, v.value, v.suffix);
            }
            case TokenKind::FloatLiteral: {
                advance();
                const lexer::FloatLiteralValue v = lexer::decode_float_literal(text(t));
                return arena_.make<ast::FloatLiteralExpr>(t.span, v.value, v.suffix);
            }
            case TokenKind::StringHead:
                return parse_interpolated_string();
            case TokenKind::LBracket: {
                if (const std::optional<std::size_t> n = captures_length_at(0);
                    n && looks_like_lambda(*n)) {
                    return parse_lambda_with_captures();
                }
                const Span open = advance().span;
                const bool saved = std::exchange(allow_struct_literal_, true);
                std::vector<ast::Expr*> elements;
                std::vector<ast::MapEntry> entries;
                while (!at(TokenKind::RBracket) && !at(TokenKind::Eof)) {
                    ast::Expr* element = parse_expr();
                    // 最初の要素の後ろに `:` があれば辞書リテラル
                    const bool is_map = elements.empty() && entries.empty() ? at(TokenKind::Colon)
                                                                            : !entries.empty();
                    if (is_map) {
                        if (expect(TokenKind::Colon)) {
                            entries.push_back({.key = element, .value = parse_expr()});
                        }
                    } else {
                        elements.push_back(element);
                    }
                    if (!eat(TokenKind::Comma)) {
                        break;
                    }
                }
                allow_struct_literal_ = saved;
                expect_closing(TokenKind::RBracket, open);
                if (!entries.empty()) {
                    return arena_.make<ast::MapLiteralExpr>(span_from(open.begin),
                                                            arena_.copy(entries));
                }
                return arena_.make<ast::ListLiteralExpr>(span_from(open.begin),
                                                         arena_.copy(elements));
            }
            case TokenKind::StringLiteral: {
                advance();
                const std::string value = decode_simple_string(text(t));
                return arena_.make<ast::StringLiteralExpr>(t.span, arena_.copy(value));
            }
            case TokenKind::CharLiteral:
                advance();
                return arena_.make<ast::CharLiteralExpr>(t.span,
                                                         lexer::decode_char_literal(text(t)));
            case TokenKind::KwNull:
                advance();
                return arena_.make<ast::NullLiteralExpr>(t.span);
            case TokenKind::KwTrue:
            case TokenKind::KwFalse:
                advance();
                return arena_.make<ast::BoolLiteralExpr>(t.span, t.is(TokenKind::KwTrue));
            case TokenKind::Identifier:
                if (allow_struct_literal_ && peek(1).is(TokenKind::LBrace)) {
                    return parse_struct_literal();
                }
                if (generic_name_length()) {
                    return parse_generic_name();
                }
                advance();
                return arena_.make<ast::NameExpr>(identifier(t));
            case TokenKind::KwThis:
                advance();
                return arena_.make<ast::ThisExpr>(t.span);
            case TokenKind::KwSuper:
                advance();
                return arena_.make<ast::SuperExpr>(t.span);
            case TokenKind::KwMatch:
                return parse_match();
            case TokenKind::LParen: {
                if (looks_like_lambda()) {
                    return parse_lambda(t.span.begin, {});
                }
                advance();
                const bool saved = std::exchange(allow_struct_literal_, true);
                ast::Expr* inner = parse_expr();
                if (at(TokenKind::Comma)) {
                    // `(a, b)` はタプルのリテラル
                    std::vector<ast::Expr*> elements{inner};
                    while (eat(TokenKind::Comma) && !at(TokenKind::RParen)) {
                        elements.push_back(parse_expr());
                    }
                    allow_struct_literal_ = saved;
                    expect_closing(TokenKind::RParen, t.span);
                    return arena_.make<ast::TupleLiteralExpr>(span_from(t.span.begin),
                                                              arena_.copy(elements));
                }
                allow_struct_literal_ = saved;
                expect_closing(TokenKind::RParen, t.span);
                return arena_.make<ast::ParenExpr>(span_from(t.span.begin), inner);
            }
            case TokenKind::Error:
                // 字句解析が報告済み。何かの式があったとみなす
                advance();
                return arena_.make<ast::ErrorExpr>(t.span);
            default:
                break;
        }
        if (can_report()) {
            if (is_unsupported_keyword(t.kind)) {
                report_unsupported_keyword();
            } else {
                report(Diagnostic::error(Code::ExpectedExpression, expected_message(i18n::tr("式")))
                           .primary(t.span));
            }
        }
        // 読まずに残す（`)` や `;` なら、呼び出し側がそれを読んで続けられる）
        return arena_.make<ast::ErrorExpr>(after_prev());
    }

    // ラムダ `(引数, ...) => 式` / `(引数, ...) { 文... }`（`=> { 文... }` とも書ける）。
    // 今のトークンは引数の `(`。
    // 引数は `int x` か、型を省略した `x`。captures は前に書いた `[ref x]`。
    ast::Expr* parse_lambda(std::uint32_t begin, std::span<ast::LambdaCapture> captures) {
        const Span open = advance().span; // `(`
        std::vector<ast::LambdaParam> params;
        if (!at(TokenKind::RParen)) {
            do {
                const std::uint32_t param_begin = peek().span.begin;
                ast::LambdaParam param;
                if (!(at(TokenKind::Identifier) &&
                      (peek(1).is(TokenKind::Comma) || peek(1).is(TokenKind::RParen)))) {
                    param.type = parse_type();
                }
                if (at(TokenKind::Identifier)) {
                    param.name = identifier(advance());
                } else {
                    if (can_report()) {
                        report(Diagnostic::error(Code::ExpectedToken,
                                                 expected_message(i18n::tr("引数の名前")))
                                   .primary(peek().span));
                    }
                    param.name = {.name = {}, .span = after_prev()};
                }
                param.span = span_from(param_begin);
                params.push_back(param);
            } while (eat(TokenKind::Comma));
        }
        expect_closing(TokenKind::RParen, open);
        ast::Expr* body_expr = nullptr;
        ast::BlockStmt* body_block = nullptr;
        // `=> { ... }` も（match の腕と同じく）ブロックの本体
        if (eat(TokenKind::FatArrow) && !at(TokenKind::LBrace)) {
            body_expr = parse_expr();
        } else {
            body_block = parse_block();
        }
        return arena_.make<ast::LambdaExpr>(span_from(begin), captures, arena_.copy(params),
                                            body_expr, body_block);
    }

    // キャプチャを書いたラムダ `[ref x, ref y](引数, ...) ...`。今のトークンは `[`。
    ast::Expr* parse_lambda_with_captures() {
        const std::uint32_t begin = advance().span.begin; // `[`
        std::vector<ast::LambdaCapture> captures;
        do {
            const std::uint32_t capture_begin = advance().span.begin; // `ref`
            const ast::Identifier name = identifier(advance());
            captures.push_back({.name = name, .span = span_from(capture_begin)});
        } while (eat(TokenKind::Comma));
        advance(); // `]`
        return parse_lambda(begin, arena_.copy(captures));
    }

    // `match (値) { パターン => 式, パターン => { ... } ... }`。今のトークンは `match`。
    // 式の腕の後ろには `,` が要る（最後の腕は省略できる）。ブロックの腕の後ろの `,` は省略できる。
    ast::Expr* parse_match() {
        const Token& kw = advance();
        ast::Expr* subject = nullptr;
        const Span paren = peek().span;
        if (eat(TokenKind::LParen)) {
            const bool saved = std::exchange(allow_struct_literal_, true);
            subject = parse_expr();
            allow_struct_literal_ = saved;
            expect_closing(TokenKind::RParen, paren);
        } else {
            report_expected_token(TokenKind::LParen);
            subject = arena_.make<ast::ErrorExpr>(after_prev());
        }
        std::vector<ast::MatchArm> arms;
        const Span open = peek().span;
        if (!eat(TokenKind::LBrace)) {
            if (can_report()) {
                report(Diagnostic::error(Code::ExpectedToken, expected_message("`{`"))
                           .primary(peek().span, i18n::tr("ここに match の腕 `{ ... }` が必要")));
            }
            return arena_.make<ast::MatchExpr>(span_from(kw.span.begin), subject,
                                               arena_.copy(arms));
        }
        const bool saved = std::exchange(allow_struct_literal_, true);
        while (!at(TokenKind::RBrace) && !at(TokenKind::Eof)) {
            const std::size_t start = pos_;
            const std::uint32_t arm_begin = peek().span.begin;
            ast::MatchArm arm;
            arm.pattern = parse_pattern();
            if (!expect(TokenKind::FatArrow)) {
                skip_to_arm_boundary();
                eat(TokenKind::Comma);
                if (pos_ == start) {
                    advance(); // 必ず先に進む
                }
                continue;
            }
            if (at(TokenKind::LBrace)) {
                arm.block = parse_block();
                arm.span = span_from(arm_begin);
                arms.push_back(arm);
                eat(TokenKind::Comma);
                continue;
            }
            arm.value = parse_expr();
            arm.span = span_from(arm_begin);
            arms.push_back(arm);
            if (!eat(TokenKind::Comma) && !at(TokenKind::RBrace)) {
                if (can_report()) {
                    report(Diagnostic::error(Code::ExpectedToken, expected_message("`,`"))
                               .primary(after_prev(), i18n::tr("腕の後ろに `,` が必要")));
                }
                skip_to_arm_boundary();
                eat(TokenKind::Comma);
            }
        }
        allow_struct_literal_ = saved;
        expect_closing(TokenKind::RBrace, open);
        return arena_.make<ast::MatchExpr>(span_from(kw.span.begin), subject, arena_.copy(arms));
    }

    // match の腕 1 つ分の区切り（`,` `}`）まで読み飛ばす。区切りは読まない。
    void skip_to_arm_boundary() {
        std::size_t depth = 0;
        while (!at(TokenKind::Eof)) {
            if (depth == 0 && (at(TokenKind::Comma) || at(TokenKind::RBrace))) {
                return;
            }
            if (at(TokenKind::LParen) || at(TokenKind::LBrace) || at(TokenKind::LBracket)) {
                ++depth;
            } else if ((at(TokenKind::RParen) || at(TokenKind::RBrace) ||
                        at(TokenKind::RBracket)) &&
                       depth > 0) {
                --depth;
            }
            advance();
        }
    }

    // パターン 1 つ。
    //   `_`                         何にでも当てはまる
    //   `x`                         値を取り出す（値を持たないケースの名前ならケース）
    //   `Circle(p, ...)`            ケース（`Shape.Circle(p, ...)` / `Color.Red` とも書ける）
    //   `1` `-1` `'a'` `"s"` `true` リテラル
    ast::Pattern* parse_pattern() {
        const Token& t = peek();
        switch (t.kind) {
            case TokenKind::Identifier: {
                const ast::Identifier first = identifier(advance());
                if (first.name == "_" && !at(TokenKind::LParen) && !at(TokenKind::Dot)) {
                    return arena_.make<ast::WildcardPattern>(first.span);
                }
                std::optional<ast::Identifier> enum_name;
                ast::Identifier name = first;
                if (eat(TokenKind::Dot)) {
                    if (!at(TokenKind::Identifier)) {
                        if (can_report()) {
                            report(Diagnostic::error(Code::ExpectedToken,
                                                     expected_message(i18n::tr("ケースの名前")))
                                       .primary(peek().span));
                        }
                        return arena_.make<ast::ErrorPattern>(span_from(first.span.begin));
                    }
                    enum_name = first;
                    name = identifier(advance());
                }
                if (at(TokenKind::LParen)) {
                    const Span open = advance().span;
                    std::vector<ast::Pattern*> args;
                    if (!at(TokenKind::RParen)) {
                        do {
                            args.push_back(parse_pattern());
                        } while (eat(TokenKind::Comma));
                    }
                    expect_closing(TokenKind::RParen, open);
                    return arena_.make<ast::CasePattern>(span_from(first.span.begin), enum_name,
                                                         name, arena_.copy(args), true);
                }
                if (enum_name) {
                    return arena_.make<ast::CasePattern>(span_from(first.span.begin), enum_name,
                                                         name, std::span<ast::Pattern*>{}, false);
                }
                return arena_.make<ast::NamePattern>(first);
            }
            case TokenKind::IntegerLiteral:
            case TokenKind::FloatLiteral:
            case TokenKind::CharLiteral:
            case TokenKind::StringLiteral:
            case TokenKind::KwTrue:
            case TokenKind::KwFalse:
            case TokenKind::KwNull: {
                ast::Expr* value = parse_prefix();
                return arena_.make<ast::LiteralPattern>(value->span(), value);
            }
            case TokenKind::Minus:
                if (peek(1).is(TokenKind::IntegerLiteral) || peek(1).is(TokenKind::FloatLiteral)) {
                    advance();
                    ast::Expr* literal = parse_prefix();
                    auto* value = arena_.make<ast::UnaryExpr>(span_from(t.span.begin),
                                                              ast::UnaryOp::Neg, literal);
                    return arena_.make<ast::LiteralPattern>(value->span(), value);
                }
                break;
            case TokenKind::StringHead:
                if (can_report()) {
                    report(Diagnostic::error(Code::ExpectedToken,
                                             i18n::tr("パターンの文字列には補間を書けない"))
                               .primary(t.span));
                }
                parse_interpolated_string();
                return arena_.make<ast::ErrorPattern>(span_from(t.span.begin));
            default:
                break;
        }
        if (can_report()) {
            report(Diagnostic::error(Code::ExpectedToken, expected_message(i18n::tr("パターン")))
                       .primary(t.span)
                       .note(i18n::tr(
                           "パターンは `_`、名前、ケース（`Circle(r)`）、リテラルのどれか")));
        }
        return arena_.make<ast::ErrorPattern>(after_prev());
    }

    // `型名 { 値, ... }` / `型名 { 名前: 値, ... }`。今のトークンは型名。最後の `,` は書いてよい。
    // `名前<型, ...>` に続く `(...)` / `{...}` / `.member`。generic_name_length() のときに呼ぶ。
    ast::Expr* parse_generic_name() {
        const std::uint32_t begin = peek().span.begin;
        const auto* generic = ast::cast<ast::GenericTypeExpr>(parse_base_type());
        const std::span<ast::TypeExpr* const> args = generic->args();
        if (at(TokenKind::LBrace)) {
            return parse_struct_literal_body(begin, generic->name(), args);
        }
        return arena_.make<ast::NameExpr>(generic->name(), args, span_from(begin));
    }

    ast::Expr* parse_struct_literal() {
        const ast::Identifier type_name = identifier(advance());
        return parse_struct_literal_body(type_name.span.begin, type_name, {});
    }

    // struct のリテラルの `{ 値, ... }`。今のトークンは `{`。
    ast::Expr* parse_struct_literal_body(std::uint32_t begin, ast::Identifier type_name,
                                         std::span<ast::TypeExpr* const> type_args) {
        const Span open = advance().span; // `{`
        const bool saved = std::exchange(allow_struct_literal_, true);
        std::vector<ast::FieldInit> inits;
        while (!at(TokenKind::RBrace) && !at(TokenKind::Eof)) {
            ast::Identifier name{.name = {}, .span = {}};
            if (at(TokenKind::Identifier) && peek(1).is(TokenKind::Colon)) {
                name = identifier(advance());
                advance(); // `:`
            }
            inits.push_back({.name = name, .value = parse_expr()});
            if (!eat(TokenKind::Comma)) {
                break;
            }
        }
        allow_struct_literal_ = saved;
        expect_closing(TokenKind::RBrace, open);
        return arena_.make<ast::StructLiteralExpr>(span_from(begin), type_name, arena_.copy(inits),
                                                   type_args);
    }

    // `callee(args...)`。今のトークンは `(`。
    ast::Expr* parse_call(ast::Expr* callee) {
        const Span open = advance().span;
        const bool saved = std::exchange(allow_struct_literal_, true);
        std::vector<ast::Expr*> args;
        std::vector<ast::Identifier> names;
        bool has_names = false;
        if (!at(TokenKind::RParen)) {
            do {
                // `名前: 値` は名前付き引数
                ast::Identifier name{.name = {}, .span = peek().span};
                if (at(TokenKind::Identifier) && peek(1).is(TokenKind::Colon)) {
                    name = identifier(advance());
                    advance(); // `:`
                    has_names = true;
                }
                names.push_back(name);
                if (at(TokenKind::KwRef)) {
                    const std::uint32_t ref_begin = advance().span.begin;
                    ast::Expr* inner = parse_expr();
                    args.push_back(arena_.make<ast::RefExpr>(span_from(ref_begin), inner));
                } else {
                    args.push_back(parse_expr());
                }
            } while (eat(TokenKind::Comma));
        }
        allow_struct_literal_ = saved;
        expect_closing(TokenKind::RParen, open);
        if (!has_names) {
            names.clear();
        }
        return arena_.make<ast::CallExpr>(span_from(callee->span().begin), callee,
                                          arena_.copy(args), arena_.copy(names));
    }

    // 補間のない文字列リテラル（raw 文字列、複数行の文字列を含む）の中身。
    static std::string decode_simple_string(std::string_view spelling) {
        const lexer::StringDelimiters d = lexer::string_delimiters(spelling);
        const std::string_view body = lexer::string_body(spelling, d);
        if (!d.multiline) {
            return lexer::decode_string_body(body, d.raw);
        }
        const std::vector<std::string> stripped = lexer::strip_multiline_indent({body});
        return lexer::decode_string_body(stripped.front(), d.raw);
    }

    // 補間のある文字列リテラル（StringHead から StringTail まで）。
    ast::Expr* parse_interpolated_string() {
        const Token& head = advance();
        const lexer::StringDelimiters d = lexer::string_delimiters(text(head));
        std::vector<std::string_view> bodies{lexer::string_body(text(head), d)};
        std::vector<ast::Interpolation> holes;
        while (true) {
            const bool saved = std::exchange(allow_struct_literal_, true);
            ast::Expr* value = parse_expr();
            allow_struct_literal_ = saved;
            ast::Interpolation hole{.value = value, .spec = {}, .spec_span = after_prev()};
            if (at(TokenKind::FormatSpec)) {
                const Token& spec = advance();
                hole.spec = text(spec).substr(1);
                hole.spec_span = spec.span;
            }
            holes.push_back(hole);
            if (at(TokenKind::StringMiddle)) {
                bodies.push_back(lexer::string_body(text(advance()), d));
                continue;
            }
            if (at(TokenKind::StringTail)) {
                bodies.push_back(lexer::string_body(text(advance()), d));
                break;
            }
            if (!at(TokenKind::Error) && can_report()) {
                report(Diagnostic::error(Code::ExpectedToken,
                                         expected_message(i18n::tr("補間を閉じる `}`")))
                           .primary(peek().span));
            }
            // 補間の閉じの `}` まで読み飛ばす（内側の文字列リテラルの補間は数えて飛ばす）
            if (!skip_to_interpolation_end(bodies, d)) {
                bodies.emplace_back();
                break;
            }
            if (bodies.size() == holes.size() + 1 && prev().is(TokenKind::StringTail)) {
                break;
            }
        }
        std::vector<std::string> texts;
        if (d.multiline) {
            for (const std::string& body : lexer::strip_multiline_indent(bodies)) {
                texts.push_back(lexer::decode_string_body(body, d.raw));
            }
        } else {
            for (const std::string_view body : bodies) {
                texts.push_back(lexer::decode_string_body(body, d.raw));
            }
        }
        std::vector<std::string_view> stored;
        stored.reserve(texts.size());
        for (const std::string& t : texts) {
            stored.push_back(arena_.copy(t));
        }
        return arena_.make<ast::InterpolatedStringExpr>(span_from(head.span.begin),
                                                        arena_.copy(stored), arena_.copy(holes));
    }

    // 構文エラーの後、補間の閉じ（StringMiddle / StringTail）まで読み飛ばし、その中身を bodies に
    // 加える。閉じが見つからなければ false。
    bool skip_to_interpolation_end(std::vector<std::string_view>& bodies,
                                   lexer::StringDelimiters d) {
        std::size_t nested = 0;
        while (!at(TokenKind::Eof)) {
            if (at(TokenKind::StringHead)) {
                ++nested;
            } else if (at(TokenKind::StringTail) && nested > 0) {
                --nested;
            } else if ((at(TokenKind::StringMiddle) || at(TokenKind::StringTail)) && nested == 0) {
                bodies.push_back(lexer::string_body(text(advance()), d));
                return true;
            }
            advance();
        }
        return false;
    }

    // Parser は parse_file() の間だけ使う短命なオブジェクトで、コピーも代入もしない
    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    const source::SourceFile& file_;
    std::span<const Token> tokens_;
    ast::Arena& arena_;
    diag::DiagnosticEngine& diagnostics_;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)
    std::size_t pos_ = 0;
    // import の名前をまとめた後のトークンの列（merge_qualified_names。tokens_ はこれを指す）。
    std::vector<Token> merged_;
    // まとめた名前 `vec.Name` のトークンの位置（span.begin）と、その名前。
    std::unordered_map<std::uint32_t, std::string_view> qualified_;
    // struct の本体を読んでいる間 true（エラーから回復するときの読み飛ばし方を変える）。
    bool in_struct_ = false;
    // 読んでいる struct / class の名前（コンストラクタを見分けるのに使う）。
    std::string_view record_name_;
    // interface の本体を読んでいる間 true（メソッドの本体を省略できる）。
    bool in_interface_ = false;
    // `extern cpp { ... }` の中を読んでいる間 true（関数の本体を省略できる）。
    bool in_extern_ = false;
    // false の間は `名前 {` を struct のリテラルとして読まない（`(` のない `if x {` の `{` を
    // 本体として読むため）。
    bool allow_struct_literal_ = true;
    // 今のトークン `>>` の前半の `>` を、型引数の閉じとして読んだ後なら true。
    bool half_shift_consumed_ = false;
    // 最後に構文のエラーを報告したトークンの位置。
    std::size_t last_error_pos_ = std::numeric_limits<std::size_t>::max();
};

} // namespace

ast::File parse_file(const source::SourceFile& file, std::span<const lexer::Token> tokens,
                     ast::Arena& arena, diag::DiagnosticEngine& diagnostics) {
    Parser parser{file, tokens, arena, diagnostics};
    return parser.parse_file();
}

ast::File parse_file(const source::SourceFile& file, ast::Arena& arena,
                     diag::DiagnosticEngine& diagnostics) {
    const std::vector<lexer::Token> tokens = lexer::tokenize(file, diagnostics);
    return parse_file(file, tokens, arena, diagnostics);
}

} // namespace kirx::parser
