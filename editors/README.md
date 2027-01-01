# エディタ

kirx は次の 2 つを組み合わせて使います。

- **言語サーバー `kirx lsp`** は kirx に組み込まれています。LSP に対応したエディタでは、起動するコマンドを `kirx lsp` に設定します。
- **色付け** には VS Code の TextMate 文法や [tree-sitter 文法](tree-sitter-kirx) を使います。

## `kirx lsp` でできること

| 機能 | LSP のメソッド |
|---|---|
| 書き間違いの波線 | `textDocument/publishDiagnostics` |
| 整形 | `textDocument/formatting` |
| ホバー | `textDocument/hover` |
| 定義へ移動 | `textDocument/definition` |
| 参照の一覧 | `textDocument/references` |
| 同じ名前のハイライト | `textDocument/documentHighlight` |
| 名前の変更 | `textDocument/prepareRename`、`textDocument/rename` |
| 補完 | `textDocument/completion` |
| ドキュメントシンボル | `textDocument/documentSymbol` |

`kirx.toml` のあるプロジェクトでは、`src/` のファイルと依存するパッケージをまとめて解析します。保存前の編集内容も解析に反映されます。

## 新構文での補完

| 入力 | 補完の対象 |
|---|---|
| `player.` | インスタンスのメンバと名前付きグループ |
| `player.combat.` | `combat` のメソッド |
| `. ` の空白を除いた先頭ドット | 現在のインスタンスのメンバ |
| `math::` | モジュールが公開している名前 |
| `Color::` | enum のケース |
| `Player::` | 静的メンバ |

補完コンテキストに対応するクライアントでは、2 個目のコロンを入力したときに `::` の補完が起動します。型注釈や名前付き引数の単独のコロンでは自動補完を起動しません。補完コンテキストを送信しないクライアントでも手動補完を利用できます。

## 分割した実装

`part` で読み込まれたファイルは親モジュールの一部として解析します。構成ファイルから親のフィールドへ定義移動でき、参照の検索とリネームもファイルをまたいで行えます。

アウトラインには、開いているファイルに記述された宣言を表示します。型宣言の外に置いた `impl` のメソッドは、そのファイルのトップレベルに表示します。

リネームは自分のプロジェクトのファイルだけを対象とします。`extern cpp` の宣言とほかのパッケージの宣言は変更できません。

## エディタごとの設定

| エディタ | 言語サーバー | 色付け | 設定 |
|---|---|---|---|
| VS Code | ✓ | TextMate | [vscode](vscode) |
| Neovim 0.11 以降 | ✓ | tree-sitter | [neovim](neovim) |
| Helix | ✓ | tree-sitter | [helix](helix) |
| Emacs 29 以降 | ✓（Eglot） | 正規表現 | [emacs](emacs) |

ほかのエディタでも、LSP クライアントから `kirx lsp` を標準入出力で起動できます。
