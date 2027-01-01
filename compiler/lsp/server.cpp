#include "lsp/server.hpp"

#include "diag/diagnostic.hpp"
#include "format/format.hpp"
#include "i18n/i18n.hpp"
#include "lexer/token.hpp"
#include "lsp/completion.hpp"
#include "lsp/hover.hpp"
#include "lsp/index.hpp"
#include "lsp/json_rpc.hpp"
#include "lsp/position.hpp"
#include "lsp/symbols.hpp"
#include "lsp/uri.hpp"
#include "source/source_manager.hpp"

#include <kirx/version.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <istream>
#include <map>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kirx::lsp {
namespace {

const Json* member(const Json& obj, const char* key) {
    if (!obj.is_object()) {
        return nullptr;
    }
    const auto it = obj.find(key);
    return it == obj.end() ? nullptr : &*it;
}

std::optional<std::string_view> string_member(const Json& obj, const char* key) {
    const Json* value = member(obj, key);
    if (value == nullptr || !value->is_string()) {
        return std::nullopt;
    }
    return std::string_view{value->get_ref<const std::string&>()};
}

std::optional<std::int64_t> integer_member(const Json& obj, const char* key) {
    const Json* value = member(obj, key);
    if (value == nullptr || !value->is_number_integer()) {
        return std::nullopt;
    }
    return value->get<std::int64_t>();
}

std::optional<std::uint32_t> uint32_member(const Json& obj, const char* key) {
    const auto value = integer_member(obj, key);
    if (!value || !std::in_range<std::uint32_t>(*value)) {
        return std::nullopt;
    }
    return static_cast<std::uint32_t>(*value);
}

std::optional<Position> position_member(const Json& obj, const char* key) {
    const Json* value = member(obj, key);
    if (value == nullptr) {
        return std::nullopt;
    }
    const auto line = uint32_member(*value, "line");
    const auto character = uint32_member(*value, "character");
    if (!line || !character) {
        return std::nullopt;
    }
    return Position{.line = *line, .character = *character};
}

bool completion_context_supported(const Json& params) {
    const Json* value = &params;
    for (const char* key : {"capabilities", "textDocument", "completion", "contextSupport"}) {
        value = member(*value, key);
        if (value == nullptr) {
            return false;
        }
    }
    return value->is_boolean() && value->get<bool>();
}

Json response(const Json& id, Json result) {
    return Json::object({{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}});
}

Json error_response(const Json& id, ErrorCode code, std::string_view text) {
    Json error =
        Json::object({{"code", static_cast<std::int32_t>(code)}, {"message", std::string{text}}});
    return Json::object({{"jsonrpc", "2.0"}, {"id", id}, {"error", std::move(error)}});
}

Json publish_diagnostics(const std::string& uri, Json diagnostics) {
    return Json::object({
        {"jsonrpc", "2.0"},
        {"method", "textDocument/publishDiagnostics"},
        {"params", Json::object({{"uri", uri}, {"diagnostics", std::move(diagnostics)}})},
    });
}

Json position_json(Position position) {
    return Json::object({{"line", position.line}, {"character", position.character}});
}

Json range_json(const LineIndex& index, source::Span span, PositionEncoding encoding) {
    return Json::object({
        {"start", position_json(index.position(span.begin, encoding))},
        {"end", position_json(index.position(span.end, encoding))},
    });
}

struct PositionParams {
    std::string_view uri;
    Position position;
};

std::optional<PositionParams> position_params(const Json& params) {
    const Json* doc = member(params, "textDocument");
    const auto uri = doc != nullptr ? string_member(*doc, "uri") : std::nullopt;
    const auto position = position_member(params, "position");
    if (!uri || !position) {
        return std::nullopt;
    }
    return PositionParams{.uri = *uri, .position = *position};
}

class Locations {
public:
    Locations(const source::SourceManager& sources, PositionEncoding encoding)
        : sources_(sources), encoding_(encoding) {}

