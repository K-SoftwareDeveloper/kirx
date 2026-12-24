# kirx

C++ の良いところを残し、悪いところを解消することを目指すプログラミング言語。kirx のソースは C++23 に変換してからネイティブコンパイルする。

> v0.3。値型・参照型（参照カウント）・enum とパターンマッチ・`Result` によるエラー処理・ジェネリクス・ラムダ・モジュールとパッケージ・標準ライブラリ・テスト・フォーマッタ・LSP に加えて、C++ ライブラリの呼び出し（vcpkg）、並行・並列処理、C のライブラリの取り込み（`kirx bindgen`）、ゲーム開発向けの同梱ライブラリ（GLFW・Vulkan）が使える。

```cpp
import std.math;

enum Shape {
    Circle(f64 radius),
    Rect(f64 w, f64 h),
};

f64 area(Shape s) => match (s) {
    Circle(r) => math.pi() * r * r,
    Rect(w, h) => w * h,
};

void main() {
    List<Shape> shapes = [Shape.Circle(1.0), Shape.Rect(2.0, 3.0)];
    for (auto s in shapes) {
        println("{area(s):.2}");
    }
}
```

## インストール

Linux・macOS（Homebrew）・Windows（MSYS2 の UCRT64 のシェル）で、kirx と、kirx に要るもの（C++ コンパイラ・CMake・Ninja・git・vcpkg など）をまとめて入れられる。

```sh
curl -fsSL https://raw.githubusercontent.com/K-SoftwareDeveloper/kirx/main/install.sh | sh
```

新しい版が出たら `kirx update`（要る道具も必要なら新しくする。`--check` で調べるだけ）。詳しくは[入門ガイド](docs/guide/getting-started.md)の 1 節。

## 使い方

```sh
kirx new myapp            # プロジェクトを作る
cd myapp
kirx run                  # ビルドして実行する（target/debug/myapp）
kirx build --release      # 最適化してビルドする（target/release/myapp）
kirx test                 # テストを走らせる
kirx fmt                  # 整形する
kirx add --cpp fmt        # vcpkg の C/C++ ライブラリを依存に加える
kirx bindgen glfw3.h --prefix glfw -o src/glfw.kirx       # C のヘッダから宣言を生成する
kirx lsp                  # 言語サーバー（エディタが起動する）
kirx update               # kirx を最新のリリースに更新する

kirx run hello.kirx           # ファイル 1 つでもビルド・実行できる
```

C++ コンパイラ（環境変数 `CXX`、なければ PATH の `clang++` → `g++` → `c++`）で、生成した C++ をコンパイルする。プロジェクトのビルドには CMake と Ninja を使う。

エラーなどのメッセージは既定で英語。日本語にするには、kirx.toml の `[package]` に `lang = "ja"` と書くか、環境変数 `KIRX_LANG=ja` を設定する（環境変数が優先）。

## ドキュメント

