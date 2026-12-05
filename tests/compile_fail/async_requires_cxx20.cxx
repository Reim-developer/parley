// Must not compile under C++17: the async API requires
// C++20 coroutines. Compiled by the async_cxx17_guard
// test at C++17 regardless of the project standard.
#include <parley/async.hxx>
int main() { return 0; }
