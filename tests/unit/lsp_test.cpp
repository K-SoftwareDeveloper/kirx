// LSP サーバー（kirx lsp）のテスト: 通信路、位置の変換、URI、メッセージの処理。
#include "lsp/json_rpc.hpp"
#include "lsp/position.hpp"
#include "lsp/server.hpp"
#include "lsp/uri.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using kirx::lsp::Json;
using kirx::lsp::LineIndex;
using kirx::lsp::Position;
using kirx::lsp::PositionEncoding;
using kirx::lsp::ReadError;
using kirx::lsp::Server;

namespace {

std::string frame(const std::string& body) {
    return "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

Json request(std::int64_t id, const std::string& method, Json params = Json::object()) {
    return Json::object(
        {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}});
}

Json notification(const std::string& method, Json params = Json::object()) {
    return Json::object({{"jsonrpc", "2.0"}, {"method", method}, {"params", std::move(params)}});
}

// initialize を済ませたサーバー。utf8 なら UTF-8 の位置を扱えるクライアントとして振る舞う。
void initialize(Server& server, bool utf8 = false) {
    Json params = Json::parse(
        utf8 ? R"({"capabilities":{"general":{"positionEncodings":["utf-8","utf-16"]}}})"
             : R"({"capabilities":{}})");
    const auto out = server.handle(request(1, "initialize", params));
    REQUIRE(out.size() == 1);
    REQUIRE(out.front().contains("result"));
    (void)server.handle(notification("initialized"));
}

Json open_params(const std::string& uri, const std::string& text) {
    const Json doc =
        Json::object({{"uri", uri}, {"languageId", "kirx"}, {"version", 1}, {"text", text}});
    return Json::object({{"textDocument", doc}});
}

std::int64_t error_code(const Json& message) {
    REQUIRE(message.contains("error"));
    return message.at("error").at("code").get<std::int64_t>();
}

} // namespace

// --- 通信路 -------------------------------------------------------------------------------

TEST_CASE("lsp: Content-Length のヘッダでメッセージを読む", "[lsp]") {
    std::istringstream in{frame(R"({"a":1})") + "content-length: 2\r\nContent-Type: x\r\n\r\n{}"};
    auto first = kirx::lsp::read_message(in);
    REQUIRE(first);
    CHECK(*first == R"({"a":1})");
    auto second = kirx::lsp::read_message(in);
    REQUIRE(second);
    CHECK(*second == "{}");
    auto end = kirx::lsp::read_message(in);
    REQUIRE_FALSE(end);
    CHECK(end.error() == ReadError::EndOfInput);
}

TEST_CASE("lsp: 改行が \\n だけのヘッダも読む", "[lsp]") {
    std::istringstream in{"Content-Length: 2\n\n{}"};
    auto body = kirx::lsp::read_message(in);
    REQUIRE(body);
    CHECK(*body == "{}");
}

TEST_CASE("lsp: 壊れたヘッダ", "[lsp]") {
    for (const char* text : {
             "Content-Type: x\r\n\r\n{}",
             "Content-Length: abc\r\n\r\n",
             "no colon\r\n\r\n",
             "Content-Length: 10\r\n\r\n{}",
             "Content-Length: 999999999999\r\n\r\n",
         }) {
        std::istringstream in{text};
        auto body = kirx::lsp::read_message(in);
        REQUIRE_FALSE(body);
        CHECK(body.error() == ReadError::BadHeader);
    }
}

TEST_CASE("lsp: メッセージを書く", "[lsp]") {
    std::ostringstream out;
    kirx::lsp::write_message(out, R"({"id":1})");
    CHECK(out.str() == "Content-Length: 8\r\n\r\n{\"id\":1}");
}

// --- 位置の変換 ---------------------------------------------------------------------------

TEST_CASE("lsp: ASCII の位置とオフセット", "[lsp]") {
    const LineIndex index{"ab\ncd\r\nef\rgh"};
    CHECK(index.line_count() == 4);
    for (const auto encoding : {PositionEncoding::Utf8, PositionEncoding::Utf16}) {
        CHECK(index.position(0, encoding) == Position{0, 0});
        CHECK(index.position(4, encoding) == Position{1, 1});
        CHECK(index.position(7, encoding) == Position{2, 0});
        CHECK(index.position(10, encoding) == Position{3, 0});
        CHECK(index.position(12, encoding) == Position{3, 2});
        CHECK(index.offset({1, 1}, encoding) == 4);
        CHECK(index.offset({3, 2}, encoding) == 12);
    }
}

TEST_CASE("lsp: 改行の上や行の外の位置", "[lsp]") {
    const LineIndex index{"ab\r\ncd"};
    // "\r" の位置は行の終わり
    CHECK(index.position(2, PositionEncoding::Utf16) == Position{0, 2});
    CHECK(index.position(3, PositionEncoding::Utf16) == Position{0, 2});
    // 行の長さを超える文字位置は行の終わり、行の数を超える行はテキストの終わり
    CHECK(index.offset({0, 99}, PositionEncoding::Utf16) == 2);
    CHECK(index.offset({9, 0}, PositionEncoding::Utf16) == 6);
    // テキストの大きさを超えるオフセットは終わり
    CHECK(index.position(99, PositionEncoding::Utf16) == Position{1, 2});
}

