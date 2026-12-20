# kirx 言語仕様書 (Draft v0.3)

> 状態: たたき台。`【未決】` の項目は今後の議論で決める。`【暫定】` は推奨案を仮に採用したもので、見直す可能性がある。
> 最終更新: 2026-12-07

---

## 1. 目的と設計方針

kirx は「C++ の良いところを残し、悪いところを解消する」ことを目的としたプログラミング言語である。

### 1.1 C++ から引き継ぐもの

| C++ の長所 | kirx での扱い |
|---|---|
| マルチパラダイム（手続き / OOP / ジェネリック / データ指向） | すべてサポートする。特定の設計スタイルを強制しない |
| コンストラクタ / デストラクタによる確実な初期化と後始末 (RAII) | そのまま採用。デストラクタは**決定的なタイミング**で必ず呼ばれる |
| ネイティブ速度・ゼロコスト抽象化 | C++ へ変換してネイティブコンパイルするので、速度は C++ と同じ水準 |
| 既存の C++ 資産 | C++ ライブラリを直接 import して使える（§9） |
| C++ に近い見た目 | 型を前に書く C++ 風の構文 |

### 1.2 C++ の短所と kirx での解決

| C++ の短所 | kirx での解決 |
|---|---|
| 明示的なメモリ解放 (`new`/`delete`, スマートポインタの使い分け) | **値型 + 自動参照カウント (ARC)**。`delete` はない。解放は自動（§5） |
| ムーブ / コピーの概念（`std::move`, `&&`, Rule of Five） | 言語から**取り除く**。コピーかムーブかはコンパイラが判断する（§5.4） |
| モダンな便利機能が足りない | 文字列補間、map/filter などのコレクション操作、パターンマッチ、Optional、enum への値の持たせ方（直和型）などを標準で用意（§7, §8） |
| ヘッダ / リンクの複雑さ | ヘッダファイルはない。モジュールシステムで管理し、リンクはツールが自動で行う（§10） |
| CMake などのビルド設定が面倒 | 公式ツール `kirx` 1つで new / build / run / test / 依存関係の追加まで行う。設定ファイルは `kirx.toml` だけ（§11） |

### 1.3 非目標（当面やらないこと）

- C++ との完全なソース互換（kirx は C++ のスーパーセットではない）
- ガベージコレクション
- インタプリタ / REPL（将来検討）

---

## 2. 実行モデル

```
 .kirx ソース ──▶ kirx コンパイラ ──▶ C++ ソース ──▶ clang++ / g++ ──▶ ネイティブバイナリ
              (字句解析・構文解析・型検査・    (生成物。ユーザーは普段見ない)
               所有権/寿命解析・C++生成)
```

- kirx コンパイラ自体は C++ で実装する。
- 生成先は **C++23**。生成コードは `-fno-exceptions` 相当（例外を使わない）でコンパイルする（§13）。
- **型エラーは必ず kirx コンパイラの段階で検出する。** 生成された C++ がコンパイルエラーになるのは kirx コンパイラ側のバグとして扱う。
- C++ コンパイラの呼び出しとリンクは `kirx build` が隠して行う。
- デバッグ: `#line` ディレクティブを出力し、gdb/lldb で `.kirx` の行が表示されるようにする。
- 将来、別のバックエンド（LLVM など）を追加できるよう、型付き中間表現 (KIR) を挟む設計にする。

---

## 3. 字句

- ソースファイル: UTF-8、拡張子 `.kirx`
- コメント: `// 行コメント`、`/* ブロック */`、`/// ドキュメントコメント`
- 文の終わり: `;`（C++ と同じ）
- 識別子: `[A-Za-z_][A-Za-z0-9_]*`
- 数値リテラル: `42`, `0xFF`, `0b1010`, `1_000_000`, `3.14`, `1e-9`, 型を指定するサフィックス `10u8`, `2.0f32`
- 文字列リテラル: `"..."`、補間 `"x = {x}"`、raw 文字列 `r"C:\path"`、複数行 `"""..."""`
- 文字: `'a'`（Unicode スカラ値）

### 予約語（暫定）

```
auto break case class const continue default defer else enum
escaping extern false fn for if import in interface match
null override panic private protected public ref return self
shared static struct super this true unique unsafe virtual weak
while
```

---

## 4. 型システム

### 4.1 組み込み型

| 種類 | 型 |
|---|---|
| 整数 | `i8 i16 i32 i64 u8 u16 u32 u64`, 別名 `int`(=i32), `uint`(=u32), `isize`, `usize` |
| 浮動小数 | `f32 f64`, 別名 `float`(=f32), `double`(=f64) |
| 論理 | `bool` |
| 文字 | `char`（32bit Unicode） |
| 文字列 | `string`（UTF-8、不変、COW） |
| 空 | `void` |

- **暗黙の数値変換は一切しない**。拡大変換（`i32 → i64` など）も含めて、型変換は必ず明示する。

```cpp
i32 a = 10;
i64 b = a;          // エラー
i64 c = i64(a);     // OK: 明示的な変換
```

- 整数リテラル・浮動小数リテラルは、代入先の型に合わせて型が決まる（`i64 x = 10;` や `f32 y = 1.5;` は OK）。範囲外の値はコンパイルエラー。
- 整数オーバーフロー: デバッグビルドでは検出してエラー、リリースビルドではラップアラウンド。

#### 4.1.1 タプル

```cpp
(int, int) div_mod(int a, int b) => (a / b, a % b);

auto q = div_mod(17, 5);
println("{q.0} {q.1}");                  // 3 2
for (auto (i, x) in list.enumerate()) { ... }
```

- 型は `(int, string)`、値は `(1, "a")` と書く。要素は 2 個以上（`(x)` はただの括弧）。
- 要素は `t.0`, `t.1` のように番号で読む。要素だけを書き換えることはできない（タプルごと入れ替える）。
- 値型。要素の型がすべて値として持てるものなら、どこにでも置ける（リストの要素・フィールド・戻り値など）。
- 要素が 2 個のタプルのリストは、範囲 for で分割代入できる（`for (auto (a, b) in pairs)`）。
- `==` / `<` での比較、文字列補間での表示は今のところできない。C++ では `std::tuple` になる。

#### 4.1.2 固定長の配列

```cpp
f32[3] v = [1.0, 2.0, 3.0];
v[0] = 4.0;
println(v.len);       // 3
for (auto x in v) { ... }
```

- 型は `T[N]`（N は整数のリテラル）。値はリストと同じ `[a, b, c]` で、要素の数は N と同じにする。値型（代入するとコピーする）。
- 添字（`v[i]`）は範囲を確かめ、外れていれば panic。`len`・範囲 for・`==`・`as_ptr()` / `as_mut_ptr()`（§9.4）が使える。要素の数は変えられない（`push` などはない）。
- 主に C の構造体の配列のフィールド（`float pos[2]`）を読み書きするためのもの。C++ では `kirx::rt::Array<T, N>`（`std::array` と同じ並び）になる。

### 4.2 型の分類: 値型と参照型

kirx の型は大きく2種類に分かれる。これがメモリモデルの土台になる。

| | **値型** (`struct`, `enum`, 組み込み型, コレクション) | **参照型** (`class`) |
|---|---|---|
| 代入・引数渡し | 値として振る舞う（独立したコピーに見える） | 同じオブジェクトを共有する |
| 寿命 | スコープ / 所有者と一緒に消える | 参照がゼロになった瞬間に消える (ARC) |
| デストラクタ | 持てない。ただし `unique struct` は持てる（§5.5） | 持てる |
| 継承 | 不可 | 単一継承 + interface の多重実装 |
| 用途 | データ、データ指向設計、数学型 | アイデンティティを持つもの、リソース管理、OOP |

### 4.3 Optional（Null 安全）

- 参照型の変数は**デフォルトで null にならない**。
- null を許す場合は `T?` と書く。

```cpp
File? f = null;
f?.close();                    // null なら何もしない
string name = user?.name ?? "anonymous";
if (File file = f) {           // null でなければ取り出して使う
    file.write("hi");
}
```

### 4.4 型推論

```cpp
auto x = 10;          // i32
auto list = [1, 2, 3]; // List<i32>
```

### 4.5 変更可能性 (mutability)

- C++ と同じく、デフォルトは変更可能。変更させたくないものに `const` を明示する。`mut` キーワードはない。

```cpp
int a = 1;      a = 2;     // OK
const int b = 1; b = 2;    // エラー
```

- `const` の値型変数に対しては、自身を書き換えるメソッド（`const` が付いていないメソッド）を呼べない（§6.3）。
- `const` の参照型変数は「変数の差し替え」ができないだけで、指している先のオブジェクトの中身は変更できる（C++ の `T* const` と同じ）。
- 関数の引数（`ref` なし）は常に読み取り専用で、暗黙に `const` 扱いになる（§5.4）。
- 引数の受け取り方は 3 通り（§5.6）:
  - `T x` … 値で受け取る（所有権を受け取る）。
  - `ref T x` … 呼び出し元の変数を借りて書き換える。呼び出し側も `f(ref a)` と書く。
  - `const ref T x` … 呼び出し元の値を借りて読むだけ。呼び出し側は `f(a)` と普通に書く（仮決め）。書き換えも所有権の移動もできない。演算子オーバーロードの引数にも使える。生成コードでは `const T&`。

---

## 5. メモリモデル

### 5.1 原則

1. ユーザーがメモリを確保・解放するコードを書くことはない（`new` / `delete` はない）。
2. デストラクタは**決定的に**、つまりいつ呼ばれるか予測できる形で必ず呼ばれる。
3. ムーブ / コピーを言語の概念としてユーザーに意識させない。

### 5.2 値型

```cpp
struct Point {
    float x;
    float y;
};

Point a = Point{1.0, 2.0};
Point b = a;      // b は独立した値
b.x = 10.0;       // a.x は 1.0 のまま
```

- `struct` のコピーはフィールドごとに行う。整数などの値はその場でコピーする。
- `List<T>`、`Map<K,V>`、`Set<T>` の内部データは **Copy-on-Write (COW)**。コピー時に共有し、共有中に書き換える際に複製する。これらを `struct` のフィールドに持つ場合も同じ動作になる。
- `string` は不変。短い文字列の内容は直接コピーし、長い文字列のコピーではバッファを共有する。

#### Slice と Span

既定の C++23 バックエンドで、固定長配列 `T[N]` と `List<T>` の一部分を、要素をコピーせずに扱える。要素型はコピー可能なものに限る。実験的な LLVM バックエンドには未実装。

```cpp
int sum(Slice<int> part) {
    int result = 0;
    for (auto n in part) {
        result += n;
    }
    return result;
}

void main() {
    List<int> values = [10, 20, 30, 40];
    values.with_slice(1, 2, (part) {
        println(sum(part)); // 50
    });
    values.with_span(1, 2, (part) {
        part[0] = 99;
    });
    println(values[1]); // 99
}
```

- `with_slice(start, count, body)` は読み取り専用の `Slice<T>`、`with_span(start, count, body)` は書き込める `Span<T>` を渡し、同期的に `body` を一度呼んで `true` を返す。コールバックの戻り値は `void`。引数は開始位置と**要素数**（いずれも `int`）。負の値や元の範囲を超える指定ではコールバックを呼ばず `false` を返す。末尾から長さ 0 は有効。
- 部分範囲は `len`、0 から始まる添字、範囲 for に対応する。元の配列内でも、部分範囲から外れる添字は panic。Slice の要素への代入はコンパイルエラー。クラスの参照先まで不変にするわけではない。
- 呼び出し元は名前のあるローカル変数または値引数に限り、Span には書き換え可能な変数が必要。フィールド、添字式、一時値、`ref` 引数から直接は作れない。
- 配列では元の領域を参照する。List の Slice は生成時のバッファを COW で共有し、元のリストが変更・解放されても元の範囲を読み取れる。List の Span は元のリストの同じ位置にアクセスし、書き込み時に共有中ならバッファ全体を複製する。要素のポインタを保持しないため、再確保後も位置を引き直す。元のリストが短くなって存在しなくなった添字へのアクセスは panic。
- ビューの有効期間はコールバックを実行するスレッドの、その呼び出しの間だけ。別の関数へ渡すことはできる。コピーして保存しても有効期間は延びず、終了後に添字や長さを使うと panic する。

### 5.3 参照型と ARC

```cpp
class Node {
    int value;
    Node? next;
};

Node a = Node(1);
Node b = a;          // 同じオブジェクトを共有 (参照カウント 2)
b.value = 5;         // a.value も 5
```

- 生成は `TypeName(args)`。`new` はない。
- 参照カウントがゼロになった**その瞬間**にデストラクタが走り、メモリが解放される。
- 関数の外へ出ていかないローカルの class インスタンスは、スコープの終わりで確実に破棄される。C++ の RAII と同じ書き方ができる。

```cpp
void save() {
    File f = File("out.txt");
    f.write("hello");
}   // ← ここで ~File() が必ず呼ばれる
```

### 5.4 ムーブ / コピーの排除

- `std::move`, 右辺値参照 `&&`, コピーコンストラクタ, ムーブコンストラクタ, Rule of Five は**存在しない**。
- コンパイラが「最後の使用」を解析し、コピーが不要な箇所は自動でムーブにする（ユーザーからは見えない最適化）。
  - 対象は、値を受け取る位置（変数の初期化・代入の右辺・値で受ける引数・リテラルの要素など）にある変数で、その後で使わないもの。制御フローグラフ上の生存区間で判断する。
  - 移してもコピーが減らない型（数値など）と、class のオブジェクトを（間接的にでも）持ちうる型は移さない。class の値を移すと、デストラクタの走る時点が変わりうるため。
  - ref 引数・同じ文の中で 2 回以上使う変数・defer の本体や `[ref x]` で使う変数は移さない。
- 関数の引数は以下の2種類だけ。

| 書き方 | 意味 | 生成される C++（目安） |
|---|---|---|
| `void f(List<int> xs)` | 読み取り専用で受け取る。値渡しか const 参照かはコンパイラが選ぶ | `const List<int>&` など |
| `void f(ref List<int> xs)` | 呼び出し元の変数を書き換える | `List<int>&` |

```cpp
void push_twice(ref List<int> xs, int v) {
    xs.push(v);
    xs.push(v);
}

List<int> nums = [];
push_twice(ref nums, 3);   // 呼び出し側でも ref と書くので、書き換わることが一目でわかる
```

