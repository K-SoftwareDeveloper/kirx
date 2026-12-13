#include "kirx/json.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace rt = kirx::rt;
using rt::String;

TEST_CASE("std.json: round trip and Unicode", "[runtime][json]") {
    const auto input =
        rt::json_parse(String{R"({"z":"\uD83D\uDE03\u0000\n","a":[null,false,1.0]})"});
    REQUIRE(input.has_value());
    const auto text = rt::json_as_string(rt::json_get(*input, String{"z"}).value());
    REQUIRE(text.has_value());
    CHECK(text->view() == std::string_view{"😃\0\n", 6});
    const String serialized = rt::json_stringify(*input);
    CHECK(serialized.view() == R"({"a":[null,false,1.0],"z":"😃\u0000\u000a"})");
    CHECK(rt::json_stringify(rt::json_parse(serialized).value()).view() == serialized.view());
    CHECK(rt::json_stringify(rt::json_text(String{R"(" \ /)"}).value()).view() == R"("\" \\ /")");

    const auto updated = rt::json_set(*input, String{"existing_null"}, rt::json_null());
    REQUIRE(updated.has_value());
    CHECK_FALSE(rt::json_get(*input, String{"existing_null"}).has_value());
    const auto member = rt::json_get(*updated, String{"existing_null"});
    REQUIRE(member.has_value());
    CHECK(rt::json_kind(*member).view() == "null");
}

TEST_CASE("std.json: exact integers and finite floating-point values", "[runtime][json]") {
    const auto small = rt::json_parse(String{"-9223372036854775808"}).value();
    const auto big = rt::json_parse(String{"18446744073709551615"}).value();
    CHECK(rt::json_as_i64(small) == std::numeric_limits<std::int64_t>::min());
    CHECK(rt::json_as_u64(big) == std::numeric_limits<std::uint64_t>::max());
    CHECK_FALSE(rt::json_as_i64(big).has_value());
    CHECK_FALSE(rt::json_as_u64(small).has_value());
    CHECK(rt::json_stringify(small).view() == "-9223372036854775808");
    CHECK(rt::json_stringify(big).view() == "18446744073709551615");

    const auto fraction = rt::json_parse(String{"-1.25e2"}).value();
    CHECK(rt::json_as_f64(fraction) == -125.0);
    CHECK_FALSE(rt::json_as_i64(fraction).has_value());
    CHECK(rt::json_stringify(fraction).view() == "-125.0");
    CHECK(rt::json_stringify(rt::json_parse(String{"-0.0"}).value()).view() == "-0.0");
    CHECK_FALSE(rt::json_number(std::numeric_limits<double>::infinity()).has_value());
    CHECK_FALSE(rt::json_number(std::numeric_limits<double>::quiet_NaN()).has_value());
}

TEST_CASE("std.json: rejects malformed inputs with byte positions", "[runtime][json]") {
    const std::string_view inputs[] = {"",
                                       "[",
                                       "[1,]",
                                       "[1 2]",
                                       R"({"a":1,"\u0061":2})",
                                       R"({"a":1,})",
                                       R"({"a" 1})",
                                       R"({"a":1 "b":2})",
                                       R"("\uDE03")",
                                       R"("\uD800x")",
                                       R"("\uD800\u0100")",
                                       R"("\u00Q0")",
                                       R"("\x")",
                                       "\"line\nbreak\"",
                                       "\"unterminated",
                                       "true false",
                                       "1.",
                                       "01",
                                       "-01",
                                       "+1",
                                       "1e+",
                                       "1e309",
                                       "18446744073709551616",
                                       "-9223372036854775809"};
    for (const std::string_view text : inputs) {
        CAPTURE(text);
        CHECK_FALSE(rt::json_parse(String{text}).has_value());
    }
    const auto unexpected = rt::json_parse(String{"[1,]"});
    REQUIRE_FALSE(unexpected.has_value());
    CHECK(unexpected.error().view().starts_with("byte 4:"));
    const auto invalid = rt::json_parse(String{"[\"\xc0\x80\"]"});
    REQUIRE_FALSE(invalid.has_value());
    CHECK(invalid.error().view().starts_with("byte 3:"));
    CHECK_FALSE(rt::json_text(String{"\xc0\x80"}).has_value());
    CHECK_FALSE(rt::json_set(rt::json_object(), String{"\xc0\x80"}, rt::json_null()).has_value());
    CHECK_FALSE(rt::json_set(rt::json_null(), String{"key"}, rt::json_null()).has_value());
}

TEST_CASE("std.json: limits nesting for parsed and constructed values", "[runtime][json]") {
    std::string input(128, '[');
    input += "null";
    input.append(128, ']');
    const auto limit = rt::json_parse(String{input});
    REQUIRE(limit.has_value());
    CHECK(rt::json_stringify(*limit).view() == input);
    CHECK_FALSE(rt::json_parse(String{"[" + input + "]"}).has_value());
    rt::JsonArray entries(std::vector<rt::Json>{*limit});
    CHECK_FALSE(rt::json_array(entries).has_value());
    CHECK_FALSE(rt::json_set(rt::json_object(), String{"deep"}, *limit).has_value());
}
