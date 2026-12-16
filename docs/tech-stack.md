# kirx 技術スタック (v1.0)

> 状態: 確定（2026-12-07）。
> 最終更新: 2026-12-11
> 前提: 言語仕様は [spec.md](spec.md) v0.3

---

## 1. 全体構成

kirx のリポジトリで作るものは次の3つ。

| 成果物 | 内容 | 実装言語 |
|---|---|---|
| **`kirx` コマンド** | コンパイラとビルドツールを1つのバイナリにまとめたもの（`kirx build` の中でコンパイラが動く） | C++23 |
| **ランタイムライブラリ** (`kirx-rt`) | 生成された C++ コードが使う型（`Rc`, `Arc`, COW の `String` / `List` など） | C++23（ヘッダ中心） |
| **標準ライブラリ** (`std`) | `std.io`, `std.collections` などの kirx で書いた部分 | kirx + 一部 C++ |

```
 kirx build
   ├─ 1. kirx.toml を読む
   ├─ 2. .kirx → (字句解析 → 構文解析 → 意味解析 → KIR → C++ 生成) → .hpp/.cpp
   ├─ 3. ビルド用ディレクトリに CMakeLists.txt と vcpkg.json を生成
   └─ 4. CMake + Ninja + vcpkg を呼んで C++ をコンパイル・リンク
```

---

## 2. kirx コンパイラ本体

### 2.1 言語・ビルド

| 項目 | 選定 | 理由 |
|---|---|---|
| 実装言語 | **C++23** | spec §2 で決定済み。生成先と同じ言語なので、ランタイムの知識を共有できる |
| 対応する C++ コンパイラ | **Clang 19 以上 / GCC 14 以上**（開発は Clang が中心） | `std::expected`, `std::print`, `std::format` が揃う最低ライン。Clang 18 は `__cpp_concepts` が古く、libstdc++ の `<expected>` が使えない |
| ビルドシステム | **CMake + Ninja**（`CMakePresets.json` を使う） | C++ の定番。vcpkg との相性がよい |
| 依存ライブラリの取得 | **vcpkg**（manifest モード） | kirx 本体と同じ仕組みを自分でも使う |
| 例外 | **コンパイラ本体でも使わない**（`std::expected` で返す） | kirx の方針と揃える。ライブラリは例外なしの設定で使う |

### 2.2 字句解析・構文解析

| 項目 | 選定 | 理由 |
|---|---|---|
| 字句解析 | **手書き** | 文字列補間 `"{x}"` やネストしたコメントを素直に扱える |
| 構文解析 | **手書きの再帰下降 + 式は Pratt パーサ** | エラーからの回復と、わかりやすいエラーメッセージを作りやすい。パーサジェネレータに依存しない（Clang, rustc, Swift も手書き） |
| AST のメモリ | 自前のアリーナアロケータ | AST はコンパイル中ずっと生きるので、まとめて確保・まとめて解放するのが速くて簡単 |

### 2.3 意味解析・中間表現・コード生成

- 名前解決 → 型検査 → 所有権 / 最後の使用の解析 → **KIR**（型付き中間表現）→ C++ 生成、の順に段階を分ける。
- C++ の生成は文字列の組み立て（テンプレートエンジンなどは使わない）。`#line` を出力する。
- `--release --llvm` を選ぶと、同じ型検査済みの KIR から LLVM IR を直接生成する。IR の最適化とオブジェクト生成は Clang に任せる。既定は C++ バックエンドで、未対応の KIR を暗黙に C++ へ切り替えない。
- エラーメッセージは rustc 風（ソースの該当行を表示して下線を引く）。色は ANSI エスケープを直接出す。

### 2.4 外部ライブラリ（vcpkg で取得）

