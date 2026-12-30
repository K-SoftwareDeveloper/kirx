# 変更履歴

v0.3.2 までは kirsch という名前だった。以下の古い版の項目は、当時の名前のまま残している。

## 未リリース

## v0.8.0（2026-12-30）

ゲーム開発向けの並列処理、性能計測、Release ビルドの最適化、デバッグ支援を拡充しました。

### 並列処理と性能計測

- ランタイムにワークスティーリング方式の `JobSystem` とワーカーごとの Arena を追加しました（#215）。
- ゲームループのフレーム処理時間と定常状態のメモリ確保を計測し、C++ の実装と比較するベンチマークを追加しました（#216）。
- 増分ビルドの所要時間を計測し、クリーンビルドとの動作の一致を確認するツールを追加しました（#217）。
- C++ 側からフレーム単位の CPU 処理時間とメモリ使用状況を記録し、CSV に出力できるようになりました（#221）。

### ビルドとデバッグ

- C++ バックエンドのプロジェクトで、Clang・GCC を使った Release ビルドのリンク時最適化（LTO）とプロファイルに基づく最適化（PGO）を選択できるようになりました（#219）。
- 最適化を有効にしたままデバッグ情報を付ける Release ビルドに対応し、VS Code のデバッグ設定例を追加しました（#220）。
- Vulkan と DirectX 12 に GPU デバッグマーカーとリソース名の設定機能を追加しました。RenderDoc・PIX を使ったキャプチャ手順も掲載しています（#222）。
- Vulkan の三角形サンプルで、開発中にシェーダーと背景色を再読み込みできるようになりました（#223）。

使い方は [ゲームの性能計測](docs/game-performance.md) と [デバッグガイド](docs/debugging.md) を参照してください。

### 既知の問題と対応範囲

