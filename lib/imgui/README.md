# imgui.panel

Dear ImGui（MIT）のコンテキスト管理、マウス入力、UTF-8入力、開発パネルの描画データ生成を提供します。ウィンドウシステムに依存しません。

`create` で初期化し、毎フレーム `pointer` または `input`、`begin`、`debug`、`finish` の順で呼びます。`begin` の時間は秒単位です。ゲーム側のマウス操作を抑制する場合は `capture_mouse` を参照してください。

C++側の `Panel::draw_data()` は `finish` 後から次の `begin` まで有効な `ImDrawData` を返します。利用中はコンテキストを保持してください。操作はメインスレッドに限定します。`close` で参照を解放できます。

## レンダラーへの転送

`panel.snapshot(ui)` は `finish` 後の頂点とフォントアトラスを所有する `Frame` を返します。次のフレームや `close` の後も有効です。パネルが空の場合はエラーを返します。標準フォントの単一アトラスを使用し、ユーザー定義の描画コールバックには対応していません。

- `vertices` は三角形リストです。1頂点は36バイトで、先頭から正規化位置（float2）、UV（float2）、色（RGBA8 UNORM）、正規化クリップ矩形（float4）が入ります。描画頂点数は `vertices.len / 9` です。
- `atlas` は幅 `width`、高さ `height` の RGBA8 UNORM です。Vulkan は binding 1、DX12 は t0 に設定します。
- [共通 HLSL](shaders/panel.hlsl) は左上を原点としてクリップします。通常のアルファブレンドで描画してください。DXC があれば `sh lib/imgui/shaders/build.sh` で両形式を再生成できます。

[Vulkan](../../tests/projects-gfx/mesh/src/main.kirx) と [DX12](../../tests/projects-dx/mesh/src/main.kirx) の例では、2フレーム更新してからパネルを描画し、背景とパネル内部の画素を読み戻します。連続描画では、同じ内容のアトラスは GPU 上で再利用できます。
