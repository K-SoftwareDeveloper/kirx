cmake_minimum_required(VERSION 3.25)

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/child dir 日本語")
file(WRITE "${WORK}/marker.txt" "parent\n")
file(WRITE "${WORK}/child dir 日本語/marker.txt" "child\n")
file(COPY_FILE "${PROBE}" "${WORK}/process helper 日本語.exe")
file(WRITE "${WORK}/with spaces and no native format.exe" "ordinary text\n")
if(NOT CMAKE_HOST_WIN32)
    file(CHMOD "${WORK}/process helper 日本語.exe"
               "${WORK}/with spaces and no native format.exe"
        PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
endif()
file(WRITE "${WORK}/run.kirx" [=[
import std.io;
import std.process;
import std.test;
import std.thread;

void check(string? cwd, string expected) {
    List<string> args = ["", "two words", "say \"hello\"", "日本語📁", "end slash\\", "mix\\\"quote", "$HOME * &"];
    auto result = process.run("./process helper 日本語.exe", args, cwd).unwrap();
    test.assert_eq(result.0, 23i64);
    test.assert_eq(result.1.len, expected.len + 150003);
    test.assert(result.1.utf8().unwrap().starts_with(expected + "\r\n" + [u8(0)].utf8().unwrap()));
    test.assert_eq(int(result.1[result.1.len - 1]), 111);
    test.assert_eq(result.2.len, 150001);
    test.assert_eq(int(result.2[0]), 101);
    test.assert_eq(int(result.2[150000]), 255);
}

void main() {
    thread.scope((s) {
        auto first = s.spawn(() { check("child dir 日本語", "child"); });
        auto second = s.spawn(() { check(null, "parent"); });
        first.join();
        second.join();
    });
    test.assert_eq(io.read_file("marker.txt").unwrap(), "parent\n");
    test.assert(process.run("./missing.exe", [], null).is_err());
    test.assert(process.run("./process helper 日本語.exe", [], "missing directory").is_err());
    test.assert(process.run("./with spaces and no native format.exe", [], null).is_err());
    test.assert(process.run("./process helper 日本語.exe", [[u8(0)].utf8().unwrap()], null).is_err());
    println("process streams and status verified");
}
]=])
execute_process(COMMAND "${KIRX}" run run.kirx
    WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT code EQUAL 0 OR NOT out STREQUAL "process streams and status verified\n")
    message(FATAL_ERROR "std.process failed (${code}): ${out}${err}")
endif()
