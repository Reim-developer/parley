#pragma once

// Driver for generated property tests: executes the legal
// trace of a binary protocol over an endpoint. Sends carry
// increasing counters; receives verify them. At a select,
// the driver picks branches deterministically and spends
// fuel so recursion always reaches its exit branch (the
// generator makes the last branch of a recursive choice
// the exit).

#include <parley/parley.hxx>

#include <cstdint>
#include <utility>

namespace property_driver {

struct M {
    std::uint32_t n;
};

struct state {
    std::uint32_t sent = 0;
    std::uint32_t received = 0;
    int fuel = 6;
    int steps = 0;
};

template <class P, class EP>
parley::result<void> drive(EP ep, state& st);

template <class EP, class P, class... B>
struct select_driver;

template <class EP, class P, class B0, class... Rest>
struct select_driver<EP, P, B0, Rest...> {
    static parley::result<void> run(EP ep, state& st, std::size_t index) {
        if (index == 0) {
            auto next = std::move(ep).template select<typename B0::label>();
            if (!next) return next.error_info();
            return drive<typename B0::cont>(std::move(next).value(), st);
        }
        return select_driver<EP, P, Rest...>::run(std::move(ep), st,
                                                  index - 1);
    }
};

template <class EP, class P>
struct select_driver<EP, P> {
    static parley::result<void> run(EP, state&, std::size_t) {
        return parley::error::protocol_violation;
    }
};

template <class EP, class P>
struct select_dispatch;

template <class EP, class... B>
struct select_dispatch<EP, parley::select<B...>> {
    static parley::result<void> run(EP ep, state& st, std::size_t index) {
        return select_driver<EP, parley::select<B...>, B...>::run(
            std::move(ep), st, index);
    }
};

template <class P, class EP>
parley::result<void> drive(EP ep, state& st) {
    using namespace parley::detail;
    constexpr head_kind kind = head_kind_v<P>;
    if constexpr (kind == head_kind::end) {
        return {};
    } else if constexpr (kind == head_kind::send) {
        auto next = std::move(ep).send(M{st.sent++});
        if (!next) return next.error_info();
        return drive<next_t<P>>(std::move(next).value(), st);
    } else if constexpr (kind == head_kind::recv) {
        auto got = std::move(ep).recv();
        if (!got) return got.error_info();
        if (got.value().msg.n != st.received++) {
            return parley::error::decode_failed;
        }
        return drive<next_t<P>>(std::move(got).value().next, st);
    } else if constexpr (kind == head_kind::select) {
        constexpr std::size_t count = branch_count_v<P>;
        std::size_t index;
        if (st.fuel <= 0) {
            index = count - 1;  // exit branch
        } else {
            --st.fuel;
            index = static_cast<std::size_t>(st.steps) % count;
        }
        ++st.steps;
        return select_dispatch<EP, head_t<P>>::run(std::move(ep), st,
                                                   index);
    } else {
        // offer: handle whichever branch the peer selected.
        auto offered = std::move(ep).offer();
        if (!offered) return offered.error_info();
        return std::visit(
            [&st](auto&& alt) -> parley::result<void> {
                using ep_t = std::decay_t<decltype(alt.endpoint)>;
                return drive<typename ep_t::protocol>(
                    std::move(alt.endpoint), st);
            },
            std::move(offered).value());
    }
}

}  // namespace property_driver

template <>
struct parley::codec<property_driver::M>
    : parley::struct_codec<property_driver::M,
                           &property_driver::M::n> {};
