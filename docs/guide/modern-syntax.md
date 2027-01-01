# KIRX 次期言語構文設計

**状態：設計案。コンパイラへの実装前。**

この文書は次期 KIRX の推奨構文と意味規則を定める。公開済みの言語仕様は [言語仕様](../spec.md)、現行の機能一覧は [言語リファレンス](../reference.md) を参照する。開発版で導入されたトップレベルの `fn` は [関数の書き方](modern-functions.md) に記載している。

この文書のコード例には未実装の構文が含まれる。リリース番号や既存構文の廃止時期は定めない。

## 1. 設計原則

- 変数・フィールドは型を先に書く。`auto`、`const`、`ref`、`const ref` を維持する。
- 単純な文は必ず `;` で終える。改行による自動挿入は行わない。
- 関数は `fn`、データは `class` または `struct`、振る舞いは `impl` に書く。
- モジュールと型の名前を `::` で修飾し、値のメンバを `.` で選ぶ。
- メソッドの機能分類はコンパイル時に解決する。分類のためのフィールドや実行時オブジェクトを追加しない。
- 値型、参照型、所有権、実行順序、既存の安全性検査を維持する。
- C++23 と LLVM の各バックエンドで共通の意味解析結果を利用する。バックエンドごとの対応範囲は別に管理する。

## 2. コードの全体像

`src/game/player.kirx`

```kirx
import std::math;

pub class Player {
    string name;
    int hp = 100;
    int stamina = 100;
};

impl Player {
    pub init(.name);

    pub const fn alive() -> bool => .hp > 0;
    pub const fn health() -> int => .hp;

    drop {
        println("Goodbye, {.name}!");
    }
};

impl Player.combat {
    pub fn damage(amount: int) {
        if amount > 0 {
            .hp = math::max(0, .hp - amount);
        }
    }

    pub fn heal(amount: int) {
        if amount > 0 {
            .hp += math::min(amount, 100 - .hp);
        }
    }
};

impl Player.motion {
    pub fn dash() -> bool {
        if .stamina < 20 {
            return false;
        }
        .stamina -= 20;
        return true;
    }
};
```

`src/main.kirx`

```kirx
import game::player { Player };

fn main() {
    Player hero = Player("Kado");
    hero.combat.damage(30);
    hero.combat.heal(10);

    if hero.alive() && hero.motion.dash() {
        println("HP = {hero.health()}");
    }
}
```

この例の期待出力は `HP = 80`、続いて `Goodbye, Kado!` となる。

## 3. 字句と文末

ソースは UTF-8 の `.kirx` ファイルとする。識別子、数値リテラル、文字、通常文字列、raw 文字列、複数行文字列、コメントの規則を維持する。

| 記号 | 意味 |
|---|---|
| `::` | モジュールパス、型、静的メンバ、enum ケースの修飾 |
| `.` | 値のメンバ選択、現在のインスタンス、実装グループ |
| `..` | 終端を含まない範囲 |
| `:` | 値引数の型、名前付き引数、フィールド初期化、継承、型制約 |
| `->` | 戻り値の型 |
| `=>` | 式形式の本体、ラムダ、match の腕 |
| `?` | null 許容型、失敗の伝播 |
| `?.` | null を考慮したメンバ選択 |
| `??` | null の場合の代替値 |

`::`、`..`、`?.`、`??`、`->`、`=>` は最長一致で字句解析する。`::` は既存の `ColonColon` トークンを利用する。空白を挟んだ `: :` は `::` とみなさない。

`pub`、`impl`、`as`、`part`、`init`、`drop` は新しい構文を導入する位置で認識する文脈依存キーワードとする。既存の `Glfw.init()` や `fn init()` のような名前を破壊しない。`init(...)` と `drop { ... }` は `impl` 内の専用宣言として区別する。

| 構文 | 末尾の `;` |
|---|---|
| 変数、代入、呼び出し、return、break、continue | 必須 |
| import、part、フィールド、関数の宣言だけを書く場合 | 必須 |
| `fn f() => expr;`、`init(.x);` | 必須 |
| class、struct、interface、enum、impl | 閉じ括弧の後に必須 |
| ブロック形式の fn、init、drop | 不要 |
| if、while、for、文としての match、unsafe | 不要 |
| 式として使う match やラムダ | 外側の文に従う |

従来の型宣言で末尾の `;` を省略しているコードは互換構文で受理する。新構文の推奨表記では付ける。

## 4. モジュールと名前解決

### 4.1 読み込み

```kirx
import std::math;
import geometry::vec;
import util::text { show, Counter };
import gfx::vulkan as vk;
```

| 宣言 | 導入する名前 | 使用例 |
|---|---|---|
| `import std::math;` | `math` | `math::sqrt(9.0)` |
| `import geometry::vec;` | `vec` | `vec::Vec2{1, 2}` |
| `import geometry::vec as geo;` | `geo` | `geo::dot(a, b)` |
| `import geometry::vec { Vec2, dot };` | `Vec2` と `dot` | `dot(a, b)` |
| `import report;` | `report` | `report::print_all(inv)` |

