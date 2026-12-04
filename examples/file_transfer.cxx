// File transfer: the sender offers a file; the receiver
// selects Accept (then chunks flow until Done) or Reject
// (then a reason comes back). Shows a choice made by the
// receiving side: select on one endpoint is offer on the
// dual, and the chunk loop is a recursion nested inside a
// branch.

#include <parley/parley.hxx>

#include <cstdio>
#include <string>
#include <type_traits>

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

bool check(bool ok, const char* what) {
    if (!ok) std::printf("file_transfer: %s failed\n", what);
    return ok;
}

// Receiver side of the chunk loop: returns bytes received.
// The loop driver keeps the stack O(1) however many chunks
// arrive.
template <class EP>
int receive_chunks(EP&& ep) {
    using outcome = parley::loop_outcome<std::decay_t<EP>, int>;
    int total = 0;
    auto r = parley::loop(
        std::move(ep),
        [&total](auto&& ep) -> parley::result<outcome> {
            return std::move(ep).match(
                [&total](auto&& alt) -> parley::result<outcome> {
                    using Alt = std::decay_t<decltype(alt)>;
                    if constexpr (std::is_same_v<typename Alt::label,
                                                 Chunk>) {
                        auto chunk = std::move(alt.endpoint).recv();
                        if (!chunk) return chunk.error_info();
                        total += static_cast<int>(
                            chunk.value().first.bytes.size());
                        std::printf("receiver: chunk '%s'\n",
                                    chunk.value().first.bytes.c_str());
                        return parley::again(
                            std::move(chunk).value().second);
                    } else {
                        std::printf("receiver: transfer done\n");
                        return parley::done(total);
                    }
                });
        });
    return r ? r.value() : -2;
}

}  // namespace

int main() {
    auto [sender, receiver] = parley::make_pair<sender_proto>();

    auto s1 = std::move(sender).send(FileOffer{"notes.txt", 11});
    if (!check(s1.has_value(), "send FileOffer")) return 1;
    auto r1 = std::move(receiver).recv();
    if (!check(r1.has_value(), "recv FileOffer")) return 1;
    std::printf("receiver: offered %s (%u bytes)\n",
                r1.value().first.name.c_str(), r1.value().first.size);

    // The receiver accepts, then drives the chunk loop by
    // offering Chunk/Done on its side (select on the sender).
    auto r2 = std::move(r1).value().second.select(Accept{});
    if (!check(r2.has_value(), "select Accept")) return 1;

    auto s2 = std::move(s1).value().match([](auto&& alt) -> int {
        using Alt = std::decay_t<decltype(alt)>;
        if constexpr (std::is_same_v<typename Alt::label, Accept>) {
            auto ep = std::move(alt.endpoint);
            for (const char* chunk : {"hello ", "world"}) {
                auto sel = std::move(ep).select(Chunk{});
                if (!sel) return -1;
                auto sent = std::move(sel).value().send(FileChunk{chunk});
                if (!sent) return -2;
                ep = std::move(sent).value();
            }
            auto done = std::move(ep).select(Done{});
            return done ? 0 : -3;
        } else {
            auto reason = std::move(alt.endpoint).recv();
            if (!reason) return -4;
            std::printf("sender: rejected: %s\n",
                        reason.value().first.text.c_str());
            return 1;
        }
    });
    if (!check(s2.has_value() && s2.value() == 0, "sender accepted path")) {
        return 1;
    }

    const int total = receive_chunks(std::move(r2).value());
    if (!check(total == 11, "received 11 bytes")) return 1;
    std::printf("file_transfer ok\n");
    return 0;
}