TEST_CASE("lsp: マルチバイト文字の位置（UTF-8 と UTF-16）", "[lsp]") {
    // "あ" は 3 バイト・UTF-16 で 1、"😀" は 4 バイト・UTF-16 で 2
    const std::string text = "aあ😀b";
    const LineIndex index{text};
    CHECK(index.position(1, PositionEncoding::Utf16) == Position{0, 1});
    CHECK(index.position(4, PositionEncoding::Utf16) == Position{0, 2});
    CHECK(index.position(8, PositionEncoding::Utf16) == Position{0, 4});
    CHECK(index.position(8, PositionEncoding::Utf8) == Position{0, 8});
    CHECK(index.offset({0, 4}, PositionEncoding::Utf16) == 8);
    CHECK(index.offset({0, 8}, PositionEncoding::Utf8) == 8);
    // 文字の途中はその文字の先頭
    CHECK(index.position(2, PositionEncoding::Utf16) == Position{0, 1});
    CHECK(index.offset({0, 3}, PositionEncoding::Utf16) == 4);
    CHECK(index.offset({0, 2}, PositionEncoding::Utf8) == 1);
}

// --- URI ----------------------------------------------------------------------------------

TEST_CASE("lsp: URI とパス", "[lsp]") {
    using kirx::lsp::PathStyle;
    constexpr PathStyle kPosix = PathStyle::Posix;
    CHECK(kirx::lsp::uri_to_path("file:///home/me/a%20b/%E3%81%82.kirx", kPosix) ==
          "/home/me/a b/あ.kirx");
    CHECK(kirx::lsp::uri_to_path("file://localhost/tmp/x.kirx", kPosix) == "/tmp/x.kirx");
    CHECK_FALSE(kirx::lsp::uri_to_path("untitled:Untitled-1"));
    CHECK_FALSE(kirx::lsp::uri_to_path("file://server/share/x.kirx"));
    CHECK_FALSE(kirx::lsp::uri_to_path("file:///bad%zz"));
    CHECK(kirx::lsp::path_to_uri("/home/me/a b/あ.kirx", kPosix) ==
          "file:///home/me/a%20b/%E3%81%82.kirx");
}

TEST_CASE("lsp: Windows の URI とパス", "[lsp]") {
    using kirx::lsp::PathStyle;
    constexpr PathStyle kWindows = PathStyle::Windows;
    // VS Code はドライブを小文字にし、`:` を %3A にして送ってくる
    CHECK(kirx::lsp::uri_to_path("file:///c%3A/Users/me/a%20b/main.kirx", kWindows) ==
          R"(c:\Users\me\a b\main.kirx)");
    CHECK(kirx::lsp::uri_to_path("file:///C:/me/main.kirx", kWindows) == R"(C:\me\main.kirx)");
    CHECK(kirx::lsp::path_to_uri(R"(C:\Users\me\a b\main.kirx)", kWindows) ==
          "file:///C:/Users/me/a%20b/main.kirx");
    // 行き来しても同じパスに戻る
    const std::string path = R"(D:\work\あ.kirx)";
    CHECK(kirx::lsp::uri_to_path(kirx::lsp::path_to_uri(path, kWindows), kWindows) == path);
}

// --- メッセージの処理 -----------------------------------------------------------------------

TEST_CASE("lsp: initialize で機能を伝える", "[lsp]") {
    Server server;
    const auto out = server.handle(request(1, "initialize", Json::parse(R"({"capabilities":{}})")));
    REQUIRE(out.size() == 1);
    CHECK(out.front().at("id") == 1);
    const Json& caps = out.front().at("result").at("capabilities");
    CHECK(caps.at("positionEncoding") == "utf-16");
    CHECK(caps.at("textDocumentSync").at("change") == 1);
    CHECK(caps.at("textDocumentSync").at("openClose") == true);
    CHECK(out.front().at("result").at("serverInfo").at("name") == "kirx");
    CHECK(server.encoding() == PositionEncoding::Utf16);
}

TEST_CASE("lsp: UTF-8 を扱えるクライアントには UTF-8 を選ぶ", "[lsp]") {
    Server server;
    initialize(server, true);
    CHECK(server.encoding() == PositionEncoding::Utf8);
}

TEST_CASE("lsp: initialize の前の要求はエラー", "[lsp]") {
    Server server;
    const auto out = server.handle(request(7, "textDocument/hover"));
    REQUIRE(out.size() == 1);
    CHECK(out.front().at("id") == 7);
    CHECK(error_code(out.front()) == -32002);
}

TEST_CASE("lsp: shutdown と exit", "[lsp]") {
    Server server;
    initialize(server);
    auto out = server.handle(request(2, "shutdown"));
    REQUIRE(out.size() == 1);
    CHECK(out.front().at("result").is_null());
    // shutdown の後の要求はエラー
    out = server.handle(request(3, "textDocument/hover"));
    REQUIRE(out.size() == 1);
    CHECK(error_code(out.front()) == -32600);
    CHECK_FALSE(server.exited());
    out = server.handle(notification("exit"));
    CHECK(out.empty());
    CHECK(server.exited());
    CHECK(server.exit_code() == 0);
}

TEST_CASE("lsp: shutdown なしの exit は終了コード 1", "[lsp]") {
    Server server;
    initialize(server);
    (void)server.handle(notification("exit"));
    CHECK(server.exited());
    CHECK(server.exit_code() == 1);
}

