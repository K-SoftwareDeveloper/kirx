    // import の物理パスと、ソースで参照する名前を分離する。
    std::vector<Token> modern_import_tokens(
        const std::vector<Token>& input,
        std::unordered_map<std::uint32_t, ast::Identifier>& aliases) {
        std::vector<Token> out;
        out.reserve(input.size());
        std::size_t i = 0;
        while (i < input.size() && input.at(i).is(TokenKind::KwImport)) {
            const auto key = input.at(i).span.begin;
            bool selected = false;
            bool cpp = false;
            out.push_back(input.at(i++));
            while (i < input.size() && !input.at(i).is(TokenKind::Eof) &&
                   !input.at(i).is(TokenKind::Semicolon)) {
                const auto& token = input.at(i);
                selected = selected || token.is(TokenKind::LBrace);
                cpp = cpp || token.is(TokenKind::StringLiteral);
                if (!selected && !cpp && token.is(TokenKind::Identifier) && text(token) == "as" &&
                    i > 0 && input.at(i - 1).is(TokenKind::Identifier) &&
                    i + 1 < input.size() && input.at(i + 1).is(TokenKind::Identifier)) {
                    if (aliases.contains(key) || i + 2 >= input.size() ||
                        !input.at(i + 2).is(TokenKind::Semicolon)) {
                        modern_error(token.span, "import の別名の後には `;` が必要");
                    }
                    aliases.insert_or_assign(key, identifier(input.at(i + 1)));
                    i += 2;
                    continue;
                }
                out.push_back(token);
                ++i;
            }
            if (i < input.size() && input.at(i).is(TokenKind::Semicolon)) {
                out.push_back(input.at(i++));
            }
        }
        while (i < input.size()) {
            out.push_back(input.at(i++));
        }
        return out;
    }

    // 構成ファイルで選択した名前は、この Parser だけが修飾する。
    // 親の ImportDecl に選択名を登録すると、兄弟の impl にも見えてしまう。
    std::unordered_map<std::string_view, std::string_view> modern_selected_;

    void modern_read_imports(std::vector<ast::ImportDecl>& imports,
                             std::vector<ast::CppInclude>& includes,
                             ModernAliases& visible,
                             const std::unordered_map<std::uint32_t, ast::Identifier>& aliases,
                             bool part) {
        while (at(TokenKind::KwImport)) {
            const auto key = peek().span.begin;
            if (at_cpp_import()) {
                if (const auto include = parse_cpp_import()) {
                    if (part) {
                        modern_error(include->span, "構成ファイルには C++ ヘッダを取り込めない");
                    } else {
                        includes.push_back(*include);
                    }
                }
                continue;
            }
            auto import = parse_import();
            if (import.path.empty()) {
                imports.push_back(import);
                continue;
            }
            const auto alias = aliases.find(key);
            const auto local = alias == aliases.end() ? import.path.back() : alias->second;
            const bool standard = import.path.front().name == "std";
            auto binding = local;
            if (standard) {
                binding = import.path.back();
            } else if (part) {
                binding.name = arena_.copy(std::format("kirxPart{}_{}_{}",
                    static_cast<std::uint32_t>(file_.id()), key, local.name));
            }
            arena_.syntax.import_views.insert_or_assign(
                ast::ModernSyntax::location(import.span),
                ast::ModernSyntax::ImportView{local, import.names, import.has_names});
            if (import.has_names) {
                if (!part) {
                    imports.push_back(import);
                    continue;
                }
                if (standard && (binding.name == "string" || binding.name == "thread")) {
                    modern_error(import.path_span, "この標準モジュールは選択読み込みできない");
                }
                for (const auto& name : import.names) {
                    if (visible.contains(name.name) ||
                        !modern_selected_.emplace(name.name, arena_.copy(
                            std::format("{}.{}", binding.name, name.name))).second) {
                        modern_error(name.span, "選択読み込みの名前が重複している");
                    }
                }
                import.has_names = false;
                import.names = {};
            } else {
                if (alias != aliases.end() && local.name == "std" && !standard) {
                    modern_error(local.span, "std は標準モジュールの名前として予約されている");
                }
                if (modern_selected_.contains(local.name) ||
                    !visible.emplace(local.name, binding.name).second) {
                    modern_error(local.span, "モジュールの名前または別名が重複している");
                }
            }
            if (!standard && binding.name != import.path.back().name) {
                arena_.syntax.aliases.push_back({&import.path.back(), binding});
            }
            imports.push_back(import);
        }
    }

    std::vector<Token> modern_qualified(const ModernAliases& aliases) {
        std::vector<Token> out;
        const auto input = tokens_.subspan(pos_);
        out.reserve(input.size());
        for (std::size_t i = 0; i < input.size(); ++i) {
            const auto& token = input.subspan(i, 1).front();
            const auto previous = i == 0 ? TokenKind::Eof : input.subspan(i - 1, 1).front().kind;
            const bool after_dot = previous == TokenKind::Dot || previous == TokenKind::QuestionDot;
            const auto next = i + 1 < input.size() ? input.subspan(i + 1, 1).front().kind
                                                   : TokenKind::Eof;
            if (token.is(TokenKind::Identifier) && !after_dot && i + 2 < input.size() &&
                next == TokenKind::Dot && input.subspan(i + 2, 1).front().is(TokenKind::Identifier)) {
                const auto found = aliases.find(text(token));
                if (found != aliases.end()) {
                    const auto& member = input.subspan(i + 2, 1).front();
                    Token joined = token;
                    joined.span.end = member.span.end;
                    qualified_.insert_or_assign(joined.span.begin,
                        arena_.copy(std::format("{}.{}", found->second, text(member))));
                    out.push_back(joined);
                    i += 2;
                    continue;
                }
            }
            if (token.is(TokenKind::Identifier) && !after_dot && previous != TokenKind::KwFn &&
                next != TokenKind::Colon && !modern_selected_.empty()) {
                const auto selected = modern_selected_.find(text(token));
                if (selected != modern_selected_.end()) {
                    qualified_.insert_or_assign(token.span.begin, selected->second);
                }
            }
            out.push_back(token);
        }
        return out;
    }

    std::vector<ast::Identifier> modern_parts(bool nested) {
        std::vector<ast::Identifier> parts;
        while (at(TokenKind::Identifier) && text(peek()) == "part" &&
               peek(1).is(TokenKind::StringLiteral)) {
            const auto start = advance().span;
            const auto path = advance();
            const auto decoded = decode_simple_string(text(path));
            if (nested) {
                modern_error(start, "構成ファイルからさらに part を読み込むことはできない");
            } else if (decoded.empty() || decoded.find('\0') != std::string::npos) {
                modern_error(path.span, "part のパスが正しくない");
            } else {
                parts.push_back({.name = arena_.copy(decoded), .span = path.span});
            }
            if (!eat(TokenKind::Semicolon)) {
                modern_error(peek().span, "part の末尾に `;` が必要");
                break;
            }
        }
        return parts;
    }

    void modern_part_file(std::vector<ast::ImportDecl>& imports,
                          std::vector<ast::CppInclude>& includes,
                          const ModernAliases& inherited,
                          std::vector<ModernMethod>& methods) {
        auto raw = modern_tokens();
        std::unordered_map<std::uint32_t, ast::Identifier> aliases;
        auto input = modern_import_tokens(raw, aliases);
        tokens_ = input;
        pos_ = 0;
        auto visible = inherited;
        modern_read_imports(imports, includes, visible, aliases, true);
        modern_parts(true);
        auto declarations = modern_qualified(visible);
        std::vector<ModernMethod> local;
        const auto ordinary = modern_collect(declarations, local);
        if (ordinary.size() != 1 || !ordinary.front().is(TokenKind::Eof) ||
            std::any_of(local.begin(), local.end(), [](const auto& m) { return m.in_record; })) {
            modern_error(ordinary.empty() ? file_span_for_part() : ordinary.front().span,
                         "構成ファイルには import と impl だけを書ける");
            return;
        }
        for (auto& method : local) {
            methods.push_back(std::move(method));
        }
    }

    Span file_span_for_part() const {
        return Span{.file = file_.id(), .begin = 0, .end = 0};
    }

    ast::File parse_file() {
        auto raw = modern_tokens();
        std::unordered_map<std::uint32_t, ast::Identifier> aliases;
        auto input = modern_import_tokens(raw, aliases);
        tokens_ = input;
        pos_ = 0;
        std::vector<ast::ImportDecl> imports;
        std::vector<ast::CppInclude> includes;
        ModernAliases visible;
        modern_read_imports(imports, includes, visible, aliases, false);
        const auto parts = modern_parts(false);
        auto declarations = modern_qualified(visible);
        std::vector<ModernMethod> methods;
        auto ordinary = modern_collect(declarations, methods);
        ordinary = modern_self(ordinary);
        modern_lambdas(ordinary);
        std::vector<std::unique_ptr<Parser>> part_parsers;
        for (const auto& path : parts) {
            if (!arena_.syntax.load_part) {
                continue;
            }
            const auto* source = arena_.syntax.load_part(file_, path);
            if (source == nullptr) {
                continue;
            }
            if (!arena_.syntax.part_owners.emplace(source->id(), file_.id()).second) {
                modern_error(path.span, "構成ファイルは一度だけ読み込める");
                continue;
            }
            const auto tokens = lexer::tokenize(*source, diagnostics_);
            auto parser = std::make_unique<Parser>(*source, tokens, arena_, diagnostics_);
            parser->modern_part_file(imports, includes, visible, methods);
            part_parsers.push_back(std::move(parser));
        }
        tokens_ = ordinary;
        pos_ = 0;
        auto result = parse_declarations(imports, includes);
        if (!methods.empty()) {
            modern_attach(result, methods);
        }
        return result;
    }
