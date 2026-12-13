// std.fs。std::filesystem を使うコードだけがこのヘッダを読み込む。
#pragma once

#include "kirx/stdlib.hpp"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace kirx::rt {

namespace fs_detail {

namespace fs = std::filesystem;

inline String path_error(std::string_view operation, const String& path,
                         const std::error_code& error) {
    std::string message{operation};
    message.append(" `").append(path.view()).append("`: ").append(error.message());
    return String{message};
}

inline std::expected<fs::path, String> decode_path(const String& path) {
    const std::string_view text = path.view();
    if (text.find('\0') != std::string_view::npos || !stdlib_detail::is_valid_utf8(text)) {
        return std::unexpected{String::literal(
            KIRX_MSG("パスには NUL を含まない UTF-8 が必要", "expected a UTF-8 path without NUL"))};
    }
    return fs::path{std::u8string(text.begin(), text.end())};
}

inline std::expected<String, String> encode_path(const fs::path& path) {
    const String invalid =
        String::literal(KIRX_MSG("パスを UTF-8 で表せない", "path cannot be represented in UTF-8"));
#if defined(_WIN32)
    // Validate the native UTF-16 before conversion so an unpaired surrogate cannot throw.
    const std::wstring& native = path.native();
    for (std::size_t i = 0; i < native.size(); ++i) {
        const auto unit = static_cast<unsigned int>(native[i]);
        if (unit >= 0xD800U && unit <= 0xDBFFU) {
            ++i;
            if (i == native.size()) {
                return std::unexpected{invalid};
            }
            const auto low = static_cast<unsigned int>(native[i]);
            if (low < 0xDC00U || low > 0xDFFFU) {
                return std::unexpected{invalid};
            }
        } else if (unit >= 0xDC00U && unit <= 0xDFFFU) {
            return std::unexpected{invalid};
        }
    }
#endif
    const std::u8string utf8 = path.u8string();
    const std::string_view bytes{reinterpret_cast<const char*>(utf8.data()), utf8.size()};
    if (!stdlib_detail::is_valid_utf8(bytes)) {
        return std::unexpected{invalid};
    }
    return String{bytes};
}

} // namespace fs_detail

[[nodiscard]] inline std::expected<String, String> fs_join(const String& base, const String& part) {
    auto left = fs_detail::decode_path(base);
    if (!left) {
        return std::unexpected{left.error()};
    }
    const auto right = fs_detail::decode_path(part);
    if (!right) {
        return std::unexpected{right.error()};
    }
    *left /= *right;
    return fs_detail::encode_path(*left);
}

[[nodiscard]] inline std::expected<String, String> fs_parent(const String& path) {
    return fs_detail::decode_path(path).and_then([](const std::filesystem::path& native) {
        return fs_detail::encode_path(native.parent_path());
    });
}

[[nodiscard]] inline std::expected<String, String> fs_filename(const String& path) {
    return fs_detail::decode_path(path).and_then([](const std::filesystem::path& native) {
        return fs_detail::encode_path(native.filename());
    });
}

[[nodiscard]] inline std::expected<String, String> fs_kind(const String& path) {
    const auto native = fs_detail::decode_path(path);
    if (!native) {
        return std::unexpected{native.error()};
    }
    std::error_code error;
    const auto type = std::filesystem::symlink_status(*native, error).type();
    using std::filesystem::file_type;
    if (type == file_type::not_found) {
        return String::literal("missing");
    }
    if (error) {
        return std::unexpected{fs_detail::path_error(
            KIRX_MSG("ファイル種別を確認できない", "cannot determine file type"), path, error)};
    }
    switch (type) {
        case file_type::regular:
            return String::literal("file");
        case file_type::directory:
            return String::literal("directory");
        case file_type::symlink:
            return String::literal("symlink");
        default:
            return String::literal("other");
    }
}

[[nodiscard]] inline std::expected<bool, String> fs_create_directories(const String& path) {
    const auto native = fs_detail::decode_path(path);
    if (!native) {
        return std::unexpected{native.error()};
    }
    std::error_code error;
    const bool created = std::filesystem::create_directories(*native, error);
    if (error) {
        return std::unexpected{fs_detail::path_error(
            KIRX_MSG("ディレクトリを作れない", "cannot create directories"), path, error)};
    }
    return created;
}

[[nodiscard]] inline std::expected<List<String>, String> fs_list_dir(const String& path) {
    const auto native = fs_detail::decode_path(path);
    if (!native) {
        return std::unexpected{native.error()};
    }
    std::vector<String> names;
    std::error_code error;
    for (auto it = std::filesystem::directory_iterator{*native, error};
         !error && it != std::filesystem::directory_iterator{}; it.increment(error)) {
        auto name = fs_detail::encode_path(it->path().filename());
        if (!name) {
            return std::unexpected{std::move(name.error())};
        }
        names.push_back(std::move(*name));
    }
    if (error) {
        return std::unexpected{fs_detail::path_error(
            KIRX_MSG("ディレクトリを列挙できない", "cannot list directory"), path, error)};
    }
    std::ranges::sort(names);
    return List<String>{std::move(names)};
}

} // namespace kirx::rt
