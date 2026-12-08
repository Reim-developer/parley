# Meson build for parley. The library is header-only;
# consumers use the parley_dep dependency object (or the
# installed pkg-config file). Tests and examples are off
# by default so subproject consumers build only the
# library.
#
# Test coverage matches the CMake suite except for the
# compile-fail harness and the simulnetx chaos tests,
# which remain CMake-only.

project('parley', 'cpp',
  version: '1.0.1',
  license: 'Apache-2.0',
  default_options: ['cpp_std=c++17', 'warning_level=2'])

parley_inc = include_directories('include')
parley_dep = declare_dependency(include_directories: parley_inc)
meson.override_dependency('parley', parley_dep)

install_subdir('include/parley',
  install_dir: get_option('includedir'))

pkg = import('pkgconfig')
pkg.generate(
  name: 'parley',
  description: 'Session types for C++: protocols as types, checked at compile time',
  version: meson.project_version())

if get_option('tests')
  gtest_dep = dependency('gtest', main: true,
    fallback: ['gtest', 'gtest_main_dep'])
  threads_dep = dependency('threads')

  parley_test_sources = files(
    'tests/alloc_hook.cxx',
    'tests/test_alloc.cxx',
    'tests/test_codec.cxx',
    'tests/test_endpoint.cxx',
    'tests/test_errors.cxx',
    'tests/test_flow.cxx',
    'tests/test_global.cxx',
    'tests/test_handshake.cxx',
    'tests/test_local.cxx',
    'tests/test_loop.cxx',
    'tests/test_mp.cxx',
    'tests/test_projection.cxx',
    'tests/test_property.cxx',
    'tests/test_protocol.cxx',
    'tests/test_subtyping.cxx',
    'tests/regressions/001_LongDoubleCodec.cxx',
    'tests/regressions/002_PointerFieldNotEncoded.cxx',
    'tests/regressions/003_PaddingDeterminism.cxx',
    'tests/regressions/004_SenderFrameLimit.cxx',
    'tests/regressions/005_ResultVoidCustomError.cxx')

  parley_tests = executable('parley_tests', parley_test_sources,
    dependencies: [parley_dep, gtest_dep, threads_dep])
  test('parley_tests', parley_tests)

  # Async tests require C++20 coroutines.
  parley_async_tests = executable('parley_async_tests',
    files(
      'tests/test_async.cxx',
      'tests/test_async_flow.cxx',
      'tests/test_async_handshake.cxx',
      'tests/test_async_mp.cxx',
      'tests/test_async_mp_flow.cxx'),
    dependencies: [parley_dep, gtest_dep, threads_dep],
    override_options: ['cpp_std=c++20'])
  test('parley_async_tests', parley_async_tests)
endif

if get_option('examples')
  ping_pong = executable('ping_pong', 'examples/ping_pong.cxx',
    dependencies: parley_dep)
  if get_option('tests')
    test('example_ping_pong', ping_pong)
  endif
  if host_machine.system() != 'windows'
    kv_inc = include_directories('examples/kv_service/include')
    foreach prog : ['kv_server', 'kv_client', 'kv_selftest']
      kv_exe = executable(prog,
        'examples/kv_service/src/' + prog + '.cxx',
        include_directories: kv_inc,
        dependencies: [parley_dep, threads_dep])
      if prog == 'kv_selftest' and get_option('tests')
        test('example_kv_selftest', kv_exe, timeout: 120)
      endif
    endforeach
  endif
endif

if get_option('bench')
  benchmark_dep = dependency('benchmark',
    fallback: ['google-benchmark', 'google_benchmark_dep'])
  parley_bench = executable('parley_bench',
    files(
      'bench/main.cxx',
      'bench/bench_pingpong.cxx',
      'bench/bench_mp.cxx',
      'bench/bench_handshake.cxx',
      'bench/bench_alloc.cxx'),
    dependencies: [parley_dep, benchmark_dep, threads_dep])
  executable('parley_bench_calib', 'bench/calibration.cxx',
    dependencies: [parley_dep, benchmark_dep, threads_dep])
  if get_option('tests')
    test('bench_smoke', parley_bench,
      args: ['--benchmark_min_time=0.02s', '--benchmark_repetitions=1'],
      timeout: 120)
  endif
endif