### 5.5 デストラクタを持てるのは class と unique struct だけ

値型は暗黙にコピーされるので、デストラクタを持たせると「同じリソースを2回解放する」問題が起きる。そこで次のように分ける。

- **struct = 純粋なデータ**（デストラクタなし。データ指向設計向け）
- **class = リソースやアイデンティティを持つもの**（デストラクタあり。ARC で1回だけ確実に呼ばれる）
- **unique struct = コピーできない値型**（デストラクタあり。ヒープも参照カウントも使わずに RAII ができる）

### 5.6 unique struct

コピーできないので、デストラクタが2回呼ばれることは起こらない。C++ の `std::unique_ptr` やムーブ専用型に相当するが、ユーザーが `std::move` を書く必要はない。

```cpp
unique struct FileHandle {
    i32 fd;

    ~FileHandle() { os.close(fd); }

    void write(string s) const { os.write(fd, s); }
};

FileHandle h = FileHandle{os.open("a.txt")};
FileHandle g = h;      // OK: h はここが最後の使用なので、所有権が g に移る
h.write("x");          // エラー: h はすでに g に移っている
```

ルール:

1. 代入・関数への受け渡し・return で、**元の変数をそれ以降使わない場合だけ**所有権が移る。それ以降に使っているとコンパイルエラーになる（コンパイラの「最後の使用」解析を使う）。
2. 関数の引数の扱い:
   - `void f(FileHandle h)` … **所有権を受け取る**（呼び出し後、呼び出し元の変数は使えなくなる）。
   - `void f(ref FileHandle h)` … 借りて書き換える（所有権は移らない）。
   - 読み取りだけしたい場合は `const ref`: `void f(const ref FileHandle h)`。
3. 所有権が移った変数ではデストラクタは呼ばれない。移らなかった変数は、スコープの終わりで必ずデストラクタが呼ばれる。
4. フィールドに `unique struct` を持つ型は、自動的にコピーできない型になる。`struct` に持たせる場合は、その `struct` も `unique struct` と宣言しなければならない。`class` には自由に持たせられる。
5. `List<FileHandle>` のように、コレクションの要素にもできる（そのコレクションもコピーできなくなる）。

具体的な規則（今の実装）:

- 値を受け取る位置（変数の初期化・代入の右辺・return・値で受ける引数・struct / リスト / タプルのリテラルの要素）に変数を書くと、所有権が移る。呼び出しの結果やリテラルなどの一時的な値は、そのまま渡せる。
- 所有権を移した後の変数を使うとエラー（E0356）。どちらかの枝で移していれば、合流した後は使えない。新しい値を代入すれば、また使える。
- ループの中でループの外の変数の所有権を移したら、次の周回に入る前に新しい値を代入するか、`break` / `return` で抜けなければならない（E0356）。
- 同じ文の中で使った変数の所有権は移せない（`two(h.fd, h)` はエラー。評価の順によっては移した後に使うことになるため）。
- 変数以外（フィールド・リストの要素・`this`）、ref 引数、const ref 引数、const 変数からは所有権を移せない（E0357）。
- デストラクタは、所有権を移していない値でだけ、その値の寿命の終わり（変数のスコープの終わり・一時的な値なら文の終わり）に呼ぶ。新しい値を代入すると、古い値のデストラクタを先に呼ぶ。片方の枝でだけ移した変数は、移さなかったときだけスコープの終わりで呼ぶ（実行時の印で判断する）。
- unique struct にはコンストラクタは書けない（値は `T{...}` で作る）。
- const ref 引数に渡しても所有権は移らない。同じ文の中で何度渡してもよい（`two(peek(h), peek(h))`）。
- const ref 引数・ref 引数のある関数は、関数型の値として使えない（今のところ）。
- コピーできない値（`unique struct` と、その `List`）をフィールドに持てるのは `unique struct` と `class` だけ。ふつうの `struct` に持たせるとエラー（E0357）。enum のケースにはまだ持たせられない。
- `List<T>`（T がコピーできない）では、要素をコピーする操作は使えない（E0357）。使えるのは `len` / `capacity` / `set_allocator` / `reserve` / `push` / `pop` / `clear` / `clear_keep_capacity` と、添字での読み書き（`xs[i].f`・`xs[i] = v`）。`xs[i]` から値を取り出すことはできない（`pop()` を使う）。`for (... in xs)` もまだ使えない（添字で回す）。リスト自体もコピーできず、代入や受け渡しで所有権が移る。
- ラムダにキャプチャすると、ラムダを作ったところで所有権がラムダに移る（それ以降、元の変数は使えない）。ラムダの中では読み取り専用で、ラムダを呼ぶたびに使うので、そこからさらに所有権を移すことはできない（E0357）。ラムダをコピーすると、コピーどうしで同じ値を共有し、最後のコピーが壊れるときにデストラクタを呼ぶ。`[ref x]` でキャプチャした場合は移さない。ラムダの中のラムダが、外側のラムダの外の値をキャプチャすることはまだできない。
- 今のところ、`unique struct` の型は（List の要素のほかは）型引数・`T?`・タプルの要素にできない。

> 補足: `const ref` は `unique struct` 以外の型にも使えるが、通常の型では `ref` なしの引数と意味が同じなので書く必要はない。

### 5.7 循環参照

- ARC は循環参照を回収できない。`weak` 参照で循環を断ち切る。

```cpp
class TreeNode {
    List<TreeNode> children;
    weak TreeNode? parent;   // weak は必ず Optional。対象が消えると null になる
};
```

- デバッグビルドでは、プログラムが普通に終わる（main から戻る）ときに解放されずに残っている class のオブジェクトを、型ごとの数で標準エラー出力に報告する（循環参照のリーク検出）。kirx にはグローバル変数がないので、残っているものは循環で回収されなかったもの。
  - 報告は警告で、終了コードは変えない。panic で終わるときは報告しない。環境変数 `KIRX_LEAK_CHECK=0` で止められる。`--release` のビルドでは数えない（コストもない）。
  - どのオブジェクトがどこで循環しているかまでは出さない（v0.1 の仮決め）。

### 5.8 unsafe と生ポインタ

C++ 連携や低レベル処理のために、コンパイラの安全検査を一部外す仕組み。通常のコードでは使わない。

```cpp
unsafe {
    int x = 10;
    *int p = &x;        // アドレス取得は unsafe 内だけ
    *p = 20;            // 参照外し
    *int q = p + 1;     // ポインタ演算
}

unsafe void fill(*u8 buf, usize len) { ... }   // 呼ぶ側も unsafe ブロックが必要
```

- 生ポインタ型は `*T`（書き換え可）と `*const T`（読み取り専用）。null になり得る。
- **unsafe の外でも許すこと**: 生ポインタ型の変数を宣言する、受け渡す、null と比較する。
- **unsafe の中だけで許すこと**: `&x` でのアドレス取得、`*p` での参照外し、ポインタ演算、ポインタ同士・整数とのキャスト、`unsafe` 関数の呼び出し、生ポインタを受け取る / 返す C++ 関数の呼び出し。
- 生ポインタは参照カウントに関与しない。`class` のオブジェクトから生ポインタを取り出しても寿命は延びない（指す先が先に消えるのはユーザーの責任）。
- `unsafe` は「ここは人間が安全性を保証する」という印。コードレビューで `unsafe` を検索すれば危険な箇所がすべて見つかる状態を保つ。

今の実装の規則（仮決め）:

- `unsafe` 関数の本体は、全体が unsafe の中として扱う。unsafe ブロックの中のラムダも unsafe の中。`unsafe` 関数は値（関数型）として使えない（呼ぶ所の検査を逃れられないように）。
- `&x` の x にできるのは、変数・フィールド・`*p`。書き換えられない値（const の変数、`ref` のない引数、const メソッドの中のフィールドなど）のアドレスは `*const T`、ほかは `*T`。`*T` は `*const T` として使える（逆はできない）。`*const T` の指す値（`*p`）には代入できない。
- `*void` は参照外しもポインタ演算もできない（`cast` で指す先の型のあるポインタにしてから使う）。
- ポインタ演算は `p + n` / `p - n` / `p += n` / `p -= n`（n はどの整数型でもよい）と、`p - q`（指す先の型が同じポインタ。結果は要素の数の差で `isize`）。`==` / `!=` と null との比較は unsafe の外でもよい。大小の比較は unsafe の中だけ。
- 変換は `cast<T>(x)` と書く（unsafe の中だけ）。ポインタどうし（`*const T` から `*U` にもできる）と、ポインタと整数の間で変換する。数値どうしの変換は今までどおり `i64(x)`。
- 構造体のフィールドは `(*p).x` で読み書きする（`p.x` / `p->x` の書き方はない）。
- 誤りは E0359（unsafe の外で使った）と E0360（ポインタの使い方の誤り）。

---

## 6. 宣言

### 6.1 変数

```cpp
int x = 10;
auto y = 3.14;
const string name = "kirx";
```

- 宣言だけして初期化しない変数は、使う前に必ず代入しなければならない（コンパイラが検査する）。未初期化のまま読むとエラー。

### 6.2 関数

```cpp
int add(int a, int b) {
    return a + b;
}

// 本体が式1つなら短く書ける
int square(int x) => x * x;

// デフォルト引数・名前付き引数
void connect(string host, int port = 80, bool tls = false) { ... }
connect("example.com", tls: true);
```

- 関数のオーバーロードはできる。

#### 6.2.1 ヒープ確保を禁止する noalloc

ゲームの更新処理など、実行中のヒープ確保を避けたい関数やメソッドには、引数の後ろに `noalloc` を書く。`const` メソッドでは `const noalloc` の順に書く。式形式の関数でも使える。

```cpp
int speedAt(const ref List<int> speeds, int i) => speeds[i];

void update(ref int[2] positions, const ref List<int> speeds) noalloc {
    for (int i = 0; i < positions.len; i++) {
        positions[i] += speedAt(speeds, i);
    }
}

void main() {
    int[2] positions = [];
    List<int> speeds = [2, 3];
    for (int frame in 0..60) {
        update(ref positions, speeds);
    }
    println(positions[0]); // 120
}
```

`speeds` の領域は更新ループに入る前に確保する。`update` はリストを借りて読み、固定長配列を直接書き換える。`speedAt` のように属性のない関数も、直接呼び出す場合は本体まで検査する。

- 検査はコード生成前に行う。条件分岐の両側、ループ、`defer`、再帰を含む。確保の可能性を除外できない場合は **E0364** として、属性を付けた関数ごとに最初に見つかった経路と原因箇所を報告する。例えば `tick -> helper -> grow -> list.push`。
- 数値演算、`std.math` の `sqrt`・`sin`・`cos`・`tan`・`atan2`、固定長配列の読み書き、List・Map の添字読み取り、コレクションの `len`・`contains`、List の `capacity` などは許可する。空でないコレクションの生成、クラスの生成、文字列リテラル・連結・補間、ラムダの生成などは拒否する。
- List・Map・Set は共有中に書き込むと COW による複製が発生し得る。`ref` や事前の `reserve` では単独所有を保証できないため、添字への書き込みや `push`、`insert`、`clear_keep_capacity` などは拒否する。Span もリスト由来の可能性があるため書き込みを拒否する。
- 関数値を介した呼び出し、仮想メソッド、インターフェース経由の呼び出し、外部関数、確保しないことを確認できない標準ライブラリ関数は拒否する。外部宣言に属性を付けても検査を免除できない。
- 初期化・コピー・破棄を検証できない値（独自デストラクタのある型や、複雑なフィールド初期値を持つ構造体など）にも制限がある。コンストラクタとデストラクタ自体には指定できない。

正常に実行される関数本体を対象にした保守的な静的検査。呼び出し元での引数の準備、起動処理、panic のエラー表示は対象外。実行時のアロケータの監視は行わない。

### 6.3 struct

```cpp
struct Vec2 {
    float x = 0.0;
    float y = 0.0;

    float length() const => sqrt(x * x + y * y);

    Vec2 operator+(Vec2 o) const => Vec2{x + o.x, y + o.y};
};

Vec2 v = Vec2{3.0, 4.0};
Vec2 w = Vec2{y: 1.0};          // 名前付き初期化
```

- メソッド、演算子オーバーロード、static メンバを持てる。
- C++ と同じく、**自身を書き換えないメソッドに `const` を付ける**。`const` のないメソッドは自身を書き換えてよい。

```cpp
struct Counter {
    int n = 0;
    int get() const => n;        // 読むだけ
    void inc() { n += 1; }       // 書き換える
};

const Counter c = Counter{};
c.get();    // OK
c.inc();    // エラー: const な値に対して書き換えるメソッドは呼べない
```

- `const` メソッドの中でフィールドを書き換えるとコンパイルエラー。C++ の `mutable` に当たる抜け道はない。
- class のメソッドにも同じ規則を適用する。

### 6.4 class

```cpp
class File {
    private Handle handle;

    public File(string path) {          // コンストラクタ
        handle = os.open(path);
    }

    public ~File() {                    // デストラクタ（参照ゼロで必ず呼ばれる）
        os.close(handle);
    }

    public void write(string s) { ... }
};
```

- アクセス修飾子: `public` / `private` / `protected`。class メンバのデフォルトは `private`、struct のデフォルトは `public`。
- **メソッドはデフォルトで非仮想**。動的ディスパッチには `virtual`、オーバーライドには `override` が必須。

```cpp
class Shape {
    public virtual float area() const => 0.0;
};

class Circle : Shape {
    float r;
    public Circle(float r) { this.r = r; }
    public override float area() const => 3.14159 * r * r;
};
```

### 6.5 interface

```cpp
interface Drawable {
    void draw() const;
};

class Sprite : Drawable {
    public void draw() const { ... }
};

struct Pixel : Drawable {   // 値型も interface を実装できる
    void draw() const { ... }
};
```

- interface はジェネリクスの制約（静的ディスパッチ）としても、`Drawable` 型の値（動的ディスパッチ）としても使える。

### 6.6 enum（直和型）

```cpp
enum Color { Red, Green, Blue };

enum Shape {
    Circle(float radius),
    Rect(float w, float h),
};
```

---

## 7. 文と式

### 7.1 制御構文