モジュールパスの最後の要素を既定の名前として導入する。別名を指定した場合は別名だけを導入する。選択読み込みは列挙した名前だけを導入する。モジュール読み込みと選択読み込みは同じファイルで共存できる。

- `src/geometry/vec.kirx` は `geometry::vec` として読み込む。ディレクトリ、ファイル、パッケージ設定の名前は変更しない。
- 既存の標準ライブラリ、同梱ライブラリ、依存パッケージの検索順序を維持する。
- `import` はファイルの先頭に置く。自動読み込みと暗黙の再公開は行わない。
- `import geometry::vec;` の後は `vec::Vec2` と書く。未導入の `geometry` を暗黙の名前空間として生成しない。
- モジュール名、別名、選択した名前が衝突する場合はエラーとし、別名または限定名を提案する。既存のモジュール名をローカル変数で隠すことも禁止する。
- 公開された宣言だけを外部から参照できる。存在しないモジュール、非公開宣言、循環 import は従来どおり診断する。
- `import cpp "<cmath>";` や `extern cpp "std"` の文字列は変更しない。

### 4.2 `::` と `.`

```kirx
import geometry::vec;
import util::text;

fn main() {
    vec::Vec2 a = vec::Vec2{1, 2};
    vec::Vec2 b = a + vec::Vec2{x: 3, y: 4};
    println(vec::dot(a, b));
    println(text::dot(5));

    vec::Dir direction = vec::Dir::Down;
    println(direction == vec::Dir::Up);

    text::Counter counter = text::Counter();
    counter.bump();
    println(counter.value());
}
```

| 左辺 | 記法 | 解決対象 |
|---|---|---|
| モジュール名 | `vec::Vec2` | 公開型 |
| モジュール名 | `vec::dot(a, b)` | 公開関数 |
| 型 | `Player::create()` | 静的メソッド |
| 型 | `Box<int>::count` | 静的フィールド |
| enum 型 | `State::Running` | enum ケース |
| 値 | `hero.name` | フィールド |
| 値 | `hero.alive()` | インスタンスメソッド |
| 値 | `hero.combat.attack()` | 名前付き impl のメソッド |
| タプル | `pair.0` | タプル要素 |

`::` は型位置、式位置、型引数、基底型、interface、制約、構造体リテラル、enum パターン、文字列補間で同じ規則を使う。修飾名は左から名前を解決して、呼び出しやフィールド選択より先に確定する。

```kirx
List<vec::Vec2> points = [];
auto pool = memory_pool::Pool<vec::Vec2>(128);
auto gpu = vk::Gpu::create_headless().expect("GPU");
println("{math::sqrt(9.0):.2}");
```

上の例では `memory_pool`、`vk`、`math` は対応するモジュールを読み込んでいるものとする。補間内では `::` を先に認識し、単独の `:` だけが書式指定の開始候補になる。

式が値に確定した後に `::` を使うことはできない。`hero::alive()` は `hero.alive()` を提案する。新構文での `math.sqrt(x)` は `math::sqrt(x)` を提案する。識別子の大文字・小文字で解釈を決めない。

## 5. 変数、型、参照

```kirx
int score = 100;
auto speed = 4.5;
const int max_hp = 100;
string name = "Kado";
int result;

int[3] values = [1, 2, 3];
List<int> scores = [10, 20, 30];
Map<string, int> items = ["potion": 3];
Set<int> ids = [1, 2, 3];
(int, string) entry = (1, "Sword");
Player? target = null;
```

整数型、浮動小数点型、文字列、配列、タプル、コレクション、`Slice<T>`、`Span<T>`、`T?`、`Result<T, E>` と関数型を維持する。暗黙の数値変換は追加しない。`f32(value)` などの明示的な変換を使う。

```kirx
fn increase(ref int value, amount: int = 1) {
    value += amount;
}

fn read(const ref int value) -> int => value;

fn main() {
    int score = 10;
    increase(ref score, amount: 5);
    println(read(score));
}
```

| 宣言 | 意味 | 呼び出し |
|---|---|---|
| `x: T` | 値引数。unique 型は所有権を受け取る | `f(value)` |
| `ref T x` | 書き換え可能な参照 | `f(ref value)` |
| `const ref T x` | 読み取り専用の借用 | `f(value)` |

値型の `const` と参照型の `const` の意味、初期化前の読み出し検査、値の移動後の使用禁止を維持する。

## 6. 関数

```kirx
pub fn add(a: int, b: int) -> int {
    return a + b;
}

fn square(x: int) -> int => x * x;
fn log(value: string) => println(value);
fn identity<T>(value: T) -> T => value;

fn total(price: int, count: int = 1) -> int {
    return price * count;
}

fn update(ref int[2] values) noalloc {
    values[0]++;
}
```

