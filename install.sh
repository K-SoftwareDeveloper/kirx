#!/bin/sh
# kirx のセットアップと更新。
#
# 初めて入れるとき（kirx に要るもの: C++ コンパイラ・CMake・Ninja・git・vcpkg など も入れる）:
#
#   curl -fsSL https://raw.githubusercontent.com/K-SoftwareDeveloper/kirx/main/install.sh | sh
#
# 更新は `kirx update`（このスクリプトを --update 付きで呼ぶ）。オプションは --help。
#
# 入れる場所:
#   <prefix>/bin/kirx, <prefix>/share/kirx/       prefix は --prefix（既定は ~/.local）
#   ~/.kirx/src       kirx のソース（git の clone）
#   ~/.kirx/build     kirx のビルド
#   ~/.kirx/vcpkg     vcpkg（環境変数 VCPKG_ROOT があればそちらを使う）
#   ~/.kirx/tools     補助ツール（Linux の CMake、macOS の kirx 本体ビルド専用 vcpkg）
#   ~/.kirx/env       PATH などを設定するシェルのスクリプト（必要なときだけ ~/.bashrc などから読む）
# ~/.kirx は環境変数 KIRX_HOME で変えられる。
#
# 全体を main という関数にして、最後の行で呼ぶ。`curl | sh` でダウンロードが途中で切れても、
# 途中までのスクリプトが実行されないようにするため。
set -eu

main() {

OFFICIAL_REPO=https://github.com/K-SoftwareDeveloper/kirx.git
REPO_URL=${KIRX_REPO:-$OFFICIAL_REPO}
# v0.3.2 以前のタグは改名前で、kirsch をインストールする。
LAST_KIRSCH_TAG=v0.3.2
VCPKG_URL=https://github.com/microsoft/vcpkg.git
KIRX_HOME=${KIRX_HOME:-$HOME/.kirx}

# kirx のビルドと、kirx が生成した C++ のコンパイルに要る版
CMAKE_MIN=3.25
GCC_MIN=14
CLANG_MIN=19
# Xcode の Apple Clang（17 は Xcode 16.3。LLVM 19 にあたる）
APPLE_CLANG_MIN=17
# パッケージマネージャーの CMake が古いときに入れる版と、その SHA-256（Kitware の
# cmake-<版>-SHA-256.txt の値。ダウンロードしたものを確かめる）
CMAKE_DOWNLOAD=3.31.6
CMAKE_SHA256_X86_64=5a1133ff103c71eb5120e2cc3de922733e7d8a26a98ae716397e8676adb367bf
CMAKE_SHA256_AARCH64=b4cc788d63112b2749b40627e719eb5d3b8ed8f00c36d77189f4019cfe64bc9e

prefix=$HOME/.local
mode=install
check_only=0
assume_yes=0
force=0
modify_path=1
extras=1
version=""
source_dir=""
current=""

usage() {
    cat <<'EOF'
Set up (first time) and update kirx

Usage: install.sh [options]

  --prefix <dir>      Where to install kirx (default: ~/.local)
  --version <ver>     Version to install (a kirx release tag or main)
                      Default: latest kirx release, or main before the first release
  --source <dir>      Build kirx from this directory instead of downloading the source
  --minimal           Skip optional packages (GLFW, Vulkan drivers, libclang)
  --no-modify-path    Do not edit ~/.bashrc and similar files
  -y, --yes           Install packages without asking
  --force             Rebuild even if the version is the same
  --check             Install nothing; only show available updates and missing tools
  --update            Run as an update (used by kirx update)
  --current <ver>     The current kirx version (passed by kirx update)
  -h, --help          Show this help

Environment: KIRX_HOME (default: ~/.kirx), VCPKG_ROOT, CXX, KIRX_REPO (the repository to download from)
EOF
}

say() {
    printf '==> %s\n' "$*"
}

warn() {
    printf 'warning: %s\n' "$*" >&2
}

die() {
    printf 'error: %s\n' "$*" >&2
    exit 1
}

need_value() {
    [ $# -ge 2 ] || die "$1 needs a value"
}

while [ $# -gt 0 ]; do
    case $1 in
    --prefix)
        need_value "$@"
        prefix=$2
        shift
        ;;
    --version)
        need_value "$@"
        version=$2
        shift
        ;;
    --source)
        need_value "$@"
        source_dir=$2
        shift
        ;;
    --current)
        need_value "$@"
        current=$2
        shift
        ;;
    --minimal) extras=0 ;;
    --no-modify-path) modify_path=0 ;;
    -y | --yes) assume_yes=1 ;;
    --force) force=1 ;;
    --check) check_only=1 ;;
    --update) mode=update ;;
    -h | --help)
        usage
        exit 0
        ;;
    *) die "unknown option: $1 (see --help)" ;;
    esac
    shift
