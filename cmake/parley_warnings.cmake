# Warning flags for parley's own targets (tests, examples,
# fuzz). The library target itself carries no warning
# options: consumers compile the headers under their own
# flags.

# parley_apply_warnings(<target> [BIGOBJ])
#
# Applies the project's warning set to <target>: /W4 /WX
# under MSVC, -Wall -Wextra -Werror otherwise. BIGOBJ adds
# /bigobj under MSVC, for targets whose translation units
# exceed the default COFF section limit (C1128).
function(parley_apply_warnings target)
    cmake_parse_arguments(PARSE_ARGV 1 PARLEY_WARN "BIGOBJ" "" "")
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX)
        if(PARLEY_WARN_BIGOBJ)
            target_compile_options(${target} PRIVATE /bigobj)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    endif()
endfunction()
