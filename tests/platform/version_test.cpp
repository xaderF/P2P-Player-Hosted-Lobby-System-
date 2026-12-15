#include <gtest/gtest.h>

#include <algorithm>

#include "p2p/version.hpp"

namespace {

TEST(Version, MatchesSemverShape) {
    // Generated from project(VERSION ...) in the root CMakeLists.txt.
    EXPECT_FALSE(p2p::kVersion.empty());
    EXPECT_EQ(std::ranges::count(p2p::kVersion, '.'), 2);
}

}  // namespace