done

[ -n "${HOME:-}" ] || die "the HOME environment variable is not set"
# Windows では MSYS2 の UCRT64 / CLANG64 のシェルで動かす（docs/tech-stack.md §6）
case $(uname -s) in
Linux) os=linux ;;
Darwin) os=macos ;;
MINGW* | MSYS* | CYGWIN*)
    os=windows
    [ -n "${MINGW_PACKAGE_PREFIX:-}" ] ||
        die "on Windows, run this in the MSYS2 UCRT64 (or CLANG64) shell, not the MSYS shell"
    ;;
*) die "unsupported OS: $(uname -s) (Linux, macOS, and Windows with MSYS2 are supported)" ;;
esac

# ---- 小さな道具 ----

have() {
    command -v "$1" >/dev/null 2>&1
}

# a >= b（版の比較。sort -V を使う）
version_ge() {
    [ "$(printf '%s\n%s\n' "$2" "$1" | sort -V | head -n 1)" = "$2" ]
}

# 確かめる。--yes か、端末がないとき（--check 以外）は進める。
confirm() {
    if [ "$assume_yes" -eq 1 ]; then
        return 0
    fi
    if ! (: </dev/tty) 2>/dev/null; then
        die "no terminal to ask for confirmation; run with --yes"
    fi
    printf '%s [Y/n] ' "$1"
    read -r answer </dev/tty || answer=n
    case $answer in
    '' | y | Y | yes | YES) return 0 ;;
    *) return 1 ;;
    esac
}

# root でなければ sudo を付けて実行する（Homebrew と MSYS2 は自分の権限で入れる）
as_root() {
    if [ "$os" != linux ]; then
        "$@"
        return
    fi
    if [ "$(id -u)" -eq 0 ]; then
        "$@"
    elif have sudo; then
        sudo "$@"
    else
        die "root privileges are needed (sudo not found): $*"
    fi
}

# ---- パッケージマネージャー ----

pm=""
if [ "$os" = macos ]; then
    have brew && pm=brew
elif [ "$os" = windows ]; then
    pm=msys2
elif have pacman; then
    pm=pacman
elif have apt-get; then
    pm=apt
elif have dnf; then
    pm=dnf
elif have zypper; then
    pm=zypper
fi