    std::string uri(source::FileId file) const { return file_uri(sources_.file(file)); }

    Json range(source::Span span) { return range_json(index(span.file), span, encoding_); }

    Json location(source::Span span) {
        return Json::object({{"uri", uri(span.file)}, {"range", range(span)}});
    }

private:
    const LineIndex& index(source::FileId file) {
        auto it = indexes_.find(file);
        if (it == indexes_.end()) {
            it = indexes_.emplace(file, LineIndex{sources_.file(file).text()}).first;
        }
        return it->second;
    }

    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
    const source::SourceManager& sources_;
    PositionEncoding encoding_;
    std::map<source::FileId, LineIndex> indexes_;
};

bool is_valid_name(std::string_view name) {
    if (name.empty() || (name.front() >= '0' && name.front() <= '9')) {
        return false;
    }
    const bool chars_ok = std::ranges::all_of(name, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '_';
    });
    return chars_ok && !lexer::keyword_kind(name);
}

Json document_symbol_json(const DocumentSymbol& symbol, Locations& locations) {
    Json item = Json::object({
        {"name", symbol.name},
        {"kind", static_cast<int>(symbol.kind)},
        {"range", locations.range(symbol.range)},
        {"selectionRange", locations.range(symbol.selection)},
    });
    if (!symbol.detail.empty()) {
        item.emplace("detail", symbol.detail);
    }
    if (!symbol.children.empty()) {
        Json children = Json::array();
        for (const DocumentSymbol& child : symbol.children) {
            children.push_back(document_symbol_json(child, locations));
        }
        item.emplace("children", std::move(children));
    }
    return item;
}

bool is_valid_id(const Json& id) {
    return id.is_number_integer() || id.is_string();
}

} // namespace

const Document* Server::document(std::string_view uri) const {
    const auto it = documents_.find(uri);
    return it == documents_.end() ? nullptr : &it->second;
}

std::vector<Json> Server::handle(const Json& message) {
    std::vector<Json> out;
    if (message.is_discarded()) {
        out.push_back(
            error_response(nullptr, ErrorCode::ParseError, i18n::tr("JSON として読めない")));
        return out;
    }
    const auto method = string_member(message, "method");
    const Json* id = member(message, "id");
    if (!method) {
        if (id == nullptr || !is_valid_id(*id)) {
            out.push_back(error_response(nullptr, ErrorCode::InvalidRequest,
                                         i18n::tr("method がないメッセージ")));
        }
        return out;
    }
    const Json* params_ptr = member(message, "params");
    const Json params = params_ptr != nullptr ? *params_ptr : Json::object();
    if (id == nullptr) {
        handle_notification(*method, params, out);
    } else if (!is_valid_id(*id)) {
        out.push_back(error_response(nullptr, ErrorCode::InvalidRequest,
                                     i18n::tr("id が数でも文字列でもない")));
    } else {
        handle_request(*id, *method, params, out);
    }
    return out;
}

