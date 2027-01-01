// driver::analyze_program から利用する新構文の名前解決。
using ModernLocation = ast::ModernSyntax::Location;

ModernLocation modern_location(source::Span span) {
    return ast::ModernSyntax::location(span);
}

bool modern_group(const ast::ModernSyntax& syntax, const sema::Struct* owner,
                  std::string_view name) {
    for (const auto* st = owner; st != nullptr; st = st->base()) {
        const auto key = modern_location(st->decl().name().span);
        for (const auto& group : syntax.groups) {
            if (modern_location(group.owner.span) == key && group.name.name == name) {
                return true;
            }
        }
    }
    return false;
}

void modern_diagnostic(diag::DiagnosticEngine& diagnostics, source::Span span,
                       std::string message) {
    diagnostics.report(diag::Diagnostic::error(diag::Code::UnsupportedSyntax, std::move(message))
                           .primary(span));
}

// 選択読み込みした型の初期化関数も同じモジュールから解決する。
// ソースに書かれた import の一覧は import_views に保存されている。
void modern_factory_imports(std::span<const sema::ModuleInput> modules, ast::Arena& arena) {
    const auto& syntax = arena.syntax;
    if (syntax.generic_functions.empty()) {
        return;
    }
    for (const auto& module : modules) {
        if (module.file == nullptr) {
            continue;
        }
        const auto imports = module.file->imports;
        for (std::size_t i = 0; i < imports.size() && i < module.imports.size(); ++i) {
            auto& import = imports.subspan(i, 1).front();
            const auto target = module.imports.at(i).module;
            if (!import.has_names || !target || *target >= modules.size()) {
                continue;
            }
            const auto* source = modules.subspan(*target, 1).front().file;
            if (source == nullptr) {
                continue;
            }
            std::vector<ast::Identifier> names(import.names.begin(), import.names.end());
            for (const auto& factory : syntax.generic_functions) {
                if (!factory.accessible || factory.owner.span.file != source->file ||
                    !factory.function->is_public()) {
                    continue;
                }
                for (const auto& name : import.names) {
                    if (name.name != factory.owner.name) {
                        continue;
                    }
                    const auto generated = factory.function->name().name;
                    bool present = false;
                    for (const auto& existing : names) {
                        present = present || existing.name == generated;
                    }
                    if (!present) {
                        names.push_back({.name = generated, .span = name.span});
                    }
                }
            }
            if (names.size() != import.names.size()) {
                import.names = arena.copy(names);
            }
        }
    }
}

