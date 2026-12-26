# ゲーム向けの性能計測と開発機能

## フレーム計測

リポジトリのルートから実行する。Python 3.10 以上と C++23 コンパイラを使用する。

```sh
python3 tools/benchmarks/frame.py build/release/compiler/kirx
```

`frame.kirx` の状態更新と可視範囲判定を `export-cpp` で生成し、同じ実行ファイルに固定の C++ 実装をリンクする。両方に `-O2 -DNDEBUG` を適用する。初期値は 1、対象は 10 万件、ウォームアップは 60 回、既定の測定回数は 600 回。測定順は毎回交互に入れ替える。

相対性能は C++ の中央値を KIRX の中央値で割った百分率。更新と可視判定でそれぞれ 90% 以上を暫定目標とする。`--require-target` で目標未達時に終了コード 5 を返す。各フレームの計算結果が異なる場合は終了コード 3、定常処理中に C++ の動的確保が発生した場合は終了コード 4 を返す。

`kirx_cpu` と `cpp_cpu` は計算時間、`paced_interval` は 60 Hz の待機を含むフレーム間隔。p50、p95、p99、最大値、16.667 ms の予算超過回数を出力する。待機時間には OS のスケジューリングによる遅れも含む。GPU 描画時間は含まない。

確保回数は通常とアラインメント指定のグローバル C++ `operator new` を交換して数える。直接の `malloc`、GPU ドライバ、別プロセスの確保は対象外。比較時は同じマシン、同じコンパイラ、同じ電源設定を使用し、JSON に記録された環境と結果を保管する。

## 増分ビルド

```sh
python3 tools/benchmarks/incremental.py build/release/compiler/kirx
python3 tools/benchmarks/incremental.py build/release/compiler/kirx --pch
```

一時ディレクトリに公開型を共有する 24 モジュールのプロジェクトを作る。実装変更、公開型変更、外部アセット変更を独立に測定する。生成ソース、オブジェクト、プリコンパイル済みヘッダの更新時刻から再ビルド対象を記録する。各変更後に別ディレクトリでクリーンビルドし、実行結果の一致を確かめる。

`edit_to_exit_ms` はビルド開始から短い検証プログラムの終了までを含む。実装変更の中央値 3 秒以内を暫定目標とする。PCH はプロジェクト規模やコンパイラで効果が異なるため両方を比較する。元のプロジェクトとそのビルド成果物は変更しない。

従来の単一ファイル、複数モジュール、Vulkan の計測には `tools/benchmarks/measure.py` を使用する。

## LTO と PGO

以下はプロジェクトの C++ バックエンド向けの設定。通常ビルドでは明示的な LTO と PGO は無効。`KIRX_LTO=1` で LTO を選択する。

```sh
CXX=g++ KIRX_LTO=1 kirx build --release
CXX=clang++ KIRX_LTO=1 kirx build --release
```

Clang の LTO は Linux では lld が必要。GCC は対応する GCC のリンカープラグインを使用する。Windows の MinGW や macOS では利用するツールチェーンに必要なランタイムとリンカーを用意する。

GCC のプロファイル収集と適用例。プロジェクトのルートから実行し、`game` はパッケージ名に置き換える。

```sh
CXX=g++ KIRX_PGO=generate kirx build --release
./target/release/game
CXX=g++ KIRX_PGO=use kirx build --release
```

Clang では収集後に同じ LLVM バージョンの `llvm-profdata` で統合する。

```sh
CXX=clang++ KIRX_PGO=generate kirx build --release
./target/release/game
llvm-profdata merge -output=target/kirx-pgo/default.profdata target/kirx-pgo/*.profraw
CXX=clang++ KIRX_PGO=use kirx build --release
```

プロファイルは `target/kirx-pgo` に保存する。構成変更で破棄される CMake の作業ディレクトリとは分離している。コンパイラ、ソース、学習内容を変更したときは別の作業コピーで収集からやり直す。同じパスのプロファイルを差し替えて再適用する際は、いったん通常の Release に戻してから `use` で再構成する。

比較する構成は通常 Release、LTO、PGO、LTO と PGO の併用。学習用実行を性能比較には含めない。`KIRX_BUILD_TIMING=1` でビルド段階の時間を記録し、`target/release/cmake/.ninja_log` の実行ファイル生成行からリンク時間を取得する。各構成で実行ファイルのバイト数と同一入力の実行時間の中央値を記録する。

## CPU とメモリのプロファイル

すべての翻訳単位に `-DKIRX_PROFILE=1` を指定する。既定では記録コードが無効になる。C++ のゲームループや相互運用ヘッダから使用できる。

```cpp
#include <kirx/profile.hpp>

void update_frame(std::uint64_t frame) {
    namespace profile = kirx::rt::profile;
    profile::begin_frame(frame);
    {
        profile::Scope scope{"update"};
        // 更新処理
    }
}
```

