// 標準ライブラリの関数（kirx/stdlib.hpp）のテスト。panic は runtime_panic_test.cpp で
// 確かめる。
#include "kirx/stdlib.hpp"

#include "kirx/defer.hpp"
#include "kirx/fs.hpp"
#include "platform/platform.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace rt = kirx::rt;
using rt::String;

namespace {

std::vector<std::string> texts(const rt::List<String>& list) {
    std::vector<std::string> result;
    for (const String& s : list) {
        result.emplace_back(s.view());
    }
    return result;
}

} // namespace

TEST_CASE("文字列を整える", "[runtime][stdlib]") {
    CHECK(rt::str_trim(String{" \t a b \n"}).view() == "a b");
    CHECK(rt::str_trim(String{"   "}).view().empty());
    const String padded{" \t長い日本語の文字列\r\n"};
    CHECK(rt::str_trim(padded).view() == "長い日本語の文字列");
    CHECK(rt::str_trim_start(padded).view() == "長い日本語の文字列\r\n");
    CHECK(rt::str_trim_end(padded).view() == " \t長い日本語の文字列");
    CHECK(padded.view() == " \t長い日本語の文字列\r\n");
    CHECK(rt::str_replace(String{"aaa"}, String{"aa"}, String{"b"}).view() == "ba");
    CHECK(rt::str_to_upper(String{"aあz"}).view() == "AあZ");
    CHECK(rt::str_repeat(String{"ab"}, 0).view().empty());
    CHECK(rt::str_slice(String{"aあb"}, 1, 4).view() == "あ");
    CHECK(rt::str_slice(String{"abc"}, 3, 3).view().empty());
}

#if !defined(_WIN32)
TEST_CASE("std.fs: リンク自体の種別とリンク先の列挙", "[runtime][stdlib]") {
    namespace fs = std::filesystem;
    const auto directory = kirx::platform::make_temp_dir("kirx-fs-");
    REQUIRE(directory.has_value());
    const rt::Defer cleanup{[&] {
        std::error_code error;
        fs::remove_all(*directory, error);
    }};
    const fs::path child = *directory / "child";
    fs::create_directory(child);
    const fs::path link = *directory / "link";
    fs::create_directory_symlink("child", link);
    const fs::path broken = *directory / "broken";
    fs::create_symlink("absent", broken);
    CHECK(rt::fs_kind(String{link.native()}).value().view() == "symlink");
    CHECK(rt::fs_kind(String{broken.native()}).value().view() == "symlink");
    CHECK(rt::fs_list_dir(String{link.native()}).value().size() == 0);
    CHECK_FALSE(rt::fs_create_directories(String{link.native()}).value());
    CHECK_FALSE(rt::fs_list_dir(String{broken.native()}).has_value());
#if defined(__linux__)
    fs::create_symlink("absent", *directory / std::string(1, static_cast<char>(0xFF)));
    CHECK_FALSE(rt::fs_list_dir(String{directory->native()}).has_value());
#endif
}
#endif

TEST_CASE("文字列を探す", "[runtime][stdlib]") {
    CHECK(rt::str_find(String{"abcabc"}, String{"c"}) == std::optional<std::int32_t>{2});
    CHECK(rt::str_find(String{"abc"}, String{""}) == std::optional<std::int32_t>{0});
    CHECK_FALSE(rt::str_find(String{"abc"}, String{"d"}).has_value());
}

TEST_CASE("行に分けてつなげる", "[runtime][stdlib]") {
    CHECK(texts(rt::str_lines(String{"a\nb\r\n\nc"})) ==
          std::vector<std::string>{"a", "b", "", "c"});
    CHECK(texts(rt::str_lines(String{"a\n"})) == std::vector<std::string>{"a"});
    CHECK(texts(rt::str_lines(String{""})).empty());
    CHECK(rt::str_join(rt::List<String>{String{"x"}, String{"y"}}, String{", "}).view() == "x, y");
    CHECK(rt::str_join(rt::List<String>{}, String{","}).view().empty());
}

TEST_CASE("文字列を数として読む", "[runtime][stdlib]") {
    CHECK(rt::str_parse_int(String{"+42"}) == std::optional<std::int32_t>{42});
    CHECK(rt::str_parse_int(String{"-2147483648"}) == std::optional<std::int32_t>{INT32_MIN});
    CHECK_FALSE(rt::str_parse_int(String{"2147483648"}).has_value());
    CHECK_FALSE(rt::str_parse_int(String{""}).has_value());
    CHECK_FALSE(rt::str_parse_int(String{" 1"}).has_value());
    CHECK_FALSE(rt::str_parse_int(String{"+-1"}).has_value());
    CHECK(rt::str_parse_float(String{"1e3"}) == std::optional<double>{1000.0});
    CHECK_FALSE(rt::str_parse_float(String{"1.5x"}).has_value());
}

TEST_CASE("文字を調べる", "[runtime][stdlib]") {
    CHECK(rt::char_is_whitespace(U'　'));
    CHECK_FALSE(rt::char_is_alpha(U'あ'));
    CHECK(rt::char_to_upper(U'あ') == U'あ');
    CHECK(rt::char_to_string(U'あ').view() == "あ");
}

TEST_CASE("数学の関数", "[runtime][stdlib]") {
    CHECK(rt::math_abs(std::int64_t{-5}) == 5);
    CHECK(rt::math_min(3, -1) == -1);
    CHECK(rt::math_max(2.0, 3.0) == 3.0);
    CHECK(rt::math_round(-2.5) == -3.0);
}