bool expand_modern_calls(ast::Arena& arena, const sema::Analysis& analysis) {
    auto& syntax = arena.syntax;
    bool changed = false;
    for (auto* call : syntax.calls) {
        if (auto* name = ast::dyn_cast<ast::NameExpr>(call->callee())) {
            if (syntax.expanded_names.contains(name)) {
                continue;
            }
            const auto symbol = analysis.symbol_of(*name);
            if (!symbol) {
                continue;
            }
            const auto* owner = std::get_if<const sema::Struct*>(&*symbol);
            if (owner == nullptr || *owner == nullptr || (*owner)->is_class()) {
                continue;
            }
            const auto key = modern_location((*owner)->decl().name().span);
            if (!syntax.factories.contains(key)) {
                continue;
            }
            const auto generic = syntax.generic_factories.find(key);
            if (generic != syntax.generic_factories.end()) {
                auto replacement = name->name();
                const auto dot = replacement.name.rfind('.');
                replacement.name = dot == std::string_view::npos ? generic->second
                    : arena.copy(std::format("{}{}", replacement.name.substr(0, dot + 1),
                                             generic->second));
                const auto type_args = name->type_args();
                const auto span = name->span();
                *name = ast::NameExpr(replacement, type_args, span);
                syntax.expanded_names.insert(name);
                changed = true;
                continue;
            }
            ast::Identifier factory{.name = "kirxModernInit", .span = name->name().span};
            auto* member = arena.make<ast::MemberExpr>(name->span(), name, factory);
            syntax.expanded.insert(member);
            std::vector<ast::Expr*> args(call->args().begin(), call->args().end());
            std::vector<ast::Identifier> labels;
            if (call->has_named_args()) {
                for (std::size_t i = 0; i < args.size(); ++i) {
                    const auto* label = call->arg_name(i);
                    labels.push_back(label == nullptr ? ast::Identifier{} : *label);
                }
            }
            *call = ast::CallExpr(call->span(), member, arena.copy(args), arena.copy(labels));
            changed = true;
            continue;
        }
        auto* outer = ast::dyn_cast<ast::MemberExpr>(call->callee());
        if (outer == nullptr || syntax.expanded.contains(outer) || outer->is_optional()) {
            continue;
        }
        auto* group = ast::dyn_cast<ast::MemberExpr>(outer->object());
        if (group == nullptr || syntax.scopes.contains(modern_location(group->member().span)) ||
            syntax.scopes.contains(modern_location(outer->member().span))) {
            continue;
        }
        auto receiver = analysis.type_of(*group->object());
        if (!receiver) {
            continue;
        }
        if (receiver->is_optional()) {
            if (!group->is_optional()) {
                continue;
            }
            receiver = receiver->element();
        }
        if (!modern_group(syntax, receiver->as_struct(), group->member().name)) {
            continue;
        }
        auto name = outer->member();
        name.name = arena.copy(std::format("kirxGroup{}_{}_{}", group->member().name.size(),
                                          group->member().name, name.name));
        *outer = ast::MemberExpr(outer->span(), group->object(), name, group->is_optional());
        syntax.expanded.insert(outer);
        changed = true;
    }
    return changed;
}

bool modern_inside_owner(const ast::ModernSyntax& syntax, const ast::StructDecl& owner,
                         source::Span use) {
    const auto contains = [use](source::Span span) {
        return span.file == use.file && span.begin <= use.begin && use.end <= span.end;
    };
    for (const auto* method : owner.methods()) {
        if (method != nullptr && contains(method->span())) {
            return true;
        }
    }
    for (const auto& factory : syntax.generic_functions) {
        if (modern_location(factory.owner.span) == modern_location(owner.name().span) &&
            contains(factory.function->span())) {
            return true;
        }
    }
    return false;
}