| 用途 | ライブラリ | 備考 |
|---|---|---|
| コマンドライン引数 | **CLI11** | サブコマンド（`build` / `run` / `add` …）を扱いやすい |
| TOML の読み書き | **toml++** | `kirx.toml` / `kirx.lock` 用。`TOML_EXCEPTIONS=0` で使う |
| JSON の生成 | **nlohmann/json** | `vcpkg.json` の生成、将来の LSP 用。`JSON_NOEXCEPTION` で使う |
| 子プロセスの起動 | **reproc++** | C++ コンパイラ・CMake・vcpkg の呼び出し |
| ハッシュ | **xxHash** | 差分ビルド（変更されたモジュールの検出） |
| テスト | **Catch2 v3** | 単体テスト |
| ヘッダ解析（Phase 2） | **libclang**（システムの LLVM を使う） | vcpkg の LLVM はビルドが非常に重いので使わない。Phase 1 では不要 |

文字列の書式化は C++23 標準の `std::format` / `std::print` を使い、`fmt` には依存しない。

### 2.5 テスト

| 種類 | 方法 |
|---|---|
| 単体テスト | Catch2（字句解析・構文解析など部品ごと） |
| スナップショットテスト | `tests/cases/*.kirx` をコンパイル・実行し、期待する出力と比べる。コメントに期待値を書く（`// expect: 42`、`// expect-error: E0123`） |
| 生成コードの検査 | 生成した C++ を `-Wall -Werror` でコンパイルする。**生成コードのコンパイルエラーは kirx のバグ**（spec §2） |
| メモリ安全性 | デバッグビルドで AddressSanitizer / UndefinedBehaviorSanitizer を有効にしてテストを回す |

### 2.6 コード品質

- `clang-format`（スタイルは設定ファイルで固定）
- `clang-tidy`
- CI: GitHub Actions（Linux / Clang と GCC の両方でビルド・テスト。macOS と Windows でも。§6.3）

---

## 3. ランタイムライブラリ (`kirx-rt`)

- **C++ 標準ライブラリ以外には依存しない。** kirx で作ったプログラムに余計な依存を持ち込まないため。
- `-fno-exceptions` でコンパイルできるように作る。

| kirx の機能 | ランタイムでの実装 |
|---|---|
| `class` | `kirx::Rc<T>`（非アトミックの参照カウント） |
| `shared class` | `kirx::Arc<T>`（アトミックの参照カウント） |
| `weak T?` | `kirx::Weak<T>` |
| `string` | 自前の COW 文字列（UTF-8、短い文字列はヒープを使わない SSO） |
| `List<T>` / `Map<K,V>` / `Set<T>` | 最初は `std::vector` / `std::unordered_map` を COW で包む。性能は後で改善 |
| `T?` | `std::optional<T>`（参照型は null ポインタで表現） |
| `Result<T, E>` | `std::expected<T, E>` |
| 文字列補間 | `std::format` |
| `panic` | メッセージを出して `std::abort()`。デバッグビルドではスタックトレースを表示（`std::stacktrace`） |
| スレッド | `std::jthread` の上に `thread.scope`、自前のスレッドプール（`par_map` 用）、`Mutex<T>`、`Channel<T>`、`Atomic<T>` |

---

## 4. ビルドツールとしての `kirx`

### 4.1 C++ のビルド方法

**内部で CMake を使う（ユーザーからは見えない）。**

- `kirx build` は `.kirx` から C++ を生成した後、ビルド用ディレクトリ（`target/`）に `CMakeLists.txt` と `vcpkg.json` を生成して、CMake + Ninja でビルドする。
- 理由: vcpkg のライブラリの多くは CMake 用の設定（`find_package`）しか提供していない。インクルードパスやリンク順を正しく得るには CMake を通すのが最も確実。
- 代償: ユーザーの環境に CMake と Ninja が必要になる（`kirx` が起動時に確認し、なければ案内を出す）。

不採用の案: CMake を使わず、`kirx` が Ninja のビルドファイルを直接生成し、ライブラリの情報は vcpkg がインストールした pkg-config ファイルから読む。CMake は不要になるが、pkg-config ファイルを持たないライブラリが使えない。

