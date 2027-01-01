# Migrating to KIRX v0.9.0

[日本語](migration-0.9.0.md)

This guide covers the syntax available in the v0.9.0 release candidate. Existing projects can migrate one function or module at a time.

## Syntax overview

| Feature | Existing syntax | New syntax |
|---|---|---|
| Function | `int add(int a, int b)` | `fn add(a: int, b: int) -> int` |
| Void function | `void main()` | `fn main()` |
| Public visibility | `public` | `pub` |
| Module import | `import geometry.vec;` | `import geometry::vec;` |
| Module function | `vec.dot(a, b)` | `vec::dot(a, b)` |
| Enum case | `State.Ready` | `State::Ready` |
| Instance field | `this.hp` | `.hp` |
| Read-only method | `int health() const` | `const fn health() -> int` |
| Conditional | `if (ready) { ... }` | `if ready { ... }` |
| Range loop | `for (auto i in 0..5) { ... }` | `for auto i in 0..5 { ... }` |
| Typed lambda | `(int x) => x * 2` | `(x: int) => x * 2` |

## Variables and references

Variable declarations, constants, reference parameters and statement terminators retain their existing syntax.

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

This example prints `15`.

## Functions

Existing function declarations and new `fn` declarations can coexist in the same file.

```kirx
int old_add(int a, int b) => a + b;

fn add(a: int, b: int) -> int => old_add(a, b);

fn main() {
    println(add(10, 20));
}
```

Omitting the return type in an `fn` declaration selects `void`. An expression body ends with a semicolon. A block body ends with its closing brace.

## Types and implementations

Declare data in a `class` or `struct` and place methods in an `impl` block. A named implementation groups related operations on the same instance.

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

A leading dot refers to the current instance. Choose group names that do not conflict with fields on the same type.

## Initialization and destruction

Field parameters in an `init` declaration use the types of their corresponding fields. Initializers support default arguments and named arguments.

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

Use `drop` for cleanup. Existing ownership and reference-counting rules continue to apply.

### Generic structures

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

Initialize all required fields on every branch of an initializer. Reading an uninitialized field or calling an instance method before initialization is complete produces a diagnostic.

## Interfaces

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

## Modules and parts

Use `::` for module names, static members and enum cases. Use `.` for instance members.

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

This example uses declarations from the [modules test project](../../tests/projects/modules/).

A parent module can reference a separate implementation file with a `part` declaration.

```kirx
part "player/combat.kirx";
```

Selective imports local to a part have their own visibility within that file. Use `import` for independent modules.

An expression such as `player::damage()` is invalid when `player` is a value. Review the receiver of each access before replacing a dot with `::`.

## Control flow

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

| Construct | Parentheses |
|---|---|
| `if` | Optional with a block body |
| `while` | Optional with a block body |
| Range `for` | Optional with a block body |
| C-style `for` | Required |
| `match` | Optional around the subject expression |

Keep parentheses for a single-statement body such as `if (ready) run();`.

## Verify a migrated project

Run these commands from the project root.

```sh
kirx --version
kirx build
kirx test
kirx run
```

Check the compiler version used by your editor. In VS Code, configure `kirx.path` if necessary and restart the language server.

## Runnable examples

| Topic | File |
|---|---|
| Functions and references | [modern_functions.kirx](../../tests/cases/modern_functions.kirx) |
| Control flow | [modern_control.kirx](../../tests/cases/modern_control.kirx) |
| Implementations | [modern_impl.kirx](../../tests/cases/modern_impl.kirx) |
| Named implementations | [modern_groups.kirx](../../tests/cases/modern_groups.kirx) |
| Initialization and destruction | [modern_init_drop.kirx](../../tests/cases/modern_init_drop.kirx) |
| Generic structures | [modern_generic_struct_init.kirx](../../tests/cases/modern_generic_struct_init.kirx) |
| Interfaces | [modern_interface.kirx](../../tests/cases/modern_interface.kirx) |
| Modules and parts | [modules](../../tests/projects/modules/) |
