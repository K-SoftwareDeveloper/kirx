#include "platform/platform.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <format>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#else
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>

extern char** environ; // NOLINT(readability-redundant-declaration)
#endif

#if defined(__APPLE__)
#include <mach-o/dyld.h>

#include <cstdint>
#endif

namespace kirx::platform {

namespace {

bool has_directory_separator(std::string_view name) {
    if (name.contains('/')) {
        return true;
    }
    return kOs == Os::Windows && name.contains('\\');
}

#if defined(_WIN32)

// Windows の拡張子は大文字と小文字を区別しない
bool equals_ignore_case(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto lower = [](char c) {
            return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        };
        if (lower(a[i]) != lower(b[i])) {
            return false;
        }
    }
    return true;
}

// PATHEXT（".COM;.EXE;.BAT;..."）の拡張子。設定されていなければ .exe などの決まったもの。
std::vector<std::string> executable_extensions() {
    std::vector<std::string> extensions;
    std::string_view rest = ".COM;.EXE;.BAT;.CMD";
    const std::optional<std::string> pathext = env("PATHEXT");
    if (pathext) {
        rest = *pathext;
    }
    while (!rest.empty()) {
        const std::size_t semicolon = rest.find(';');
        if (const std::string_view ext = rest.substr(0, semicolon); !ext.empty()) {
            extensions.emplace_back(ext);
        }
        rest.remove_prefix(semicolon == std::string_view::npos ? rest.size() : semicolon + 1);
    }
    return extensions;
}

// 拡張子のない name なら、PATHEXT の拡張子を足したパスも候補にする。
std::optional<std::filesystem::path> find_with_extensions(const std::filesystem::path& candidate) {
    if (is_executable(candidate)) {
        return candidate;
    }
    const std::string ext = candidate.extension().string();
    for (const std::string& pathext : executable_extensions()) {
        if (!ext.empty() && equals_ignore_case(ext, pathext)) {
            return std::nullopt;
        }
    }
    for (const std::string& pathext : executable_extensions()) {
        std::filesystem::path with_ext = candidate;
        with_ext += pathext;
        if (is_executable(with_ext)) {
            return with_ext;
        }
    }
    return std::nullopt;
}

// HMODULE のファイルのパス。
std::optional<std::filesystem::path> module_path(HMODULE module) {
    std::wstring buffer(MAX_PATH, L'\0');
    while (true) {
        const DWORD size =
            GetModuleFileNameW(module, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (size == 0) {
            return std::nullopt;
        }
        if (size < buffer.size()) {
            buffer.resize(size);
            return std::filesystem::path{buffer};
        }
        buffer.resize(buffer.size() * 2);
    }
}

#else

std::optional<std::filesystem::path> find_with_extensions(const std::filesystem::path& candidate) {
    if (is_executable(candidate)) {
        return candidate;
    }
    return std::nullopt;
}

#endif

} // namespace

void init_console() {
#if defined(_WIN32)
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    for (const DWORD id : {STD_OUTPUT_HANDLE, STD_ERROR_HANDLE}) {
        const HANDLE handle = GetStdHandle(id);
        DWORD mode = 0;
        if (handle != INVALID_HANDLE_VALUE && GetConsoleMode(handle, &mode) != 0) {
            SetConsoleMode(handle, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        }
    }
#endif
}

std::optional<std::string> env(const char* name) {
    const char* value = std::getenv(name); // NOLINT(concurrency-mt-unsafe)
    if (value == nullptr || *value == '\0') {
        return std::nullopt;
    }
    return std::string{value};
}

std::vector<std::pair<std::string, std::string>>
environment_with(const std::vector<std::pair<std::string, std::string>>& overrides) {
    const auto same_name = [](std::string_view a, std::string_view b) {
        if constexpr (kOs == Os::Windows) {
            if (a.size() != b.size()) {
                return false;
            }
            for (std::size_t i = 0; i < a.size(); ++i) {
                const auto lower = [](char c) {
                    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
                };
                if (lower(a[i]) != lower(b[i])) {
                    return false;
                }
            }
            return true;
        } else {
            return a == b;
        }
    };
    std::vector<std::pair<std::string, std::string>> all;
    const auto add = [&](std::string_view entry) {
        // Windows には `=C:=C:\dir` のように = で始まるものがある（名前は 2 文字目以降の = まで）
        const std::size_t eq = entry.find('=', 1);
        if (eq == std::string_view::npos) {
            return;
        }
        const std::string_view name = entry.substr(0, eq);
        for (const auto& [override_name, value] : overrides) {
            if (same_name(name, override_name)) {
                return;
            }
        }
        all.emplace_back(std::string{name}, std::string{entry.substr(eq + 1)});
    };
#if defined(_WIN32)
    wchar_t* block = GetEnvironmentStringsW();
    if (block != nullptr) {
        for (const wchar_t* entry = block; *entry != L'\0'; entry += std::wcslen(entry) + 1) {
            const int wide_size = static_cast<int>(std::wcslen(entry));
            const int size =
                WideCharToMultiByte(CP_UTF8, 0, entry, wide_size, nullptr, 0, nullptr, nullptr);
            std::string utf8(static_cast<std::size_t>(size), '\0');
            WideCharToMultiByte(CP_UTF8, 0, entry, wide_size, utf8.data(), size, nullptr, nullptr);
            add(utf8);
        }
        FreeEnvironmentStringsW(block);
    }
#else
    for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
        add(*entry);
    }
#endif
    all.insert(all.end(), overrides.begin(), overrides.end());
    return all;
}

std::optional<std::filesystem::path> short_path(const std::filesystem::path& path) {
#if defined(_WIN32)
    const std::wstring wide = path.wstring();
    const DWORD size = GetShortPathNameW(wide.c_str(), nullptr, 0);
    if (size == 0) {
        return std::nullopt;
    }
    std::wstring buffer(size, L'\0');
    const DWORD written = GetShortPathNameW(wide.c_str(), buffer.data(), size);
    if (written == 0 || written >= size) {
        return std::nullopt;
    }
    buffer.resize(written);
    return std::filesystem::path{buffer};
#else
    static_cast<void>(path);
    return std::nullopt;
#endif
}

void set_env(const char* name, const char* value) {
#if defined(_WIN32)
    _putenv_s(name, value != nullptr ? value : "");
#else
    if (value != nullptr) {
        ::setenv(name, value, 1); // NOLINT(concurrency-mt-unsafe)
    } else {
        ::unsetenv(name); // NOLINT(concurrency-mt-unsafe)
    }
#endif
}

std::optional<std::filesystem::path> home_dir() {
    if (const std::optional<std::string> home = env("HOME")) {
        return std::filesystem::path{*home};
    }
    if constexpr (kOs == Os::Windows) {
        if (const std::optional<std::string> profile = env("USERPROFILE")) {
            return std::filesystem::path{*profile};
        }
    }
    return std::nullopt;
}

std::optional<std::filesystem::path> executable_path() {
    std::error_code ec;
#if defined(_WIN32)
    const std::optional<std::filesystem::path> self = module_path(nullptr);
    if (!self) {
        return std::nullopt;
    }
    const std::filesystem::path real = std::filesystem::canonical(*self, ec);
    return ec ? *self : real;
#elif defined(__APPLE__)
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buffer(size, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) {
        return std::nullopt;
    }
    buffer.resize(std::char_traits<char>::length(buffer.c_str()));
    const std::filesystem::path real = std::filesystem::canonical(buffer, ec);
    if (ec) {
        return std::nullopt;
    }
    return real;
#else
    const std::filesystem::path self = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec) {
        return std::nullopt;
    }
    return self;
#endif
}

