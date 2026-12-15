// Phase 0 smoke tests for the platform layer. Replaced by real tests as the
// layer is implemented (see PLANNING.md §4).

#include "platform/layer.hpp"

#include <gtest/gtest.h>

#include <algorithm>

namespace {

TEST(PlatformLayer, ReportsItsName) {
    EXPECT_EQ(p2p::platform::layer_name(), "platform");
}

TEST(PlatformLayer, LinksOnlyTheLayersBelowIt) {
    EXPECT_EQ(p2p::platform::layer_stack(), "platform");
}

}  // namespace

#include "p2p/version.hpp"

namespace {

TEST(Version, MatchesSemverShape) {
    // Generated from project(VERSION ...) in the root CMakeLists.txt.
    EXPECT_FALSE(p2p::kVersion.empty());
    EXPECT_EQ(std::count(p2p::kVersion.begin(), p2p::kVersion.end(), '.'), 2);
}

}  // namespace