### 4.2 vcpkg の扱い

- 環境変数 `VCPKG_ROOT` があればそれを使う。なければ `kirx` が初回に `~/.kirx/vcpkg` へ自動で取得する（ユーザーが vcpkg を自分で入れなくてもよい）。
- `kirx.lock` に vcpkg のベースライン（コミット）を記録し、同じバージョンのライブラリでビルドできるようにする。

### 4.3 差分ビルド

- `.kirx` → C++ の変換: モジュールごとにソースと依存先のハッシュ（xxHash）を記録し、変わったものだけ変換し直す。
- C++ のコンパイル: Ninja に任せる。
- `ccache` があれば自動で使う。リンカは `mold` → `lld` → システムのもの、の順に見つかったものを使う。
- 今の実装（仮決め）: モジュールの間で型を共有するので、変換するときはすべてのモジュールを変換する。入力（kirx のバージョン・kirx.toml・`src/` の .kirx すべて）のハッシュが前回と同じなら変換を省き、変換したら生成したファイルのうちハッシュが変わったものだけを書き込む（Ninja は書き込んだファイルとそれをインクルードするものだけをコンパイルし直す）。記録は `target/kirx-state.txt`。変換を省いたときは前回の警告を表示し直さない。`ccache` は環境変数 `KIRX_NO_CCACHE` で止められる。

---

## 5. エディタ対応

v0.1 で LSP サーバーと VS Code 拡張を出す（2026-12-09 に決定。リリースより先に作る）。tree-sitter の文法と、VS Code 以外のエディタへの対応は v0.1 の後。

### 5.1 LSP サーバー（`kirx lsp`）

| 項目 | 方針 |
|---|---|
| 置き場所 | `kirx lsp` としてコンパイラに組み込む（`compiler/lsp/`）。字句解析・構文解析・意味解析・整形をそのまま使い回す |
| 通信 | 標準入出力の JSON-RPC 2.0（`Content-Length` ヘッダ付き）。JSON は **nlohmann/json**（すでに依存にある。`JSON_NOEXCEPTION` で使う） |
| 処理のしかた | 1 スレッドでメッセージを順に処理する。解析は保存を待たず、変更のたびに走らせる（重くなったら、たまった変更をまとめて最後の 1 回だけ解析する。速度の工夫は後回し） |
| ドキュメントの同期 | 全文同期（`TextDocumentSyncKind.Full`）。開いているファイルは、ディスクの内容の代わりにエディタの内容を使う（`SourceManager::add_file`） |
| 解析の単位 | ファイルから上へ `kirx.toml` を探す。見つかればプロジェクトの全モジュールを解析し、なければそのファイル 1 つだけを解析する |
| 位置の単位 | LSP 3.17 の `positionEncoding` で UTF-8 を選べるクライアントなら UTF-8、そうでなければ UTF-16。kirx 内部のバイトオフセットとの変換は 1 か所にまとめる |
| v0.1 の機能 | 診断（`publishDiagnostics`）、整形（`textDocument/formatting`）、ホバー（`textDocument/hover`） |
| v0.1 の後に加えた機能 | 定義へ移動（`definition`）、参照の一覧（`references`）、ハイライト（`documentHighlight`）、リネーム（`prepareRename` / `rename`）、補完（`completion`）、ドキュメントシンボル（`documentSymbol`） |

