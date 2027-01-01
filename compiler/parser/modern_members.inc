    // 構成ファイルで選択読み込みした名前より、引数・ローカル変数を優先する。
    // 参照の書き換えはこのメソッド用の Parser に限定する。
    void modern_restore_bindings(const std::unordered_map<std::string_view, std::string_view>& selected) {
        if (selected.empty()) {
            return;
        }
        const auto raw = [&](std::size_t i) -> std::string_view {
            const auto span = tokens_[i].span;
            return file_.text().substr(span.begin, span.size());
        };
        struct Binding {
            std::string_view name;
            std::size_t first;
            std::size_t last;
        };
        std::vector<Binding> bindings;
        const auto count = tokens_.size();
        std::vector<std::size_t> ends(count, count);
        std::vector<std::size_t> opens;
        for (std::size_t i = 0; i < count; ++i) {
            const auto kind = tokens_[i].kind;
            if (kind == TokenKind::LBrace || kind == TokenKind::LParen) {
                opens.push_back(i);
            } else if ((kind == TokenKind::RBrace || kind == TokenKind::RParen) && !opens.empty()) {
                const auto open = opens.back();
                if ((tokens_[open].is(TokenKind::LBrace) && kind == TokenKind::RBrace) ||
                    (tokens_[open].is(TokenKind::LParen) && kind == TokenKind::RParen)) {
                    ends.at(open) = i;
                    opens.pop_back();
                }
            }
        }
        std::size_t params = count;
        for (std::size_t i = 0; i < count; ++i) {
            if (tokens_[i].is(TokenKind::LParen)) {
                params = i;
                break;
            }
            if (tokens_[i].is(TokenKind::LBrace)) {
                break;
            }
        }
        const auto params_end = params < count ? ends.at(params) : count;
        std::vector<std::size_t> blocks;
        for (std::size_t i = 0; i < count; ++i) {
            while (!blocks.empty() && blocks.back() <= i) {
                blocks.pop_back();
            }
            if (tokens_[i].is(TokenKind::LBrace)) {
                blocks.push_back(ends.at(i));
                continue;
            }
            if (!tokens_[i].is(TokenKind::Identifier) || i == 0 || i + 1 >= count) {
                continue;
            }
            const auto name = raw(i);
            if (!selected.contains(name)) {
                continue;
            }
            const auto& prev = tokens_[i - 1];
            const auto& next = tokens_[i + 1];
            const bool direct = prev.is(TokenKind::Dot) && i >= 2 &&
                                tokens_[i - 2].is(TokenKind::KwThis) &&
                                tokens_[i - 2].span.size() == 0;
            const bool typed = prev.is(TokenKind::Identifier) || raw(i - 1) == "auto" ||
                               raw(i - 1) == ">" || raw(i - 1) == "]" || raw(i - 1) == "?" ||
                               raw(i - 1) == ")";
            if (i > params && i < params_end &&
                (direct || (next.is(TokenKind::Colon) &&
                 (prev.is(TokenKind::LParen) || prev.is(TokenKind::Comma))) ||
                 (typed && (next.is(TokenKind::Comma) || next.is(TokenKind::RParen) ||
                            next.is(TokenKind::Equal))))) {
                qualified_.erase(tokens_[i].span.begin);
                bindings.push_back({name, params_end + 1, count});
                continue;
            }
            if (blocks.empty() || !typed ||
                (!next.is(TokenKind::Equal) && !next.is(TokenKind::Semicolon) &&
                 raw(i + 1) != "in")) {
                continue;
            }
            qualified_.erase(tokens_[i].span.begin);
            const auto limit = blocks.back();
            std::size_t end = i + 1;
            if (raw(i + 1) == "in") {
                while (end < limit && !tokens_[end].is(TokenKind::LBrace)) {
                    ++end;
                }
                if (end < limit) {
                    bindings.push_back({name, end + 1, ends.at(end)});
                }
                continue;
            }
            while (end < limit && !tokens_[end].is(TokenKind::Semicolon)) {
                if ((tokens_[end].is(TokenKind::LBrace) || tokens_[end].is(TokenKind::LParen)) &&
                    ends.at(end) < limit) {
                    end = ends.at(end);
                }
                ++end;
            }
            if (end < limit) {
                bindings.push_back({name, end + 1, limit});
            }
        }
        for (const auto& binding : bindings) {
            for (std::size_t i = binding.first; i < binding.last && i < count; ++i) {
                if (tokens_[i].is(TokenKind::Identifier) && raw(i) == binding.name) {
                    qualified_.erase(tokens_[i].span.begin);
                }
            }
        }
    }

    // 制御文の本体を閉じた直後は新しい文を開始できる。
    // 構造体リテラルやラムダの閉じ括弧に続くドットは通常のメンバ選択に残す。
    static std::vector<Token> modern_method_tokens(const std::vector<Token>& input) {
        std::vector<bool> control_open(input.size(), false);
        std::vector<bool> control_end(input.size(), false);
        std::vector<std::size_t> parens;
        std::vector<std::size_t> braces;
        for (std::size_t i = 0; i < input.size(); ++i) {
            const auto kind = input.at(i).kind;
            if (kind == TokenKind::LParen) {
                parens.push_back(i);
            } else if (kind == TokenKind::RParen && !parens.empty()) {
                const auto open = parens.back();
                parens.pop_back();
                if (open != 0 && i + 1 < input.size() &&
                    input.at(i + 1).is(TokenKind::LBrace)) {
                    const auto before = input.at(open - 1).kind;
                    if (before == TokenKind::KwIf || before == TokenKind::KwWhile ||
                        before == TokenKind::KwFor) {
                        control_open.at(i + 1) = true;
                    }
                }
            } else if (kind == TokenKind::LBrace) {
                if (i != 0 && (input.at(i - 1).is(TokenKind::KwElse) ||
                               input.at(i - 1).is(TokenKind::KwUnsafe))) {
                    control_open.at(i) = true;
                }
                braces.push_back(i);
            } else if (kind == TokenKind::RBrace && !braces.empty()) {
                control_end.at(i) = control_open.at(braces.back());
                braces.pop_back();
            }
        }
        std::vector<Token> out;
        out.reserve(input.size());
        for (std::size_t i = 0; i < input.size(); ++i) {
            if (input.at(i).is(TokenKind::Dot) && i + 1 < input.size() &&
                input.at(i + 1).is(TokenKind::Identifier) &&
                (i == 0 || modern_prefix(input.at(i - 1).kind) || control_end.at(i - 1))) {
                out.push_back(modern_insert(TokenKind::KwThis, input.at(i).span));
            }
            out.push_back(input.at(i));
        }
        return out;
    }

    // init の省略引数を通常の値引数へ展開する。
    ast::FunctionDecl* modern_special(const ast::StructDecl& owner, std::uint32_t begin,
                                      ast::FunctionModifiers mods, bool access_written) {
        const auto keyword = identifier(advance());
        const bool drop = keyword.name == "drop";
        ast::Identifier name{.name = owner.name().name, .span = keyword.span};
        if (drop) {
            if (access_written) {
                modern_error(keyword.span, "drop にアクセス修飾子は付けられない");
            }
            if (!at(TokenKind::LBrace)) {
                modern_error(peek().span, "drop の後にブロックが必要");
                return nullptr;
            }
            mods.kind = ast::FunctionKind::Destructor;
            mods.access = ast::Access::Public;
            auto* body = parse_block();
            return arena_.make<ast::FunctionDecl>(span_from(begin), void_type_at(keyword.span),
                                                  name, std::span<ast::Param>{}, body, mods);
        }
        if (keyword.name != "init" || !eat(TokenKind::LParen)) {
            modern_error(peek().span, "init の引数リストが必要");
            return nullptr;
        }
        std::vector<ast::Param> params;
        std::vector<ast::Identifier> direct;
        while (!at(TokenKind::RParen) && !at(TokenKind::Eof)) {
            const auto before = pos_;
            if (at(TokenKind::KwThis) && peek().span.size() == 0 && peek(1).is(TokenKind::Dot)) {
                const auto start = advance().span.begin;
                advance();
                if (!at(TokenKind::Identifier)) {
                    modern_error(peek().span, "初期化するフィールド名が必要");
                    return nullptr;
                }
                const auto field_name = identifier(advance());
                const auto fields = owner.fields();
                const auto found = std::find_if(fields.begin(), fields.end(), [&](const auto& field) {
                    return field.name.name == field_name.name;
                });
                if (found == fields.end() || found->is_static) {
                    modern_error(field_name.span, "この型自身の非 static フィールドを指定する");
                    return nullptr;
                }
                if (std::any_of(direct.begin(), direct.end(), [&](const auto& n) {
                        return n.name == field_name.name;
                    })) {
                    modern_error(field_name.span, "同じフィールドを二度初期化できない");
                    return nullptr;
                }
                ast::Expr* value = nullptr;
                if (eat(TokenKind::Equal)) {
                    value = parse_expr();
                }
                params.push_back({.type = found->type, .name = field_name,
                                  .default_value = value, .is_ref = false,
                                  .is_const_ref = false, .is_escaping = false,
                                  .span = span_from(start)});
                direct.push_back(field_name);
            } else {
                params.push_back(parse_fn_param());
            }
            if (pos_ == before || !eat(TokenKind::Comma)) {
                break;
            }
        }
        if (!eat(TokenKind::RParen)) {
            modern_error(peek().span, "init の引数リストを `)` で閉じる");
            return nullptr;
        }
        const auto direct_field = [&](std::string_view field) {
            return std::find_if(direct.begin(), direct.end(), [&](const auto& id) {
                return id.name == field;
            });
        };
        const bool partial = !owner.is_class() && std::any_of(owner.fields().begin(),
            owner.fields().end(), [&](const auto& field) {
                return !field.is_static && field.default_value == nullptr &&
                       field.type != nullptr && !ast::isa<ast::OptionalTypeExpr>(*field.type) &&
                       direct_field(field.name.name) == direct.end();
            });
        const ast::Identifier local{
            .name = arena_.copy(std::format("kirxInitValue{}_{}",
                static_cast<std::uint32_t>(file_.id()), begin)),
            .span = keyword.span,
        };
        std::map<std::string_view, ast::Identifier> temporaries;
        if (partial) {
            for (const auto& field : owner.fields()) {
                if (!field.is_static) {
                    temporaries.emplace(field.name.name, ast::Identifier{
                        .name = arena_.copy(std::format("{}Field{}", local.name, temporaries.size())),
                        .span = keyword.span});
                }
            }
        }
        std::vector<Token> rewritten;
        const auto saved_tokens = tokens_;
        std::size_t materialize_at = tokens_.size();
        std::optional<std::size_t> materialize_statement;
        if (partial && at(TokenKind::LBrace)) {
            // 最初に実体が必要な式を含む文を探す。文の境界は通常の構文解析に任せ、
            // if/else、入れ子のブロック、ラムダ内のセミコロンを誤認しない。
            std::size_t first_use = tokens_.size();
            for (std::size_t i = pos_ + 1; i < tokens_.size(); ++i) {
                if (!tokens_[i].is(TokenKind::KwThis)) {
                    continue;
                }
                if (i + 2 < tokens_.size() && tokens_[i + 1].is(TokenKind::Dot) &&
                    tokens_[i + 2].is(TokenKind::Identifier) &&
                    temporaries.contains(text(tokens_[i + 2]))) {
                    continue;
                }
                first_use = i;
                break;
            }
            if (first_use < tokens_.size()) {
                ast::Arena probe_arena;
                diag::DiagnosticEngine probe_diagnostics;
                Parser probe{file_, tokens_, probe_arena, probe_diagnostics};
                probe.qualified_ = qualified_;
                probe.in_struct_ = in_struct_;
                probe.in_interface_ = in_interface_;
                probe.record_name_ = record_name_;
                probe.pos_ = pos_ + 1;
                std::size_t statement = 0;
                while (!probe.at(TokenKind::RBrace) && !probe.at(TokenKind::Eof)) {
                    const auto start = probe.pos_;
                    (void)probe.parse_stmt();
                    if (probe.pos_ == start) {
                        probe.advance();
                    }
                    if (start <= first_use && first_use < probe.pos_) {
                        materialize_at = start;
                        materialize_statement = statement;
                        break;
                    }
                    ++statement;
                }
            }
        }
        if (!owner.is_class() && at(TokenKind::LBrace)) {
            rewritten.reserve(tokens_.size());
            for (std::size_t i = 0; i < tokens_.size(); ++i) {
                Token token = tokens_[i];
                if (i < pos_) {
                    rewritten.push_back(token);
                    continue;
                }
                if (token.is(TokenKind::Identifier) && text(token).starts_with(local.name)) {
                    modern_error(token.span, "初期化用の内部変数と名前が衝突している");
                }
                if (token.is(TokenKind::KwThis)) {
                    if (partial && i < materialize_at) {
                        if (i + 2 >= tokens_.size() || !tokens_[i + 1].is(TokenKind::Dot) ||
                            !tokens_[i + 2].is(TokenKind::Identifier)) {
                            modern_error(token.span, "初期化中はフィールドを指定する必要がある");
                            return nullptr;
                        }
                        const auto member = tokens_[i + 2];
                        const auto it = temporaries.find(text(member));
                        if (it == temporaries.end()) {
                            modern_error(member.span, "初期化するフィールドが見つからない");
                            return nullptr;
                        }
                        token = member;
                        qualified_.insert_or_assign(token.span.begin, it->second.name);
                        i += 2;
                    } else {
                        token.kind = TokenKind::Identifier;
                        qualified_.insert_or_assign(token.span.begin, local.name);
                    }
                }
                rewritten.push_back(token);
            }
            tokens_ = rewritten;
        }
        ast::BlockStmt* body = nullptr;
        if (at(TokenKind::LBrace)) {
            body = parse_block();
        } else if (eat(TokenKind::Semicolon)) {
            body = arena_.make<ast::BlockStmt>(span_from(begin), std::span<ast::Stmt*>{});
        } else {
            tokens_ = saved_tokens;
            modern_error(peek().span, "init の後に `;` またはブロックが必要");
            return nullptr;
        }
        const auto where = span_from(begin);
        const bool consumed = at(TokenKind::Eof);
        tokens_ = saved_tokens;
        if (consumed && !tokens_.empty()) {
            pos_ = tokens_.size() - 1;
        }
        if (body == nullptr) {
            return nullptr;
        }
        if (owner.is_class()) {
            mods.kind = ast::FunctionKind::Constructor;
            auto* fn = arena_.make<ast::FunctionDecl>(where, void_type_at(keyword.span), name,
                                                      arena_.copy(params), body, mods);
            arena_.syntax.direct_inits.push_back({fn, std::move(direct)});
            return fn;
        }
        std::vector<ast::TypeExpr*> type_args;
        for (const auto& param : owner.type_params()) {
            type_args.push_back(arena_.make<ast::NamedTypeExpr>(param.name));
        }
        ast::TypeExpr* ty = nullptr;
        if (type_args.empty()) {
            ty = arena_.make<ast::NamedTypeExpr>(name);
        } else {
            ty = arena_.make<ast::GenericTypeExpr>(keyword.span, name, arena_.copy(type_args));
        }
        std::vector<ast::Stmt*> statements;
        std::vector<ast::FieldInit> fields;
        // 必須フィールドが残る場合は、型付きローカルに展開する。
        // 分岐の合流・未初期化読み出し・所有権は通常の意味解析で検査する。
        for (const auto& field : owner.fields()) {
            if (field.is_static) {
                continue;
            }
            const auto it = direct_field(field.name.name);
            if (partial) {
                auto temporary = temporaries.at(field.name.name);
                ast::Expr* value = field.default_value;
                if (it != direct.end()) {
                    temporary.span = it->span;
                    value = arena_.make<ast::NameExpr>(*it);
                } else if (value == nullptr && field.type != nullptr &&
                           ast::isa<ast::OptionalTypeExpr>(*field.type)) {
                    value = arena_.make<ast::NullLiteralExpr>(keyword.span);
                }
                statements.push_back(arena_.make<ast::VarDeclStmt>(temporary.span, false,
                    field.type, temporary, value));
                auto use = temporary;
                use.span = materialize_at < saved_tokens.size() ? saved_tokens[materialize_at].span
                                                                : where;
                fields.push_back({.name = field.name, .value = arena_.make<ast::NameExpr>(use)});
            } else if (it != direct.end()) {
                fields.push_back({.name = *it, .value = arena_.make<ast::NameExpr>(*it)});
            }
        }
        auto* literal = arena_.make<ast::StructLiteralExpr>(where, name, arena_.copy(fields),
                                                            arena_.copy(type_args));
        arena_.syntax.generated_literals.insert(literal);
        const auto original = body->stmts();
        if (partial && !materialize_statement) {
            statements.push_back(body);
            statements.push_back(arena_.make<ast::ReturnStmt>(where, literal));
        } else if (original.empty()) {
            statements.push_back(arena_.make<ast::ReturnStmt>(where, literal));
        } else {
            const auto split = std::min(materialize_statement.value_or(0), original.size());
            const auto prefix = original.first(split);
            const auto suffix = original.subspan(split);
            statements.insert(statements.end(), prefix.begin(), prefix.end());
            statements.push_back(arena_.make<ast::VarDeclStmt>(keyword.span, false, ty, local, literal));
            statements.insert(statements.end(), suffix.begin(), suffix.end());
            statements.push_back(arena_.make<ast::ReturnStmt>(where,
                arena_.make<ast::NameExpr>(local)));
        }
        body = arena_.make<ast::BlockStmt>(body->span(), arena_.copy(statements));
        const auto key = ast::ModernSyntax::location(owner.name().span);
        arena_.syntax.factories.insert(key);
        ast::FunctionDecl* fn = nullptr;
        if (type_args.empty()) {
            name.name = "kirxModernInit";
            mods.is_static = true;
            fn = arena_.make<ast::FunctionDecl>(where, ty, name, arena_.copy(params), body, mods);
        } else {
            name.name = arena_.copy(std::format("kirxModernInit_{}", owner.name().name));
            const bool accessible = mods.access == ast::Access::Public;
            mods.access = ast::Access::Default;
            fn = arena_.make<ast::FunctionDecl>(where, ty, name, arena_.copy(params), body,
                                               mods, arena_.copy(owner.type_params()));
            if (owner.is_public() && accessible) {
                fn->set_public();
            }
            arena_.syntax.generic_factories.insert_or_assign(key, name.name);
            arena_.syntax.generic_functions.push_back({owner.name(), fn, accessible});
        }
        arena_.syntax.generated_methods.insert(fn);
        return fn;
    }

    ast::FunctionDecl* modern_parse_method(const ModernMethod& method,
                                          const ast::StructDecl& owner) {
        auto input = modern_method_tokens(method.tokens);
        modern_lambdas(input);
        Parser parser{file_, input, arena_, diagnostics_};
        parser.qualified_ = qualified_;
        parser.modern_restore_bindings(modern_selected_);
        parser.in_struct_ = true;
        parser.record_name_ = owner.name().name;
        parser.in_interface_ = owner.is_interface();
        const std::uint32_t begin = parser.peek().span.begin;
        ast::FunctionModifiers modifiers{};
        const bool requirement = owner.is_interface() || !method.interface_name.name.empty();
        const bool grouped = !method.group.name.empty();
        modifiers.access = requirement ? ast::Access::Public
                                       : method.in_record ? ast::Access::Default
                                                          : ast::Access::Private;
        bool access_written = false;
        bool is_const = false;
        while (modern_modifier(parser.peek().kind)) {
            const Token t = parser.advance();
            bool duplicate = false;
            switch (t.kind) {
                case TokenKind::KwPublic:
                case TokenKind::KwPrivate:
                case TokenKind::KwProtected:
                    duplicate = access_written;
                    access_written = true;
                    modifiers.access = t.is(TokenKind::KwPublic) ? ast::Access::Public
                                       : t.is(TokenKind::KwPrivate) ? ast::Access::Private
                                                                     : ast::Access::Protected;
                    if (requirement && modifiers.access != ast::Access::Public) {
                        modern_error(t.span, "interface のメソッドは公開する必要がある");
                    }
                    break;
                case TokenKind::KwConst:
                    duplicate = std::exchange(is_const, true);
                    break;
                case TokenKind::KwStatic:
                    duplicate = std::exchange(modifiers.is_static, true);
                    break;
                case TokenKind::KwUnsafe:
                    duplicate = std::exchange(modifiers.is_unsafe, true);
                    break;
                case TokenKind::KwVirtual:
                    duplicate = std::exchange(modifiers.is_virtual, true);
                    break;
                case TokenKind::KwOverride:
                    duplicate = std::exchange(modifiers.is_override, true);
                    break;
                default:
                    break;
            }
            if (duplicate) {
                modern_error(t.span, "メソッドの修飾子が重複している");
            }
        }
        if (modifiers.is_static && (is_const || modifiers.is_virtual || modifiers.is_override)) {
            modern_error(method.tokens.front().span,
                         "static メソッドには const、virtual、override を付けられない");
        }
        if (modifiers.is_virtual && modifiers.is_override) {
            modern_error(method.tokens.front().span, "virtual と override は同時に指定できない");
        }
        if (parser.at(TokenKind::Identifier)) {
            if (grouped || requirement || method.in_record || is_const || modifiers.is_static ||
                modifiers.is_virtual || modifiers.is_override || modifiers.is_unsafe) {
                modern_error(parser.peek().span, "init と drop は通常の impl だけに宣言できる");
                return nullptr;
            }
            auto* fn = parser.modern_special(owner, begin, modifiers, access_written);
            if (fn != nullptr && !parser.at(TokenKind::Eof)) {
                modern_error(parser.peek().span, "特殊メソッドの後に余分な記述がある");
            }
            return fn;
        }
        if (!parser.eat(TokenKind::KwFn) || !parser.at(TokenKind::Identifier)) {
            modern_error(parser.peek().span, "fn の後にメソッド名が必要");
            return nullptr;
        }
        ast::Identifier name = parser.identifier(parser.advance());
        if (name.name == "operator") {
            const auto op = overloadable_op(parser.peek().kind);
            if (op && parser.peek(1).is(TokenKind::LParen)) {
                name.span.end = parser.advance().span.end;
                name.name = text_of(name.span);
                modifiers.op = op;
            }
        }
        if (grouped) {
            if (modifiers.is_static || modifiers.is_virtual || modifiers.is_override || modifiers.op) {
                modern_error(name.span, "名前付き impl には通常のインスタンスメソッドだけを書ける");
                return nullptr;
            }
            name.name = arena_.copy(std::format("kirxGroup{}_{}_{}", method.group.name.size(),
                                                method.group.name, name.name));
        }
        const auto type_params = parser.parse_type_params();
        if (!parser.at(TokenKind::LParen)) {
            modern_error(parser.peek().span, "メソッド名の後に引数リストが必要");
            return nullptr;
        }
        auto* parsed = parser.parse_function_rest(begin, nullptr, name, modifiers, type_params);
        if (!parser.at(TokenKind::Eof)) {
            modern_error(parser.peek().span, "メソッド宣言の後に余分なトークンがある");
        }
        if (parsed == nullptr) {
            return nullptr;
        }
        if (is_const) {
            auto final_modifiers = parsed->modifiers();
            final_modifiers.is_const = true;
            parsed = arena_.make<ast::FunctionDecl>(parsed->span(), parsed->return_type(),
                parsed->name(), arena_.copy(parsed->params()), parsed->body(), final_modifiers,
                arena_.copy(parsed->type_params()));
        }
        if (grouped) {
            arena_.syntax.generated_methods.insert(parsed);
        }
        return parsed;
    }

    static bool modern_super_first(const ast::Stmt* stmt) {
        const auto* expression = ast::dyn_cast<ast::ExprStmt>(stmt);
        if (expression == nullptr) {
            return false;
        }
        const auto* call = ast::dyn_cast<ast::CallExpr>(expression->expr());
        return call != nullptr && ast::isa<ast::SuperExpr>(*call->callee());
    }

    void modern_initializers(std::vector<ast::FieldDecl>& fields,
                             std::vector<ast::FunctionDecl*>& functions) {
        const auto& entries = arena_.syntax.direct_inits;
        const bool has_direct = std::any_of(entries.begin(), entries.end(), [&](const auto& entry) {
            return !entry.fields.empty() &&
                   std::find(functions.begin(), functions.end(), entry.constructor) != functions.end();
        });
        if (!has_direct) {
            return;
        }
        // 全コンストラクタで非 static フィールドを宣言順に展開する。
        for (auto*& fn : functions) {
            if (fn->function_kind() != ast::FunctionKind::Constructor || fn->body() == nullptr) {
                continue;
            }
            const auto init = std::find_if(entries.begin(), entries.end(),
                [&](const auto& entry) { return entry.constructor == fn; });
            const auto original = fn->body()->stmts();
            std::vector<ast::Stmt*> statements;
            std::size_t first = 0;
            if (!original.empty() && modern_super_first(original.front())) {
                statements.push_back(original.front());
                first = 1;
            }
            for (const auto& field : fields) {
                if (field.is_static) {
                    continue;
                }
                ast::Expr* value = field.default_value;
                auto target_name = field.name;
                if (init != entries.end()) {
                    const auto it = std::find_if(init->fields.begin(), init->fields.end(),
                        [&](const auto& n) { return n.name == field.name.name; });
                    if (it != init->fields.end()) {
                        value = arena_.make<ast::NameExpr>(*it);
                        target_name = *it;
                    }
                }
                if (value == nullptr) {
                    continue;
                }
                const auto where = target_name.span;
                auto* self = arena_.make<ast::ThisExpr>(where);
                auto* target = arena_.make<ast::MemberExpr>(where, self, target_name);
                auto* assign = arena_.make<ast::AssignExpr>(where, ast::AssignOp::Assign,
                                                           target, value);
                statements.push_back(arena_.make<ast::ExprStmt>(where, assign));
            }
            for (auto* stmt : original.subspan(first)) {
                statements.push_back(stmt);
            }
            auto* body = arena_.make<ast::BlockStmt>(fn->body()->span(), arena_.copy(statements));
            fn = arena_.make<ast::FunctionDecl>(fn->span(), fn->return_type(), fn->name(),
                arena_.copy(fn->params()), body, fn->modifiers(), arena_.copy(fn->type_params()));
        }
        for (auto& field : fields) {
            if (!field.is_static) {
                field.default_value = nullptr;
            }
        }
    }

    void modern_attach(ast::File& result, const std::vector<ModernMethod>& methods) {
        std::unordered_map<std::string_view, std::vector<const ModernMethod*>> by_owner;
        for (const auto& method : methods) {
            by_owner[method.owner.name].push_back(&method);
        }
        std::vector<ast::Decl*> generated;
        for (auto*& decl : result.decls) {
            if (decl == nullptr || !ast::isa<ast::StructDecl>(*decl)) {
                continue;
            }
            auto* st = static_cast<ast::StructDecl*>(decl);
            const auto found = by_owner.find(st->name().name);
            if (found == by_owner.end()) {
                continue;
            }
            std::vector<ast::FunctionDecl*> functions(st->methods().begin(), st->methods().end());
            std::vector<ast::FieldDecl> fields(st->fields().begin(), st->fields().end());
            std::vector<ast::Identifier> bases(st->bases().begin(), st->bases().end());
            for (const auto* method : found->second) {
                if (!method->in_record && (st->is_interface() || st->extern_cpp() != nullptr)) {
                    if (method->tokens.empty()) {
                        modern_error(method->owner.span, "この型には impl を追加できない");
                    }
                    continue;
                }
                if (!method->in_record) {
                    const auto params = st->type_params();
                    bool valid = params.size() == method->type_params.size();
                    for (std::size_t i = 0; valid && i < params.size(); ++i) {
                        valid = params.subspan(i, 1).front().name.name == method->type_params.at(i).name;
                    }
                    if (!valid) {
                        if (method->tokens.empty()) {
                            modern_error(method->owner.span,
                                         "impl の型引数は宣言と同じ名前と順序で書く");
                        }
                        continue;
                    }
                }
                if (method->tokens.empty()) {
                    if (!method->group.name.empty()) {
                        arena_.syntax.groups.push_back({st->name(), method->group});
                    }
                    if (!method->interface_name.name.empty()) {
                        const auto name = method->interface_name.name;
                        const bool exists = std::any_of(bases.begin(), bases.end(),
                            [name](const ast::Identifier& base) { return base.name == name; });
                        if (exists) {
                            modern_error(method->interface_name.span,
                                         "同じ interface の実装が重複している");
                        } else {
                            bases.push_back(method->interface_name);
                            arena_.syntax.interface_bases.insert(
                                ast::ModernSyntax::location(method->interface_name.span));
                        }
                    }
                    continue;
                }
                if (auto* fn = method->parser->modern_parse_method(*method, *st)) {
                    if (!st->type_params().empty() && !st->is_class() &&
                        arena_.syntax.generated_methods.contains(fn) &&
                        fn->name().name.starts_with("kirxModernInit_")) {
                        generated.push_back(fn);
                    } else {
                        functions.push_back(fn);
                    }
                }
            }
            if (st->is_class()) {
                modern_initializers(fields, functions);
            }
            for (const auto* fn : functions) {
                if (arena_.syntax.generated_methods.contains(fn)) {
                    continue;
                }
                for (const auto* other : functions) {
                    if (arena_.syntax.generated_methods.contains(other) &&
                        fn->name().name == other->name().name) {
                        modern_error(fn->name().span, "展開されたメソッドと名前が衝突している");
                        break;
                    }
                }
            }
            auto* combined = arena_.make<ast::StructDecl>(
                st->span(), st->name(), arena_.copy(fields), arena_.copy(functions),
                st->record_kind(), arena_.copy(bases), arena_.copy(st->type_params()),
                st->is_unique(), st->is_shared());
            if (st->is_public()) {
                combined->set_public();
            }
            if (st->extern_cpp() != nullptr) {
                combined->set_extern_cpp(st->extern_cpp());
            }
            decl = combined;
            by_owner.erase(found);
        }
        if (!generated.empty()) {
            std::vector<ast::Decl*> declarations(result.decls.begin(), result.decls.end());
            declarations.insert(declarations.end(), generated.begin(), generated.end());
            result.decls = arena_.copy(declarations);
        }
        for (const auto& [name, pending] : by_owner) {
            if (!pending.empty() && !arena_.syntax.formatting) {
                modern_error(pending.front()->owner.span,
                             std::format("impl の対象 `{}` がこのモジュールに宣言されていない", name));
            }
        }
    }
