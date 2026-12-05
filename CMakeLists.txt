cmake_minimum_required(VERSION 3.16)

project(parley
    VERSION 0.5.0
    DESCRIPTION "Session types for C++: protocols as types, checked at compile time"
    LANGUAGES CXX)

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/parley_options.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/parley_warnings.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/parley_sanitizers.cmake)

add_library(parley INTERFACE)
add_library(parley::parley ALIAS parley)
target_include_directories(parley INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(parley INTERFACE cxx_std_17)

if(PARLEY_BUILD_TESTS)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/parley_tests.cmake)
endif()

if(PARLEY_FUZZING)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/parley_fuzz.cmake)
endif()

if(PARLEY_BUILD_EXAMPLES)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/parley_examples.cmake)
endif()

if(PARLEY_INSTALL)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/parley_install.cmake)
endif()