- `->` を省略した戻り値は `void` とする。値を返す関数は戻り値型を明示する。
- ブロック形式では `return` を使う。末尾の式を暗黙に返さない。
- 式形式は `=> 式;` とする。戻り値が `void` の場合は式を実行する。
- オーバーロード、デフォルト引数、名前付き引数、末尾カンマを利用できる。
- 実引数はソース上の順序で一度ずつ評価する。名前付き引数による並べ替えは評価後に行う。
- `noalloc` は戻り値型の後、戻り値型がなければ引数リストの後に置く。呼び出し経路を含む既存の検査を維持する。
- エントリポイントは `fn main()` または `fn main() -> int` を基本形とする。既存の入口の制約を維持する。

## 7. class、struct と実装

### 7.1 データ宣言

```kirx
pub class Player {
    string name;
    int hp = 100;
    static int count = 0;
};

pub struct Vec2 {
    f32 x = 0.0;
    f32 y = 0.0;
};
```

| 種類 | 意味 | フィールドの既定公開範囲 | drop |
|---|---|---|---|
| `class` | 参照カウントによる共有 | private | 可 |
| `shared class` | スレッド間で共有可能な参照型 | private | 既存の制約に従う |
| `struct` | コピー可能な値型 | public | 不可 |
| `unique struct` | 移動可能な所有型 | public | 可 |

トップレベルは既定でモジュール内だけに公開する。`pub` は従来の `public` と同じ意味にする。`private`、`protected` は維持し、`protected` はクラスとその派生クラスに限定する。公開型の非公開メンバが外部から読めるようになることはない。

### 7.2 通常の impl

```kirx
impl Player {
    pub init(.name) {
        Player::count++;
    }

    drop {
        Player::count--;
    }

    pub const fn alive() -> bool => .hp > 0;

    pub fn rename(name: string) {
        .name = name;
    }

    pub static fn population() -> int => Player::count;
};
```

`impl` 内の通常メソッドは型の種類を問わず既定で非公開にする。公開 API は `pub` で明示する。既存の型本体に書かれたメソッドの既定公開範囲は維持する。

`impl` は対象型を宣言したモジュールに所属する。第三者のパッケージの型に自由にメソッドを追加することはできない。同じ型の実装は複数のブロックに分割できる。宣言順に依存せず、すべての署名を集めてから本体を解析する。

### 7.3 現在のインスタンス

```kirx
impl Player {
    pub fn set_hp(hp: int) {
        .hp = hp;
    }

    pub const fn describe() -> string {
        return "{.name} HP={.hp}";
    }
};
```

先頭の `.name` は `this.name` と同じ対象を指す。`.alive()` と `.combat.damage(10)` も利用できる。インスタンスそのものを値として渡す場合は `this` を利用する。

- `.` の直後は識別子とする。裸の `.` を値として扱わない。
- トップレベル関数と静的メソッドでは先頭の `.` を禁止する。
- `const fn` ではフィールドの書き換えと非 const メソッドの呼び出しを禁止する。
- ラムダ内では外側のインスタンスを参照する。class は共有、struct は読み取り専用の値キャプチャという既存規則に従う。unique 型の移動・キャプチャ制約も維持する。
- ローカル変数と引数は裸の名前で参照する。互換構文の暗黙フィールド参照は維持するが、新しいコードでは `.field` を推奨する。

### 7.4 名前付き impl

```kirx
impl Player.combat {
    pub fn damage(amount: int) {
        .hp -= amount;
    }

    pub fn reset() {
        .hp = 100;
    }
};

impl Player.motion {
    pub fn reset() {
        .stamina = 100;
    }
};
```

ここでは `Player` に `hp` と `stamina` が宣言されているものとする。

```kirx
hero.combat.damage(20);
hero.combat.reset();
hero.motion.reset();
```

名前付きの `impl` は同じインスタンスに属するメソッドを分類する。受け手は常に元の型の値である。

| 規則 | 内容 |
|---|---|
| グループ名 | 型ごとに管理し、階層は1段とする |
| 署名 | 所有型、グループ名、メソッド名、引数型・参照種別で識別する |
| 同名メソッド | 別グループでは許可。同じグループの重複署名は禁止 |
| 名前の衝突 | グループと同名のフィールド・通常メソッド・静的メンバは継承分も含めて禁止 |
| 公開範囲 | 個々のメソッドで指定する。公開メソッドがなければ外部補完にグループを出さない |
| データ | グループにフィールド、init、drop を定義できない |
| 値としての使用 | `auto group = hero.combat;` は禁止 |
| 静的・仮想メソッド | 初期仕様では通常の impl に限定する |
| 継承 | 基底型の公開・protected グループを継承する。派生型で継承したグループを再定義しない |

