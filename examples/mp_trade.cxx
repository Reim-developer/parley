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
    return parley::mp_flow(std::move(ep))
        .send_to(Seller{}, Offer{"widget", 90})
        .done()
        .and_then([](auto&& sent_ep) {
            return std::move(sent_ep).match(
                parley::handler<Accept>([](auto&& ep) -> parley::result<int> {
                    return parley::mp_flow(std::move(ep))
                        .recv_then(Seller{}, [](auto&& receipt) {
                            std::printf("buyer: receipt for %s, accepted\n",
                                        receipt.msg.item.c_str());
                            return parley::mp_flow(
                                       std::move(receipt.next))
                                .recv_from(Shipper{});
                        })
                        .to_result()
                        .transform([](auto&& shipped) {
                            std::printf("buyer: %s shipped, tracking %u\n",
                                        shipped.msg.item.c_str(),
                                        shipped.msg.tracking);
                            return 1;
                        });
                }),
                parley::handler<Reject>([](auto&& ep) -> parley::result<int> {
                    return parley::mp_flow(std::move(ep))
                        .recv_from(Seller{})
                        .to_result()
                        .transform([](auto&& receipt) {
                            std::printf("buyer: offer for %s rejected\n",
                                        receipt.msg.item.c_str());
                            return 0;
                        });
                }));
        });
}

parley::result<int> run_seller(seller_ep ep) {
    return parley::mp_flow(std::move(ep))
        .recv_from(Buyer{})
        .to_result()
        .and_then([](auto&& offer) -> parley::result<int> {
            std::printf("seller: offer %u for %s\n", offer.msg.price,
                        offer.msg.item.c_str());
            const bool accept = offer.msg.price >= 100;
            auto finish = [accept, item = offer.msg.item](auto&& sel) {
                return parley::mp_flow(std::move(sel))
                    .send_to(Buyer{}, Receipt{item, accept})
                    .send_to(Shipper{}, ShipNotice{item, accept})
                    .done();
            };
            if (accept) {
                return parley::mp_flow(std::move(offer.next))
                    .select(Accept{})
                    .done()
                    .and_then(finish)
                    .transform([](auto&&) { return 1; });
            }
            return parley::mp_flow(std::move(offer.next))
                .select(Reject{})
                .done()
                .and_then(finish)
                .transform([](auto&&) { return 0; });
        });
}

parley::result<int> run_shipper(shipper_ep ep) {
    return std::move(ep).match(
        parley::handler<Accept>([](auto&& ep) -> parley::result<int> {
            return parley::mp_flow(std::move(ep))
                .recv_then(Seller{}, [](auto&& notice) {
                    std::printf("shipper: shipped %s\n",
                                notice.msg.item.c_str());
                    return parley::mp_flow(std::move(notice.next))
                        .send_to(Buyer{}, Shipped{notice.msg.item, 777})
                        .done();
                })
                .to_result()
                .transform([](auto&&) { return 1; });
        }),
        parley::handler<Reject>([](auto&& ep) -> parley::result<int> {
            return parley::mp_flow(std::move(ep))
                .recv_from(Seller{})
                .to_result()
                .transform([](auto&& notice) {
                    std::printf("shipper: nothing to ship for %s\n",
                                notice.msg.item.c_str());
                    return 0;
                });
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
