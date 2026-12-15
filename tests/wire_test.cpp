// Phase 0 smoke tests for the wire layer. Replaced by real tests as the
// layer is implemented (see PLANNING.md §4).

#include "wire/layer.hpp"

#include <gtest/gtest.h>

namespace {

TEST(WireLayer, ReportsItsName) {
    EXPECT_EQ(p2p::wire::layer_name(), "wire");
}

TEST(WireLayer, LinksOnlyTheLayersBelowIt) {
    EXPECT_EQ(p2p::wire::layer_stack(), "wire>platform");
}

}  // namespace