`make_player().combat.damage(10)` は `make_player()` を一度だけ評価する。値型の場合も元の受け手を直接渡し、グループのためのコピーを作らない。変更可能性、寿命、所有権の判定は通常メソッドと同一にする。

グループ名を省略した暗黙の探索は行わない。`hero.damage(10)` は通常の `damage` がない限りエラーになる。

### 7.5 初期化と破棄

```kirx
class Enemy {
    string name;
    int hp;
    int level = 1;
};

impl Enemy {
    pub init(.name, .hp = 50);

    pub init(id: int) {
        .name = "Enemy {id}";
        .hp = 100;
    }

    drop {
        println("Destroyed {.name}");
    }
};
```

```kirx
Enemy a = Enemy("Slime");
Enemy b = Enemy("Dragon", hp: 1000);
Enemy c = Enemy(42);
```

`init(.name, .hp = 50);` は対応する非 static フィールドから型を取得し、同名の値引数を生成して直接初期化する。省略引数の既定値は呼び出し時に使う。フィールド側の既定値があっても `.hp` だけを指定した場合は必須引数とする。

1. 呼び出し引数を記述順に評価する。
2. 派生型では必要な `super(...)` を実行する。
3. 直接初期化するフィールドと、それ以外のフィールドの既定値を宣言順に初期化する。直接初期化したフィールドの既定値は評価しない。
4. `init` 本体の残りを実行する。未初期化フィールドは読み出せず、正常終了までに必須フィールドをすべて初期化する。

存在しないフィールド、重複指定、static フィールド、基底クラスのフィールドを省略引数に指定した場合はエラーにする。`unique` なフィールドは所有権を一度だけ移す。

明示的な `init` がある場合は暗黙のコンストラクタを生成しない。`init` の戻り値型は指定できない。失敗する生成処理は `static fn create(...) -> Result<T, E>` に書く。

`drop` は引数と戻り値を持たず、型ごとに1つだけ定義できる。明示的な呼び出しは禁止する。class は最後の強い参照が失われたとき、unique struct は所有している値の寿命が終わったときに実行する。移動元では実行しない。派生型から基底型の順に各型の `drop` とフィールドの逆順破棄を行う。

### 7.6 struct と演算子

```kirx
struct Vec2 {
    f32 x;
    f32 y;
};

impl Vec2 {
    pub init(.x, .y);

    pub const fn length_squared() -> f32 {
        return .x * .x + .y * .y;
    }

    pub fn scale(k: f32) {
        .x *= k;
        .y *= k;
    }

    pub const fn operator+(other: Vec2) -> Vec2 {
        return Vec2(.x + other.x, .y + other.y);
    }
};
```

`Vec2(3.0, 4.0)` は `init` を呼ぶ。`Vec2{x: 3.0, y: 4.0}` はフィールドを直接初期化する既存の構造体リテラルである。明示的な `init` を持つ新規 struct では外部からの直接初期化を禁止し、初期化時の検査を迂回できないようにする。型自身の実装内ではリテラルを利用できる。

演算子は既存のオーバーロード可能な集合と引数・戻り値の制約を維持する。新しい演算子や優先順位を追加しない。

## 8. 継承と interface

```kirx
pub class Entity {
    protected string name;
};

impl Entity {
    pub init(.name);
    pub virtual const fn label() -> string => .name;
};

pub class Player : Entity {
    int hp = 100;
};

impl Player {
    pub init(name: string) {
        super(name);
    }

    pub override const fn label() -> string => "Player {.name}";
};

pub interface Drawable {
    const fn draw();
};

impl Player as Drawable {
    const fn draw() {
        println(.label());
    }
};
```

- class の基底クラスは1つとする。`super(...)` が必要な場合は `init` の先頭に置く。
- 通常は非仮想とする。動的ディスパッチは `virtual` と `override` で明示する。
- `impl T as I` は T が I を実装する宣言と、I のメソッドの実装をまとめる。
- interface の要求メソッドと対応する実装は公開扱いにする。`pub` は省略できる。`private` への変更はできない。
- interface の実装は通常メソッドとしても参照できる。`hero.draw()` と interface 経由の呼び出しで同じ実装を利用する。
- 既存の公開メソッドや継承したメソッドで要求を満たせる場合は `impl Player as Drawable {};` と書ける。
- 複数の interface を実装できる。同一の要求署名は1つの公開実装で満たせる。重複した本体や戻り値だけが異なる宣言は拒否する。
- 名前付きグループのメソッドは interface の要求を暗黙には満たさない。必要なら通常メソッドから呼び出す。
- class を interface に変換すると参照を共有する。struct は値をコピーして保持する。所有権や安全性の制約を緩和しない。

## 9. ファイル分割

原則は1ファイル1モジュールとする。大きな型の実装を分割するために、明示的な `part` 宣言を追加する。

```text
src/
├── main.kirx
└── game/
    ├── player.kirx
    └── player/
        ├── combat.kirx
        └── motion.kirx
```

`src/game/player.kirx`