bool is_executable(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        return false;
    }
#if defined(_WIN32)
    return true;
#else
    return ::access(path.c_str(), X_OK) == 0;
#endif
}

std::optional<std::filesystem::path> find_program(std::string_view name) {
    if (name.empty()) {
        return std::nullopt;
    }
    if (has_directory_separator(name)) {
        return find_with_extensions(std::filesystem::path{name});
    }
    const std::optional<std::string> path_env = env("PATH");
    if (!path_env) {
        return std::nullopt;
    }
    std::string_view rest = *path_env;
    while (true) {
        const std::size_t separator = rest.find(kPathListSeparator);
        const std::string_view dir = rest.substr(0, separator);
        // 空の要素はカレントディレクトリを表す
        const std::filesystem::path candidate =
            std::filesystem::path{dir.empty() ? "." : std::string{dir}} / std::string{name};
        if (std::optional<std::filesystem::path> found = find_with_extensions(candidate)) {
            return found;
        }
        if (separator == std::string_view::npos) {
            return std::nullopt;
        }
        rest.remove_prefix(separator + 1);
    }
}

bool is_terminal(std::FILE* stream) {
#if defined(_WIN32)
    return ::_isatty(::_fileno(stream)) != 0;
#else
    return ::isatty(::fileno(stream)) == 1;
#endif
}

std::expected<std::filesystem::path, std::string> make_temp_dir(std::string_view prefix) {
    std::error_code ec;
    const std::filesystem::path base = std::filesystem::temp_directory_path(ec);
    if (ec) {
        return std::unexpected{ec.message()};
    }
    return make_temp_dir(prefix, base);
}

std::expected<std::filesystem::path, std::string> make_temp_dir(std::string_view prefix,
                                                                const std::filesystem::path& base) {
#if defined(_WIN32)
    std::error_code ec;
    // 他の人が先に作れない名前を、乱数で選んで作る（作れたら自分のもの）
    std::random_device random;
    constexpr int kAttempts = 100;
    for (int i = 0; i < kAttempts; ++i) {
        const std::filesystem::path dir =
            base / std::format("{}{:08x}{:08x}", prefix, random(), random());
        if (std::filesystem::create_directory(dir, ec)) {
            return dir;
        }
        if (ec) {
            return std::unexpected{ec.message()};
        }
    }
    return std::unexpected{std::string{"too many attempts"}};
#else
    std::string pattern = (base / std::format("{}XXXXXX", prefix)).string();
    if (::mkdtemp(pattern.data()) == nullptr) {
        return std::unexpected{std::error_code{errno, std::generic_category()}.message()};
    }
    return std::filesystem::path{pattern};
#endif
}

