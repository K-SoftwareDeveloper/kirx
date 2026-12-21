# kirx 言語リファレンス（v0.3）

kirx の機能を種類ごとにまとめたものです。はじめての人は [入門ガイド](guide/getting-started.md) から読んでください。規則の細部と設計の理由は [言語仕様](spec.md) にあり、各節の末尾に対応する節を書いています。

---

## 1. 字句

- ソースは UTF-8、拡張子は `.kirx`。文は `;` で終わる。
- コメント: `// 行`、`/* ブロック（入れ子にできる） */`、`/// ドキュメント`。
- 識別子: `[A-Za-z_][A-Za-z0-9_]*`。
- 数: `42`、`0xFF`、`0b1010`、`1_000_000`、`3.14`、`1e-9`、型を指定するサフィックス `10u8`、`2.0f32`。
- 文字列: `"..."`（エスケープ `\n \t \\ \" \{ \u{1F600}` など）、補間 `"x = {x}"`、書式指定 `"{pi:.2}"`、raw 文字列 `r"C:\path"`、複数行 `"""..."""`。
- 文字: `'a'`（Unicode のスカラ値 1 つ）。

予約語: `auto break case class const continue default defer else enum escaping extern false fn for if import in interface match null override panic private protected public ref return self shared static struct super this true unique unsafe virtual weak while`

（仕様 §3）

## 2. 型

| 種類 | 型 |
|---|---|
| 整数 | `i8 i16 i32 i64 u8 u16 u32 u64`、`int`（= i32）、`uint`（= u32）、`isize`、`usize` |
| 浮動小数 | `f32 f64`、`float`（= f32）、`double`（= f64） |
| その他 | `bool`、`char`（Unicode）、`string`（UTF-8、不変）、`void` |
| タプル | `(int, string)`。値は `(1, "a")`、要素は `t.0` `t.1` |
| 固定長の配列 | `f32[3]`。値は `[1.0, 2.0, 3.0]`、`v[i]`・`len` |
| null を許す型 | `T?` |
| コレクション | `List<T>`、`Map<K, V>`、`Set<T>` |
| 部分参照 | `Slice<T>`（読み取り専用）、`Span<T>`（書き込み可能） |
| 結果 | `Result<T, E>` |
| 関数 | `fn(int, string) -> bool`、`fn()` |

- **暗黙の数値変換はない。** `i64(x)`、`f64(n)`、`int(3.9)`（0 の方へ切り捨て）のように明示する。値が入らない変換は panic。
- 数のリテラルは置かれた所の型になる（`i64 x = 10;`、`f32 y = 1.5;`）。
- 整数のオーバーフロー: デバッグビルドは panic、`--release` はラップアラウンド。0 での割り算は常に panic。
- `struct`・`enum`・組み込み型・コレクションは **値型**。コピーした値は元の値から独立して扱える。`class` は **参照型**。代入すると同じインスタンスを共有する。

（仕様 §4）

## 3. 変数

```cpp
int x = 10;
auto y = 3.14;              // 型を推論する（f64）
const string name = "k";    // 書き換えられない
int z;                      // 宣言だけ（使う前に必ず代入する。コンパイラが検査する）
```

`const` の値型の変数では、自分を書き換えるメソッドを呼べない。`const` の参照型の変数は、別のオブジェクトを指せないだけで中身は書き換えられる。（仕様 §4.5、§6.1）

## 4. 関数

```cpp
int add(int a, int b) { return a + b; }
int square(int x) => x * x;
void connect(string host, int port = 80, bool tls = false) { ... }
connect("example.com", tls: true);      // 名前付き引数
```

