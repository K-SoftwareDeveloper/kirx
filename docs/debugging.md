# デバッガで kirx のプログラムを調べる

kirx は生成した C++ に `#line` で元の `.kirx` のファイルと行を書き込む。gdb や lldb では `.kirx` の行でブレークポイントを置き、ステップ実行できる。

## ビルド

通常のデバッグビルドは `-g -O0` でコンパイルする。

```sh
kirx build
kirx build prog.kirx
```

プロジェクトの実行ファイルは `target/debug/<名前>`、単一ファイルは `./prog` に生成される。

## 最適化を維持したデバッグ

C++ バックエンドの Release ビルドでシンボルを残すには、コンパイルオプションに `-g` を加える。

```sh
KIRX_CXXFLAGS="-g -fno-omit-frame-pointer" kirx build --release
KIRX_CXXFLAGS="-g -fno-omit-frame-pointer" kirx build --release prog.kirx -o prog
```

プロジェクトでは `KIRX_RELEASE_DEBUG=1` でも同じ指定を追加できる。

```sh
KIRX_RELEASE_DEBUG=1 kirx build --release
```

通常の Release の最適化と `NDEBUG` は維持する。ビルド後にシンボルを除去するとソース行を追えなくなる。macOS では生成された `.dSYM` も実行ファイルと一緒に保管する。

最適化により、使われない変数が消えたり、複数行が一命令になったり、インライン展開で呼び出し元の表示が変わったりする。ブレークポイントが近くの実行可能な行に移動する場合もある。変数の値と行単位の実行順序を厳密に調べる場合は通常のデバッグビルドを使う。

## VS Code

Microsoft C/C++ 拡張と gdb を用いる場合は `.vscode/launch.json` を次のように設定する。`game` は `kirx.toml` のパッケージ名に合わせる。Windows の実行ファイルには `.exe` を付ける。

```json
{
  "version": "0.2.0",
  "configurations": [
    {
      "name": "KIRX Release Debug",
      "type": "cppdbg",
      "request": "launch",
      "program": "${workspaceFolder}/target/release/game",
      "cwd": "${workspaceFolder}",
      "MIMode": "gdb",
      "stopAtEntry": false,
      "environment": [{"name": "KIRX_PANIC", "value": "abort"}]
    }
  ]
}
```

CodeLLDB を使う場合は `type` に `lldb` を指定し、`MIMode` を外す。拡張が `.kirx` のブレークポイントを許可しない場合は VS Code の `debug.allowBreakpointsEverywhere` を有効にする。

確認時は引数を受け取る関数の計算行にブレークポイントを置く。停止したらコールスタックで呼び出し元の `.kirx` を開き、変数ビューで引数を確認する。最適化で消えた変数は通常のデバッグビルドでもう一度確認する。

## gdb

```sh
gdb ./prog
(gdb) break prog.kirx:3
(gdb) run
(gdb) bt
(gdb) next
(gdb) info locals
```

## lldb

```sh
lldb ./prog
(lldb) breakpoint set --file prog.kirx --line 3
(lldb) run
(lldb) bt
(lldb) frame variable
```

## C++ での名前

| kirx | C++ の名前 | 例 |
|---|---|---|
| トップレベルの関数 | `ks::f_<名前>`（入口以外のモジュールには識別子が付く） | `ks::f_square`、`ks::f_3geo3vec_dot` |
| 引数・ローカル変数 | `v<番号>_<名前>` | `v0_x`、`v1_total` |
| struct / class のフィールド | `m_<名前>` | `p.m_x` |

関数名でブレークポイントを置くときは `break ks::f_square` と書く。変数を読むときは `print v0_x` のように C++ の名前を使う。

## panic で止める

panic は通常、メッセージと `.kirx` の位置を出し、終了コード 101 で終わる。`KIRX_PANIC=abort` を設定すると `std::abort()` で停止するため、バックトレースやコアダンプを確認できる。

```sh
KIRX_PANIC=abort gdb -ex run -ex bt ./prog
```

`break kirx::rt::panic` でも止められる。

## 自動テストの範囲

`tests/cli/debugger.cmake` は gdb と lldb がある環境で通常のデバッグビルドを検査する。`.kirx` のブレークポイント、バックトレース、変数の値を検査する。VS Code の操作と最適化時の表示は別途確認する。