TEST_CASE("lsp: 壊れたメッセージと知らない要求", "[lsp]") {
    Server server;
    initialize(server);
    auto out = server.handle(Json::parse("{not json", nullptr, false));
    REQUIRE(out.size() == 1);
    CHECK(out.front().at("id").is_null());
    CHECK(error_code(out.front()) == -32700);

    out = server.handle(Json::parse(R"({"jsonrpc":"2.0","params":{}})"));
    REQUIRE(out.size() == 1);
    CHECK(error_code(out.front()) == -32600);

    out = server.handle(Json::parse(R"({"jsonrpc":"2.0","id":[1],"method":"x"})"));
    REQUIRE(out.size() == 1);
    CHECK(error_code(out.front()) == -32600);

    out = server.handle(request(5, "workspace/unknown"));
    REQUIRE(out.size() == 1);
    CHECK(out.front().at("id") == 5);
    CHECK(error_code(out.front()) == -32601);

    // 知らない通知と、型の違う params は黙って無視する
    CHECK(server.handle(notification("$/cancelRequest")).empty());
    CHECK(server.handle(notification("textDocument/didOpen", Json::parse("[1,2]"))).empty());
    CHECK(server
              .handle(notification("textDocument/didOpen",
                                   Json::parse(R"({"textDocument":{"uri":3,"text":[]}})")))
              .empty());
}