void check_modern_syntax(const ast::ModernSyntax& syntax, const sema::Analysis& analysis,
                         diag::DiagnosticEngine& diagnostics) {
    for (const auto& owner : analysis.structs()) {
        const auto key = modern_location(owner->decl().name().span);
        for (const auto& group : syntax.groups) {
            if (modern_location(group.owner.span) == key) {
                if (owner->find_member(group.name.name)) {
                    modern_diagnostic(diagnostics, group.name.span,
                        "グループ名が既存のフィールドまたはメソッドと重複している");
                }
                if (modern_group(syntax, owner->base(), group.name.name)) {
                    modern_diagnostic(diagnostics, group.name.span,
                        "基底クラスのグループを再定義することはできない");
                }
            }
        }
        if (owner->base() != nullptr) {
            for (const auto& field : owner->decl().fields()) {
                if (modern_group(syntax, owner->base(), field.name.name)) {
                    modern_diagnostic(diagnostics, field.name.span,
                                      "継承したグループと同名のフィールドは宣言できない");
                }
            }
            for (const auto* method : owner->decl().methods()) {
                if (modern_group(syntax, owner->base(), method->name().name)) {
                    modern_diagnostic(diagnostics, method->name().span,
                                      "継承したグループと同名のメソッドは宣言できない");
                }
            }
            for (const auto& base : owner->decl().bases()) {
                if (!syntax.interface_bases.contains(modern_location(base.span))) {
                    continue;
                }
                const auto dot = base.name.rfind('.');
                const auto simple = dot == std::string_view::npos ? base.name : base.name.substr(dot + 1);
                if (owner->base()->name() == simple) {
                    modern_diagnostic(diagnostics, base.span,
                                      "impl as の対象には interface を指定する");
                }
            }
        }
    }
    for (const auto* member : syntax.members) {
        const auto target = analysis.member_of(*member);
        if (target && !syntax.expanded.contains(member)) {
            if (const auto* method = std::get_if<const sema::Function*>(&*target)) {
                if (syntax.generated_methods.contains(&(*method)->decl())) {
                    modern_diagnostic(diagnostics, member->member().span,
                        "内部メソッドを直接呼び出すことはできない");
                }
            }
        }
        if (!syntax.scopes.contains(modern_location(member->member().span)) ||
            syntax.expanded.contains(member)) {
            continue;
        }
        bool is_static = false;
        if (target) {
            is_static = std::visit([](const auto* value) { return value->is_static(); }, *target);
        }
        if (is_static || analysis.enum_case_of(*member) != nullptr) {
            continue;
        }
        if (const auto* name = ast::dyn_cast<ast::NameExpr>(member->object())) {
            const auto symbol = analysis.symbol_of(*name);
            if (symbol && (std::holds_alternative<const sema::Struct*>(*symbol) ||
                           std::holds_alternative<const sema::Enum*>(*symbol))) {
                continue;
            }
        }
        const auto receiver = analysis.type_of(*member->object());
        if (receiver && !receiver->is_error()) {
            modern_diagnostic(diagnostics, member->member().span,
                std::format("値のメンバは `.{}` と書く", member->member().name));
        }
    }
    for (const auto* name : syntax.names) {
        const auto symbol = analysis.symbol_of(*name);
        if (!symbol) {
            continue;
        }
        const auto* method = std::get_if<const sema::Function*>(&*symbol);
        if (method == nullptr || !syntax.generated_methods.contains(&(*method)->decl())) {
            continue;
        }
        if (!syntax.expanded_names.contains(name)) {
            modern_diagnostic(diagnostics, name->span(), "内部メソッドは直接参照できない");
            continue;
        }
        for (const auto& factory : syntax.generic_functions) {
            if (factory.function != &(*method)->decl() || factory.accessible) {
                continue;
            }
            for (const auto& owner : analysis.structs()) {
                if (modern_location(owner->decl().name().span) == modern_location(factory.owner.span) &&
                    !modern_inside_owner(syntax, owner->decl(), name->span())) {
                    modern_diagnostic(diagnostics, name->span(), "この init は非公開である");
                }
            }
        }
    }
    for (const auto* literal : syntax.literals) {
        if (syntax.generated_literals.contains(literal)) {
            continue;
        }
        const auto type = analysis.type_of(*literal);
        if (!type || type->as_struct() == nullptr) {
            continue;
        }
        const auto* st = type->as_struct();
        if (syntax.factories.contains(modern_location(st->decl().name().span)) &&
            !modern_inside_owner(syntax, st->decl(), literal->span())) {
            modern_diagnostic(diagnostics, literal->span(),
                "init を持つ struct は外部から型名と丸括弧で初期化する");
        }
    }
}

sema::Analysis analyze_modern(std::span<const sema::ModuleInput> modules, ast::Arena& arena,
                              diag::DiagnosticEngine& diagnostics) {
    auto& syntax = arena.syntax;
    // ImportTarget の物理パス解決後にソース上の名前へ切り替える。
    for (const auto& alias : syntax.aliases) {
        *alias.physical = alias.visible;
    }
    modern_factory_imports(modules, arena);
    if ((!syntax.groups.empty() || !syntax.factories.empty()) && !diagnostics.has_errors()) {
        const auto limit = syntax.calls.size();
        for (std::size_t i = 0; i < limit; ++i) {
            diag::DiagnosticEngine temporary;
            const auto probe = sema::analyze(modules, temporary);
            if (!expand_modern_calls(arena, probe)) {
                break;
            }
        }
    }
    auto result = sema::analyze(modules, diagnostics);
    if (!diagnostics.has_errors()) {
        check_modern_syntax(syntax, result, diagnostics);
    }
    return result;
}
