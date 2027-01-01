#pragma once

// LSP のドキュメントシンボル。意味解析の成否にかかわらず AST から作る。
// 型の外にある impl のメソッドは、記述されたファイルのトップレベルに置く。

#include "ast/ast.hpp"
#include "source/source_manager.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace kirx::lsp {

enum class SymbolKind : std::uint8_t {
    Class = 5,
    Method = 6,
    Field = 8,
    Constructor = 9,
    Enum = 10,
    Interface = 11,
    Function = 12,
    Constant = 14,
    EnumMember = 22,
    Struct = 23,
};

struct DocumentSymbol {
    std::string name;
    std::string detail;
    SymbolKind kind = SymbolKind::Function;
    source::Span range;
    source::Span selection;
    std::vector<DocumentSymbol> children;
};

// 親モジュールの AST から target に書かれた宣言だけを抽出する。
[[nodiscard]] std::vector<DocumentSymbol> document_symbols(const ast::File& file,
                                                           std::string_view text,
                                                           source::FileId target);

[[nodiscard]] inline std::vector<DocumentSymbol> document_symbols(const ast::File& file,
                                                                  std::string_view text) {
    return document_symbols(file, text, file.file);
}

} // namespace kirx::lsp
