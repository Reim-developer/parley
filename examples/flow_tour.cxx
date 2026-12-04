// Flow tour: the soft API surface in one program. A
// binary session runs a query loop with flow chains and a
// body wrapper; a multiparty session shows mp_flow with
// value-form role arguments. The raw endpoint operations
// remain available underneath every chain step.

#include <parley/parley.hxx>

#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {

struct Loop {};
struct Query {};
struct Quit {};
struct Ask { std::string text; std::vector<std::uint32_t> ids; };
struct Answer { std::optional<std::uint32_t> hit; };

struct Client {};
struct Server {};
struct Logger {};
struct Yes {};
struct No {};
struct Note { std::uint32_t n; };

}  // namespace

template <>
struct parley::codec<Ask> : parley::struct_codec<Ask, &Ask::text, &Ask::ids> {};

template <>
struct parley::codec<Answer> : parley::struct_codec<Answer, &Answer::hit> {};

template <>
struct parley::codec<Note> : parley::struct_codec<Note, &Note::n> {};

namespace {

using session = parley::rec<
    Loop, parley::offer<
              parley::branch<Query, parley::recv<Ask, parley::send<
                                         Answer, parley::var<Loop>>>>,
              parley::branch<Quit, parley::end>>>;

using trio = parley::global<
    parley::roles<Client, Server, Logger>,
    parley::gseq<
        parley::gmsg<Client, Server, Note>,
        parley::gchoice<
            Server,
            parley::gbranch<Yes, parley::gseq<
                                     parley::gmsg<Server, Client, Note>,
                                     parley::gmsg<Server, Logger, Note>>>,
            parley::gbranch<No, parley::gmsg<Server, Client, Note>>>>>;

int run_binary() {
    auto [server, client] = parley::make_pair<session>();
    std::thread t([server = std::move(server)]() mutable {
        auto r = parley::loop(
            std::move(server),
            parley::body<int>([](auto&& ep) {
                return std::move(ep).match(
                    parley::handler<Query>([](auto&& e) {
                        return parley::flow(std::move(e))
                            .recv_then([](auto&& got) {
                                std::uint32_t sum = 0;
                                for (auto id : got.msg.ids) sum += id;
                                return parley::flow(std::move(got.next))
                                    .send(Answer{sum})
                                    .done();
                            })
                            .transform([](auto&& next) {
                                return parley::again(std::move(next));
                            });
                    }),
                    parley::handler<Quit>([](auto&&) {
                        return parley::done(1);
                    }));
            }));
        std::printf("server done=%d\n", r ? r.value() : -1);
    });
    auto step = parley::flow(std::move(client))
                    .select(Query{})
                    .send(Ask{"sum", {10, 20, 12}})
                    .recv();
    if (!step) return 1;
    auto got = std::move(step).value();
    std::printf("answer=%u\n", got.msg.hit.value_or(0));
    auto end = parley::flow(std::move(got.next)).select(Quit{}).done();
    if (!end) return 1;
    t.join();
    return 0;
}

int run_multiparty() {
    auto [c, s, l] = parley::make_mp_session<trio>();
    std::thread ts([s = std::move(s)]() mutable {
        auto step = parley::mp_flow(std::move(s)).recv_then(
            Client{}, [](auto&& got) {
                return parley::mp_flow(std::move(got.next))
                    .select(Yes{})
                    .send_to(Client{}, Note{got.msg.n + 1})
                    .send_to(Logger{}, Note{got.msg.n + 1})
                    .done();
            });
        std::printf("server step=%d\n", step ? 1 : 0);
    });
    std::thread tl([l = std::move(l)]() mutable {
        auto r = std::move(l).match([](auto&& alt) -> parley::result<int> {
            using Alt = std::decay_t<decltype(alt)>;
            if constexpr (std::is_same_v<typename Alt::label, Yes>) {
                auto step = parley::mp_flow(std::move(alt.endpoint))
                                .recv_from(Server{});
                return step ? (int)std::move(step).value().msg.n : -1;
            }
            return 0;
        });
        std::printf("logger=%d\n", r ? r.value() : -1);
    });
    auto step = parley::mp_flow(std::move(c))
                    .send_to(Server{}, Note{41})
                    .recv_from(Server{});
    if (!step) return 1;
    std::printf("client=%u\n", std::move(step).value().msg.n);
    ts.join();
    tl.join();
    return 0;
}

}  // namespace

int main() {
    if (run_binary() != 0) return 1;
    if (run_multiparty() != 0) return 1;
    std::printf("flow_tour ok\n");
    return 0;
}