# 役目（compiler など）ごとのパッケージの名前
packages_for() {
    # MSYS2 の MinGW-w64 のパッケージの名前の先頭（mingw-w64-ucrt-x86_64 など）
    mp=${MINGW_PACKAGE_PREFIX:-}
    case $pm:$1 in
    brew:base) echo "git pkg-config ninja cmake" ;;
    brew:gcc) echo "llvm" ;;
    brew:clang) echo "llvm" ;;
    brew:cmake) echo "cmake" ;;
    brew:extras) echo "glfw vulkan-loader molten-vk llvm" ;;
    msys2:base) echo "git curl zip unzip tar $mp-pkgconf $mp-ninja $mp-cmake" ;;
    # Windows の既定は Clang（どんな文字のパスも扱える。GCC は ANSI のコードページで扱う）と
    # lld。GCC は vcpkg が MinGW のライブラリをビルドするのに使う
    msys2:gcc) echo "$mp-clang $mp-lld $mp-gcc" ;;
    msys2:clang) echo "$mp-clang $mp-lld" ;;
    msys2:cmake) echo "$mp-cmake" ;;
    msys2:extras) echo "$mp-glfw $mp-vulkan-loader $mp-clang" ;;
    pacman:base) echo "git curl zip unzip tar pkgconf ninja cmake" ;;
    pacman:gcc) echo "gcc" ;;
    pacman:clang) echo "clang" ;;
    pacman:cmake) echo "cmake" ;;
    pacman:extras) echo "glfw vulkan-icd-loader clang" ;;
    apt:base) echo "git curl zip unzip tar pkg-config ninja-build cmake build-essential" ;;
    apt:gcc) echo "g++-$GCC_MIN" ;;
    apt:clang) echo "clang-$CLANG_MIN" ;;
    apt:cmake) echo "cmake" ;;
    apt:extras) echo "libglfw3-dev libvulkan1 mesa-vulkan-drivers libclang-$CLANG_MIN-dev" ;;
    dnf:base) echo "git curl zip unzip tar pkgconf-pkg-config ninja-build cmake gcc-c++ perl" ;;
    dnf:gcc) echo "gcc-c++" ;;
    dnf:clang) echo "clang" ;;
    dnf:cmake) echo "cmake" ;;
    dnf:extras) echo "glfw-devel vulkan-loader mesa-vulkan-drivers clang-devel" ;;
    zypper:base) echo "git curl zip unzip tar pkg-config ninja cmake gcc-c++" ;;
    zypper:gcc) echo "gcc$GCC_MIN-c++" ;;
    zypper:clang) echo "clang$CLANG_MIN" ;;
    zypper:cmake) echo "cmake" ;;
    zypper:extras) echo "libglfw-devel libvulkan1 Mesa-vulkan-device clang$CLANG_MIN-devel" ;;
    *) echo "" ;;
    esac
}

apt_updated=0

# パッケージを入れる（あれば新しくする）。入れられなければ 1 を返す。
pm_install() {
    [ $# -gt 0 ] || return 0
    case $pm in
    brew) brew install "$@" ;;
    msys2) pacman -S --needed --noconfirm "$@" ;;
    pacman) as_root pacman -S --needed --noconfirm "$@" ;;
    apt)
        if [ "$apt_updated" -eq 0 ]; then
            as_root env DEBIAN_FRONTEND=noninteractive apt-get update -q || return 1
            apt_updated=1
        fi
        as_root env DEBIAN_FRONTEND=noninteractive apt-get install -y -q "$@"
        ;;
    dnf) as_root dnf install -y "$@" ;;
    zypper) as_root zypper --non-interactive install "$@" ;;
    *) return 1 ;;
    esac
}

# パッケージを 1 つずつ入れる（ないパッケージがあっても、ほかは入れる）。
pm_install_each() {
    for package in "$@"; do
        pm_install "$package" || warn "could not install $package"
    done
}

# ---- 道具を調べる ----

# コンパイラの主な版（14 など）
compiler_major() {
    "$1" -dumpversion 2>/dev/null | cut -d. -f1
}

compiler_kind() {
    first_line=$("$1" --version 2>/dev/null | head -n 1)
    case $first_line in
    *"Apple clang"*) echo apple-clang ;;
    *clang*) echo clang ;;
    *) echo gcc ;;
    esac
}

compiler_ok() {
    have "$1" || return 1
    major=$(compiler_major "$1")
    [ -n "$major" ] || return 1
    case $(compiler_kind "$1") in
    apple-clang) [ "$major" -ge "$APPLE_CLANG_MIN" ] ;;
    clang) [ "$major" -ge "$CLANG_MIN" ] ;;
    *) [ "$major" -ge "$GCC_MIN" ] ;;
    esac
}

# 使える C++ コンパイラを探す（CXX → clang++ → g++ → 版付きの名前 → Homebrew の llvm）
find_cxx() {
    for candidate in ${CXX:-} clang++ g++ clang++-21 clang++-20 clang++-19 g++-16 g++-15 g++-14 \
        /opt/homebrew/opt/llvm/bin/clang++ /usr/local/opt/llvm/bin/clang++; do
        if compiler_ok "$candidate"; then
            echo "$candidate"
            return 0
        fi
    done
    return 1
}

