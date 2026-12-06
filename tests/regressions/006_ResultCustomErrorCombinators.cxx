// Regression 006: result<T, E> combinators with a
// custom error type E.
//
// Bug: and_then/transform on a failed result<U, E>
// constructed the next result from error_info(), which
// is a default parley::error_info for custom E. The
// chain either failed to compile or lost the custom
// error. or_else/map_error likewise passed a default
// error_info instead of the custom error.
//
// Failing behavior: the combinators below do not
// compile, or the custom error is not preserved.
//
// Fix: combinators propagate E itself for custom error
// types and error_info only when E is parley::error.
#include <parley/result.hxx>

#include <gtest/gtest.h>

namespace {

enum class custom_error { ok = 0, bad = 7, worse = 9 };

}  // namespace

TEST(Regression006, AndThenPreservesCustomError) {
    parley::result<int, custom_error> r{custom_error::bad};
    auto chained = std::move(r).and_then(
        [](int v) { return parley::result<int, custom_error>{v + 1}; });
    ASSERT_FALSE(chained);
    EXPECT_EQ(chained.error(), custom_error::bad);
}

TEST(Regression006, TransformPreservesCustomError) {
    parley::result<int, custom_error> r{custom_error::worse};
    auto mapped = std::move(r).transform([](int v) { return v * 2; });
    ASSERT_FALSE(mapped);
    EXPECT_EQ(mapped.error(), custom_error::worse);
}

TEST(Regression006, OrElseReceivesCustomError) {
    parley::result<int, custom_error> r{custom_error::bad};
    auto recovered = std::move(r).or_else([](custom_error e) {
        return parley::result<int, custom_error>{
            e == custom_error::bad ? 42 : -1};
    });
    ASSERT_TRUE(recovered);
    EXPECT_EQ(recovered.value(), 42);
}

TEST(Regression006, MapErrorTransformsCustomError) {
    parley::result<int, custom_error> r{custom_error::bad};
    auto mapped = std::move(r).map_error(
        [](custom_error) { return custom_error::worse; });
    ASSERT_FALSE(mapped);
    EXPECT_EQ(mapped.error(), custom_error::worse);
}

TEST(Regression006, VoidCombinatorsPreserveCustomError) {
    parley::result<void, custom_error> r{custom_error::bad};
    auto chained = std::move(r).and_then(
        [] { return parley::result<int, custom_error>{5}; });
    ASSERT_FALSE(chained);
    EXPECT_EQ(chained.error(), custom_error::bad);

    parley::result<void, custom_error> r2{custom_error::worse};
    auto recovered = std::move(r2).or_else([](custom_error e) {
        return parley::result<void, custom_error>{
            e == custom_error::worse ? custom_error::bad
                                     : custom_error::ok};
    });
    ASSERT_FALSE(recovered);
    EXPECT_EQ(recovered.error(), custom_error::bad);
}