- **診断**: 今のコンパイラの診断（`diag::Diagnostic`）をそのまま LSP の形に直す。エラーコード（`E0303` など）は `code` に、主な位置は `range` に、ほかのラベルは `relatedInformation` に、`note` / `help` は本文の後ろに付ける。
- **整形**: `kirx fmt` と同じ整形器（`format::format`）を使い、ファイル全体を置き換える編集を 1 つ返す。構文エラーで整形できないときは、何も変えない。
- **ホバー**: カーソルの位置にあるいちばん内側の式・宣言を探し、式なら型（`Analysis::type_of`）、名前なら宣言の形（関数の引数と戻り値、フィールドの型など）を Markdown で返す。`///` のドキュメントコメントを出すのは v0.1 の後。
- **名前の出現の索引**（`compiler/lsp/index.cpp`）: AST をすべてたどり、意味解析の結果（`symbol_of`・`member_of`・`type_symbol_of` など）から「どの名前がどの宣言を指すか」を集める。定義へ移動・参照の一覧・ハイライト・リネームはこれを使う。コンストラクタ・デストラクタの名前は class を、override したメソッドは元のメソッド（interface のメソッドを実装したものは interface のメソッド）を指すものとしてまとめる。要求のたびに作り直す（速度の工夫は後回し）。
- **リネーム**: 索引の出現をすべて書き換える `WorkspaceEdit` を返す。新しい名前が識別子でないか予約語なら `InvalidParams`。`extern cpp` の宣言（C++ の名前とつながっている）と、ほかのパッケージ（依存・同梱のライブラリ）のファイルに出現があるものは `RequestFailed` にする。
- **補完**: `.` の後なら、左の式の型のメンバ（フィールド・メソッド・組み込みの型のメンバ・標準ライブラリのメソッド）。左が型の名前なら static メンバか enum のケース、import したモジュールの別名ならその公開された名前。それ以外は、その位置で使える変数（前に宣言したものだけ）、メソッドの中なら自身のメンバ、モジュールのトップレベルの宣言、import した名前、組み込みの型、キーワード。絞り込みはクライアントに任せる。
- **ドキュメントシンボル**: AST だけから、トップレベルの宣言とそのメンバ（フィールド・メソッド・enum のケース）を木にして返す。

### 5.2 VS Code 拡張

| 項目 | 方針 |
|---|---|
| 置き場所 | `editors/vscode/` |
| 言語 | TypeScript。**vscode-languageclient** で `kirx lsp` を起動する。esbuild で 1 ファイルにまとめる |
| 色付け | TextMate 文法（`kirx.tmLanguage.json`）。tree-sitter は使わない（tree-sitter 文法はほかのエディタ用。§5.4） |
| そのほか | `.kirx` の関連付け、コメント・括弧の設定（`language-configuration.json`）、`kirx` コマンドの場所の設定（`kirx.path`。なければ `PATH` から探す） |
| 配布 | `.vsix` ファイルを作って GitHub Release に置く。Marketplace（publisher `kirx-lang`）へは、手で動かすワークフロー（`.github/workflows/vscode-publish.yml`。Secrets の `VSCE_PAT` を使う）で公開する |
| 開発に要るもの | Node.js と npm（拡張のビルドにだけ使う。kirx 本体のビルドには要らない） |

### 5.3 テスト

- 単体テスト（Catch2）: JSON-RPC の読み書き、位置の変換（UTF-8 / UTF-16）、診断の変換。
- CLI テスト（`tests/cli/lsp.cmake`）: `kirx lsp` に決まった一連のメッセージを流し、返ってきた JSON を確かめる。
- VS Code 拡張: v0.1 では手で確かめる（自動テストは後回し）。
- tree-sitter 文法: `tree-sitter test`（`editors/tree-sitter-kirx/test/corpus`）。CI はコミットした生成物（`src/`）が grammar.js と合っているかも確かめる。

### 5.4 tree-sitter 文法とほかのエディタ

| 項目 | 方針 |
|---|---|
| 置き場所 | `editors/tree-sitter-kirx/`（文法）、`editors/neovim/`・`editors/helix/`・`editors/emacs/`（各エディタの設定） |
| 文法 | `grammar.js`。コンパイラの構文解析と同じ形を目指すが、色付け・折りたたみ・字下げのためのもの（誤りの検査は `kirx lsp`）。入れ子のブロックコメントだけ外部スキャナ（`src/scanner.c`）で読む |
| 生成物 | `tree-sitter generate` が作る `src/parser.c` などもコミットする（Helix や nvim-treesitter はリポジトリの `src/` をそのままビルドする）。tree-sitter-cli は `package.json` で版を固定する |
| クエリ | `queries/`（nvim-treesitter のキャプチャの名前）。Helix 用は名前を置き換え、パターンの順を逆にしたもの（`editors/helix/queries/kirx/`） |
| 開発に要るもの | Node.js と npm（文法を変えるときだけ。kirx 本体のビルドには要らない） |

