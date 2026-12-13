// std.process。子プロセスを同期実行し、両方の出力をバイト列として回収する。
#pragma once

#include "kirx/fs.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#endif

namespace kirx::rt {

namespace process_detail {

using Bytes = List<std::uint8_t>;
using Output = std::tuple<std::int64_t, Bytes, Bytes>;

template <class T>
using Outcome = std::expected<T, std::error_code>;

template <class Handle, class Read, class Wait>
Outcome<Output> collect(Handle output, Handle errors, Read read, Wait wait) {
    Outcome<Bytes> stderr_bytes;
    std::thread stderr_reader([&] { stderr_bytes = read(std::move(errors)); });
    auto stdout_bytes = read(std::move(output));
    stderr_reader.join();
    auto status = wait();
    if (!status) {
        return std::unexpected{status.error()};
    }
    if (!stdout_bytes) {
        return std::unexpected{stdout_bytes.error()};
    }
    if (!stderr_bytes) {
        return std::unexpected{stderr_bytes.error()};
    }
    return Output{*status, std::move(*stdout_bytes), std::move(*stderr_bytes)};
}

#if defined(_WIN32)

inline std::error_code last_error() noexcept {
    return {static_cast<int>(GetLastError()), std::system_category()};
}

class Handle {
public:
    explicit Handle(HANDLE handle = nullptr) noexcept : handle_(handle) {}

    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;

    Handle(Handle&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}

    ~Handle() { close(); }

    void close() noexcept {
        if (handle_ && handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
        }
        handle_ = nullptr;
    }

    HANDLE get() const noexcept { return handle_; }

private:
    HANDLE handle_;
};

using Pipe = std::pair<Handle, Handle>;

inline Outcome<Pipe> make_pipe() {
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE read = nullptr;
    HANDLE write = nullptr;
    if (!CreatePipe(&read, &write, &security, 0)) {
        return std::unexpected{last_error()};
    }
    Pipe pipe{Handle{read}, Handle{write}};
    if (!SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0)) {
        return std::unexpected{last_error()};
    }
    return pipe;
}

inline Outcome<std::wstring> to_wide(std::string_view arg) {
    if (arg.empty()) {
        return std::wstring{};
    }
    if (!std::in_range<int>(arg.size())) {
        return std::unexpected{std::make_error_code(std::errc::argument_list_too_long)};
    }
    const int size = static_cast<int>(arg.size());
    const int count =
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, arg.data(), size, nullptr, 0);
    if (count == 0) {
        return std::unexpected{last_error()};
    }
    std::wstring text(static_cast<std::size_t>(count), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, arg.data(), size, text.data(), count) ==
        0) {
        return std::unexpected{last_error()};
    }
    return text;
}

// Windows の C ランタイムが、空の引数・引用符・末尾のバックスラッシュを復元できるようにする。
inline void append_argument(std::wstring& command, std::wstring_view arg) {
    command += L" \"";
    std::size_t slashes = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        if (c == L'"') {
            command.append(slashes + 1, L'\\');
        }
        command.append(slashes, L'\\');
        slashes = 0;
        command += c;
    }
    command.append(slashes * 2, L'\\');
    command += L'"';
}

inline bool is_exe(const std::filesystem::path& path) {
    auto extension = path.extension().native();
    for (wchar_t& c : extension) {
        if (c >= L'A' && c <= L'Z') {
            c = static_cast<wchar_t>(c + (L'a' - L'A'));
        }
    }
    return extension == L".exe";
}

// The inheritance list keeps concurrent calls from retaining each other's pipe writers.
class AttributeList {
public:
    AttributeList() = default;
    AttributeList(const AttributeList&) = delete;
    AttributeList& operator=(const AttributeList&) = delete;

    ~AttributeList() {
        if (list_) {
            DeleteProcThreadAttributeList(list_);
        }
    }