# kirx が CXX なしで選ぶコンパイラ（compiler/driver/toolchain.cpp の find_cxx と同じ順）
default_cxx() {
    for candidate in clang++ g++ c++; do
        if have "$candidate"; then
            echo "$candidate"
            return 0
        fi
    done
    return 1
}

# C++ コンパイラに合う C コンパイラ（vcpkg のライブラリのビルドに使う）
c_compiler_for() {
    case $1 in
    *clang++*) printf '%s\n' "$1" | sed 's/clang++/clang/' ;;
    *g++*) printf '%s\n' "$1" | sed 's/g++/gcc/' ;;
    *) echo cc ;;
    esac
}

find_cmake() {
    for candidate in "$KIRX_HOME/bin/cmake" cmake; do
        if have "$candidate"; then
            found=$("$candidate" --version 2>/dev/null | head -n 1 | sed 's/[^0-9.]*//')
            if [ -n "$found" ] && version_ge "$found" "$CMAKE_MIN"; then
                echo "$candidate"
                return 0
            fi
        fi
    done
    return 1
}

cmake_version() {
    "$1" --version 2>/dev/null | head -n 1 | sed 's/[^0-9.]*//'
}

missing_base() {
    for tool in git curl zip unzip tar pkg-config ninja; do
        have "$tool" || printf '%s ' "$tool"
    done
}

# 足りないものを表示する（--check）。足りなければ 1 を返す。
report_tools() {
    ok=0
    if cxx=$(find_cxx); then
        say "C++ compiler: $cxx ($(compiler_kind "$cxx") $(compiler_major "$cxx"))"
    else
        say "C++ compiler: missing (needs Clang $CLANG_MIN+ or GCC $GCC_MIN+)"
        ok=1
    fi
    if cmake=$(find_cmake); then
        say "CMake: $(cmake_version "$cmake")"
    else
        say "CMake: missing (needs $CMAKE_MIN+)"
        ok=1
    fi
    missing=$(missing_base)
    if [ -n "$missing" ]; then
        say "also missing: $missing"
        ok=1
    fi
    if [ "$os" = macos ] && [ -z "${VCPKG_ROOT:-}" ]; then
        say "vcpkg: selected from the kirx manifest at build time"
    elif ! vcpkg_ready "$(vcpkg_root)"; then
        say "vcpkg: not installed yet (will be installed in $(vcpkg_root))"
    fi
    return "$ok"
}

# ---- 道具を入れる ----

download_cmake() {
    # macOS（Homebrew）と MSYS2 の CMake は新しいので、Kitware のものを入れるのは Linux だけ
    [ "$os" = linux ] || die "could not install CMake $CMAKE_MIN+ (install it with $pm)"
    arch=$(uname -m)
    case $arch in
    x86_64) expected=$CMAKE_SHA256_X86_64 ;;
    aarch64) expected=$CMAKE_SHA256_AARCH64 ;;
    *) die "cannot install CMake $CMAKE_MIN+ (install CMake for $arch yourself)" ;;
    esac
    have sha256sum || die "sha256sum not found (cannot verify the downloaded CMake)"
    name=cmake-$CMAKE_DOWNLOAD-linux-$arch
    say "installing CMake $CMAKE_DOWNLOAD in $KIRX_HOME/tools"
    mkdir -p "$KIRX_HOME/tools" "$KIRX_HOME/bin"
    archive=$KIRX_HOME/tools/$name.tar.gz
    curl -fsSL --proto '=https' --tlsv1.2 -o "$archive" \
        "https://github.com/Kitware/CMake/releases/download/v$CMAKE_DOWNLOAD/$name.tar.gz"
    actual=$(sha256sum "$archive" | cut -d ' ' -f 1)
    if [ "$actual" != "$expected" ]; then
        rm -f "$archive"
        die "SHA-256 of the downloaded CMake does not match ($actual)"
    fi
    tar -xzf "$archive" -C "$KIRX_HOME/tools"
    rm -f "$archive"
    for tool in cmake ctest cpack; do
        ln -sf "$KIRX_HOME/tools/$name/bin/$tool" "$KIRX_HOME/bin/$tool"
    done
}