---

## 6. 対象プラットフォーム

Linux（x86_64 / aarch64）・macOS（Apple Silicon）・Windows（x86_64）に対応する（#101。v0.1 の
あいだは Linux だけだった）。

| OS | kirx のビルドと、生成した C++ のコンパイルに使うもの | 道具を入れるもの |
|---|---|---|
| Linux | Clang 19 以上か GCC 14 以上 | install.sh（pacman・apt・dnf・zypper） |
| macOS | Xcode 16.3 以上の Apple Clang（17。LLVM 19 にあたる）か、Homebrew の LLVM | install.sh（Homebrew） |
| Windows | MSYS2 の UCRT64（GCC 14 以上）か CLANG64（Clang 19 以上） | install.sh を MSYS2 のシェルで（MSYS2 の pacman） |

### 6.1 方針（仮決め。サンプルで確かめてから見直す）

- **Windows は MSYS2 の MinGW-w64 を使い、MSVC には（まだ）対応しない。** 生成した C++ のコンパイルの
  オプション（`-std=c++23 -fno-exceptions -g` など）が GCC / Clang の形で、MSVC（cl.exe / clang-cl）
  では別の書き方になるため。MSVC で kirx をビルドしようとすると CMake がエラーにする。
- **Windows の既定のコンパイラは Clang（MSYS2 の UCRT64 の clang。libstdc++ を使う）と lld。**
  install.sh が入れ、kirx も clang++ を先に探す。GCC のドライバと binutils は引数・ファイル名を
  ANSI のコードページで扱うので、そのコードページで表せない文字のパスを扱えないため（下の「パスは
  UTF-8」）。GCC も使える（`CXX=g++`）。install.sh は GCC も入れる（GCC を使うときの vcpkg の
  triplet と、windres のため）。Windows では kirx 自身も、kirx が作るプログラムも、lld があれば
  lld でリンクする。
- Windows の vcpkg は MinGW の triplet を使う（vcpkg の既定は MSVC 用）。Clang を使うときは、ライブラリも
  Clang と lld でビルドする kirx の triplet `x64-mingw-clang-static`（`triplets/`。インストールすると
  `share/kirx/triplets`。`VCPKG_OVERLAY_TRIPLETS` で渡す）、GCC なら vcpkg の `x64-mingw-static`。
  GCC でビルドしたライブラリと Clang でビルドしたコードを混ぜると、GNU ld が形の違う COMDAT の
  セクション（inline 変数など）を多重定義にするため。kirx のビルドでは CMakeLists.txt が（コンパイラの
  名前に clang があるかで）、プロジェクトの `[cpp.dependencies]` では kirx が（使う C++ コンパイラで）
  選ぶ。`VCPKG_DEFAULT_TRIPLET` で変えられる。
- Windows では、kirx.exe も生成したプログラムも `-static` でリンクする（MSYS2 の外でも、MinGW の
  DLL なしで動くように）。実行ファイルには `.exe` を付ける（`kirx build a.kirx` は `a.exe`、
  プロジェクトは `target/debug/<name>.exe`）。
- Windows では、生成したプログラムの標準出力・標準エラー出力をバイナリモードにする（`\n` を `\r\n`
  に変えない。Linux・macOS と同じバイト列を書く）。コンソールの文字コードは UTF-8 にする。
