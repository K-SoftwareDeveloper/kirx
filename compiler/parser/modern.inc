    // Parser クラス内から取り込む。展開後も元ファイルの位置を保存する。
    struct ModernMethod {
        Parser* parser = nullptr;
        ast::Identifier owner{};
        std::vector<ast::Identifier> type_params;
        ast::Identifier interface_name{};
        ast::Identifier group{};
        std::vector<Token> tokens;
        bool in_record = false;
    };

    using ModernAliases = std::unordered_map<std::string_view, std::string_view>;

    static bool modern_control(TokenKind k) {
        return k == TokenKind::KwIf || k == TokenKind::KwWhile ||
               k == TokenKind::KwFor || k == TokenKind::KwMatch;
    }

    static bool modern_modifier(TokenKind k) {
        return k == TokenKind::KwPublic || k == TokenKind::KwPrivate ||
               k == TokenKind::KwProtected || k == TokenKind::KwConst ||
               k == TokenKind::KwStatic || k == TokenKind::KwVirtual ||
               k == TokenKind::KwOverride || k == TokenKind::KwUnsafe;
    }

    static bool modern_prefix(TokenKind k) {
        switch (k) {
            case TokenKind::LBrace:
            case TokenKind::LParen:
            case TokenKind::LBracket:
            case TokenKind::Semicolon:
            case TokenKind::Comma:
            case TokenKind::Colon:
            case TokenKind::FatArrow:
            case TokenKind::KwReturn:
            case TokenKind::KwIf:
            case TokenKind::KwWhile:
            case TokenKind::KwMatch:
            case TokenKind::KwIn:
            case TokenKind::KwDefer:
            case TokenKind::KwRef:
            case TokenKind::StringHead:
            case TokenKind::StringMiddle:
            case TokenKind::DotDot:
                return true;
            case TokenKind::Greater:
            case TokenKind::GreaterGreater:
                // 型引数の終端との区別は、宣言を分割する前に行う。
                return false;
            default:
                return infix_op(k).has_value() || prefix_op(k).has_value();
        }
    }

    static Token modern_insert(TokenKind kind, Span where) {
        where.end = where.begin;
        return Token{.kind = kind, .span = where};
    }

    static std::size_t modern_close(const std::vector<Token>& input, std::size_t start,
                                    TokenKind open, TokenKind close) {
        std::size_t depth = 0;
        for (std::size_t i = start; i < input.size(); ++i) {
            if (input.at(i).is(open)) {
                ++depth;
            } else if (input.at(i).is(close)) {
                if (depth == 0) {
                    return input.size();
                }
                if (--depth == 0) {
                    return i;
                }
            } else if (input.at(i).is(TokenKind::Eof)) {
                break;
            }
        }
        return input.size();
    }

    void modern_error(Span where, std::string message) {
        diagnostics_.report(Diagnostic::error(Code::UnsupportedSyntax, std::move(message))
                                .primary(where));
    }

    bool modern_public(const std::vector<Token>& input, std::size_t i) const {
        if (!input.at(i).is(TokenKind::Identifier) || text(input.at(i)) != "pub" ||
            i + 1 >= input.size()) {
            return false;
        }
        if (i != 0) {
            const auto prev = input.at(i - 1).kind;
            if (prev != TokenKind::LBrace && prev != TokenKind::RBrace &&
                prev != TokenKind::Semicolon) {
                return false;
            }
        }
        const auto next = input.at(i + 1).kind;
        return modern_modifier(next) || next == TokenKind::KwFn ||
               next == TokenKind::KwStruct || next == TokenKind::KwClass ||
               next == TokenKind::KwInterface || next == TokenKind::KwEnum ||
               next == TokenKind::KwUnique || next == TokenKind::KwShared ||
               next == TokenKind::KwWeak ||
               (next == TokenKind::Identifier && i + 2 < input.size() &&
                (!input.at(i + 2).is(TokenKind::LParen) || text(input.at(i + 1)) == "init"));
    }

    std::vector<Token> modern_controls(const std::vector<Token>& input) {
        std::vector<Token> out;
        out.reserve(input.size());
        std::unordered_map<std::size_t, std::size_t> closing;
        for (std::size_t i = 0; i < input.size(); ++i) {
            const Token t = input.at(i);
            if (const auto it = closing.find(i); it != closing.end()) {
                for (std::size_t n = 0; n < it->second; ++n) {
                    out.push_back(modern_insert(TokenKind::RParen, t.span));
                }
            }
            out.push_back(t);
            if (!modern_control(t.kind) || i + 1 >= input.size()) {
                continue;
            }
            if (input.at(i + 1).is(TokenKind::LParen)) {
                const auto end = modern_close(input, i + 1, TokenKind::LParen, TokenKind::RParen);
                if (end >= input.size() - 1 || input.at(end + 1).is(TokenKind::LBrace) ||
                    (!infix_op(input.at(end + 1).kind).has_value() &&
                     !input.at(end + 1).is(TokenKind::Dot) &&
                     !input.at(end + 1).is(TokenKind::LBracket))) {
                    continue;
                }
            }
            bool has_in = false;
            std::size_t j = i + 1;
            for (; j < input.size(); ++j) {
                const auto k = input.at(j).kind;
                if (k == TokenKind::LParen || k == TokenKind::LBracket) {
                    const auto end = modern_close(input, j, k, k == TokenKind::LParen
                                                                  ? TokenKind::RParen
                                                                  : TokenKind::RBracket);
                    if (end >= input.size()) {
                        j = input.size();
                        break;
                    }
                    j = end;
                } else if (k == TokenKind::KwIn) {
                    has_in = true;
                } else if (k == TokenKind::LBrace || k == TokenKind::RBrace ||
                           k == TokenKind::Semicolon || k == TokenKind::Eof) {
                    break;
                }
            }
            if (j >= input.size() || !input.at(j).is(TokenKind::LBrace) ||
                j == i + 1 || (t.is(TokenKind::KwFor) && !has_in)) {
                continue;
            }
            out.push_back(modern_insert(TokenKind::LParen, input.at(i + 1).span));
            ++closing[j];
        }
        return out;
    }

    void modern_lambdas(std::vector<Token>& input) {
        std::vector<std::size_t> stack;
        std::vector<std::pair<std::size_t, std::size_t>> candidates;
        for (std::size_t i = 0; i < input.size(); ++i) {
            if (input.at(i).is(TokenKind::LParen)) {
                stack.push_back(i);
            } else if (input.at(i).is(TokenKind::RParen) && !stack.empty()) {
                const std::size_t begin = stack.back();
                stack.pop_back();
                if (i + 1 >= input.size() || !input.at(i + 1).is(TokenKind::FatArrow)) {
                    continue;
                }
                if (begin != 0 && (input.at(begin - 1).is(TokenKind::Identifier) ||
                                   input.at(begin - 1).is(TokenKind::Greater) ||
                                   input.at(begin - 1).is(TokenKind::KwFn))) {
                    continue;
                }
                candidates.emplace_back(begin, i);
            }
        }
        const auto original = tokens_;
        const auto original_pos = pos_;
        std::vector<bool> removed(input.size(), false);
        tokens_ = input;
        for (const auto& [begin, end] : candidates) {
            std::size_t i = begin + 1;
            while (i < end) {
                if (i + 2 < end && input.at(i).is(TokenKind::Identifier) &&
                    input.at(i + 1).is(TokenKind::Colon)) {
                    pos_ = i + 2;
                    const auto length = type_length_at(0);
                    if (!length || *length == 0 || *length > end - pos_) {
                        break;
                    }
                    const auto stop = pos_ + *length;
                    if (stop != end && !input.at(stop).is(TokenKind::Comma)) {
                        break;
                    }
                    const Token name = input.at(i);
                    for (std::size_t j = i; j + 2 < stop; ++j) {
                        input.at(j) = input.at(j + 2);
                    }
                    input.at(stop - 2) = name;
                    removed.at(stop - 1) = true;
                    i = stop;
                } else if (input.at(i).is(TokenKind::Identifier) &&
                           (i + 1 == end || input.at(i + 1).is(TokenKind::Comma))) {
                    ++i;
                } else {
                    pos_ = i;
                    const auto length = type_length_at(0);
                    if (!length || *length >= end - i ||
                        !input.at(i + *length).is(TokenKind::Identifier)) {
                        break;
                    }
                    i += *length + 1;
                }
                if (i < end && input.at(i).is(TokenKind::Comma)) {
                    ++i;
                } else {
                    break;
                }
            }
        }
        tokens_ = original;
        pos_ = original_pos;
        std::vector<Token> compact;
        compact.reserve(input.size());
        for (std::size_t i = 0; i < input.size(); ++i) {
            if (!removed.at(i)) {
                compact.push_back(input.at(i));
            }
        }
        input = std::move(compact);
    }

    // `Box<T>.item` のドットと `x > .limit` のドットは直前の記号だけでは
    // 区別できない。通常の式解析と同じ型引数の先読みを使う。親ファイルと
    // part、通常の関数と impl のメソッドを分離する前に一度だけ処理する。
    void modern_operator_dots(std::vector<Token>& input) {
        bool has_candidate = false;
        for (std::size_t i = 1; i + 1 < input.size(); ++i) {
            if (input.at(i).is(TokenKind::Dot) &&
                input.at(i + 1).is(TokenKind::Identifier) &&
                (input.at(i - 1).is(TokenKind::Greater) ||
                 input.at(i - 1).is(TokenKind::GreaterGreater))) {
                has_candidate = true;
                break;
            }
        }
        if (!has_candidate) {
            return;
        }

        std::vector<bool> generic_dot(input.size(), false);
        const auto original = tokens_;
        const auto original_pos = pos_;
        tokens_ = input;
        for (std::size_t i = 0; i + 1 < input.size(); ++i) {
            if (!input.at(i).is(TokenKind::Identifier) ||
                !input.at(i + 1).is(TokenKind::Less)) {
                continue;
            }
            pos_ = i;
            const auto length = generic_name_length();
            if (length && *length < input.size() - i &&
                input.at(i + *length).is(TokenKind::Dot)) {
                generic_dot.at(i + *length) = true;
            }
        }
        tokens_ = original;
        pos_ = original_pos;

        std::vector<Token> out;
        out.reserve(input.size());
        for (std::size_t i = 0; i < input.size(); ++i) {
            if (i != 0 && i + 1 < input.size() && input.at(i).is(TokenKind::Dot) &&
                input.at(i + 1).is(TokenKind::Identifier) && !generic_dot.at(i) &&
                (input.at(i - 1).is(TokenKind::Greater) ||
                 input.at(i - 1).is(TokenKind::GreaterGreater)) &&
                text_of(input.at(i).span) == ".") {
                out.push_back(modern_insert(TokenKind::KwThis, input.at(i).span));
            }
            out.push_back(input.at(i));
        }
        input = std::move(out);
    }

    std::vector<Token> modern_tokens() {
        std::vector<Token> input(tokens_.begin(), tokens_.end());
        for (std::size_t i = 0; i < input.size(); ++i) {
            if (modern_public(input, i)) {
                input.at(i).kind = TokenKind::KwPublic;
            } else if (input.at(i).is(TokenKind::ColonColon)) {
                if (i == 0 || i + 1 >= input.size() ||
                    !input.at(i + 1).is(TokenKind::Identifier) ||
                    !(input.at(i - 1).is(TokenKind::Identifier) ||
                      input.at(i - 1).is(TokenKind::Greater) ||
                      input.at(i - 1).is(TokenKind::GreaterGreater))) {
                    modern_error(input.at(i).span, "`::` はモジュール名または型名の後に書く");
                } else {
                    arena_.syntax.scopes.insert(
                        ast::ModernSyntax::location(input.at(i + 1).span));
                }
                input.at(i).kind = TokenKind::Dot;
            }
        }
        modern_operator_dots(input);
        return modern_controls(input);
    }

    bool modern_method_start(const std::vector<Token>& input, std::size_t i,
                             std::size_t end, bool in_record) const {
        while (i < end && modern_modifier(input.at(i).kind)) {
            ++i;
        }
        if (i + 1 >= end) {
            return false;
        }
        if (input.at(i).is(TokenKind::KwFn)) {
            return input.at(i + 1).is(TokenKind::Identifier);
        }
        if (in_record || !input.at(i).is(TokenKind::Identifier)) {
            return false;
        }
        return (text(input.at(i)) == "init" && input.at(i + 1).is(TokenKind::LParen)) ||
               (text(input.at(i)) == "drop" && input.at(i + 1).is(TokenKind::LBrace));
    }

    static std::size_t modern_member_end(const std::vector<Token>& input, std::size_t begin,
                                         std::size_t end) {
        bool expression = false;
        for (std::size_t i = begin; i < end; ++i) {
            const auto kind = input.at(i).kind;
            if (kind == TokenKind::LParen || kind == TokenKind::LBracket) {
                const auto last = modern_close(input, i, kind, kind == TokenKind::LParen
                                                                 ? TokenKind::RParen
                                                                 : TokenKind::RBracket);
                if (last >= end) {
                    return end;
                }
                i = last;
            } else if (kind == TokenKind::FatArrow || kind == TokenKind::Equal) {
                expression = true;
            } else if (kind == TokenKind::LBrace) {
                const auto last = modern_close(input, i, TokenKind::LBrace, TokenKind::RBrace);
                if (last >= end) {
                    return end;
                }
                if (!expression) {
                    return last + 1;
                }
                i = last;
            } else if (kind == TokenKind::Semicolon) {
                return i + 1;
            }
        }
        return end;
    }

    void modern_collect_members(const std::vector<Token>& input, std::size_t begin,
                                std::size_t end, const ModernMethod& context,
                                std::vector<ModernMethod>& methods,
                                std::vector<Token>& ordinary) {
        for (std::size_t i = begin; i < end;) {
            const auto next = modern_member_end(input, i, end);
            if (modern_method_start(input, i, end, context.in_record)) {
                ModernMethod method = context;
                for (std::size_t j = i; j < next; ++j) {
                    method.tokens.push_back(input.at(j));
                }
                method.tokens.push_back(modern_insert(TokenKind::Eof, input.at(end).span));
                methods.push_back(std::move(method));
            } else if (context.in_record) {
                for (std::size_t j = i; j < next; ++j) {
                    ordinary.push_back(input.at(j));
                }
            } else {
                modern_error(input.at(i).span, "impl の中には fn、init または drop を書く");
            }
            i = next;
        }
    }

    std::vector<Token> modern_collect(const std::vector<Token>& input,
                                      std::vector<ModernMethod>& methods) {
        std::vector<Token> ordinary;
        ordinary.reserve(input.size());
        std::size_t i = 0;
        while (i < input.size()) {
            const auto& token = input.at(i);
            const bool record = token.is(TokenKind::KwClass) || token.is(TokenKind::KwStruct) ||
                                token.is(TokenKind::KwInterface);
            const bool impl = token.is(TokenKind::Identifier) && text(token) == "impl" &&
                              i + 1 < input.size() && input.at(i + 1).is(TokenKind::Identifier) &&
                              (i == 0 || input.at(i - 1).is(TokenKind::Semicolon) ||
                               input.at(i - 1).is(TokenKind::RBrace));
            if ((!record && !impl) || i + 1 >= input.size() ||
                !input.at(i + 1).is(TokenKind::Identifier)) {
                if (token.is(TokenKind::LBrace)) {
                    const auto last = modern_close(input, i, TokenKind::LBrace, TokenKind::RBrace);
                    if (last < input.size()) {
                        while (i <= last) {
                            ordinary.push_back(input.at(i++));
                        }
                        continue;
                    }
                }
                ordinary.push_back(token);
                ++i;
                continue;
            }
            ModernMethod context;
            context.parser = this;
            context.owner = identifier(input.at(i + 1));
            context.in_record = record;
            std::size_t j = i + 2;
            if (impl && j < input.size() && input.at(j).is(TokenKind::Less)) {
                ++j;
                while (j < input.size() && input.at(j).is(TokenKind::Identifier)) {
                    context.type_params.push_back(identifier(input.at(j++)));
                    if (j >= input.size() || !input.at(j).is(TokenKind::Comma)) {
                        break;
                    }
                    ++j;
                }
                if (j >= input.size() || !input.at(j).is(TokenKind::Greater) ||
                    context.type_params.empty()) {
                    modern_error(context.owner.span, "impl の型引数は宣言と同じ名前と順序で書く");
                } else {
                    ++j;
                }
            }
            if (impl && j + 1 < input.size() && input.at(j).is(TokenKind::Dot) &&
                input.at(j + 1).is(TokenKind::Identifier)) {
                if (text_of(input.at(j).span) != ".") {
                    modern_error(input.at(j).span, "impl のグループ名は `.` で区切る");
                }
                context.group = identifier(input.at(j + 1));
                j += 2;
            } else if (impl && j + 1 < input.size() && input.at(j).is(TokenKind::Identifier) &&
                       text(input.at(j)) == "as" && input.at(j + 1).is(TokenKind::Identifier)) {
                context.interface_name = identifier(input.at(j + 1));
                j += 2;
            }
            if (impl && j < input.size() && !input.at(j).is(TokenKind::LBrace)) {
                modern_error(input.at(j).span, "impl の対象型の後には `{` が必要");
            }
            while (j < input.size() && !input.at(j).is(TokenKind::LBrace) &&
                   !input.at(j).is(TokenKind::Semicolon) && !input.at(j).is(TokenKind::Eof)) {
                ++j;
            }
            if (j >= input.size() || !input.at(j).is(TokenKind::LBrace)) {
                ordinary.push_back(token);
                ++i;
                continue;
            }
            const auto last = modern_close(input, j, TokenKind::LBrace, TokenKind::RBrace);
            if (last >= input.size()) {
                ordinary.push_back(token);
                ++i;
                continue;
            }
            if (record) {
                for (std::size_t k = i; k <= j; ++k) {
                    ordinary.push_back(input.at(k));
                }
            } else {
                methods.push_back(context);
            }
            modern_collect_members(input, j + 1, last, context, methods, ordinary);
            i = last + 1;
            if (record) {
                ordinary.push_back(input.at(last));
            } else if (i < input.size() && input.at(i).is(TokenKind::Semicolon)) {
                ++i;
            } else {
                modern_error(input.at(last).span, "impl の閉じ括弧の後に `;` が必要");
            }
        }
        return ordinary;
    }

    static std::vector<Token> modern_self(const std::vector<Token>& input) {
        std::vector<Token> out;
        out.reserve(input.size());
        for (std::size_t i = 0; i < input.size(); ++i) {
            if (input.at(i).is(TokenKind::Dot) && i + 1 < input.size() &&
                input.at(i + 1).is(TokenKind::Identifier) &&
                (i == 0 || modern_prefix(input.at(i - 1).kind))) {
                out.push_back(modern_insert(TokenKind::KwThis, input.at(i).span));
            }
            out.push_back(input.at(i));
        }
        return out;
    }

#include "parser/modern_members.inc"
#include "parser/modern_modules.inc"
