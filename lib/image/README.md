# image.decode

PNG・JPEG・Radiance HDR を読み込む、C++23 バックエンド向けの画像ライブラリ。

```kirx
import image.decode;

void main() {
    auto texture = decode.load("texture.png").unwrap();
    println("{texture.width}x{texture.height}");
    auto environment = decode.load_hdr("sky.hdr").unwrap();
    println(environment.row_bytes);
}
```

## 画素形式

| 入力 | 出力 | 行間隔 | 色空間 |
| --- | --- | --- | --- |
| PNG・JPEG | RGBA8 | 幅 × 4 バイト | 既定は sRGB |
| Radiance HDR | RGBA32F | 幅 × 16 バイト | リニア |

左上が原点で、行末のパディングはない。画像の画素は KIRX の List が所有する。デコーダの一時バッファは読み込み関数内で解放する。アルファは乗算済みに変換しない。PNG の16ビット入力は8ビットに変換する。ICC プロファイルや EXIF の向きは適用しない。

通常の色テクスチャには sRGB、法線や粗さには `decode.ColorSpace.Linear` を指定する。指定はメタデータであり、数値のガンマ変換は行わない。`rgba8` と `rgba32f` はメモリ上のバイト列にも使える。

出力画素の上限は既定で 256 MiB、縦横は各 16384 ピクセルまで。入力ファイルとデコーダの作業用メモリはこの上限に含まれない。読み込めない形式やデコード失敗は Result の Err で返す。

## Vulkan への転送

リトルエンディアン環境では `texture.words()` を `gfx.vk_calls.write_words` のデータ引数に渡せる。ステージングバッファに `texture.row_bytes * texture.height` バイトを確保し、`vkCmdCopyBufferToImage` で画像へ転送する。色テクスチャには `VK_FORMAT_R8G8B8A8_SRGB`、数値データには `VK_FORMAT_R8G8B8A8_UNORM` を使う。

## 依存ライブラリ

libpng と libjpeg-turbo を個別に使う方式は各形式の詳細な設定に向く。今回は3形式を共通のメモリ入力 API で扱える stb_image を採用した。使用するデコーダは PNG・JPEG・HDR に限定する。

[stb_image](https://github.com/nothings/stb) は MIT またはパブリックドメインの選択制。vcpkg の stb パッケージから取得する。MIT を選んでバイナリを再配布する場合は、導入した版の著作権表示とライセンス全文を同梱する。
