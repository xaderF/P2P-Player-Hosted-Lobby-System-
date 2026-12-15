#pragma once

// protocol layer: Message structs and encode/decode, shared by all apps.
// Phase 0 placeholder. Real types arrive in Phase 3 (see PLANNING.md §2.2).

#include <string>
#include <string_view>

namespace p2p::protocol {

/// Name of this layer.
[[nodiscard]] std::string_view layer_name() noexcept;

/// This layer and every layer it depends on, top-down, joined by '>'.
/// Exists so tests can prove the library link graph matches PLANNING.md §2.1.
[[nodiscard]] std::string layer_stack();

}  // namespace p2p::protocol
