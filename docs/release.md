# リリースの手順

リリースはメンテナが手で行う。タグを push すると外から見えるので、確認してから行う。

## 1. 準備（リリースのブランチで）

- [ ] `CMakeLists.txt` の `project(... VERSION x.y.z)` と `vcpkg.json` の `version-semver` を上げる
- [ ] `CHANGELOG.md` の「未リリース」を日付に書き換える
- [ ] ドキュメント（README、入門ガイド、言語リファレンス）が今の動作と合っているか見る

## 2. 確認

```sh
cmake --preset release && cmake --build --preset release && ctest --preset release
cmake --preset debug && cmake --build --preset debug && ctest --preset debug
CXX=g++ ctest --preset debug -L snapshot      # 別のコンパイラでもスナップショットを通す
kirx fmt --check $(git ls-files 'tests/cases/*.kirx' | grep -v error_)
```

- [ ] CI（GitHub Actions）がすべて通っている
- [ ] `cmake --install build/release --prefix /tmp/kirx-x.y.z` で入れた kirx で、入門ガイドの例が動く
- [ ] `editors/vscode/package.json` の `version` を上げ、`npm ci && npm run package` で `kirx.vsix` を作る。VS Code に入れて、色付け・波線・整形・ホバー・定義へ移動・参照・リネーム・補完・アウトラインを手で確かめる
- [ ] `editors/tree-sitter-kirx/package.json` と `tree-sitter.json` の `version` を上げる。構文を変えたなら、文法と `queries/`・`editors/helix/queries` を合わせてある

### インストーラーの回帰テスト（#187・#188）

Linux・macOS・Windows（MSYS2 UCRT64）の CI で `Test clean install and kirx update` の結果を確認する。手元ではリポジトリのルートで `sh tests/cli/install_upgrade.sh` を実行する。ビルドツールは先に用意する。テストは HEAD の内容から一時リポジトリを作り、ホームと導入先を隔離する。テスト用の版は公開しない。

- macOS では `VCPKG_ROOT` を外し、マニフェストが指定する版を使う。#187 の報告には依存パッケージの詳細ログがないため、報告環境で再発する場合は `vcpkg-manifest-install.log` と Xcode・OS の版を記録する。
- 新規導入、`update --check`（版の維持）、安定版への更新（RC は除外）、再度の更新で、それぞれ導入先のコマンドからサンプルを実行する。Windows では更新中の実行ファイルの置き換えもこの手順で検証する。

## 3. 公開

```sh
git tag -a vx.y.z -m "kirx vx.y.z"
git push origin vx.y.z
gh release create vx.y.z --title "kirx vx.y.z" --notes-file <CHANGELOG の該当部分> editors/vscode/kirx.vsix
```

- [ ] VS Code 拡張を Marketplace に公開する: Actions の「Publish VS Code extension」を、今のタグを選んで動かす（Secrets の `VSCE_PAT` が要る）
- [ ] マイルストーンを閉じる