std::optional<std::filesystem::path> private_cache_dir(std::string_view app) {
#if defined(_WIN32)
    // A POSIX permission check cannot establish a private Windows DACL.
    static_cast<void>(app);
    return std::nullopt;
#else
    std::filesystem::path base;
    if (auto xdg = env("XDG_CACHE_HOME"); xdg && std::filesystem::path(*xdg).is_absolute()) {
        base = *xdg;
    } else if (auto home = home_dir()) {
        base = *home / ".cache";
    } else {
        return std::nullopt;
    }
    if (!base.is_absolute()) {
        return std::nullopt;
    }

    const auto uid = ::geteuid();
    std::filesystem::path dir;
    auto trusted = [&](const std::filesystem::path& path) {
        struct stat info{};
        if (::lstat(path.c_str(), &info) != 0 || !S_ISDIR(info.st_mode) ||
            (info.st_uid != uid && info.st_uid != 0)) {
            return false;
        }
        // A root-owned sticky directory (e.g. /tmp) does not allow other
        // users to replace one of our directories. All other parents must
        // be non-writable by group and other.
        return (info.st_mode & (S_IWGRP | S_IWOTH)) == 0 ||
               (info.st_uid == 0 && (info.st_mode & S_ISVTX) != 0);
    };
    for (const auto& component : (base / app).lexically_normal()) {
        if (component.empty()) {
            continue;
        }
        dir /= component;
        // Check each parent before entering it; do not resolve symlinks.
        if (!trusted(dir)) {
            // Another process may have created this directory since the check.
            if (::mkdir(dir.c_str(), S_IRWXU) != 0 && errno != EEXIST) {
                return std::nullopt;
            }
            if (!trusted(dir)) {
                return std::nullopt;
            }
        }
    }

    struct stat info{};
    if (::lstat(dir.c_str(), &info) != 0 || info.st_uid != uid ||
        (info.st_mode & (S_IRWXG | S_IRWXO)) != 0) {
        return std::nullopt;
    }
    return dir;
#endif
}

std::optional<int> terminating_signal(int status) {
#if defined(_WIN32)
    static_cast<void>(status);
    return std::nullopt;
#else
    // reproc は、シグナルで止まったプロセスの終了状態を 255 + シグナル番号で返す
    constexpr int kReprocSignalOffset = 255;
    if (status > kReprocSignalOffset) {
        return status - kReprocSignalOffset;
    }
    return std::nullopt;
#endif
}

SharedLibrary::SharedLibrary(SharedLibrary&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr)) {}

SharedLibrary& SharedLibrary::operator=(SharedLibrary&& other) noexcept {
    if (this != &other) {
        SharedLibrary old{std::move(*this)};
        handle_ = std::exchange(other.handle_, nullptr);
    }
    return *this;
}

SharedLibrary::~SharedLibrary() {
    if (handle_ == nullptr) {
        return;
    }
#if defined(_WIN32)
    // Windows では解放しない（プロセスが終わるときに OS が片付ける）。libclang.dll は、解放すると
    // その後のプロセスの終了処理で落ちることがある（DLL の中のスレッドや終了時の処理が残るため）
#else
    dlclose(handle_);
#endif
}

std::optional<SharedLibrary> SharedLibrary::open(const std::string& name) {
#if defined(_WIN32)
    const std::wstring wide = std::filesystem::path{name}.wstring();
    HMODULE handle = LoadLibraryW(wide.c_str());
    if (handle == nullptr) {
        return std::nullopt;
    }
    return SharedLibrary{static_cast<void*>(handle)};
#else
    void* handle = dlopen(name.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
        return std::nullopt;
    }
    return SharedLibrary{handle};
#endif
}

void* SharedLibrary::symbol(const char* name) const {
    if (handle_ == nullptr) {
        return nullptr;
    }
#if defined(_WIN32)
    // FARPROC（関数ポインタ）をデータのポインタとして返す。呼ぶ側で関数の型に戻す
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(handle_), name));
#else
    return dlsym(handle_, name);
#endif
}

std::optional<std::filesystem::path> SharedLibrary::path(const char* any_symbol) const {
    if (handle_ == nullptr) {
        return std::nullopt;
    }
#if defined(_WIN32)
    static_cast<void>(any_symbol);
    return module_path(static_cast<HMODULE>(handle_));
#else
    void* address = dlsym(handle_, any_symbol);
    if (address == nullptr) {
        return std::nullopt;
    }
    Dl_info info{};
    if (dladdr(address, &info) == 0 || info.dli_fname == nullptr) {
        return std::nullopt;
    }
    return std::filesystem::path{info.dli_fname};
#endif
}

} // namespace kirx::platform
