# Result・省略可能型からの値の取り出し（#218）

## 計測対象

フレームごとに受け取る `Result<List<int>, string>` と `List<int>?` からリストを取り出し、先頭の値を書き換える処理を測る。

既存の生成コードでは、最後に使用する引数から値を取り出す場合にもリストのバッファを共有する。直後の書き込みで Copy-on-Write が発生し、元のリストが使われなくても全要素を複製する。

一時ビルドでは、最終使用と判定できるコピー可能な値を移動し、ランタイムの右辺値用オーバーロードで中身を取り出した。

## 計測条件

- Linux、AMD Ryzen 5 8645HS
- Clang 23.1.5、C++23、`-O2 -DNDEBUG`
- 1リストあたり1,024個の `int`
- Result と省略可能型をそれぞれ20,000回処理
- リストの構築と破棄を計測時間に含める
- ウォームアップ後に変更前後の実行順を交互に入れ替え、各11回の中央値を採用

## 実測結果

変更後の値は一時ビルドで取得した。通常のビルドへの統合後にも同じ条件で確認する。

| 指標 | 変更前 | 最適化した一時ビルド |
|---|---:|---:|
| 処理時間の中央値 | 8,179,655 ns | 5,325,131 ns |
| リストの COW 回数 | 40,000 | 0 |
| リストの COW バイト数 | 163,840,000 | 0 |
| 参照カウント加算 | 40,000 | 0 |
| 参照カウント解放 | 120,000 | 40,000 |
| 書き込み前のバッファ共有 | 40,000 | 0 |
| 書き込み時のバッファ分離 | 40,000 | 0 |
| 実行ファイルのサイズ | 29,136 B | 29,136 B |
| チェックサム | 440,940,000 | 440,940,000 |

この処理では約34.9%の時間短縮を確認した。ゲーム全体のフレーム時間に対する改善率は別途測定する。

## 再計測

リポジトリのルートで実行する。生成先にはまだ存在しないディレクトリを指定する。

```sh
build/debug/compiler/kirx export-cpp tools/benchmarks/result_extraction.kirx -o build/result-extraction-gen
clang++ -std=c++23 -O2 -DNDEBUG -Iruntime/include -Ibuild/result-extraction-gen tools/benchmarks/result_extraction.cpp build/result-extraction-gen/main.cpp -o build/result-extraction
build/result-extraction
```

標準出力は、経過時間（ns）、チェックサム、COW 回数、COW バイト数の順。チェックサムが一致しない場合は終了コード1を返す。

```sh
python3 -c 'import statistics, subprocess; exe = "build/result-extraction"; subprocess.check_output([exe]); rows = [list(map(int, subprocess.check_output([exe], text=True).split())) for _ in range(11)]; print("median_ns", statistics.median(r[0] for r in rows)); print("checksum copies bytes", sorted(set(tuple(r[1:]) for r in rows)))'
```

変更前後を比較するときは、それぞれ対応するコンパイラとランタイムヘッダを使う。両方の実行ファイルを用意して交互に実行する。

## 参照カウントの計測方法

速度の計測とは別に、libstdc++ の前処理済みコードにある `_M_add_ref_copy` と `_M_release` の入口にカウンタを追加した計測用実行ファイルを使用した。通常のベンチマークにはこの計装を含めない。

省略可能型だけを40,000回処理する縮小試験でも、解放操作の内訳を確認した。

| 解放の発生箇所 | 変更前 | 最適化後 |
|---|---:|---:|
| 値の取り出し | 0 | 0 |
| 書き込み | 40,000 | 0 |
| スコープ終了時 | 80,000 | 40,000 |

変更前の解放回数には、元のバッファ、COW で生成したバッファ、コピーによる追加の所有者が含まれる。最初の計測で想定していた80,000回は追加の所有者を含めていなかったため、縮小試験で120,000回になることを確認した。

## 回帰テスト

`tests/cases/move_result.kirx` で取り出した値の内容、再使用する元の値の保持、参照引数の保持、既定値の評価、デストラクタの実行順を確認する。

一時ビルドでは `move_result`、`unwrap`、`move_last_use`、`cow_stats`、`result`、`optionals`、`defer`、`evaluation_order` の8件が成功した。最終使用した6種類の取り出しに伴う COW が0回になることも確認した。
