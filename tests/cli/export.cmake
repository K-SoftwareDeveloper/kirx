cmake_minimum_required(VERSION 3.25)
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
file(WRITE "${WORK}/lib.kirx" "import math.ops;\npublic i32 answer() { return ops.add(40, 2); }\n")
file(WRITE "${WORK}/math/ops.kirx" "public i32 add(i32 a, i32 b) { return a + b; }\n")
file(WRITE "${WORK}/host.cpp" [=[
#include "main.hpp"
int main() { return ks::f_answer() == 42 ? 0 : 1; }
]=])
execute_process(COMMAND "${KIRX}" export-cpp lib.kirx -o generated
    WORKING_DIRECTORY "${WORK}" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${KIRX}" export-cpp lib.kirx -o generated
    WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE result)
if(result EQUAL 0)
    message(FATAL_ERROR "Overwrote existing directory")
endif()
execute_process(COMMAND "${CXX}" -std=c++23 "-I${RUNTIME}" -Igenerated host.cpp
    generated/main.cpp generated/math/ops.cpp -o host.exe
    WORKING_DIRECTORY "${WORK}" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${WORK}/host.exe" COMMAND_ERROR_IS_FATAL ANY)
