# Compile-fail test driver.
#
# Builds SOURCE as a one-file CMake project with the
# project generator, compiler, and C++ standard. The
# test passes iff the build fails AND the diagnostic
# output contains the EXPECT substring. A source that
# compiles, or fails with an unrelated diagnostic, fails
# the test.
#
# A scratch project (rather than a bare compiler call)
# is deliberate: multi-config generators such as Visual
# Studio supply include paths, flags, and runtime
# selection per project, so a direct cl.exe invocation
# cannot even find <cstdint>. Building through CMake
# keeps the harness honest on every generator.
#
# Inputs (cmake -D):
#   SOURCE        file to compile
#   EXPECT        substring required in the diagnostic
#   CXX_COMPILER  compiler executable (ignored by
#                 Visual Studio generators)
#   CXX_STANDARD  17, 20, or 23 (empty means 17)
#   INCLUDE_DIR   parley include directory
#   GENERATOR     CMake generator of the outer build
#   GENERATOR_PLATFORM  generator platform, may be empty

if(NOT CXX_STANDARD)
    set(CXX_STANDARD 17)
endif()

get_filename_component(SOURCE_STEM "${SOURCE}" NAME_WE)
set(WORK_DIR "${CMAKE_CURRENT_BINARY_DIR}/parley_cf_${SOURCE_STEM}")
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}/src")

file(WRITE "${WORK_DIR}/src/CMakeLists.txt" "
cmake_minimum_required(VERSION 3.16)
project(parley_compile_fail_probe CXX)
add_library(probe OBJECT \"${SOURCE}\")
target_include_directories(probe PRIVATE \"${INCLUDE_DIR}\")
target_compile_features(probe PRIVATE cxx_std_${CXX_STANDARD})
")

set(CONFIGURE_CMD "${CMAKE_COMMAND}"
    -S "${WORK_DIR}/src" -B "${WORK_DIR}/build")
if(GENERATOR)
    list(APPEND CONFIGURE_CMD -G "${GENERATOR}")
endif()
if(GENERATOR_PLATFORM)
    list(APPEND CONFIGURE_CMD -A "${GENERATOR_PLATFORM}")
endif()
if(CXX_COMPILER AND NOT GENERATOR MATCHES "Visual Studio")
    list(APPEND CONFIGURE_CMD "-DCMAKE_CXX_COMPILER=${CXX_COMPILER}")
endif()

execute_process(
    COMMAND ${CONFIGURE_CMD}
    RESULT_VARIABLE CONFIGURE_RESULT
    OUTPUT_VARIABLE CONFIGURE_STDOUT
    ERROR_VARIABLE CONFIGURE_STDERR)
if(NOT CONFIGURE_RESULT EQUAL 0)
    message(FATAL_ERROR
        "compile-fail harness could not configure its probe "
        "project for ${SOURCE}:\n${CONFIGURE_STDOUT}\n${CONFIGURE_STDERR}")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" --build "${WORK_DIR}/build"
    RESULT_VARIABLE BUILD_RESULT
    OUTPUT_VARIABLE BUILD_STDOUT
    ERROR_VARIABLE BUILD_STDERR)

if(BUILD_RESULT EQUAL 0)
    message(FATAL_ERROR
        "compile-fail test failed: ${SOURCE} compiled successfully, "
        "but it must not compile")
endif()

set(ALL_OUTPUT "${BUILD_STDOUT}\n${BUILD_STDERR}")
string(FIND "${ALL_OUTPUT}" "${EXPECT}" FOUND_AT)
if(FOUND_AT EQUAL -1)
    message(FATAL_ERROR
        "compile-fail test failed: diagnostic for ${SOURCE} does not "
        "contain '${EXPECT}'.\n--- compiler output ---\n${ALL_OUTPUT}")
endif()

message(STATUS "compile-fail ok: ${SOURCE} rejected with '${EXPECT}'")