- **Windows でも、パスは UTF-8 の文字列で扱う**（ASCII でない文字を含むパスのため）。
  - kirx.exe（と単体テスト）には、アクティブなコードページを UTF-8 にするマニフェスト
    （`compiler/platform/windows/utf8.manifest`）を埋め込む。ANSI の API（argv・`getenv`・`fopen`・
    `std::ifstream`・`_popen` など）の文字列も UTF-8 になる。Windows 10 1903 以上が要る。
  - 生成したプログラムには埋め込まない（ビルドに windres が要らないように）。ランタイムの `std.io` が、
    パスを UTF-16 に変えて `_wfopen` で開く。プログラムに書いた C++ のコードが ANSI の API を使うなら、
    そこでは ASCII でない文字を含むパスを扱えない。
  - 子プロセスは reproc が UTF-16 で起動する（`CreateProcessW`）。CMake・Ninja・Clang・lld は Unicode の
    パスを扱える。
  - MinGW の GCC のドライバ・collect2・binutils（as・GNU ld）は、引数・ファイル名・一時ディレクトリを
    ANSI のコードページで扱う。日本語版の Windows（CP932）の日本語のように、そのコードページで表せる
    文字なら問題ない。表せない文字のために、kirx は次のようにする:
    - 実行ファイルは ASCII のパスに書かせてから kirx が移す（1 つのファイルのビルドは作業
      ディレクトリ、プロジェクトは `target/<debug|release>/cmake/out/` から）。オブジェクトも相対パス
      （ASCII）で書かせる（1 つのファイルのビルドは作業ディレクトリでコンパイルし、プロジェクトは
      Ninja がビルドディレクトリからの相対パスで渡す）。
    - コンパイルには `-pipe` を付け、アセンブリを一時ファイルに書かせない。
    - `%TEMP%` が ASCII でなければ、その 8.3 形式の短いパス（ASCII なら）を `TMPDIR`・`TMP`・`TEMP`
      にしてコンパイラ・CMake を起動する（リンクのときの collect2 の一時ファイルのため）。
    - リンクは lld（`ld.lld`。install.sh が入れる）があれば `-fuse-ld=lld` で使う。
  - それでも GCC では、表せない文字を含むパスの、リンクするライブラリ（そういうパスのプロジェクトの
    `target/vcpkg_installed` など）・インクルードするヘッダ・短いパスのない `%TEMP%` は扱えない。
    そのため Windows の既定は Clang にしている（上）。CI では、ASCII でないパスのテスト
    （cli/unicode-path）を Clang と GCC の両方で回す（GCC では表せる範囲だけ）。
- Windows にシグナルはないので、`kirx run` はプログラムの終了コードをそのまま返す（Linux・macOS
  ではシグナルで止まったときに 128 + シグナル番号）。
- リンカ: Linux は速いリンカ（mold・lld）があれば使う。Windows は lld があれば使う（上の ASCII でない文字を含むパスのため）。macOS はシステムのリンカ。
- `kirx bindgen` の libclang は、macOS では `libclang.dylib`（Homebrew の llvm、Xcode）、Windows では
  `libclang.dll`（MSYS2、LLVM の公式のインストーラ）を探す。
- LSP の URI: Windows のパス `C:\me\a.kirx` は `file:///C:/me/a.kirx` にする。VS Code が送る
  `file:///c%3A/me/a.kirx` も読む。
- 浮動小数の `std::from_chars` がない標準ライブラリ（Xcode の libc++）では `strtod` で読む
  （`runtime/include/kirx/parse_float.hpp`）。

### 6.2 OS ごとに違う処理の置き場所

OS の API（`/proc/self/exe`、`_NSGetExecutablePath`、`GetModuleFileNameW`、`dlopen` / `LoadLibraryW`、
`isatty`、`mkdtemp`、PATH の区切りと PATHEXT など）を直接使うのは `compiler/platform/` だけにする。
ほかのコードは `kirx::platform` の関数を使う。生成したプログラムのランタイムで OS ごとに違うのは、
Windows の標準出力の設定（`runtime/include/kirx/io.hpp`）と、ファイルを開く関数（`open_file`。
`runtime/include/kirx/stdlib.hpp`）だけ。

