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
struct parley::codec<NewOrder>
    : parley::struct_codec<NewOrder, &NewOrder::symbol,
                           &NewOrder::qty> {};

template <>
struct parley::codec<Fill>
    : parley::struct_codec<Fill, &Fill::qty, &Fill::price_cents> {};

template <>
struct parley::codec<RejectReason>
    : parley::struct_codec<RejectReason, &RejectReason::text> {};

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
// rest, closes after three orders. Driven by the loop
// driver, so the stack stays O(1).
template <class EP>
int venue(EP&& ep) {
    using outcome = parley::loop_outcome<std::decay_t<EP>, int>;
    int orders_seen = 0;
    auto r = parley::loop(
        std::move(ep),
        [&orders_seen](auto&& ep) -> parley::result<outcome> {
            auto order = std::move(ep).recv();
            if (!order) return order.error_info();
            const NewOrder o = order.value().first;
            std::printf("venue: order %s x%u\n", o.symbol.c_str(),
                        o.qty);
            auto ep2 = std::move(order).value().second;
            ++orders_seen;
            if (orders_seen >= 3) {
                auto closed = std::move(ep2).select(Closed{});
                if (!closed) return closed.error_info();
                return parley::done(orders_seen);
            }
            if (o.symbol == "ACME") {
                auto sel = std::move(ep2).select(Filled{});
                if (!sel) return sel.error_info();
                auto filled =
                    std::move(sel).value().send(Fill{o.qty, 12345});
                if (!filled) return filled.error_info();
                return parley::again(std::move(filled).value());
            }
            auto sel = std::move(ep2).select(Rejected{});
            if (!sel) return sel.error_info();
            auto rejected = std::move(sel).value().send(
                RejectReason{"unknown symbol"});
            if (!rejected) return rejected.error_info();
            return parley::again(std::move(rejected).value());
        });
    return r ? r.value() : -1;
}

// Client side: sends orders from a fixed list until the
// venue closes the session. Returns orders answered.
template <class EP>
int run_client(EP&& ep, const NewOrder* orders, std::size_t count) {
    using outcome = parley::loop_outcome<std::decay_t<EP>, int>;
    std::size_t index = 0;
    int answered = 0;
    auto r = parley::loop(
        std::move(ep),
        [&](auto&& ep) -> parley::result<outcome> {
            if (index >= count) {
                return parley::error_info{parley::error::protocol_violation,
                                          0, 0};
            }
            auto sent = std::move(ep).send(orders[index]);
            if (!sent) return sent.error_info();
            return std::move(sent).value().match(
                [&](auto&& alt) -> parley::result<outcome> {
                    using Alt = std::decay_t<decltype(alt)>;
                    if constexpr (std::is_same_v<typename Alt::label,
                                                 Filled>) {
                        auto fill = std::move(alt.endpoint).recv();
                        if (!fill) return fill.error_info();
                        std::printf("client: filled %u @ %u cents\n",
                                    fill.value().first.qty,
                                    fill.value().first.price_cents);
                        ++index;
                        ++answered;
                        return parley::again(
                            std::move(fill).value().second);
                    } else if constexpr (std::is_same_v<
                                             typename Alt::label,
                                             Rejected>) {
                        auto reason = std::move(alt.endpoint).recv();
                        if (!reason) return reason.error_info();
                        std::printf("client: rejected: %s\n",
                                    reason.value().first.text.c_str());
                        ++index;
                        ++answered;
                        return parley::again(
                            std::move(reason).value().second);
                    } else {
                        std::printf("client: venue closed the session\n");
                        return parley::done(answered);
                    }
                });
        });
    return r ? r.value() : -5;
}

}  // namespace

int main() {
    auto [client, venue_ep] = parley::make_pair<client_proto>();

    int venue_result = -99;
    std::thread venue_thread(
        [ep = std::move(venue_ep), &venue_result]() mutable {
            venue_result = venue(std::move(ep));
        });

    const NewOrder orders[3] = {{"ACME", 10}, {"NOPE", 5}, {"ACME", 3}};
    const int answered = run_client(std::move(client), orders, 3);
    if (!check(answered == 2, "client answered 2 orders then closed")) {
        return 1;
    }

    venue_thread.join();
    if (!check(venue_result == 3, "venue saw 3 orders")) return 1;
    std::printf("order_protocol ok\n");
    return 0;
}