TEST_CASE("lsp: ドキュメントを開く・変える・閉じる", "[lsp]") {
    Server server;
    initialize(server);
    const std::string uri = "file:///tmp/a.kirx";
    (void)server.handle(notification("textDocument/didOpen", open_params(uri, "void main() {}\n")));
    REQUIRE(server.document(uri) != nullptr);
    CHECK(server.document(uri)->text == "void main() {}\n");
    CHECK(server.document(uri)->version == 1);

    // 全文の置き換え
    (void)server.handle(notification("textDocument/didChange", Json::parse(R"({
        "textDocument": {"uri": "file:///tmp/a.kirx", "version": 2},
        "contentChanges": [{"text": "int x = 1;\n"}]})")));
    CHECK(server.document(uri)->text == "int x = 1;\n");
    CHECK(server.document(uri)->version == 2);

    // 範囲の置き換え（UTF-16 の位置）
    (void)server.handle(notification("textDocument/didChange", Json::parse(R"({
        "textDocument": {"uri": "file:///tmp/a.kirx", "version": 3},
        "contentChanges": [{"range": {"start": {"line": 0, "character": 8},
                                      "end": {"line": 0, "character": 9}},
                            "text": "42"}]})")));
    CHECK(server.document(uri)->text == "int x = 42;\n");

    (void)server.handle(notification(
        "textDocument/didClose", Json::parse(R"({"textDocument":{"uri":"file:///tmp/a.kirx"}})")));
    CHECK(server.document(uri) == nullptr);
}

TEST_CASE("lsp: run は exit まで読み、応答を書く", "[lsp]") {
    std::string input;
    input += frame(request(1, "initialize", Json::parse(R"({"capabilities":{}})")).dump());
    input += frame(notification("initialized").dump());
    input += frame(request(2, "shutdown").dump());
    input += frame(notification("exit").dump());
    std::istringstream in{input};
    std::ostringstream out;
    CHECK(kirx::lsp::run(in, out) == 0);

    std::istringstream replies{out.str()};
    auto first = kirx::lsp::read_message(replies);
    REQUIRE(first);
    CHECK(Json::parse(*first).at("id") == 1);
    auto second = kirx::lsp::read_message(replies);
    REQUIRE(second);
    CHECK(Json::parse(*second).at("id") == 2);
    CHECK_FALSE(kirx::lsp::read_message(replies));
}

TEST_CASE("lsp: exit の前に入力が終わったら終了コード 1", "[lsp]") {
    std::istringstream in{
        frame(request(1, "initialize", Json::parse(R"({"capabilities":{}})")).dump())};
    std::ostringstream out;
    CHECK(kirx::lsp::run(in, out) == 1);
}

// --- 診断 -----------------------------------------------------------------------------------

namespace {

// テストごとの作業ディレクトリ（終わったら消す）。
struct TempDir {
    std::filesystem::path path;

    explicit TempDir(const std::string& name)
        : path(std::filesystem::temp_directory_path() / ("kirx-lsp-test-" + name)) {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    TempDir(TempDir&&) = delete;
    TempDir& operator=(TempDir&&) = delete;

    void write(const std::string& relative, const std::string& text) const {
        const std::filesystem::path file = path / relative;
        std::filesystem::create_directories(file.parent_path());
        std::ofstream{file, std::ios::binary} << text;
    }

    [[nodiscard]] std::string uri(const std::string& relative) const {
        return kirx::lsp::path_to_uri((path / relative).string());
    }
};

// out の中の、uri への publishDiagnostics の diagnostics。なければ null。
Json published(const std::vector<Json>& out, const std::string& uri) {
    Json found = nullptr;
    for (const Json& message : out) {
        if (message.value("method", "") == "textDocument/publishDiagnostics" &&
            message.at("params").at("uri") == uri) {
            found = message.at("params").at("diagnostics");
        }
    }
    return found;
}

Json change_params(const std::string& uri, std::int64_t version, const std::string& text) {
    return Json::object({
        {"textDocument", Json::object({{"uri", uri}, {"version", version}})},
        {"contentChanges", Json::array({Json::object({{"text", text}})})},
    });
}

Json close_params(const std::string& uri) {
    return Json::object({{"textDocument", Json::object({{"uri", uri}})}});
}

} // namespace

TEST_CASE("lsp: 単独のファイルの診断を送り、直したら消す", "[lsp]") {
    const TempDir dir{"single"};
    const std::string uri = dir.uri("a.kirx");
    Server server;
    initialize(server);

    auto out = server.handle(notification(
        "textDocument/didOpen",
        open_params(uri, "void main() {\n    int count = 3;\n    i64 big = count;\n}\n")));
    Json diagnostics = published(out, uri);
    REQUIRE(diagnostics.is_array());
    REQUIRE(diagnostics.size() == 1);
    const Json& d = diagnostics.at(0);
    CHECK(d.at("code") == "E0303");
    CHECK(d.at("severity") == 1);
    CHECK(d.at("source") == "kirx");
    CHECK(d.at("message").get<std::string>().starts_with("型が一致しない"));
    CHECK(d.at("message").get<std::string>().find("help: ") != std::string::npos);
    // `count` の位置（3 行目、15 文字目から 5 文字）
    CHECK(d.at("range").at("start") == Json::object({{"line", 2}, {"character", 14}}));
    CHECK(d.at("range").at("end") == Json::object({{"line", 2}, {"character", 19}}));
    // 副ラベル（`i64` と決めている場所）は relatedInformation に
    REQUIRE(d.contains("relatedInformation"));
    CHECK(d.at("relatedInformation").at(0).at("location").at("uri") == uri);

    // 直すと空の診断を送る
    out = server.handle(notification(
        "textDocument/didChange",
        change_params(uri, 2,
                      "void main() {\n    int count = 3;\n    i64 big = i64(count);\n}\n")));
    diagnostics = published(out, uri);
    REQUIRE(diagnostics.is_array());
    CHECK(diagnostics.empty());

    // 書き間違いのまま閉じると、診断を消す
    (void)server.handle(
        notification("textDocument/didChange", change_params(uri, 3, "void main() { x; }\n")));
    out = server.handle(notification("textDocument/didClose", close_params(uri)));
    diagnostics = published(out, uri);
    REQUIRE(diagnostics.is_array());
    CHECK(diagnostics.empty());
}

TEST_CASE("lsp: 診断の位置は UTF-16 で数える", "[lsp]") {
    const TempDir dir{"utf16"};
    const std::string uri = dir.uri("a.kirx");
    Server server;
    initialize(server);
    // 「😀」は UTF-16 で 2 単位、「あ」は 1 単位
    const auto out = server.handle(
        notification("textDocument/didOpen",
                     open_params(uri, "void main() {\n    string s = \"あ😀\"; int x = s;\n}\n")));
    const Json diagnostics = published(out, uri);
    REQUIRE(diagnostics.size() == 1);
    // `s`（2 行目、`    string s = "あ😀"; int x = ` の後）
    CHECK(diagnostics.at(0).at("range").at("start") ==
          Json::object({{"line", 1}, {"character", 30}}));
}

TEST_CASE("lsp: プロジェクトでは import したモジュールの診断も送る", "[lsp]") {
    const TempDir dir{"project"};
    dir.write("kirx.toml", "[package]\nname = \"app\"\nversion = \"0.1.0\"\n");
    dir.write("src/main.kirx", "import geo;\n\nvoid main() {\n    println(geo.twice(2));\n}\n");
    dir.write("src/geo.kirx", "public int twice(int x) => x * true;\n");
    const std::string main_uri = dir.uri("src/main.kirx");
    const std::string geo_uri = dir.uri("src/geo.kirx");
    Server server;
    initialize(server);

    auto out = server.handle(notification(
        "textDocument/didOpen",
        open_params(main_uri, "import geo;\n\nvoid main() {\n    println(geo.twice(2));\n}\n")));
    REQUIRE(published(out, main_uri).is_array());
    CHECK(published(out, main_uri).empty());
    const Json geo = published(out, geo_uri);
    REQUIRE(geo.is_array());
    CHECK_FALSE(geo.empty());

    // geo.kirx を開いて（保存せずに）直すと、geo.kirx の診断が消える
    out = server.handle(notification("textDocument/didOpen",
                                     open_params(geo_uri, "public int twice(int x) => x * 2;\n")));
    REQUIRE(published(out, geo_uri).is_array());
    CHECK(published(out, geo_uri).empty());

    // まだ保存していないモジュールを import しても見つかる
    const std::string new_uri = dir.uri("src/util.kirx");
    (void)server.handle(
        notification("textDocument/didOpen", open_params(new_uri, "public int one() => 1;\n")));
    out = server.handle(notification(
        "textDocument/didChange",
        change_params(
            main_uri, 2,
            "import geo;\nimport util;\n\nvoid main() {\n    println(util.one());\n}\n")));
    REQUIRE(published(out, main_uri).is_array());
    CHECK(published(out, main_uri).empty());
}

TEST_CASE("lsp: kirx.toml の誤りも診断として送る", "[lsp]") {
    const TempDir dir{"bad-manifest"};
    dir.write("kirx.toml", "[package]\nversion = \"0.1.0\"\n");
    dir.write("src/main.kirx", "void main() {}\n");
    Server server;
    initialize(server);
    const auto out = server.handle(notification(
        "textDocument/didOpen", open_params(dir.uri("src/main.kirx"), "void main() {}\n")));
    const Json manifest = published(out, dir.uri("kirx.toml"));
    REQUIRE(manifest.is_array());
    CHECK_FALSE(manifest.empty());
}

// --- 整形 -----------------------------------------------------------------------------------

namespace {

Json format_request(std::int64_t id, const std::string& uri) {
    return request(id, "textDocument/formatting",
                   Json::object({
                       {"textDocument", Json::object({{"uri", uri}})},
                       {"options", Json::object({{"tabSize", 4}, {"insertSpaces", true}})},
                   }));
}

} // namespace

TEST_CASE("lsp: 整形はファイル全体を置き換える編集を返す", "[lsp]") {
    const TempDir dir{"format"};
    const std::string uri = dir.uri("a.kirx");
    Server server;
    initialize(server);
    (void)server.handle(
        notification("textDocument/didOpen", open_params(uri, "void main(){\nprintln( 1+2 );\n}")));
    auto out = server.handle(format_request(9, uri));
    REQUIRE(out.size() == 1);
    CHECK(out.front().at("id") == 9);
    const Json& edits = out.front().at("result");
    REQUIRE(edits.size() == 1);
    CHECK(edits.at(0).at("newText") == "void main() {\n    println(1 + 2);\n}\n");
    CHECK(edits.at(0).at("range").at("start") == Json::object({{"line", 0}, {"character", 0}}));
    CHECK(edits.at(0).at("range").at("end") == Json::object({{"line", 2}, {"character", 1}}));

    // 整形済みなら編集なし
    (void)server.handle(
        notification("textDocument/didChange",
                     change_params(uri, 2, "void main() {\n    println(1 + 2);\n}\n")));
    out = server.handle(format_request(10, uri));
    REQUIRE(out.size() == 1);
    CHECK(out.front().at("result") == Json::array());

    // 構文エラーがあれば整形しない
    (void)server.handle(
        notification("textDocument/didChange", change_params(uri, 3, "void main( {\n")));
    out = server.handle(format_request(11, uri));
    REQUIRE(out.size() == 1);
    CHECK(out.front().at("result").is_null());
}

TEST_CASE("lsp: 開いていないファイルの整形はエラー", "[lsp]") {
    Server server;
    initialize(server);
    const auto out = server.handle(format_request(3, "file:///nowhere/a.kirx"));
    REQUIRE(out.size() == 1);
    CHECK(error_code(out.front()) == -32602);
}

TEST_CASE("lsp: initialize で整形できることを伝える", "[lsp]") {
    Server server;
    const auto out = server.handle(request(1, "initialize", Json::parse(R"({"capabilities":{}})")));
    REQUIRE(out.size() == 1);
    CHECK(out.front().at("result").at("capabilities").at("documentFormattingProvider") == true);
}

// --- ホバー ---------------------------------------------------------------------------------

namespace {

constexpr const char* kHoverSource = R"(struct Vec2 {
    f64 x = 0.0;
    f64 length() const => x;
};

int add(int a, int b) => a + b;

enum Shape { Circle(f64 radius), Rect(f64 w, f64 h) };

void main() {
    int count = add(1, 2);
    Vec2 v = Vec2{x: 3.0};
    println(v.length());
    auto list = [1, 2, 3];
    println(list.len);
    Shape s = Shape.Circle(1.0);
    println(count + 1);
}
)";

Json hover_request(std::int64_t id, const std::string& uri, int line, int character) {
    return request(id, "textDocument/hover",
                   Json::object({
                       {"textDocument", Json::object({{"uri", uri}})},
                       {"position", Json::object({{"line", line}, {"character", character}})},
                   }));
}

// ホバーの結果（null か {contents, range}）。
Json hover_at(Server& server, const std::string& uri, int line, int character) {
    const auto out = server.handle(hover_request(7, uri, line, character));
    REQUIRE(out.size() == 1);
    REQUIRE(out.front().contains("result"));
    return out.front().at("result");
}

std::string hover_text(Server& server, const std::string& uri, int line, int character) {
    const Json result = hover_at(server, uri, line, character);
    REQUIRE(result.is_object());
    CHECK(result.at("contents").at("kind") == "markdown");
    return result.at("contents").at("value").get<std::string>();
}

std::string code(const std::string& signature, const std::string& kind) {
    return "```kirx\n" + signature + "\n```\n\n" + kind;
}

} // namespace

TEST_CASE("lsp: ホバーで名前の型や宣言を見せる", "[lsp]") {
    const TempDir dir{"hover"};
    const std::string uri = dir.uri("a.kirx");
    Server server;
    initialize(server);
    (void)server.handle(notification("textDocument/didOpen", open_params(uri, kHoverSource)));

    CHECK(hover_text(server, uri, 10, 9) == code("i32 count", "変数"));
    CHECK(hover_text(server, uri, 16, 13) == code("i32 count", "変数"));
    CHECK(hover_text(server, uri, 5, 12) == code("i32 a", "引数"));
    CHECK(hover_text(server, uri, 10, 17) == code("i32 add(i32 a, i32 b)", "関数"));
    CHECK(hover_text(server, uri, 1, 8) == code("f64 Vec2.x", "フィールド"));
    CHECK(hover_text(server, uri, 2, 26) == code("f64 Vec2.x", "フィールド"));
    CHECK(hover_text(server, uri, 11, 18) == code("f64 Vec2.x", "フィールド"));
    CHECK(hover_text(server, uri, 12, 15) == code("f64 Vec2.length() const", "メソッド"));
    CHECK(hover_text(server, uri, 15, 22) == code("Shape.Circle(f64 radius)", "enum のケース"));
    CHECK(hover_text(server, uri, 7, 14) == code("Shape.Circle(f64 radius)", "enum のケース"));
    CHECK(hover_text(server, uri, 0, 8).starts_with("```kirx\nstruct Vec2"));
    CHECK(hover_text(server, uri, 12, 5).contains("println"));

    // 範囲は名前そのもの
    const Json count = hover_at(server, uri, 10, 9);
    CHECK(count.at("range").at("start") == Json::object({{"line", 10}, {"character", 8}}));
    CHECK(count.at("range").at("end") == Json::object({{"line", 10}, {"character", 13}}));

    // 名前のない式は型を見せる
    CHECK(hover_text(server, uri, 16, 18) == "```kirx\ni32\n```");

    // 空白やキーワードの上では何も出さない
    CHECK(hover_at(server, uri, 3, 0).is_null());
    CHECK(hover_at(server, uri, 9, 0).is_null());
}

TEST_CASE("lsp: 開いていないファイルのホバーは null", "[lsp]") {
    Server server;
    initialize(server);
    CHECK(hover_at(server, "file:///nowhere/a.kirx", 0, 0).is_null());
    const auto out = server.handle(request(8, "textDocument/hover", Json::object()));
    REQUIRE(out.size() == 1);
    CHECK(error_code(out.front()) == -32602);
}

TEST_CASE("lsp: initialize でホバーできることを伝える", "[lsp]") {
    Server server;
    const auto out = server.handle(request(1, "initialize", Json::parse(R"({"capabilities":{}})")));
    REQUIRE(out.size() == 1);
    CHECK(out.front().at("result").at("capabilities").at("hoverProvider") == true);
}

// --- 定義へ移動・参照・リネーム・シンボル・補完 ---------------------------------------------

namespace {

// 行は 0 始まり（下の位置の指定で使う）。
constexpr const char* kNavSource = R"(struct Vec2 {
    f64 x;
    f64 length() const => x;
};

class Node {
    int value;
    Node(int v) { value = v; }
    ~Node() {}
};

enum Shape { Circle(f64 radius), Rect(f64 w, f64 h) };

int add(int a, int b) => a + b;

void main() {
    int count = add(1, 2);
    Vec2 v = Vec2{x: 3.0};
    println(v.length() + v.x);
    Node n = Node(count);
    Shape s = Shape.Circle(1.0);
    for (auto i in 0..10) {
        println(count + i);
    }
}
)";

Json position_request(std::int64_t id, const std::string& method, const std::string& uri, int line,
                      int character, Json extra = Json::object()) {
    extra["textDocument"] = Json::object({{"uri", uri}});
    extra["position"] = Json::object({{"line", line}, {"character", character}});
    return request(id, method, std::move(extra));
}

Json result_of(Server& server, const Json& message) {
    const auto out = server.handle(message);
    REQUIRE(out.size() == 1);
    REQUIRE(out.front().contains("result"));
    return out.front().at("result");
}

Json range(int line, int start, int end) {
    return Json::object({
        {"start", Json::object({{"line", line}, {"character", start}})},
        {"end", Json::object({{"line", line}, {"character", end}})},
    });
}

// 位置の一覧を (行, 文字) の組にする。
std::vector<std::pair<int, int>> starts(const Json& locations) {
    std::vector<std::pair<int, int>> result;
    for (const Json& location : locations) {
        const Json& start =
            location.contains("range") ? location.at("range").at("start") : location.at("start");
        result.emplace_back(start.at("line").get<int>(), start.at("character").get<int>());
    }
    return result;
}

std::vector<std::string> labels(const Json& items) {
    std::vector<std::string> result;
    for (const Json& item : items) {
        result.push_back(item.at("label").get<std::string>());
    }
    return result;
}

bool has_label(const Json& items, const std::string& label) {
    const auto all = labels(items);
    return std::ranges::find(all, label) != all.end();
}

} // namespace

TEST_CASE("lsp: initialize で定義へ移動などができることを伝える", "[lsp]") {
    Server server;
    const auto out = server.handle(request(1, "initialize", Json::parse(R"({"capabilities":{}})")));
    REQUIRE(out.size() == 1);
    const Json& caps = out.front().at("result").at("capabilities");
    CHECK(caps.at("definitionProvider") == true);
    CHECK(caps.at("referencesProvider") == true);
    CHECK(caps.at("documentHighlightProvider") == true);
    CHECK(caps.at("documentSymbolProvider") == true);
    CHECK(caps.at("renameProvider").at("prepareProvider") == true);
    CHECK(caps.at("completionProvider").at("triggerCharacters") == Json::array({"."}));
}

TEST_CASE("lsp: 定義へ移動", "[lsp]") {
    const TempDir dir{"definition"};
    const std::string uri = dir.uri("a.kirx");
    Server server;
    initialize(server);
    (void)server.handle(notification("textDocument/didOpen", open_params(uri, kNavSource)));

    // 関数の呼び出し → 関数の名前
    Json loc = result_of(server, position_request(2, "textDocument/definition", uri, 16, 17));
    CHECK(loc.at("uri") == uri);
    CHECK(loc.at("range") == range(13, 4, 7));
    // 型の名前 → struct の名前
    loc = result_of(server, position_request(2, "textDocument/definition", uri, 17, 5));
    CHECK(loc.at("range") == range(0, 7, 11));
    // フィールド → フィールドの宣言（名前の直後にカーソルがあっても）
    loc = result_of(server, position_request(2, "textDocument/definition", uri, 18, 28));
    CHECK(loc.at("range") == range(1, 8, 9));
    // enum のケース
    loc = result_of(server, position_request(2, "textDocument/definition", uri, 20, 22));
    CHECK(loc.at("range") == range(11, 13, 19));
    // 変数
    loc = result_of(server, position_request(2, "textDocument/definition", uri, 22, 24));
    CHECK(loc.at("range") == range(21, 14, 15));
    // 何もない所
    CHECK(result_of(server, position_request(2, "textDocument/definition", uri, 3, 0)).is_null());
}

TEST_CASE("lsp: 参照の一覧とハイライト", "[lsp]") {
    const TempDir dir{"references"};
    const std::string uri = dir.uri("a.kirx");
    Server server;
    initialize(server);
    (void)server.handle(notification("textDocument/didOpen", open_params(uri, kNavSource)));

    const Json with_decl = Json::object({{"context", {{"includeDeclaration", true}}}});
    const Json without_decl = Json::object({{"context", {{"includeDeclaration", false}}}});
    Json refs =
        result_of(server, position_request(3, "textDocument/references", uri, 16, 9, with_decl));
    CHECK(starts(refs) == std::vector<std::pair<int, int>>{{16, 8}, {19, 18}, {22, 16}});
    refs =
        result_of(server, position_request(3, "textDocument/references", uri, 16, 9, without_decl));
    CHECK(starts(refs) == std::vector<std::pair<int, int>>{{19, 18}, {22, 16}});

    // class の名前はコンストラクタ・デストラクタの名前も含む（`~Node` は `Node` の部分）
    refs = result_of(server, position_request(3, "textDocument/references", uri, 5, 7, with_decl));
    CHECK(starts(refs) ==
          std::vector<std::pair<int, int>>{{5, 6}, {7, 4}, {8, 5}, {19, 4}, {19, 13}});

    const Json highlights =
        result_of(server, position_request(4, "textDocument/documentHighlight", uri, 1, 8));
    CHECK(starts(highlights) ==
          std::vector<std::pair<int, int>>{{1, 8}, {2, 26}, {17, 18}, {18, 27}});
}

TEST_CASE("lsp: リネーム", "[lsp]") {
    const TempDir dir{"rename"};
    const std::string uri = dir.uri("a.kirx");
    Server server;
    initialize(server);
    (void)server.handle(notification("textDocument/didOpen", open_params(uri, kNavSource)));

    const Json prepared =
        result_of(server, position_request(5, "textDocument/prepareRename", uri, 13, 12));
    CHECK(prepared.at("range") == range(13, 12, 13));
    CHECK(prepared.at("placeholder") == "a");

    const Json edit = result_of(server, position_request(6, "textDocument/rename", uri, 13, 12,
                                                         Json::object({{"newName", "lhs"}})));
    const Json& edits = edit.at("changes").at(uri);
    CHECK(starts(edits) == std::vector<std::pair<int, int>>{{13, 12}, {13, 25}});
    for (const Json& e : edits) {
        CHECK(e.at("newText") == "lhs");
    }

    // 予約語や名前でないものには変えられない
    for (const char* bad : {"while", "1x", "a-b", ""}) {
        const auto out = server.handle(position_request(7, "textDocument/rename", uri, 13, 12,
                                                        Json::object({{"newName", bad}})));
        REQUIRE(out.size() == 1);
        CHECK(error_code(out.front()) == -32602);
    }
    // 名前のない所は null
    CHECK(
        result_of(server, position_request(8, "textDocument/prepareRename", uri, 3, 0)).is_null());
}

TEST_CASE("lsp: extern cpp の宣言は名前を変えられない", "[lsp]") {
    const TempDir dir{"rename-extern"};
    const std::string uri = dir.uri("a.kirx");
    Server server;
    initialize(server);
    (void)server.handle(notification("textDocument/didOpen",
                                     open_params(uri, "import cpp \"<cmath>\";\n"
                                                      "extern cpp \"std\" { f64 sqrt(f64 x); }\n"
                                                      "void main() { println(sqrt(2.0)); }\n")));
    const auto out = server.handle(position_request(9, "textDocument/prepareRename", uri, 2, 23));
    REQUIRE(out.size() == 1);
    CHECK(error_code(out.front()) == -32803);
}

TEST_CASE("lsp: プロジェクトではモジュールをまたいで参照・リネームする", "[lsp]") {
    const TempDir dir{"cross-module"};
    dir.write("kirx.toml", "[package]\nname = \"demo\"\nversion = \"0.1.0\"\n");
    dir.write("src/geo.kirx", "public int twice(int x) => x * 2;\n");
    const std::string main_text = "import geo;\nimport geo { twice };\n\n"
                                  "void main() { println(geo.twice(1) + twice(2)); }\n";
    dir.write("src/main.kirx", main_text);
    const std::string main_uri = dir.uri("src/main.kirx");
    const std::string geo_uri = dir.uri("src/geo.kirx");
    Server server;
    initialize(server);
    (void)server.handle(notification("textDocument/didOpen", open_params(main_uri, main_text)));

    const Json def =
        result_of(server, position_request(2, "textDocument/definition", main_uri, 3, 39));
    CHECK(def.at("uri") == geo_uri);
    CHECK(def.at("range") == range(0, 11, 16));

    const Json edit = result_of(server, position_request(3, "textDocument/rename", main_uri, 3, 39,
                                                         Json::object({{"newName", "double"}})));
    CHECK(starts(edit.at("changes").at(geo_uri)) == std::vector<std::pair<int, int>>{{0, 11}});
    CHECK(starts(edit.at("changes").at(main_uri)) ==
          std::vector<std::pair<int, int>>{{1, 13}, {3, 26}, {3, 37}});
}

TEST_CASE("lsp: ドキュメントシンボル", "[lsp]") {
    const TempDir dir{"symbols"};
    const std::string uri = dir.uri("a.kirx");
    Server server;
    initialize(server);
    (void)server.handle(notification("textDocument/didOpen", open_params(uri, kNavSource)));

    const Json symbols =
        result_of(server, request(10, "textDocument/documentSymbol",
                                  Json::object({{"textDocument", Json::object({{"uri", uri}})}})));
    REQUIRE(symbols.size() == 5);
    CHECK(symbols.at(0).at("name") == "Vec2");
    CHECK(symbols.at(0).at("kind") == 23);
    CHECK(symbols.at(0).at("selectionRange") == range(0, 7, 11));
    REQUIRE(symbols.at(0).at("children").size() == 2);
    CHECK(symbols.at(0).at("children").at(0).at("name") == "x");
    CHECK(symbols.at(0).at("children").at(1).at("name") == "length");
    CHECK(symbols.at(0).at("children").at(1).at("kind") == 6);
    CHECK(symbols.at(0).at("children").at(0).at("detail") == "f64");
    CHECK(symbols.at(1).at("name") == "Node");
    CHECK(symbols.at(1).at("kind") == 5);
    CHECK(symbols.at(1).at("children").at(2).at("name") == "~Node");
    CHECK(symbols.at(2).at("name") == "Shape");
    CHECK(symbols.at(2).at("children").at(0).at("name") == "Circle");
    CHECK(symbols.at(2).at("children").at(0).at("detail") == "(f64 radius)");
    CHECK(symbols.at(3).at("name") == "add");
    CHECK(symbols.at(3).at("kind") == 12);
    CHECK(symbols.at(3).at("detail") == "(int a, int b) -> int");
}

TEST_CASE("lsp: 補完", "[lsp]") {
    const TempDir dir{"completion"};
    const std::string uri = dir.uri("a.kirx");
    // 書きかけの行 line を main の中に置いたソース（行 9 が書きかけの行）
    const auto source = [](const std::string& line) {
        return "import std.math;\n"
               "struct Vec2 {\n"
               "    f64 x;\n"
               "    f64 length() const => x;\n"
               "    static Vec2 zero() => Vec2{x: 0.0};\n"
               "};\n"
               "enum Color { Red, Green };\n"
               "void main() {\n"
               "    Vec2 v = Vec2.zero();\n"
               "    " +
               line +
               "\n"
               "    string s = \"a\";\n"
               "}\n";
    };
    Server server;
    initialize(server);
    (void)server.handle(notification("textDocument/didOpen", open_params(uri, source(""))));
    std::int64_t version = 1;
    // line を書いた後の、その行の終わりでの補完
    const auto complete = [&](const std::string& line) {
        (void)server.handle(
            notification("textDocument/didChange", change_params(uri, ++version, source(line))));
        return result_of(server, position_request(11, "textDocument/completion", uri, 9,
                                                  static_cast<int>(line.size()) + 4));
    };
    CHECK(labels(complete("v.")) == std::vector<std::string>{"x", "length"});
    CHECK(labels(complete("v.le")) == std::vector<std::string>{"x", "length"});
    const Json string_members = complete("\"abc\".");
    CHECK(has_label(string_members, "len"));
    CHECK(has_label(string_members, "trim"));
    CHECK(labels(complete("Color.")) == std::vector<std::string>{"Red", "Green"});
    CHECK(has_label(complete("math."), "sqrt"));
    CHECK(labels(complete("Vec2.")) == std::vector<std::string>{"zero"});
    CHECK(has_label(complete("math::"), "sqrt"));
    CHECK(has_label(complete("math::sq"), "sqrt"));
    CHECK(labels(complete("Vec2::")) == std::vector<std::string>{"zero"});
    CHECK(labels(complete("Color::")) == std::vector<std::string>{"Red", "Green"});
    CHECK_FALSE(has_label(complete("v::"), "length"));
    CHECK(has_label(complete(""), "impl"));
    CHECK(has_label(complete(""), "pub"));
    CHECK(has_label(complete(""), "part"));

    // 名前の補完: 前に宣言した変数、トップレベルの宣言、キーワード（後の変数は出ない）
    const Json names = complete("");
    CHECK(labels(names).front() == "v");
    CHECK(has_label(names, "main"));
    CHECK(has_label(names, "Vec2"));
    CHECK(has_label(names, "math"));
    CHECK(has_label(names, "while"));
    CHECK(has_label(names, "i64"));
    CHECK_FALSE(has_label(names, "s"));
}

TEST_CASE("lsp: std.simd の公開 API を補完する", "[lsp]") {
    const TempDir dir{"simd_completion"};
    const std::string uri = dir.uri("a.kirx");
    Server server;
    initialize(server);
    const std::string source = "import std.simd;\nvoid main() {\n    simd.\n}\n";
    (void)server.handle(notification("textDocument/didOpen", open_params(uri, source)));
    const Json items = result_of(server, position_request(11, "textDocument/completion", uri, 2, 9));
    CHECK(has_label(items, "f32x4"));
    CHECK(has_label(items, "load"));
    CHECK(has_label(items, "store"));
    CHECK_FALSE(has_label(items, "copy4"));
}