void Server::handle_request(const Json& id, std::string_view method, const Json& params,
                            std::vector<Json>& out) {
    if (state_ == State::Uninitialized && method != "initialize") {
        out.push_back(error_response(id, ErrorCode::ServerNotInitialized,
                                     i18n::tr("initialize の前に要求を受け取った")));
        return;
    }
    if (state_ == State::ShuttingDown) {
        out.push_back(error_response(id, ErrorCode::InvalidRequest,
                                     i18n::tr("shutdown の後に要求を受け取った")));
        return;
    }
    if (method == "initialize") {
        if (state_ != State::Uninitialized) {
            out.push_back(
                error_response(id, ErrorCode::InvalidRequest, i18n::tr("initialize は 1 回だけ")));
            return;
        }
        out.push_back(response(id, initialize(params)));
        state_ = State::Running;
        return;
    }
    if (method == "shutdown") {
        state_ = State::ShuttingDown;
        shutdown_requested_ = true;
        out.push_back(response(id, nullptr));
        return;
    }
    if (method == "textDocument/hover") {
        out.push_back(hover(id, params));
        return;
    }
    if (method == "textDocument/formatting") {
        out.push_back(formatting(id, params));
        return;
    }
    if (method == "textDocument/definition") {
        out.push_back(definition(id, params));
        return;
    }
    if (method == "textDocument/references") {
        out.push_back(references(id, params));
        return;
    }
    if (method == "textDocument/documentHighlight") {
        out.push_back(document_highlight(id, params));
        return;
    }
    if (method == "textDocument/documentSymbol") {
        out.push_back(document_symbol(id, params));
        return;
    }
    if (method == "textDocument/prepareRename") {
        out.push_back(prepare_rename(id, params));
        return;
    }
    if (method == "textDocument/rename") {
        out.push_back(rename(id, params));
        return;
    }
    if (method == "textDocument/completion") {
        out.push_back(completion(id, params));
        return;
    }
    out.push_back(error_response(id, ErrorCode::MethodNotFound,
                                 i18n::tr("対応していない要求: ") + std::string{method}));
}

void Server::handle_notification(std::string_view method, const Json& params,
                                 std::vector<Json>& out) {
    if (method == "exit") {
        state_ = State::Exited;
        return;
    }
    if (state_ != State::Running) {
        return;
    }
    if (method == "textDocument/didOpen") {
        if (const std::string uri = did_open(params); !uri.empty()) {
            analyze(uri, false, out);
        }
    } else if (method == "textDocument/didChange") {
        if (const std::string uri = did_change(params); !uri.empty()) {
            analyze(uri, false, out);
        }
    } else if (method == "textDocument/didClose") {
        if (const std::string uri = did_close(params); !uri.empty()) {
            analyze(uri, true, out);
        }
    }
}

Json Server::initialize(const Json& params) {
    encoding_ = PositionEncoding::Utf16;
    const Json* general = member(params, "capabilities");
    general = general != nullptr ? member(*general, "general") : nullptr;
    const Json* encodings = general != nullptr ? member(*general, "positionEncodings") : nullptr;
    if (encodings != nullptr && encodings->is_array()) {
        for (const Json& e : *encodings) {
            if (e.is_string() && e.get_ref<const std::string&>() == "utf-8") {
                encoding_ = PositionEncoding::Utf8;
            }
        }
    }

    const Json sync = Json::object({
        {"openClose", true},
        {"change", 1},
    });
    // 型注釈や名前付き引数のコロンと自動補完を区別できる場合に登録する。
    Json triggers = Json::array({"."});
    if (completion_context_supported(params)) {
        triggers.push_back(":");
    }
    const Json capabilities = Json::object({
        {"positionEncoding", encoding_ == PositionEncoding::Utf8 ? "utf-8" : "utf-16"},
        {"textDocumentSync", sync},
        {"documentFormattingProvider", true},
        {"hoverProvider", true},
        {"definitionProvider", true},
        {"referencesProvider", true},
        {"documentHighlightProvider", true},
        {"documentSymbolProvider", true},
        {"renameProvider", Json::object({{"prepareProvider", true}})},
        {"completionProvider", Json::object({{"triggerCharacters", std::move(triggers)}})},
    });
    const Json server_info = Json::object({
        {"name", "kirx"},
        {"version", std::string{kirx::version}},
    });
    return Json::object({{"capabilities", capabilities}, {"serverInfo", server_info}});
}

std::string Server::did_open(const Json& params) {
    const Json* doc = member(params, "textDocument");
    if (doc == nullptr) {
        return {};
    }
    const auto uri = string_member(*doc, "uri");
    const auto text = string_member(*doc, "text");
    if (!uri || !text) {
        return {};
    }
    documents_.insert_or_assign(std::string{*uri},
                                Document{
                                    .text = std::string{*text},
                                    .version = integer_member(*doc, "version").value_or(0),
                                });
    return std::string{*uri};
}

