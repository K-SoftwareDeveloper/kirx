cmake_minimum_required(VERSION 3.25)
file(MAKE_DIRECTORY "${WORK}")
file(WRITE "${WORK}/input.kirx" [=[
i32 add(i32 x, i32 y) { return x + y; }
i32 factorial(i32 n) {
    if (n <= 1) { return 1; } else { return n * factorial(n - 1); }
}
i32 main() {
    auto scale = add(5, 2);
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
file(WRITE "${WORK}/unsupported.kirx" "void main() { println(42); }")
execute_process(COMMAND "${KIRX}" emit-llvm unsupported.kirx WORKING_DIRECTORY "${WORK}"
    RESULT_VARIABLE result OUTPUT_VARIABLE ir)
if(result EQUAL 0 OR NOT ir STREQUAL "")
    message(FATAL_ERROR "Unexpected IR for unsupported input")
endif()
