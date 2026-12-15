#pragma once

// platform layer: OS boundary: sockets, file descriptors, poll, signals, clock.
// Phase 0 placeholder. Real types arrive in Phase 1 (see PLANNING.md §2.2).

#include <string>
#include <string_view>

namespace p2p::platform {

/// Name of this layer.
[[nodiscard]] std::string_view layer_name() noexcept;

/// This layer and every layer it depends on, top-down, joined by '>'.
/// Exists so tests can prove the library link graph matches PLANNING.md §2.1.
[[nodiscard]] std::string layer_stack();

}  // namespace p2p::platform
