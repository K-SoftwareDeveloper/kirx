# compression.zstd

Zstandard を使ってアセットを圧縮・展開する。既定の C++23 バックエンド向け。vcpkg の zstd を使用する。

```kirx
import compression.zstd;

void main() {
    auto packed = zstd.compress("KIRX".bytes()).unwrap();
    auto raw = zstd.decompress(packed, 1024).unwrap();
    println(raw.utf8().unwrap());
}
```

`compress_file(source, destination, level)` と `decompress_file(source, destination, limit)` はファイル全体を読み込む。圧縮レベルの既定値は 3。展開サイズの既定上限は 256 MiB。上限は圧縮ファイル自体の読み込み量には適用されない。

圧縮時に内容サイズとチェックサムを記録する。展開はサイズが既知の単一フレームに対応し、サイズ不明、複数フレーム、末尾の余分なデータ、上限超過、チェックサム不一致をエラーとして返す。外部で作成されたチェックサムなしのデータでは、すべての破損を検出できるとは限らない。

依存ライブラリは [Zstandard](https://github.com/facebook/zstd)。BSD-3-Clause または GPL-2.0 のデュアルライセンス。バイナリの再配布時は採用したライセンスの条件に従う。