    Outcome<void> initialize(std::array<HANDLE, 3>& handles) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        if (size == 0) {
            return std::unexpected{last_error()};
        }
        storage_.resize(size);
        auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &size)) {
            return std::unexpected{last_error()};
        }
        list_ = list;
        if (!UpdateProcThreadAttribute(list_, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(),
                                       sizeof(handles), nullptr, nullptr)) {
            return std::unexpected{last_error()};
        }
        return {};
    }

    LPPROC_THREAD_ATTRIBUTE_LIST get() const noexcept { return list_; }

private:
    std::vector<std::byte> storage_;
    LPPROC_THREAD_ATTRIBUTE_LIST list_ = nullptr;
};

inline Outcome<Bytes> read_pipe(Handle handle) {
    std::vector<std::uint8_t> bytes;
    std::array<std::uint8_t, 8192> buffer{};
    for (;;) {
        DWORD count = 0;
        if (!ReadFile(handle.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &count,
                      nullptr)) {
            if (GetLastError() == ERROR_BROKEN_PIPE) {
                break;
            }
            return std::unexpected{last_error()};
        }
        if (count == 0) {
            break;
        }
        bytes.insert(bytes.end(), buffer.begin(),
                     buffer.begin() + static_cast<std::ptrdiff_t>(count));
    }
    return Bytes{std::move(bytes)};
}

