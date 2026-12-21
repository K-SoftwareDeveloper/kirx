# gfx（kirx に同梱するライブラリ）

窓（GLFW）と、Vulkan での描画。`import gfx.glfw;` / `import gfx.vulkan;` と書けば、kirx.toml に
書かなくても使える（docs/spec.md §11.4）。

| モジュール | 内容 |
|---|---|
| `gfx.glfw` | 安全な層: 窓・キーボード・マウス（src/glfw.kirx） |
| `gfx.vulkan` | 安全な層: GPU・シェーダ・パイプライン・スワップチェーン・オフスクリーンの描画（src/vulkan.kirx） |
| `gfx.raw.glfw` / `gfx.raw.vk` | 生の層: `kirx bindgen` で生成した `extern cpp` の宣言（src/raw/。編集しない） |
| `gfx.vk_handles` | `Device` や `Image` などの型付きハンドル |
| `gfx.vk_calls` | Vulkan の関数を `unsafe` なしで呼ぶための低レベルの窓口 |
| `gfx.vk_glfw` | GLFW ウィンドウから Vulkan サーフェスを作成 |
| `gfx.raw.vk_loader` | volk による Vulkan 関数の読み込み |

## Vulkan の操作を低レベルで組み立てる

[公式サイトの Vulkan バインディングガイド](https://k-softwaredeveloper.github.io/kirx/ja/vulkan.html)に、実行手順・API・同期をまとめています。

[`triangle_raw`](../../examples/gfx/triangle_raw/) は、`gfx.raw.vk` の型・定数と `gfx.vk_calls` の関数を使い、クライアントに `unsafe` を書かずに三角形を描くサンプル。
`gfx.vk_calls` は、Vulkan の各操作に対して、構造体、`List`、`ref` をネイティブ API の引数に変換する。キューの選択、コマンド記録、バリア、フェンスの待機、ハンドルの解放はアプリ側で指定する。

クライアントは `vk_handles.Device{}` のような空のハンドルを用意し、生成関数に `ref` で渡す。
ポインタを取り出さずに、その値を次の Vulkan 操作へ渡せる。
`is_empty()` は未設定かどうかを示す。リソースを解放すると、そのハンドルのコピーも使えなくなる。
ウィンドウを使う場合は `gfx.vk_glfw.create_window_surface` に GLFW の `Window` を渡してサーフェスを作成し、`gfx.vk_calls` のスワップチェーン・同期・提示の関数を使える。

関数の読み込みは次の順に行う。

1. `vk_calls.initialize()` で Vulkan ローダーとグローバル関数を読み込む。
2. `vkCreateInstance` の成功後、`vk_calls.load_instance(instance)` でインスタンス関数を読み込む。
3. `vkCreateDevice` の成功後、`vk_calls.load_device(device)` でデバイス関数を読み込む。

ハンドルは、対応するインスタンス・デバイスで作成した有効なものを渡す。破棄する前に GPU 側での使用完了を待つなど、Vulkan の呼び出し順序と寿命の要件はアプリ側が守る。API バージョン・拡張・機能の有効化もアプリ側で確認する。
読み込みには volk のグローバルな関数ポインタを使う。同時に複数のインスタンスやデバイスを使う場合は、独立したディスパッチテーブルが要る。[volk のドキュメント](https://github.com/zeux/volk)

`gfx.vk_calls` は三角形の描画と基本的なウィンドウ描画に使うコマンドを対象とする。Vulkan 1.3 の Dynamic Rendering では、必要な機能をデバイス作成時に指定し、`PipelineRendering` と `RenderingAttachment` を渡す。色・深度・ステンシルのアタッチメントと画像レイアウトはアプリが決める。任意の `pNext` チェーンなど、対象外の操作は生バインディングを使う。

### C API と同じ引数で呼び出す

`gfx.raw.vk` では配列を要素数とポインタの組で渡す。`pNext` をつなぐときは対応する構造体のアドレスを `*void` または `*const void` にキャストし、呼び出しが終わるまでその構造体を保持する。読み込みには `gfx.raw.vk_loader` を使用できる。

`gfx.raw.vk` は、Vulkan の仕様の XML（vk.xml）の情報も使って生成している（docs/spec.md §9.5）:

```cpp
unsafe {
    // sType は書かなくてよい（決まった値がデフォルト値になっている）
    vk.VkInstanceCreateInfo info = vk.VkInstanceCreateInfo{pApplicationInfo: &app};
    vk.vkCreateInstance(&info, null, &instance);
    // 2 回呼んで List を返す関数（Err は VkResult）
    List<*vk.VkPhysicalDevice_T> devices = vk.vkEnumeratePhysicalDevicesList(instance).unwrap();
    // 末尾の pAllocator は省ける
    vk.vkDestroyInstance(instance);
}
```

安全な層は、生の層を unsafe の中で呼んで包む。使う人は unsafe を書かなくてよい。

## 窓と描画の文脈

`gfx.glfw` の窓は、ふつうは OpenGL の文脈を作り、窓を開いたときに今の文脈にする
（glfwMakeContextCurrent）。ループの最後で `swap_buffers()`（glfwSwapBuffers）を呼ぶと、描いた
ものが窓に出る。

```cpp
glfw.Glfw g = glfw.Glfw.init().expect("GLFW");
glfw.Window w = g.open_window(640, 480, "kirx").expect("窓");
while (!w.should_close()) {
    g.poll_events();
    w.clear(0.1, 0.1, 0.12);
    w.swap_buffers();
}
```

| 設定 | 内容 |
|---|---|
| `WindowOptions.api` | `ClientApi.OpenGL`（既定）/ `OpenGLES` / `None`（GLFW_CLIENT_API）。`None` は文脈を作らない（`swap_buffers`・`clear` は何もしない）。Vulkan で描く窓は `None` にする |
| `WindowOptions.context_major` / `context_minor` / `core_profile` | 文脈のバージョンと core プロファイル（0 なら GLFW に任せる） |
| `WindowOptions.vsync` | `swap_buffers` で画面の更新を待つ（glfwSwapInterval(1)。既定は true） |
| `InitOptions.platform` | 窓のシステム: `Platform.Any`（既定）/ `X11` / `Wayland`（GLFW 3.4 以上） |

Wayland では、一度も描いていない窓は画面に出ない。文脈なしで開き、何も描かない窓は見えないので、
OpenGL の文脈を作って `swap_buffers` するか、X11（XWayland）を選ぶ。

`clear` の glClearColor・glClear は glfwGetProcAddress で読み込む（src/gfx_glfw.h。libGL は
リンクしない）。ほかの OpenGL の関数を使うときは、自分で読み込む。

## 使うもの

- GLFW 3.3 以上: システムのもの（`[system.dependencies]` の `glfw3`。pkg-config で探す）
- Vulkan のローダー: vcpkg の volk（`[cpp.dependencies]`）。実行時に libvulkan を読み込むので、
  Vulkan SDK は要らない。Vulkan のドライバは要る

OS ごとに入れるもの:

| OS | 入れるもの |
| --- | --- |
| Linux（Debian / Ubuntu） | `libglfw3-dev`・`libvulkan1`・GPU の Vulkan のドライバ（`mesa-vulkan-drivers` など） |
| macOS（Homebrew） | `glfw`・`vulkan-loader`・`molten-vk`（Vulkan を Metal の上で動かす） |
| Windows（MSYS2 の UCRT64） | `mingw-w64-ucrt-x86_64-glfw`・`mingw-w64-ucrt-x86_64-vulkan-loader`。ドライバは GPU のもの |

macOS の MoltenVK は Vulkan の一部だけを持つ（portability）。`gfx.vulkan` は、そのための拡張
（`VK_KHR_portability_enumeration`・`VK_KHR_portability_subset`）があれば自分で有効にする。
- src/gfx_vulkan_loader.h: libvulkan の読み込み（macOS では Homebrew の libvulkan / MoltenVK も探し、
  GLFW 3.4 以上なら GLFW にも渡す）と、拡張があるかどうかを調べる関数
- src/gfx_vulkan_glfw.h: volk と GLFW を正しい順に include し、`glfwCreateWindowSurface` を宣言する
- src/gfx_glfw.h: GLFW のバージョンの違い（窓のシステムの選択は 3.4 から）と、`clear` の OpenGL の関数の読み込み

## 生の層を作り直す

生成する宣言の一覧（[`bindgen/glfw.txt`](bindgen/glfw.txt)・[`bindgen/vk.txt`](bindgen/vk.txt)）を更新してから:

```sh
lib/gfx/bindgen/generate.sh <kirx> <Vulkan のヘッダのあるディレクトリ>
```

コミットした Vulkan バインディングは vcpkg の Vulkan-Headers 1.4.363.0 の公式ヘッダと、同じパッケージの
`share/vulkan/registry/vk.xml` から生成した。第2引数には、gfx を使うプロジェクトの
`target/vcpkg_installed/<triplet>/include` を指定できる。

対象は Vulkan 1.0〜1.3 のコアコマンド、`VK_KHR_surface`、`VK_KHR_swapchain`、`VK_EXT_debug_utils` のコマンドと、その型・定数。コアの機能・プロパティを照会する `pNext` 用の構造体と synchronization2 の64ビットフラグも含む。正確な対象は一覧を参照。
関数ポインタを返す `vkGetInstanceProcAddr` と `vkGetDeviceProcAddr`、配列引数を取る `vkCmdSetBlendConstants`、Vulkan 1.4 のコマンドと一覧外の拡張コマンドは提供範囲外。プラットフォーム固有のサーフェス作成には GLFW などの対応ライブラリを使える。

## ライセンス

gfx は kirx と同じ MIT / Apache-2.0。生の層（src/raw/）は GLFW（zlib）と Vulkan-Headers
（Apache-2.0 または MIT）のヘッダから生成している。使っている他のソフトウェアとそのライセンスの
文面は [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) にまとめた。gfx を使った実行ファイルを配るときは、
これも一緒に付けてほしい。

## Vulkan 1.3 のメッシュ描画

[画素を検証する KIRX プロジェクト](../../tests/projects-gfx/mesh/src/main.kirx) を
`tests/projects-gfx/mesh` で `kirx run` すると、ウィンドウなしで四角形と立方体を描画する。
GLSL を変更したら `sh shaders/build.sh` で SPIR-V を再生成する。

1. Vulkan 1.3 のインスタンスを読み込んでから、物理デバイスごとに
   `vk_calls.check_render_features` を呼ぶ。Dynamic Rendering・Synchronization2・Timeline
   Semaphore の不足は `Err` で返る。デバイス作成時には 1.3 と 1.2 の両方の機能を明示する。
   サンプルでは graphics と compute の両方に対応するキュー、RGBA8 の線形ブリット、D32 深度を使う。
2. `write_words` と `read_words` は HOST_VISIBLE | HOST_COHERENT の割り当てを
   呼び出し中だけマップする。オフセットはバイト単位。読み取りは渡したリストの長さ分だけ行う。
   `vkCmdCopyBuffer` でステージング領域から転送し、頂点・インデックスをバインドする。
3. レイアウトの binding 0 は Uniform Buffer、1 は画像とサンプラー、2 は Compute が書く
   Storage Buffer。2×2 の画像から `vkCmdBlitImage` で 1×1 のミップを作り、シェーダーで明示的に読む。
   Compute と転送の書き込みを `vkCmdPipelineBarrier2` で頂点入力と頂点シェーダーに同期する。
4. Push Constants で四角形と立方体を切り替える。間接描画には INDIRECT_BUFFER 使用フラグと、
   実際のバッファサイズを持つ `IndirectBuffer` を使う。`DrawIndirectCommand.words()` は 16 バイト、
   `DrawIndexedIndirectCommand.words()` は 20 バイト。オフセットが 4 の倍数でない場合や
   残りサイズが足りない場合はコマンドを記録せず false を返す。1 回に 1 コマンドなので
   multiDrawIndirect は不要。drawIndirectFirstInstance を有効にしない場合、firstInstance は 0 にする。
5. `vkQueueSubmit2` の後、Timeline Semaphore の値とフェンス完了を確認してから読み戻す。
   ハンドルに所有権はない。処理中のリソースは保持し、ビュー、画像またはバッファ、メモリの順に解放する。