ensure_tools() {
    to_install=""
    missing=$(missing_base)
    if [ -n "$missing" ]; then
        to_install=$(packages_for base)
    fi
    if ! find_cxx >/dev/null; then
        to_install="$to_install $(packages_for gcc)"
    elif [ "$os" = windows ] && [ "$mode" = install ] &&
        { ! have clang++ || ! have ld.lld || ! have gcc; }; then
        # Windows の既定は Clang（GCC だけのときにも、初めて入れるときに入れる）
        to_install="$to_install $(packages_for gcc)"
    fi
    if ! find_cmake >/dev/null; then
        to_install="$to_install $(packages_for cmake)"
    fi
    # なくてもよいものは、初めて入れるときだけ入れる（--minimal で入れなかった人に、更新の
    # たびに聞かないように）
    if [ "$extras" -eq 1 ] && [ "$mode" = install ]; then
        if ! pkg-config --exists glfw3 2>/dev/null || ! have clang; then
            to_install="$to_install $(packages_for extras)"
        fi
    fi
    # 重複を除く（空白だけなら空になる）
    # shellcheck disable=SC2086
    to_install=$(printf '%s\n' $to_install | awk 'NF && !seen[$0]++' | tr '\n' ' ')
    to_install=${to_install% }

    if [ -n "$to_install" ]; then
        if [ -z "$pm" ]; then
            [ "$os" != macos ] || die "Homebrew (https://brew.sh) not found. Install it, or install these yourself: Clang $CLANG_MIN+ (or Xcode 16.3+), CMake $CMAKE_MIN+, Ninja, git, pkg-config"
            die "no package manager (pacman, apt, dnf, zypper) found. Install these yourself: a C++ compiler (Clang $CLANG_MIN+ or GCC $GCC_MIN+), CMake $CMAKE_MIN+, Ninja, git, curl, zip, unzip, tar, pkg-config"
        fi
        say "installing these packages ($pm): $to_install"
        confirm "Continue?" || die "cancelled"
        # まとめて入れる。失敗したら（ないパッケージがあるなど）1 つずつ
        # shellcheck disable=SC2086
        pm_install $to_install || pm_install_each $to_install
    fi

    # ディストリビューションの既定の版が古いとき
    if ! find_cxx >/dev/null; then
        # shellcheck disable=SC2046
        pm_install_each $(packages_for clang)
    fi
    find_cxx >/dev/null ||
        die "could not install Clang $CLANG_MIN+ or GCC $GCC_MIN+. Install one yourself, set CXX to it, and run again"
    if ! find_cmake >/dev/null; then
        download_cmake
    fi
    find_cmake >/dev/null || die "could not install CMake $CMAKE_MIN+"
    missing=$(missing_base)
    [ -z "$missing" ] || die "could not install: $missing"
}

# ---- vcpkg ----

# vcpkg の実行ファイルができていれば true（Windows では vcpkg.exe）
vcpkg_ready() {
    [ -x "$1/vcpkg" ] || [ -x "$1/vcpkg.exe" ]
}

vcpkg_root() {
    if [ -n "${VCPKG_ROOT:-}" ]; then
        echo "$VCPKG_ROOT"
    else
        echo "$KIRX_HOME/vcpkg"
    fi
}

