#include "sema/stdlib.hpp"

#include <array>
#include <span>
#include <string_view>

namespace kirx::sema {

namespace {

constexpr NativeFunction method(std::string_view receiver, std::string_view name,
                                std::string_view signature, std::string_view runtime) {
    return {
        .module = {},
        .receiver = receiver,
        .name = name,
        .signature = signature,
        .runtime = runtime,
    };
}

constexpr NativeFunction function(std::string_view module, std::string_view name,
                                  std::string_view signature, std::string_view runtime) {
    return {
        .module = module,
        .receiver = {},
        .name = name,
        .signature = signature,
        .runtime = runtime,
    };
}

constexpr std::array kFunctions{
    function("memory", "reset_cow_stats", "void()", "memory_reset_cow_stats"),
    function("memory", "list_cow_stats", "Tuple<u64, u64>()", "memory_list_cow_stats"),
    function("memory", "map_cow_stats", "Tuple<u64, u64>()", "memory_map_cow_stats"),
    function("memory", "set_cow_stats", "Tuple<u64, u64>()", "memory_set_cow_stats"),
    function("memory", "aligned_buffer", "List<u8>?(int, int, int)", "memory_aligned_buffer"),
    function("memory", "with_arena", "bool(int, Callback<int>)", "memory_with_arena"),
    function("memory", "reset_arena", "bool(int)", "memory_reset_arena"),
    function("memory", "arena_used", "int?(int)", "memory_arena_used"),
    // ---- std.string: 文字列 -------------------------------------------------------------
    // 前後の空白（スペース・タブ・改行）を取り除く
    method("string", "trim", "string()", "str_trim"),
    method("string", "trim_start", "string()", "str_trim_start"),
    method("string", "trim_end", "string()", "str_trim_end"),
    method("string", "starts_with", "bool(string)", "str_starts_with"),
    method("string", "ends_with", "bool(string)", "str_ends_with"),
    // 最初に現れる位置（バイト単位）。なければ null
    method("string", "find", "int?(string)", "str_find"),
    // すべて置き換える
    method("string", "replace", "string(string, string)", "str_replace"),
    // ASCII の英字だけを変える
    method("string", "to_upper", "string()", "str_to_upper"),
    method("string", "to_lower", "string()", "str_to_lower"),
    method("string", "repeat", "string(int)", "str_repeat"),
    // [start, end) のバイトの部分。範囲外や文字の途中なら panic
    method("string", "slice", "string(int, int)", "str_slice"),
    // 改行（\n、\r\n）で区切る。最後の改行の後ろは空の行にしない
    method("string", "lines", "List<string>()", "str_lines"),
    method("string", "is_empty", "bool()", "str_is_empty"),
    // UTF-8 のバイトの並び
    method("string", "bytes", "List<u8>()", "str_bytes"),
    // 終わりに 0 を付けたバイトの並び（C の関数に `*const u8` として渡す）
    method("string", "c_bytes", "List<u8>()", "str_c_bytes"),
    // バイトの並びを UTF-8 の文字列として読む。正しくなければ null
    method("List<u8>", "utf8", "string?()", "bytes_utf8"),
    // 10 進の整数・小数として読む。読めなければ null
    method("string", "parse_int", "int?()", "str_parse_int"),
    method("string", "parse_float", "f64?()", "str_parse_float"),
    method("List<string>", "join", "string(string)", "str_join"),

    // ---- std.string: 文字 ---------------------------------------------------------------
    method("char", "is_digit", "bool()", "char_is_digit"),
    method("char", "is_alpha", "bool()", "char_is_alpha"),
    method("char", "is_whitespace", "bool()", "char_is_whitespace"),
    method("char", "to_upper", "char()", "char_to_upper"),
    method("char", "to_lower", "char()", "char_to_lower"),
    method("char", "to_string", "string()", "char_to_string"),

    // ---- std.math -----------------------------------------------------------------------
    function("math", "sqrt", "f64(f64)", "math_sqrt"),
    function("math", "pow", "f64(f64, f64)", "math_pow"),
    function("math", "exp", "f64(f64)", "math_exp"),
    function("math", "log", "f64(f64)", "math_log"),
    function("math", "log10", "f64(f64)", "math_log10"),
    function("math", "sin", "f64(f64)", "math_sin"),
    function("math", "cos", "f64(f64)", "math_cos"),
    function("math", "tan", "f64(f64)", "math_tan"),
    function("math", "atan2", "f64(f64, f64)", "math_atan2"),
    function("math", "floor", "f64(f64)", "math_floor"),
    function("math", "ceil", "f64(f64)", "math_ceil"),
    function("math", "round", "f64(f64)", "math_round"),
    function("math", "abs", "int(int)", "math_abs"),
    function("math", "abs", "i64(i64)", "math_abs"),
    function("math", "abs", "f64(f64)", "math_abs"),
    function("math", "min", "int(int, int)", "math_min"),
    function("math", "min", "i64(i64, i64)", "math_min"),
    function("math", "min", "f64(f64, f64)", "math_min"),
    function("math", "max", "int(int, int)", "math_max"),
    function("math", "max", "i64(i64, i64)", "math_max"),
    function("math", "max", "f64(f64, f64)", "math_max"),
    function("math", "pi", "f64()", "math_pi"),

    // ---- std.io -------------------------------------------------------------------------
    // 失敗したときの Err はエラーの説明（パスを含む）
    function("io", "read_file", "Result<string, string>(string)", "io_read_file"),
    function("io", "write_file", "Result<void, string>(string, string)", "io_write_file"),
    function("io", "append_file", "Result<void, string>(string, string)", "io_append_file"),
    function("io", "file_exists", "bool(string)", "io_file_exists"),
    // バイナリのファイルの読み書き
    function("io", "read_bytes", "Result<List<u8>, string>(string)", "io_read_bytes"),
    function("io", "write_bytes", "Result<void, string>(string, List<u8>)", "io_write_bytes"),
    // 標準入力から 1 行（改行を除く）。終わりなら null
    function("io", "read_line", "string?()", "io_read_line"),
    // 標準エラー出力に改行付きで書く
    function("io", "eprintln", "void(string)", "io_eprintln"),

    // ---- std.fs -------------------------------------------------------------------------
    function("fs", "join", "Result<string, string>(string, string)", "fs_join"),
    function("fs", "parent", "Result<string, string>(string)", "fs_parent"),
    function("fs", "filename", "Result<string, string>(string)", "fs_filename"),
    function("fs", "kind", "Result<string, string>(string)", "fs_kind"),
    function("fs", "create_directories", "Result<bool, string>(string)", "fs_create_directories"),
    function("fs", "list_dir", "Result<List<string>, string>(string)", "fs_list_dir"),

    // ---- std.json -----------------------------------------------------------------------
    function("json", "parse", "Result<json.Value, string>(string)", "json_parse"),
    function("json", "stringify", "string(json.Value)", "json_stringify"),
    function("json", "kind", "string(json.Value)", "json_kind"),
    function("json", "null_value", "json.Value()", "json_null"),
    function("json", "boolean", "json.Value(bool)", "json_boolean"),
    function("json", "integer", "json.Value(i64)", "json_integer"),
    function("json", "unsigned_integer", "json.Value(u64)", "json_unsigned"),
    function("json", "number", "Result<json.Value, string>(f64)", "json_number"),
    function("json", "text", "Result<json.Value, string>(string)", "json_text"),
    function("json", "array", "Result<json.Value, string>(List<json.Value>)", "json_array"),
    function("json", "object", "json.Value()", "json_object"),
    function("json", "as_bool", "bool?(json.Value)", "json_as_bool"),
    function("json", "as_i64", "i64?(json.Value)", "json_as_i64"),
    function("json", "as_u64", "u64?(json.Value)", "json_as_u64"),
    function("json", "as_f64", "f64?(json.Value)", "json_as_f64"),
    function("json", "as_string", "string?(json.Value)", "json_as_string"),
    function("json", "as_array", "List<json.Value>?(json.Value)", "json_as_array"),
    function("json", "keys", "List<string>?(json.Value)", "json_keys"),
    function("json", "get", "json.Value?(json.Value, string)", "json_get"),
    function("json", "set", "Result<json.Value, string>(json.Value, string, json.Value)", "json_set"),

    // ---- std.process --------------------------------------------------------------------
    function("process", "run", "Result<Tuple<i64, List<u8>, List<u8>>, string>(string, List<string>, string?)",
             "process_run"),

    // ---- std.test（`kirx test`） -----------------------------------------------------
    // 条件が false なら、そのテストを失敗にする（panic）
    function("test", "assert", "void(bool)", "test_assert"),
    function("test", "assert_eq", "void(int, int)", "test_assert_eq"),
    function("test", "assert_eq", "void(i64, i64)", "test_assert_eq"),
    function("test", "assert_eq", "void(f64, f64)", "test_assert_eq"),
    function("test", "assert_eq", "void(bool, bool)", "test_assert_eq"),
    function("test", "assert_eq", "void(char, char)", "test_assert_eq"),
    function("test", "assert_eq", "void(string, string)", "test_assert_eq"),
    function("test", "assert_ne", "void(int, int)", "test_assert_ne"),
    function("test", "assert_ne", "void(i64, i64)", "test_assert_ne"),
    function("test", "assert_ne", "void(f64, f64)", "test_assert_ne"),
    function("test", "assert_ne", "void(bool, bool)", "test_assert_ne"),
    function("test", "assert_ne", "void(char, char)", "test_assert_ne"),
    function("test", "assert_ne", "void(string, string)", "test_assert_ne"),
    function("test", "fail", "void(string)", "test_fail"),

    // ---- std.time -----------------------------------------------------------------------
    // 単調な時計（戻らない）の、ある時点からの秒数・ミリ秒。経過時間を測るのに使う
    function("time", "monotonic", "f64()", "time_monotonic"),
    function("time", "millis", "i64()", "time_millis"),
    // 指定した秒数だけ待つ
    function("time", "sleep", "void(f64)", "time_sleep"),
};

} // namespace

std::span<const NativeFunction> native_functions() {
    return kFunctions;
}

bool is_native_module(std::string_view name) {
    return name == "math" || name == "io" || name == "fs" || name == "string" || name == "test" ||
           name == "thread" || name == "time" || name == "json" || name == "process" ||
           name == "memory";
}

} // namespace kirx::sema
