// Must not compile: loop body outcome names a different endpoint.
#include <parley/parley.hxx>
struct L {};
using proto = parley::rec<L, parley::send<int, parley::var<L>>>;
using wrong_ep = parley::endpoint<parley::end, parley::memory_transport>;
int main() {
    auto [a, b] = parley::make_pair<proto>();
    auto body = [](auto&&) -> parley::result<
                        parley::loop_outcome<wrong_ep, int>> {
        return parley::error::transport_error;
    };
    auto r = parley::loop(std::move(a), body);
    (void)r; (void)b;
    return 0;
}