```kirx
part "player/combat.kirx";
part "player/motion.kirx";

pub class Player {
    int hp = 100;
    int stamina = 100;
};
```

`src/game/player/combat.kirx`

```kirx
impl Player.combat {
    pub fn damage(amount: int) {
        .hp -= amount;
    }
};
```

`part` はモジュールの構成ファイルを指定する。利用側は `import game::player;` だけで公開 API を参照する。

- 構成ファイルのパスは主ファイルを基準に解決する。パッケージのソースルート外への参照は認めない。
- 主ファイルでは import の後、通常宣言の前に列挙する。
- 構成ファイルでは `impl` とそのファイル専用の import だけを許可する。主ファイルのモジュール内宣言と import も参照できる。
- 構成ファイルは所有モジュールを1つだけ持ち、独立した import、複数所有、重複読み込み、入れ子の part は禁止する。
- `impl` が分割されても対象型と同じ非公開アクセス権を持つ。別の型の private メンバにはアクセスできない。
- 構成ファイルは依存関係、増分ビルド、診断、LSP、整形の対象に含める。元のファイル位置を保持する。

## 10. 条件分岐とループ

```kirx
if hp <= 0 {
    println("Down");
} else if hp < 30 {
    println("Danger");
} else {
    println("Ready");
}

while running {
    update();
}

for auto i in 0..10 {
    println(i);
}

for Player player in players {
    player.motion.dash();
}

for auto (key, value) in items {
    println("{key} = {value}");
}

for (int i = 0; i < 10; i++) {
    println(i);
}
```

`if`、`while`、範囲 `for`、`match` は外側の丸括弧を省略できる。3つの節を持つ従来の `for` では丸括弧を必須とする。すべての新しい制御ブロックは波括弧を必須とする。

ループ変数は `auto` または型を先に書く。`0..10` は 0 以上 10 未満とする。範囲の上下限の評価は1回ずつとし、コレクションの走査は開始時点の要素を対象にする。`break;`、`continue;`、`return;` の意味を維持する。

丸括弧のない制御ヘッダでは、最外層の `{` を本体の開始として読む。構造体リテラルを条件の最外層に含める場合は `(Point{x: 1, y: 2})` のように括弧で囲む。呼び出し引数や添字の内側にあるリテラルにはこの制約を適用しない。

## 11. enum とパターンマッチ

```kirx
enum State {
    Idle,
    Moving(f32 speed),
    Attacking(int damage),
    Dead,
};

fn describe(state: State) -> string {
    return match state {
        State::Idle => "Idle",
        State::Moving(speed) => "Speed {speed}",
        State::Attacking(damage) => "Damage {damage}",
        State::Dead => "Dead",
    };
}

fn main() {
    State state = State::Moving(5.0);
    println(describe(state));
}
```

enum の保持データはフィールドと同様に型を先に書く。型を修飾する場合は `State::Moving` とする。対象型から一意に決まるパターンでは `Moving(speed)` のような既存の省略形も利用できる。

`match` は式と文の両方に対応する。対象は一度だけ評価し、上から順に判定する。網羅性、到達不能な腕、入れ子のパターン、リテラル、`_`、束縛の検査を維持する。式の腕はカンマで区切り、複数文の腕はブロックを利用する。`return`、`break`、`continue` で終了する腕は値を生成する必要がない。

## 12. null とエラー処理

```kirx
import std::io;

fn load(path: string) -> Result<string, string> {
    string text = io::read_file(path)?;
    if text.is_empty() {
        return Err("Empty file");
    }
    return Ok(text);
}

fn display(target: Player?) {
    if Player player = target {
        println(player.health());
    }
    int hp = target?.health() ?? 0;
    println(hp);
}
```

| 記法 | 意味 |
|---|---|
| `T?` | 値または null |
| `x?.field` | null の場合はメンバを評価しない |
| `x ?? fallback` | null の場合だけ右辺を評価する |
| `if T value = optional { ... }` | 値がある場合だけ束縛して本体を実行する |
| `Result<T, E>` | 成功値またはエラー |
| `Ok(value)`、`Err(error)` | 既存の結果生成構文 |
| `expr?` | 成功値を取り出し、失敗なら関数から伝播する |

`Result<T, E>` の `?` は同じエラー型を持つ関数で利用する。`T?` の `?` は null を返せる関数で利用する。`Result<void, E>` は `check()?;` のように書ける。失敗経路でも登録済みの `defer` と所有する値の破棄を行う。戻り値を無視した Result の警告を維持する。

`target?.combat.damage(10)` は対象が null なら引数を含めて呼び出しを省略する。グループ名自体を optional 値として生成しない。

## 13. ジェネリクス

```kirx
fn max<T: Comparable>(a: T, b: T) -> T {
    if a > b {
        return a;
    }
    return b;
}

class Stack<T> {
    List<T> items = [];
};

impl Stack<T> {
    pub fn push(value: T) {
        .items.push(value);
    }

    pub const fn size() -> int => .items.len;
};

fn main() {
    Stack<int> values = Stack<int>();
    values.push(max(2, 5));
    println(values.size());
}
```

