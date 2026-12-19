#!/bin/sh
# 公開タグやユーザーのインストール先を使わず、実際の kirx update を通す。
set -eu
work=$(mktemp -d)
case $(uname -s) in
    MINGW*|MSYS*) work=$(cygpath -m "$work") ;;
    Darwin) unset VCPKG_ROOT ;;
esac
trap 'rm -rf "$work"' EXIT
export KIRX_HOME="$work/home" KIRX_REPO="$work/repo"
prefix=$work/prefix
kirx=$prefix/bin/kirx
mkdir "$KIRX_REPO"
git archive HEAD | tar -xf - -C "$KIRX_REPO"
cd "$KIRX_REPO"
git init -q
git config user.name kirx
git config user.email kirx@example.invalid
git add -f .
git commit -qm initial
version=$(awk '/^    VERSION / {print $2; exit}' CMakeLists.txt)
git tag "v$version"
cd "$work"
echo 'void main() { println("installed"); }' > hello.kirx

verify_install() {
    actual=$("$kirx" --version)
    echo "Installed: $actual (expected kirx $1)"
    test "$actual" = "kirx $1"
    test "$("$kirx" run hello.kirx)" = installed
}

sh "$KIRX_REPO/install.sh" --version "v$version" --prefix "$prefix" --minimal --no-modify-path --yes
verify_install "$version"
if [ "$(uname -s)" = Darwin ]; then
    baseline=$(jq -r '."builtin-baseline"' "$KIRX_REPO/vcpkg.json")
    test "$(git -C "$KIRX_HOME/tools/vcpkg-$baseline" rev-parse HEAD)" = "$baseline"
fi

# 同じソースの版だけ上げる。スクリプトにも差分を入れて再実行経路を通す。
cd "$KIRX_REPO"
sed 's/^    VERSION .*/    VERSION 99.0.0/' CMakeLists.txt > next
mv next CMakeLists.txt
echo '# upgrade test' >> install.sh
git commit -qam upgrade
git tag v99.0.0
git tag v99.0.1-rc
cd "$work"
"$kirx" update --check
test "$("$kirx" --version)" = "kirx $version"
"$kirx" update --yes
verify_install 99.0.0
cmp "$KIRX_REPO/install.sh" "$prefix/share/kirx/install.sh"
"$kirx" update --yes
verify_install 99.0.0
