# libFuzzer harnesses for the frame decoder and the
# handshake hello parser. Included when PARLEY_FUZZING
# is on; requires a compiler with -fsanitize=fuzzer
# support (Clang).

add_executable(fuzz_frame fuzz/fuzz_frame.cxx)
target_link_libraries(fuzz_frame PRIVATE parley)
parley_apply_fuzz_sanitizers(fuzz_frame)

add_executable(fuzz_handshake fuzz/fuzz_handshake.cxx)
target_link_libraries(fuzz_handshake PRIVATE parley)
parley_apply_fuzz_sanitizers(fuzz_handshake)

# Seed corpus generator for fuzz_handshake: writes
# hello seeds matching the current fingerprints.
add_executable(gen_handshake_corpus fuzz/gen_handshake_corpus.cxx)
target_link_libraries(gen_handshake_corpus PRIVATE parley)
