# math.vector

KIRX プロジェクトで `import math.vector { Vec2, Vec3, Vec4, IVec2 };` と書くと、同梱のベクトル型を使える。`kirx.toml` への依存追加は不要。

床に当たったボールの速度を反射する例。床の法線は上向きで、反射すると速度の縦成分だけが反転する。

```cpp
import math.vector { Vec2 };

Vec2 bounce(Vec2 velocity) noalloc {
    return velocity.reflect(Vec2{0.0, 1.0});
}

void main() {
    Vec2 velocity = bounce(Vec2{3.0, -4.0});
    println(velocity.y);        // 4.0
    println(velocity.length()); // 5.0
}
```

## 型と演算

| 型 | 成分 | 用途の例 |
|---|---|---|
| `Vec2` | `f32` の x, y | 2D の位置と速度 |
| `Vec3` | `f32` の x, y, z | 3D の座標と法線 |
| `Vec4` | `f32` の x, y, z, w | 同次座標や色 |
| `IVec2` | `int` の x, y | タイル座標や画像サイズ |

各型は値型で、省略した成分は 0。四則演算は同じ型のベクトル同士の `a + b` と `a - b`、スカラーを右側に置く `a * s` と `a / s` に対応する。`-a` は全成分の符号を反転する。`==` と `!=` は成分を厳密に比較する。丸め誤差を許容する場合は `(a - b).length() < epsilon` のように距離で判定する。

| メソッド | 結果 |
|---|---|
| `a.dot(b)` | 内積。浮動小数点型は `f32`、IVec2 は `i64` |
| `a.cross(b)` | Vec2 と IVec2 は符号付き面積（`f32` と `i64`）、Vec3 は右手系の外積。Vec4 には二項の外積を定義しない |
| `a.length()` | 長さ（`f32`）。Vec4 は w も含む |
| `a.normalize()` | 同じ向きの単位ベクトル。長さ 0 ならゼロベクトル |
| `a.lerp(b, t)` | `t` は `f32`。0 で a、1 で b。範囲外では外挿する |
| `a.reflect(normal)` | 速度の長さを保った反射。法線の長さは任意。ゼロ法線なら入力をそのまま返す |
| `a.refract(normal, eta)` | 屈折後の単位方向。全反射、ゼロ入射、ゼロ法線ならゼロベクトル |

屈折では、入射方向に対して逆向きの法線を指定し、`eta` に入射側の屈折率を透過側の屈折率で割った値を渡す。入射方向と法線は内部で正規化する。臨界角の計算で判別式が丸めによりわずかに負（−1e−14 より大きい）になった場合は 0 として扱う。

`IVec2` の整数演算は KIRX の整数規則に従う。`to_vec2()` は各成分を `f32` に変換する。`normalize`、`lerp`、`reflect`、`refract` はこの変換を行い `Vec2` を返す。大きい整数では変換時に精度を失うことがある。

[実行できる境界条件の例](../../tests/projects/vector/src/main.kirx)
