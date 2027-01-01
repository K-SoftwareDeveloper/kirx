# kirx lsp（docs/tech-stack.md §5.1）。
#
#   cmake -DKIRX=<kirx の実行ファイル> -DWORK=<作業ディレクトリ> -P lsp.cmake
#
# 標準入力に LSP のメッセージを流し、標準出力の応答と終了コードを確かめる。

cmake_minimum_required(VERSION 3.25)

if(NOT KIRX OR NOT WORK)
    message(FATAL_ERROR "KIRX と WORK を指定する")
endif()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")

function(lsp_frame out_var body)
    string(LENGTH "${body}" length)
    set(${out_var} "${${out_var}}Content-Length: ${length}\r\n\r\n${body}" PARENT_SCOPE)
endfunction()

function(kirx_lsp out_code out_text input)
    file(WRITE "${WORK}/input.txt" "${input}")
    execute_process(
        COMMAND "${KIRX}" lsp
        INPUT_FILE "${WORK}/input.txt"
        WORKING_DIRECTORY "${WORK}"
        RESULT_VARIABLE code
        OUTPUT_VARIABLE text
        TIMEOUT 30
    )
    set(${out_code} "${code}" PARENT_SCOPE)
    set(${out_text} "${text}" PARENT_SCOPE)
endfunction()

function(expect_eq what actual expected)
    if(NOT "${actual}" STREQUAL "${expected}")
        message(FATAL_ERROR "${what}: `${expected}` のはずが `${actual}`")
    endif()
endfunction()

function(expect_contains what text part)
    string(FIND "${text}" "${part}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "${what}: `${part}` が出ていない:\n${text}")
    endif()
endfunction()

set(init [=[{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}}]=])
set(initialized [=[{"jsonrpc":"2.0","method":"initialized","params":{}}]=])
set(shutdown [=[{"jsonrpc":"2.0","id":2,"method":"shutdown"}]=])
set(exit_msg [=[{"jsonrpc":"2.0","method":"exit"}]=])

set(input "")
lsp_frame(input "${init}")
lsp_frame(input "${initialized}")
lsp_frame(input "${shutdown}")
lsp_frame(input "${exit_msg}")
kirx_lsp(code out "${input}")
expect_eq("shutdown の後の exit の終了コード" "${code}" "0")
expect_contains("initialize の応答" "${out}" "Content-Length: ")
expect_contains("initialize の応答" "${out}" [=["positionEncoding":"utf-16"]=])
expect_contains("initialize の応答" "${out}" [=["serverInfo":{"name":"kirx"]=])
expect_contains("shutdown の応答" "${out}" [=[{"id":2,"jsonrpc":"2.0","result":null}]=])
expect_contains("従来の補完起動文字" "${out}" [=["triggerCharacters":["."]]=])

set(input "")
lsp_frame(input "${init}")
kirx_lsp(code out "${input}")
expect_eq("exit なしで入力が終わったときの終了コード" "${code}" "1")

set(input "")
lsp_frame(input "${init}")
lsp_frame(input "${exit_msg}")
kirx_lsp(code out "${input}")
expect_eq("shutdown なしの exit の終了コード" "${code}" "1")

if(WORK MATCHES "^/")
    set(work_uri "file://${WORK}")
else()
    set(work_uri "file:///${WORK}")
endif()
set(open_msg "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"${work_uri}/bad.kirx\",\"languageId\":\"kirx\",\"version\":1,\"text\":\"void main() { int x = true; }\\n\"}}}")
set(input "")
lsp_frame(input "${init}")
lsp_frame(input "${initialized}")
lsp_frame(input "${open_msg}")
lsp_frame(input "${shutdown}")
lsp_frame(input "${exit_msg}")
kirx_lsp(code out "${input}")
expect_eq("診断を送ったあとの終了コード" "${code}" "0")
expect_contains("診断の通知" "${out}" [=["method":"textDocument/publishDiagnostics"]=])
expect_contains("診断の通知" "${out}" "${work_uri}/bad.kirx")
expect_contains("診断の通知" "${out}" [=["code":"E0303"]=])

# part 内から親モジュールの宣言を参照する。
file(MAKE_DIRECTORY "${WORK}/modern/src/player")
file(WRITE "${WORK}/modern/kirx.toml" [=[[package]
name = "modern"
version = "0.1.0"
]=])
file(WRITE "${WORK}/modern/src/main.kirx" [=[part "player/combat.kirx";
class Player {
    int hp = 100;
};
enum Mode { Ready, Done }
fn main() {
    Player p = Player();
    p.combat.hit(1);
}
]=])
set(part_text [=[impl Player.combat {
    pub fn hit(n: int) {
        .hp -= n;
        auto mode = Mode::Ready;
    }
};
]=])
file(WRITE "${WORK}/modern/src/player/combat.kirx" "${part_text}")
set(part_uri "${work_uri}/modern/src/player/combat.kirx")
set(main_uri "${work_uri}/modern/src/main.kirx")
string(REPLACE "\n" "\\n" part_json "${part_text}")
set(modern_init [=[{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{"textDocument":{"completion":{"contextSupport":true}}}}}]=])
set(input "")
lsp_frame(input "${modern_init}")
lsp_frame(input "${initialized}")
lsp_frame(input "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"${part_uri}\",\"languageId\":\"kirx\",\"version\":1,\"text\":\"${part_json}\"}}}")

