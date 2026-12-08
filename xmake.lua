-- XMake build for parley. The library target is
-- header-only; tests and examples are opt-in.
--
-- Test coverage matches the CMake suite except for the
-- compile-fail harness and the simulnetx chaos tests,
-- which remain CMake-only.

set_project("parley")
set_version("1.0.1")
set_languages("c++17")

option("tests")
    set_default(false)
    set_showmenu(true)
    set_description("Build the test suite (requires GoogleTest)")
option_end()

option("examples")
    set_default(false)
    set_showmenu(true)
    set_description("Build the example programs")
option_end()

option("bench")
    set_default(false)
    set_showmenu(true)
    set_description("Build the benchmark programs")
option_end()

target("parley")
    set_kind("headeronly")
    add_includedirs("include", {public = true})
target_end()

if has_config("tests") then
    add_requires("gtest", {configs = {main = true}})
    target("parley_tests")
        set_kind("binary")
        -- The test binary is built as C++20 so it also
        -- covers the async (coroutine) tests.
        set_languages("c++20")
        add_files("tests/alloc_hook.cxx", "tests/test_alloc.cxx",
                  "tests/test_async.cxx",
                  "tests/test_async_flow.cxx",
                  "tests/test_async_handshake.cxx",
                  "tests/test_async_mp.cxx",
                  "tests/test_async_mp_flow.cxx", "tests/test_codec.cxx",
                  "tests/test_endpoint.cxx", "tests/test_errors.cxx",
                  "tests/test_flow.cxx", "tests/test_global.cxx",
                  "tests/test_handshake.cxx", "tests/test_local.cxx",
                  "tests/test_loop.cxx", "tests/test_mp.cxx",
                  "tests/test_projection.cxx", "tests/test_property.cxx",
                  "tests/test_protocol.cxx", "tests/test_subtyping.cxx",
                  "tests/regressions/*.cxx")
        add_packages("gtest")
        add_deps("parley")
        add_tests("parley_tests")
    target_end()
end

if has_config("examples") then
    target("ping_pong")
        set_kind("binary")
        add_files("examples/ping_pong.cxx")
        add_deps("parley")
    target_end()
    if not is_plat("windows") then
        for _, prog in ipairs({"kv_server", "kv_client", "kv_selftest"}) do
            target(prog)
                set_kind("binary")
                add_files("examples/kv_service/src/" .. prog .. ".cxx")
                add_includedirs("examples/kv_service/include")
                add_deps("parley")
            target_end()
        end
    end
end

if has_config("bench") then
    add_requires("benchmark v1.9.4")
    target("parley_bench")
        set_kind("binary")
        add_files("bench/main.cxx", "bench/bench_pingpong.cxx",
                  "bench/bench_mp.cxx", "bench/bench_handshake.cxx",
                  "bench/bench_alloc.cxx")
        add_packages("benchmark")
        add_deps("parley")
    target_end()
    target("parley_bench_calib")
        set_kind("binary")
        add_files("bench/calibration.cxx")
        add_packages("benchmark")
        add_deps("parley")
    target_end()
end
