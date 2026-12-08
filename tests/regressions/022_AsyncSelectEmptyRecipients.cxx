// Regression 022: async multiparty co_select with an
// empty recipient set read out of bounds.
//
// Bug: async_core's drive_send indexed
// send_peers[send_step] without checking
// send_step < send_peers.size(). Projection legitimately
// yields lselect<roles<>, ...> when every non-selector
// role's continuations merge without notification (here:
// the Buyer receives a Receipt on both branches), so an
// async co_select starts with an empty peer list and the
// first drive_send read send_peers[0] on an empty vector.
// The synchronous select handles the empty set correctly
// (send_index_to_all over roles<> is a no-op success).
//
// Failing behavior: the session below reads out of
// bounds in drive_send (AddressSanitizer reports a
// heap-buffer-overflow / null dereference) instead of
// completing the selection and continuing to the
// Receipt send.
//
// Fix: drive_send finishes with error::ok immediately
// when send_step has reached send_peers.size(), so an
// empty recipient set completes without any transport
// send.
#if __cplusplus >= 202002L
#include <parley/async.hxx>

#include <cstdint>
#include <utility>

#include <gtest/gtest.h>

namespace {

struct Buyer {};
struct Seller {};
struct Offer {
    std::uint32_t price;
};
struct Accept {};
struct Reject {};
struct Receipt {
    std::uint32_t n;
};

// Both branches send the same Receipt to the Buyer, so
// the Buyer's continuations merge without notification
// and the Seller's projection is
// lselect<roles<>, Accept: ..., Reject: ...>.
using haggle = parley::global<
    parley::roles<Buyer, Seller>,
    parley::gseq<parley::gmsg<Buyer, Seller, Offer>,
                 parley::gchoice<Seller,
                                 parley::gbranch<Accept, parley::gmsg<Seller, Buyer, Receipt>>,
                                 parley::gbranch<Reject, parley::gmsg<Seller, Buyer, Receipt>>>>>;

static_assert(std::is_same_v<parley::detail::lselect_recipients_t<
                                 parley::detail::lnext_t<
                                     parley::project_t<haggle, Seller>>>,
                             parley::roles<>>,
              "Seller select has an empty recipient set");

}  // namespace

namespace parley {
template <>
struct codec<Offer> : struct_codec<Offer, &Offer::price> {};
template <>
struct codec<Receipt> : struct_codec<Receipt, &Receipt::n> {};
template <>
struct label_id<Accept> : std::integral_constant<std::uint64_t, 1> {};
template <>
struct label_id<Reject> : std::integral_constant<std::uint64_t, 2> {};
}  // namespace parley

namespace {

parley::task<parley::result<std::uint32_t>> run_buyer(
    parley::async_mp_endpoint<haggle, Buyer> ep) {
    auto sent = co_await std::move(ep).co_send_to(Seller{}, Offer{42});
    if (!sent) co_return sent.error_info();
    auto receipt =
        co_await std::move(sent).value().co_recv_from(Seller{});
    if (!receipt) co_return receipt.error_info();
    co_return receipt.value().msg.n;
}

parley::task<parley::result<void>> run_seller(
    parley::async_mp_endpoint<haggle, Seller> ep) {
    auto offer = co_await std::move(ep).co_recv_from(Buyer{});
    if (!offer) co_return offer.error_info();
    auto selected =
        co_await std::move(offer).value().next.co_select(Accept{});
    if (!selected) co_return selected.error_info();
    auto sent =
        co_await std::move(selected).value().co_send_to(Buyer{},
                                                        Receipt{7});
    if (!sent) co_return sent.error_info();
    co_return parley::result<void>{};
}

}  // namespace

TEST(Regression022, AsyncSelectWithEmptyRecipientsCompletes) {
    auto [buyer, seller] = parley::make_async_mp_session<haggle>();
    auto seller_task = run_seller(std::move(seller));
    seller_task.start();
    auto buyer_result = parley::sync_wait(run_buyer(std::move(buyer)));
    ASSERT_TRUE(buyer_result)
        << parley::to_string(buyer_result.error());
    EXPECT_EQ(buyer_result.value(), 7u);
    ASSERT_TRUE(seller_task.done());
    auto seller_result = parley::sync_wait(std::move(seller_task));
    ASSERT_TRUE(seller_result)
        << parley::to_string(seller_result.error());
}
#endif
