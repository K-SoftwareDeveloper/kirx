#pragma once

#include "ast/ast.hpp"
#include "source/source_manager.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace kirx::ast {

// 構文の展開に必要な情報を AST と同じ Arena に保持する。
struct ModernSyntax {
    using Location = std::pair<source::FileId, std::uint32_t>;
    static Location location(source::Span span) { return {span.file, span.begin}; }

    struct Group {
        Identifier owner;
        Identifier name;
    };
    struct Alias {
        Identifier* physical;
        Identifier visible;
    };
    struct DirectInit {
        FunctionDecl* constructor;
        std::vector<Identifier> fields;
    };
    struct ImportView {
        Identifier visible;
        std::span<Identifier> selected;
        bool has_names = false;
    };
    struct GenericFactory {
        Identifier owner;
        FunctionDecl* function;
        bool accessible;
    };

    std::vector<Group> groups;
    std::vector<Alias> aliases;
    std::vector<DirectInit> direct_inits;
    std::set<Location> factories;
    std::map<Location, std::string_view> generic_factories;
    std::vector<GenericFactory> generic_functions;
    std::map<source::FileId, source::FileId> part_owners;
    std::map<Location, ImportView> import_views;
    std::set<Location> scopes;
    std::set<Location> interface_bases;
    std::vector<CallExpr*> calls;
    std::vector<MemberExpr*> members;
    std::vector<StructLiteralExpr*> literals;
    std::vector<NameExpr*> names;
    std::set<const MemberExpr*> expanded;
    std::set<const NameExpr*> expanded_names;
    std::set<const StructLiteralExpr*> generated_literals;
    std::set<const FunctionDecl*> generated_methods;
    bool formatting = false;

    std::function<const source::SourceFile*(const source::SourceFile&, Identifier)> load_part;

    [[nodiscard]] source::FileId owner_file(source::FileId file) const {
        const auto found = part_owners.find(file);
        return found == part_owners.end() ? file : found->second;
    }

    [[nodiscard]] bool import_visible(const ImportDecl& declaration,
                                      source::FileId file) const {
        return declaration.span.file == file || declaration.span.file == owner_file(file);
    }

    template <class T>
    void observe(T* node) {
        if constexpr (std::is_same_v<T, CallExpr>) {
            calls.push_back(node);
        } else if constexpr (std::is_same_v<T, MemberExpr>) {
            members.push_back(node);
        } else if constexpr (std::is_same_v<T, StructLiteralExpr>) {
            literals.push_back(node);
        } else if constexpr (std::is_same_v<T, NameExpr>) {
            names.push_back(node);
        }
    }
};

} // namespace kirx::ast