# macOS では CI と同じ vcpkg を使う。プロジェクト用の clone は切り替えない。
prepare_macos_vcpkg() {
    baseline=$(sed -n 's/.*"builtin-baseline"[[:space:]]*:[[:space:]]*"\([0-9a-f]*\)".*/\1/p' "$source_dir/vcpkg.json")
    [ "${#baseline}" -eq 40 ] || die "invalid builtin-baseline in $source_dir/vcpkg.json"
    VCPKG_ROOT=$KIRX_HOME/tools/vcpkg-$baseline
    export VCPKG_ROOT
    if [ ! -f "$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" ]; then
        say "fetching vcpkg at $baseline"
        git init --quiet "$VCPKG_ROOT"
        git -C "$VCPKG_ROOT" fetch --quiet --depth 1 "$VCPKG_URL" "$baseline"
        git -C "$VCPKG_ROOT" checkout --quiet --detach "$baseline"
    fi
    [ "$(git -C "$VCPKG_ROOT" rev-parse HEAD)" = "$baseline" ] ||
        die "unexpected vcpkg revision in $VCPKG_ROOT"
}

ensure_vcpkg() {
    root=$(vcpkg_root)
    if [ ! -f "$root/scripts/buildsystems/vcpkg.cmake" ]; then
        if [ -e "$root" ] && [ -n "$(ls -A "$root" 2>/dev/null)" ]; then
            die "$root is not a vcpkg directory"
        fi
        say "fetching vcpkg ($root)"
        mkdir -p "$(dirname "$root")"
        git clone --quiet "$VCPKG_URL" "$root"
    elif [ "$mode" = update ] && [ -z "${VCPKG_ROOT:-}" ] && [ -d "$root/.git" ]; then
        say "updating vcpkg ($root)"
        before=$(git -C "$root" rev-parse HEAD)
        if git -C "$root" pull --ff-only --quiet; then
            if [ "$before" != "$(git -C "$root" rev-parse HEAD)" ]; then
                rm -f "$root/vcpkg" "$root/vcpkg.exe"
            fi
        else
            warn "could not update vcpkg ($root may have local changes); using it as is"
        fi
    fi
    if ! vcpkg_ready "$root"; then
        if [ "$os" = windows ]; then
            say "preparing vcpkg (bootstrap-vcpkg.bat)"
            # MSYS2 のシェルが /c を C:\ と読み替えないように // と書く
            (cd "$root" && cmd //c bootstrap-vcpkg.bat -disableMetrics >/dev/null)
        else
            say "preparing vcpkg (bootstrap-vcpkg.sh)"
            "$root/bootstrap-vcpkg.sh" -disableMetrics >/dev/null
        fi
    fi
}

# ---- kirx の版 ----

latest_release() {
    tags=$(git ls-remote --tags --refs "$REPO_URL" 'v*') || return 1
    latest=$(printf '%s\n' "$tags" |
        sed 's#.*refs/tags/##' |
        grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$' |
        sort -V |
        tail -n 1)
    if [ "$REPO_URL" = "$OFFICIAL_REPO" ] && [ -n "$latest" ] &&
        version_ge "$LAST_KIRSCH_TAG" "$latest"; then
        return 0
    fi
    printf '%s\n' "$latest"
}

installed_version() {
    "$prefix/bin/kirx" --version 2>/dev/null | tr -d '\r' | sed -n 's/^kirx //p'
}

# このスクリプトがソースツリーの中にあれば、そのディレクトリ
script_source_tree() {
    case $0 in
    */install.sh | install.sh) ;;
    *) return 1 ;;
    esac
    dir=$(cd "$(dirname "$0")" && pwd)
    if [ -f "$dir/CMakeLists.txt" ] && [ -f "$dir/compiler/driver/main.cpp" ]; then
        echo "$dir"
        return 0
    fi
    return 1
}

# ---- --check ----

if [ "$check_only" -eq 1 ]; then
    [ -n "$current" ] || current=$(installed_version)
    if ! latest=$(latest_release); then
        warn "could not look up the latest release ($REPO_URL)"
    elif [ -z "$latest" ]; then
        say "no kirx release tags are available yet ($REPO_URL)"
    elif [ -z "$current" ]; then
        say "kirx is not installed yet (latest: ${latest#v})"
    elif version_ge "v${current#v}" "$latest"; then
        say "kirx $current is up to date"
    else
        say "a new kirx version is available: ${current#v} → ${latest#v} (run kirx update)"
    fi
    if report_tools; then
        say "all tools kirx needs are installed"
    else
        say "some tools are missing (install them with kirx update or install.sh)"
    fi
    exit 0
