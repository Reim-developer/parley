// Order protocol: a FIX-like order flow. The client sends
// orders in a loop; the venue answers each with a fill, a
// rejection, or closes the session. Shows a three-way offer
// whose branches loop back or terminate, and messages with
// several fields encoded by a custom codec.

#include <parley/parley.hxx>

#include <cstdio>
#include <string>
#include <thread>
#include <type_traits>

namespace {

struct Loop {};
struct Filled {};
struct Rejected {};
struct Closed {};
struct NewOrder { std::string symbol; std::uint32_t qty; };
struct Fill { std::uint32_t qty; std::uint32_t price_cents; };
struct RejectReason { std::string text; };

}  // namespace

template <>
struct parley::codec<NewOrder> {
    static std::vector<std::uint8_t> encode(const NewOrder& o) {
        auto out = parley::codec<std::uint32_t>::encode(o.qty);
        const auto sym = parley::codec<std::string>::encode(o.symbol);
        out.insert(out.end(), sym.begin(), sym.end());
        return out;
    }
    static parley::result<NewOrder> decode(const std::uint8_t* d,
                                           std::size_t n) {
        if (n < 4) return parley::error::decode_failed;
        auto qty = parley::codec<std::uint32_t>::decode(d, 4);
        if (!qty) return qty.error();
        auto sym = parley::codec<std::string>::decode(d + 4, n - 4);
        if (!sym) return sym.error();
        return NewOrder{std::move(sym).value(), std::move(qty).value()};
    }
};

template <>
struct parley::codec<RejectReason> {
    static std::vector<std::uint8_t> encode(const RejectReason& r) {
        return parley::codec<std::string>::encode(r.text);
    }
    static parley::result<RejectReason> decode(const std::uint8_t* d,
                                               std::size_t n) {
        auto s = parley::codec<std::string>::decode(d, n);
        if (!s) return s.error();
        return RejectReason{std::move(s).value()};
    }
};

namespace {

using client_proto = parley::rec<
    Loop, parley::send<
              NewOrder, parley::offer<
                            parley::branch<Filled, parley::seq<
                                parley::recv<Fill>, parley::var<Loop>>>,
                            parley::branch<Rejected, parley::seq<
                                parley::recv<RejectReason>,
                                parley::var<Loop>>>,
                            parley::branch<Closed, parley::end>>>>;

bool check(bool ok, const char* what) {
    if (!ok) std::printf("order_protocol: %s failed\n", what);
    return ok;
}

// Venue side: fills orders for known symbols, rejects the
// rest, closes after three orders.
template <class EP>
int venue(EP&& ep, int orders_seen) {
    auto order = std::move(ep).recv();
    if (!order) return -1;
    const NewOrder o = order.value().first;
    std::printf("venue: order %s x%u\n", o.symbol.c_str(), o.qty);
    auto ep2 = std::move(order).value().second;
    if (orders_seen >= 2) {
        auto closed = std::move(ep2).select(Closed{});
        return closed ? orders_seen + 1 : -2;
    }
    if (o.symbol == "ACME") {
        auto sel = std::move(ep2).select(Filled{});
        if (!sel) return -3;
        auto filled = std::move(sel).value().send(Fill{o.qty, 12345});
        if (!filled) return -4;
        return venue(std::move(filled).value(), orders_seen + 1);
    }
    auto sel = std::move(ep2).select(Rejected{});
    if (!sel) return -5;
    auto rejected =
        std::move(sel).value().send(RejectReason{"unknown symbol"});
    if (!rejected) return -6;
    return venue(std::move(rejected).value(), orders_seen + 1);
}

// Client side: sends orders from a fixed list until the
// venue closes the session. Returns orders answered.
template <class EP>
int run_client(EP&& ep, const NewOrder* orders, std::size_t count,
               std::size_t index) {
    if (index >= count) return -1;  // venue should close first
    auto sent = std::move(ep).send(orders[index]);
    if (!sent) return -2;
    auto outcome = std::move(sent).value().match(
        [&](auto&& alt) -> int {
            using Alt = std::decay_t<decltype(alt)>;
            if constexpr (std::is_same_v<typename Alt::label, Filled>) {
                auto fill = std::move(alt.endpoint).recv();
                if (!fill) return -3;
                std::printf("client: filled %u @ %u cents\n",
                            fill.value().first.qty,
                            fill.value().first.price_cents);
                const int rest = run_client(std::move(fill).value().second,
                                            orders, count, index + 1);
                return rest < 0 ? rest : rest + 1;
            } else if constexpr (std::is_same_v<typename Alt::label,
                                                Rejected>) {
                auto reason = std::move(alt.endpoint).recv();
                if (!reason) return -4;
                std::printf("client: rejected: %s\n",
                            reason.value().first.text.c_str());
                const int rest = run_client(std::move(reason).value().second,
                                            orders, count, index + 1);
                return rest < 0 ? rest : rest + 1;
            } else {
                std::printf("client: venue closed the session\n");
                return 0;
            }
        });
    return outcome ? outcome.value() : -5;
}

}  // namespace

int main() {
    auto [client, venue_ep] = parley::make_pair<client_proto>();

    int venue_result = -99;
    std::thread venue_thread(
        [ep = std::move(venue_ep), &venue_result]() mutable {
            venue_result = venue(std::move(ep), 0);
        });

    const NewOrder orders[3] = {{"ACME", 10}, {"NOPE", 5}, {"ACME", 3}};
    const int answered = run_client(std::move(client), orders, 3, 0);
    if (!check(answered == 2, "client answered 2 orders then closed")) {
        return 1;
    }

    venue_thread.join();
    if (!check(venue_result == 3, "venue saw 3 orders")) return 1;
    std::printf("order_protocol ok\n");
    return 0;
}