型引数は `<...>` を使う。型推論、`Equatable`、`Comparable`、interface 制約、`T: A + B` の複合制約を維持する。型の `impl` は宣言と同じ型パラメータを順序どおり受け取り、宣言された制約を引き継ぐ。初期仕様では具体型だけを対象にした特殊化を導入しない。

`Box<int>::count` は型引数の組ごとに異なる静的フィールドを参照する。`List<List<int>>` の終端とビットシフトは型の解析文脈で区別する。

## 14. ラムダと関数型

```kirx
fn apply(f: fn(int) -> int, value: int) -> int => f(value);

fn main() {
    List<int> xs = [1, 2, 3, 4];
    auto doubled = xs.map((x) => x * 2);
    auto evens = xs.filter((x) => x % 2 == 0);

    fn(int) -> int square = (x) => x * x;
    println(apply(square, 4));

    int total = 0;
    xs.for_each([ref total](x) {
        total += x;
    });
    println(total);
}
```

型を明示するラムダの値引数には `(x: int) => x * 2` を追加する。従来の `(int x)` と型推論する `(x)` を維持する。型が文脈から決まらない場合は明示を求める。

キャプチャした値型は読み取り専用のコピー、class は共有参照とする。書き換える外部変数は `[ref x]` と書く。参照キャプチャを含むラムダを寿命の外に保存することは禁止する。保存可能な関数引数には `escaping` の既存の意味を適用する。

`fn name(...)` は関数宣言、`fn(...)` は関数型とする。`extern fn(...)` は C 互換コールバックの型として維持する。

## 15. 所有権、メモリ、並行処理

```kirx
unique struct Handle {
    int id;
};

impl Handle {
    pub init(.id);

    drop {
        println("Release {.id}");
    }
};

fn use_handle(const ref Handle handle) {
    println(handle.id);
}

fn main() {
    Handle first = Handle(42);
    use_handle(first);
    Handle second = first;
    use_handle(second);
    defer println("End");
}
```

| 機能 | 維持する規則 |
|---|---|
| class | 代入でインスタンスを共有する |
| struct | 値をコピーする。内部のコレクションには COW を利用できる |
| unique struct | 所有権を移し、移動済みの値を再利用できない |
| weak | 強い参照を増やさず、対象の破棄後は null になる |
| defer | スコープ終了時に登録と逆の順で実行する |
| Slice と Span | 有効な範囲と寿命を維持し、外への不正な持ち出しを禁止する |
| Arena と allocator | 既存の確保元、整列、寿命、リセットの検査を維持する |
| noalloc | グループ呼び出しを含めて確保の可能性を検査する |

```kirx
import std::thread;

fn main() {
    int answer = thread::scope((scope) {
        auto task = scope.spawn(() => 42);
        return task.join();
    });
    println(answer);
}
```

`thread::scope` はモジュール関数、`scope.spawn()` と `task.join()` は値のメソッドである。`shared class`、`Atomic<T>`、`Mutex<T>`、`Channel<T>`、既存の async・await、並列コレクション処理の安全性と寿命の規則を維持する。ブロックを抜ける時点で必要な処理の完了を待つ。

## 16. 演算子と評価順序

既存の算術、比較、論理、ビット、代入、増減演算子の優先順位と結合規則を維持する。今回の追加で重要な解析順序は次のとおり。

| 順序 | 対象 | 例 |
|---:|---|---|
| 1 | 名前の修飾と型引数 | `vk::Gpu`、`Box<int>::count` |
| 2 | 呼び出し、添字、メンバ、失敗伝播などの後置操作 | `io::read_file(path)?.len` の `?.` は optional 選択として分割せずに読む |
| 3 | 前置演算子 | `!hero.alive()`、`-value` |
| 4 | 既存の二項演算と代入 | `a + b * c`、`x += 1` |

`?.` は常に1トークンである。Result の伝播直後にメンバを選択する場合は `(io::read_file(path)?).len` と書く。`::` は実行時に評価する二項演算子ではなく、名前を構成する記号として処理する。

`&&`、`||`、`??` は短絡評価する。式中の `match` や `?` を展開しても先に評価されるべき式を追い越さない。受け手と実引数はそれぞれ一度だけ評価する。

## 17. 外部連携と unsafe

```kirx
import cpp "<cmath>";

extern cpp "std" {
    f64 sqrt(f64 x);
}

fn main() {
    println(sqrt(9.0));

    unsafe {
        i32 value = 10;
        *i32 ptr = &value;
        *ptr = 20;
    }
}
```

既存の外部宣言は生成ツールとの互換性を保つため引き続き有効とする。C++ の名前空間文字列と KIRX のモジュール名は独立に扱う。`extern cpp "std"` は KIRX の `std` モジュールを導入しない。