- [`noalloc`](spec.md#621-ヒープ確保を禁止する-noalloc) を引数の後ろに付けると、呼び出し先を含めてヒープ確保の可能性を検査する。例は `void update(ref int[2] xs) noalloc { xs[0]++; }`。確保の可能性がある場合は E0364 に呼び出し経路が出る。
- 同じ名前で引数の違う関数を書ける（オーバーロード）。
- 引数の受け取り方:

| 書き方 | 意味 |
|---|---|
| `T x` | 読み取り専用で受け取る（コンパイラがコピーかどうかを選ぶ）。`unique struct` なら所有権を受け取る |
| `ref T x` | 呼び出し元の変数を書き換える。呼ぶ側も `f(ref a)` と書く |
| `const ref T x` | 借りて読むだけ（主に `unique struct` 用） |

（仕様 §5.4、§6.2）

## 5. 演算子

- 算術 `+ - * / %`、比較 `== != < <= > >=`、論理 `&& || !`、ビット `& | ^ ~ << >>`、代入 `= += -= *= /= %= &= |= ^= <<= >>=`、`++ --`。
- null: `a ?? b`（a が null なら b）、`a?.b`（a が null なら null）。
- 範囲: `0..10`（0 から 9）。for の中で使う。
- `string` の `+` は連結。
- struct は `operator+` `operator==` `operator<` などを定義できる。

## 6. 制御構文

```cpp
if (x > 0) { ... } else if (x == 0) { ... } else { ... }
while (cond) { ... }
for (int i = 0; i < 10; i++) { ... }
for (auto item in list) { ... }
for (auto i in 0..10) { ... }
for (auto (k, v) in map) { ... }            // 分割代入
for (auto (i, x) in list.enumerate()) { ... }
if (File f = maybe_file) { ... }            // null でなければ取り出す
defer cleanup();                            // スコープを抜けるときに実行する（逆順）
```

`break` / `continue` / `return` は C++ と同じ。（仕様 §7.1）

## 7. match

```cpp
f64 area = match (shape) {
    Circle(r) => math.pi() * r * r,
    Rect(w, h) => w * h,
};

match (code) {
    0 => println("ok"),
    1 => println("warn"),
    _ => println("error"),
}
```

- すべての場合を網羅しているかを検査する。漏れていれば、漏れている値の例を添えてエラー。到達しない腕は警告。
- パターン: ケース `Circle(r)`、名前 `x`、`_`、整数・文字・文字列・`true`/`false` のリテラル。入れ子にできる。
- match は式にも文にもなる。

（仕様 §7.2）

## 8. struct

コピーが必要なときはフィールドごとにコピーする。`int` などの値はその場でコピーされる。`List`・`Map`・`Set` のフィールドはコピーオンライト（COW）で内部データを共有し、共有中にコレクションを書き換える際に複製する。`class` 型のフィールドは参照をコピーするため、同じインスタンスを指す。

```cpp
struct Vec2 {
    f64 x = 0.0;
    f64 y = 0.0;
    static int created = 0;

    f64 length() const => math.sqrt(x * x + y * y);
    void scale(f64 k) { x *= k; y *= k; }
    Vec2 operator+(Vec2 o) const => Vec2{x + o.x, y + o.y};
};

Vec2 v = Vec2{3.0, 4.0};
Vec2 w = Vec2{y: 1.0};       // 名前付き（書かないフィールドはデフォルト値）
```

- メンバは何も書かなければ `public`。デストラクタは持てない。
- 自分を書き換えないメソッドに `const` を付ける。`const` メソッドでフィールドを書き換えるとエラー。

（仕様 §6.3）

## 9. class

```cpp
class Shape {
    protected string label;
    public Shape(string label) { this.label = label; }
    public virtual f64 area() const => 0.0;
};

class Circle : Shape {
    f64 r;
    public Circle(f64 r) {
        super("circle");
        this.r = r;
    }
    public override f64 area() const => 3.14159 * r * r;
    ~Circle() { println("drop {label}"); }
};

Shape s = Circle(1.0);       // new は書かない
println(s.area());
```

- メンバは何も書かなければ `private`。`public` / `protected` / `private`。
- 単一継承。メソッドは非仮想が基本で、動的ディスパッチには `virtual`、上書きには `override` が要る。
- 最後の参照がなくなった瞬間にデストラクタが走る。
- 循環参照は解放されないので、片方を `weak T?` にする（対象が消えると null になる）。デバッグビルドでは、解放されずに残ったオブジェクトを終了時に報告する。

（仕様 §5.3、§5.7、§6.4）

## 10. unique struct

コピーできない値型。デストラクタを持てる。代入・受け渡し・return で、それ以降使わない変数の所有権が移る（`std::move` は書かない）。移した後に使うとエラー。

```cpp
unique struct Handle {
    int fd;
    ~Handle() { close(fd); }
};

Handle h = Handle{open("a.txt")};
Handle g = h;        // 所有権が g に移る
```

（仕様 §5.6）

## 11. interface

```cpp
interface Drawable {
    void draw() const;
};

class Sprite : Drawable {
    public void draw() const { ... }
};

void render(List<Drawable> items) {
    for (auto d in items) { d.draw(); }
}
```

struct も interface を実装できる。interface はジェネリクスの制約にも使える。（仕様 §6.5）

## 12. enum

```cpp
enum Color { Red, Green, Blue };

enum Token {
    Num(i64 value),
    Op(char c),
    End,
};

Color c = Color.Red;
Token t = Token.Num(42);
```

（仕様 §6.6）

## 13. ジェネリクス

```cpp
T largest<T: Comparable>(List<T> xs) { ... }

struct Pair<A, B> {
    A first;
    B second;
};

class Stack<T> {
    List<T> items = [];
    public void push(T v) { items.push(v); }
};

auto p = Pair{1, "a"};          // 型引数は推論できる
Stack<int> s = Stack();
```

- 使う型ごとにコードを生成する（実行時のコストはない）。
- 制約: `Equatable`（`==`）、`Comparable`（`<` と `==`）、interface。`T: A + B` でつなげる。制約は宣言の時点で検査する。

（仕様 §8）

## 14. ラムダと関数型

```cpp
auto doubled = list.map((int x) => x * 2);
auto evens = list.filter((x) => x % 2 == 0);
fn(int) -> int f = (x) => x + 1;
println(f(1));

int total = 0;
list.for_each([ref total](int x) { total += x; });
```

- 外の変数は自動でキャプチャする（値型はコピーして読み取り専用、class は共有）。書き換えるときは `[ref x]` と書く。
- `[ref x]` のラムダは、関数の外へ出ていかない引数（`for_each`、`map` など）にだけ渡せる。保存する引数には `escaping` を付ける。

リストのメソッド: `map` `filter` `reduce(init, f)` `sort()` `sort(less)` `find` `any` `all` `zip` `enumerate` `for_each`。どれも元のリストを書き換えずに新しい値を返す。（仕様 §7.3）

## 15. エラー処理

```cpp
Result<Config, string> load(string path) {
    string text = io.read_file(path)?;    // Err ならここで return
    return parse(text);
}
```

- 例外はない（`throw` / `try` / `catch` はない）。
- `Result<T, E>` は `Ok(v)` / `Err(e)`。`?` で Err をそのまま返す（戻り値が `Result<U, E>` の関数の中だけ）。`T?` の `?` は null を返す。
- 取り出す: `is_ok()` `is_err()` `unwrap()` `unwrap_err()` `expect(msg)` `unwrap_or(v)`、`T?` は `unwrap()` `expect(msg)` と `??`。
- `Result` の戻り値を無視すると警告。
- 回復できない誤り（リストの範囲外、`unwrap()` の失敗、オーバーフローなど）は panic（メッセージと `.kirx` の行を表示し、終了コード 101 で止まる）。自分で止めるときは `Result` の `expect(msg)` などを使う（`panic("...")` の文はまだ書けない）。

（仕様 §13）

## 16. モジュール

```cpp
import geometry.vec;                // vec.Vec2、vec.dot(...)
import geometry.vec { Vec2, dot };  // Vec2、dot(...)
import std.math;

public struct Vec2 { ... }          // public を付けたものだけがほかのモジュールから見える
```

- 1 ファイル = 1 モジュール。`src/geometry/vec.kirx` が `geometry.vec`。ヘッダファイルはない。
- import はファイルの先頭に書く。循環する import はエラー。

（仕様 §10）

## 17. 組み込み関数と標準ライブラリ

- `println(x)` / `print(x)`: 整数・小数・`bool`・`char`・`string` を書く（`print` は改行なし）。
- 文字列: `len` `split` `contains` `chars` `trim` `starts_with` `ends_with` `find` `replace` `to_upper` `to_lower` `repeat` `slice` `lines` `is_empty` `parse_int` `parse_float`、`List<string>` の `join`。
- 文字: `is_digit` `is_alpha` `is_whitespace` `to_upper` `to_lower` `to_string`。
- 固定長配列とリストの [部分参照](spec.md#slice-と-span) は `xs.with_slice(開始位置, 要素数, (s) { ... })` または `xs.with_span(開始位置, 要素数, (s) { ... })`。範囲が不正なら `false`。コールバックの中で `s.len` と `s[i]` を使える。
- `List<T>`: `len` `capacity` `push` `pop` `clear` `clear_keep_capacity` `contains`、添字 `xs[i]`、上の関数を受け取るメソッド。`reserve(n)` は長さを変えずに少なくとも n 要素分を予約し、`capacity` で現在の容量を確認できる。`clear()` は容量も 0 にする。容量を保持して空にするには `clear_keep_capacity()` を使う。空のリストは `set_allocator(id, alignment)` で要素領域の確保元と境界を指定できる。
- `Map<K, V>`: `m[k]`（なければ panic）、`m[k] = v`、`get`（`V?`）`contains` `remove` `clear` `keys` `values` `len`。リテラルは `["a": 1]`、空は `[]`。
- `Set<T>`: `insert` `contains` `remove` `clear` `items` `len`。リテラルは `[1, 2]`。
- `std.simd` は [4 要素のベクトル演算](spec.md#1211-stdsimd) を提供する。`f32x4`、`load`、`store`、`splat`、`accelerated`。
- `std.math`: `sqrt` `pow` `exp` `log` `log10` `sin` `cos` `tan` `atan2` `floor` `ceil` `round` `abs` `min` `max` `pi`。
- `std.io`: `read_file` `write_file` `append_file` `read_bytes` `write_bytes`（`Result<…, string>`）、`file_exists` `read_line` `eprintln`。
- `std.fs`: `join` `parent` `filename` `kind` `create_directories` `list_dir`（[パスとディレクトリの仕様](spec.md#127-stdfs)）。
- `std.json`: `json.Value` の解析、文字列化、生成、型別の取り出し、オブジェクトの更新（[JSON の仕様](spec.md#128-stdjson)）。
- [所有権と COW の計測](spec.md#所有権と-cow-の計測) は `KIRX_TRACE_OWNERSHIP=1` で所有権の移動などを表示する。`std.memory` の `list_cow_stats()`、`map_cow_stats()`、`set_cow_stats()` はスレッドごとの複製回数とバイト数を返す。`reset_cow_stats()` でリセットする。
- `std.memory.aligned_buffer(bytes, alignment, id)` は 指定した境界に整列した、ゼロ初期化済みのバイト列を作る（[アロケータの仕様](spec.md#1210-stdmemory)）。
- `memory.with_arena(bytes, body)` は一時領域を作り、`body` に確保元の ID を渡す。`memory.arena_used(id)` で使用量を取得し、使用中の領域がなければ `memory.reset_arena(id)` で再利用できる（[フレーム用 Arena](spec.md#フレーム用-arena)）。
- `std.process.run(executable, args, cwd)`: 子プロセスを同期実行し、終了コードと標準出力・標準エラーのバイト列を返す（[子プロセスの仕様](spec.md#129-stdprocess)）。
- バイト列: `s.bytes()` / `s.c_bytes()`（`List<u8>`。`c_bytes` は最後に 0）、`List<u8>` の `utf8()`（`string?`）。
- `std.time`: `monotonic`（秒、`f64`）`millis`（`i64`）`sleep(秒)`。
- `std.test`: `assert` `assert_eq` `assert_ne` `fail`（`kirx test`）。

（仕様 §12）

## 18. ツール

| コマンド | 内容 |
|---|---|
| `kirx new <name>` | プロジェクトを作る |
| `kirx build [file.kirx] [--release]` | ビルドする |
| `kirx run [file.kirx] [--release] [-- 引数...]` | ビルドして実行する |
| `kirx test [file.kirx] [名前]` | テストを走らせる |
| `kirx fmt [files...] [--check]` | 整形する |
| `kirx add <name> --git <URL> \| --path <dir>` | kirx パッケージの依存を加える |
| `kirx add --cpp <name> [--version <版>]` | C/C++ ライブラリ（vcpkg）の依存を加える |
| `kirx bindgen <ヘッダ> [--prefix p] [--allow file] [--vk-xml vk.xml] [-o out.kirx]` | C のヘッダから `extern cpp` の宣言を生成する（libclang が要る。`--vk-xml` は Vulkan の仕様の XML の情報も使う） |
| `kirx update [--check] [-y] [--force] [--version <版>]` | kirx を最新のリリースに、要る道具（コンパイラ・CMake・vcpkg など）も必要なら新しくする（仕様 §11.5） |

`kirx.toml`:

```toml
[package]
name = "myapp"
version = "0.1.0"
lang = "ja"                         # メッセージの言語（"en" か "ja"。省略すると英語。環境変数 KIRX_LANG が優先）

[dependencies]
mathlib = { path = "../mathlib" }
utils = { git = "https://github.com/example/utils.git", tag = "v1.0.0" }

[cpp.dependencies]                  # vcpkg のライブラリ
fmt = "12.2.1"

[system.dependencies]               # システムのライブラリ（pkg-config の名前と版）
glfw3 = "3.3"
```

（仕様 §11、デバッグは [debugging.md](debugging.md)）

## 19. C++ 連携と unsafe

C++ のヘッダを `import cpp` でインクルードし、使う関数と型を `extern cpp` に書いて使う。C++ の関数が投げた例外は、境界で捕まえて panic する。

```cpp
import cpp "<cmath>";
import cpp "<fmt/format.h>";

extern cpp "std" {
    f64 sqrt(f64 x);
}

extern cpp "fmt" {
    struct format_int {             // C++ の型（kirx では値型）
        format_int(i64 value);
        string str() const;
    }
}

void main() {
    println(sqrt(2.0));
    println(format_int(42).str());
}
```

- 受け渡しできる型は、数値型・`bool`・`char`・`string`・生ポインタ・`extern cpp` の struct。
- プロジェクトの `src/` の `.cpp` は一緒にコンパイルする（テンプレートのラッパーを書く所）。
- vcpkg のライブラリは `[cpp.dependencies]` に書く（`kirx add --cpp fmt`）。版は `kirx.lock` の vcpkg のベースラインで固定する。

`unsafe` の中では、生ポインタ `*T` / `*const T` を使った低レベルの操作ができる。

```cpp
unsafe {
    i32 x = 10;
    *i32 p = &x;           // アドレスの取得
    *p = 20;               // 参照外し
    *i32 q = p + 1;        // ポインタ演算
    usize a = cast<usize>(p);
}
```

生ポインタを受け渡すのと null との比較は unsafe の外でもよい。生ポインタを受け渡す C++ の関数と、`unsafe` を付けた関数は unsafe の中でだけ呼べる。（仕様 §5.8、§9、§11.2）

C のライブラリ向けに、`extern cpp` には定数（`const i32 GLFW_KEY_ESCAPE;`）、C の関数ポインタの型（`extern fn(i32) -> i32`。値はトップレベルの関数）、配列のフィールド（`f32[2] pos;`）を書ける。C の enum は整数として扱う。コンストラクタのない C の構造体は `Event{mode: 1}` のようにフィールドの名前で作れる（書かなかったフィールドは 0。デフォルト値を書いたフィールドはその値）。`xs.as_ptr()` / `as_mut_ptr()`、`s.c_bytes()`、`p.read_c_string()`（unsafe）でバイト列とポインタをやりとりする。`kirx bindgen` は C のヘッダからこの宣言を生成する。`--vk-xml` で Vulkan の仕様の XML を渡すと、sType のデフォルト値、末尾の省略できる引数のデフォルト引数、List を受け取る・返すラッパー（`vkEnumeratePhysicalDevicesList` など）も生成する。（仕様 §9.4、§9.5）

## 19.1 同梱のライブラリ

kirx.toml に書かなくても、import すれば使える。`gfx` は窓（GLFW）と Vulkan の描画を unsafe なしで使えるようにする。GLFW はシステムのもの（Ubuntu: `libglfw3-dev`、Arch: `glfw`）と pkg-config が要る。

```cpp
import gfx.glfw;
import gfx.vulkan;

void main() {
    glfw.Glfw g = glfw.Glfw.init().expect("GLFW");
    // Vulkan で描く窓は OpenGL の文脈を作らずに開く
    glfw.WindowOptions options = glfw.WindowOptions{api: glfw.ClientApi.None};
    glfw.Window w = g.open_window(800, 600, "三角形", options).expect("窓");
    vulkan.Gpu gpu = vulkan.Gpu.create_for_window(g, w, "triangle").expect("Vulkan");
    vulkan.Swapchain swapchain = gpu.create_swapchain().expect("swapchain");
    // vulkan.Pipeline pipeline = swapchain.create_pipeline(頂点シェーダ, フラグメントシェーダ)...
    while (!w.should_close()) {
        g.poll_events();
        swapchain.render(vulkan.Color{0.1, 0.1, 0.1}, (vulkan.Frame f) => f.draw(pipeline, 3))
            .expect("描画");
    }
}
```

| モジュール | 主なもの |
|---|---|
| `math.vector` | [ベクトル演算](../lib/math/README.md)。`Vec2`、`Vec3`、`Vec4`、`IVec2` の `dot`、`length`、`normalize`、`lerp`、`reflect`、`refract`。2・3 次元では `cross` も使える |
| `math.matrix` | [座標変換](../lib/math/README.md#mathmatrix)。`Mat3`、`Mat4`、`Quat`、`Transform`。逆行列・転置・球面線形補間・`look_at`・`perspective` |
| `math.geometry` | [レイ判定と視錐台カリング](../lib/math/README.md#mathgeometry)。`AABB`、`Ray`、`RayHit`、`Plane`、`Frustum` |
| `math.simd` | [同次座標の一括変換](../lib/math/README.md#mathsimd)。`transform_vec4s`、`backend` |
| `memory.pool` | [固定容量のオブジェクトプール](../lib/memory/README.md)。`pool.Pool<T>(capacity)`、`acquire`、`contains`、`get`、`set`、`release`、`size`、`capacity` |
| `gfx.glfw` | `Glfw.init(InitOptions{platform})`（`Platform.Any` / `X11` / `Wayland`）、`open_window(w, h, title, WindowOptions)`、`poll_events` / `wait_events`、`time`、`platform`。`Window` の `should_close` `swap_buffers` `clear(r, g, b)` `make_context_current` `is_key_down(Key)` `is_mouse_down(MouseButton)` `cursor_pos` `size` `framebuffer_size` `set_title` |
| `gfx.vulkan` | `Gpu.create_for_window` / `create_headless`、`create_shader(SPIR-V)`、`create_swapchain`、`create_render_target(w, h)`。`create_pipeline(vs, fs)`、`render(Color, fn(Frame))`、`Frame.draw(pipeline, 頂点の数)`、`RenderTarget.read_pixels()` |
| `gfx.vk_calls` / `gfx.vk_handles` | [Vulkan 1.3 のメッシュ描画](../lib/gfx/README.md#vulkan-13-のメッシュ描画)。頂点とインデックス、ディスクリプタ、動的レンダリング、Compute、間接描画 |
| `dx.d3d12` | [DirectX 12 のメッシュ描画と Compute](../lib/dx/README.md#indexed-mesh-and-compute)。Windows 用の転送・バリア・深度・フェンス・読み戻し |
| `gfx.raw.glfw` / `gfx.raw.vk` | 生の層（unsafe で使う） |

窓は、ふつうは OpenGL の文脈を作って今の文脈にする（`WindowOptions.api` が `ClientApi.OpenGL`。`OpenGLES` も選べる）。ループの最後で `w.swap_buffers()` を呼ぶと描いたものが窓に出る。Vulkan で描く窓は `WindowOptions{api: glfw.ClientApi.None}` で開く（文脈を作らず、`swap_buffers` は何もしない）。`context_major` / `context_minor` / `core_profile` / `vsync` も選べる。

サンプルは examples/gfx/（窓・三角形）。（仕様 §11.4）

## 20. 並行・並列処理

スレッドは `thread.scope` の中で起動し、スコープを抜けるときにすべて終わるのを待つ。別のスレッドに渡せない値（普通の class など）を渡すとコンパイルエラーになるので、データ競合が起きない。

```cpp
import std.thread;

shared class Counter {                  // 別のスレッドと共有できる class
    public const string name;           // const か、スレッドの間で安全な型のフィールドだけ
    public Atomic<int> total = Atomic<int>(0);
    public Counter(string n) { name = n; }
};

void main() {
    Counter c = Counter("hits");
    int sum = thread.scope((s) {
        auto h = s.spawn(() => 40);
        s.spawn(() { int old = c.total.fetch_add(2); });
        return h.join();
    });
    println(sum + c.total.load());      // 42

    List<int> squares = [1, 2, 3].par_map((int x) => x * x);   // 並列版の map
}
```

- `Mutex<T>`（`get` / `set` / `update(f)`）、`Atomic<T>`（`load` / `store` / `fetch_add` など）、`Channel<T>`（`send` / `receive` / `close`）。どれも中身を共有するハンドル。
- 並列版のメソッド: `par_map`・`par_filter`・`par_for_each`・`par_reduce`。

（仕様 §14）

## 21. まだ使えないもの

次のものは仕様にあるが、まだ実装していない。

- C++ のヘッダの自動の取り込み（`import cpp` だけで宣言を読むこと。仕様 §9.1 の Phase 2。C のヘッダは `kirx bindgen` で宣言を生成できる）と、C++ のテンプレートをそのまま使うこと（Phase 3）
- match の `|` パターン（`1 | 2 =>`）、浮動小数のパターン
- `panic("...")` の文（予約語だけある）
- そのほか、仕様の各節に「今のところできない」と書いたもの
