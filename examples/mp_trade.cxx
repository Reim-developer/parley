// Multiparty trade: a Buyer offers a price, the Seller
// selects Accept or Reject, and a Shipper is notified
// either way. On Accept the Shipper ships to the Buyer.
// The Buyer and the Shipper both branch on the choice, so
// both receive the Seller's selection frame before the
// branch messages on their channels. Each role runs on
// its own thread over the in-memory hub.

#include <parley/parley.hxx>

#include <cstdio>
#include <string>
#include <thread>

namespace {

struct Buyer {};
struct Seller {};
struct Shipper {};

struct Accept {};
struct Reject {};

struct Offer {
    std::string item;
    std::uint32_t price;
};
struct Receipt {
    std::string item;
    bool accepted;
};
struct ShipNotice {
    std::string item;
    bool accepted;
};
struct Shipped {
    std::string item;
    std::uint32_t tracking;
};

using trade = parley::global<
    parley::roles<Buyer, Seller, Shipper>,
    parley::gseq<
        parley::gmsg<Buyer, Seller, Offer>,
        parley::gchoice<
            Seller,
            parley::gbranch<Accept,
                            parley::gseq<parley::gmsg<Seller, Buyer,
                                                      Receipt>,
                                         parley::gmsg<Seller, Shipper,
                                                      ShipNotice>,
                                         parley::gmsg<Shipper, Buyer,
                                                      Shipped>>>,
            parley::gbranch<Reject,
                            parley::gseq<parley::gmsg<Seller, Buyer,
                                                      Receipt>,
                                         parley::gmsg<Seller, Shipper,
                                                      ShipNotice>>>>>>;

using buyer_ep = parley::mp_endpoint<trade, Buyer>;
using seller_ep = parley::mp_endpoint<trade, Seller>;
using shipper_ep = parley::mp_endpoint<trade, Shipper>;

}  // namespace

template <>
struct parley::codec<Offer>
    : parley::struct_codec<Offer, &Offer::item, &Offer::price> {};

template <>
struct parley::codec<Receipt>
    : parley::struct_codec<Receipt, &Receipt::item, &Receipt::accepted> {};

template <>
struct parley::codec<ShipNotice>
    : parley::struct_codec<ShipNotice, &ShipNotice::item,
                           &ShipNotice::accepted> {};

template <>
struct parley::codec<Shipped>
    : parley::struct_codec<Shipped, &Shipped::item, &Shipped::tracking> {};

namespace {

parley::result<int> run_buyer(buyer_ep ep) {
    auto sent = std::move(ep).send_to<Seller>(Offer{"widget", 90});
    if (!sent) return sent.error_info();
    return std::move(sent).value().match(
        parley::handler<Accept>([](auto&& ep) -> parley::result<int> {
            auto receipt = std::move(ep).template recv_from<Seller>();
            if (!receipt) return receipt.error_info();
            std::printf("buyer: receipt for %s, accepted\n",
                        receipt.value().msg.item.c_str());
            auto shipped = std::move(receipt)
                               .value()
                               .next.template recv_from<Shipper>();
            if (!shipped) return shipped.error_info();
            std::printf("buyer: %s shipped, tracking %u\n",
                        shipped.value().msg.item.c_str(),
                        shipped.value().msg.tracking);
            return 1;
        }),
        parley::handler<Reject>([](auto&& ep) -> parley::result<int> {
            auto receipt = std::move(ep).template recv_from<Seller>();
            if (!receipt) return receipt.error_info();
            std::printf("buyer: offer for %s rejected\n",
                        receipt.value().msg.item.c_str());
            return 0;
        }));
}

parley::result<int> run_seller(seller_ep ep) {
    auto offer = std::move(ep).recv_from<Buyer>();
    if (!offer) return offer.error_info();
    std::printf("seller: offer %u for %s\n", offer.value().msg.price,
                offer.value().msg.item.c_str());
    if (offer.value().msg.price < 100) {
        auto sel = std::move(offer).value().next.select<Reject>();
        if (!sel) return sel.error_info();
        auto receipt = std::move(sel).value().send_to<Buyer>(
            Receipt{offer.value().msg.item, false});
        if (!receipt) return receipt.error_info();
        auto notice = std::move(receipt).value().send_to<Shipper>(
            ShipNotice{offer.value().msg.item, false});
        if (!notice) return notice.error_info();
        return 0;
    }
    auto sel = std::move(offer).value().next.select<Accept>();
    if (!sel) return sel.error_info();
    auto receipt = std::move(sel).value().send_to<Buyer>(
        Receipt{offer.value().msg.item, true});
    if (!receipt) return receipt.error_info();
    auto notice = std::move(receipt).value().send_to<Shipper>(
        ShipNotice{offer.value().msg.item, true});
    if (!notice) return notice.error_info();
    return 1;
}

parley::result<int> run_shipper(shipper_ep ep) {
    return std::move(ep).match(
        parley::handler<Accept>([](auto&& ep) -> parley::result<int> {
            auto notice = std::move(ep).template recv_from<Seller>();
            if (!notice) return notice.error_info();
            auto shipped = std::move(notice)
                               .value()
                               .next.template send_to<Buyer>(
                                   Shipped{notice.value().msg.item, 777});
            if (!shipped) return shipped.error_info();
            std::printf("shipper: shipped %s\n",
                        notice.value().msg.item.c_str());
            return 1;
        }),
        parley::handler<Reject>([](auto&& ep) -> parley::result<int> {
            auto notice = std::move(ep).template recv_from<Seller>();
            if (!notice) return notice.error_info();
            std::printf("shipper: nothing to ship for %s\n",
                        notice.value().msg.item.c_str());
            return 0;
        }));
}

}  // namespace

int main() {
    auto session = parley::make_mp_session<trade>();
    parley::result<int> buyer_r = parley::error::invalid_state;
    parley::result<int> seller_r = parley::error::invalid_state;
    parley::result<int> shipper_r = parley::error::invalid_state;
    std::thread t_buyer(
        [&] { buyer_r = run_buyer(std::move(std::get<0>(session))); });
    std::thread t_seller(
        [&] { seller_r = run_seller(std::move(std::get<1>(session))); });
    std::thread t_shipper(
        [&] { shipper_r = run_shipper(std::move(std::get<2>(session))); });
    t_buyer.join();
    t_seller.join();
    t_shipper.join();
    if (!buyer_r || !seller_r || !shipper_r) {
        std::printf("failed: %s %s %s\n", parley::to_string(buyer_r.error()),
                    parley::to_string(seller_r.error()),
                    parley::to_string(shipper_r.error()));
        return 1;
    }
    // The offer price is 90, below the seller's threshold.
    return buyer_r.value() == 0 && seller_r.value() == 0 &&
                   shipper_r.value() == 0
               ? 0
               : 1;
}