### 6.3 CI

Linux のジョブ（§2.6。`.github/workflows/ci.yml`）に加えて、macOS（`macos-15`、Apple Clang、Debug）と Windows（`windows-2025`、
MSYS2 の UCRT64 の Clang、Debug）でビルドしてテストを回す。Windows では、kirx のコマンドのテスト（ラベル
`cli`）を GCC（`CXX=g++`）でも回す。サニタイザは Linux だけ。
同梱の gfx のテストは、macOS では Homebrew の GLFW・vulkan-loader・MoltenVK で、Windows では MSYS2 の
GLFW・vulkan-loader と mesa の lavapipe で回す（ランナーは管理者の権限で動き、そのときの Vulkan の
ローダーは `VK_DRIVER_FILES` などの環境変数を使わないので、lavapipe をレジストリに登録する）。

gfx の OS ごとの違いは `lib/gfx/src/gfx_vulkan_loader.h` にまとめる。macOS の Homebrew の libvulkan は
dlopen の既定の探す場所にないので、そこで探して volk と GLFW（3.4 以上の `glfwInitVulkanLoader`）に渡す。
MoltenVK は Vulkan の一部だけを持つ（portability）ので、インスタンスを作るときに
`VK_KHR_portability_enumeration` を、デバイスを作るときに `VK_KHR_portability_subset` を、あれば有効にする。

### 6.4 まだ対応していないもの

- Windows の `kirx update` は MSYS2 の `sh` が要る（MSYS2 のシェルから使う）。
- MSVC。

---

## 7. リポジトリ構成（案）

```
kirx/
├── CMakeLists.txt
├── CMakePresets.json
├── vcpkg.json
├── compiler/            # kirx コマンド本体
│   ├── source/          # ソースファイルの読み込み・位置情報（行・列）
│   ├── lexer/
│   ├── parser/
│   ├── ast/
│   ├── sema/            # 名前解決・型検査・所有権解析
│   ├── kir/             # 中間表現
│   ├── codegen/         # C++ 生成
│   ├── diag/            # エラーメッセージ
│   └── driver/          # kirx build / run / add などのコマンド
├── runtime/include/kirx/     # ランタイムライブラリ (kirx-rt)
├── std/                 # 標準ライブラリ (.kirx)
├── tests/
│   ├── unit/            # Catch2
│   └── cases/           # スナップショットテスト (.kirx)
└── docs/
    ├── spec.md
    └── tech-stack.md
```

---

## 8. 開発環境の現状（2026-12-07 時点）

| ツール | 状態 |
|---|---|
| Clang | 23.1.5 ✔ |
| GCC | 16.2.1 ✔ |
| CMake | 4.5.1 ✔ |
| Ninja | 1.13.2 ✔ |
| libclang | 23.1 ✔（Phase 2 で使う） |
| git | 2.56.1 ✔ |
| vcpkg | 2026-11-30 ✔（`~/.local/share/vcpkg`、`VCPKG_ROOT` を設定） |
| mold / lld / ccache | 未導入（なくても動く） |

---

## 9. 決定事項

| # | 項目 | 決定 |
|---|---|---|
| 1 | 対応するプラットフォーム | 最初は Linux (x86_64) のみ。#101 で macOS と Windows（MSYS2 の MinGW-w64。MSVC は対象外）に広げた（§6） |
| 2 | C++ のビルド方法 | 内部で CMake を使う（§4.1） |
| 3 | 対応する C++ コンパイラの最低バージョン | Clang 19 / GCC 14（当初は Clang 18 としたが、Clang 18 は libstdc++ の `std::expected` を使えないため引き上げた） |
| 4 | バージョン管理・CI | git + GitHub Actions |
| 5 | ライセンス | MIT / Apache-2.0 のデュアルライセンス |
