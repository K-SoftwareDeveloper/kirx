# memory.pool

弾やパーティクルのように同じ型の値を繰り返し追加・削除するとき、`Pool<T>` は決まった数のスロットを再利用する。KIRX プロジェクトのソースに `import memory.pool;` を書く。既定の C++23 バックエンドで利用できる。同梱パッケージなので `kirx.toml` への依存の追加は不要。

```cpp
import memory.pool;

struct Bullet {
    int x;
    int speed;
};

void main() {
    auto bullets = pool.Pool<Bullet>(128);
    if (pool.Handle h = bullets.acquire(Bullet{0, 3})) {
        auto bullet = bullets.get(h).unwrap();
        bullet.x += bullet.speed;
        bullets.set(h, bullet);
        println(bullets.get(h).unwrap().x); // 3
        bullets.release(h);
        println(bullets.contains(h)); // false
    }
}
```

## 確保と返却

- `pool.Pool<T>(capacity, allocator = 0, alignment = 1)` は初期化時にスロット配列を一度確保する。第2・第3引数は `List.set_allocator` と同じで、アラインメントは配列の先頭に適用する。容量が 0 以下、無効な ID、不正な境界の場合は容量 0。実際のメモリ確保失敗は List の規則に従い panic する。
- `capacity()` は確保したスロット数、`size()` は使用中の数を返す。`acquire(value)` は空きスロットに値を入れ、`pool.Handle?` を返す。空きがなければ既存の値を変更せず `null` を返す。
- `contains(h)` は有効なハンドルかを調べる。`get(h)` は格納した値を返し、無効なら `null` を返す。構造体を更新するときは変更した値を `set(h, value)` で書き戻す。
- `release(h)` は値を破棄してスロットを空きリストの先頭に戻す。`set` と `release` は成功時に `true`、無効なハンドルなら `false` を返す。返却時に世代を進めるため、同じスロットが再利用されても旧ハンドルは無効。世代番号が i64 の上限に達したスロットは返却後に再利用しない。
- ハンドルはプール識別子・添字・世代番号の組。取得した形のまま使い、別プロセスやセーブデータには持ち越さない。プール自体は共有参照型で、複数スレッドからの同時更新には対応しない。

## コストと寿命

初期化はスロット数に比例し、空きスロットの取得・返却とハンドル検査は O(1)。格納する値のコピー・破棄にかかるコストは型による。構造体はスロット内に値を格納し、クラスは参照を格納する。クラスの本体の生成や、要素が所有するコレクションの確保は別途発生し得る。Arena を指定した場合、プールが生きている間は全スロットを返しても領域のリセットはできない。

[回帰テスト](../../tests/projects/pool/src/main.kirx) ではカスタムアロケータで 64 スロットの配列を確保し、取得・更新・返却を 10,000 回繰り返す。スロット用の確保は初期化時の 1 回、反復中の追加確保は 0 回、プール破棄時の解放は 1 回であることを検査する。