生ポインタ、`cast<T>`、`unsafe` ブロック、C コールバック、外部構造体、例外境界の検査を維持する。`unsafe fn` は安全でない呼び出しを要求する新しい関数宣言の表記とする。

## 18. 構文の要約

以下は追加・変更部分を表す EBNF の抜粋。`Type`、`Expr`、`Block`、`Pattern`、`Field` は既存の構文を拡張して使う。

```ebnf
ModulePath    = Ident, { "::", Ident } ;
Import        = "import", ModulePath,
                [ "as", Ident | "{", Names, "}" ], ";" ;
Names         = Ident, { ",", Ident }, [ "," ] ;
Part          = "part", StringLiteral, ";" ;
QualifiedName = NamePart, { "::", NamePart } ;
NamePart      = Ident, [ TypeArgs ] ;
Visibility    = "pub" | "private" | "protected" ;
Function      = [ Visibility ], Modifiers, "fn", FunctionName,
                [ TypeParams ], "(", [ Parameters ], ")",
                [ "->", Type ], [ "noalloc" ], FunctionBody ;
FunctionName  = Ident | "operator", OverloadableOperator ;
Modifiers     = [ "static" | "virtual" | "override" ],
                [ "const" ], [ "unsafe" ] ;
FunctionBody  = Block | "=>", Expr, ";" ;
Parameters    = Parameter, { ",", Parameter }, [ "," ] ;
Parameter     = [ "escaping" ], Ident, ":", Type, [ "=", Expr ]
              | [ "const" ], "ref", Type, Ident ;
Impl          = "impl", QualifiedName,
                [ ".", Ident | "as", QualifiedName ],
                "{", { ImplMember }, "}", ";" ;
ImplMember    = Function | Init | Drop ;
Init          = [ Visibility ], "init", "(", [ InitParams ], ")",
                ( ";" | Block ) ;
InitParams    = InitParam, { ",", InitParam }, [ "," ] ;
InitParam     = Parameter | ".", Ident, [ "=", Expr ] ;
Drop          = "drop", Block ;
SelfMember    = ".", Ident ;
If            = "if", Condition, Block, [ "else", ( If | Block ) ] ;
Condition     = Expr | Type, Ident, "=", Expr ;
While         = "while", Expr, Block ;
ForIn         = "for", ( "auto" | Type ), Binding, "in", Expr,
                [ "..", Expr ], Block ;
Binding       = Ident | "(", Ident, ",", Ident, ")" ;
Match         = "match", Expr, "{", { MatchArm }, "}" ;
MatchArm      = Pattern, "=>", ( Expr, "," | Block, [ "," ] ) ;
```

修飾子は適用可能な宣言に限る。`static const fn`、`static virtual fn`、インスタンスを持たない関数の `const` は禁止する。interface は本体の代わりに `;` を持つ要求メソッドを宣言できる。`impl` の種類別の制限は第7節と第8節に従う。互換構文、外部宣言、型本体、既存の式文法はこの抜粋では省略している。

## 19. 既存コードの移行

| 現行 | 推奨構文 |
|---|---|
| `import std.math;` | `import std::math;` |
| `math.sqrt(x)` | `math::sqrt(x)` |
| `vec.Vec2{1, 2}` | `vec::Vec2{1, 2}` |
| `vec.Dir.Down` | `vec::Dir::Down` |
| `glfw.Glfw.init()` | `glfw::Glfw::init()` |
| `Box<int>.count` | `Box<int>::count` |
| `int add(int a, int b)` | `fn add(a: int, b: int) -> int` |
| `public void heal(int amount)` | `pub fn heal(amount: int)` |
| `public int hp_value() const` | `pub const fn hp_value() -> int` |
| `Player(string name)` | `init(name: string)` |
| `~Player()` | `drop` |
| `this.hp` | `.hp` |
| `if (condition)` | `if condition` |
| `for (auto x in items)` | `for auto x in items` |
| `match (value)` | `match value` |
| `player.hp` | `player.hp` |
| `ref int x` | `ref int x` |

互換期間は現行の型前置関数、型本体のメソッド、従来のコンストラクタとデストラクタ、`public`、ドット修飾、括弧付きの制御構文を維持する。同じ宣言を新旧両方の形式で重複定義することは認めない。

移行処理は AST と名前解決結果に基づいて行う。ドットの文字列一括置換は禁止する。値のメソッド、フィールド、タプル、浮動小数、範囲、`?.`、文字列、コメントを変更しない。補間中は実際に名前解決された式だけを対象にする。

`kirx fmt` は入力の意味と構文の選択を維持する。旧構文を新構文へ自動変換する処理は明示的な移行機能として別途設計する。移行前後の型、アクセス範囲、参照、評価順序、エラー処理、破棄順序が等しいことを確認する。

## 20. 実装範囲と受け入れ条件