```cpp
if (x > 0) { ... } else if (x == 0) { ... } else { ... }

while (cond) { ... }

for (int i = 0; i < 10; i++) { ... }    // C スタイル
for (auto item in list) { ... }         // 範囲 for
for (auto i in 0..10) { ... }           // 範囲（0 から 9 まで）
for (auto (k, v) in map) { ... }        // 分割代入（辞書と、要素が 2 個のタプルのリスト）

defer cleanup();                         // スコープを抜けるときに実行
```

### 7.2 パターンマッチ

```cpp
float area = match (shape) {
    Circle(r)  => 3.14159 * r * r,
    Rect(w, h) => w * h,
};
```

- すべての場合を網羅しているかをコンパイラが検査する。網羅していなければ、漏れている値の例（`Shape.Rect(_, _)` など）を添えてエラーにする。前の腕がすべて受け取るので到達しない腕は警告。
- 腕は上から順に照合し、最初に当てはまった腕だけを実行する。
- パターン:
  - ケース `Circle(r)` / `Shape.Circle(r)`。enum の名前は省略できる（照合する値の型から決まる）。値を持たないケースは `Red` / `Color.Red`（`()` は付けない）。
  - 名前 `x`: 値を読み取り専用の変数に取り出す。照合する値の enum に同じ名前の値を持たないケースがあれば、そのケースのパターンになる。
  - `_`: 何にでも当てはまり、値を捨てる。
  - リテラル: 整数（`-1` も書ける）・文字・文字列・`true` / `false`。浮動小数と `null` は書けない。
  - パターンは入れ子にできる（`Add(Num(0), x)`）。
- 腕は `パターン => 式` か `パターン => { 文 }`。式の腕の後ろには、最後の腕を除いて `,` を書く。
- match は式にも文にもなる。文として書いた match（`;` は要らない）の腕の値は捨てる。式の match の値の型は、置かれた所から型が決まればその型（どの腕の値も同じ型なら、その型）、決まらなければ最初の腕の値の型。ブロックの腕は値を持たないので、式の match では `return` / `break` / `continue` で抜けなければならない。
- フィールドのデフォルト値・デフォルト引数・`super(...)` の引数・for の更新式には書けない（今のところ）。

### 7.3 ラムダ

```cpp
auto doubled = list.map((int x) => x * 2);
auto evens   = list.filter((x) => x % 2 == 0);     // 引数の型は推論できる
auto handler = (string msg) {
    log(msg);
};
```

- 書き方は 3 種類: `(int x) => 式`、型を省略した `(x) => 式`、ブロックの本体 `(string msg) { 文... }`（`(x) => { 文... }` とも書ける）。
- 型を省略した引数の型は、置かれた場所（引数・変数）の関数型から決まる。決まらなければエラー。ジェネリックな関数の引数に渡したラムダは、ほかの引数で決まった型引数を使い、戻り値の型から残りの型引数を決める（`map([1, 2], (x) => "n{x}")` は `List<string>`）。
- 戻り値の型は、置かれた場所の関数型で決まっていればその型、そうでなければ本体から決まる（式の本体ならその式の型、ブロックの本体なら最初の `return` の値の型。値を返す `return` がなければ void）。戻り値が void の関数型の所に置いた式の本体は、値を捨てる。
- 関数型は `fn(int, string) -> bool` と書く。戻り値が void なら `-> 型` を省略する（`fn(string)`）。引数がなければ `fn()`（`fn(void)` とも書ける）。関数型の値は `f(1)` のように呼ぶ。`==` で比べることはできない。
- オーバーロードしていない、ジェネリックでないトップレベルの関数（ref 引数のないもの）は、関数型の値として使える（`apply(square, 7)`）。const ref 引数のある関数も同じく値として使えない。メソッドは値として使えない（ラムダで包む）。
- ラムダの中の `return` はラムダから返り、`?` はラムダの戻り値の型に従う。ループの外の `break` / `continue` は使えない。フィールドのデフォルト値・デフォルト引数・for の更新式には書けない（今のところ）。
- ARC があるので、通常は C++ のキャプチャリスト `[&]` / `[=]` は不要。変数は自動でキャプチャされる（値型はコピー、参照型は共有）。

#### 7.3.1 キャプチャした変数の書き換え

- 自動キャプチャした値型は**読み取り専用**。ラムダの中で書き換えるとコンパイルエラー（「書き換えたつもりがコピーだった」という事故を防ぐ）。
  - 値はラムダを作った時点でコピーする。後で外側の変数を書き換えても、ラムダの中の値は変わらない。
  - 参照型（class）の変数もコピーして読み取り専用になるが、指すオブジェクトは共有するので、オブジェクトの中身は書き換えられる。
  - メソッドの中のラムダでは自身（`this`、名前だけで書いたフィールド・メソッド）も使える。struct の `this` はコピーして読み取り専用（const でないメソッドは呼べない）。class の `this` は共有し、ラムダが生きている間はオブジェクトが壊れない（ラムダをそのオブジェクトのフィールドに入れると循環参照になる。§5.7）。
- 外側の変数を書き換えたいときは、`ref` キャプチャを明示する。

```cpp
int total = 0;
list.for_each([ref total](int x) { total += x; });   // 外側の total が書き換わる
println("{total}");
```

- `ref` キャプチャしたラムダは、キャプチャした変数より長生きできない。コンパイラが検査し、違反はエラーにする（ダングリング参照を防ぐ）。
  - 関数型の引数はデフォルトで**その関数の中でしか使われない**（非エスケープ）とみなす。`for_each` や `map` のような引数には `ref` キャプチャのラムダを渡せる。
  - 引数のラムダをフィールドに保存したり、別スレッドに渡したりする関数は、引数に `escaping` を付ける。`escaping` な引数には `ref` キャプチャのラムダを渡せない。
  - 具体的な規則:
    - `[ref x]` でキャプチャしたラムダ、escaping でない引数を使うラムダは、escaping でない関数型の引数に直接渡すか、その場で呼ぶ（`[ref x]() { ... }()`）ことしかできない。変数に入れる・返す・リストやフィールドに入れる・escaping な引数に渡すとエラー。
    - escaping でない関数型の引数は、呼ぶ・ほかの関数の escaping でない関数型の引数に渡す・ラムダの中で使うことしかできない。
    - 関数型の値の引数（`fn(fn(int)) g` の `g(...)` に渡すもの）は escaping とみなす。ジェネリックな型引数 `T` の引数も escaping とみなす（関数型でないので）。
    - `ref` でキャプチャできるのは、外側の関数のローカル変数と引数。外側のラムダがコピーしてキャプチャした変数は `ref` でキャプチャできない（外側のラムダでも `[ref x]` と書く）。

```cpp
class Button {
    List<fn(void)> handlers;
    public void on_click(escaping fn(void) h) { handlers.push(h); }
};
```

- 長生きするラムダで状態を共有・更新したい場合は、状態を `class` に入れてキャプチャする（参照型なので共有され、書き換えも見える）。
- `unique struct` をキャプチャすると、所有権がラムダに移る（§5.6 のルールに従う）。

#### 7.3.2 リストのメソッド

関数を受け取るメソッドは、どれもリストを書き換えずに新しい値を返す。渡す関数は escaping でない引数として扱う（`[ref x]` でキャプチャしたラムダも渡せる）。

| メソッド | 結果 |
|---|---|
| `xs.map(f)` | `f(x)` のリスト。`List<U>`（U は f の戻り値の型） |
| `xs.filter(f)` | `f(x)` が true の要素のリスト |
| `xs.reduce(init, f)` | `acc = f(acc, x)` を先頭から順に適用した値。型は init の型（init の型は置かれた場所からも決まる: `i64 s = xs.reduce(0, ...)`） |
| `xs.sort()` | 小さい順に並べたリスト。要素は `Comparable`（§8） |
| `xs.sort(less)` | `less(a, b)` が true なら a を前にしたリスト |
| `xs.find(f)` | `f(x)` が true の最初の要素（`T?`） |
| `xs.any(f)` / `xs.all(f)` | `bool`（空のリストでは false / true） |
| `xs.zip(ys)` | 同じ位置の要素の組のリスト `List<(T, U)>`。長さは短い方 |
| `xs.enumerate()` | 添字（0 から）と要素の組のリスト `List<(int, T)>` |
| `xs.for_each(f)` | 要素ごとに f を呼ぶ（void） |

- sort は安定（等しい要素の順を変えない）。
- `for_each` 以外の結果を捨てると警告する（W0003）。`xs.sort();` と書いても xs は並べ替わらない（`xs = xs.sort();` と書く）。

### 7.4 文字列補間

```cpp
string msg = "Hello, {name}! You are {age} years old.";
string f   = "pi = {pi:.2}";      // 書式指定
```

---

## 8. ジェネリクス

```cpp
T max<T: Comparable>(T a, T b) {
    if (a > b) {
        return a;
    }
    return b;
}

struct Pair<A, B> {
    A first;
    B second;
};

class Stack<T> {
    List<T> items;
    public void push(T v) { items.push(v); }
};
```

- C++ テンプレートと同じく、使われる型ごとに専用のコードを生成する（単相化）ので、実行時コストはない。
- 制約（`T: Comparable`）は宣言の時点で検査する。C++ テンプレートのように、使ったときに長いエラーが出ることはない。
- 型引数は関数・struct・class に書ける。メソッドも自分の型引数を持てる（`Box<U> with<U>(U v)`）。
- 型引数の値は、呼び出しに渡した値の型から決まる（`max(1, 2)` は `max<int>`）。値で決まらない型引数は、置かれた場所の型から決まる（`i64 x = max(1, 2);` は `max<i64>`）。サフィックスのない数値リテラルなど、置かれた場所で型の決まる値は、ほかの引数で型引数を決めた後で調べる。
- 型引数は書いてもよい: `max<i64>(1, 2)`、`Stack<int>()`、`Pair<int, string>{1, "a"}`。ジェネリックな型の値を作るときは、置かれた場所の型（`Stack<int> s = Stack();`）や、コンストラクタ・フィールドに渡す値（`Pair{1, "a"}`）からも決まる。決まらなければエラー。
- 型を書くところでは型引数を省略できない（宣言の中でも `Stack<T>` と書く）。
- 宣言の中で、型引数の値でできるのは、変数に入れる・引数に渡す・返す・`T?` やコレクションに入れることと、制約で許されたことだけ。`a + b` などは宣言の時点でエラーになる。
- 制約は `T: A + B` のように `+` でつなげて書く。書けるのは次のもの:
  - `Equatable`（組み込み）: `==` `!=` で比べられる。満たすのは数値型・`bool`・`char`・`string`・値を持たない enum・`operator==` を定義した struct・`Equatable` か `Comparable` を持つ型引数。
  - `Comparable`（組み込み）: `<` `>` `<=` `>=` と `==` `!=` で比べられる。満たすのは数値型・`char`・`string`・`operator<` と `operator==` を両方定義した struct・`Comparable` を持つ型引数。
  - interface: その interface のメソッドを型引数の値から呼べる。満たすのは、その interface を実装した struct / class と、その interface 自身（`List<Shape>` を渡せる）。呼び出しは単相化した型で静的に解決するので、struct の値を渡しても動的ディスパッチにならない。
- 型引数の値が制約を満たすかは、型引数が決まった時点（呼び出し・値を作るとき・型を書いたとき）で調べ、満たさなければエラー。
- class は（参照で比べることになるので）`Equatable` も `Comparable` も満たさない。`List<T>.contains` などコレクションのメソッドで要素を比べるときも同じ規則に従う。
- ジェネリックな class も型引数のない class を継承できる。ジェネリックな struct / class は型引数のない interface を実装できる。基底型にジェネリックな class は指定できない。
- ジェネリックな struct / class の static フィールドは型引数の組ごとに別の値を持つ。`Box<int>.count` と `Box<string>.count` は別のフィールドで、メソッド内では自分の型のフィールドを `count` と書ける。
- 式の中の `名前<型, ...>` の後ろに `(`・`{`・`.` が続けば、型引数を書いたものとみなす（`a < b > (c)` は比較の式にならない）。
- 今のところできないこと: ジェネリックな関数のオーバーロード、ジェネリックな interface・enum、ジェネリックな struct / class の static メソッド・演算子オーバーロード、型引数を持つ virtual メソッド・コンストラクタ。

---

## 9. C++ 連携

C++ へ変換する方式なので、C++ のライブラリをそのまま使える。

```cpp
import cpp "<vector>";
import cpp "mylib/engine.hpp";

void main() {
    cpp::std::vector<int> v;
    v.push_back(1);
    auto e = cpp::Engine("config.json");
}
```

### 9.1 段階的な実装方針

| 段階 | 内容 |
|---|---|
| Phase 1 | `extern cpp { ... }` で C++ の宣言を手書きする。kirx はその宣言を信じて型検査する |
| Phase 2 | libclang でヘッダを解析し、宣言を自動で取り込む（`import cpp "..."`） |
| Phase 3 | C++ のテンプレートやクラスをそのまま使えるようにする |

現時点の Phase 2 / 3 は `kirx import-cpp` で同梱の Python ツールを実行し、 KIRX モジュールと C++ 補助ヘッダを作る方式です。
型引数の組を `--type i32,f64` のように指定します。利用例と対応範囲は [README](../README.md) を参照してください。

具体的な型が決まっていれば、次のように直接宣言できる。KIRX 側で呼ぶ名前と C++ 側の名前を分けられる。

```kirx
import cpp "<algorithm>";
import cpp "<vector>";
extern cpp "std" {
    "max<int>" i32 larger(i32 a, i32 b);
    "vector<int>" struct IntVector {
        IntVector();
        void push_back(i32 value);
        i32 back() const;
    }
}
void main() {
    auto values = IntVector();
    values.push_back(larger(21, 42));
    println(values.back());
}
```

### 9.2 境界でのルール

- C++ のオブジェクトは kirx 内で値として扱う（C++ のコピー / ムーブの規則は生成コード側で処理する）。
- C++ の生ポインタを受け取る API は `unsafe` でのみ呼べる。
- **kirx に例外はない**。C++ 側から例外が飛んできて境界を越えようとした場合は、境界で捕まえて `panic` する（プロセスを停止し、例外のメッセージを表示する）。
  - 例外を投げる可能性がある C++ 関数を使いたい場合は、C++ 側に `Result` を返す薄いラッパーを書いて、そちらを呼ぶ。
  - 将来、`extern cpp` の宣言に注釈を付けて、例外を自動で `Result` に変換するラッパーを生成する機能を検討する。
  - 例外を捕まえるラッパーの部分だけは例外を有効にしてコンパイルする。kirx が生成するコード本体は例外を使わない。