std::string Server::did_change(const Json& params) {
    const Json* doc = member(params, "textDocument");
    const Json* changes = member(params, "contentChanges");
    if (doc == nullptr || changes == nullptr || !changes->is_array()) {
        return {};
    }
    const auto uri = string_member(*doc, "uri");
    if (!uri) {
        return {};
    }
    const auto it = documents_.find(*uri);
    if (it == documents_.end()) {
        return {};
    }
    Document& document = it->second;
    for (const Json& change : *changes) {
        const auto text = string_member(change, "text");
        if (!text) {
            continue;
        }
        const Json* range = member(change, "range");
        if (range == nullptr) {
            document.text = std::string{*text};
            continue;
        }
        const auto start = position_member(*range, "start");
        const auto end = position_member(*range, "end");
        if (!start || !end) {
            continue;
        }
        const LineIndex index{document.text};
        const std::uint32_t begin = index.offset(*start, encoding_);
        const std::uint32_t finish = index.offset(*end, encoding_);
        if (begin <= finish) {
            document.text.replace(begin, finish - begin, *text);
        }
    }
    if (const auto version = integer_member(*doc, "version")) {
        document.version = *version;
    }
    return std::string{*uri};
}

std::string Server::did_close(const Json& params) {
    const Json* doc = member(params, "textDocument");
    const auto uri = doc != nullptr ? string_member(*doc, "uri") : std::nullopt;
    if (!uri) {
        return {};
    }
    const auto it = documents_.find(*uri);
    if (it == documents_.end()) {
        return {};
    }
    documents_.erase(it);
    return std::string{*uri};
}

void Server::analyze(const std::string& uri, bool closed, std::vector<Json>& out) {
    const auto path = uri_to_path(uri);
    if (!path) {
        return;
    }
    std::map<std::filesystem::path, std::string> open;
    for (const auto& [doc_uri, doc] : documents_) {
        if (const auto doc_path = uri_to_path(doc_uri)) {
            open.emplace(*doc_path, doc.text);
        }
    }
    AnalysisResult result = analyzer_.analyze(*path, open, encoding_);
    std::set<std::string>& sent = published_[result.key];

    if (closed && result.key == std::filesystem::path{*path}.lexically_normal().string()) {
        for (const std::string& old : sent) {
            out.push_back(publish_diagnostics(old, Json::array()));
        }
        published_.erase(result.key);
        snapshots_.erase(result.key);
        return;
    }

    std::set<std::string> now;
    for (auto& [file_uri, items] : result.diagnostics) {
        now.insert(file_uri);
        out.push_back(publish_diagnostics(file_uri, std::move(items)));
    }
    for (const std::string& old : sent) {
        if (!now.contains(old)) {
            out.push_back(publish_diagnostics(old, Json::array()));
        }
    }
    sent = std::move(now);
    snapshots_.insert_or_assign(result.key, std::move(result.snapshot));
}

Json Server::formatting(const Json& id, const Json& params) {
    const Json* doc = member(params, "textDocument");
    const auto uri = doc != nullptr ? string_member(*doc, "uri") : std::nullopt;
    if (!uri) {
        return error_response(id, ErrorCode::InvalidParams, i18n::tr("textDocument.uri がない"));
    }
    const Document* document = this->document(*uri);
    if (document == nullptr) {
        return error_response(id, ErrorCode::InvalidParams,
                              i18n::tr("開いていないファイル: ") + std::string{*uri});
    }
    source::SourceManager sources;
    diag::DiagnosticEngine diagnostics;
    const auto file =
        sources.add_file(uri_to_path(*uri).value_or(std::string{*uri}), document->text);
    if (!file) {
        return response(id, nullptr);
    }
    const auto formatted = format::format_source(sources.file(*file), diagnostics);
    if (!formatted) {
        return response(id, nullptr);
    }
    if (*formatted == document->text) {
        return response(id, Json::array());
    }
    const LineIndex index{document->text};
    const Position end =
        index.position(static_cast<std::uint32_t>(document->text.size()), encoding_);
    const Json range = Json::object({
        {"start", Json::object({{"line", 0}, {"character", 0}})},
        {"end", Json::object({{"line", end.line}, {"character", end.character}})},
    });
    return response(id, Json::array({Json::object({{"range", range}, {"newText", *formatted}})}));
}