fi

# ---- 入れる ----

if [ "$mode" = install ]; then
    say "setting up kirx (prefix: $prefix)"
else
    say "updating kirx (prefix: $prefix)"
fi

ensure_tools
if [ "$os" != macos ]; then
    ensure_vcpkg
fi

cxx=$(find_cxx)
cmake=$(find_cmake)

# 入れる版とソース
if [ -z "$source_dir" ] && [ -z "$version" ] && [ "$mode" = install ]; then
    source_dir=$(script_source_tree) || source_dir=""
fi
if [ -n "$source_dir" ]; then
    source_dir=$(cd "$source_dir" && pwd)
    target=$(grep -A 3 '^project(kirx' "$source_dir/CMakeLists.txt" |
        sed -n 's/.*VERSION \([0-9][0-9.]*\).*/\1/p' | head -n 1)
    [ -n "$target" ] || target=unknown
else
    if [ -z "$version" ]; then
        version=$(latest_release) || die "could not look up the latest release ($REPO_URL)"
        if [ -z "$version" ]; then
            [ "$REPO_URL" = "$OFFICIAL_REPO" ] || die "no kirx release tags found ($REPO_URL)"
            version=main
            say "no kirx releases yet; using the main branch"
        fi
    fi
    target=${version#v}
fi

installed=${current:-$(installed_version)}
build_kirx=1
if [ "$force" -eq 0 ] && [ -n "$installed" ] && [ "$version" != main ] &&
    [ "$target" != unknown ] && version_ge "$installed" "$target"; then
    say "kirx $installed is up to date ($target); not rebuilding (use --force to rebuild)"
    build_kirx=0
fi

if [ "$build_kirx" -eq 1 ] && [ -z "$source_dir" ]; then
    source_dir=$KIRX_HOME/src
    if [ ! -d "$source_dir/.git" ]; then
        say "fetching the kirx source ($source_dir)"
        mkdir -p "$KIRX_HOME"
        git clone --quiet "$REPO_URL" "$source_dir"
    fi
    git -C "$source_dir" remote set-url origin "$REPO_URL"
    git -C "$source_dir" fetch --quiet --tags --force origin
    if [ "$version" = main ]; then
        git -C "$source_dir" checkout --quiet --detach origin/main
    else
        git -C "$source_dir" checkout --quiet --detach "refs/tags/$version"
    fi

    [ -f "$source_dir/runtime/include/kirx/runtime.hpp" ] ||
        die "$version does not contain kirx; use --version main or a kirx release tag"

    # 新しい版のスクリプトで続ける（新しい版で要るものが変わったときのため）
    if [ "$mode" = update ] && [ -z "${KIRX_INSTALL_REEXEC:-}" ] &&
        [ -f "$source_dir/install.sh" ] && ! cmp -s "$0" "$source_dir/install.sh"; then
        set -- --update --prefix "$prefix" --source "$source_dir"
        [ -z "$current" ] || set -- "$@" --current "$current"
        [ "$assume_yes" -eq 0 ] || set -- "$@" --yes
        [ "$force" -eq 0 ] || set -- "$@" --force
        [ "$modify_path" -eq 1 ] || set -- "$@" --no-modify-path
        [ "$extras" -eq 1 ] || set -- "$@" --minimal
        KIRX_INSTALL_REEXEC=1 exec sh "$source_dir/install.sh" "$@"
    fi
fi

if [ "$build_kirx" -eq 1 ]; then
    build_dir=$KIRX_HOME/build
    if [ "$os" = macos ]; then
        if [ -z "${VCPKG_ROOT:-}" ]; then
            prepare_macos_vcpkg
            # 以前の CMake キャッシュに残った別の toolchain を使わない。
            build_dir=$KIRX_HOME/build-macos-$baseline
        fi
        ensure_vcpkg
    fi
    # 前のビルドが別のソース（clone したディレクトリなど）のものなら作り直す
    if [ -f "$build_dir/CMakeCache.txt" ] &&
        ! grep -qxF "CMAKE_HOME_DIRECTORY:INTERNAL=$source_dir" "$build_dir/CMakeCache.txt"; then
        rm -rf "$build_dir"
    fi
    say "building kirx $target ($cxx; this takes a few minutes)"
    manifest_log=$build_dir/vcpkg-manifest-install.log
    rm -f "$manifest_log"
    if ! CXX=$cxx CC=$(c_compiler_for "$cxx") "$cmake" -S "$source_dir" -B "$build_dir" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$(vcpkg_root)/scripts/buildsystems/vcpkg.cmake" \
        -DCMAKE_CXX_COMPILER="$cxx" \
        -DKIRX_BUILD_TESTS=OFF; then
        if [ -s "$manifest_log" ]; then
            warn "Last 60 lines of $manifest_log:"
            tail -n 60 "$manifest_log" >&2
        fi
        die "CMake configuration failed"
    fi
    "$cmake" --build "$build_dir"
    say "installing kirx ($prefix)"
    # Windows は update を実行中の kirx.exe を上書きできない。同じディレクトリで
    # 改名してから入れ、失敗時は元の実行ファイルを戻す。
    backup=""
    if [ "$os" = windows ] && [ -f "$prefix/bin/kirx.exe" ]; then
        backup=$prefix/bin/kirx.exe.old
        mv -f "$prefix/bin/kirx.exe" "$backup"
    fi
    if "$cmake" --install "$build_dir" --prefix "$prefix" >/dev/null &&
        actual=$(installed_version) && [ -n "$actual" ]; then
        if [ -n "$backup" ]; then
            rm -f "$backup" || warn "remove $backup after kirx exits"
        fi
    else
        if [ -n "$backup" ]; then
            mv -f "$backup" "$prefix/bin/kirx.exe"
        fi
        die "installation did not produce a working kirx in $prefix/bin"
    fi
fi

# ---- 環境変数 ----

env_lines=""
path_dirs=""
case ":$PATH:" in
*":$prefix/bin:"*) ;;
*) path_dirs="$prefix/bin" ;;
esac
case $cmake in
"$KIRX_HOME"/*) path_dirs="$path_dirs $KIRX_HOME/bin" ;;
esac
for dir in $path_dirs; do
    env_lines="${env_lines}case \":\$PATH:\" in *\":$dir:\"*) ;; *) export PATH=\"$dir:\$PATH\" ;; esac
"
done
# kirx が CXX なしで選ぶコンパイラが古いときは、使えるものを CXX にする
if [ -z "${CXX:-}" ] && [ "$(default_cxx || true)" != "$cxx" ]; then
    env_lines="${env_lines}export CXX=\"$cxx\"
"
fi

if [ -n "$env_lines" ]; then
    mkdir -p "$KIRX_HOME"
    {
        echo "# Written by the kirx install.sh (rewritten by kirx update)."
        printf '%s' "$env_lines"
    } >"$KIRX_HOME/env"
    line=". \"$KIRX_HOME/env\""
    if [ "$modify_path" -eq 1 ]; then
        for rc in "$HOME/.bashrc" "$HOME/.zshrc" "$HOME/.profile"; do
            if [ -f "$rc" ] && ! grep -qF "$line" "$rc"; then
                printf '\n# kirx\n%s\n' "$line" >>"$rc"
                say "added \"$line\" to $rc"
            fi
        done
    fi
    say "open a new shell, or run \"$line\", to use kirx"
elif [ -f "$KIRX_HOME/env" ]; then
    # 前に書いたものが要らなくなった（~/.bashrc などから読むので、ファイルは残す）
    echo "# Written by the kirx install.sh (rewritten by kirx update)." >"$KIRX_HOME/env"
fi

if [ "$build_kirx" -eq 1 ]; then
    say "installed kirx $actual ($prefix/bin/kirx)"
fi
say "done"
}

main "$@"
