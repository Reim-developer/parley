// Regression 005: result<void, E> could not be constructed
// from an error value when E was a custom error enum. The
// constructor initialized error_info through a ternary on
// std::is_same_v<E, parley::error>; the taken-or-not branch
// error_info{err, 0, 0} still had to instantiate, and err
// (a custom enum) does not convert to parley::error, so
// every result<void, CustomError> error construction was a
// compile error. Fix: assign error_info in the constructor
// body under if constexpr, as result<T, E> already did.
#include <gtest/gtest.h>
#include <parley/parley.hxx>

namespace {

enum class custom_error { ok = 0, broken, timed_out };

}  // namespace

TEST(Regression005, ResultVoidCustomErrorConstructs) {
    parley::result<void, custom_error> failed(custom_error::broken);
    EXPECT_FALSE(failed.has_value());
    EXPECT_EQ(failed.error(), custom_error::broken);
    EXPECT_EQ(failed.error_info().code, parley::error::ok);

    parley::result<void, custom_error> ok;
    EXPECT_TRUE(ok.has_value());
    EXPECT_EQ(ok.error(), custom_error::ok);
}

TEST(Regression005, ResultVoidParleyErrorKeepsInfo) {
    parley::result<void> failed(parley::error::transport_error);
    EXPECT_FALSE(failed.has_value());
    EXPECT_EQ(failed.error(), parley::error::transport_error);
    EXPECT_EQ(failed.error_info().code, parley::error::transport_error);

    parley::result<void> with_context(
        parley::error_info{parley::error::frame_too_large, 8, 100});
    EXPECT_EQ(with_context.error_info().expected, 8u);
    EXPECT_EQ(with_context.error_info().observed, 100u);
}
