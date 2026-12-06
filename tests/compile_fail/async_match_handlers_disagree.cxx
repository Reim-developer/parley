// Must not compile: co_match handlers return different types.
#include <parley/async.hxx>
#include <string>
struct X {};
struct Y {};
using proto = parley::offer<parley::branch<X, parley::end>,
                             parley::branch<Y, parley::end>>;
parley::task<void> run(
    parley::async_endpoint<proto, parley::async_memory_transport> ep) {
    auto r = co_await std::move(ep).co_match(
        parley::handler<X>([](auto&&) { return 1; }),
        parley::handler<Y>([](auto&&) { return std::string{"s"}; }));
    (void)r;
    co_return;
}
int main() { return 0; }