- kirx から C++ 向けのヘッダを出力し、C++ 側から kirx のコードを呼べるようにする（将来）。

### 9.3 今の実装の規則（Phase 1。仮決め）

```cpp
import cpp "<cmath>";              // #include <cmath>
import cpp "mylib/engine.hpp";     // #include "mylib/engine.hpp"

extern cpp "std" {                 // 中の宣言は C++ の名前空間 std のもの（書かなければグローバル）
    f64 sqrt(f64 x);
}

extern cpp "mylib" {
    public string version();       // public を付ければ、ほかのモジュールからも使える
    unsafe void fill(*u8 buf, usize n);

    struct Engine {                // C++ の型 mylib::Engine（kirx では値型）
        i32 frames;                // フィールド（C++ のメンバの名前そのもの）
        static i32 max_frames;
        Engine(string config);     // コンストラクタ（`Engine("a.json")` で作る）
        void step(f64 dt);         // メソッド（const を付けなければ自身を書き換える）
        string name() const;
        static Engine make();
        bool operator==(Engine other) const;
    }
}
```

- `import cpp "..."` はファイルの先頭（ほかの import と同じ所）に書く。`<...>` で囲めばシステムのヘッダ。ヘッダは、.kirx ファイルを直接ビルドするならそのファイルのディレクトリから、プロジェクトなら `src/` から探す（vcpkg のライブラリのヘッダも探せる。§11.2）。
- `extern cpp` には、本体のない関数と、C++ の型を表す struct だけを書ける。関数・型の名前は C++ の名前そのもの（名前空間は `extern cpp "a::b"` で書く）。テンプレートは宣言の前に具体化した C++ 名を文字列で指定する（公開する場合は public の前）。型名、名前空間、入れ子のテンプレートと非負の整数引数に対応する。
- C++ の関数・型の名前は、kirx の名前と同じようにモジュールのトップレベルに入る（同じ名前は宣言できない）。`public` を付けたものだけがほかのモジュールから使える。
- C++ との間で受け渡しできる型は、数値型・`bool`・`char`・`string`・生ポインタ・`extern cpp` の struct（戻り値は `void` も）。ほかの型（List、`T?`、kirx の struct・class など）は E0361。`ref` の引数は C++ の参照（`T&`）に渡す。
  - `string` は `std::string` / `std::string_view` / `const char*` のどれの引数にも渡せる。戻り値もこれらから kirx の `string` にする（`const char*` の nullptr は空文字列）。
  - `*u8` / `*i8` は `char*` / `unsigned char*` / `signed char*` / `std::byte*` / `void*` のどれの引数にも渡せる（C の関数の `char*` に渡せるように）。
- C++ の型は kirx の値型として扱う。コピー・ムーブ・デストラクタは C++ のもの。コピーできない C++ の型は `unique struct` と宣言する（§5.6）。struct のリテラル（`Engine{...}`）では作れず、宣言したコンストラクタで作る（宣言していなければ E0361）。デストラクタは書かない。コンストラクタを宣言した C++ の型のフィールドには、デフォルト値を書けない（C の構造体は書ける。§9.4）。class のフィールドや初期値のない変数に使うには、C++ 側に引数なしのコンストラクタが要る。
- 生ポインタを受け取る・返す C++ の関数（メソッド・コンストラクタも）と `unsafe` を付けた C++ の関数は、unsafe の中でだけ呼べる（E0359）。
- C++ の関数・メソッドは、生成した C++ のラッパーを通して呼ぶ。ラッパーは C++ の例外を捕まえて panic する（``panic: C++ の関数 `mylib::load` が例外を投げた: <what()>``。std::exception でない例外なら、そのことを表示する）。panic の位置は、C++ の関数を呼んだ .kirx の行。
- ラッパーは別のファイル（`<モジュール>.bridge.cpp`）に生成して、例外を有効にしてコンパイルする。C++ のヘッダは例外を使うことがある（インライン関数の `throw` など）ので、`import cpp` したモジュール（それを import したモジュールも）の C++ も例外を有効にしてコンパイルする。kirx のコード自体は例外を使わない。C++ の型のコピーコンストラクタなど、ラッパーを通らずに呼ぶ C++ のコードが投げた例外は捕まえられない（プログラムが異常終了する）。
- プロジェクトの `src/` の `.cpp` は、kirx のコードと一緒に（例外を有効にして）コンパイルしてリンクする。複雑なテンプレート式など、宣言で表せない場合はここにラッパーを書ける。
- C++ の関数（ポインタを受け渡さないもの）は値（関数型）としても使える。

### 9.4 C のライブラリ（今の実装の規則。仮決め）

C のライブラリ（GLFW・Vulkan など）のヘッダを、そのまま `extern cpp` で宣言して使うための機能。

```cpp
import cpp "<GLFW/glfw3.h>";

extern cpp {
    const i32 GLFW_KEY_ESCAPE;                 // 定数（C のマクロ・enum の値）
    struct GLFWvidmode { i32 width; i32 height; }
    struct Event { u32 mode; f32[2] pos; *const u8 name; extern fn(i32) on; }
    void set_callback(extern fn(u32, i32) -> i32 cb);
}

i32 on_event(u32 mode, i32 value) => value * 2;   // コールバックにするトップレベルの関数

void main() {
    Event e = Event{mode: 1, pos: [1.0, 2.0]};     // 書かなかったフィールドは 0
    set_callback(on_event);
}
```

- **定数**: `extern cpp` の中に `const 型 名前;` と書く。C のマクロ（`#define`）・enum の値・C++ の定数のどれでもよい（生成する C++ で、その名前を書いた値を kirx の型に変換する）。
- **C の enum** は、kirx では整数（`u32` など）として扱う。enum の型の引数・フィールドにも整数を渡す（境界で変換する）。
- **C の構造体**: コンストラクタを宣言していない `extern cpp` の struct は、`Event{mode: 1}` のようにフィールドの名前で作れる（書かなかったフィールドは 0 で初期化する）。フィールドにデフォルト値（`u32 sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;`）を書くと、リテラルで書かなかったときはその値を入れる（書けば書いた値。初期値のない変数や C から受け取った値には入らない）。static フィールドには書けない。フィールドの型は C と違ってもよく、大きさが同じなら同じ場所を kirx の型として読み書きする（enum を `u32` で、`VkInstance` を `*VkInstance_T` で）。
- **固定長の配列**（§4.1.2）を C の配列のフィールドの型に使える。
- **C の関数ポインタ**の型は `extern fn(引数の型...) -> 戻り値の型`。値はトップレベルの関数（ジェネリックでないもの）だけで、ラムダは渡せない（キャプチャを C の関数ポインタで表せないため）。`null` を入れられる。kirx から呼ぶことはできない（C に渡すだけ）。
- **生ポインタの受け渡し**: 指す型の大きさと const が同じなら、違う型のポインタ（C の enum の配列と `*u32` など）も C の関数に渡せる。C から返ったポインタも同じ規則で kirx の型にする。
- **バイト列とポインタ**: `xs.as_ptr()` / `xs.as_mut_ptr()`（List・配列。要素を指す `*const T` / `*T`）、`s.c_bytes()`（`string` を終端の 0 付きの `List<u8>` にする。C の `const char*` に渡す）、`p.read_c_string()`（`*const u8` の指す 0 終端の文字列を `string` にする。unsafe）。ポインタは元の List を変えるか、元の List がなくなると使えない。
- C の `const char*` の引数は `string` で宣言すれば、そのまま文字列を渡せる（§9.3）。

### 9.5 kirx bindgen（C のヘッダから宣言を生成する）

```
kirx bindgen <ヘッダ> [--prefix 名前の先頭]... [--allow 宣言の一覧] [--clang-arg 引数]... [--import ヘッダ] [--vk-xml vk.xml] [-o 出力]
```

- C のヘッダを libclang で読み、§9.4 の `extern cpp` の宣言を並べた .kirx（生の層）を生成する。libclang は実行時に読み込む（なければ E0021。環境変数 `KIRX_LIBCLANG` で場所を指定できる）。kirx をビルドしたときに libclang のヘッダがなければ、bindgen は使えない。
- `--prefix glfw` を付けると、名前がその文字列で始まる（大文字・小文字は区別しない）関数・型・定数だけを生成する。付けなければ、システムのヘッダ以外の宣言すべて。`--allow` のファイル（1 行に 1 つの名前。`#` の後はコメント）を渡すと、関数は一覧にあるものだけを生成する。型は関数が参照するものと一覧で明示したものを生成する。マクロ定数に加え、一覧で明示したスカラー定数も生成できる。
- `--import` は生成する `import cpp` に書くヘッダ（書かなければ、渡したヘッダ）。`--clang-arg` は libclang に渡す引数（`-I` など）。
- 生成する宣言はすべて `public`。型の対応は、整数・浮動小数は大きさの同じ kirx の型、enum は `u32`（負の値があれば `i32`）、構造体は `extern cpp` の struct、ポインタは生ポインタ（関数の引数の `const char*` は `string`）、関数ポインタは `extern fn`、配列のフィールドは `T[N]`。不完全型（`GLFWwindow` など）は空の struct にして、ポインタで使う。共用体も struct にする（フィールドは共用体のメンバ。リテラルでは 1 つだけ書く）。kirx の予約語と同じ名前のフィールド・ビットフィールド・可変長引数の関数は生成しない（理由のコメントを残す）。
- 生ポインタを受け渡す関数は、§9.3 のとおり unsafe の中でだけ呼べる。生の層の上に、unsafe を使わない層を kirx で書いて使う（§11.4 の同梱のライブラリがそうしている）。
- `--vk-xml` に Vulkan の仕様の XML（vk.xml。Vulkan-Headers の `share/vulkan/registry/vk.xml`）を渡すと、ヘッダにない情報も使って、使いやすい宣言を足す（仮決め）。型と関数の形は今までどおりヘッダから読む。
  - **struct のメンバの決まった値**（`values`）: フィールドのデフォルト値にする（`u32 sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;`。§9.4）。`vk.VkApplicationInfo{apiVersion: v}` のように sType を書かずに作れる。
  - **省略できる引数**（`optional`）: 末尾から続く省略できる引数を、デフォルト引数にする（ポインタは `null`、整数は `0`）。`vkDestroyInstance(instance)` のように `pAllocator` を省ける。デフォルト引数は末尾にしか書けないので、途中の省略できる引数（`vkCreateInstance` の `pAllocator`）はそのまま。ハンドル（`VkFence` など）は、片付けるものを書き忘れないように省略させない。
  - **配列の長さ**（`len`）: List を受け取る・返すラッパー関数（名前は元の関数の名前に `List` を付けたもの。`unsafe`）を生成する。
    - 要素の数を書き込むポインタと、要素を書き込む配列で終わる関数（`vkEnumeratePhysicalDevices(instance, &count, devices)`）は、2 回呼んで List を返す。VkResult を返す関数は `Result<List<T>, i32>`（Err は VkResult。VK_INCOMPLETE なら呼び直す）、void の関数は `List<T>`。`vk.vkEnumeratePhysicalDevicesList(instance)`。要素の struct は、デフォルト値（sType）を入れてから渡す。
    - 要素の数と、その数の要素を読む配列を受け取る関数（`vkQueueSubmit(queue, count, submits, fence)`）は、配列の代わりに List を受け取り、要素の数は List の長さにする（`vk.vkQueueSubmitList(queue, [submit], fence)`）。同じ要素の数を使う List が 2 つ以上あり、長さが違えば panic。

---

## 10. モジュールシステム

- **ヘッダファイルは存在しない。** 1つのファイルが1つのモジュールになる。
- ディレクトリ構造がそのままモジュールのパスになる。

```
src/
  main.kirx
  geometry/
    vec.kirx         → module geometry.vec
```

```cpp
import std.io;
import geometry.vec;
import geometry.vec { Vec2, dot };   // 特定のものだけ取り込む

public struct Vec2 { ... }           // public を付けたものだけがモジュール外から見える
```

- 循環 import は許可しない（決定）。`a → b → a` のように import が循環していれば E0014 にして、循環の道筋を表示する。共通に使う宣言は別のモジュールに分ける。

今の実装の規則（仮決め）:

- 入口のモジュールは `src/main.kirx`（.kirx ファイルを直接ビルドするときはそのファイル）。`import a.b;` のモジュールは `src/a/b.kirx` から読む。入口のモジュールから import をたどって届くモジュールだけを読む。入口のモジュール自身は import できない。
- import はファイルの先頭（宣言より前）に書く。
- `import geometry.vec;` の後は、パスの最後の名前を付けて `vec.Vec2`・`vec.dot(a, b)`・`vec.Dir.Up` のように使う（型の位置でも `vec.Vec2 v`）。`vec` はそのファイルの中では、変数などほかの名前に使えない。
- `import geometry.vec { Vec2, dot };` は、書いた名前をそのまま使えるようにする（自分の宣言と同じ名前ならエラー）。
- トップレベルの struct / class / interface / enum / 関数は、`public` を付けたものだけがほかのモジュールから使える（付けていないものを使うと E0358）。メンバのアクセス修飾子（§6.4）はそのまま。
- ほかのモジュールの同じ名前の宣言とは重ならない（生成する C++ の名前にモジュールを表す文字列を付ける）。
- import したモジュールが見つからなければ E0013。
- C++ はモジュールごとに `.hpp` と `.cpp` に分けて生成する（入口のモジュールは `main.hpp` / `main.cpp`、`geometry.vec` は `geometry/vec.hpp` / `geometry/vec.cpp`）。`.hpp` には import したモジュールの `.hpp` のインクルード、宣言、struct / enum の定義、ジェネリックな関数・型（テンプレート）の定義を置く。`.cpp` にはそれ以外の関数・メソッドの定義を置く。モジュールを 1 つ変えても、それを import していないモジュールの `.cpp` はコンパイルし直さない。.kirx ファイルを直接ビルドするときは、今までどおり 1 つの `.cpp` にする。

---

## 11. ツールチェーン / ビルド

