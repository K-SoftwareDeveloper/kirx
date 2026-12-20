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
file(WRITE "${WORK}/unsupported.kirx" "struct Item { static string name = \"test\"; } void main() { println(Item.name); }")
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

find_program(CLANGXX_DRIVER clang++)
if(CLANG_DRIVER AND CLANGXX_DRIVER)
    foreach(sample integers floats fizzbuzz function_features ref_params aggregate_values structs arrays array_defer
                   strings string_interpolation text_lifetime defer params unique_struct lists list_snapshot range_for tuples chars set_snapshot maps map_snapshot
                   optionals enums enum_payload match result unwrap unused_result vector2d word_count variant_paths
                   lambda lambda_ref lambda_capture match_in_expr implicit_field_assignment list_methods parallel_image callable_paths generics generic_stack
                   interface shapes dispatch_paths std_math std_simd std_string guide_tour generic_records_dispatch
                   classes inheritance raii unique_drop unique_fields unique_capture weak weak_cycle tree try move_last_use)
        set(source "${CMAKE_CURRENT_LIST_DIR}/../cases/${sample}.kirx")
        execute_process(COMMAND "${KIRX}" run "${source}" --release
            OUTPUT_VARIABLE reference COMMAND_ERROR_IS_FATAL ANY)
        execute_process(COMMAND "${KIRX}" run "${source}" --release --llvm
            OUTPUT_VARIABLE actual COMMAND_ERROR_IS_FATAL ANY)
        if(NOT actual STREQUAL reference)
            message(FATAL_ERROR "${sample} differs between LLVM and C++\n${actual}\n${reference}")
        endif()
    endforeach()

    file(WRITE "${WORK}/edge.kirx" [=[
void main() {
    int minimum = -2147483648;
    println(minimum / -1);
    println(minimum % -1);
    println(i32(1e80));
    println(u8(-2.5));
    println(i32(0.0 / 0.0));
    println(1 << 33u64);
    println(u8(1) << 9);
    println(1.0 != 0.0 / 0.0);
}
]=])
    execute_process(COMMAND "${KIRX}" run edge.kirx --release --llvm
        WORKING_DIRECTORY "${WORK}" OUTPUT_VARIABLE edge COMMAND_ERROR_IS_FATAL ANY)
    if(NOT edge STREQUAL "-2147483648\n0\n2147483647\n0\n0\n2\n2\ntrue\n")
        message(FATAL_ERROR "Unexpected numeric edge results ${edge}")
    endif()
    file(WRITE "${WORK}/zero.kirx" "void main() {\n    println(42 / 0);\n}\n")
    execute_process(COMMAND "${KIRX}" run zero.kirx --release --llvm
        WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE zero ERROR_VARIABLE diagnostic)
    if(NOT zero STREQUAL "101" OR NOT diagnostic MATCHES "zero[.]kirx:2")
        message(FATAL_ERROR "Unexpected division by zero result ${zero} ${diagnostic}")
    endif()

    foreach(index -1 2 18446744073709551615u64 list_negative list_end pop missing_key null_unwrap err_unwrap ok_unwrap)
        set(init "List<int> a = []")
        if(index STREQUAL "null_unwrap")
            set(init "int? a = null")
            set(access "a.unwrap()")
        elseif(index STREQUAL "err_unwrap")
            set(init "Result<int, int> a = Err(9)")
            set(access "a.unwrap()")
        elseif(index STREQUAL "ok_unwrap")
            set(init "Result<int, int> a = Ok(1)")
            set(access "a.unwrap_err()")
        elseif(index STREQUAL "missing_key")
            set(init "Map<int, int> a = []")
            set(access "a[1]")
        elseif(index STREQUAL "pop")
            set(access "a.pop()")
        elseif(index STREQUAL "list_negative")
            set(access "a[-1]")
        elseif(index STREQUAL "list_end")
            set(access "a[0]")
        else()
            set(init "int[2] a = []")
            set(access "a[${index}]")
        endif()
        file(WRITE "${WORK}/bounds.kirx" "void main() {\n    ${init};\n    println(${access});\n}\n")
        foreach(backend native llvm)
            set(flags)
            if(backend STREQUAL "llvm")
                set(flags --llvm)
            endif()
            execute_process(COMMAND "${KIRX}" run bounds.kirx --release ${flags}
                WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE result ERROR_VARIABLE diagnostic)
            if(NOT result STREQUAL "101" OR NOT diagnostic MATCHES "bounds[.]kirx:3")
                message(FATAL_ERROR "Unexpected ${backend} bounds result ${index} ${result} ${diagnostic}")
            endif()
            # Ignore platform-specific compiler warnings and path prefixes.
            string(REGEX MATCH "panic: [^\n]+" diagnostic "${diagnostic}")
            if(NOT diagnostic)
                message(FATAL_ERROR "Missing bounds panic")
            endif()
            if(backend STREQUAL "native")
                set(expected "${diagnostic}")
            elseif(NOT diagnostic STREQUAL expected)
                message(FATAL_ERROR "Different bounds diagnostics: ${expected} vs ${diagnostic}")
            endif()
        endforeach()
    endforeach()
endif()
