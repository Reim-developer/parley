# Sanitizer flags. The only sanitizer-instrumented target
# is the libFuzzer harness (cmake/parley_fuzz.cmake); test
# builds take sanitizers from the caller's CXXFLAGS.

# parley_apply_fuzz_sanitizers(<target>)
#
# Instruments <target> for libFuzzer with AddressSanitizer
# and UndefinedBehaviorSanitizer, aborting on the first
# sanitizer report.
function(parley_apply_fuzz_sanitizers target)
    target_compile_options(${target} PRIVATE
        -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all)
    target_link_options(${target} PRIVATE
        -fsanitize=fuzzer,address,undefined)
endfunction()
