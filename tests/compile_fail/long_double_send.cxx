// Misuse: sending a long double, which has no built-in codec.
#include <parley/parley.hxx>

#include <utility>

int main() {
    auto [a, b] = parley::make_pair<parley::send<long double>>();
    auto r = std::move(a).send(1.5L);
    return r.has_value() ? 0 : 1;
}