公式ツール `kirx` が CMake + パッケージマネージャの役割をすべて担う。

```
kirx new myapp          # プロジェクト作成
kirx build              # ビルド (--release)
kirx run                # ビルドして実行
kirx test               # テスト実行（§12.5）
kirx add json           # 依存パッケージを追加
kirx fmt                # フォーマッタ（§11.3）
kirx update             # kirx と、kirx に要る道具を新しくする（§11.5）
```

### 11.1 kirx.toml

```toml
[package]
name = "myapp"
version = "0.1.0"
lang = "en"                                         # メッセージの言語（"en" か "ja"。省略すると英語）

[dependencies]
json = "1.2"                                        # kirx パッケージ
mathlib = { git = "https://github.com/foo/mathlib" }

[cpp.dependencies]                                  # C/C++ ライブラリ（vcpkg から取得）
fmt  = "11.0"
sdl3 = { version = "3.2", features = ["vulkan"] }

[build]
cpp-compiler = "auto"                               # clang++ / g++ を自動検出
```

- インクルードパス、リンクフラグ、リンク順はツールが自動で解決する。ユーザーが書く必要はない。
- 今の実装の規則:
  - `[package]` の `name`（英小文字・数字・`_`。英小文字で始め、予約語は使えない）と `version` は必須。
  - `[dependencies]` の取得元は `git = "URL"`（`rev` / `tag` / `branch` のどれか 1 つを付けられる）か `path = "ディレクトリ"`。`json = "1.2"` のようなバージョンだけの指定は、パッケージの置き場所ができるまで使えない。
  - 依存するパッケージも kirx.toml を持つプロジェクトで、`[package] name` は依存に付けた名前と同じにする（違えば E0017）。依存の依存もたどる。同じ名前のパッケージを違う取得元から使うことはできない（E0017）。
  - `import mathlib.geo.point;` のように、パスの先頭が依存の名前ならそのパッケージの `src/geo/point.kirx`、`import mathlib;` だけなら `src/lib.kirx` を読む。依存と同じ名前の自分のモジュール（`src/mathlib.kirx`）は import できない。依存するパッケージの中の import は、そのパッケージのモジュールと依存を指す。
  - git の依存は `target/deps/<名前>/` に clone し、決めたコミットを `kirx.lock` に書く。次からはそのコミットを使う（依存の先が進んでも変わらない。kirx.lock を消すか、kirx.toml の git / rev / tag / branch を変えると決め直す）。取得済みなら git を呼ばない。path の依存は kirx.lock に書かない。
  - 知らないキーはエラー（E0010）。書き間違いに気づけるように。
  - `[package] lang` は kirx が表示するメッセージ（エラー・警告・ヘルプ、言語サーバーの診断とホバー、生成したプログラムの panic）の言語。`"en"`（英語）か `"ja"`（日本語）で、ほかの値は E0010。書かなければ英語。環境変数 `KIRX_LANG`（`en` / `ja`）があればそちらを優先する（仮決め。英語で読みたい人が、日本語のプロジェクトでも英語にできるように）。kirx コマンドは今いるディレクトリのプロジェクトの、言語サーバーは開いたファイルのプロジェクトの lang を使う。依存するパッケージの lang は使わない。プロジェクトの外の .kirx ファイルは `KIRX_LANG` か英語。
  - `git` / `rev` / `tag` / `branch` に、`-` で始まる値と制御文字（改行など）を含む値は書けない（E0010。git がオプションとして読み、`--upload-pack=...` でコマンドを実行できてしまうため）。kirx.lock の `commit` と `vcpkg-baseline` は 16 進数の 40 文字（か 64 文字）でなければ E0017。git は `GIT_ALLOW_PROTOCOL=https:http:ssh:git:file` で呼ぶ（`ext::` のような、URL でコマンドを実行できる転送を使わせない）。
  - kirx コマンドは、今いるディレクトリから親へ順に kirx.toml を探し、見つかったディレクトリをプロジェクトのルートにする。
  - `kirx new myapp` は `myapp/kirx.toml`・`myapp/src/main.kirx`（Hello, world!）・`myapp/.gitignore`（`/target/`）を作る。ディレクトリが空でなければ作らない（E0012）。git リポジトリの初期化はしない（仮決め）。
  - `kirx build` / `kirx run` に .kirx ファイルを渡さなければ、プロジェクトをビルドする。実行ファイルは `target/debug/<name>`（`--release` なら `target/release/<name>`）。
  - プロジェクトのビルドでは、生成した C++ を `target/gen/` に置き、`target/CMakeLists.txt` を生成して CMake + Ninja でビルドする（CMake 3.25 以上と Ninja が必要。なければ E0015）。`-o` と `--emit-cpp` はプロジェクトのビルドでは使えない。`kirx build` は成功すると、実行ファイルのパスを標準エラー出力に 1 行表示する。`kirx run` は何も表示せずにプログラムを実行する（終了コードはプログラムのもの）。`kirx run -- a b` の `a b` はプログラムに渡す。`[cpp.dependencies]` は §11.2。

### 11.2 C/C++ ライブラリの管理（vcpkg）

- C/C++ ライブラリは **vcpkg** で管理する。
- `kirx` は `[cpp.dependencies]` から vcpkg の manifest（`vcpkg.json`）を内部で生成し、vcpkg を呼び出してライブラリを取得・ビルドする。ユーザーが `vcpkg.json` を書く必要はない。
- 取得したバージョンはロックファイル（`kirx.lock`）に記録し、同じバージョンでビルドできるようにする。
- `kirx add --cpp fmt` で C++ ライブラリを追加できる。
- ビルドは差分ビルド（変更したモジュールだけを再コンパイル）。
- 今の実装の規則（仮決め）:
  - `[cpp.dependencies]` の値は vcpkg の版（`fmt = "12.2.1"`。その版以上を使う）か、版と機能の表（`sdl3 = { version = "3.4.22", features = ["vulkan"] }`）。版を決めないなら `"*"`（ベースラインの版を使う）。版は vcpkg の版の名前をそのまま書く（vcpkg にない版はエラー）。
  - vcpkg は、環境変数 `VCPKG_ROOT` があればそれを、なければ `~/.kirx/vcpkg` を使う（なければ初回のビルドで取得して bootstrap する。git が要る）。
  - ライブラリの版は vcpkg のベースライン（コミット）で決まる。最初にビルドしたときの vcpkg の先頭のコミットを `kirx.lock` の `[cpp] vcpkg-baseline` に書き、次からはそれを使う（kirx.lock から消すと決め直す）。手元の vcpkg にそのコミットがなければ `git fetch` する。
  - ビルドでは `target/vcpkg.json` を生成し、CMake の構成のときに vcpkg がライブラリをビルドする（`target/vcpkg_installed/`。debug と release で共有する）。リンクするターゲットは、ライブラリの usage ファイルか CMake の設定ファイル（`find_package` で読むもの）から決める。インクルードパスも自動で足す。
  - `[cpp.dependencies]` の名前と `features` は vcpkg の名前の形（英小文字・数字を `-` でつないだもの）、`[system.dependencies]` の名前は pkg-config の名前の形（英数字と `.` `_` `+` `-`）でなければ E0010。版は英数字と `.` `_` `+` `~` `-` `#` か `"*"`。名前はパス（`ports/<名前>`）と生成する CMake に入るので、`..` や引用符を通さない。
  - ライブラリの名前が vcpkg になければ、vcpkg を呼ぶ前に E0020。vcpkg の取得・ビルドに失敗したときも E0020。
  - 依存する kirx パッケージの `[cpp.dependencies]` はまだ見ない（入口のプロジェクトのものだけ）。
  - `[system.dependencies]` には、vcpkg ではなくシステムに入っているライブラリを pkg-config の名前で書く（`glfw3 = "3.3"`。その版以上。`"*"` なら版を問わない）。CMake の `pkg_check_modules` で探してインクルードパスとリンクを足す（pkg-config が要る）。見つからなければビルドに失敗する（ライブラリを OS のパッケージで入れる）。依存するパッケージ・同梱のライブラリ（§11.4）の `[system.dependencies]` も使う。
  - `kirx add <名前> --git <URL> [--tag | --rev | --branch]` / `kirx add <名前> --path <ディレクトリ>` は `[dependencies]` に、`kirx add --cpp <名前> [--version <版>] [--features a,b]` は `[cpp.dependencies]` に 1 行足す（ほかの行やコメントはそのまま）。`--cpp` で版を書かなければ、vcpkg があればベースラインでの版を、なければ `"*"` を書く。`kirx add json` のような名前だけの指定は、パッケージの置き場所ができるまで使えない（E0010）。

---

### 11.3 kirx fmt

- `kirx fmt` はプロジェクトの src/ の .kirx ファイルすべてを、`kirx fmt a.kirx b.kirx` は渡したファイルを整形して書き換える。`--check` なら書き換えず、整形されていないファイルがあれば報告して終了コード 1（E0019）。
- 整形はトークンとコメントの並びを変えず、空白だけを整える。行の分け方は書いたとおりに残す（長い行の折り返しはしない）。
  - インデントは空白 4 つ。括弧の中と、次の行に続く文を 1 段深くする。
  - 空行は続けて 1 行まで。`{` の直後・`}` の直前・ファイルの先頭の空行は消す。行末の空白は消し、最後に改行を 1 つ置く。
  - 行の中の空白は、`,` の後、2 項演算子の前後、`{` の前、`if (` などに 1 つ置き、括弧の内側・`.` の前後・呼び出しの `(` の前は詰める。トークンだけでは決まらないもの（`List<int>` と `a < b` など）は書いたとおり。
  - 行末のコメントの前の空白は書いたとおり（揃えたコメントを崩さない）。コメントと複数行の文字列の中身は変えない。
- 字句・構文のエラーがあるファイルは整形しない（書き換えない）。
- 細かい規則は仮決め（compiler/format/format.hpp）。設定ファイルで変える仕組みは作らない。

### 11.4 同梱のライブラリ

kirx と一緒に配るライブラリ。kirx.toml に書かなくても、import すれば使える。同じパスのモジュールがプロジェクト内にある場合は、そちらを優先する。例えば `src/math/ops.kirx` を `import math.ops;` で読みながら、同梱の `math.vector` も利用できる。kirx.toml に明示した依存は従来どおりローカルモジュールより優先する。

