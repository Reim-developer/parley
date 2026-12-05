# libFuzzer harness for the frame decoder. Included when
# PARLEY_FUZZING is on; requires a compiler with
# -fsanitize=fuzzer support (Clang).

add_executable(fuzz_frame fuzz/fuzz_frame.cxx)
target_link_libraries(fuzz_frame PRIVATE parley)
parley_apply_fuzz_sanitizers(fuzz_frame)