- [公式サイト](https://k-softwaredeveloper.github.io/kirx/)
- [入門ガイド](docs/guide/getting-started.md)
- [言語リファレンス](docs/reference.md)
- [デバッガで調べる](docs/debugging.md)
- [エディタ（VS Code・Neovim・Helix・Emacs）](editors/README.md)
- [サンプル: 窓と Vulkan の三角形](examples/gfx/)
- ゲーム開発用パッケージ　[シェーダー](lib/shader/)・[画像](lib/image/)・[フォント](lib/font/)・[音声](lib/audio/)・[入力例](examples/gfx/window/src/main.kirx)・[glTF](lib/gltf/)・[ImGui](lib/imgui/)・[圧縮](lib/compression/)
- [言語仕様](docs/spec.md)
- [技術スタック](docs/tech-stack.md)
- [実装タスク](docs/tasks.md)
- [変更履歴](CHANGELOG.md)

## 開発環境

必要なもの: Clang 19 以上または GCC 14 以上、CMake、Ninja、git、vcpkg（詳細は [技術スタック](docs/tech-stack.md)）。

macOS は Xcode 16.3 以上の Apple Clang でもよい。Windows は MSYS2 の UCRT64 のシェルで、Clang（既定。`CXX=clang++`）か GCC でビルドする（MSVC には対応しない。vcpkg の triplet は CMakeLists.txt が、Clang なら `x64-mingw-clang-static`（triplets/。ライブラリも Clang でビルドする）、GCC なら `x64-mingw-static` にする。vcpkg の準備は `bootstrap-vcpkg.bat`）。OS ごとの方針は [技術スタック §6](docs/tech-stack.md#6-対象プラットフォーム)。

あるとよいもの: libclang のヘッダ（`kirx bindgen`。Ubuntu: `libclang-19-dev`、Arch: `clang`）、pkg-config と GLFW（同梱の gfx ライブラリのテスト。Ubuntu: `pkg-config libglfw3-dev`、Arch: `pkgconf glfw`）、Vulkan のドライバ（gfx のテストで描画する。画面のない環境では mesa の lavapipe）。なければ、それを使うテストは登録しない。

vcpkg は manifest モードで使う。未導入なら次のように入れて、`VCPKG_ROOT` を設定する（場所は任意）。

```sh
git clone https://github.com/microsoft/vcpkg.git ~/.local/share/vcpkg
~/.local/share/vcpkg/bootstrap-vcpkg.sh -disableMetrics

# ~/.bashrc などに追加
export VCPKG_ROOT="$HOME/.local/share/vcpkg"
export PATH="$VCPKG_ROOT:$PATH"
```

### ビルド

`CMakePresets.json` に `debug` / `release` / `asan`（Debug + AddressSanitizer / UndefinedBehaviorSanitizer）/ `tsan`（Debug + ThreadSanitizer。スレッドを使うテストを、生成コードも ThreadSanitizer 付きで走らせる）の4つのプリセットがある。初回の configure で `vcpkg.json` の依存ライブラリが自動で取得される。

```sh
cmake --preset debug          # build/debug に configure
cmake --build --preset debug
ctest --preset debug
```

コンパイラを指定するときは `CXX=clang++ cmake --preset debug` のようにする。

ビルドした kirx は `build/debug/compiler/kirx` にある。開発中はソースツリーの `runtime/include` をランタイムとして使う。

### CI

GitHub Actions（[`.github/workflows/ci.yml`](.github/workflows/ci.yml)）で、push（`main`）と PR のたびに次の7通りでビルド・テストする。どれも警告をエラーとして扱う（`KIRX_WARNINGS_AS_ERRORS=ON`）。

| OS | コンパイラ | プリセット |
|---|---|---|
| Linux | GCC 14 / Clang 19（対応する最低バージョン） | `debug` / `asan` |
| Linux | Clang 19 | `tsan` |
| macOS | Apple Clang（Xcode） | `debug` |
| Windows | MSYS2 の UCRT64 の Clang（kirx のコマンドのテストは GCC でも） | `debug` |

## ライセンス

以下のどちらかを選んで利用できます（デュアルライセンス）。

- Apache License, Version 2.0（[LICENSE-APACHE](LICENSE-APACHE)）
- MIT License（[LICENSE-MIT](LICENSE-MIT)）

### コントリビューション

明示的な意思表示がない限り、あなたがこのプロジェクトに意図的に提出したコントリビューションは、Apache-2.0 ライセンスの定義に従い、追加の条件なしで上記のデュアルライセンスの下で提供されるものとします。

## セキュリティ

脆弱性は公開の Issue ではなく、GitHub の非公開の報告で知らせてください（[SECURITY.md](SECURITY.md)）。

### C++ から KIRX を呼ぶ

`lib.kirx` に `public i32 answer() { return 42; }` と書き、次の手順で呼び出せます。
出力先には新しいディレクトリを指定してください。KIRX 側に main は不要です。

```cpp
// host.cpp
#include "main.hpp"
int main() { return ks::f_answer() == 42 ? 0 : 1; }
```

```sh
kirx export-cpp lib.kirx -o generated
clang++ -std=c++23 -Iruntime/include -Igenerated host.cpp generated/main.cpp -o host
./host
```

`runtime/include` は同じ版の KIRX ソースツリーから指定します。
単一ファイルビルドと同じく入力ファイルのディレクトリから import を解決します。
依存モジュールがある場合は出力先のサブディレクトリも含め、すべての .cpp をリンクしてください。
生成ヘッダには内部宣言も含まれます。公開関数を呼び出し、コンパイラ更新時は再生成してください。

### C++ ヘッダから KIRX の宣言を生成する（実験的）

Python 3.10 以上と libclang、同じ版の Python バインディング（clang.cindex）が必要です。
次の例では demo.hpp と同じディレクトリに生成物を置きます。

```sh
kirx import-cpp demo.hpp --type i32 --type f64 -o api.kirx
```

`import api;` で関数を呼べます。ヘッダに直接書かれた基本数値型・bool・void の自由関数と、
関数テンプレートに対応します。`template<class T> T answer()` のように
引数から型を推論できない場合は `api.answer_i32()` のような名前になります。
Python の実行ファイルを指定する場合は `--python /path/to/python3` を追加します。
`--type` はテンプレート用の具体型です。名前空間は平坦化されます。
値型クラスの公開コンストラクタとメソッドも取り込めます。例えば
`template<class T> class Box` の整数版は `api.Box_i32(42)` として構築できます。
`--type i32,f64` は2個の型パラメータをまとめて指定し、例えば `Pair<int, double>` を
`api.Pair_i32_f64` として公開します。型の組ごとに `--type` を繰り返せます。
自由関数とメソッドのスカラー参照引数は、読み取り専用なら値、書き換え可能なら `ref` で渡します。
ポインタ、非型テンプレート引数、制約付きテンプレートは対象外です。生成した宣言とスキップの警告を確認してください。
`api.kirx` と補助ヘッダ `demo.hpp.kirx.hpp` は上書きしないので、再生成時は古い生成物を移動してください。
動作確認には `python3 tests/cli/import_cpp.py build/release/compiler/kirx` を使います。

### LLVM IR の出力（実験的）

```sh
kirx emit-llvm input.kirx > program.ll
clang++ -std=c++23 -Iruntime/include program.ll runtime/llvm_support.cpp -o program
kirx build input.kirx --release --llvm -o program
kirx run input.kirx --release --llvm
```

`kirx.toml` のあるプロジェクトでは、ファイル名を省略します。

```sh
kirx build --release --llvm
kirx run --release --llvm
```

プロジェクトの成果物は `target/llvm/release/` に置きます。通常のC++ビルドとは別に管理し、CMake / Ninja が変更のないランタイムオブジェクトを再利用します。

`std.io`、`std.fs`、`std.time`、`std.json`、`std.process`、`std.thread`、`std.test` を使う場合は、`kirx build` または `kirx run` に `--release --llvm` を指定してください。
Clang で LLVM IR をオブジェクトファイルに変換し、通常のビルドと同じ C++23 コンパイラ（`CXX` で指定可能）でランタイムをコンパイルしてリンクします。POSIX では、単一ファイルのビルドでも条件が揃えばコンパイル済みランタイムを再利用します。比較や切り分けでこのキャッシュを無効にするには `KIRX_NO_LLVM_CACHE=1` を指定します。
手動でリンクする場合は、`runtime/llvm_support.cpp` のコンパイル時に使う機能に応じて次の定義を追加します。

| モジュール | コンパイルオプション |
| --- | --- |
| `std.io`、`std.fs`、`std.time`、`std.test` | `-DKIRX_LLVM_FILES` |
| `std.json` | `-DKIRX_LLVM_JSON` |
| `std.process` | `-DKIRX_LLVM_PROCESS` |
| `std.thread` | `-DKIRX_LLVM_THREADS` |

`thread.scope` は終了時に未完了のスレッドを待ちます。`spawn` と `join`、`async` と `await`、`ready()`、`then()` を使えます。
`async scope { ... }` や `scope.async` に直接渡したラムダ内の `await` は LLVM コルーチンを中断し、結果が届くとローカル変数と `defer` を保持したまま再開します。
通常の関数内の `await` と `join` は呼び出し元のスレッドで完了を待ちます。
`Mutex` と `Channel` はランタイムの同期機能を使い、`Atomic` は LLVM の逐次一貫性を持つアトミック命令に変換します。
同期オブジェクトとスレッドのハンドル用の領域はプログラム終了まで保持します。
`std.test` のアサーションは失敗時に KIRX のソース位置を表示します。

JSON の値を保持する領域はプログラム終了まで解放されません。大量のデータを繰り返し処理する場合はメモリ使用量に注意してください。

KIR から直接 LLVM IR を生成します。関数の値引数と戻り値は 8〜64 ビットの符号付き・符号なし整数、f32、f64、bool に対応し、
void 関数も扱えます。これらの型を組み合わせたタプルと struct は値として渡せます。
フィールドの読み書き、メソッド、演算子オーバーロード、名前付き引数、`ref` と `const ref` に対応します。
class は、フィールドの初期化、コンストラクタ、メソッドに対応し、代入すると同じインスタンスを参照します。
ジェネリックな型を含め、単一継承、`super`、`virtual` と `override`、複数の interface の実装に対応します。基底 class と interface は型引数のないものに限ります。
数値・bool のリテラルで初期化する static フィールドは、`Box<int>.count` のように型引数の組ごとに別の値を持ちます。
interface の値に変換すると、class は元のインスタンスを共有し、struct は値をコピーして保持します。
`std.math` と `std.string` の関数・メソッドは C++ 版と同じランタイムを使います。
ジェネリックな struct と class では型引数からフィールドの配置を決めます。ジェネリック関数とメソッドは呼び出し時の型ごとにコードを生成します。関数を値として渡すほか、ラムダの値キャプチャと `ref` キャプチャも使えます。
固定長配列は多次元の添字アクセス、値コピー、`.len`、範囲 `for`、`as_ptr()` と `as_mut_ptr()` に対応します。
`List<T>` はリテラル、添字、範囲 `for`、`.len`、`.push()`、`.pop()`、`.clear()` に対応し、コピーしたリストは書き換えるときに分離します。
リストの `map`、`filter`、`reduce`、`for_each`、`find`、`any`、`all`、安定ソート `sort`、`zip`、`enumerate` に対応します。
`par_map`、`par_filter`、`par_for_each`、`par_reduce` は 256 要素以上で最大 16 スレッドに分割し、ワーカー内での入れ子の呼び出しは逐次実行します。
`par_map` と `par_filter` の結果は入力順を保ちます。`par_reduce` は単位元と結合的な演算を使い、各区間の計算結果を入力順にまとめます。リストを要素に持つリストなど、高階関数で扱えない型があります。
数値、bool、char、string のリストは `.contains()` も使えます。文字列は `.split()` と `.chars()` でリストに変換できます。
整数、bool、char、string の `Set<T>` は重複を除き、`.len`、`.insert()`、`.remove()`、`.contains()`、`.clear()` に対応します。
`.items()` と範囲 `for` は開始時の要素を昇順で取り出します。コピーした集合は書き換えるときに分離します。
整数、bool、char、string をキーとする `Map<K,V>` は、添字での読み書き、`.len`、`.contains()`、`.remove()`、`.clear()` に対応します。
`.keys()`、`.values()`、範囲 `for` はキーの昇順で取り出します。`m.get(k) ?? 既定値` はキーがない場合だけ既定値を評価します。
`T?` は null 判定、`?.`、`if` での取り出し、`??`、`?` に対応し、`Map.get()` の結果も変数に保存できます。
`Result<T,E>` は `Ok` と `Err`、`?` による早期リターン、`unwrap()`、`unwrap_err()`、`expect()`、`unwrap_or()` を扱えます。
値を持つ enum、再帰的な enum、入れ子のパターンを含む `match` に対応します。
struct 内の List・Set・Map は変更時に共有を解除します。
class の最後の強い参照がなくなるとデストラクタを呼びます。派生 class から基底 class の順に、各 class のデストラクタ本体、フィールド（宣言の逆順）を処理します。`weak` の参照はオブジェクトの寿命を延ばしません。
`unique struct` は代入・引数・戻り値・ラムダへのキャプチャで所有権を移し、移動元ではデストラクタを呼びません。
デストラクタの実行後も、class のインスタンスやラムダのキャプチャ、値を持つ enum と Result の格納領域、リスト・集合・辞書のバッファはプログラム終了まで保持されます。繰り返し生成するとメモリ使用量が増えます。
`defer` はスコープを抜けるときに登録と逆の順で実行し、`return` の値はその前に確定します。
ローカル変数と再代入、インクリメント、デクリメント、
数値型変換、比較、if / else、for、while、break、continue、再帰を含む関数呼び出し、
四則演算、整数の剰余、複合代入、シフト、ビット演算を扱います。整数オーバーフローは Release と同じく折り返し、浮動小数点から整数への範囲外変換は端の値に丸めます。
論理積と論理和は短絡評価します。print と println は数値、bool、char、string を出力できます。
string は変数、引数、戻り値、フィールドとして使えます。連結、比較、バイト数を返す `.len`、`.contains()`、書式指定付きの文字列補間に対応します。
文字列の参照先を直接追跡できるループでは、反復ごとに不要な文字列を回収します。
構造体やポインタを通じて参照が残る可能性がある場合などは、生成した文字列がプログラム終了まで保持されることがあります。
単一ファイルとプロジェクトのどちらも、`--llvm` には `--release` と Clang が必要です。既定では PATH 上の `clang` を使い、`KIRX_LLVM_CLANG` で変更できます。
文字列やリストの処理、配列の境界チェック、ゼロ除算の診断、浮動小数点の表示が必要な場合、clang++ で同梱の
`runtime/llvm_support.cpp` もリンクします。上の手動リンク例はリポジトリのルートから実行します。
`extern cpp` の自由関数と定数は、対応する型の範囲で呼び出せます。Kirx 本体は LLVM IR に変換し、C++ との境界だけ補助コードを生成します。数値・bool・文字列や、対応するポインタ・参照・C コールバックを扱えます。単純な C 互換構造体は値として渡せます。実行開始時に C/C++ 側とサイズ・アライメント・各フィールドの位置を照合し、合わない場合は停止します。非自明な C++ クラス、外部メソッド、一般の union には既定の C++ バックエンドを使ってください。Vulkan の `VkClearValue` と `VkClearColorValue` は例外として対応しています。C++ 連携を使う場合は、補助コードもリンクする `build` / `run` を使います（`emit-llvm` の標準出力は IR のみ）。C コールバックを外部に渡したあとは、別スレッドで呼ばれる可能性があるため、ループ内の文字列も終了まで保持します。

LLVM バックエンドは実験的な機能です。未対応の入力はエラーになり、通常の C++ 生成に自動では切り替わりません。Clang と C++ コンパイラは同じ対象プラットフォーム用の組み合わせを使ってください。クロスコンパイルは対象外です。
通常の build と run は引き続き C++ バックエンドを使います。

Linux では、同梱の低レベル Vulkan 三角形サンプルを LLVM バックエンドで実行できます。Vulkan ドライバが必要ですが、ウィンドウは不要です。

```sh
cd examples/gfx/triangle_raw
kirx run --release --llvm
```

描画した画素を検証し、成功すると `Vulkan triangle verified` と表示して `triangle.ppm` を生成します。システムの GLFW、vcpkg、Clang、動作する Vulkan ドライバが揃っている開発環境では、CMake 設定に `-DKIRX_TEST_LLVM_VULKAN=ON` を追加すると、`ctest -R '^llvm-vulkan/'` で C++ バックエンドとの比較テストも実行できます。
