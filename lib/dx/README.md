# dx.d3d12

Windows x64 の MSYS2 UCRT64、MinGW-w64 と Clang 向けの初期バインディングです。
プロジェクトで `import dx.d3d12;` を使うと、同梱のパッケージを読み込みます。
外部の vcpkg パッケージは不要です。DLL は最初の呼び出し時にシステムディレクトリから読み込みます。

## 三角形の表示

Windows でリポジトリのルートから次のコマンドを実行します。

```sh
cd examples/dx12_triangle
kirx run
```

先頭のアダプターが D3D12 の機能レベル 11_0 と Shader Model 6.0 をサポートし、d3dcompiler_47.dll が必要です。
同梱の DXIL を `shader.compiler.load_dxil` で読み、`d3d12.shader_blob` で空の Blob にコピーします。DXC があればサンプル内で `sh shaders/build.sh` を実行して再生成できます。
800 × 600 のウィンドウに1フレーム描画し、フェンスの完了後、ウィンドウが閉じるまで待ちます。
リサイズ、デバイス喪失時の復旧、アダプターの自動選択は行いません。

## 型と所有権

- Factory は IDXGIFactory4、Adapter は IDXGIAdapter1、SwapChain は IDXGISwapChain1、
  SwapChain3 は IDXGISwapChain3、Commands は ID3D12GraphicsCommandList を保持します。
- HRESULT は i32 で、負数が失敗です。出力には空のハンドルを ref で渡し、成功後にだけ使います。
  QueryInterface は現在 SwapChain から SwapChain3 への変換を扱います。
- コピーは同じ COM オブジェクトを指します。独立した所有権が必要なら AddRef を呼び、
  所有権ごとに Release を一度だけ呼びます。Release は渡した変数を空にします。
  他のコピーは更新されません。解放後のコピーや空のハンドルをメソッドに渡すとクラッシュする可能性があります。
- DefaultPipeline の返す記述子はシェーダーとルート署名を参照します。パイプラインの作成まで保持してください。
  GPU が使用するリソースの解放前に Signal と SetEventOnCompletion で完了を確認します。
- Transition は全サブリソースを対象にした遷移バリアです。コマンドリスト、ビューポート、
  描画先は各呼び出しで1つずつ指定します。

## 更新とテスト

宣言は手書きです。MinGW-w64 の d3d12.h、dxgi1_6.h、d3dcompiler.h の変更を確認し、
src/kirx_dx.hpp のネイティブ型・呼び出しと src/d3d12.kirx の宣言を一緒に更新します。
構造体の実体と COM 呼び出し規約はネイティブヘッダに従います。
Windows でビルド後に `ctest --preset debug -L dx --output-on-failure` を実行してください。
DXGI ファクトリーの作成と参照カウント操作を実行し、サンプルをビルドして WARP で1フレーム描画します。
環境変数 `KIRX_DX_WARP_TEST=1` で同じテストを実行できます。Present とフェンスの完了後に自動終了します。表示結果は上の手順で実機確認してください。

## Indexed mesh and compute

[Offscreen test](../../tests/projects-dx/mesh/src/main.kirx) runs with WARP by default. On a Windows GPU run `KIRX_DX_HARDWARE=1 kirx run` from that project to select adapter 0. Expected output is 42, true, true. Verify the adapter is hardware before recording a hardware result.

- CreateBuffer takes byte size, heap type, initial state and flags. WriteF32 / WriteU32 and ReadU32 map a single word at a checked byte offset. Use UPLOAD for writes and READBACK for reads. CopyBufferRegion and Transition are explicit.
- SerializeMeshRootSignature exposes a texture SRV table, root CBV and root UAV at slots 0, 1 and 2. Bind a shader-visible heap before setting the table. Align constant buffers to 256 bytes. SetPositionInput enables float2 POSITION and LESS depth testing.
- CopyTextureRegion uses subresource 0 and the device footprint at buffer offset 0. Allow for 256-byte row pitch alignment.
- Keep resources, heaps, command allocator, root signature and pipelines alive until the queue signal completes. Copies of handles do not AddRef. Release each owned reference once, with the device last.
