# Compile-fail test driver.
#
# Compiles SOURCE with the project compiler and standard.
# The test passes iff compilation fails AND the diagnostic
# output contains the EXPECT substring. A source that
# compiles, or fails with an unrelated diagnostic, fails
# the test.
#
# Inputs (cmake -D):
#   SOURCE        file to compile
#   EXPECT        substring required in the diagnostic
#   CXX_COMPILER  compiler executable
#   CXX_STANDARD  17, 20, or 23 (empty means 17)
#   INCLUDE_DIR   parley include directory
#   EXTRA_INCLUDES  semicolon-separated implicit include
#                   directories of the project compiler.
#                   A bare cl.exe invocation does not know
#                   where the standard library headers
#                   live (the Visual Studio generator
#                   supplies them per project), so the
#                   MSVC path needs them spelled out.

if(NOT CXX_STANDARD)
    set(CXX_STANDARD 17)
endif()

set(OUT_OBJ "${CMAKE_CURRENT_BINARY_DIR}/compile_fail_probe.o")

if(CXX_COMPILER MATCHES "cl\\.exe$" OR CXX_COMPILER MATCHES "cl$")
    set(CMD "${CXX_COMPILER}" "/std:c++${CXX_STANDARD}" /EHsc /nologo
        "/I${INCLUDE_DIR}")
    foreach(DIR IN LISTS EXTRA_INCLUDES)
        list(APPEND CMD "/I${DIR}")
    endforeach()
    list(APPEND CMD /c "${SOURCE}" "/Fo${OUT_OBJ}")
else()
    set(CMD "${CXX_COMPILER}" "-std=c++${CXX_STANDARD}" "-I${INCLUDE_DIR}"
        -c "${SOURCE}" -o "${OUT_OBJ}")
endif()

execute_process(
    COMMAND ${CMD}
    RESULT_VARIABLE RESULT
    OUTPUT_VARIABLE STDOUT
    ERROR_VARIABLE STDERR)

if(RESULT EQUAL 0)
    message(FATAL_ERROR
        "compile-fail test failed: ${SOURCE} compiled successfully, "
        "but it must not compile")
endif()

set(ALL_OUTPUT "${STDOUT}\n${STDERR}")
string(FIND "${ALL_OUTPUT}" "${EXPECT}" FOUND_AT)
if(FOUND_AT EQUAL -1)
    message(FATAL_ERROR
        "compile-fail test failed: diagnostic for ${SOURCE} does not "
        "contain '${EXPECT}'.\n--- compiler output ---\n${ALL_OUTPUT}")
endif()

message(STATUS "compile-fail ok: ${SOURCE} rejected with '${EXPECT}'")
