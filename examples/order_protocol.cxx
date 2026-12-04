// Order protocol: a FIX-like order flow. The client sends
// orders in a loop; the venue answers each with a fill, a
// rejection, or closes the session. Shows a three-way offer
// whose branches loop back or terminate, messages with
// several fields encoded by a custom codec, and flow chains
// inside loop bodies.

#include <parley/parley.hxx>

#include <cstdio>
#include <string>
#include <thread>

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

// Venue side: fills orders for known symbols, rejects the
// rest, closes after three orders. Driven by the loop
// driver, so the stack stays O(1).
template <class EP>
int venue(EP&& ep) {
    int orders_seen = 0;
    auto r = parley::loop(
        std::move(ep),
        parley::body<int>([&orders_seen](auto&& ep) {
            using loop_ep = std::decay_t<decltype(ep)>;
            using outcome = parley::loop_outcome<loop_ep, int>;
            return parley::flow(std::move(ep)).recv_then(
                [&orders_seen](auto&& got) -> parley::result<outcome> {
                    const NewOrder o = got.msg;
                    std::printf("venue: order %s x%u\n", o.symbol.c_str(),
                                o.qty);
                    ++orders_seen;
                    if (orders_seen >= 3) {
                        return parley::flow(std::move(got.next))
                            .select(Closed{})
                            .done()
                            .transform([](auto&&) {
                                return outcome{parley::done(3)};
                            });
                    }
                    if (o.symbol == "ACME") {
                        return parley::flow(std::move(got.next))
                            .select(Filled{})
                            .send(Fill{o.qty, 12345})
                            .done()
                            .transform([](auto&& next) {
                                return outcome{
                                    parley::again(std::move(next))};
                            });
                    }
                    return parley::flow(std::move(got.next))
                        .select(Rejected{})
                        .send(RejectReason{"unknown symbol"})
                        .done()
                        .transform([](auto&& next) {
                            return outcome{parley::again(std::move(next))};
                        });
                });
        }));
    return r ? r.value() : -1;
}

// Client side: sends orders from a fixed list until the
// venue closes the session. Returns orders answered.
template <class EP>
int run_client(EP&& ep, const NewOrder* orders, std::size_t count) {
    std::size_t index = 0;
    int answered = 0;
    auto r = parley::loop(
        std::move(ep),
        parley::body<int>([&](auto&& ep) {
            using loop_ep = std::decay_t<decltype(ep)>;
            using outcome = parley::loop_outcome<loop_ep, int>;
            if (index >= count) {
                return parley::result<outcome>{parley::error_info{
                    parley::error::protocol_violation, 0, 0}};
            }
            return parley::flow(std::move(ep))
                .send(orders[index])
                .done()
                .and_then([&](auto&& next) {
                    return std::move(next).match(
                        parley::handler<Filled>([&](auto&& e) {
                            return parley::flow(std::move(e))
                                .recv_then([&](auto&& got) {
                                    std::printf(
                                        "client: filled %u @ %u cents\n",
                                        got.msg.qty, got.msg.price_cents);
                                    ++index;
                                    ++answered;
                                    return parley::flow(std::move(got.next))
                                        .done();
                                })
                                .transform([](auto&& n) {
                                    return parley::again(std::move(n));
                                });
                        }),
                        parley::handler<Rejected>([&](auto&& e) {
                            return parley::flow(std::move(e))
                                .recv_then([&](auto&& got) {
                                    std::printf("client: rejected: %s\n",
                                                got.msg.text.c_str());
                                    ++index;
                                    ++answered;
                                    return parley::flow(std::move(got.next))
                                        .done();
                                })
                                .transform([](auto&& n) {
                                    return parley::again(std::move(n));
                                });
                        }),
                        parley::handler<Closed>([&](auto&&) {
                            std::printf(
                                "client: venue closed the session\n");
                            return parley::done(answered);
                        }));
                });
        }));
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
    if (answered != 2) return 1;

    venue_thread.join();
    if (venue_result != 3) return 1;
    std::printf("order_protocol ok\n");
    return 0;
}