- コピーと参照カウントの削減に関する追加の最適化は、この版には含まれていません（[#218](https://github.com/K-SoftwareDeveloper/kirx/issues/218)）。
- Vulkan のホットリロード試験で、終了時に 128 バイトのメモリリークが報告されています。原因は調査中です（[#239](https://github.com/K-SoftwareDeveloper/kirx/issues/239)）。
- VS Code での操作確認と、GPU 実機での RenderDoc・PIX の検証は継続中です。

## v0.7.0（2026-12-25）

- `shader.compiler` で GLSL から SPIR-V、HLSL から DXIL を生成できます。コンパイルエラーには元のファイル名と行番号が表示されます（#207）。
- `image.decode` で PNG・JPEG を RGBA8、HDR を RGBA32F として読み込めます（#208）。
- `font.text` で日本語と英数字のグリフを計測し、アトラスにまとめて描画できます（#209）。
- `audio.sound` で BGM のループ再生、効果音の同時再生、音量と音源位置の調整ができます。デバイスを使わないオフライン処理にも対応しました（#210）。
- `gfx.input` でキーやボタンの押下・解放、ゲームパッドの接続・切断を検出できます。スティックのデッドゾーンも設定できます（#211）。
- `gltf.model` で glTF 2.0 と GLB の静的メッシュ、ノード変換、マテリアルを読み込めます。外部の PNG を使って立方体を描く Vulkan の例を追加しました（#212）。
- `imgui.panel` でフレームレートや描画回数を表示できます。Vulkan と DirectX 12 の描画例を追加しました。Windows では WARP で検証し、物理 GPU では未検証です（#213）。
- `compression.zstd` でバイト列やファイルを圧縮・展開できます。展開後のサイズに上限を設定できます（#214）。

## v0.6.0（2026-12-21）

- Vulkan で頂点とインデックスをステージングバッファから転送し、型付きハンドルで四角形を描画できます（#201）。
- Descriptor Set、Uniform Buffer、Texture、Sampler、Push Constants を追加しました。Dynamic Rendering で深度付きの立方体を描く例を同梱しています（#202）。
- Synchronization2 と Timeline Semaphore に対応しました。Compute Shader でインスタンスの位置を計算し、生成したミップマップを使って描画できます（#203）。
- 直接描画と間接描画の両方でインデックスの有無を選べます。間接描画の引数は型付きで、位置とサイズを検査します（#204）。
- DirectX 12 で頂点・インデックス・定数バッファの転送とバインド、フェンスを使った読み戻しに対応しました（#205）。
- DirectX 12 のテクスチャ付きメッシュ描画、深度テスト、Compute Shader に対応しました。Windows では WARP で検証し、物理 GPU では未検証です（#206）。

## v0.5.0（2026-12-20）

- `math.vector` に `Vec2`、`Vec3`、`Vec4`、`IVec2` を追加しました。位置や速度をベクトルで表し、内積や正規化、反射などを計算できます（#196）。
- `math.matrix` に `Mat3`、`Mat4`、`Quat`、`Transform` を追加しました。回転の補間、モデル変換、カメラのビュー行列と射影行列の作成に使えます（#197）。
- `math.geometry` でレイと箱・平面の交差判定や、視錐台を使った描画対象の絞り込みができるようになりました（#198）。
- `math.simd` で同次座標を一括変換できます。CPU とビルド環境に応じて SSE2、AVX、NEON、スカラー処理を選びます（#199）。
- `std.simd` に 4 個の単精度浮動小数点数をまとめて扱う `f32x4` を追加しました。`unsafe` を使わずに読み書きと四則演算ができます（#200）。

## v0.4.0（2026-12-20）

- ゲームの更新ループなどでヒープ確保を避けるため、関数属性 `noalloc` を追加しました。確保の可能性がある場合は E0364 で呼び出し経路を表示します（#195）。
- `KIRX_TRACE_OWNERSHIP=1` で借用・共有・移動・値コピーを表示できます。`std.memory` で List・Map・Set の COW 複製回数とバイト数を計測できるようになりました。大きな暗黙コピーは W0004 で警告します（#194）。
- 固定長配列と List の一部を要素のコピーなしで参照する `Slice<T>` と `Span<T>` を追加しました。List には `reserve`、`capacity`、`clear_keep_capacity` を追加しました（#192、#193）。
- `std.memory.aligned_buffer`、カスタムアロケータ、フレーム単位で再利用できる Arena、世代付きハンドルを持つ固定容量の `memory.pool` を追加しました（#189、#190、#191）。

- macOS の新規導入で、KIRX 本体のビルドに使う vcpkg を CI と同じ版に固定しました。依存関係の導入に失敗した場合は、ログの末尾も表示します（#187）。
- `kirx update` で、利用者が `VCPKG_ROOT` に指定したリポジトリを自動更新しないようにしました（#188）。
- Windows で実行中の `kirx.exe` を退避してから更新し、インストールに失敗した場合は元の実行ファイルを戻すようにしました（#188）。

新しいメモリ管理 API は既定の C++23 バックエンド向けです。`noalloc` の検査は実験的な LLVM バックエンドでも動作します。

## v0.3.6（2026-12-18）

- LLVM バックエンドの Release モードで、複数モジュールやローカル依存を持つプロジェクトの `kirx build --release --llvm` と `kirx run --release --llvm` に対応しました。
- 単一ファイルの LLVM ビルドでは、条件が揃えばコンパイル済みのランタイムを再利用します。プロジェクトでは Ninja が再コンパイルを管理します。
- LLVM から対応する型の `extern cpp` 自由関数と定数を使えます。C 互換構造体の値渡しにも対応し、LLVM とネイティブのレイアウトを実行時に照合します。非自明な C++ オブジェクトや外部メソッドは未対応です。
- LLVM で Vulkan の三角形サンプルを描画し、C++ バックエンドと画素が一致することをテストで確認します。
- LLVM バックエンドにクラスのデストラクタ、ジェネリック型の追加機能、async の中断と再開を追加しました。既定のバックエンドは引き続き C++ です。
- Windows のプロジェクトビルドで、更新時刻が同じ場合にも最新の実行ファイルを出力するようにしました。
- 公式サイトと日英の入門ガイド、言語リファレンス、標準ライブラリの閲覧画面を刷新しました。

## v0.3.5（2026-12-14）

- 日英の入門ガイドを、挿絵と確認問題が付いた全 4 章・22 レッスンの形式に変更しました。
- パスとディレクトリを扱う `std.fs`、JSON を読み書きする `std.json`、子プロセスを起動する `std.process` を追加しました。
- スコープ内のタスクで `async` と `await` に対応しました。結果を待つ間はコルーチンを中断し、完了時に再開します。
- C++ 連携に `kirx import-cpp` と `kirx export-cpp` を追加し、C++ テンプレートの明示的な特殊化に対応しました。
- Vulkan の低レベルバインディングと専用ガイド、Windows 向けの Direct3D 12・DXGI バインディングと三角形の描画例を追加しました。
- プロジェクトの通常ビルドで Ninja を直接実行し、増分ビルドにランタイムのプリコンパイル済みヘッダを導入しました。
- KIR から LLVM IR を直接生成する実験的なバックエンドを追加しました。単一ファイルで `kirx run hello.kirx --release --llvm` を試せます。Clang が必要です。継承、デストラクタ、非同期処理などは未対応で、一部のメモリは終了まで保持されます。既定のバックエンドは C++23 です。

## v0.3.4（2026-12-12）

### 修正

- メソッドやコンストラクタで、名前だけで指定したフィールドにも `null` や空のリスト `[]` を代入できるようにした（#173）。
- private または protected のコンストラクタをクラスの外から呼んだときの英語エラー E0337 を修正した（#174）。
- `kirx fmt` で引数が複数行にまたがる関数やメソッドを整形しても、本体と閉じ波括弧の字下げが崩れないようにした。同梱の GLFW・Vulkan ライブラリも整形した（#175）。

## v0.3.3（2026-12-12）

### 名前

- 言語の名前を kirsch から **kirx**（キルクス）に変えた。由来は、ドイツ語でさくらんぼを表す Kirsch
  - コマンド: `kirsch` → `kirx`
  - ソースファイルの拡張子: `.kirsch` → `.kirx`
  - パッケージの設定ファイル: `kirsch.toml` → `kirx.toml`、`kirsch.lock` → `kirx.lock`
  - 生成する C++ の名前空間: `::kirsch` → `::kirx`、ランタイムのヘッダ: `kirsch/*.hpp` → `kirx/*.hpp`
  - 環境変数: `KIRSCH_*` → `KIRX_*`（`KIRSCH_HOME` → `KIRX_HOME` など）
  - 入れる場所: `~/.kirsch` → `~/.kirx`
  - エディタの対応: VS Code 拡張（`kirx.vsix`）、tree-sitter の文法（`tree-sitter-kirx`）、Neovim・Helix・Emacs（`kirx-mode`）
- 前の版から移るとき: install.sh を実行し直して kirx を入れる。そのあと、`.kirsch` のファイルの拡張子を `.kirx` に、`kirsch.toml` の名前を `kirx.toml` に変える。古い `~/.kirsch` と、`<prefix>/bin/kirsch` は消してよい

### インストーラーとサイト

- インストーラーが改名前のタグを選び、`kirx` の代わりに `kirsch` が入る問題を修正した。入門ガイドのコマンドで kirx をインストールできる
- 日英の公式サイトを刷新した。トップからサンプルを保存でき、実行結果とインストール手順も確認できる

## v0.3.2（2026-12-12）

### プラットフォーム

- macOS（Apple Silicon。Xcode 16.3 以上の Apple Clang か Homebrew の LLVM）と Windows（MSYS2 の UCRT64 / CLANG64 の GCC・Clang）に対応した（#101）。MSVC にはまだ対応しない
- Windows では、実行ファイルに `.exe` を付け（`kirsch build a.kirsch` は `a.exe`、プロジェクトは `target/debug/<name>.exe`）、MinGW の DLL なしで動くよう静的にリンクする。標準出力は `\n` を `\r\n` に変えずに書き、コンソールは UTF-8 にする
- install.sh: macOS では Homebrew、Windows では MSYS2 の pacman で、要る道具を入れる。Windows の既定のコンパイラは Clang と lld（どんな文字のパスも扱える。GCC は引数を ANSI のコードページで扱う）。vcpkg のライブラリも Clang と lld でビルドする triplet `x64-mingw-clang-static` を同梱する（GCC を使うときは `x64-mingw-static`）
- `kirsch bindgen`: macOS の `libclang.dylib` と Windows の `libclang.dll` を探す
- Windows で、ASCII でない文字を含むパス（日本語のディレクトリ・ファイル名など）を扱えるようにした（kirsch.exe はアクティブなコードページを UTF-8 にするマニフェストを埋め込む。Windows 10 1903 以上）。GCC（引数を ANSI のコードページで扱う）でも、実行ファイル・オブジェクトを ASCII のパスに書かせ、`-pipe` で一時ファイルを使わず、`%TEMP%` には短いパスを渡す。リンクは lld があれば使う（install.sh が入れる）
- `kirsch lsp`: Windows のパス（`file:///c%3A/...`）を扱う
- CI に macOS と Windows のジョブを加えた
- 同梱の gfx（GLFW・Vulkan）を macOS（MoltenVK）と Windows でも使えるようにした。macOS では Homebrew の libvulkan / MoltenVK を探して読み込み、portability の拡張（`VK_KHR_portability_enumeration`・`VK_KHR_portability_subset`）があれば有効にする
- Windows では、`[system.dependencies]` のライブラリを静的にリンクするのに要るもの（pkg-config の `--static` の分）もリンクする

### ドキュメント

- サイトに「ライブラリ」のページを加え、標準ライブラリと同梱のライブラリのすべての関数・メソッドの形・引数・戻り値・panic する条件・実行例を載せた
- 言語リファレンス・入門ガイド・ツールのページを詳しく書き直した（すべてのサブコマンドとオプション、kirsch.toml、環境変数、エラーと警告の番号の一覧）。例はすべて実際のコンパイラで動かして出力を確かめている

## v0.3.1（2026-12-11）

### 言語

- C の構造体（コンストラクタのない `extern cpp` の struct）のフィールドにデフォルト値を書けるようにした。リテラルで書かなかったときはその値を入れる（仕様 §9.4）

### ツール

- `kirsch lsp`: 定義へ移動（`textDocument/definition`）、参照の一覧（`references`）、同じ名前のハイライト（`documentHighlight`）、名前の変更（`prepareRename` / `rename`）、補完（`completion`）、ドキュメントシンボル（`documentSymbol`）に対応した。プロジェクトではモジュールをまたいで働く。リネームは自分のプロジェクトのファイルだけを書き換え、`extern cpp` とほかのパッケージの宣言は変えない
- tree-sitter 文法（editors/tree-sitter-kirsch）を加えた。色付け・名前の有効範囲・折りたたみ・字下げのクエリ付き
- VS Code 以外のエディタの設定を加えた: Neovim（editors/neovim）、Helix（editors/helix）、Emacs（editors/emacs）。使い方は editors/README.md
- VS Code 拡張: Marketplace に公開するための情報（アイコンなど）と、公開するワークフロー（手で動かす）を加えた
- `kirsch bindgen --vk-xml <vk.xml>`: Vulkan の仕様の XML の情報も使って、使いやすい宣言を生成する。struct の sType の決まった値はフィールドのデフォルト値に、末尾の省略できる引数（`pAllocator` など）はデフォルト引数にする。配列の長さから、List を返す関数（`vkEnumeratePhysicalDevicesList(instance)`。2 回呼ぶ）と List を受け取る関数（`vkQueueSubmitList(queue, [submit], fence)`）も生成する（仕様 §9.5）

### 同梱のライブラリ

- gfx: 生の層 `gfx.raw.vk` を vk.xml の情報も使って生成し直した（sType を書かずに struct を作れる、`vk.vkDestroyInstance(instance)` のように pAllocator を省ける、`vk.vkEnumeratePhysicalDevicesList(instance)` などの List を返す関数）。安全な層 `gfx.vulkan` もそれを使って書き直した
- gfx: 使っている他のソフトウェア（GLFW・Vulkan-Headers・volk）とそのライセンスの文面を lib/gfx/THIRD_PARTY_NOTICES.md にまとめ、README にライセンスの節を加えた

## v0.3.0（2026-12-10）

### 互換性のない変更

- ソースファイルの拡張子を `.ks` から `.kirsch` に変えた。`.ks` のファイルは読まない（`kirsch build` などに渡すと、プロジェクトの引数として扱われる）。プロジェクトの入口も `src/main.kirsch`・`src/lib.kirsch` になる。今までのファイルは `.kirsch` に名前を変えてほしい

### ツール

- メッセージを英語と日本語で出せるようにした。**既定は英語**（今までは日本語だけ）。kirsch.toml の `[package] lang = "ja"` か、環境変数 `KIRSCH_LANG=ja` で日本語にする。エラー・警告・ヘルプ、言語サーバーの診断とホバー、生成したプログラムの panic が切り替わる（仕様 §11.1）
- 同梱のライブラリ gfx のエラーの文、install.sh・`kirsch update` の表示、kirsch が生成するファイル（kirsch.lock・CMakeLists.txt・生成した C++・bindgen の出力）のコメント、サンプル（examples/gfx）の表示を英語にした
- VS Code 拡張: 表示を英語にし、VS Code の表示言語が日本語なら日本語で出すようにした
- サイト: 英語版を加えた（既定。日本語版は `/kirsch/ja/`）。各ページの右上で切り替えられる
- `install.sh`: kirsch と、kirsch に要るもの（C++ コンパイラ・CMake・Ninja・git・pkg-config・vcpkg、あると便利な GLFW・Vulkan のドライバ・libclang）をまとめて入れるセットアップのスクリプト。`curl -fsSL …/install.sh | sh` で使う（仕様 §11.5）
- `kirsch update`: kirsch を最新のリリースに更新する。新しい版に要る道具が足りなければ入れ、vcpkg も新しくする。`--check` で調べるだけ（E0022）

### セキュリティ

- kirsch.toml の依存の `git` / `rev` / `tag` / `branch` に `-` で始まる値を書くと、git がオプションとして読み、ビルドのときに任意のコマンドを実行できた問題を直した（その値を E0010 にし、`git clone` に `--` を付け、git の転送のしかたを https・http・ssh・git・file に絞った）。kirsch.lock のコミットも確かめる（E0017）
- `[cpp.dependencies]` の名前に `../` を書くと、vcpkg の外のファイルを CMake で読み込ませられた問題を直した（vcpkg・pkg-config の名前と版の形を確かめる。E0010）
- VS Code 拡張: `kirsch.path` を開いたフォルダの設定で変えられ、他人のリポジトリが起動するコマンドを差し替えられた問題を直した（ユーザー設定だけにした）。信頼していないフォルダでは言語サーバーを起動しない。vscode-languageclient を 12.0.0 にした（minimatch の脆弱性）
- install.sh: 全体を関数にして、ダウンロードが途中で切れたときに実行されないようにした。ダウンロードする CMake を SHA-256 で確かめる
- CI の GitHub Actions をコミットの SHA に固定し、Dependabot で更新を知らせるようにした。SECURITY.md（脆弱性の報告のしかた）を加えた

### 同梱のライブラリ

- `gfx.glfw`: 窓に作る描画の文脈を `WindowOptions.api`（`ClientApi.OpenGL`（既定）/ `OpenGLES` / `None`）で選べるようにした。`None` 以外なら窓を開いたときに今の文脈にする。`Window.swap_buffers`・`clear`・`make_context_current`、文脈のバージョン・`vsync` の設定を加えた
- `gfx.glfw`: 窓のシステム（X11 / Wayland）を `InitOptions.platform` で選べるようにした（GLFW 3.4 以上）
- 変わったところ: 窓は既定で OpenGL の文脈を作る。Vulkan で描く窓は `WindowOptions{api: glfw.ClientApi.None}` で開く（`Gpu.create_for_window` は文脈のある窓をエラーにする）

## v0.2.0（2026-12-10）

C++ との連携、並行・並列処理、C のライブラリを扱う機能と、ゲーム開発向けの同梱ライブラリ（GLFW・Vulkan）を加えた版。

### 言語

- `unsafe` ブロック / `unsafe` 関数、生ポインタ `*T` / `*const T`、`&x`、`*p`、ポインタ演算、`cast<T>(x)`
- C++ 連携（Phase 1）: `import cpp "<header>"`、`extern cpp "名前空間" { ... }` で C++ の関数と型を宣言して使う
  - C++ の型は kirsch の値として扱う（コンストラクタ・メソッド・static・フィールド・演算子）
  - C++ の例外は境界で捕まえて panic する（呼んだ .ks の行を表示する）
  - 生ポインタを受け渡す C++ の関数は `unsafe` の中でだけ呼べる
- 並行・並列処理
  - `shared class`（参照カウントがアトミックで、別のスレッドと共有できる class）と `const` のフィールド
  - 別のスレッドに渡せない値（普通の class など）を渡すとコンパイルエラー
  - `Mutex<T>`・`Atomic<T>`・`Channel<T>`
  - `std.thread`: `thread.scope`・`spawn`・`join`（構造化並行性）
  - 並列版のメソッド `par_map`・`par_filter`・`par_for_each`・`par_reduce`（スレッドプール）
- C のライブラリを扱う機能
  - `extern cpp` の定数（C のマクロ・enum の値）。C の enum は整数として扱う
  - C の構造体をフィールドの名前で作る（`Event{mode: 1}`。書かなかったフィールドは 0）
  - C の関数ポインタの型 `extern fn(...)` と、トップレベルの関数のコールバック
  - 固定長の配列 `T[N]`
  - `xs.as_ptr()` / `as_mut_ptr()`、`s.c_bytes()`、`p.read_c_string()`
- `module` を予約語から外した

### 標準ライブラリ

- `std.io` の `read_bytes` / `write_bytes`、`s.bytes()`、`List<u8>` の `utf8()`
- `std.time`: `monotonic`・`millis`・`sleep`
- 同梱のライブラリ `gfx`（import するだけで使える）
  - `gfx.glfw`: 窓・キーボード・マウス（GLFW）
  - `gfx.vulkan`: Vulkan で描く（スワップチェーンで窓に、またはオフスクリーンに描いて画素を読む）
  - `gfx.raw.glfw` / `gfx.raw.vk`: 生の層
  - サンプル: examples/gfx/（窓を開く・三角形を描く）

### ツール

- `[cpp.dependencies]` の C/C++ ライブラリを vcpkg で取得してビルドする（ベースラインを `kirsch.lock` に記録）
- プロジェクトの `src/` の `.cpp` を一緒にコンパイルする
- `kirsch add <名前> --git / --path`、`kirsch add --cpp <名前>`
- CI で ThreadSanitizer を使ったテスト（`tsan` のプリセット）
- `kirsch bindgen`: C のヘッダから `extern cpp` の宣言を生成する（libclang を実行時に読み込む）
- `[system.dependencies]`: システムのライブラリを pkg-config で探して使う
- 同梱のライブラリ（`share/kirsch/lib`）を、import したときに自動で依存に加える
- kirsch を作り直したときに、生成した C++ を作り直す（入力のハッシュに kirsch の実行ファイルを含める）

## v0.1.0（2026-12-10）

kirsch の最初の公開版。`.ks` のソースを C++23 に変換し、C++ コンパイラでネイティブの実行ファイルにする。

### 言語

- 組み込み型（整数・浮動小数・`bool`・`char`・`string`）、タプル、暗黙の数値変換なし、整数のオーバーフロー検出（デバッグ）
- 関数（オーバーロード、デフォルト引数、名前付き引数、`=>` の短い本体、`ref` / `const ref` 引数）
- 制御構文（`if`・`while`・C スタイルと範囲の `for`・分割代入・`defer`）
- 値型の `struct`（メソッド、演算子オーバーロード、static メンバ、`const` メソッド）
- 参照型の `class`（参照カウント、デストラクタ、単一継承、`virtual` / `override`、アクセス修飾子、`weak`）
- `interface`（struct / class が実装。動的ディスパッチとジェネリクスの制約）
- null 安全（`T?`、`?.`、`??`、`if (T x = opt)`）
- 値を持てる `enum` と、網羅性を検査する `match`（入れ子のパターン、リテラル）
- エラー処理: `Result<T, E>`、`?` による伝播、`unwrap` / `expect` など、panic
- ジェネリクス（関数・struct・class、制約 `Equatable` / `Comparable` / interface、型引数の推論）
- ラムダと関数型（自動キャプチャ、`[ref x]`、`escaping`）、リストのメソッド（`map`・`filter`・`reduce`・`sort` など）
- コレクション `List<T>` / `Map<K, V>` / `Set<T>`（COW の値型）
- 所有権: 最後の使用でのムーブ、コピーできない `unique struct`（デストラクタあり）
- 文字列補間と書式指定
- モジュール（1 ファイル 1 モジュール、`public`、循環 import の検出）

### 標準ライブラリ

- 文字列・文字のメソッド（`trim`・`replace`・`find`・`lines`・`parse_int` など）
- `std.math`、`std.io`（ファイル入出力は `Result` で返す）、`std.test`
- 組み込み関数 `print` / `println`

### ツール

- `kirsch new` / `build` / `run` / `test` / `fmt`
- `kirsch.toml` によるパッケージと、パス・git の依存（`kirsch.lock`）
- CMake + Ninja による差分ビルド（変わったモジュールだけコンパイルし直す）
- `#line` による .ks の行でのデバッグ（gdb / lldb）
- デバッグビルドでの循環参照のリークの報告
- 色付きの診断メッセージ（エラーコード付き）
- `kirsch lsp`: 言語サーバー（診断・整形・ホバー）
- VS Code 拡張（`editors/vscode`。色付けと `kirsch lsp` の起動。`.vsix` で配布）

### v0.1 に含めないもの

- C++ 連携（`extern cpp`、`import cpp`、vcpkg の依存、`kirsch add`）と `unsafe`（M8）
- 並行・並列処理（M9）
- macOS / Windows 対応
- LSP の補完・定義への移動・参照の一覧・リネーム、VS Code 以外のエディタ向けの文法
