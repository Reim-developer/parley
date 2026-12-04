// Misuse: tagged handlers do not cover every branch.
#include <parley/parley.hxx>

#include <utility>

namespace {
struct Query {};
struct Quit {};
}  // namespace

int main() {
    using proto = parley::select<parley::branch<Query, parley::end>,
                                 parley::branch<Quit, parley::end>>;
    auto [client, server] = parley::make_pair<proto>();
    auto sel = std::move(client).select(Query{});
    if (!sel) return 1;
    auto r = std::move(server).match(
        parley::handler<Query>([](auto&& ep) {
            (void)ep;
            return 1;
        }),
        parley::handler<Query>([](auto&& ep) {
            (void)ep;
            return 2;
        }));
    return r.has_value() ? 0 : 1;
}
