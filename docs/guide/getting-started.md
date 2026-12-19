# kirx 入門ガイド

kirx は、C++ の速さと表現力を残しつつ、C++ の面倒なところ（ヘッダファイル、手動のメモリ管理、ムーブとコピーの使い分け、長いテンプレートのエラー、CMake の設定）をなくすことを目指した言語です。kirx のソースは C++23 に変換してからネイティブコンパイルします。

このガイドでは、kirx を入れて、プログラムを書き、プロジェクトに分けて、テストするまでを順に説明します。言語の細かい規則は [言語リファレンス](../reference.md) と [言語仕様](../spec.md) にあります。

> v0.2 から、C++ ライブラリの呼び出し、並列処理、窓を開いて Vulkan で描くための同梱ライブラリも使えます。

## 1. インストール

Linux・macOS・Windows で動きます。次の 1 行で kirx と、kirx に要るものがすべて入ります。

```sh
curl -fsSL https://raw.githubusercontent.com/K-SoftwareDeveloper/kirx/main/install.sh | sh
```

- **macOS**: [Homebrew](https://brew.sh) を先に入れておきます。C++ コンパイラは Xcode 16.3 以上の Apple Clang を使います（`xcode-select --install` で入ります。古ければ Homebrew の LLVM を入れます）。
- **Windows**: [MSYS2](https://www.msys2.org) を入れ、スタートメニューの「MSYS2 UCRT64」のシェルで上の 1 行を実行します（`curl` がなければ `pacman -S curl`）。kirx も MSYS2 のシェルから使います。Visual Studio（MSVC）にはまだ対応していません。

このスクリプト（install.sh）は次のことをします。パッケージを入れる前に、何を入れるかを表示して確かめます。

1. C++23 のコンパイラ（Clang 19 以上か GCC 14 以上。macOS は Apple Clang 17 以上でもよい）、CMake 3.25 以上、Ninja、git、pkg-config などを、パッケージマネージャー（pacman・apt・dnf・zypper、macOS は Homebrew、Windows は MSYS2 の pacman）で入れる。あると便利なもの（窓を開く `gfx` に使う GLFW と Vulkan のドライバ、`kirx bindgen` に使う libclang）も入れる（`--minimal` を付けると入れない）
2. vcpkg（C/C++ のライブラリの管理）を用意する。macOS では kirx 本体のビルドに限り、ソースの `vcpkg.json` が指定する版を `~/.kirx/tools/vcpkg-<コミットID>` に入れる。その他の OS では `~/.kirx/vcpkg` に入れる。環境変数 `VCPKG_ROOT` があればそちらを使う
3. kirx の最新リリースをソースからビルドして、`~/.local/bin/kirx` に入れる（`--prefix` で場所を変えられる）。改名後のリリースが出るまでは `main` からビルドする
4. `~/.local/bin` が `PATH` にないときなどは、`~/.bashrc` などに設定を足す

`vcpkg install failed` と表示されたら、直後に出るログの末尾で、失敗したパッケージとエラーを確認してください。詳細は表示されたパスの `vcpkg-manifest-install.log` にあります。

終わったら、新しいシェルを開いて確かめます。

```sh
kirx --version
```

新しい版が出たら、`kirx update` で更新します。新しい版をビルドして入れ直し、新しい版に要る道具（コンパイラや CMake）が足りなければ入れ、vcpkg も用意します。macOS で自分で指定した `VCPKG_ROOT` は自動更新しません。`kirx update --check` なら、更新があるかを調べるだけです。

<details>
<summary>自分でビルドして入れるとき</summary>

必要なもの: Clang 19 以上か GCC 14 以上、CMake 3.25 以上、Ninja、git、vcpkg（README の「開発環境」を見てください）。

```sh
git clone https://github.com/K-SoftwareDeveloper/kirx.git
cd kirx
cmake --preset release
cmake --build --preset release
cmake --install build/release --prefix ~/.local
```

`~/.local/bin/kirx` とランタイム（`~/.local/share/kirx/runtime/include`）が入ります。`~/.local/bin` を `PATH` に入れておきます。clone したディレクトリで `sh install.sh` を実行しても、そのソースをビルドして入れられます（足りない道具も入れます）。

</details>

C++ コンパイラは環境変数 `CXX` で選べます（なければ `clang++` → `g++` → `c++` の順に探します）。

## 2. はじめてのプログラム

`hello.kirx` を作ります。

```cpp
void main() {
    println("Hello, kirx!");
}
```

```sh
kirx run hello.kirx            # ビルドして実行する
kirx build hello.kirx          # 実行ファイル ./hello を作る
```

（Windows では、実行ファイルは `hello.exe` になります。）

kirx の見た目は C++ に近く、文は `;` で終わります。`main` は `void main()` か、終了コードを返す `int main()` です。

エラーなどのメッセージは、既定では英語で出ます。日本語にするには、環境変数 `KIRX_LANG=ja` を設定するか（`export KIRX_LANG=ja` をシェルの設定に書いておくと楽です）、プロジェクト（§10）の `kirx.toml` に `lang = "ja"` と書きます。

## 3. 値と型

```cpp
void main() {
    int count = 3;              // int は i32
    i64 big = 10000000000;
    f64 ratio = 0.75;
    bool ok = true;
    char c = 'あ';
    string name = "kirx";
    auto list = [1, 2, 3];      // List<int>（型は推論できる）

    println("{name} は {count} 歳");      // 文字列補間
    println("{ratio:.1}");                // 書式指定 → 0.8
}
```

- 数の型を暗黙に変換することはありません。`i64 b = count;` はエラーで、`i64(count)` と書きます。
- 整数のオーバーフローは、デバッグビルドでは panic（プログラムを止める）、`--release` ではラップアラウンドします。
- `const` を付けた変数は書き換えられません。

## 4. 関数

```cpp
int add(int a, int b) {
    return a + b;
}

int square(int x) => x * x;      // 本体が式 1 つなら => で書ける

void connect(string host, int port = 80, bool tls = false) {
    println("{host}:{port} tls={tls}");
}

void main() {
    println(add(1, square(3)));         // 10
    connect("example.com", tls: true);  // 名前付き引数
}
```

引数は読み取り専用です。呼び出し元の変数を書き換えてほしいときは `ref` を付け、呼び出す側にも `ref` と書きます。

```cpp
void push_twice(ref List<int> xs, int v) {
    xs.push(v);
    xs.push(v);
}

void main() {
    List<int> nums = [];
    push_twice(ref nums, 3);
    println(nums.len);   // 2
}
```

## 5. struct と class

kirx の型は **値型** と **参照型** に分かれます。

`struct` は値型です。代入すると、フィールドごとにコピーした独立した値になります。`List` などのコレクションをフィールドに持つ場合、そのコレクションの内部データは共有され、共有中に書き換えるときに複製されます（コピーオンライト）。

```cpp
struct Vec2 {
    f64 x = 0.0;
    f64 y = 0.0;

    f64 length() const => math.sqrt(x * x + y * y);
    Vec2 operator+(Vec2 o) const => Vec2{x + o.x, y + o.y};
};

Vec2 a = Vec2{3.0, 4.0};
Vec2 b = a;        // b は独立した値
b.x = 10.0;        // a.x は 3.0 のまま
```

`class` は参照型です。代入すると同じオブジェクトを共有し、最後の参照がなくなった瞬間にデストラクタが走ってメモリが解放されます（参照カウント）。`new` も `delete` もありません。

```cpp
class Account {
    string owner;
    i64 balance = 0;

    public Account(string owner) { this.owner = owner; }
    public void deposit(i64 amount) { balance += amount; }
    public i64 get_balance() const => balance;
};

void main() {
    Account a = Account("kado");
    Account b = a;             // 同じオブジェクト
    b.deposit(100);
    println(a.get_balance());  // 100
}
```

- class のメンバは何も書かなければ `private` です。
- 自分を書き換えないメソッドには `const` を付けます。
- 継承は `class LoudGreeter : Greeter`、動的ディスパッチには `virtual` / `override` を書きます。
- class が互いを指すと（循環参照）解放されません。片方を `weak T?` にします。デバッグビルドでは、解放されずに残ったオブジェクトがあると終了時に警告が出ます。

## 6. null 安全と enum

変数は null になりません。null を許すときは `T?` と書きます。

```cpp
string? nickname = null;
println(nickname ?? "名無し");      // null なら右の値
if (string n = nickname) {          // null でなければ取り出す
    println(n);
}
```

`enum` は値を持てる直和型で、`match` で場合分けします。すべての場合を書いていないとコンパイルエラーになります。

```cpp
enum Shape {
    Circle(f64 radius),
    Rect(f64 w, f64 h),
};

f64 area(Shape s) => match (s) {
    Circle(r) => math.pi() * r * r,
    Rect(w, h) => w * h,
};
```

## 7. エラー処理

kirx に例外はありません。失敗しうる関数は `Result<T, E>` を返し、`?` で呼び出し元に伝えます。

```cpp
Result<int, string> parse_age(string text) {
    if (int v = text.parse_int()) {
        return Ok(v);
    }
    return Err("数ではない: {text}");
}

Result<int, string> next_age(string text) {
    int age = parse_age(text)?;     // Err ならここで return する
    return Ok(age + 1);
}

void main() {
    match (next_age("41")) {
        Ok(n) => println("next: {n}"),
        Err(e) => println("error: {e}"),
    }
}
```

回復できない誤り（リストの範囲外、`unwrap()` の失敗など）は `panic` になり、メッセージと `.kirx` の行を表示してプログラムが止まります。

## 8. コレクションとラムダ

```cpp
List<int> nums = [3, 1, 4, 1, 5];
auto doubled = nums.map((x) => x * 2);
auto big = doubled.filter((x) => x > 4);
auto sorted = nums.sort();

int total = 0;
nums.for_each([ref total](int x) { total += x; });   // 外の変数を書き換えるときは [ref x]

Map<string, int> counts = [];
for (auto w in "a b a".split(" ")) {
    counts[w] = (counts.get(w) ?? 0) + 1;
}

for (auto i in 0..3) { print(i); }   // 012
```

## 9. 標準ライブラリ

文字列のメソッドは import なしで使えます。数学関数・ファイル入出力は import します。

```cpp
import std.math;
import std.io;

void main() {
    println("  hi  ".trim().to_upper());          // HI
    println(math.sqrt(2.0));

    match (io.read_file("notes.txt")) {
        Ok(text) => println(text.lines().len),
        Err(e) => io.eprintln(e),
    }
}
```

一覧は [言語仕様 §12](../spec.md#12-標準ライブラリ初期スコープ) にあります。

## 10. プロジェクト

ファイルが増えたらプロジェクトにします。

```sh
kirx new myapp
cd myapp
kirx run
```

```
myapp/
  kirx.toml        パッケージの名前と依存
  src/
    main.kirx          入口
```

1 つのファイルが 1 つのモジュールです。`src/geometry/vec.kirx` は `geometry.vec` というモジュールになり、ほかのファイルから import できます。ほかのモジュールから使えるのは `public` を付けたものだけです。ヘッダファイルはありません。

```cpp
// src/geometry/vec.kirx
public struct Vec2 {
    f64 x;
    f64 y;
};

public f64 dot(Vec2 a, Vec2 b) => a.x * b.x + a.y * b.y;
```

```cpp
// src/main.kirx
import geometry.vec;

void main() {
    vec.Vec2 v = vec.Vec2{1.0, 2.0};
    println(vec.dot(v, v));
}
```

`kirx build` は変わったモジュールだけをコンパイルし直します。実行ファイルは `target/debug/myapp`（`--release` なら `target/release/myapp`）にできます。

メッセージを日本語にするなら、`kirx.toml` の `[package]` に `lang = "ja"` と書きます（書かなければ英語）。

```toml
[package]
name = "myapp"
version = "0.1.0"
lang = "ja"
```

ほかの kirx のパッケージは `kirx.toml` に書いて使います。

```toml
[dependencies]
mathlib = { path = "../mathlib" }
utils = { git = "https://github.com/example/utils.git", tag = "v1.0.0" }
```

## 11. テスト

`void test_名前()` の関数がテストになります。`import std.test;` で `assert` などが使えます。

```cpp
// src/calc.kirx
import std.test;

public int add(int a, int b) => a + b;

void test_add() {
    test.assert_eq(add(1, 2), 3);
    test.assert(add(-1, 1) == 0);
}
```

```sh
kirx test               # src/ のすべてのテスト
kirx test add           # 名前に add を含むテストだけ
kirx test calc.kirx         # ファイル 1 つのテスト
```

テストは 1 つずつ別のプロセスで走るので、panic したテストだけが失敗になります。

## 12. 整形とデバッグ

```sh
kirx fmt                # src/ の .kirx ファイルを整形する
kirx fmt --check        # 整形されていなければ失敗する（CI 向け）
```

デバッグビルドの実行ファイルは gdb / lldb で `.kirx` の行のまま調べられます。詳しくは [デバッガで kirx のプログラムを調べる](../debugging.md) を見てください。

## 13. エディタ

VS Code の kirx 拡張を入れると、色付け、書き間違いの波線（保存しなくても出る）、整形、名前にマウスを乗せたときの型の表示が使えます。

```sh
code --install-extension kirx.vsix     # GitHub のリリースのページからダウンロードしたもの
```

拡張は裏で `kirx lsp` を起動します。`kirx` が `PATH` にないときは、VS Code の設定 `kirx.path` にコマンドの場所を書きます。LSP を使えるほかのエディタでも、言語サーバーのコマンドに `kirx lsp` を指定すれば同じように使えます。拡張を自分でビルドする方法は [editors/vscode/README.md](../../editors/vscode/README.md) にあります。

## 14. C++ のライブラリを使う

C++ のヘッダを `import cpp` でインクルードし、使う関数と型を `extern cpp` に書くと、kirx から呼べます。C++ の関数が例外を投げたときは、プログラムを panic で止めます。

```cpp
import cpp "<cmath>";

extern cpp "std" {
    f64 sqrt(f64 x);
}

void main() {
    println(sqrt(2.0));
}
```

vcpkg のライブラリは `kirx add --cpp` で加えます。初めてのビルドで vcpkg がライブラリを取得してビルドします（`VCPKG_ROOT` がなければ、vcpkg 自体も `~/.kirx/vcpkg` に取得します）。

```sh
kirx add --cpp fmt      # kirx.toml の [cpp.dependencies] に fmt = "<版>" を加える
```

```cpp
import cpp "<fmt/format.h>";

extern cpp "fmt" {
    struct format_int {             // C++ の型は kirx の値として使える
        format_int(i64 value);
        string str() const;
    }
}

void main() {
    println(format_int(1234567890).str());
}
```

`fmt::format` のようなテンプレートは、`src/` に型を決めた C++ の関数（`.hpp` と `.cpp`）を書いて、それを `extern cpp` で宣言します。`src/` の `.cpp` は kirx のコードと一緒にコンパイルされます。生ポインタを受け渡す C++ の関数は `unsafe { ... }` の中で呼びます。詳しくは [言語リファレンス](../reference.md) の 19 節を見てください。

## 15. 並列処理

重い計算は `par_map` で CPU のいくつものスレッドに分けられます。使い方は `map` と同じで、結果の順も変わりません。

```cpp
List<int> image = indices.par_map((int i) => mandelbrot(size, i));
```

`--release` でビルドして `map` の版と時間を比べると、速くなったことを確かめられます（例: 12 スレッドの CPU で、1920×1080 の画像を作ってぼかす計算が 0.6 秒から 0.25 秒に。tests/cases/parallel_image.kirx）。

自分でスレッドを起動するときは `import std.thread;` して `thread.scope` を使います。普通の class のオブジェクトは別のスレッドに渡せません（コンパイルエラーになります）。共有したいオブジェクトは `shared class` にし、書き換えるフィールドは `Mutex<T>` や `Atomic<T>` に入れます。詳しくは [言語リファレンス](../reference.md) の 20 節を見てください。

## 16. 窓を開いて絵を描く

kirx には、ゲームを作るためのライブラリ `gfx` が付いています。`kirx.toml` に書かなくても、import すれば使えます。窓は GLFW、描画は Vulkan で、どちらも `unsafe` を書かずに使えます。GLFW は OS のパッケージで入れておきます（Ubuntu なら `sudo apt install libglfw3-dev pkg-config`、Arch なら `sudo pacman -S glfw pkgconf`）。Vulkan のドライバも要ります（GPU のドライバに入っています）。

```cpp
import gfx.glfw;

void main() {
    glfw.Glfw g = glfw.Glfw.init().expect("GLFW を初期化できない");
    glfw.Window w = g.open_window(640, 480, "kirx の窓").expect("窓を開けない");
    while (!w.should_close()) {
        g.poll_events();
        if (w.is_key_down(glfw.Key.Escape)) {
            w.set_should_close(true);
        }
        w.clear(0.1, 0.1, 0.12);   // 背景を塗る
        w.swap_buffers();          // 描いたものを窓に出す
    }
}
```

窓には OpenGL の文脈ができていて、ループの最後の `swap_buffers` で描いたものが窓に出ます。窓のシステム（X11 か Wayland か）を選ぶときは `glfw.Glfw.init(glfw.InitOptions{platform: glfw.Platform.X11})` のようにします（GLFW 3.4 以上）。Vulkan で描くときは、`glfw.WindowOptions{api: glfw.ClientApi.None}` を `open_window` の 4 つ目の引数に渡して、OpenGL の文脈を作らずに開きます。

Vulkan で三角形を描くサンプルは examples/gfx/triangle/ にあります。そのディレクトリで `kirx run` すると、色のついた三角形の窓が開きます。シェーダは GLSL で書いて、glslc で SPIR-V にコンパイルしたものを `io.read_bytes` で読み込みます。詳しくは [言語リファレンス](../reference.md) の 19.1 節を見てください。

## 次に読むもの

- [言語リファレンス](../reference.md): 言語の機能の一覧
- [言語仕様](../spec.md): 規則の詳細と設計の理由
