// Phase 0 smoke test for the protocol layer. Replaced by real codec tests in
// Phase 3 (see PLANNING.md §4).

#include "protocol/layer.hpp"

#include <gtest/gtest.h>

namespace {

TEST(ProtocolLayer, ReportsItsName) {
    EXPECT_EQ(p2p::protocol::layer_name(), "protocol");
}

}  // namespace