std::optional<Server::Located> Server::locate(std::string_view uri) const {
    const auto path = uri_to_path(uri);
    if (!path) {
        return std::nullopt;
    }
    const auto wanted = std::filesystem::path{*path}.lexically_normal();
    for (const auto& [key, snapshot] : snapshots_) {
        if (!snapshot.program || !snapshot.sources) {
            continue;
        }
        const auto find_file = [&](source::FileId id) -> const source::SourceFile* {
            const auto& file = snapshot.sources->file(id);
            return std::filesystem::path{file.path()}.lexically_normal() == wanted ? &file
                                                                                   : nullptr;
        };
        // part は独立したモジュールを持たず、親の AST に結合されている。
        for (const auto& part : snapshot.program->arena.syntax.part_owners) {
            if (const auto* file = find_file(part.first)) {
                return Located{.snapshot = &snapshot, .file = file};
            }
        }
        for (const auto& module : snapshot.program->modules) {
            if (module.file != nullptr) {
                if (const auto* file = find_file(module.file->file)) {
                    return Located{.snapshot = &snapshot, .file = file};
                }
            }
        }
    }
    return std::nullopt;
}

Json Server::hover(const Json& id, const Json& params) {
    const auto request = position_params(params);
    if (!request) {
        return error_response(id, ErrorCode::InvalidParams,
                              i18n::tr("textDocument.uri か position がない"));
    }
    const auto located = locate(request->uri);
    if (!located) {
        return response(id, nullptr);
    }
    const LineIndex index{located->file->text()};
    const auto info = lsp::hover(*located->snapshot->program, located->file->id(),
                                 index.offset(request->position, encoding_));
    if (!info) {
        return response(id, nullptr);
    }
    const Json contents = Json::object({{"kind", "markdown"}, {"value", info->markdown}});
    return response(id, Json::object({
                            {"contents", contents},
                            {"range", range_json(index, info->span, encoding_)},
                        }));
}

Json Server::definition(const Json& id, const Json& params) {
    const auto request = position_params(params);
    if (!request) {
        return error_response(id, ErrorCode::InvalidParams,
                              i18n::tr("textDocument.uri か position がない"));
    }
    const auto located = locate(request->uri);
    if (!located) {
        return response(id, nullptr);
    }
    const LineIndex line_index{located->file->text()};
    const SymbolIndex index{*located->snapshot->program};
    const Occurrence* hit =
        index.at(located->file->id(), line_index.offset(request->position, encoding_));
    if (hit == nullptr) {
        return response(id, nullptr);
    }
    Locations locations{*located->snapshot->sources, encoding_};
    return response(id, locations.location(declaration_span(hit->target)));
}

Json Server::references(const Json& id, const Json& params) {
    const auto request = position_params(params);
    if (!request) {
        return error_response(id, ErrorCode::InvalidParams,
                              i18n::tr("textDocument.uri か position がない"));
    }
    const auto located = locate(request->uri);
    if (!located) {
        return response(id, Json::array());
    }
    bool include_declaration = true;
    if (const Json* context = member(params, "context")) {
        if (const Json* flag = member(*context, "includeDeclaration");
            flag != nullptr && flag->is_boolean()) {
            include_declaration = flag->get<bool>();
        }
    }
    const LineIndex line_index{located->file->text()};
    const SymbolIndex index{*located->snapshot->program};
    const Occurrence* hit =
        index.at(located->file->id(), line_index.offset(request->position, encoding_));
    Json result = Json::array();
    if (hit == nullptr) {
        return response(id, std::move(result));
    }
    Locations locations{*located->snapshot->sources, encoding_};
    for (const Occurrence* o : index.references(hit->target)) {
        if (include_declaration || !o->is_declaration) {
            result.push_back(locations.location(o->span));
        }
    }
    return response(id, std::move(result));
}

