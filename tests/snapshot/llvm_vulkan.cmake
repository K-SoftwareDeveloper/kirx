# Run the original fixtures in separate build directories: shader inputs are
# untouched, generated images and target/ never land in the source tree.
cmake_minimum_required(VERSION 3.25)
if(NOT KIRX OR NOT PROJECT OR NOT WORK OR NOT SAMPLE MATCHES "^(triangle_raw|offscreen)$")
    message(FATAL_ERROR "KIRX, PROJECT, WORK and a supported SAMPLE are required")
endif()

# The fixtures encode reference results in // expect: annotations. Don't
# consider matching failures or two blank renders a success.
file(STRINGS "${PROJECT}/src/main.kirx" expected_lines REGEX "// expect: ")
set(expected "")
foreach(line IN LISTS expected_lines)
    string(REGEX REPLACE "^.*// expect: " "" value "${line}")
    string(APPEND expected "${value}\n")
endforeach()
if(expected STREQUAL "")
    message(FATAL_ERROR "No pixel checks in ${PROJECT}/src/main.kirx")
endif()

file(REMOVE_RECURSE "${WORK}")
foreach(backend cpp llvm)
    set(copy "${WORK}/${backend}")
    file(MAKE_DIRECTORY "${copy}")
    file(COPY "${PROJECT}/" DESTINATION "${copy}"
        PATTERN "target" EXCLUDE PATTERN "triangle.ppm" EXCLUDE)
    set(flags "")
    if(backend STREQUAL "llvm")
        set(flags --llvm)
    endif()
    execute_process(COMMAND "${KIRX}" run --release ${flags}
        WORKING_DIRECTORY "${copy}"
        RESULT_VARIABLE code OUTPUT_VARIABLE output ERROR_VARIABLE diagnostics TIMEOUT 420)
    if(NOT code STREQUAL "0" OR NOT output STREQUAL expected)
        message(FATAL_ERROR
            "${SAMPLE} (${backend}): exit ${code}\n"
            "Expected output:\n${expected}Actual output:\n${output}Stderr:\n${diagnostics}")
    endif()
    if(NOT SAMPLE STREQUAL "triangle_raw")
        continue()
    endif()

    # triangle_raw checks individual GPU pixels itself. Also assert the
    # complete image matches the other backend on this same Vulkan driver.
    set(image "${copy}/triangle.ppm")
    if(NOT EXISTS "${image}")
        message(FATAL_ERROR "${backend} did not produce the readback image")
    endif()
    file(SIZE "${image}" bytes)
    file(READ "${image}" header LIMIT 13)
    if(NOT bytes EQUAL 9229 OR NOT header STREQUAL "P6\n64 48\n255\n")
        message(FATAL_ERROR "${backend} produced an invalid 64x48 RGB image (${bytes} bytes)")
    endif()
    file(SHA256 "${image}" hash)
    if(backend STREQUAL "cpp")
        set(reference "${hash}")
    elseif(NOT hash STREQUAL reference)
        message(FATAL_ERROR "Vulkan readback differs between C++ and LLVM (see ${WORK})")
    endif()
endforeach()
