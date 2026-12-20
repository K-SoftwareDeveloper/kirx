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

# math.matrix

`import math.matrix { Mat3, Mat4, Quat, Transform };` で行列と回転を使える。ベクトルは `math.vector` から読み込む。角度はラジアン。

## 格納順と合成

`Mat3.data` は `f32[9]`、`Mat4.data` は `f32[16]`。どちらも列優先で、行 r・列 c の成分は `data[c * N + r]`（0 始まり）。Mat4 の平行移動は添字 12、13、14 に入る。列ベクトルに左から行列を掛けるため、`A * B` では B を先に適用する。

| 操作 | 意味 |
|---|---|
| `Mat3.identity()` / `Mat4.identity()` | 単位行列 |
| `translation(t)` / `scale(s)` | Mat3 は Vec2、Mat4 は Vec3 を渡す静的メソッド |
| `Mat3.rotation(angle)` / `Mat4.rotation(q)` | 2D では正の角度で +X から +Y、3D ではクォータニオンで回転 |
| `m.mul(v)` | Mat3 × Vec3、Mat4 × Vec4。透視除算は行わない |
| `m.transform_point(p)` / `m.transform_direction(d)` | アフィン変換用。末尾に 1 または 0 を補う。方向には平行移動が作用しない |
| `m.transpose()` | 転置行列 |
| `m.inverse()` | 逆行列。行をスケーリングして f64 で消去し、ピボットの絶対値が 1e−14 以下なら `null` |

`Quat{x, y, z, w}` の w が実部。`Quat{}` と `Quat.identity()` は無回転。`Quat.axis_angle(axis, radians)` は軸を正規化し、右手の法則に従って回転する。軸がゼロなら無回転。`a * b` は b、a の順に合成する。`q.rotate(v)` で Vec3 を回転できる。ゼロクォータニオンの `normalize()` は無回転、`inverse()` は `null` を返す。

`a.slerp(b, t)` は二つの回転を正規化し、必要なら b の符号を反転して短い経路を選ぶ。t は 0 で始点、1 で終点。内積が 0.9995 以上なら線形補間後に正規化する。

`Transform{}` は移動量ゼロ、無回転、全軸の倍率 1。`matrix()` は `T * R * S` を返す。下の例では +X 上の点を2倍に伸ばし、Z 軸まわりに90度回転してから +Z へ1移動する。

```cpp
import math.matrix { Quat, Transform };
import math.vector { Vec3 };

void main() {
    Vec3 z = Vec3{0.0, 0.0, 1.0};
    Quat q = Quat.axis_angle(z, 1.57079632679);
    Transform model = Transform{z, q, Vec3{2.0, 3.0, 4.0}};
    auto p = model.matrix().transform_point(Vec3{1.0, 0.0, 0.0});
    println(p.y); // 約 2
    println(p.z); // 1
}
```

## Vulkan と DX12 のカメラ

`Mat4.look_at(eye, target, up, left_handed: false)` はワールド空間からビュー空間へ変換する。視点と注視点が同じ場合や、上方向と視線がほぼ平行で座標軸を作れない場合は `null`。

`Mat4.perspective(fov_y, aspect, near, far, left_handed: false, flip_y: false)` の引数は縦画角、幅÷高さ、近面・遠面までの正の距離。有限値を渡し、`0 < fov_y < π`、`aspect > 0`、`0 < near < far` を満たすこと。範囲外なら `null`。ビューと投影で左右の設定を揃える。

以下は二つの設定例。どちらも透視除算後の深度は近面が 0、遠面が 1。座標系はアプリ側で選べる。

| 例 | ビューの前方 | 投影時の Y | 近面右上の NDC |
|---|---|---|---|
| Vulkan、正のビューポート高 | 右手系 −Z | 反転 | (1, −1, 0) |
| DX12、標準ビューポート | 左手系 +Z | そのまま | (1, 1, 0) |

```cpp
import math.matrix { Mat4 };
import math.vector { Vec3, Vec4 };

void main() {
    Vec3 eye = Vec3{2.0, 3.0, 4.0};
    Vec3 up = Vec3{0.0, 1.0, 0.0};
    Vec3 z = Vec3{0.0, 0.0, 1.0};
    f32 fov = 1.57079632679;

    auto vkView = Mat4.look_at(eye, eye - z, up).unwrap();
    auto vkProj = Mat4.perspective(fov, 2.0, 1.0, 10.0, flip_y: true).unwrap();
    Vec4 vk = (vkProj * vkView).mul(Vec4{4.0, 4.0, 3.0, 1.0});
    println(vk.y / vk.w); // 約 -1

    auto dxView = Mat4.look_at(eye, eye + z, up, left_handed: true).unwrap();
    auto dxProj = Mat4.perspective(fov, 2.0, 1.0, 10.0, left_handed: true).unwrap();
    Vec4 dx = (dxProj * dxView).mul(Vec4{4.0, 4.0, 5.0, 1.0});
    println(dx.y / dx.w); // 約 1
}
```

シェーダーへは `projection * view * model` の `data` を列優先で渡す。GLSL は `mvp * vec4(position, 1.0)`、HLSL は `column_major float4x4 mvp` と `mul(mvp, float4(position, 1.0))` を使う。Vulkan でビューポート高を負にして Y を反転する場合、投影側は `flip_y: false` にして二重反転を避ける。

[両方の投影と逆変換を CPU で確認するテスト](../../tests/projects/matrix/src/main.kirx)