Json Server::document_highlight(const Json& id, const Json& params) {
    const auto request = position_params(params);
    if (!request) {
        return error_response(id, ErrorCode::InvalidParams,
                              i18n::tr("textDocument.uri か position がない"));
    }
    const auto located = locate(request->uri);
    if (!located) {
        return response(id, Json::array());
    }
    const LineIndex line_index{located->file->text()};
    const SymbolIndex index{*located->snapshot->program};
    const Occurrence* hit =
        index.at(located->file->id(), line_index.offset(request->position, encoding_));
    Json result = Json::array();
    if (hit == nullptr) {
        return response(id, std::move(result));
    }
    for (const Occurrence* o : index.references(hit->target)) {
        if (o->span.file == located->file->id()) {
            result.push_back(Json::object({
                {"range", range_json(line_index, o->span, encoding_)},
                {"kind", 1},
            }));
        }
    }
    return response(id, std::move(result));
}

Json Server::document_symbol(const Json& id, const Json& params) {
    const Json* doc = member(params, "textDocument");
    const auto uri = doc != nullptr ? string_member(*doc, "uri") : std::nullopt;
    if (!uri) {
        return error_response(id, ErrorCode::InvalidParams, i18n::tr("textDocument.uri がない"));
    }
    const auto located = locate(*uri);
    if (!located) {
        return response(id, Json::array());
    }
    Json result = Json::array();
    Locations locations{*located->snapshot->sources, encoding_};
    const auto& program = *located->snapshot->program;
    const auto file = located->file->id();
    const auto owner = program.arena.syntax.owner_file(file);
    for (const auto& module : program.modules) {
        if (module.file == nullptr || module.file->file != owner) {
            continue;
        }
        for (const auto& symbol : document_symbols(*module.file, located->file->text(), file)) {
            result.push_back(document_symbol_json(symbol, locations));
        }
        break;
    }
    return response(id, std::move(result));
}

namespace {

std::optional<std::string> rename_problem(const driver::ProgramAnalysis& program,
                                          const SymbolIndex& index, const Occurrence& hit) {
    if (is_extern_target(hit.target)) {
        return std::string{i18n::tr("`extern cpp` で宣言したものは名前を変えられない")};
    }
    std::set<source::FileId> own_files;
    for (std::size_t i = 0; i < program.modules.size(); ++i) {
        const auto& module = program.modules.at(i);
        if (module.file != nullptr && i < program.module_package.size() &&
            program.module_package.at(i) == 0) {
            own_files.insert(module.file->file);
        }
    }
    for (const Occurrence* o : index.references(hit.target)) {
        // 構成ファイルの所属パッケージは親モジュールから判定する。
        if (!own_files.contains(program.arena.syntax.owner_file(o->span.file))) {
            return std::string{i18n::tr("ほかのパッケージで宣言したものは名前を変えられない")};
        }
    }
    return std::nullopt;
}

} // namespace

Json Server::prepare_rename(const Json& id, const Json& params) {
    const auto request = position_params(params);
    if (!request) {
        return error_response(id, ErrorCode::InvalidParams,
                              i18n::tr("textDocument.uri か position がない"));
    }
    const auto located = locate(request->uri);
    if (!located) {
        return response(id, nullptr);
    }
    const LineIndex line_index{located->file->text()};
    const SymbolIndex index{*located->snapshot->program};
    const Occurrence* hit =
        index.at(located->file->id(), line_index.offset(request->position, encoding_));
    if (hit == nullptr) {
        return response(id, nullptr);
    }
    if (const auto problem = rename_problem(*located->snapshot->program, index, *hit)) {
        return error_response(id, ErrorCode::RequestFailed, *problem);
    }
    const auto text = located->file->text();
    const auto placeholder = hit->span.begin <= hit->span.end && hit->span.end <= text.size()
                                 ? std::string{text.substr(hit->span.begin, hit->span.size())}
                                 : std::string{target_name(hit->target)};
    return response(id, Json::object({
                            {"range", range_json(line_index, hit->span, encoding_)},
                            {"placeholder", placeholder},
                        }));
}

