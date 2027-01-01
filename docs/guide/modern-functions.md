# 関数の書き方

v0.9.0 のリリース候補では、関数とメソッドを `fn` から書き始められる。
従来の型を先に書く関数宣言も引き続き利用できる。

新構文全体については [v0.9.0 移行ガイド](migration-0.9.0.md) を参照。

## 基本形

```kirx
fn add(a: int, b: int) -> int {
    return a + b;
}

fn main() {
    int x = 10;
    auto result = add(x, 20);
    println(result);
}
```

関数名の後ろに引数を並べ、`->` の後ろに戻り値の型を書く。
戻り値の型を省略すると `void` になる。値を返す場合は型を明示する。

## 短い関数

```kirx
fn square(x: int) -> int => x * x;
fn show(x: int) => println(x);
```

`=>` の後ろには式を1つ書き、末尾に `;` を付ける。
戻り値のある関数では式の結果を返す。`void` の関数では式を実行する。

## 変数と参照

変数や定数は従来どおり型を先に書く。参照引数の宣言と呼び出し方も変わらない。

```kirx
fn increase(ref int value, amount: int = 1) {
    value += amount;
}

fn read(const ref int value) -> int => value;

fn main() {
    int score = 10;
    const int bonus = 5;
    increase(ref score, bonus);
    auto current = read(score);
    println(current);
}
```

| 用途 | 書き方 |
|---|---|
| 明示した型の変数 | `int x = 10;` |
| 型推論 | `auto x = 10;` |
| 定数 | `const int x = 10;` |
| 値引数 | `x: int` |
| 書き換え可能な参照 | `ref int x` |
| 読み取り専用参照 | `const ref int x` |
| 参照を渡す呼び出し | `increase(ref x);` |

## デフォルト引数と名前付き引数

```kirx
fn total(price: int, count: int = 1) -> int {
    return price * count;
}

fn main() {
    println(total(100));
    println(total(100, count: 3));
}
```

複数行に分けた `fn` の引数リストでは最後のカンマも使える。

```kirx
fn sum(
    a: int,
    b: int,
) -> int {
    return a + b;
}
```

## ジェネリクスと関数型

```kirx
fn identity<T>(value: T) -> T => value;

fn apply(f: fn(int) -> int, x: int) -> int => f(x);

fn square(x: int) -> int => x * x;

fn main() {
    fn(int) -> int transform = square;
    println(apply(transform, 4));
    println(identity<int>(42));
}
```

`fn` の後ろに関数名があるときは関数宣言、直後に `(` があるときは従来の関数型として読み取る。

## メソッド

クラスや構造体のメソッドにも `fn` を使える。`impl` を使うと型の宣言からメソッドを分けられる。

```kirx
class Player {
    int hp = 100;
};

impl Player {
    pub fn damage(amount: int) {
        .hp -= amount;
    }

    pub const fn health() -> int => .hp;

    pub static fn initial_health() -> int => 100;
};

fn main() {
    Player player = Player();
    player.damage(30);
    println(player.health());
    println(Player::initial_health());
}
```

`const fn` は読み取り専用メソッド、`static fn` は静的メソッドを表す。
インスタンスのフィールドやメソッドには先頭の `.` でアクセスできる。

## セミコロン

変数宣言、代入、関数呼び出し、`return`、`=>` による関数本体には末尾の `;` が必要になる。
ブロック形式の関数本体を閉じる `}` の後ろには付けない。
`impl` ブロックは `};` で閉じる。

## 既存コードとの互換性

```kirx
int old_add(int a, int b) => a + b;

fn new_add(a: int, b: int) -> int => old_add(a, b);
```

どちらも同じ関数として意味解析とコード生成を行う。`fn` の引数には従来の `型 名前` も使える。
既存コードは関数単位で移行できる。
