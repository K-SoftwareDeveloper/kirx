cmake_minimum_required(VERSION 3.25)
file(MAKE_DIRECTORY "${WORK}")
file(WRITE "${WORK}/input.kirx" [=[
i32 add(i32 x, i32 y) { return x + y; }
i32 factorial(i32 n) {
    if (n <= 1) { return 1; } else { return n * factorial(n - 1); }
}
i32 main() {
    int scale = 0;
    for (int i = 0; i < 10; i++) {
        if (i == 2) { continue; }
        if (i == 5) { break; }
        scale = add(scale, i);
    }
    while (scale > 7) { scale--; }
    return scale * factorial(3);
}
]=])
execute_process(COMMAND "${KIRX}" emit-llvm input.kirx WORKING_DIRECTORY "${WORK}"
    OUTPUT_FILE "${WORK}/test.ll" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CXX}" test.ll -o test.exe WORKING_DIRECTORY "${WORK}"
    COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${WORK}/test.exe" RESULT_VARIABLE result)
if(NOT result STREQUAL "42")
    message(FATAL_ERROR "LLVM program returned ${result}")
endif()
file(WRITE "${WORK}/unsupported.kirx" "void main() { println(1.25); }")
execute_process(COMMAND "${KIRX}" emit-llvm unsupported.kirx WORKING_DIRECTORY "${WORK}"
    RESULT_VARIABLE result OUTPUT_VARIABLE ir)
if(result EQUAL 0 OR NOT ir STREQUAL "")
    message(FATAL_ERROR "Unexpected IR for unsupported input")
endif()

find_program(CLANG_DRIVER clang)
if(CLANG_DRIVER)
    execute_process(COMMAND "${KIRX}" build input.kirx --llvm --release -o "llvm test.exe"
        WORKING_DIRECTORY "${WORK}" COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND "${WORK}/llvm test.exe" RESULT_VARIABLE built)
    execute_process(COMMAND "${KIRX}" run input.kirx --llvm --release
        WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE ran)
    if(NOT built STREQUAL "42" OR NOT ran STREQUAL "42")
        message(FATAL_ERROR "Unexpected LLVM build/run results ${built}, ${ran}")
    endif()
endif()


file(WRITE "${WORK}/output.kirx" [=[
void show(i64 n) { print("value%="); println(n); }
bool side() { println("unexpected"); return true; }
void main() {
    i64 n = 4000000000i64;
    n++;
    show(-n);
    u64 high = 18446744073709551615u64;
    println(high);
    bool ready = high > 1u64;
    println(ready || side());
    println(!ready && side());
    println("こんにちは");
}
]=])
execute_process(COMMAND "${KIRX}" emit-llvm output.kirx WORKING_DIRECTORY "${WORK}"
    OUTPUT_FILE "${WORK}/output.ll" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CXX}" output.ll -o output.exe WORKING_DIRECTORY "${WORK}"
    COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${WORK}/output.exe" OUTPUT_VARIABLE output COMMAND_ERROR_IS_FATAL ANY)
if(NOT output STREQUAL "value%=-4000000001\n18446744073709551615\ntrue\nfalse\nこんにちは\n")
    message(FATAL_ERROR "Unexpected LLVM output ${output}")
endif()