function(modern_request id method uri extra)
    set(message "{\"jsonrpc\":\"2.0\",\"id\":${id},\"method\":\"textDocument/${method}\",\"params\":{\"textDocument\":{\"uri\":\"${uri}\"}${extra}}}")
    lsp_frame(input "${message}")
    set(input "${input}" PARENT_SCOPE)
endfunction()

set(hp_position [=[,"position":{"line":2,"character":10}]=])
modern_request(10 hover "${part_uri}" "${hp_position}")
modern_request(11 definition "${part_uri}" "${hp_position}")
modern_request(12 documentSymbol "${part_uri}" "")
modern_request(13 completion "${part_uri}" [=[,"position":{"line":3,"character":25},"context":{"triggerKind":2,"triggerCharacter":":"}]=])
modern_request(14 completion "${part_uri}" [=[,"position":{"line":3,"character":26},"context":{"triggerKind":2,"triggerCharacter":":"}]=])
modern_request(15 prepareRename "${part_uri}" "${hp_position}")
modern_request(16 rename "${part_uri}" "${hp_position},\"newName\":\"health\"")
modern_request(17 documentSymbol "${main_uri}" "")
modern_request(18 completion "${part_uri}" [=[,"position":{"line":2,"character":9},"context":{"triggerKind":2,"triggerCharacter":"."}]=])
lsp_frame(input "${shutdown}")
lsp_frame(input "${exit_msg}")
kirx_lsp(code out "${input}")
expect_eq("新構文の LSP 終了コード" "${code}" "0")
expect_contains("コロンの補完起動" "${out}" [=["triggerCharacters":[".",":"]]=])

# 応答ごとに検証し、ほかの要求の結果による誤検出を避ける。
function(modern_response id result_var)
    string(REGEX MATCH "\\{\"id\":${id},\"jsonrpc\":\"2.0\",\"result\":[^\r\n]*" packet "${out}")
    if(NOT packet)
        message(FATAL_ERROR "LSP 応答 ${id} がない:\n${out}")
    endif()
    string(FIND "${packet}" "Content-Length:" next)
    if(NOT next EQUAL -1)
        string(SUBSTRING "${packet}" 0 ${next} packet)
    endif()
    string(JSON result GET "${packet}" result)
    set(${result_var} "${result}" PARENT_SCOPE)
endfunction()

modern_response(10 hover_result)
expect_contains("part のフィールドのホバー" "${hover_result}" "Player.hp")
modern_response(11 definition_result)
string(JSON definition_uri GET "${definition_result}" uri)
expect_eq("part から親への定義移動" "${definition_uri}" "${main_uri}")
modern_response(12 symbols_result)
string(JSON symbol_count LENGTH "${symbols_result}")
expect_eq("part の宣言数" "${symbol_count}" "1")
string(JSON symbol_name GET "${symbols_result}" 0 name)
expect_eq("グループのメソッド名" "${symbol_name}" "hit")
modern_response(13 first_colon)
string(JSON first_count LENGTH "${first_colon}")
expect_eq("単独コロンの補完候補数" "${first_count}" "0")
modern_response(14 scope_items)
expect_contains("二重コロンの enum 補完" "${scope_items}" "Ready")
expect_contains("二重コロンの enum 補完" "${scope_items}" "Done")
modern_response(15 prepare_result)
string(JSON placeholder GET "${prepare_result}" placeholder)
expect_eq("part のリネーム対象" "${placeholder}" "hp")
modern_response(16 rename_result)
string(JSON parent_edits LENGTH "${rename_result}" changes "${main_uri}")
string(JSON part_edits LENGTH "${rename_result}" changes "${part_uri}")
expect_eq("親の変更数" "${parent_edits}" "1")
expect_eq("part の変更数" "${part_edits}" "1")
modern_response(17 parent_symbols)
string(FIND "${parent_symbols}" "hit" leaked_method)
expect_eq("親のアウトラインに part のメソッドが混ざらない" "${leaked_method}" "-1")
modern_response(18 member_items)
expect_contains("part の先頭ドット補完" "${member_items}" "hp")