inline Outcome<Output> launch(const std::filesystem::path& executable, const List<String>& args,
                              const std::filesystem::path* cwd) {
    if (!is_exe(executable)) {
        return std::unexpected{std::make_error_code(std::errc::executable_format_error)};
    }
    std::wstring command = L"\"" + executable.native() + L"\"";
    for (const String& arg : args) {
        auto wide = to_wide(arg.view());
        if (!wide) {
            return std::unexpected{wide.error()};
        }
        append_argument(command, *wide);
    }
    auto output = make_pipe();
    if (!output) {
        return std::unexpected{output.error()};
    }
    auto errors = make_pipe();
    if (!errors) {
        return std::unexpected{errors.error()};
    }
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    Handle input{CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (input.get() == INVALID_HANDLE_VALUE) {
        return std::unexpected{last_error()};
    }
    std::array handles{input.get(), output->second.get(), errors->second.get()};
    AttributeList attributes;
    if (const auto prepared = attributes.initialize(handles); !prepared) {
        return std::unexpected{prepared.error()};
    }
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = handles[0];
    startup.StartupInfo.hStdOutput = handles[1];
    startup.StartupInfo.hStdError = handles[2];
    startup.lpAttributeList = attributes.get();
    PROCESS_INFORMATION child{};
    // A malformed image must report a launch error even on a noninteractive desktop.
    // Keep other threads' error modes intact and preserve the original launch error.
    DWORD previous = 0;
    if (!SetThreadErrorMode(GetThreadErrorMode() | SEM_FAILCRITICALERRORS |
                                SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX,
                            &previous)) {
        return std::unexpected{last_error()};
    }
    const BOOL started = CreateProcessW(
        executable.c_str(), command.data(), nullptr, nullptr, TRUE,
        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, cwd ? cwd->c_str() : nullptr,
        &startup.StartupInfo, &child);
    const auto error = last_error();
    SetThreadErrorMode(previous, nullptr);
    if (!started) {
        return std::unexpected{error};
    }
    const Handle process{child.hProcess};
    Handle{child.hThread}.close();
    output->second.close();
    errors->second.close();
    return collect(std::move(output->first), std::move(errors->first), read_pipe,
                   [&]() -> Outcome<std::int64_t> {
                       DWORD status = 0;
                       if (WaitForSingleObject(process.get(), INFINITE) == WAIT_FAILED ||
                           !GetExitCodeProcess(process.get(), &status)) {
                           return std::unexpected{last_error()};
                       }
                       return static_cast<std::int64_t>(status);
                   });
}

#else

inline std::error_code last_error() noexcept {
    return {errno, std::generic_category()};
}

class Fd {
public:
    explicit Fd(int fd) noexcept : fd_(fd) {}

    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;

    Fd(Fd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

    ~Fd() { reset(); }

    void reset(int fd = -1) noexcept {
        if (fd_ >= 0) {
            close(fd_);
        }
        fd_ = fd;
    }

    int get() const noexcept { return fd_; }

private:
    int fd_;
};

using Pipe = std::pair<Fd, Fd>;

inline Outcome<void> prepare_fd(Fd& fd) {
    // If a caller closed stdin/stdout/stderr, keep the child dup2 sources away from them.
    if (fd.get() <= STDERR_FILENO) {
        const int raised = fcntl(fd.get(), F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
        if (raised < 0) {
            return std::unexpected{last_error()};
        }
        fd.reset(raised);
        return {};
    }
#if !defined(__linux__)
    if (fcntl(fd.get(), F_SETFD, FD_CLOEXEC) < 0) {
        return std::unexpected{last_error()};
    }
#endif
    return {};
}

inline Outcome<Pipe> make_pipe() {
    std::array<int, 2> fds{};
#if defined(__linux__)
    if (pipe2(fds.data(), O_CLOEXEC) < 0) {
#else
    if (pipe(fds.data()) < 0) {
#endif
        return std::unexpected{last_error()};
    }
    Pipe pipe{Fd{fds[0]}, Fd{fds[1]}};
    if (const auto result = prepare_fd(pipe.first); !result) {
        return std::unexpected{result.error()};
    }
    if (const auto result = prepare_fd(pipe.second); !result) {
        return std::unexpected{result.error()};
    }
    return pipe;
}

inline ssize_t read_retry(int fd, void* buffer, std::size_t size) noexcept {
    ssize_t count = 0;
    do {
        count = read(fd, buffer, size);
    } while (count < 0 && errno == EINTR);
    return count;
}

inline Outcome<Bytes> read_pipe(Fd fd) {
    std::vector<std::uint8_t> bytes;
    std::array<std::uint8_t, 8192> buffer{};
    for (;;) {
        const auto count = read_retry(fd.get(), buffer.data(), buffer.size());
        if (count < 0) {
            return std::unexpected{last_error()};
        }
        if (count == 0) {
            return Bytes{std::move(bytes)};
        }
        bytes.insert(bytes.end(), buffer.begin(), buffer.begin() + count);
    }
}

inline Outcome<std::int64_t> wait_child(pid_t pid) {
    int status = 0;
    pid_t result = 0;
    do {
        result = waitpid(pid, &status, 0);
    } while (result < 0 && errno == EINTR);
    if (result < 0) {
        return std::unexpected{last_error()};
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

[[noreturn]] inline void startup_failed(int fd, int error) noexcept {
    ssize_t count = 0;
    do {
        count = write(fd, &error, sizeof(error));
    } while (count < 0 && errno == EINTR);
    _exit(127);
}

inline Outcome<Output> launch(const std::filesystem::path& executable, const List<String>& args,
                              const std::filesystem::path* cwd) {
    std::vector<std::string> strings;
    strings.reserve(args.size() + 1);
    strings.push_back(executable.native());
    for (const String& arg : args) {
        strings.emplace_back(arg.view());
    }
    std::vector<char*> argv;
    argv.reserve(strings.size() + 1);
    for (auto& string : strings) {
        argv.push_back(string.data());
    }
    argv.push_back(nullptr);

#if !defined(__linux__)
    // pipe() and FD_CLOEXEC are separate operations on macOS.
    static std::mutex launch_mutex;
    std::unique_lock launch_lock{launch_mutex};
#endif
    auto output = make_pipe();
    if (!output) {
        return std::unexpected{output.error()};
    }
    auto errors = make_pipe();
    if (!errors) {
        return std::unexpected{errors.error()};
    }
    // The child reports errno on this pipe. On successful execv the write end closes automatically.
    auto startup = make_pipe();
    if (!startup) {
        return std::unexpected{startup.error()};
    }
    Fd input{open("/dev/null", O_RDONLY | O_CLOEXEC)};
    if (input.get() < 0) {
        return std::unexpected{last_error()};
    }
    if (const auto result = prepare_fd(input); !result) {
        return std::unexpected{result.error()};
    }
    const int input_fd = input.get();
    const int output_fd = output->second.get();
    const int errors_fd = errors->second.get();
    const int startup_fd = startup->second.get();
    const char* command = argv.front();
    char* const* native_args = argv.data();
    const char* directory = cwd ? cwd->c_str() : nullptr;
    const pid_t pid = fork();
    if (pid < 0) {
        return std::unexpected{last_error()};
    }
    if (pid == 0) {
        // In the child of a threaded process, call only async-signal-safe operations until exec.
        if ((directory && chdir(directory) != 0) || dup2(input_fd, STDIN_FILENO) < 0 ||
            dup2(output_fd, STDOUT_FILENO) < 0 || dup2(errors_fd, STDERR_FILENO) < 0) {
            startup_failed(startup_fd, errno);
        }
        execv(command, native_args);
        startup_failed(startup_fd, errno);
    }

#if !defined(__linux__)
    launch_lock.unlock();
#endif
    startup->second.reset();
    output->second.reset();
    errors->second.reset();
    int error = 0;
    const auto count = read_retry(startup->first.get(), &error, sizeof(error));
    const auto startup_error = count < 0 ? last_error() : std::error_code{};
    startup->first.reset();
    if (count == static_cast<ssize_t>(sizeof(error))) {
        (void)wait_child(pid);
        return std::unexpected{std::error_code{error, std::generic_category()}};
    }
    auto result = collect(std::move(output->first), std::move(errors->first), read_pipe,
                          [&] { return wait_child(pid); });
    if (count != 0) {
        return std::unexpected{startup_error ? startup_error
                                             : std::make_error_code(std::errc::io_error)};
    }
    return result;
}

#endif

inline std::expected<std::filesystem::path, String> absolute_path(const String& path) {
    if (path.empty()) {
        return std::unexpected{String::literal(KIRX_MSG("パスが空", "empty path"))};
    }
    auto native = fs_detail::decode_path(path);
    if (!native) {
        return native;
    }
    std::error_code error;
    auto absolute = std::filesystem::absolute(*native, error);
    if (!error && !absolute.is_absolute()) {
        error = std::make_error_code(std::errc::invalid_argument);
    }
    if (error) {
        return std::unexpected{fs_detail::path_error(
            KIRX_MSG("絶対パスを作れない", "cannot resolve absolute path"), path, error)};
    }
    return absolute;
}

} // namespace process_detail

[[nodiscard]] inline std::expected<process_detail::Output, String>
process_run(const String& executable, const List<String>& args, const std::optional<String>& cwd) {
    const auto resolved = process_detail::absolute_path(executable);
    if (!resolved) {
        return std::unexpected{resolved.error()};
    }
    std::optional<std::filesystem::path> directory;
    if (cwd) {
        auto absolute = process_detail::absolute_path(*cwd);
        if (!absolute) {
            return std::unexpected{absolute.error()};
        }
        directory = std::move(*absolute);
    }
    for (const String& arg : args) {
        if (arg.view().contains('\0') || !stdlib_detail::is_valid_utf8(arg.view())) {
            return std::unexpected{String::literal(KIRX_MSG(
                "引数には NUL を含まない UTF-8 が必要", "expected a UTF-8 argument without NUL"))};
        }
    }
    auto result = process_detail::launch(*resolved, args, directory ? &*directory : nullptr);
    if (!result) {
        return std::unexpected{
            fs_detail::path_error(KIRX_MSG("プロセスの実行に失敗した", "could not run process"),
                                  executable, result.error())};
    }
    return std::move(*result);
}

} // namespace kirx::rt