Json Server::rename(const Json& id, const Json& params) {
    const auto request = position_params(params);
    const auto new_name = string_member(params, "newName");
    if (!request || !new_name) {
        return error_response(id, ErrorCode::InvalidParams,
                              i18n::tr("textDocument.uri か position か newName がない"));
    }
    if (!is_valid_name(*new_name)) {
        return error_response(id, ErrorCode::InvalidParams,
                              i18n::tr("名前として使えない: ") + std::string{*new_name});
    }
    const auto located = locate(request->uri);
    if (!located) {
        return response(id, nullptr);
    }
    const LineIndex line_index{located->file->text()};
    const SymbolIndex index{*located->snapshot->program};
    const Occurrence* hit =
        index.at(located->file->id(), line_index.offset(request->position, encoding_));
    if (hit == nullptr) {
        return response(id, nullptr);
    }
    if (const auto problem = rename_problem(*located->snapshot->program, index, *hit)) {
        return error_response(id, ErrorCode::RequestFailed, *problem);
    }
    Locations locations{*located->snapshot->sources, encoding_};
    Json changes = Json::object();
    for (const Occurrence* o : index.references(hit->target)) {
        const std::string uri = locations.uri(o->span.file);
        auto edits = changes.find(uri);
        if (edits == changes.end()) {
            edits = changes.emplace(uri, Json::array()).first;
        }
        edits->push_back(
            Json::object({{"range", locations.range(o->span)}, {"newText", *new_name}}));
    }
    return response(id, Json::object({{"changes", std::move(changes)}}));
}

Json Server::completion(const Json& id, const Json& params) {
    const auto request = position_params(params);
    if (!request) {
        return error_response(id, ErrorCode::InvalidParams,
                              i18n::tr("textDocument.uri か position がない"));
    }
    const auto located = locate(request->uri);
    if (!located) {
        return response(id, Json::array());
    }
    const std::string_view text = located->file->text();
    const LineIndex line_index{text};
    const auto offset = line_index.offset(request->position, encoding_);
    if (const auto* context = member(params, "context");
        context != nullptr && integer_member(*context, "triggerKind") == 2 &&
        string_member(*context, "triggerCharacter") == ":") {
        // 最初のコロン、型注釈、名前付き引数では自動補完を出さない。
        if (offset < 2 || text.substr(offset - 2, 2) != "::" ||
            (offset >= 3 && text[offset - 3] == ':')) {
            return response(id, Json::array());
        }
    }
    Json result = Json::array();
    for (const CompletionItem& item :
         complete(*located->snapshot->program, located->file->id(), text, offset)) {
        Json json = Json::object({{"label", item.label}, {"kind", static_cast<int>(item.kind)}});
        if (!item.detail.empty()) {
            json.emplace("detail", item.detail);
        }
        result.push_back(std::move(json));
    }
    return response(id, std::move(result));
}

int run(std::istream& in, std::ostream& out) {
    Server server;
    while (true) {
        auto body = read_message(in);
        if (!body) {
            return 1;
        }
        const Json message = Json::parse(*body, nullptr, false);
        for (const Json& reply : server.handle(message)) {
            write_message(out, reply.dump(-1, ' ', false, Json::error_handler_t::replace));
        }
        if (server.exited()) {
            return server.exit_code();
        }
    }
}

} // namespace kirx::lsp
