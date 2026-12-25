# font.text

FreeType を使って Unicode のグリフを計測し、8ビットのアルファアトラスに格納します。`load` のサイズはピクセル単位です。`glyph` の `left`、`top` はベースラインからの位置、`advance` は次の文字への送り幅です。欠落文字はフォントのグリフ0を使い、`missing` が true になります。

`draw` は `List<char>` を左から右に並べ、指定したマスクに合成します。描画先の外側はクリップします。複雑な文字組み、縦書き、カラー絵文字には対応していません。アトラスが満杯の場合はエラーを返します。

`examples/font_text` は Noto Sans CJK JP の OTF を使う例です。フォントは同梱していません。Noto フォントを再配布する場合は SIL Open Font License 1.1 のライセンスと著作権表示を添付してください。FreeType は FreeType License または GPLv2 で提供されています。

テスト用の [sample.otf](../../tests/projects-vcpkg/font/sample.otf) は [Noto Sans CJK JP Regular](https://github.com/notofonts/noto-cjk/tree/main/Sans/OTF/Japanese) の一部の文字だけを残したサブセットです。[SIL OFL 1.1](../../tests/projects-vcpkg/font/OFL.txt) に従って再配布しています。