### 20.1 段階ごとの実装範囲

| 段階 | 対象 | 完了条件 |
|---|---|---|
| 1 | `::`、モジュール、型、enum、静的メンバ | 新旧表記が同じ宣言と型に解決される |
| 2 | `pub`、メソッドの `fn`、先頭の `.` | 既存の可視性と const 検査が一致する |
| 3 | 通常の impl、init、drop | 初期化、継承、破棄、所有権の回帰テストを満たす |
| 4 | 名前付き impl、interface 実装 | グループの分離と動的ディスパッチを検証できる |
| 5 | 制御構文、ラムダ、match | 括弧省略時も式の解釈と評価順序が一致する |
| 6 | part と import の別名 | 別ファイルでの診断、依存関係、増分ビルドが機能する |
| 7 | 移行機能、標準ライブラリ、サンプル、文書 | 既存プロジェクトを移行し回帰検証できる |

各段階で整形、LSP、Tree-sitter、VS Code の対応を同時に進める。実装済みと確認できるまでは公開版のサンプルを未対応構文に置き換えない。

### 20.2 コンパイラとエディタ

| 領域 | 設計上の変更 |
|---|---|
| `compiler/lexer` | 既存の ColonColon を活用し、補間内の書式指定との区別を検査する |
| `compiler/parser` | 修飾名の共通解析、文脈依存キーワード、impl、制御ヘッダの解析を追加する |
| `compiler/ast` | 名前の各要素と区切り位置、impl、グループ、初期化引数、part のソース範囲を保持する |
| `compiler/driver` | モジュールの物理パスと表記を分離し、part を依存関係に含める |
| `compiler/sema` | 所有型ごとの宣言を収集し、静的・通常・グループのメンバを区別する |
| `compiler/kir` | 名前付きメソッドを元の受け手への呼び出しとして表現する |
| `compiler/codegen` | グループ名を含む一意な関数識別子を生成し、型のメモリ配置を維持する |
| `compiler/format` | `::` と `.` の前後に空白を置かず、式の区切りを保持する |
| `compiler/lsp` | 修飾名を要素ごとに索引化し、グループ・別名・型・メソッドを区別する |
| `editors` | `::`、先頭ドット、impl、init、drop、part、制御構文の文法と色付けを揃える |

LSP は `vec::Dir::Down` の各識別子に別の位置情報を持たせる。`player.combat.attack()` の `combat` からグループ宣言へ、`attack` からメソッド宣言へ移動できるようにする。別グループの同名メソッドをリネーム対象に含めない。`init(.name)` はフィールドとの関連を保持し、型名の変更で `init` や `drop` 自体を書き換えない。

### 20.3 必須の回帰テスト

以下は未実施の受け入れ条件である。

| 対象 | 検証内容 |
|---|---|
| `tests/projects/modules` | `vec::dot(a, b)` は 16、`text::dot(5)` は 25。選択読み込みと通常読み込みを共存させる |
| `tests/projects/error_modules` | 未定義モジュール、非公開名、未定義型、名前衝突を引き続き診断する |
| `tests/projects/shop` | `report::print_all` と `Category::Food` を移行し、在庫の合計と文字列補間が一致する |
| `tests/cases/modern_functions.kirx` | fn、参照、デフォルト引数、名前付き引数、従来の宣言が共存する |
| `tests/cases/inheritance.kirx` | super、virtual、override、派生型から基底型への破棄順序を維持する |
| `tests/cases/interface.kirx` | 参照共有、struct のコピー、継承した実装、オーバーロードを維持する |
| `tests/cases/match.kirx` | 修飾ケース、入れ子、網羅性、短絡評価を維持する |
| `tests/cases/range_for.kirx` | 終端、空範囲、評価回数、走査開始時のスナップショットを維持する |
| `tests/cases/try.kirx` | Result と optional の伝播、破棄、評価順序を維持する |
| `tests/cases/lambda_capture.kirx` | `.field` のキャプチャで struct はコピー、class は共有となる |
| 新規 impl テスト | 複数ブロック、同名メソッド、グループの名前衝突、受け手の一度だけの評価を確認する |
| 新規 init・drop テスト | デフォルト値の二重評価、未初期化、二重破棄、移動後の使用を検査する |
| 新規 part テスト | 重複所有、独立 import、パスの逸脱、非公開アクセス、増分ビルドを検査する |
| 字句・構文・整形 | 補間内の `::`、単独の `:`、`..`、`?.`、型引数、セミコロン欠落、整形の冪等性を検査する |
| LSP | 修飾名の定義移動、補完、参照、リネーム範囲と別名の独立性を検査する |
| バックエンド | 共通対応範囲で出力、評価回数、型配置、破棄の結果を比較する |

名前付き impl の追加によって型のサイズやフィールド配置が変化しないこと、グループ選択のためのヒープ確保が発生しないことを生成コードと実行時検査の両方で確認する。
