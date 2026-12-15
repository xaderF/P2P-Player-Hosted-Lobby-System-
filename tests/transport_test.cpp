// Phase 0 smoke tests for the transport layer. Replaced by real tests as the
// layer is implemented (see PLANNING.md §4).

#include "transport/layer.hpp"

#include <gtest/gtest.h>

namespace {

TEST(TransportLayer, ReportsItsName) {
    EXPECT_EQ(p2p::transport::layer_name(), "transport");
}

TEST(TransportLayer, LinksOnlyTheLayersBelowIt) {
    EXPECT_EQ(p2p::transport::layer_stack(), "transport>wire>platform");
}

}  // namespace
