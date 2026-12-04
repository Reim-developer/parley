// File transfer: the sender offers a file; the receiver
// selects Accept (then chunks flow until Done) or Reject
// (then a reason comes back). Shows a choice made by the
// receiving side: select on one endpoint is offer on the
// dual, the chunk loop is a recursion nested inside a
// branch, and flow chains carry the chunk sequence.

#include <parley/parley.hxx>

#include <cstdio>
#include <string>

namespace {

struct Loop {};
struct Accept {};
struct Reject {};
struct Chunk {};
struct Done {};
struct FileOffer { std::string name; std::uint32_t size; };
struct FileChunk { std::string bytes; };
struct Reason { std::string text; };

}  // namespace

template <>
struct parley::codec<FileOffer>
    : parley::struct_codec<FileOffer, &FileOffer::name,
                           &FileOffer::size> {};

template <>
struct parley::codec<FileChunk>
    : parley::struct_codec<FileChunk, &FileChunk::bytes> {};

template <>
struct parley::codec<Reason>
    : parley::struct_codec<Reason, &Reason::text> {};

namespace {

// Sender's view: offer the file, then the receiver chooses.
using sender_proto = parley::seq<
    parley::send<FileOffer>,
    parley::offer<
        parley::branch<Accept,
                       parley::rec<Loop, parley::select<
                           parley::branch<Chunk, parley::seq<
                               parley::send<FileChunk>, parley::var<Loop>>>,
                           parley::branch<Done, parley::end>>>>,
        parley::branch<Reject, parley::recv<Reason>>>>;

// Receiver side of the chunk loop: returns bytes received.
// The loop driver keeps the stack O(1) however many chunks
// arrive.
template <class EP>
int receive_chunks(EP&& ep) {
    int total = 0;
    auto r = parley::loop(
        std::move(ep),
        parley::body<int>([&total](auto&& ep) {
            return std::move(ep).match(
                parley::handler<Chunk>([&total](auto&& e) {
                    return parley::flow(std::move(e))
                        .recv_then([&total](auto&& got) {
                            total += static_cast<int>(got.msg.bytes.size());
                            std::printf("receiver: chunk '%s'\n",
                                        got.msg.bytes.c_str());
                            return parley::flow(std::move(got.next)).done();
                        })
                        .transform([](auto&& next) {
                            return parley::again(std::move(next));
                        });
                }),
                parley::handler<Done>([&total](auto&&) {
                    std::printf("receiver: transfer done\n");
                    return parley::done(total);
                }));
        }));
    return r ? r.value() : -2;
}

}  // namespace

int main() {
    auto [sender, receiver] = parley::make_pair<sender_proto>();

    auto s1 = parley::flow(std::move(sender))
                  .send(FileOffer{"notes.txt", 11})
                  .done();
    if (!s1) return 1;
    auto r1 = parley::flow(std::move(receiver)).recv();
    if (!r1) return 1;
    auto offered = std::move(r1).value();
    std::printf("receiver: offered %s (%u bytes)\n",
                offered.msg.name.c_str(), offered.msg.size);

    // The receiver accepts, then drives the chunk loop by
    // offering Chunk/Done on its side (select on the sender).
    auto r2 = parley::flow(std::move(offered.next)).select(Accept{}).done();
    if (!r2) return 1;

    auto s2 = std::move(s1).value().match(
        parley::handler<Accept>([](auto&& ep) -> int {
            auto current = std::move(ep);
            for (const char* chunk : {"hello ", "world"}) {
                auto sent = parley::flow(std::move(current))
                                .select(Chunk{})
                                .send(FileChunk{chunk})
                                .done();
                if (!sent) return -1;
                current = std::move(sent).value();
            }
            auto done = parley::flow(std::move(current)).select(Done{}).done();
            return done ? 0 : -3;
        }),
        parley::handler<Reject>([](auto&& ep) -> int {
            auto reason = parley::flow(std::move(ep)).recv();
            if (!reason) return -4;
            std::printf("sender: rejected: %s\n",
                        std::move(reason).value().msg.text.c_str());
            return 1;
        }));
    if (!s2 || s2.value() != 0) return 1;

    const int total = receive_chunks(std::move(r2).value());
    if (total != 11) return 1;
    std::printf("file_transfer ok\n");
    return 0;
}
