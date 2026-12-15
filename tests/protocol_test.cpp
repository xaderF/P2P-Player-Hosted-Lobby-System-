// Phase 0 smoke tests for the protocol layer. Replaced by real tests as the
// layer is implemented (see PLANNING.md §4).

#include "protocol/layer.hpp"

#include <gtest/gtest.h>

namespace {

TEST(ProtocolLayer, ReportsItsName) {
    EXPECT_EQ(p2p::protocol::layer_name(), "protocol");
}

TEST(ProtocolLayer, LinksOnlyTheLayersBelowIt) {
    EXPECT_EQ(p2p::protocol::layer_stack(), "protocol>transport>wire>platform");
}

}  // namespace
