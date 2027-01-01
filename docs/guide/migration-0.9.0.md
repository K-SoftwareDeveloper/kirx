# KIRX v0.9.0 移行ガイド

[English](migration-0.9.0.en.md) ・ [関数の書き方](modern-functions.md)

このガイドは v0.9.0 リリース候補の新構文を説明する。既存のコードは関数やモジュール単位で段階的に移行できる。

## 変更点の早見表

| 用途 | 従来の書き方 | 新しい書き方 |
|---|---|---|
| 関数 | `int add(int a, int b)` | `fn add(a: int, b: int) -> int` |
| 戻り値なし | `void main()` | `fn main()` |
| 公開 | `public` | `pub` |
| モジュール読み込み | `import geometry.vec;` | `import geometry::vec;` |
| モジュール関数 | `vec.dot(a, b)` | `vec::dot(a, b)` |
| 列挙値 | `State.Ready` | `State::Ready` |
| インスタンスのフィールド | `this.hp` | `.hp` |
| 読み取り専用メソッド | `int health() const` | `const fn health() -> int` |
| 条件分岐 | `if (ready) { ... }` | `if ready { ... }` |
| 範囲ループ | `for (auto i in 0..5) { ... }` | `for auto i in 0..5 { ... }` |
| 型付きラムダ | `(int x) => x * 2` | `(x: int) => x * 2` |

## 維持される書き方

変数宣言、参照、定数、文末のセミコロンは従来どおり利用する。

```kirx
fn increase(ref int value, amount: int = 1) {
    value += amount;
}

fn read_value(const ref int value) -> int => value;

fn main() {
    int score = 10;
    const int bonus = 5;
    increase(ref score, amount: bonus);
    auto current = read_value(score);
    println(current);
}
```

この例の出力は `15` になる。

## 関数を移行する

従来の宣言と `fn` 宣言を同じファイルに書ける。

```kirx
int old_add(int a, int b) => a + b;

fn add(a: int, b: int) -> int => old_add(a, b);

fn main() {
    println(add(10, 20));
}
```

`fn` の戻り値の型を省略すると `void` になる。短い式形式の関数には末尾の `;` が必要になる。

## 型とメソッドを分ける

`class` にデータを宣言し、`impl` にメソッドをまとめられる。名前付きの `impl` では、同じインスタンスの操作を機能ごとに分類できる。

```kirx
class Player {
    string name;
    int hp = 100;
};

impl Player {
    pub init(.name);

    pub const fn health() -> int => .hp;

    pub const fn alive() -> bool => .hp > 0;
};

impl Player.combat {
    pub fn damage(amount: int) {
        .hp -= amount;
    }
};

fn main() {
    Player player = Player("Kado");
    player.combat.damage(30);
    println(player.health());
    println(player.alive());
}
```

先頭の `.` は現在のインスタンスを表す。グループ名には、同じ型のフィールドと衝突しない名前を選ぶ。

## 初期化と破棄

`init` のフィールド引数は、対応するフィールドの型を使用する。デフォルト引数と名前付き引数を組み合わせられる。

```kirx
class Enemy {
    string name;
    int hp = 10;
    int level = 1;
};

impl Enemy {
    pub init(.name, .hp = 50);

    pub const fn describe() -> string => "{.name} {.hp} {.level}";

    drop {
        println("drop {.name}");
    }
};

fn main() {
    Enemy enemy = Enemy("Slime");
    Enemy boss = Enemy("Dragon", hp: 1000);
    println(enemy.describe());
    println(boss.describe());
}
```

`drop` に破棄時の処理を書く。所有権と参照カウントの規則は引き続き適用される。

### ジェネリック構造体

```kirx
struct Box<T> {
    private T value;
};

impl Box<T> {
    pub init(.value);

    pub const fn get() -> T => .value;
};

fn main() {
    Box<int> number = Box<int>(42);
    auto word = Box("kirx");
    println(number.get());
    println(word.get());
}
```

初期化ブロックでは、必須フィールドをすべての分岐で初期化する。初期化が完了する前に未設定のフィールドを読んだり、インスタンスメソッドを呼び出したりすると診断される。

## インターフェース

```kirx
interface Readable {
    const fn read() -> int;
};

class Counter {
    int value = 12;
};

impl Counter as Readable {
    const fn read() -> int => .value;
};

fn get_value(obj: Readable) -> int => obj.read();

fn main() {
    Counter counter = Counter();
    println(get_value(counter));
}
```

## モジュールと構成ファイル

モジュール名、型の静的メンバー、列挙値には `::` を使用できる。インスタンスの操作には `.` を使用する。

```kirx
import geometry::vec as geo;
import util::text { show, Counter };

fn main() {
    geo::Vec2 a = geo::Vec2{1, 2};
    geo::Vec2 b = geo::Vec2{3, 4};
    println(show(a + b));
    println(geo::dot(a, b));
}
```

この例は [モジュールのテストプロジェクト](../../tests/projects/modules/) にある型と関数を使用する。

同じモジュールの実装を分割したい場合は、親ファイルに `part` を書く。

```kirx
part "player/combat.kirx";
```

構成ファイル専用の選択インポートには、そのファイル内で有効な名前の範囲がある。モジュールを独立させる場合は `import` を使う。

`player::damage()` のように値を `::` で修飾するとエラーになる。既存コードの `.` を一括置換すると、インスタンスのメンバーアクセスも変わってしまうため、修飾対象を確認して移行する。

## 制御構文

```kirx
fn main() {
    int total = 0;
    for auto i in 0..5 {
        total += i;
    }

    while total > 7 {
        total -= 1;
    }

    if total == 7 {
        println("ok");
    }

    int? value = 42;
    if int n = value {
        println(n);
    }
}
```

| 構文 | 括弧を省略する条件 |
|---|---|
| `if` | 本体をブロックで囲む |
| `while` | 本体をブロックで囲む |
| 範囲 `for` | 本体をブロックで囲む |
| C形式の `for` | 括弧が必要 |
| `match` | 対象式を直接書ける |

従来の `if (ready) run();` のような単文形式では括弧を維持する。

## 移行後の確認

プロジェクトのルートから次のコマンドを実行する。

```sh
kirx --version
kirx build
kirx test
kirx run
```

エディタでは言語サーバーが参照する `kirx` のバージョンを確認する。VS Code は必要に応じて `kirx.path` を設定し、言語サーバーを再起動する。

## 実行可能なサンプル

| 内容 | ファイル |
|---|---|
| 関数と参照 | [modern_functions.kirx](../../tests/cases/modern_functions.kirx) |
| 制御構文 | [modern_control.kirx](../../tests/cases/modern_control.kirx) |
| メソッドの分離 | [modern_impl.kirx](../../tests/cases/modern_impl.kirx) |
| 名前付き実装 | [modern_groups.kirx](../../tests/cases/modern_groups.kirx) |
| 初期化と破棄 | [modern_init_drop.kirx](../../tests/cases/modern_init_drop.kirx) |
| ジェネリック構造体 | [modern_generic_struct_init.kirx](../../tests/cases/modern_generic_struct_init.kirx) |
| インターフェース | [modern_interface.kirx](../../tests/cases/modern_interface.kirx) |
| モジュール分割 | [modules](../../tests/projects/modules/) |
