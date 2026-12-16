#pragma once

// OS ごとに違う処理（docs/tech-stack.md §6）。
//
// kirx は Linux・macOS・Windows（MSYS2 の MinGW-w64）で動く。OS の API を直接使うのはこの
// ファイルの実装（platform.cpp）だけにして、ほかのコードは OS を気にせずに書けるようにする。

#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kirx::platform {

enum class Os : std::uint8_t { Linux, MacOs, Windows };

#if defined(_WIN32)
inline constexpr Os kOs = Os::Windows;
// 実行ファイルの拡張子
inline constexpr std::string_view kExecutableSuffix = ".exe";
// 環境変数 PATH の区切り
inline constexpr char kPathListSeparator = ';';
#elif defined(__APPLE__)
inline constexpr Os kOs = Os::MacOs;
inline constexpr std::string_view kExecutableSuffix;
inline constexpr char kPathListSeparator = ':';
#else
inline constexpr Os kOs = Os::Linux;
inline constexpr std::string_view kExecutableSuffix;
inline constexpr char kPathListSeparator = ':';
#endif

// 起動したときに一度だけ呼ぶ。Windows ではコンソールの文字コードを UTF-8 にし、色を付ける
// エスケープシーケンスを使えるようにする。ほかの OS では何もしない。
void init_console();

// 環境変数の値。設定されていないか空なら nullopt。
[[nodiscard]] std::optional<std::string> env(const char* name);

// 環境変数を設定する。value が nullptr なら消す（テストで使う）。
void set_env(const char* name, const char* value);

// 今の環境変数のすべてに overrides を上書きしたもの（名前と値。UTF-8）。子プロセスに渡す。
// Windows では名前の大文字と小文字を区別しない（`TMP` で `Tmp` も上書きする）。
[[nodiscard]] std::vector<std::pair<std::string, std::string>>
environment_with(const std::vector<std::pair<std::string, std::string>>& overrides);

// Windows の 8.3 形式の短いパス（ASCII だけのことが多い）。ないか、ほかの OS なら nullopt。
[[nodiscard]] std::optional<std::filesystem::path> short_path(const std::filesystem::path& path);

// ホームディレクトリ（HOME、Windows では USERPROFILE も見る）。
[[nodiscard]] std::optional<std::filesystem::path> home_dir();

// 動いている実行ファイル（kirx 自身）のパス。シンボリックリンクはたどった先。
[[nodiscard]] std::optional<std::filesystem::path> executable_path();

// path が実行できるファイルなら true。
[[nodiscard]] bool is_executable(const std::filesystem::path& path);

// name のプログラムを PATH から探す。name にディレクトリの区切りが含まれていれば、そのパスを
// 調べる。Windows では拡張子がなければ PATHEXT の拡張子（.exe など）を足して探す。
[[nodiscard]] std::optional<std::filesystem::path> find_program(std::string_view name);

// stream が端末につながっていれば true。
[[nodiscard]] bool is_terminal(std::FILE* stream);

// 一時ディレクトリの下に、名前が prefix で始まる新しいディレクトリを作る。
[[nodiscard]] std::expected<std::filesystem::path, std::string>
make_temp_dir(std::string_view prefix);

// Per-user cache storage on POSIX. Reject paths shared with other users.
[[nodiscard]] std::optional<std::filesystem::path> private_cache_dir(std::string_view app);

// Create a uniquely named temporary work directory within an already private parent.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
make_temp_dir(std::string_view prefix, const std::filesystem::path& base);

// 子プロセスの終了状態（reproc の wait が返す値）がシグナルで止まったことを表していれば、
// そのシグナルの番号。Windows にシグナルはないので、いつも nullopt。
[[nodiscard]] std::optional<int> terminating_signal(int status);

// 実行時に読み込む共有ライブラリ（.so / .dylib / .dll）。Windows では破棄しても解放しない。
class SharedLibrary {
public:
    SharedLibrary() = default;
    SharedLibrary(const SharedLibrary&) = delete;
    SharedLibrary& operator=(const SharedLibrary&) = delete;
    SharedLibrary(SharedLibrary&& other) noexcept;
    SharedLibrary& operator=(SharedLibrary&& other) noexcept;
    ~SharedLibrary();

    // name（ファイルの名前かパス）を読み込む。読み込めなければ nullopt。
    [[nodiscard]] static std::optional<SharedLibrary> open(const std::string& name);

    // 関数（やデータ）のアドレス。なければ nullptr。
    [[nodiscard]] void* symbol(const char* name) const;

    // 読み込んだライブラリのファイルのパス。any_symbol はライブラリの中のシンボルの名前（ELF・
    // Mach-O ではそのアドレスからファイルを引く）。分からなければ nullopt。
    [[nodiscard]] std::optional<std::filesystem::path> path(const char* any_symbol) const;

private:
    explicit SharedLibrary(void* handle) : handle_(handle) {}

    void* handle_ = nullptr;
};

} // namespace kirx::platform
