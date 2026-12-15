#pragma once

// protocol layer: message structs and encode/decode, shared by all apps.
// Phase 0 placeholder. Real types arrive in Phase 3 (see PLANNING.md §2.2).

#include <string_view>

namespace p2p::protocol {

/// Name of this layer.
[[nodiscard]] std::string_view layer_name() noexcept;

}  // namespace p2p::protocol