ワーカーの処理にも `Scope` を置く。区間名にはスコープ終了まで有効な文字列を渡す。フレームの終了後に `kirx::rt::profile::save_csv("frames.csv")` を呼ぶと CSV に出力する。成功後はイベントを消費する。ファイル名を変えれば複数の区間を保存できる。

CSV にはフレーム番号、スレッド識別子、区間名、開始時刻と所要時間のナノ秒値、確保・解放サイズ、生存バイト数、フレーム内ピーク、記録できなかったイベント数が入る。表計算ソフトや Python の csv モジュールで閲覧できる。メモリは KIRX の `Allocator` を通る要求を記録する。カスタムメモリ資源の内部確保や直接の `new`、GPU メモリは別途測定する。COW は List、Map、Set の分離で複製された要素本体を数える。

記録バッファは固定長 32768 件。超過時は新しい記録を破棄して `dropped` を増やす。短い区間で保存し、記録漏れの有無を確認する。ファイル出力時間は実行時間の測定区間に入れない。

```sh
python3 tools/benchmarks/profile.py
```

この検査は計測有効・無効時の所要時間、実行ファイルサイズ、スレッド別記録、ピーク、確保・解放の対応を確認する。

## GPU デバッグ

Vulkan の補助 API は `lib/gfx/src/gfx_debug.hpp` にある。volk の初期化後、インスタンス作成前に拡張とレイヤーを設定する。既存のウィンドウ用拡張を配列に残す。

```cpp
std::vector<const char*> layers;
kirx_gfx_debug::Options options{.labels = true, .validation = true};
VkResult result = kirx_gfx_debug::configure(options, extensions, layers);
if (result != VK_SUCCESS) { return result; }
info.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
info.ppEnabledExtensionNames = extensions.data();
info.enabledLayerCount = static_cast<std::uint32_t>(layers.size());
info.ppEnabledLayerNames = layers.data();
```

デバイス作成後にデバッグ関数を解決する。記録中のコマンドバッファで描画区間を囲む。

```cpp
kirx_gfx_debug::Debug debug{device, options.labels};
if (debug.available()) {
    debug.name(VK_OBJECT_TYPE_PIPELINE, pipeline, "Triangle pipeline");
}
{
    kirx_gfx_debug::Debug::Event event{debug, commands, "Triangle pass"};
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdDraw(commands, 3, 1, 0, 0);
}
```

RenderDoc で実行ファイルとプロジェクトの作業ディレクトリを指定し、フレームをキャプチャする。Event Browser の `Triangle pass` を開き、Draw の Pipeline State とリソース名を確認する。検証レイヤーがない場合は Vulkan SDK の導入を確認するか、`validation` だけを無効にする。

DX12 は `lib/dx/src/kirx_dx_debug.hpp` を使う。Windows の Graphics Tools を導入し、デバイスを作る前に `kirx_dx_debug::enable(true)` の HRESULT を検査する。

```cpp
kirx_dx_debug::name(backbuffer, L"Frame backbuffer");
{
    kirx_dx_debug::Event event{commands, "Triangle pass"};
    commands->DrawInstanced(3, 1, 0, 0);
}
```

PIX の GPU Capture で対象のフレームを取得し、イベント一覧の `Triangle pass` とバックバッファを確認する。これらの補助 API は C++ 相互運用側で明示的に使用する。通常の描画経路ではデバッグレイヤーを自動で有効にしない。

## 開発時のホットリロード

`examples/gfx/triangle` のプロジェクトディレクトリでシェーダーを準備し、次のように実行する。

```sh
sh shaders/build.sh
KIRX_HOT_RELOAD=1 kirx run
```

シェーダーを再コンパイルするか、`background.rgb` の内容を `dark`、`blue`、`light` のいずれかに変える。250 ms 間隔で更新時刻を確認し、連続する確認で状態が安定したときに候補を作る。背景、両シェーダー、パイプラインがすべて正常な場合に交換する。エラー時は直前の描画状態を保持する。失敗したファイルを修正すると次の変更を検出する。

KIRX の実行コードと型定義の差し替えには対応していない。コード変更時は増分ビルドと再起動を行う。プロセスをまたぐ状態は必要なゲームデータを明示的に保存して復元する。GPU ハンドル、ポインタ、コールバックは再作成する。

反復検証では背景の正常値と不正値、シェーダーの正常版と破損版を交互に更新し、100 回以上の交換後も描画が継続することを確認する。デバッグビルドの終了時にリーク警告を確認し、Vulkan の検証レイヤーで破棄漏れと使用中のオブジェクトの破棄を調べる。OS の常駐メモリと GPU の使用量についてもウォームアップ後に継続的な増加がないことを確認する。