| ライブラリ | モジュール | 内容 |
|---|---|---|
| `math` | `math.vector` | [ゲーム向けベクトル](../lib/math/README.md)。`Vec2`・`Vec3`・`Vec4`・`IVec2` の演算と正規化・補間・反射・屈折 |
| `math` | `math.matrix` | [列優先の行列・回転・カメラ](../lib/math/README.md#mathmatrix)。`Mat3`、`Mat4`、`Quat`、`Transform`。透視除算後の深度は 0〜1 |
| `math` | `math.geometry` | [3D の交差判定](../lib/math/README.md#mathgeometry)。レイと箱・平面の交差、深度 0〜1 の視錐台によるカリング。境界を含む |
| `math` | `math.simd` | [同次座標の一括変換](../lib/math/README.md#mathsimd)。CPU に合わせて SSE2・AVX・NEON またはスカラー処理を選択 |
| `memory` | `memory.pool` | [固定容量の Pool<T> と世代付きハンドル](../lib/memory/README.md)。枯渇時は `null`、返却済みや別プールのハンドルは無効 |
| `gfx` | `gfx.glfw` | 窓・キーボード・マウス（GLFW）。unsafe を書かずに使える |
| | `gfx.vulkan` | Vulkan で描く（GPU・シェーダ・パイプライン・スワップチェーン・オフスクリーンの描画）。unsafe を書かずに使える |
| | `gfx.raw.glfw` / `gfx.raw.vk` | 生の層（GLFW 3.3 と Vulkan 1.0〜1.3 のコアおよび選択した拡張。対象は `lib/gfx/bindgen/vk.txt`） |
| | `gfx.raw.vk_loader` | volk によるグローバル・インスタンス・デバイス関数の読み込み |
| | `gfx.vk_handles` | Vulkan のポインタを内部に持つ型付きハンドル。リソースの寿命はアプリが管理する |
| | `gfx.vk_calls` / `gfx.vk_glfw` | 型付きハンドル・構造体・List・ref で Vulkan の各操作を呼ぶ |

```cpp
import gfx.glfw;
import gfx.vulkan;

void main() {
    glfw.Glfw g = glfw.Glfw.init().expect("GLFW");
    // Vulkan で描く窓は OpenGL の文脈を作らずに開く
    glfw.WindowOptions options = glfw.WindowOptions{api: glfw.ClientApi.None};
    glfw.Window w = g.open_window(800, 600, "三角形", options).expect("窓");
    vulkan.Gpu gpu = vulkan.Gpu.create_for_window(g, w, "triangle").expect("Vulkan");
    // シェーダ・スワップチェーン・パイプラインを作り、毎回 swapchain.render(...) で描く
}
```

- 今の実装の規則（仮決め）:
  - 同梱のライブラリは `<置き場所>/<名前>/` の kirx のパッケージ（kirx.toml と src/）。置き場所は、環境変数 `KIRX_LIB_DIR`、インストールした kirx なら `<prefix>/share/kirx/lib`、ソースツリーでビルドした kirx ならそのツリーの `lib/` の順に探す。
  - プロジェクトのモジュールが、パスの先頭が同梱のライブラリの名前のモジュールを import すると（`import gfx.glfw;`）、そのパッケージを依存に加える。`[dependencies]` に同じ名前があれば、そちらを使う。
  - 同梱のライブラリの `[cpp.dependencies]`（vcpkg）・`[system.dependencies]`（pkg-config）と src/ の C++ のソースも使う。
  - `gfx` は Vulkan のローダーを vcpkg の volk で読み込み（Vulkan SDK は要らない。実行には Vulkan のドライバが要る）、GLFW はシステムのもの（pkg-config の `glfw3`。Ubuntu なら `libglfw3-dev`、Arch なら `glfw`）を使う。サンプルは examples/gfx/。
  - Vulkan のオブジェクトは class で包み、デストラクタで片付ける（GPU の仕事が終わるのを待ってから）。各オブジェクトは作った `Gpu` を持つ。エラーは `Result<T, string>`。
  - `gfx.glfw` の窓は、`WindowOptions.api`（`glfw.ClientApi.OpenGL`（既定）/ `OpenGLES` / `None`）で描画の文脈（GLFW_CLIENT_API）を選ぶ。`None` 以外なら、窓を開いたときにその文脈を今の文脈にし（glfwMakeContextCurrent）、`vsync` に従って glfwSwapInterval を呼ぶ。ループの最後で `w.swap_buffers()`（glfwSwapBuffers）を呼ぶと、描いたものが窓に出る。`w.clear(r, g, b)` は OpenGL で 1 色に塗る（glClearColor・glClear を glfwGetProcAddress で読み込むので、libGL はリンクしない）。`None` の窓では `swap_buffers` と `clear` は何もしない。`Gpu.create_for_window` は文脈のある窓を受け付けない（Vulkan の surface を作れないため）。
  - 窓のシステムは `Glfw.init(glfw.InitOptions{platform: glfw.Platform.X11})` のように選べる（`Any`（既定）/ `X11` / `Wayland`。GLFW 3.4 以上。GLFW 3.3 や、その窓のシステムが使えないときは `init` が Err）。`g.platform()` は使っている窓のシステム。Wayland では、一度も描いていない窓は画面に出ないので、文脈なしで開いて何も描かない窓は見えない。

### 11.5 セットアップと更新（install.sh・kirx update）

- リポジトリの `install.sh` は、kirx に要るもの（Clang 19 以上か GCC 14 以上・CMake 3.25 以上・Ninja・git・curl・zip・unzip・tar・pkg-config と、なくてもよい GLFW・Vulkan のドライバ・libclang）をパッケージマネージャー（pacman・apt・dnf・zypper）で入れ、vcpkg を取得し、kirx をソースからビルドして入れる。初めては `curl -fsSL https://raw.githubusercontent.com/K-SoftwareDeveloper/kirx/main/install.sh | sh` のように使う。
- `kirx update` は、インストールした `<prefix>/share/kirx/install.sh` を `--update --prefix <prefix> --current <今の版>` で呼ぶ。スクリプトは、kirx のリポジトリのタグ（`vX.Y.Z`。プレリリースは数えない）から最新のリリースを調べ、新しければソースを取得して（`~/.kirx/src`）その版のスクリプトで続け（新しい版で要るものが変わったときのため）、ビルドして同じ場所に入れ直す。最新でも、足りない・古い道具は入れ、vcpkg は `git pull` で新しくする。
  - `--check`: 何も入れず、新しい版があるか・足りないものがあるかだけ表示する。`-y` / `--yes`: パッケージを入れる前に確かめない。`--force`: 同じ版でもビルドし直す。`--version <版>`: 入れる版（`v0.3.0` や `main`）。
- 今の実装の規則（仮決め）:
  - Linux だけ。パッケージを入れるときは、何を入れるかを表示して確かめる（root でなければ sudo を使う）。ディストリビューションの CMake が古ければ、CMake の公式のバイナリを `~/.kirx/tools` に入れる。ディストリビューションの既定のコンパイラが古ければ、版付きのパッケージ（`g++-14` など）を入れる。なくてもよいものは初めてのときだけ入れる（`--minimal` で入れない）。
  - kirx の置き場所は `--prefix`（既定は `~/.local`）。ソース・ビルド・vcpkg（`VCPKG_ROOT` がなければ）・CMake は `~/.kirx`（環境変数 `KIRX_HOME`）に置く。
  - `<prefix>/bin` が PATH にないときや、kirx が CXX なしで選ぶコンパイラ（clang++ → g++ → c++ の順で最初に見つかったもの）が古いときは、PATH・CXX を設定する `~/.kirx/env` を書き、`~/.bashrc`・`~/.zshrc`・`~/.profile`（あるもの）から読むようにする（`--no-modify-path` で書き換えない）。
  - ソースツリーの install.sh を直接実行すると、そのツリーをビルドして入れる。インストールしていない kirx（ビルドしたディレクトリのもの）の `kirx update` は `--check` だけ使える（それ以外は E0022）。最新のリリースの取得元は環境変数 `KIRX_REPO` で変えられる（テスト用）。

## 12. 標準ライブラリ（初期スコープ）

| モジュール | 内容 |
|---|---|
| `std.core` | 組み込み型、`Optional`, `Result<T, E>` |
| `std.collections` | `List<T>`, `Map<K,V>`, `Set<T>`。`map/filter/reduce/sort/find/any/all/zip/enumerate` などのメソッド |
| `std.string` | 分割、置換、トリム、検索、書式化 |
| `std.io` | `print`, `println`, ファイル入出力 |
| `std.fs` | パスの操作、ファイル種別、ディレクトリ作成・列挙 |
| `std.json` | JSON の解析、生成、文字列化 |
| `std.memory` | アラインメント指定付きのバイト列、COW の計測、フレーム用 Arena |
| `std.process` | 子プロセスの同期実行と出力の取得 |
| `std.math` | 数学関数 |
| `std.simd` | 固定幅の単精度ベクトル `f32x4`、読み書き、四則演算 |
| `std.test` | テストフレームワーク |

### 12.1 使い方

- 標準ライブラリのモジュールは `import std.<名前>;` で取り込む。コンパイラ組み込みのモジュールと、同梱の `lib/std/` から読み込むモジュールがある。依存するパッケージに `std` という名前は使えない（`std.` で始まる import は常に標準ライブラリ）。
- `import std.math;` の後は `math.sqrt(2.0)` のようにモジュール名を付けて呼ぶ。`import std.math { sqrt, max };` なら名前だけで呼べる。
- 文字列・文字のメソッド（`s.trim()`、`c.is_digit()` など）は import しなくても使える。`import std.string;` は書いてもよいが何も足さない（名前は取り込めない）。
- 同じ名前の関数が型ごとにあるもの（`math.abs`・`min`・`max`、`test.assert_eq`）は、引数の型がちょうど合うものを選ぶ。数の型は変換しない（`math.min(1, 2.0)` はエラー。`math.min(f64(1), 2.0)` と書く）。ただし数のリテラルは、ほかの引数で選べればその型になる（n が `i64` なら `math.max(n, 0)` の 0 も `i64`）。
- `print(x)` は `println` と同じ値を受け取り、改行を付けずに書く。`print` / `println` は import なしで使える組み込み関数。

### 12.2 std.string

| メソッド | 内容 |
|---|---|
| `trim()` / `trim_start()` / `trim_end()` | 前後の ASCII の空白（スペース・タブ・改行など）を取り除く |
| `starts_with(s)` / `ends_with(s)` / `contains(s)` | 前・後ろ・どこかにあるか |
| `find(s)` → `int?` | 最初に現れるバイトの位置。なければ null |
| `replace(from, to)` | すべて置き換える。from が空なら panic |
| `split(sep)` → `List<string>` / `lines()` → `List<string>` | 区切る。`lines` は `\n` と `\r\n` で区切り、最後の改行の後ろは行にしない |
| `to_upper()` / `to_lower()` | ASCII の英字だけを変える |
| `repeat(n)` | n 回つなげる。n が負なら panic |
| `slice(start, end)` | `[start, end)` のバイトの部分。範囲外か文字の途中なら panic |
| `is_empty()`、`len`、`chars()` | 空か、バイト数、文字のリスト |
| `parse_int()` → `int?` / `parse_float()` → `f64?` | 全体が 10 進の数として読めれば値、読めなければ null（前後の空白も許さない） |
| `List<string>` の `join(sep)` | 要素を sep でつなげる |
| `bytes()` → `List<u8>` / `c_bytes()` → `List<u8>` | UTF-8 のバイト列。`c_bytes` は最後に 0 を付ける（C の文字列に渡す。§9.4） |
| `List<u8>` の `utf8()` → `string?` | バイト列を UTF-8 の文字列として読む。正しい UTF-8 でなければ null |

文字（`char`）: `is_digit()`、`is_alpha()`（ASCII の英字）、`is_whitespace()`（Unicode の White_Space）、`to_upper()` / `to_lower()`（ASCII だけ）、`to_string()`。

### 12.3 std.math

`sqrt`、`pow`、`exp`、`log`、`log10`、`sin`、`cos`、`tan`、`atan2`、`floor`、`ceil`、`round`（0.5 は 0 から遠い方へ）は `f64` を受け取って `f64` を返す。`abs`・`min`・`max` は `int`・`i64`・`f64` のどれか（整数の `abs` の最小値はオーバーフロー）。`pi()` は円周率。

### 12.4 std.io

| 関数 | 内容 |
|---|---|
| `read_file(path)` → `Result<string, string>` | ファイルの中身 |
| `write_file(path, text)` / `append_file(path, text)` → `Result<void, string>` | 置き換える・最後に足す（なければ作る） |
| `file_exists(path)` → `bool` | ファイルを開けるか |
| `read_bytes(path)` → `Result<List<u8>, string>` / `write_bytes(path, bytes)` → `Result<void, string>` | バイト列のまま読む・書く（シェーダの SPIR-V など） |
| `read_line()` → `string?` | 標準入力から 1 行（改行を除く）。入力の終わりなら null |
| `eprintln(text)` | 標準エラー出力に改行付きで書く |

- 失敗したときの `Err` はエラーの説明の文字列（パスと OS のエラーを含む）。エラーの種類を表す型（`IoError`）は v0.1 では作らない。

### 12.5 std.test と `kirx test`

```cpp
import std.test;

int add(int a, int b) => a + b;

void test_add() {
    test.assert_eq(add(1, 2), 3);
    test.assert("abc".starts_with("a"));
}
```

- `void test_名前()`（引数なし、ジェネリックでない、トップレベルの関数）がテストになる。どのモジュールに書いてもよい。
- `test.assert(cond)`、`test.assert_eq(a, b)` / `test.assert_ne(a, b)`（`int`・`i64`・`f64`・`bool`・`char`・`string`）、`test.fail(msg)`。失敗すると panic し、そのテストは失敗になる（値と .kirx の行を表示する）。
- `kirx test` はプロジェクトの src/ の .kirx ファイルすべて（main.kirx から import されていなくてもよい）のテストを走らせる。`kirx test file.kirx` はそのファイル（と import したモジュール）のテスト。テストのビルドでは `main` は要らない。
- テストは 1 つずつ別のプロセスで走らせる。panic したテストだけが失敗になり、残りのテストは続ける。失敗したテストがあれば終了コードは 1。
- `kirx test <文字列>` で、名前にその文字列を含むテストだけを走らせる。名前は入口のモジュールなら `test_add`、ほかのモジュールなら `geo.vec.test_dot`。
- プロジェクトのテストの生成物は target/test/ に置く（普段のビルドの target/debug/ とは別）。

### 12.6 std.time

| 関数 | 内容 |
|---|---|
| `monotonic()` → `f64` | ある時点からの秒数（単調に増える時計。経過時間を測る） |
| `millis()` → `i64` | 同じ時計のミリ秒 |
| `sleep(seconds)` | `f64` の秒数だけ止まる |

### 12.7 std.fs

| 関数 | 戻り値と動作 |
|---|---|
| `join(base, part)` | `Result<string, string>`。OS の規則でパスを結合する。絶対パスの `part` は `base` を置き換える。Windows のドライブ相対パスやルート相対パスも OS の規則に従う。 |
| `parent(path)` | `Result<string, string>`。親部分を返す。親部分を含まない相対パスでは空文字列、ルートではルートを返す。 |
| `filename(path)` | `Result<string, string>`。最後の名前を返す。末尾が区切り文字のパスやルートでは空文字列を返す。 |
| `kind(path)` | `Result<string, string>`。`"file"`、`"directory"`、`"symlink"`、`"other"`、`"missing"` のいずれかを返す。 |
| `create_directories(path)` | `Result<bool, string>`。不足する親も作る。作成した場合は `true`、既存のディレクトリなら `false`。 |
| `list_dir(path)` | `Result<List<string>, string>`。直下の名前を UTF-8 のバイト順に並べる。隠し項目も含み、`.` と `..` は含めない。 |

- パスは NUL を含まない UTF-8。区切りやルートの扱いは実行 OS に従う。新たに挿入する区切りは Linux と macOS では `/`、Windows では `\`。パスの結合や分割はファイルシステムにアクセスせず、`..` の解決も行わない。
- `kind` はパス末尾のシンボリックリンク自体を調べる。リンク切れでも `"symlink"` を返す。リンク自体を調べるときはパスの末尾に区切り文字を付けない。`create_directories` と `list_dir` はディレクトリを指すリンクをたどる。`list_dir` は項目の中に再帰しない。
- パスが無効、アクセスが拒否された、列挙した名前を UTF-8 で表せないなどの場合は `Err` を返す。`create_directories` は途中で失敗した場合、作成済みの親ディレクトリを残すことがある。

### 12.8 std.json

`import std.json;` で `json.Value` と関数を使える。値は変更不可で、コピーは内部データを共有する。`set` は指定したキーを追加または置換した新しい値を返す。

| 関数 | 戻り値と動作 |
|---|---|
| `parse(text)` | `Result<json.Value, string>`。JSON 値をひとつ読み込む。 |
| `stringify(value)` | `string`。インデントのない UTF-8 の JSON を返す。オブジェクトのキーは UTF-8 のバイト順。 |
| `kind(value)` | `string`。`null`、`boolean`、`integer`、`number`（浮動小数）、`string`、`array`、`object` のいずれか。 |
| `null_value()`、`boolean(bool)`、`integer(i64)`、`unsigned_integer(u64)`、`object()` | `json.Value`。JSON の null、真偽値、整数、空のオブジェクトを作る。 |
| `number(f64)`、`text(string)`、`array(List<json.Value>)` | `Result<json.Value, string>`。有限の浮動小数、UTF-8 文字列、配列を作る。 |
| `as_bool(value)`、`as_i64(value)`、`as_u64(value)`、`as_f64(value)`、`as_string(value)`、`as_array(value)` | 各型の Optional。型が違うか整数が取得先の範囲外なら `null`。浮動小数から整数への変換は行わない。 |
| `keys(value)` | `List<string>?`。オブジェクトのキーを UTF-8 のバイト順に返す。 |
| `get(value, key)` | `json.Value?`。値が JSON の null ならそれを含む Optional。キーがないかオブジェクトでなければ空の Optional。 |
| `set(value, key, replacement)` | `Result<json.Value, string>`。更新済みのオブジェクトを返す。 |

- 整数の範囲は −2⁶³〜2⁶⁴−1。範囲内なら解析から文字列化まで正確に保持する。小数点または指数のある数は有限の `f64` に丸める。`as_f64` で整数を読むと `f64` の精度に丸められる場合がある。浮動小数は文字列化後も小数点または指数を持つ。
- `parse` の `Err` は入力先頭から数えたバイト位置（1 始まり）と理由を含む。重複キーはエスケープを復号して比較する。不正な UTF-8、未対応のサロゲート、BOM、末尾カンマ、余分な入力、範囲外の数値を拒否する。
- 配列とオブジェクトのネスト上限は合計128段。解析、配列の作成、オブジェクトの更新に適用する。

### 12.9 std.process

`process.run(executable, args, cwd)` は `string` の実行ファイルパス、`List<string>` の引数、`string?` の作業ディレクトリを取り、`Result<(i64, List<u8>, List<u8>), string>` を返す。`cwd` に `null` を渡すと親の作業ディレクトリを使う。

- シェルを経由せず、指定したファイルを起動する。実行ファイルと作業ディレクトリを相対パスで指定すると、どちらも呼び出し元の作業ディレクトリを基準に解決する。`PATH` 検索は行わない。
- 引数はリストの要素ごとにひとつ渡すため、呼び出し側で空白や引用符をエスケープしてコマンド文字列を作る必要はない。実行ファイルのパス、引数、作業ディレクトリは NUL を含まない UTF-8。Windows では `.exe` を指定し、引数を C ランタイムの規則で復元できるようエンコードする。[Windows の引数規則](https://learn.microsoft.com/en-us/cpp/c-language/parsing-c-command-line-arguments)
- 子は親の環境変数を引き継ぎ、標準入力は EOF になる。タプルの順は終了コード、標準出力、標準エラー。出力は二つのストリームから回収し、改行や文字コードを変換せずにメモリへ保持する。
- 非ゼロ終了も `Ok`。起動、出力の取得、終了待ちの失敗は `Err`。POSIX でシグナル終了したときは `128 + シグナル番号`、Windows では OS の符号なし32ビット終了コードを `i64` で返す。

### 12.10 std.memory

既定の C++23 バックエンドで使用できる。実験的な LLVM バックエンドには未実装。

```cpp
import std.memory;

void main() {
    List<int> indices = [];
    if (indices.set_allocator(0, 64)) {
        indices.push(3);
    }
    auto buffer = memory.aligned_buffer(4096, 256, 0).unwrap();
    buffer[0] = 42;
}
```

- `list.capacity` は現在の要素領域に収まる要素数（`int`）。使用中の要素も含む。未確保なら 0。バイト数ではなく、`int` に収まらない場合は panic する。
- `list.reserve(n) -> bool` は長さや内容を変えずに少なくとも n 要素分の領域を予約する。負の値なら変更せず `false` を返す。予約済みの容量は縮めない。共有中に長さより大きい値を指定すると、書き込みに備えてその場で分離する。単独所有の間は、長さが容量を超えるまで `push` で要素領域を再確保しない。予約後に共有すると書き込み時の COW で新しい領域が必要になる。
- `list.clear() -> void` は従来どおり長さと容量を 0 にし、このリストが持つ要素領域への参照を手放す。
- `list.clear_keep_capacity() -> void` は長さだけを 0 にする。単独所有なら要素を先頭から破棄し、同じ領域を再利用する。共有中なら他のリストや Slice に元の要素を残し、このリストには同じ確保元で従来の容量以上の空の領域を確保する。要素のコピーは行わない。

既定の C++23 バックエンドでは、フレームごとに作り直す描画リストを次のように使い回せる。

```cpp
void main() {
    List<int> visible = [];
    visible.reserve(1024);
    for (int frame in 0..3) {
        visible.clear_keep_capacity();
        visible.push(frame);
        println(visible.len); // 毎回 1
    }
}
```

- `list.set_allocator(id, alignment) -> bool` は空のリストの要素領域に適用する。ID 0 は標準ヒープ、正の ID は登録済みのアロケータ、負の ID はスコープ内の Arena。アラインメントはバイト単位の正の 2 の累乗で、要素の自然アラインメント以上に切り上げる。不正値、未登録 ID、要素が残っている場合は変更せず `false` を返す。
- COW による複製、伸長、`clear()` 後の再利用でも選択した確保元を保つ。リストの管理情報と `map` 等で新規生成するリストには既定のアロケータを使う。要素領域の確保に失敗すると panic する。
- `memory.aligned_buffer(bytes, alignment, id) -> List<u8>?` は指定した境界に先頭を揃え、ゼロ初期化したバイト列を返す。負の長さや不正な指定は `null`。0 バイトは空のリスト。GPU メモリの確保・転送・同期は描画 API の責務。転送元のアドレスを使用中はリストを変更・破棄しない。

#### 所有権と COW の計測

`KIRX_TRACE_OWNERSHIP=1 kirx run sample.kirx` で、コンパイル時の最終使用解析の結果を標準エラーに出力できる。対象は名前のあるローカル変数や引数を直接渡す箇所。出力にはソース位置、操作、変数名、型が含まれる。

- `borrow` は `const ref` で読み取る。呼び出し元を書き換える関数には `ref` を使う。
- `move` は所有権を移す。後で使わない変数でも、キャプチャやデストラクタなどの制約で移せない場合がある。
- `share` は List・Map・Set のバッファを共有する。実際に複製するかどうかは書き込み時に決まる。
- `copy` は構造体や固定長配列の値をコピーする。構造体の中にあるコレクションはバッファを共有する。

```cpp
import std.memory;

int first(const ref List<int> xs) => xs[0];

void main() {
    memory.reset_cow_stats();
    List<int> original = [1, 2, 3];
    println(first(original)); // borrow
    auto edited = original;   // share
    edited[0] = 9;            // 元の 3 要素を複製
    println(original[0]);     // 1
    auto finalList = edited;  // move
    finalList[1] = 8;
    auto stats = memory.list_cow_stats();
    println("{stats.0} {stats.1}"); // 1 12
}
```

`memory.list_cow_stats()`、`memory.map_cow_stats()`、`memory.set_cow_stats()` は現在のスレッドの累計を `(u64, u64)`（複製回数、複製した要素の合計バイト数）で返す。`memory.reset_cow_stats()` は同じスレッドの3種類の累計を 0 に戻す。

共有中の書き込みや `reserve` で要素を複製したときに数える。単なる共有、所有権の移動、単独所有時の再確保、要素を複製しないクリア、構造体自体の値コピーは含めない。バイト数は複製前の要素数と要素のサイズの積。Map はキーと値のペア、`List<bool>` は 8 要素で 1 バイト（端数切り上げ）として計算する。未使用の容量、木の管理領域、ポインタが指す先のデータは含めない。

#### 大きな暗黙コピーの警告

既定の C++23 バックエンドでは、上記の `copy` のうち、数値・文字・真偽値と、それらを含む固定長配列や構造体の合計が 1,024 バイト以上と分かる場合に W0004 を出す。パディング、型が未確定のフィールド、ヒープ上のデータは見積もりに含めない。これはソース上の値渡しに対する警告で、最適化後の実際のメモリ転送量を表すものではない。

読み取りだけなら関数の引数を `const ref` にする。意図的なコピーでは、コピー元の変数を使う行の直前に次のコメントを単独で置くと、その行だけ警告を抑制できる。

```cpp
int[256] data = [];
// kirx:allow(W0004)
auto snapshot = data;
```

#### フレーム用 Arena

ゲームループの外側で一度だけ領域を確保し、フレーム内で使った一時データを破棄してから先頭に巻き戻す。次の例は同じ 4 KiB を 60 回使う。

```cpp
import std.memory;

void draw_frame(int arena) {
    auto pixels = memory.aligned_buffer(4096, 256, arena).unwrap();
    pixels[0] = 42;
}

void main() {
    bool ok = memory.with_arena(4096, (arena) {
        for (int i = 0; i < 60; i++) {
            draw_frame(arena);
            if (!memory.reset_arena(arena)) {
                println("frame data still in use");
                return;
            }
        }
    });
    if (!ok) {
        println("could not create arena");
    }
}
```

- `memory.with_arena(bytes, body) -> bool` は固定容量の領域を作り、`fn(int) -> void` を同期的に一度呼ぶ。容量が正でない、領域を確保できない、または ID を使い切った場合はコールバックを呼ばずに `false` を返す。通常終了は `true`。受け取る負の ID は同じスレッドのコールバック実行中だけ有効で、再利用しない。入れ子も可能。
- `list.set_allocator(arena, alignment)` と `memory.aligned_buffer(bytes, alignment, arena)` で要素領域を指定する。先頭は 256 バイト境界。確保ごとに必要な境界まで進める。リストの伸長や COW による複製も容量を消費し、上限を超えると通常の List 確保失敗と同じく panic する。ヒープへの自動切り替えはない。リストの管理情報は引き続きヒープに置く。
- `memory.arena_used(arena) -> int?` はパディングと返却済み領域を含む使用バイト数。スコープ外の ID には `null` を返す。
- `memory.reset_arena(arena) -> bool` は使用中の領域がなければ先頭に戻して `true` を返す。無効な ID や生存中の領域があれば `false` を返し、既存のデータはそのまま残す。COW で共有している場合は最後の共有先まで解放する必要がある。
- 要素は通常の List と同様、最後の所有者が領域を解放するときに先頭から破棄する。クラスのデストラクタは最後の参照が消えた時点で実行する。リセット自体はデストラクタを呼ばない。コールバック終了時に領域全体を解放する。
- コールバックから値を返すとコンパイルエラーになる。外側のフィールド等に Arena を使うリストを残すと、コールバック終了時の実行時検査で panic する。`clear()` で空にしても確保元は残るので、外側にあるリストは `[]` を代入するか、空にしてから `set_allocator(0, 1)` で既定に戻す。生ポインタを扱う `unsafe` や外部 API では、解放前に利用を終える責任は呼び出し側にある。

#### C++ 側からの登録

`<kirx/allocator.hpp>` の `kirx::rt::MemoryResource` を実装し、`kirx::rt::Allocators::register_resource(id, shared_ptr)` で登録する。ID の重複は拒否する。`unregister_resource(id)` 後も、既存のリストは元の実装を最後の解放まで保持する。複数スレッドから使う場合は実装側で同期する。[登録例](../tests/cases/allocator_demo.hpp) と [KIRX からの使用例](../tests/cases/allocator.kirx) を参照。

- `Allocator{resource}` が呼び出す `allocate(bytes, alignment)` は要求を満たす独立した領域、失敗時は nullptr を返す。0 バイトと不正なアラインメントは実装を呼ばず nullptr を返す。例外は禁止。
- `deallocate(ptr, bytes, alignment)` は確保元に同じサイズと境界を渡す。nullptr は無操作。
- `reallocate(ptr, old_bytes, bytes, alignment)` は生バイト専用。元と同じ確保元・境界で新規確保し、短い方の長さだけコピーして旧領域を解放する。失敗時は nullptr を返し旧領域を維持する。新サイズ 0 は解放して nullptr を返す。オブジェクトを含む List は C++ の要素の移動・破棄規則に従う。

### 12.11 std.simd

`import std.simd;` で 4 個の単精度浮動小数点数を一組として扱える。既定の C++ バックエンドと、C++ 連携を使う LLVM バックエンドで利用できる。呼び出し側にポインタ操作や `unsafe` は不要。

| 操作 | 意味 |
|---|---|
| `simd.f32x4` | `lanes` に `f32[4]` を持つ値型。レーン番号は 0〜3。初期値はすべてゼロ |
| `simd.splat(x)` | `f32` の値を全レーンに複製する |
| `simd.load(xs, start)` | `List<f32>` を読み、`xs[start]` から順に 4 個をコピーした `simd.f32x4?` を返す。範囲外は `null` |
| `simd.store(ref xs, start, v)` | 同じ順で 4 個を書き込み `true`。範囲外は一切変更せず `false`。共有リストは書き込み時に複製する |
| `a + b`、`a - b`、`a * b`、`a / b` | 2 つの `f32x4` の同じ番号の要素を演算して新しい値を返す。通常の浮動小数点設定では、非ゼロの有限値をゼロで割ると符号付き無限大、ゼロ同士の除算は NaN |
| `simd.accelerated()` | ビルド時にベクトル実装を選択した場合は `true`、スカラー実装は `false` |

`start` はバイト数ではなく、0 始まりの要素番号（`int`）。`0 <= start <= xs.len - 4` のときだけ成功する。16 バイト境界への整列は不要。端数を自動で埋めたり、リストを伸ばしたりしない。

次の例は位置の各成分を 2 倍にする。4 個ずつ処理した後、余った要素を 1 個ずつ処理する。

```cpp
import std.simd;

void main() {
    List<f32> positions = [1.0, 2.0, 3.0, 4.0, 5.0];
    simd.f32x4 scale = simd.splat(2.0);
    int i = 0;
    while (i <= positions.len - 4) {
        simd.f32x4 v = simd.load(positions, i).unwrap();
        simd.store(ref positions, i, v * scale);
        i += 4;
    }
    while (i < positions.len) {
        positions[i] *= 2.0;
        i++;
    }
    println(positions[3]); // 8.0
    println(positions[4]); // 10.0
}
```

GCC・Clang でコンパイル対象が SSE2 または AArch64 NEON を保証する場合に 128 ビットのベクトル演算を使う。ほかの環境では同じ API のままスカラー演算に切り替わる。`KIRX_CXXFLAGS=-DKIRX_SIMD_SCALAR kirx run sample.kirx` でスカラー実装を検証できる。コンパイラの自動ベクトル化は独立した最適化である。

行列による大量の同次座標の変換には [math.simd](../lib/math/README.md#mathsimd) も利用できる。両モジュールを同時に使う場合は、`import std.simd { f32x4, load, store, splat };` のように名前を指定して衝突を避ける。

---

## 13. エラー処理

**Result 型 + `?` で伝播**する。**例外は言語に存在しない**（`throw` / `try` / `catch` はない）。

```cpp
Result<Config, IoError> load(string path) {
    string text = read_file(path)?;   // エラーならここで return
    return parse(text);
}

match (load("app.toml")) {
    Ok(cfg)  => run(cfg),
    Err(e)   => println("読み込み失敗: {e}"),
}
```

- `Result<T, E>` は `Ok(T)` と `Err(E)` の2つを持つ enum（§6.6）。C++ では `std::expected<T, E>`。
  - `Ok(x)` / `Err(e)` の `Result` の型は、置かれた所（変数の型・戻り値の型・引数の型など）から決める。決まらない所（`auto r = Ok(1);`）ではエラー。
  - T は `void` でもよい（`Result<void, E>`。値は `Ok()`、パターンは `Ok`）。E は `void` にできない。
  - `match` では `Ok(v)` / `Err(e)` のパターンで取り出す（`Result.Ok` とは書かない）。`==` で比べることと、`println` に渡すことはできない。
- `?` は `Err` ならその場で関数から `Err` を返し、`Ok` なら中身を取り出す。`?` を使える関数は戻り値が `Result`（または Optional）のものだけ。
  - `Result<T, E>` の `?` は、戻り値が `Result<U, E>`（エラーの値の型が同じ）の関数でだけ使える。エラーの値は変換しない。
  - `T?` の `?` は、null ならその場で null を返す。戻り値が `U?` の関数でだけ使える。
  - `Result<void, E>` の `?` の値は void（`check()?;` のように文として書く）。
  - `defer` の中・フィールドのデフォルト値・デフォルト引数・`super(...)` の引数・for の更新式には書けない。
  - `r?.m` は `T?` の `?.` と読むので、Result の値には使えない。Ok の値のメンバは `(r?).m` と書く。
- `Result` の戻り値を無視するとコンパイル警告。
- 値を取り出すメソッド（取り出せなければ panic）:
  - `Result<T, E>`: `is_ok()` / `is_err()`、`unwrap()`（Ok の値）、`unwrap_err()`（Err の値）、`expect(msg)`（Err なら msg で panic）、`unwrap_or(v)`（Err なら v。`Result<void, E>` にはない）。
  - `T?`: `unwrap()`、`expect(msg)`（null なら panic）。代わりの値は `??` で書く。
- 致命的なバグ（配列の範囲外アクセス、`unwrap()` の失敗、境界を越えた C++ 例外など）は `panic` でプロセスを停止する。`panic` は回復できない（捕まえる手段はない）。

---

## 14. 並行・並列処理

方針: **OS スレッドと構造化並行性を使い、非同期処理はスコープ内で完了させる。** データ競合はコンパイル時に防ぐ。

### 14.1 スレッドを越えて渡せるもの

| 型 | 別スレッドに渡せるか | 参照カウント |
|---|---|---|
| 組み込み型・`struct`・`enum` | 渡せる（コピーされる） | なし |
| `string`, `List<T>` などの COW 値型 | 渡せる（要素が渡せる型なら） | アトミック（複製の判定に使うだけなので、競合はまれ） |
| `unique struct` | 渡せる（所有権ごと移る） | なし |
| 普通の `class` | **渡せない**（コンパイルエラー） | 非アトミック（速い） |
| `shared class` | 渡せる | アトミック |

- 普通の `class` はスレッドをまたがないことが保証されるので、参照カウントを非アトミックにできる（C++ の `shared_ptr` より速い）。
- 複数スレッドで共有したいオブジェクトは `shared class` と宣言する。`shared class` のフィールドは、`const` か、スレッド間で安全な型（`Mutex<T>`、`Atomic<T>`、別の `shared class` など）でなければならない。コンパイラが検査する。

```cpp
shared class Stats {
    const string name;                                  // 作った後で書き換えないフィールド
    Mutex<Map<string, int>> counts = Mutex<Map<string, int>>([]);
    Atomic<i64> total = Atomic<i64>(0);

    public void add(string key) {
        counts.update((Map<string, int> m) {            // 値を受け取り、新しい値を返す
            Map<string, int> next = m;
            next[key] = (m.get(key) ?? 0) + 1;
            return next;
        });
        i64 before = total.fetch_add(1);
    }
};
```

### 14.2 スレッドの起動（構造化並行性）

- スレッドは `std.thread.scope` の中で起動する。スコープを抜けるときに、中で起動したスレッドがすべて終わるのを待つ。「起動したまま忘れられたスレッド」が残らない。

```cpp
import std.thread;

List<int> first = load_first();
List<int> second = load_second();
int total = thread.scope((thread.Scope s) {      // 引数の型は省略できる（`(s) { ... }`）
    auto h1 = s.spawn(() => sum(first));
    auto h2 = s.spawn(() => sum(second));
    return h1.join() + h2.join();
});
```

- `spawn` に渡すラムダは `escaping` 扱いで、§14.1 で「渡せる」型だけをキャプチャできる。
- スレッドどうしの受け渡しには `Channel<T>` を使える。

### 14.3 並列コレクション操作

- コレクションに並列版のメソッドを用意する: `par_map`, `par_filter`, `par_for_each`, `par_reduce` など。内部でスレッドプールを使う。

```cpp
auto results = images.par_map((Image img) => img.resize(256, 256));
```

### 14.4 スコープ付き async と await

`async s { ... }` はスコープ s に処理を登録し、`await h` はハンドル h から結果を取り出す。スコープ名とハンドル名は識別子で指定する。`await h + 2` は `(await h) + 2` と同じ意味になる。

- `async s { ... }` と `s.async(() => ...)` は OS スレッドでコルーチンを開始する。別のタスクのハンドルを値でキャプチャできる。ブロック内の `await h` と `h.await()` は結果が未完成ならコルーチンを中断する。開始時のスレッドは待機せずに終了し、結果を公開したスレッド上で処理が再開する。完了済みならその場で結果を受け取る。
- 通常の関数、入れ子の通常ラムダ、defer 内での await と、すべての `h.join()` は呼び出し元で完了を待つ。`h.ready()` は待たずに確認する。await、join、then のいずれかで一度だけ結果を受け取れる。スコープを抜ける際には中断中のタスクも含めて完了を待つ。
- `h.then(f)` は h の結果を一度だけ消費し、f の結果を受け取れる新しいハンドルを返す。h が未完了なら、待機用スレッドを作らず、完了したスレッド上で f を実行する。既に完了していれば登録したスレッドでその場で実行する。f は spawn と同じキャプチャ制限を受ける。h が void のときは引数なしの f を渡す。

```kirx
thread.scope((s) {
    auto task = async s { return 21; };
    auto result = async s { return await task * 2; };
    println(await result); // 42
});
```

### 14.5 今の実装の規則（仮決め）

- 別のスレッドに渡せる型（§14.1）: 数値型・`bool`・`char`・`string`、要素が渡せるコレクション・`T?`・`Result`・タプル、フィールド（ケースの値）がすべて渡せる struct・enum・unique struct、`shared class`、`Mutex<T>` / `Atomic<T>` / `Channel<T>`。渡せないもの: 普通の class・interface・関数型・型引数・生ポインタ・C++ の型・`thread.Scope` / `thread.Handle<T>`。渡せない値を渡すと E0362。
- `shared class` のフィールドは、`const` で別のスレッドに渡せる型か、`Mutex<T>`・`Atomic<T>`・`Channel<T>`・shared class（とその `T?`）でなければならない（E0363）。shared class どうしでだけ継承できる（普通の class との間は E0363）。interface は実装できる。shared class は `weak` で指せない（E0340）。static フィールドは検査しない。
- `const` のフィールドは、その class / struct のコンストラクタの中（ラムダの外）でだけ代入できる（ほかは E0309）。デフォルト値・暗黙のコンストラクタ・struct のリテラルでも値を入れられる。shared class 以外にも書ける。
- `Mutex<T>` / `Atomic<T>` / `Channel<T>` は中身を共有するハンドル（コピーすると同じものを指す。参照型に近い）。`const` の変数や引数でもメソッドを呼べる。作り方は `Mutex<int>(0)` / `Atomic<i64>(0)` / `Channel<string>()`。型引数は、置かれた場所の型か引数の型から決まれば省略できる（`Mutex<int> m = Mutex(0);`。Channel は引数がないので、置かれた場所の型からだけ）。
  - `Mutex<T>`: `get()`（値のコピー）、`set(v)`、`update(f)`（f は `fn(T) -> T`。ロックしたまま値を渡し、返した値に置き換える。f の中から同じ Mutex を使うと止まる）。T は別のスレッドに渡せる型。
  - `Atomic<T>`（T は整数型か `bool`）: `load()`、`store(v)`、`exchange(v)`（前の値）、`compare_exchange(expected, desired)`（bool）、整数なら `fetch_add(n)` / `fetch_sub(n)`（前の値。オーバーフローはラップアラウンド）。
  - `Channel<T>`（上限なし）: `send(v)`（閉じた後は panic）、`receive()`（`T?`。値が届くまで待つ。閉じていて空なら null）、`close()`。
- `thread.scope(f)` の f は `fn(thread.Scope) -> R` で、結果は R。`s.spawn(f)` の f は `fn() -> T` で、結果は `thread.Handle<T>`（使わなくてもよい）。`h.join()` は終わるのを待って T を返す（2 回目は panic）。スコープを抜けるときに、join していないスレッドも終わるのを待つ。スレッドの中で panic すると、プログラム全体が止まる。
- spawn と par_* に渡す関数は、ラムダかトップレベルの関数の名前を直接書く（関数型の値は、何をキャプチャしているかわからないので E0362）。ラムダは `[ref x]` でキャプチャできず、キャプチャした値（使った `this` も）は別のスレッドに渡せる型でなければならない。spawn の結果の型と par_map の結果の要素の型も同じ。
- 並列版のメソッド: `xs.par_map(f)` / `par_filter(f)`（結果の順は xs と同じ）、`par_for_each(f)`（呼ぶ順は決まらない）、`par_reduce(init, f)`（f は `fn(T, T) -> T`。塊ごとに畳み込んでから結果をまとめるので、f は結合的で init は単位元であること）。リストの要素は別のスレッドに渡せる型。スレッドプールの大きさは CPU のスレッドの数で、呼んだスレッドも仕事をする（入れ子で呼んでも止まらない）。
- static フィールドの書き換えはまだ検査しない（別のスレッドから書き換えるとデータ競合になりうる）。

---

## 15. 生成される C++ の対応（実装メモ）

| kirx | 生成される C++ |
|---|---|
| `struct` | C++ の `struct`（コピー / ムーブはデフォルトのもの） |
| `class` | 参照カウント（非アトミック）を内蔵したオブジェクト + `kirx::Rc<T>` ハンドル |
| `shared class` | 参照カウント（アトミック）を内蔵したオブジェクト + `kirx::Arc<T>` ハンドル |
| `unique struct` | コピーコンストラクタを `delete` した C++ の `struct`。所有権の移動は生成コード側で `std::move` を挿入。デストラクタを持つものは「生きている」印（`rt::Live`）を持ち、移した元では本体を実行しない（ムーブ代入は古い値を壊してから移す）。集成体でなくなるので、リテラルは作ってからフィールドに値を入れるラムダになる |
| `Result<T, E>` | `std::expected<T, E>`（C++23） |
| `weak T?` | `kirx::Weak<T>` |
| `string` / `List<T>` | ランタイムライブラリの COW 型 |
| `T?`（値型） | `std::optional<T>` 相当 |
| `enum`（値を持つもの） | タグ付き共用体（`std::variant` 相当） |
| モジュール | 1モジュールにつき `.hpp` と `.cpp` を内部で生成 |

---

## 16. 決定事項・未決事項一覧

| # | 項目 | 状態 | 内容 | 該当節 |
|---|---|---|---|---|
| 1 | 生成先の C++ バージョン | 決定 | C++23 | §2 |
| 2 | 変更可能性のデフォルト | 決定 | デフォルトは変更可能、`const` を明示 | §4.5 |
| 3 | 暗黙の拡大変換 | 決定 | 許さない（すべて明示的に変換） | §4.1 |
| 4 | `unique struct` | 決定 | 導入する | §5.6 |
| 5 | 自身を書き換えるメソッドの表し方 | 決定 | C++ 流。書き換えないメソッドに `const` | §6.3 |
| 6 | ラムダのキャプチャの書き換え | 決定 | 自動キャプチャは読み取り専用、書き換えは `[ref x]` を明示 | §7.3.1 |
| 7 | エラー処理 | 決定 | Result 型 + `?`。例外は禁止 | §13 |
| 8 | 参照カウントのアトミック化 | 決定 | `class` は非アトミック、`shared class` と COW 値型はアトミック | §14.1 |
| 9 | 並行処理モデル | 決定 | スレッド + 構造化並行性 + 並列コレクション操作。スレッドベースの非同期処理 | §14 |
| 10 | C++ パッケージ管理 | 決定 | vcpkg | §11.2 |
| 11 | C++ 例外の境界での扱い | 決定 | 境界で捕まえて `panic` | §9.2 |
| 12 | unsafe と生ポインタ | 決定 | `unsafe` ブロック / 関数、`*T` / `*const T` | §5.8 |
| 13 | 循環 import | 決定 | 許可しない（E0014） | §10 |
| 14 | C++ のヘッダをインクルードするモジュールの例外 | 仮決め | そのモジュールの C++ は例外を有効にしてコンパイルする（C++ のヘッダが `throw` を含むことがあるため。kirx のコードは例外を使わない） | §9.3 |
| 15 | `Mutex<T>` の値の書き換え方 | 仮決め | `update(f)`（f は値を受け取って新しい値を返す。ラムダに ref の引数がないため） | §14.5 |
| 16 | `par_reduce` の決まり | 仮決め | f は `fn(T, T) -> T`（結合的）、init は単位元 | §14.5 |
| 17 | C の enum の扱い | 仮決め | kirx では整数（`u32` / `i32`）。境界で enum の型に変換する | §9.4 |
| 18 | `module` の予約 | 仮決め | 予約語から外す（C のフィールド名 `module` などに使えるように） | §3 |
| 19 | 同梱のライブラリの GLFW | 仮決め | vcpkg ではなくシステムのもの（pkg-config）。vcpkg の glfw3 は X11 一式のビルドが重く、壊れやすいため | §11.4 |
| 20 | 生の層の範囲 | 決定 | GLFW 3.3 と Vulkan 1.0〜1.3 のコアおよび選択した拡張。対象を広げるときは lib/gfx/bindgen/ の一覧を更新して生成し直す | §11.4 |
