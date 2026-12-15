cmake_minimum_required(VERSION 3.25)
find_program(CLANG_DRIVER clang)
if(NOT CLANG_DRIVER)
    return()
endif()
file(MAKE_DIRECTORY "${WORK}")
file(WRITE "${WORK}/input.txt" "hi\n")
file(WRITE "${WORK}/child.kirx" [=[
import std.io;
int main() {
    print(io.read_file("marker.txt").unwrap());
    io.eprintln("child error");
    return 23;
}
]=])
execute_process(COMMAND "${KIRX}" build child.kirx --release -o child.exe
    WORKING_DIRECTORY "${WORK}" COMMAND_ERROR_IS_FATAL ANY)
set(ENV{KIRX_LANG} ja)
foreach(sample std_io bytes_and_time llvm_files)
    set(source "${CMAKE_CURRENT_LIST_DIR}/../cases/${sample}.kirx")
    if(sample STREQUAL "llvm_files")
        set(source "${CMAKE_CURRENT_LIST_DIR}/llvm_files.kirx")
    endif()
    foreach(backend native llvm)
        set(dir "${WORK}/${sample}-${backend}")
        file(REMOVE_RECURSE "${dir}")
        file(MAKE_DIRECTORY "${dir}/child-dir")
        file(WRITE "${dir}/child-dir/marker.txt" "child output")
        file(COPY "${WORK}/child.exe" DESTINATION "${dir}")
        set(flags)
        if(backend STREQUAL "llvm")
            set(flags --llvm)
        endif()
        execute_process(COMMAND "${KIRX}" build "${source}" --release ${flags} -o test.exe
            WORKING_DIRECTORY "${dir}" COMMAND_ERROR_IS_FATAL ANY)
        execute_process(COMMAND "${dir}/test.exe" WORKING_DIRECTORY "${dir}"
            INPUT_FILE "${WORK}/input.txt" OUTPUT_VARIABLE output ERROR_VARIABLE diagnostic
            COMMAND_ERROR_IS_FATAL ANY)
        if(backend STREQUAL "native")
            set(expected "${output}")
            set(stderr "${diagnostic}")
        elseif(NOT output STREQUAL expected OR NOT diagnostic STREQUAL stderr)
            message(FATAL_ERROR "${sample} differs: ${output} / ${diagnostic} vs ${expected} / ${stderr}")
        endif()
    endforeach()
endforeach()
